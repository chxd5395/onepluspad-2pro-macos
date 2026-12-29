// SPDX-License-Identifier: BSD-2-Clause-Patent
// The Speaker, the Mic and the external display as IOAudio2Devices for coreaudiod's HAL (provenance: UPSTREAM). IOAudio2Family's
// class names are taken in the kernel collection, so these classes link their metaclasses under the family's (reparent) for matching
// and conformance.
// The ABI, as 21H461's AudioServerDriverTransports_IOA2 and CoreAudio's HALS_IOA2UCDevice use it:
//   registry   dictionary keys with spaces ("device UID", "input streams", ...); sample rates are Fixed64 (32.32) SInt64
//   open       IOServiceOpen type 0, HAL hosts only (AudioDriverHost.h); IOConnectSetNotificationPort type 0 (IOAudio2Notification).
//              Type 1 is ours, for the same hosts: the Mic's read-only input tap (AudioInputTap.h)
//   memory     type 0: the IOAudio2EngineStatus (>= 0x28 bytes: +0 zero sample time, +8 its host time, +0x10 seed; read twice until
//              equal; +0x20 the HAL's write end), then ours: +0x28 the frames written to the Mic's ring since the engine started.
//              type 0x10000000 + stream ID: the stream's ring buffer
//   selectors  0 StartIO, 1 StopIO, 2 SetControlValue, 3 PerformConfigChange, 4 SetNominalSampleRate(Fixed64), 5 SetStreamCurrentFormat
//              (id + 40-byte ASBD), 6 SetStreamActive, 10 StartIOWithFlags, 11 StopIOWithFlags, 12 SetClientDescription
//   I/O        no trap: the HAL reads/writes the ring at the zero-timestamp position
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/OSKextLib.h>
#include <kern/clock.h>
#include <kern/ipc_mig.h>
#include <kern/thread.h>
#include <sys/proc.h>
#include <sys/sysctl.h>
#include "AudioDeviceControls.h"
#include "AudioDriverHost.h"
#include "AudioPcm.h"
#include "ErhaiAudioFrontend.h"
#include "OutputVolume.h"
#include "AudioControl.h"
#include "AudioControlNotification.h"
#include "AudioCapture.h"
#include "AudioDataSource.h"
#include "AudioInputTap.h"
#include "AudioLevelDictionary.h"
#include "AudioTiming.h"

SYSCTL_DECL(_machdep);

namespace {
int gStage;
volatile uint32_t gTimingMode = SM8750_AUDIO_TIMING_LEGACY;
struct sysctl_oid gTimingModeOid;
bool gTimingModeRegistered;

static int sm8750AudioTimingSysctl(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req)
{
    int value = int(__atomic_load_n(&gTimingMode, __ATOMIC_ACQUIRE));
    const int err = sysctl_handle_int(oidp, &value, 0, req);
    if (err || !req->newptr) return err;
    if (value != int(SM8750_AUDIO_TIMING_LEGACY) && value != int(SM8750_AUDIO_TIMING_NEW)) return EINVAL;
    __atomic_store_n(&gTimingMode, uint32_t(value), __ATOMIC_RELEASE);
    IOLog("Sm8750Audio: machdep.sm8750_audio_timing=%d (%s; read at next StartIO)\n", value,
          value ? "10 ms batching" : "legacy");
    return 0;
}

static void registerSm8750AudioTimingSysctl()
{
    if (gTimingModeRegistered) return;
    bzero(&gTimingModeOid, sizeof gTimingModeOid);
    gTimingModeOid.oid_parent = &sysctl__machdep_children;
    gTimingModeOid.oid_number = OID_AUTO;
    gTimingModeOid.oid_kind = int(CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_OID2);
    gTimingModeOid.oid_name = "sm8750_audio_timing";
    gTimingModeOid.oid_handler = sm8750AudioTimingSysctl;
    gTimingModeOid.oid_fmt = "I";
    gTimingModeOid.oid_descr = "Sm8750Audio batching at next StartIO: 0 = 5 ms, 1 = 10 ms; fixed 7680-frame ring";
    gTimingModeOid.oid_version = SYSCTL_OID_VERSION;
    sysctl_register_oid(&gTimingModeOid);
    gTimingModeRegistered = true;
}

using TimingProfile = Sm8750AudioTiming;
static const TimingProfile &timingProfile(uint32_t mode)
{
    return *sm8750_audio_timing_profile(mode);
}
static uint32_t selectedTimingMode()
{
    const uint32_t mode = __atomic_load_n(&gTimingMode, __ATOMIC_ACQUIRE);
    return mode == SM8750_AUDIO_TIMING_NEW ? SM8750_AUDIO_TIMING_NEW : SM8750_AUDIO_TIMING_LEGACY;
}

enum : uint32_t {
    Rate = SM8750_AUDIO_RATE,
    OutputChannels = 2, InputChannels = erhai_frontend::inputChannels, StreamID = 1,
    TransportBuiltIn = 0x626c746e, DisplayPort = 0x64707274,   // 'bltn', 'dprt': its transport and its terminal
    FormatLinearPCM = 0x6c70636d,                         // 'lpcm'
    FlagsS16 = 0x4 | 0x8,                                 // signed integer, packed (little endian)
    FlagsS24High = 0x4 | 0x10,                            // signed integer, at the top of its 32 bits
    TerminalSpeaker = 0x73706b72, TerminalMicrophone = 0x6d696372,   // 'spkr', 'micr'
    StatusType = 0, StreamMemory = 0x10000000,
    ControlVolume = 1, ControlMute = 2, ControlDataSource = 3,
    LevelBaseClass = SM8750_AUDIO_CONTROL_BASE_LEVEL,
    LevelClass = SM8750_AUDIO_CONTROL_CLASS_VOLUME,
    MuteBaseClass = SM8750_AUDIO_CONTROL_BASE_TOGGLE,
    MuteClass = SM8750_AUDIO_CONTROL_CLASS_MUTE,
    OutputScope = SM8750_AUDIO_CONTROL_SCOPE_OUTPUT,
};
struct EngineStatus { volatile uint64_t sampleTime, hostTime, seed, reserved, writeEnd, inputFrames; };
static_assert(offsetof(EngineStatus, inputFrames) == 0x28, "behind the HAL's part of the engine status");
static_assert(SM8750_AUDIO_RING_FRAMES % SM8750_AUDIO_PERIOD_FRAMES == 0, "both batching modes divide the ring");
constexpr int64_t fixed64(uint32_t hz) { return int64_t(hz) << 32; }
// Wired kernel memory a client maps: the engine status and the ring.
const IOOptionBits Shared = IOOptionBits(kIODirectionInOut) | IOOptionBits(kIOMemoryKernelUserShared);

// One transport for both built-in devices: a start or stop of either must pass both directions' state.
const Sm8750PcmTransport *gTransport;
IOLock *gTransportLock;
bool gOutRunning, gInRunning;
struct Role {
    const Sm8750PcmTransport *transport;
    bool input, display;
    const char *nub, *uid, *name, *maker;
};
}  // namespace

class Sm8750AudioDevice : public IOService {
    OSDeclareDefaultStructors(Sm8750AudioDevice)
    typedef IOService super;
public:
    const Sm8750PcmTransport *transport;
    bool isInput, isDisplay;
    char uid[24], name[14], maker[8];
    IOBufferMemoryDescriptor *statusMemory, *ring;
    IOLock *lock;
    thread_t engine;
    bool running, stopping;
    Sm8750AudioClients clients;   // not of a paced output, which has the HAL's only
    bool pacedOutput = false, starting = false, startCancel = false, gone = false;
    int startResult = 0;
    uint64_t startTime;
    uint64_t pacedDone = 0, pacedPeriods = 0, pacedSoundPeriods = 0;
    uint64_t anchorSample = 0, anchorHost = 0, wrapPeriodTicks = 0, maxStepTicks = 0;
    int64_t wrapMinOffset = 0;
    bool wrapHasSample = false;
    uint32_t seed;
    int32_t hogOwner = -1;
    uint32_t timingMode = SM8750_AUDIO_TIMING_LEGACY;
    uint32_t volumePercent = 100;
    bool masterMute = false;
    int16_t period[SM8750_AUDIO_PERIOD_FRAMES * (InputChannels > OutputChannels ? InputChannels : OutputChannels)];   // run()'s

    bool initRole(const Role &role);
    void free() override;
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties,
                           IOUserClient **handler) override;
    EngineStatus *status() { return static_cast<EngineStatus *>(statusMemory->getBytesNoCopy()); }
    uint32_t channels() const { return isInput ? InputChannels : OutputChannels; }
    uint32_t bits() const { return isDisplay ? 24 : 16; }
    uint32_t frameBytes() const { return channels() * (isDisplay ? 4 : 2); }
    void transportRun(bool on);
    IOMemoryDescriptor *memory(uint32_t type);
    IOReturn startIO(bool tap);
    IOReturn stopIO(bool tap);
    bool runningForHal() const { return pacedOutput ? running : clients.hal != 0; }
    void publish(IORegistryEntry *entry);
    OSArray *controls() const;
    IOReturn setProperties(OSObject *properties) override;
    IOReturn apply(OSObject *properties, IORegistryEntry *client);
    static void outputReadyThunk(void *ctx, uint64_t hostTime) { static_cast<Sm8750AudioDevice *>(ctx)->outputReady(hostTime); }
    static void outputStoppedThunk(void *ctx, int failed) { static_cast<Sm8750AudioDevice *>(ctx)->outputStopped(failed); }
    static uint32_t outputPullThunk(void *ctx, void *stereo, uint32_t count, uint64_t hostTime) {
        return static_cast<Sm8750AudioDevice *>(ctx)->pullOutput(stereo, count, hostTime);
    }
    void outputReady(uint64_t anchorHostTime);
    void outputStopped(int failed);
    uint32_t pullOutput(void *stereo, uint32_t count, uint64_t hostTime);
    static void engineMain(void *, wait_result_t);
    void run();
};

class Sm8750AudioUserClient : public IOUserClient {
    OSDeclareDefaultStructors(Sm8750AudioUserClient)
    typedef IOUserClient super;
    Sm8750AudioDevice *device;
    bool startedIO;
    bool isTap = false;
    // A connection counts once. A paced output has no count, and its StopIO can cancel a StartIO that waits.
    bool repeats(bool start) const { return startedIO == start && !device->pacedOutput; }
    mach_port_t notificationPort = MACH_PORT_NULL;
    io_user_reference_t notificationRefCon = 0;
public:
    bool initWithTask(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties) override;
    bool start(IOService *provider) override;
    void free() override;
    IOReturn clientClose() override;
    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *arguments, IOExternalMethodDispatch *dispatch,
                            OSObject *target, void *reference) override;
    IOReturn clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory) override;
    IOReturn registerNotificationPort(mach_port_t port, UInt32 type, io_user_reference_t refCon) override;
    IOReturn setProperties(OSObject *properties) override;
    uint32_t controlLogCount = 0;
    mach_msg_return_t sendControlNotification(uint32_t controlID, uint32_t applied);
};

OSDefineMetaClassAndStructors(Sm8750AudioDevice, IOService)
OSDefineMetaClassAndStructors(Sm8750AudioUserClient, IOUserClient)

namespace {
bool setNumber(OSDictionary *d, const char *key, uint64_t value, unsigned bits = 32) {
    OSNumber *n = OSNumber::withNumber(value, bits);
    if (!n) return false;
    bool ok = d->setObject(key, n);
    n->release();
    return ok;
}
void setNumber(IORegistryEntry *e, const char *key, uint64_t value, unsigned bits = 32) {
    if (OSNumber *n = OSNumber::withNumber(value, bits)) { e->setProperty(key, n); n->release(); }
}
void setBool(OSDictionary *d, const char *key, bool value) { d->setObject(key, value ? kOSBooleanTrue : kOSBooleanFalse); }
OSDictionary *format(uint32_t channels, uint32_t bits, uint32_t frameBytes) {
    OSDictionary *f = OSDictionary::withCapacity(8);
    if (!f) return nullptr;
    setNumber(f, "sample rate", uint64_t(fixed64(Rate)), 64);
    setNumber(f, "format ID", FormatLinearPCM);
    setNumber(f, "format flags", bits == 16 ? FlagsS16 : FlagsS24High);
    setNumber(f, "bytes per packet", frameBytes);
    setNumber(f, "frames per packet", 1);
    setNumber(f, "bytes per frame", frameBytes);
    setNumber(f, "channels per frame", channels);
    setNumber(f, "bits per channel", bits);
    return f;
}
OSArray *streams(uint32_t id, uint32_t channels, uint32_t bits, uint32_t frameBytes, uint32_t terminal) {
    OSDictionary *stream = OSDictionary::withCapacity(8), *current = format(channels, bits, frameBytes), *range = format(channels, bits, frameBytes);
    OSArray *available = OSArray::withCapacity(1), *list = OSArray::withCapacity(1);
    if (stream && current && range && available && list) {
        setNumber(range, "min sample rate", uint64_t(fixed64(Rate)), 64);
        setNumber(range, "max sample rate", uint64_t(fixed64(Rate)), 64);
        available->setObject(range);
        setNumber(stream, "stream ID", id);
        setNumber(stream, "starting channel", 1);
        setNumber(stream, "latency", 0);
        setNumber(stream, "terminal type", terminal);
        stream->setObject("current format", current);
        stream->setObject("available formats", available);
        list->setObject(stream);
    }
    OSSafeReleaseNULL(stream); OSSafeReleaseNULL(current); OSSafeReleaseNULL(range); OSSafeReleaseNULL(available);
    return list;
}
OSArray *controlSelectors() {
    OSArray *a = OSArray::withCapacity(2);
    if (!a) return nullptr;
    if (OSNumber *n = OSNumber::withNumber(0x6376616c, 32)) { a->setObject(n); n->release(); } // 'cval'
    if (OSNumber *n = OSNumber::withNumber(0x63726e67, 32)) { a->setObject(n); n->release(); } // 'crng'
    return a;
}
OSDictionary *makeControl(uint32_t id, uint32_t baseClass, uint32_t cls, uint32_t value, bool mute, bool input) {
    OSDictionary *d = OSDictionary::withCapacity(32);
    if (!d) return nullptr;
    setNumber(d, "control ID", id);
    setNumber(d, "UsageCase", mute ? 2 : 1);
    setNumber(d, "SampleRate", uint64_t(fixed64(Rate)), 64);
    setNumber(d, "IOAudioEngineDescription", 0);
    setNumber(d, "base class", baseClass);
    setNumber(d, "class", cls);
    setNumber(d, "scope", sm8750_audio_control_scope(input));
    setNumber(d, "element", 0);
    setBool(d, "read only", false);
    setNumber(d, "value", value);
    if (OSArray *a = controlSelectors()) { d->setObject("property selectors", a); a->release(); }
    if (mute) {
        setNumber(d, "minimum value", 0);
        setNumber(d, "maximum value", 1);
        setNumber(d, "integer steps", 1);
        setNumber(d, "left value", value);
        setNumber(d, "center value", value);
        setNumber(d, "right value", value);
        setNumber(d, "left channel", 1);
        setNumber(d, "right channel", input ? InputChannels : OutputChannels);
    } else {
        const auto setNum = [](OSDictionary *dict, const char *key, uint64_t v, unsigned bits) { setNumber(dict, key, v, bits); };
        const bool ok = input
            ? sm8750_audio_level_dictionary<OSDictionary, OSArray>(d, value, setNum, InputChannels)
            : erhai_output_level_dictionary<OSDictionary, OSArray>(d, value, setNum, OutputChannels);
        if (!ok) {
            d->release();
            return nullptr;
        }
    }
    setNumber(d, "selectors", 0);
    setNumber(d, "mapping options", 0);
    setNumber(d, "descriptor", 0);
    return d;
}
uint64_t absolute(uint64_t frames) { uint64_t t; nanoseconds_to_absolutetime(frames * 1000000000ULL / Rate, &t); return t; }
}  // namespace

bool Sm8750AudioDevice::initRole(const Role &role) {
    if (!super::init(nullptr)) return false;
    transport = role.transport;
    isInput = role.input;
    isDisplay = role.display;
    strlcpy(uid, role.uid, sizeof uid);
    strlcpy(name, role.name, sizeof name);
    strlcpy(maker, role.maker, sizeof maker);
    lock = IOLockAlloc();
    statusMemory = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, Shared, page_size, page_size);
    /* Both batching modes share this fixed ring and the same HAL contract. */
    ring = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, Shared, SM8750_AUDIO_RING_FRAMES * frameBytes(), page_size);
    if (!lock || !statusMemory || !ring) return false;
    bzero(statusMemory->getBytesNoCopy(), page_size);
    bzero(ring->getBytesNoCopy(), ring->getLength());
    return true;
}

void Sm8750AudioDevice::free() {
    OSSafeReleaseNULL(statusMemory); OSSafeReleaseNULL(ring);
    if (lock) IOLockFree(lock);
    lock = nullptr;
    super::free();
}

void Sm8750AudioDevice::transportRun(bool on) {
    IOLockLock(gTransportLock);
    if (!isDisplay) (isInput ? gInRunning : gOutRunning) = on;
    transport->running(transport->context, isDisplay ? on : gOutRunning, !isDisplay && gInRunning);
    IOLockUnlock(gTransportLock);
}

// On the device and on each user client: the HAL reads some keys through the service, some through the connection.
void Sm8750AudioDevice::publish(IORegistryEntry *e) {
    e->setProperty("device UID", uid);
    e->setProperty("device name", name);
    e->setProperty("device manufacturer", maker);
    e->setProperty("model UID", uid);
    setNumber(e, "transport type", isDisplay ? DisplayPort : TransportBuiltIn);
    setNumber(e, "clock domain", isDisplay ? 0 : 1);   // the HAL warns that a built-in device in clock domain 0 is unusual
    const TimingProfile &tp = timingProfile(timingMode);
    const uint32_t outLatency = tp.latency + transport->output_latency;
    const uint32_t inLatency = tp.latency + transport->input_latency;
    setNumber(e, "output latency", outLatency);
    setNumber(e, "input latency", inLatency);
    setNumber(e, "output safety offset", tp.safetyOffset);
    setNumber(e, "input safety offset", tp.safetyOffset);
    /* HAL writes modulo this field, regardless of the mapped byte capacity. */
    setNumber(e, "io buffer frame size", tp.ioBufferFrames);
    setNumber(e, "sample rate", uint64_t(fixed64(Rate)), 64);
    setNumber(e, "exclusive access owner", uint32_t(hogOwner));
    e->setProperty("is running", runningForHal() ? kOSBooleanTrue : kOSBooleanFalse);
    e->setProperty("is private", kOSBooleanFalse);
    e->setProperty("supports prewarming", kOSBooleanFalse);
    e->setProperty("supports client description", kOSBooleanFalse);
    e->setProperty("wants output trap", kOSBooleanFalse);
    e->setProperty("wants input trap", kOSBooleanFalse);
    /* HALS_Device::CanBeDefaultDevice reads these through the IOAudio2 property path. */
    e->setProperty("can be system default", kOSBooleanTrue);
    e->setProperty("can be content default", kOSBooleanTrue);
    e->setProperty("can be default", kOSBooleanTrue);
    const char *key = isInput ? "input streams" : "output streams";
    const uint32_t terminal = isDisplay ? DisplayPort : isInput ? TerminalMicrophone : TerminalSpeaker;
    if (OSArray *a = streams(StreamID, channels(), bits(), frameBytes(), terminal)) { e->setProperty(key, a); a->release(); }
    e->setProperty("sm8750-audio-transport", transport->name);
    e->setProperty("sm8750-audio-timing-contract", tp.contract);
    e->setProperty("sm8750-audio-ring-contract", SM8750_AUDIO_RING_CONTRACT);
    if (isDisplay) return;   // its volume is its own, as on a Mac
    if (OSArray *a = controls()) { e->setProperty("controls", a); a->release(); }
    e->setProperty("sm8750-audio-control-contract", "levl/vlme");
    e->setProperty("sm8750-audio-level-map-contract", isInput ? "range-array:raw0-100:db-fixed32.32:-36-0" : "range-array:raw0-100:db-fixed32.32:-60-0");
    e->setProperty("sm8750-audio-notification-contract", "counted-cval64:raw-integer");
    setNumber(e, sm8750_audio_level_key(isInput), volumePercent);
    e->setProperty(sm8750_audio_mute_key(isInput), masterMute ? kOSBooleanTrue : kOSBooleanFalse);
    if (isInput) {
        e->setProperty("sm8750-audio-input-contract", "mic-delivery1:inpt/main:stereo:db-linear:pre-HAL");
        setNumber(e, "sm8750-audio-input-gain-q15", masterMute ? 0 : sm8750_audio_input_q15(volumePercent));
        e->setProperty("sm8750-audio-input-zero", "raw0=silence;finite-db-floor=-36;raw1-100=db-linear");
    } else {
        setNumber(e, "sm8750-audio-output-gain-q15", masterMute ? 0 : erhai_output_volume_q15(int(volumePercent)));
        e->setProperty("sm8750-audio-output-zero", "raw0=silence;finite-db-floor=-60;raw1-100=db-linear");
    }
}

OSArray *Sm8750AudioDevice::controls() const {
    OSArray *a = OSArray::withCapacity(3);
    if (!a) return a;
    OSDictionary *level = makeControl(ControlVolume, LevelBaseClass, LevelClass, volumePercent, false, isInput);
    OSDictionary *mute = makeControl(ControlMute, MuteBaseClass, MuteClass, masterMute ? 1 : 0, true, isInput);
    if (level) { a->setObject(level); level->release(); }
    if (mute) { a->setObject(mute); mute->release(); }
    erhai_audio_add_data_source<OSDictionary, OSNumber, OSString>(a, ControlDataSource, isInput, kOSBooleanTrue,
        [](OSDictionary *d, const char *key, uint32_t v) { return setNumber(d, key, v); });
    return a;
}

bool Sm8750AudioDevice::start(IOService *provider) {
    if (!super::start(provider)) return false;
    if (!isInput && transport->bind_output) {
        pacedOutput = true;
        wrapPeriodTicks = absolute(SM8750_AUDIO_ZERO_TIME_PERIOD);
        nanoseconds_to_absolutetime(250000ULL, &maxStepTicks);
        const Sm8750OutputSink sink = { this, outputReadyThunk, outputStoppedThunk, outputPullThunk };
        transport->bind_output(transport->context, &sink);
    }
    publish(this);
    setProperty("IOUserClientClass", "Sm8750AudioUserClient");
    registerService();
    return true;
}

// The display's, when it went away.
void Sm8750AudioDevice::stop(IOService *provider) {
    IOLockLock(lock);
    gone = true;
    IOLockUnlock(lock);
    stopIO(false);
    transport->bind_output(transport->context, nullptr);
    super::stop(provider);
}

// Refused before a user client exists, as IOAudio2Device::newUserClient refuses (AudioDriverHost.h).
IOReturn Sm8750AudioDevice::newUserClient(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties,
                                         IOUserClient **handler) {
    static uint32_t refused;
    if (handler) *handler = nullptr;
    const AudioDriverHost host = audioDriverHost(owningTask);
    if (!host.allowed()) {
        if (__atomic_add_fetch(&refused, 1u, __ATOMIC_RELAXED) <= 8)
            IOLog("Sm8750Audio: %s open refused: pid %d entitlement %d platform %d\n", uid, proc_selfpid(),
                  host.entitled, host.platform);
        return kIOReturnNotPrivileged;
    }
    if (!sm8750_audio_client_type_allowed(type, isInput)) return kIOReturnUnsupported;
    return super::newUserClient(owningTask, securityID, type, properties, handler);
}

// The HAL writes "exclusive access owner" (the hog pid or -1); refusing it makes VirtualAudio give the device up. Level and
// mute go to the transport's control (who may set them: AudioDeviceControls.h). Other keys are ignored.
IOReturn Sm8750AudioDevice::apply(OSObject *properties, IORegistryEntry *client) {
    OSDictionary *d = OSDynamicCast(OSDictionary, properties);
    if (!d) return kIOReturnBadArgument;
    bool controlsChanged = false;
    {
        OSNumber *volume = OSDynamicCast(OSNumber, d->getObject(sm8750_audio_level_key(isInput)));
        OSBoolean *mute = OSDynamicCast(OSBoolean, d->getObject(sm8750_audio_mute_key(isInput)));
        const int v = volume && volume->unsigned32BitValue() <= 100 ? int(volume->unsigned32BitValue()) : -1;
        const int m = mute ? (mute->isTrue() ? 1 : 0) : -1;
        if (!isDisplay && (v >= 0 || m >= 0)) {
            auto control = isInput ? transport->input_control : transport->control;
            if (control) control(transport->context, v, m);
            if (v >= 0) { volumePercent = uint32_t(v); setNumber(this, sm8750_audio_level_key(isInput), volumePercent); controlsChanged = true; }
            if (m >= 0) { masterMute = m != 0; setProperty(sm8750_audio_mute_key(isInput), masterMute ? kOSBooleanTrue : kOSBooleanFalse); controlsChanged = true; }
        }
    }
    if (OSNumber *owner = OSDynamicCast(OSNumber, d->getObject("exclusive access owner"))) {
        IOLockLock(lock);
        hogOwner = int32_t(owner->unsigned32BitValue());
        IOLockUnlock(lock);
        setNumber(this, "exclusive access owner", uint32_t(hogOwner));
        if (client) setNumber(client, "exclusive access owner", uint32_t(hogOwner));
    }
    if (controlsChanged) {
        /* The HAL reads the controls from the rebuilt description. */
        publish(this);
        if (client) publish(client);
    }
    return kIOReturnSuccess;
}

// Runs in the caller's thread (is_io_registry_entry_set_properties), so current_task() is the caller.
IOReturn Sm8750AudioDevice::setProperties(OSObject *properties) {
    OSDictionary *d = OSDynamicCast(OSDictionary, properties);
    const bool levelOrMute = d && (d->getObject(sm8750_audio_level_key(isInput)) || d->getObject(sm8750_audio_mute_key(isInput)));
    if (!audioDeviceControlsAllowed(levelOrMute, callerPrivilege(current_task()))) return kIOReturnNotPrivileged;
    return apply(properties, nullptr);
}

IOMemoryDescriptor *Sm8750AudioDevice::memory(uint32_t type) {
    if (type == StatusType) return statusMemory;
    if (type == StreamMemory + StreamID) return ring;
    return nullptr;
}

IOReturn Sm8750AudioDevice::startIO(bool tap) {
    IOLockLock(lock);
    if (pacedOutput) {
        while (starting || stopping) {
            void *ev = starting ? static_cast<void *>(&starting) : static_cast<void *>(&stopping);
            IOLockSleep(lock, ev, THREAD_UNINT);
        }
        if (running || gone) { IOLockUnlock(lock); return running ? kIOReturnSuccess : kIOReturnNoDevice; }
        startCancel = false; startResult = 0; starting = true;
        timingMode = selectedTimingMode();
        const TimingProfile &tp = timingProfile(timingMode);
        bzero(ring->getBytesNoCopy(), tp.ringFrames * frameBytes());
        pacedDone = pacedPeriods = pacedSoundPeriods = 0;
        wrapHasSample = false; wrapMinOffset = 0;
        transportRun(true);
        uint64_t deadline;
        clock_interval_to_deadline(2000, kMillisecondScale, &deadline);
        while (startResult == 0 && !startCancel) {
            if (IOLockSleepDeadline(lock, &startResult, deadline, THREAD_UNINT) == THREAD_TIMED_OUT) break;
        }
        const bool ok = startResult > 0 && !startCancel;
        if (ok) {
            running = true;
            setProperty("is running", kOSBooleanTrue);
            IOLog("Sm8750Audio: HAL ring: output paced ring %u io-ring %u zero %u safety %u seed %u\n",
                  tp.ringFrames, tp.ioBufferFrames, tp.zeroTimePeriod, tp.safetyOffset, seed);
        } else {
            running = false;
            transportRun(false);
            IOLog("Sm8750Audio: output paced StartIO failed result %d cancel %d\n", startResult, startCancel ? 1 : 0);
        }
        starting = false;
        IOLockWakeup(lock, &starting, false);
        IOLockUnlock(lock);
        return ok ? kIOReturnSuccess : (startCancel ? kIOReturnAborted : kIOReturnNotReady);
    }
    while (stopping) IOLockSleep(lock, &stopping, THREAD_UNINT);   // two clients can wait here: the second finds it running
    if (!running) {
        /* The HAL cached the ring, safety offset and latency before this selector; only the batching changes here. */
        timingMode = selectedTimingMode();
        const TimingProfile &tp = timingProfile(timingMode);
        bzero(ring->getBytesNoCopy(), tp.ringFrames * frameBytes());
        EngineStatus *s = status();
        startTime = mach_absolute_time();
        s->sampleTime = 0; s->hostTime = startTime; s->seed = ++seed; s->writeEnd = 0; s->inputFrames = 0;
        IOLog("Sm8750Audio: HAL ring: %s mode %u ring %u io-ring %u period %u zero %u safety %u seed %u\n",
              isInput ? "input" : "output", timingMode, tp.ringFrames, tp.ioBufferFrames,
              tp.periodFrames, tp.zeroTimePeriod, tp.safetyOffset, seed);
        __asm__ volatile("dmb ish" ::: "memory");
        running = true;
        transportRun(true);
        if (kernel_thread_start(engineMain, this, &engine) != KERN_SUCCESS) {
            running = false;
            transportRun(false);
            IOLockUnlock(lock);
            return kIOReturnNoResources;
        }
        thread_deallocate(engine);
    }
    clients.add(tap);
    setProperty("is running", runningForHal() ? kOSBooleanTrue : kOSBooleanFalse);
    IOLockUnlock(lock);
    return kIOReturnSuccess;
}

IOReturn Sm8750AudioDevice::stopIO(bool tap) {
    IOLockLock(lock);
    if (pacedOutput) {
        if (starting) {
            startCancel = true;
            IOLockWakeup(lock, &startResult, false);
            while (starting) IOLockSleep(lock, &starting, THREAD_UNINT);
        }
        if (running) {
            running = false;
            setProperty("is running", kOSBooleanFalse);
            const uint64_t periodsSnap = pacedPeriods, soundSnap = pacedSoundPeriods, doneSnap = pacedDone;
            const uint64_t writeEndSnap = status()->writeEnd;
            transportRun(false);
            IOLockUnlock(lock);
            IOLog("Sm8750Audio: HAL ring read: output paced periods %llu with sound %llu frames %llu write-end %llu\n",
                  (unsigned long long)periodsSnap, (unsigned long long)soundSnap,
                  (unsigned long long)doneSnap, (unsigned long long)writeEndSnap);
            return kIOReturnSuccess;
        }
        IOLockUnlock(lock);
        return kIOReturnSuccess;
    }
    clients.remove(tap);
    setProperty("is running", runningForHal() ? kOSBooleanTrue : kOSBooleanFalse);
    if (!clients.any()) {
        running = false; stopping = true;
        transportRun(false);   // before the sleep: a startIO() that waits may get the lock ahead of this thread
        while (stopping) IOLockSleep(lock, &stopping, THREAD_UNINT);   // the engine thread clears it as it leaves
    }
    IOLockUnlock(lock);
    return kIOReturnSuccess;
}

// Also of a running device whose stream was rebuilt: the HAL starts over at the new seed.
void Sm8750AudioDevice::outputReady(uint64_t anchorHostTime) {
    IOLockLock(lock);
    if (running || (starting && !startCancel)) {
        bzero(ring->getBytesNoCopy(), ring->getLength());
        startTime = anchorHostTime;
        anchorSample = 0;
        anchorHost = anchorHostTime;
        pacedDone = pacedPeriods = pacedSoundPeriods = 0;
        wrapHasSample = false; wrapMinOffset = 0;
        EngineStatus *s = status();
        s->sampleTime = 0; s->hostTime = anchorHostTime; s->writeEnd = 0;
        __asm__ volatile("dmb ish" ::: "memory");
        s->seed = ++seed;
        __asm__ volatile("dmb ish" ::: "memory");
        running = true;
        startResult = 1;
        IOLockWakeup(lock, &startResult, false);
    }
    IOLockUnlock(lock);
}

void Sm8750AudioDevice::outputStopped(int) {
    IOLockLock(lock);
    if (starting && startResult == 0) {
        startResult = -1;
        IOLockWakeup(lock, &startResult, false);
    }
    IOLockUnlock(lock);
}

uint32_t Sm8750AudioDevice::pullOutput(void *stereo, uint32_t count, uint64_t hostTime) {
    IOLockLock(lock);
    if (!running) {
        IOLockUnlock(lock);
        return 0;
    }
    const TimingProfile &tp = timingProfile(timingMode);
    int16_t *buffer = static_cast<int16_t *>(ring->getBytesNoCopy());
    auto *to = static_cast<int16_t *>(stereo);
    const uint32_t words = frameBytes() / sizeof *to;
    sm8750_audio_copy_from_ring(to, buffer, tp.ringFrames, uint32_t(pacedDone % tp.ringFrames), count, words);
    int any = 0;
    for (uint32_t i = 0; i < count * words; ++i) any |= to[i];
    if (any) ++pacedSoundPeriods;
    sm8750_audio_zero_ring(buffer, tp.ringFrames, uint32_t(pacedDone % tp.ringFrames), count, words);
    const uint64_t before = pacedDone;
    pacedDone += count;
    ++pacedPeriods;
    // Track minimum completion latency relative to the published anchor across each zero-timestamp wrap.
    const uint64_t expected = anchorHost + absolute(pacedDone - anchorSample);
    const int64_t offset = int64_t(hostTime - expected);
    if (!wrapHasSample || offset < wrapMinOffset) {
        wrapMinOffset = offset;
        wrapHasSample = true;
    }
    if (before / tp.zeroTimePeriod != pacedDone / tp.zeroTimePeriod) {
        const uint64_t anchor = (pacedDone / tp.zeroTimePeriod) * tp.zeroTimePeriod;
        int64_t adjust = wrapMinOffset / 4;
        const int64_t cap = int64_t(maxStepTicks);
        if (adjust > cap) adjust = cap;
        else if (adjust < -cap) adjust = -cap;
        const uint64_t nextHost = uint64_t(int64_t(anchorHost + wrapPeriodTicks) + adjust);
        anchorSample = anchor;
        anchorHost = nextHost;
        wrapHasSample = false; wrapMinOffset = 0;
        EngineStatus *s = status();
        s->hostTime = nextHost;
        __asm__ volatile("dmb ish" ::: "memory");
        s->sampleTime = anchor;
        __asm__ volatile("dmb ish" ::: "memory");
    }
    IOLockUnlock(lock);
    return count;
}

void Sm8750AudioDevice::engineMain(void *self, wait_result_t) { static_cast<Sm8750AudioDevice *>(self)->run(); }

// Period n ends at startTime + n periods. The speaker erases each period it hands on, so a client that stops writing plays silence;
// the zero time stamp moves at each ring wrap, as IOAudioFamily's engines do.
void Sm8750AudioDevice::run() {
    retain();
    thread_set_thread_name(current_thread(), isInput ? "sm8750-audio-in" : "sm8750-audio-out");
    int16_t *buffer = static_cast<int16_t *>(ring->getBytesNoCopy());
    const uint32_t ch = channels();
    const TimingProfile &tp = timingProfile(timingMode);
    uint64_t done = 0, soundPeriods = 0, latePeriods = 0, maxLate = 0;
    uint64_t inputDelivered = 0, firstInput = 0;
    for (;;) {
        IOLockLock(lock);
        const bool live = running;
        IOLockUnlock(lock);
        if (!live) break;
        const uint64_t deadline = startTime + absolute(done + tp.periodFrames);
        if (mach_absolute_time() <= deadline + absolute(tp.periodFrames)) clock_delay_until(deadline);
        IOLockLock(lock);
        if (!running) {IOLockUnlock(lock); continue;}
        const uint64_t woke = mach_absolute_time();
        const uint64_t late = woke > deadline ? woke - deadline : 0;
        if (late > maxLate) maxLate = late;
        if (late > absolute(tp.periodFrames)) ++latePeriods;
        if (isInput) {
            const uint32_t captured = transport->capture(transport->context, period, tp.periodFrames);
            if (captured < tp.periodFrames) bzero(period + captured * ch, (tp.periodFrames - captured) * 2 * ch);
            sm8750_audio_copy_to_ring(buffer, tp.ringFrames, uint32_t(done % tp.ringFrames), period, tp.periodFrames, ch);
            inputDelivered += captured;
            if (captured && !firstInput) firstInput = done + 1;
            __asm__ volatile("dmb ish" ::: "memory");
            status()->inputFrames = done + tp.periodFrames;
        } else {
            sm8750_audio_copy_from_ring(period, buffer, tp.ringFrames, uint32_t(done % tp.ringFrames), tp.periodFrames, ch);
            int any = 0;
            for (uint32_t i = 0; i < tp.periodFrames * ch; ++i) any |= period[i];
            if (any) ++soundPeriods;
            transport->play(transport->context, period, tp.periodFrames);
            sm8750_audio_zero_ring(buffer, tp.ringFrames, uint32_t(done % tp.ringFrames), tp.periodFrames, ch);
        }
        const uint64_t before = done;
        done += tp.periodFrames;
        if (before / tp.zeroTimePeriod != done / tp.zeroTimePeriod) {
            EngineStatus *s = status();
            const uint64_t anchor = (done / tp.zeroTimePeriod) * tp.zeroTimePeriod;
            s->hostTime = startTime + absolute(anchor);
            __asm__ volatile("dmb ish" ::: "memory");
            s->sampleTime = anchor;
            __asm__ volatile("dmb ish" ::: "memory");
        }
        IOLockUnlock(lock);
    }
    IOLog("Sm8750Audio: HAL ring read: %s mode %u periods %llu with sound %llu frames %llu write-end %llu\n",
          isInput ? "input" : "output", timingMode, (unsigned long long)(done / tp.periodFrames),
          (unsigned long long)soundPeriods, (unsigned long long)done, (unsigned long long)status()->writeEnd);
    if (isInput) IOLog("Sm8750Audio: mic HAL stop: seed %u requested %llu delivered %llu startup-or-missing %llu first-frame %llu read-end %llu\n",
          seed, (unsigned long long)done, (unsigned long long)inputDelivered, (unsigned long long)(done - inputDelivered),
          (unsigned long long)firstInput, (unsigned long long)status()->reserved);
    uint64_t maxLateNs;
    absolutetime_to_nanoseconds(maxLate, &maxLateNs);
    IOLog("Sm8750Audio: HAL wake: %s mode %u late-periods %llu max-us %llu\n", isInput ? "input" : "output", timingMode,
          (unsigned long long)latePeriods, (unsigned long long)(maxLateNs / 1000u));
    IOLockLock(lock);
    stopping = false;
    IOLockWakeup(lock, &stopping, false);
    IOLockUnlock(lock);
    release();
}

bool Sm8750AudioUserClient::initWithTask(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties) {
    if (!super::initWithTask(owningTask, securityID, type, properties)) return false;
    isTap = type == SM8750_AUDIO_CLIENT_INPUT_TAP;
    return true;
}

bool Sm8750AudioUserClient::start(IOService *provider) {
    auto *provided = OSDynamicCast(Sm8750AudioDevice, provider);
    if (!provided || !super::start(provider)) return false;
    provided->retain();   // a method can still run once the display's device is withdrawn
    device = provided;
    device->publish(this);
    return true;
}

IOReturn Sm8750AudioUserClient::clientClose() {
    if (startedIO && device) device->stopIO(isTap);
    startedIO = false;
    if (!isInactive()) terminate();
    return kIOReturnSuccess;
}

void Sm8750AudioUserClient::free() {
    if (notificationPort != MACH_PORT_NULL) {
        IOUserClient::releaseNotificationPort(notificationPort);
        notificationPort = MACH_PORT_NULL;
    }
    notificationRefCon = 0;
    OSSafeReleaseNULL(device);
    super::free();
}

IOReturn Sm8750AudioUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments *a, IOExternalMethodDispatch *,
                                              OSObject *, void *) {
    if (isTap && !sm8750_audio_tap_selector_allowed(selector)) return kIOReturnNotPrivileged;
    switch (selector) {
    case 0: case 10: {                                     // StartIO, StartIOWithFlags
        IOReturn r = repeats(true) ? kIOReturnSuccess : device->startIO(isTap);
        if (!r) startedIO = true;
        if (selector == 10 && a->scalarOutputCount >= 1) { a->scalarOutput[0] = 0; a->scalarOutputCount = 1; }
        return r;
    }
    case 1: case 11:                                       // StopIO, StopIOWithFlags
        if (repeats(false)) return kIOReturnSuccess;
        startedIO = false;
        return device->stopIO(isTap);
    case 2: {                                              // SetControlValue: control UCID, integer raw value
        if (!device || device->isDisplay || a->scalarInputCount < 2 || a->scalarInput[0] > UINT32_MAX) return kIOReturnBadArgument;
        const uint32_t id = uint32_t(a->scalarInput[0]);
        const uint64_t raw = a->scalarInput[1];
        OSDictionary *d = OSDictionary::withCapacity(1);
        if (!d) return kIOReturnNoMemory;
        IOReturn result = kIOReturnSuccess;
        if (id == ControlVolume) {
            const int p = sm8750_audio_control_decode(device->isInput, id, raw);
            if (p < 0 || p > 100) result = kIOReturnBadArgument;
            else if (OSNumber *n = OSNumber::withNumber(uint32_t(p), 32)) { d->setObject(sm8750_audio_level_key(device->isInput), n); n->release(); }
            else result = kIOReturnNoMemory;
        } else if (id == ControlMute) {
            const int m = sm8750_audio_control_decode(device->isInput, id, raw);
            if (m < 0) result = kIOReturnBadArgument;
            else d->setObject(sm8750_audio_mute_key(device->isInput), m ? kOSBooleanTrue : kOSBooleanFalse);
        } else {
            result = kIOReturnBadArgument;
        }
        if (result == kIOReturnSuccess) result = device->apply(d, this);
        d->release();
        if (!result) {
            const uint32_t applied = id == ControlMute ? (device->masterMute ? 1U : 0U) : device->volumePercent;
            const mach_msg_return_t sent = sendControlNotification(id, applied);
            if (__sync_fetch_and_add(&controlLogCount, 1) < 32)
                IOLog("Sm8750Audio: counted-cval64:raw-integer UCID %u input %llu applied %u count 1 bytes 64 send 0x%x\n",
                      id, (unsigned long long)raw, applied, unsigned(sent));
            if (a->scalarOutputCount >= 1) {
                a->scalarOutput[0] = applied;
                a->scalarOutputCount = 1;
            }
        }
        return result;
    }
    case 3:                                                // PerformConfigChange: none is ever requested
        return kIOReturnSuccess;
    case 4: {                                              // SetNominalSampleRate: the one rate there is
        int64_t rate = 0;
        if (a->structureInputSize == sizeof rate) memcpy(&rate, a->structureInput, sizeof rate);
        return rate == fixed64(Rate) ? kIOReturnSuccess : kIOReturnUnsupported;
    }
    case 5: {                                              // SetStreamCurrentFormat: only the published format
        struct { int64_t rate; uint32_t id, flags, bytesPerPacket, framesPerPacket, bytesPerFrame, channels, bits, reserved; } f;
        if (a->scalarInputCount < 1 || a->structureInputSize != sizeof f) return kIOReturnBadArgument;
        memcpy(&f, a->structureInput, sizeof f);
        return f.rate == fixed64(Rate) && f.id == FormatLinearPCM && f.channels == device->channels() && f.bits == device->bits()
            ? kIOReturnSuccess : kIOReturnUnsupported;
    }
    case 6: case 12:                                       // SetStreamActive, SetClientDescription
        return kIOReturnSuccess;
    default:
        return kIOReturnUnsupported;
    }
}

IOReturn Sm8750AudioUserClient::clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory) {
    IOMemoryDescriptor *m = device ? device->memory(type) : nullptr;
    if (!m) return kIOReturnBadArgument;
    m->retain();
    *memory = m;
    *options = isTap ? kIOMapReadOnly : 0;
    return kIOReturnSuccess;
}

IOReturn Sm8750AudioUserClient::setProperties(OSObject *properties) {
    if (isTap) return kIOReturnNotPrivileged;
    return device ? device->apply(properties, this) : kIOReturnNotReady;
}

mach_msg_return_t Sm8750AudioUserClient::sendControlNotification(uint32_t controlID, uint32_t applied) {
    mach_port_t port = notificationPort;
    if (port == MACH_PORT_NULL) return MACH_SEND_INVALID_DEST;
    Sm8750Audio2NotificationMessage message;
    sm8750_audio_control_notification(&message, port, controlID, applied);
    return mach_msg_send_from_kernel(&message.header, message.header.msgh_size);
}

IOReturn Sm8750AudioUserClient::registerNotificationPort(mach_port_t port, UInt32 type, io_user_reference_t refCon) {
    if (type != 0) return kIOReturnBadArgument;
    if (port != MACH_PORT_NULL) {
        if (notificationPort != MACH_PORT_NULL) IOUserClient::releaseNotificationPort(notificationPort);
        notificationRefCon = refCon;
        __sync_synchronize();
        notificationPort = port;
    } else {
        mach_port_t old = notificationPort;
        notificationRefCon = 0;
        __sync_synchronize();
        notificationPort = MACH_PORT_NULL;
        if (old != MACH_PORT_NULL) IOUserClient::releaseNotificationPort(old);
    }
    return kIOReturnSuccess;
}

// The superclass link is the third word (libkern/c++/OSMetaClass.h: vtable, reserved, superClassLink). The new parent must derive
// from the defined superclass, so every cast the C++ class allows stays true.
static bool reparent(const OSMetaClass *meta, const OSMetaClass *defined, const char *family) {
    const OSSymbol *name = OSSymbol::withCString(family);
    const OSMetaClass *parent = name ? OSMetaClass::getMetaClassWithName(name) : nullptr;
    OSSafeReleaseNULL(name);
    const OSMetaClass **link = reinterpret_cast<const OSMetaClass **>(const_cast<OSMetaClass *>(meta)) + 2;
    bool conforms = false;
    for (const OSMetaClass *c = parent; c && !conforms; c = c->getSuperClass()) conforms = c == defined;
    if (!parent || *link != defined || !conforms) return false;
    *link = parent;
    return true;
}

// The registry keeps the device; the caller has the nub.
static IOService *publishDevice(const Role &role) {
    IOService *nub = OSTypeAlloc(IOService), *resources = IOService::getResourceService();
    if (!nub || !resources || !nub->init()) { OSSafeReleaseNULL(nub); return nullptr; }
    nub->setName(role.nub);
    if (!role.display) nub->setProperty("built-in", kOSBooleanTrue);
    if (!nub->attach(resources)) { nub->release(); return nullptr; }
    nub->registerService();
    Sm8750AudioDevice *device = OSTypeAlloc(Sm8750AudioDevice);
    const bool ok = device && device->initRole(role) && device->attach(nub) && device->start(nub);
    if (!ok && device && device->getProvider()) device->detach(nub);
    OSSafeReleaseNULL(device);
    if (!ok) { nub->terminate(); OSSafeReleaseNULL(nub); }
    return nub;
}

extern "C" int sm8750_audio_devices_stage(void) { return gStage; }

// Called serialized by ErhaiAudioOutput, once per direction as its transport becomes ready.
static unsigned gPublishedDirections;
extern "C" int erhai_audio_devices_attach_mask(const Sm8750PcmTransport *transport, unsigned mask) {
    if (!transport || !mask || gStage < 0) return -1;
    if (!gStage) {
        registerSm8750AudioTimingSysctl();
        gTransportLock = IOLockAlloc();
        if (!gTransportLock) { gStage = -1; return -1; }
        gTransport = transport;
        gStage = 1;
        OSKextLoadKextWithIdentifier("com.apple.iokit.IOAudio2Family");
        gStage = 2;
        if (!reparent(Sm8750AudioDevice::metaClass, IOService::metaClass, "IOAudio2Device") ||
            !reparent(Sm8750AudioUserClient::metaClass, IOUserClient::metaClass, "IOAudio2DeviceUserClient")) {
            gStage = -2;
            return -1;
        }
        gStage = 3;
    }
    if (gTransport != transport) return -1;
    if ((mask & 1) && !(gPublishedDirections & 1) &&
        publishDevice({transport, false, false, "sm8750-audio-out", "Speaker", "Speaker", "OnePlus"})) gPublishedDirections |= 1;
    if ((mask & 2) && !(gPublishedDirections & 2) &&
        publishDevice({transport, true, false, "sm8750-audio-in", "Mic", "Mic", "OnePlus"})) gPublishedDirections |= 2;
    if (gPublishedDirections) gStage = 4;
    return int(gPublishedDirections);
}

// Called serialized as well: a device for the external display that plays sound, for as long as it is there.
extern "C" void erhai_audio_display(const Sm8750PcmTransport *transport, const Sm8750PcmDisplay *display) {
    static IOService *nub;
    static uint32_t shown;
    if (gStage < 3) return;
    if (nub && (!transport || display->generation != shown)) {
        nub->terminate(kIOServiceRequired | kIOServiceSynchronous);
        OSSafeReleaseNULL(nub);
    }
    if (!transport || nub) return;
    char uid[24];
    snprintf(uid, sizeof uid, "%s-%04x-%08x", display->vendor, display->product, display->serial);
    nub = publishDevice({transport, false, true, "sm8750-audio-dp", uid, *display->name ? display->name : "DisplayPort", display->vendor});
    shown = display->generation;
}
