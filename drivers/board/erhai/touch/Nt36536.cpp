// SPDX-License-Identifier: BSD-2-Clause-Patent
// HID integration derived from ErhaiTouch, copyright 2026 Leo Zhang and macOS-DroidVM contributors.
// Origin: lenzhang/UniXNU-xiaomipad8pro@ba3f4c833e93e47a319d8a6668f6b2baf06d4311 (native touch screen and injection).
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMessage.h>
#include <IOKit/IONotifier.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
// Shared IRQ dispatcher: lenzhang/UniXNU-xiaomipad8pro@3365412ecd7bfe63fd7a7c83e309a25c8bec6119.
// IRQ and recovery facts: linux-sm8750@91cf63eb6f80c6dec942f7bdc95cb6b031677387,
// arch/arm64/boot/dts/qcom/sm8750-erhai.dts and drivers/input/touchscreen/nt36536.
#include "../../../common/tlmm/Sm8750TlmmIrq.h"
#include "../../../common/privilege/CallerPrivilege.h"
#include <Sm8750BoardServices.h>
#include <Sm8750DisplayFollow.h>
#include <Sm8750DpuSteady.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/hid/IOHIDDevice.h>
#include <IOKit/hidevent/IOHIDEventService.h>
#include <IOKit/hidsystem/IOHIDParameter.h>
#include <IOKit/hidsystem/IOLLEvent.h>
#include <IOKit/IOLib.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#include <sys/sysctl.h>
#include <sys/vnode.h>
#include <sys/proc.h>
#include <libkern/crypto/sha2.h>
#include "ErhaiBoard.h"
#include "TouchFirmware.h"
#include "TouchWake.h"
#include "TouchRotation.h"
#include "TouchScreen.h"
#include "TouchInject.h"
#include "TouchSpi.h"
#include "Nt36536Protocol.h"
#include "PenEvents.h"

using namespace erhai;
using namespace erhaitouch;
using namespace sm8750touch;

#define PEN_IN_USE "ErhaiPenInUse"
extern "C" void sm8750_cpu_input_boost(void);
extern "C" void sm8750_cpu_key_boost(void);
extern "C" void sm8750_gpu_input_boost(void);
extern "C" void sm8750_gpu_key_boost(void);
extern "C" void sm8750_display_input(void);   // the panel leaves the 30 Hz of a still picture (Sm8750Dpu)

static_assert(erhai::height == sm8750touchboard::panel_width && erhai::width == sm8750touchboard::panel_height,
              "NT36536 sensor axes must match board.toml panel active size");

namespace {
bool hasDirection(const Pin &pin, bool out) {
    const uint32_t ctl = pin.regs[0];
    return !(ctl & (0xfu << 2)) && bool(ctl & (1u << 9)) == out &&
           (!(ctl & (1u << 11)) || (ctl & (1u << 12)));
}

void logPin(const Pin &pin, unsigned n, const char *name) {
    if (!pin.map) {
        IOLog("ErhaiTouch: %s GPIO%u unmapped\n", name, n);
        return;
    }
    const uint32_t ctl = pin.regs[0], io = pin.regs[1];
    IOLog("ErhaiTouch: %s GPIO%u ctl=%08x (was %08x) mux=%u oe=%u io=%08x in=%u out=%u\n",
          name, n, ctl, pin.control, (ctl >> 2) & 0xf, (ctl >> 9) & 1, io, io & 1, (io >> 1) & 1);
}

uint64_t nowMs() {
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000000;
}

uint32_t bootArgU32(const char *name, uint32_t fallback) {
    uint32_t value = fallback;
    return PE_parse_boot_argn(name, &value, sizeof(value)) ? value : fallback;
}

IOBufferMemoryDescriptor *loadImage() {
    auto ctx = vfs_context_kernel();
    vnode_t file = nullptr;
    if (vnode_lookup(firmwarePath, 0, &file, ctx)) return nullptr;
    auto *buf = IOBufferMemoryDescriptor::withCapacity(imageSize, kIODirectionNone);
    bool ok = false;
    if (buf && vnode_isreg(file)) {
        int residual = imageSize;
        auto *data = static_cast<char *>(buf->getBytesNoCopy());
        int err = vn_rdwr(UIO_READ, file, data, imageSize, 0, UIO_SYSSPACE, 0,
                          vfs_context_ucred(ctx), &residual, kernproc);
        if (!err && !residual) {
            SHA256_CTX sha;
            uint8_t hash[32];
            SHA256_Init(&sha);
            SHA256_Update(&sha, data, imageSize);
            SHA256_Final(hash, &sha);
            ok = memcmp(hash, digest, sizeof(hash)) == 0;
        }
    }
    vnode_put(file);
    if (!ok) OSSafeReleaseNULL(buf);
    return buf;
}
}

// The pen as the driver of a graphics tablet presents one. IOHIDEventDriver's digitizer events lose the pressure and the tilt in
// WindowServer (SkyLight, EventTranslator::hidevent_to_nxevent_translation reads the pressure as an integer of 0 or 1), but an
// NXEventExt inside a vendor event of this usage, IOHIDSystem::postEvent's form, is taken as the event itself.
class ErhaiPenService : public IOHIDEventService {
    OSDeclareDefaultStructors(ErhaiPenService)
    static constexpr uint32_t kPageAppleVendor = 0xff00, kUsageNXEvent = 0x17;   // AppleHIDUsageTables.h
    static constexpr uint16_t kVendorId = 0x1af4, kTabletId = 0x5055;
    static constexpr uint16_t kGeneralStylus = 0x0802;   // Wacom's transducer code, by which Qt knows a stylus (qnsview_tablet.mm)
    uint32_t modifiers = 0;
    uint32_t clickMs = 500;   // EV_DCLICKTIME, until the double-click speed of System Settings arrives

protected:
    bool handleStart(IOService *provider) override;
    OSString *getTransport() override { return OSDynamicCast(OSString, getProperty(kIOHIDTransportKey)); }
    OSString *getProduct() override { return OSDynamicCast(OSString, getProperty(kIOHIDProductKey)); }
    OSArray *getDeviceUsagePairs() override { return OSDynamicCast(OSArray, getProperty(kIOHIDDeviceUsagePairsKey)); }

public:
    IOReturn setSystemProperties(OSDictionary *properties) override;
    uint32_t doubleClickMs() const { return __atomic_load_n(&clickMs, __ATOMIC_RELAXED); }
    void post(const erhaitouch::stylus::PenEvent &pen);
};
OSDefineMetaClassAndStructors(ErhaiPenService, IOHIDEventService)

bool ErhaiPenService::handleStart(IOService *provider) {
    if (!IOHIDEventService::handleStart(provider)) return false;
    OSDictionary *pair = OSDictionary::withCapacity(2);
    OSNumber *page = OSNumber::withNumber(kPageAppleVendor, 32), *usage = OSNumber::withNumber(kUsageNXEvent, 32);
    const OSObject *first = pair;
    OSArray *pairs = nullptr;
    if (pair && page && usage && pair->setObject(kIOHIDDeviceUsagePageKey, page) && pair->setObject(kIOHIDDeviceUsageKey, usage))
        pairs = OSArray::withObjects(&first, 1);
    // The event system sends the modifier keys to a service that asks for them, as IOHIDSystem does: an NXEventExt carries its own.
    const bool ok = pairs && setProperty(kIOHIDDeviceUsagePairsKey, pairs) && setProperty(kIOHIDServiceGlobalModifiersUsageKey, 1, 32) &&
                    setProperty(kIOHIDTransportKey, "SPI") && setProperty(kIOHIDProductKey, "NT36536 Active Pen") &&
                    setProperty(kIOHIDBuiltInKey, true);
    OSSafeReleaseNULL(pairs);
    OSSafeReleaseNULL(usage);
    OSSafeReleaseNULL(page);
    OSSafeReleaseNULL(pair);
    return ok;
}

IOReturn ErhaiPenService::setSystemProperties(OSDictionary *properties) {
    if (properties) {
        if (auto *flags = OSDynamicCast(OSNumber, properties->getObject(kIOHIDKeyboardGlobalModifiersKey)))
            __atomic_store_n(&modifiers, flags->unsigned32BitValue(), __ATOMIC_RELAXED);
        if (auto *ns = OSDynamicCast(OSNumber, properties->getObject(kIOHIDClickTimeKey)))
            __atomic_store_n(&clickMs, uint32_t(ns->unsigned64BitValue() / 1000000), __ATOMIC_RELAXED);
    }
    return IOHIDEventService::setSystemProperties(properties);
}

void ErhaiPenService::post(const erhaitouch::stylus::PenEvent &pen) {
    using namespace erhaitouch::stylus;
    const PenAxes &axes = pen.sample.axes;
    const uint16_t device = pen.eraser ? 2 : 1;
    const uint64_t now = mach_absolute_time();
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(now, &ns);

    NXEventExt out{};
    NXEventData &data = out.payload.data;
    out.payload.time = ns;
    out.payload.flags = SInt32(__atomic_load_n(&modifiers, __ATOMIC_RELAXED));
    out.payload.service_id = getRegistryEntryID();
    if (pen.kind == PenEvent::Enter || pen.kind == PenEvent::Leave) {
        out.payload.type = NX_TABLETPROXIMITY;
        out.extension.flags = NX_EVENT_EXTENSION_LOCATION_INVALID;
        data.proximity.vendorID = kVendorId;
        data.proximity.tabletID = kTabletId;
        data.proximity.pointerID = data.proximity.deviceID = device;
        data.proximity.vendorPointerType = kGeneralStylus;
        data.proximity.uniqueID = data.proximity.pointerSerialNumber = 1;
        data.proximity.capabilityMask = NX_TABLET_CAPABILITY_DEVICEIDMASK | NX_TABLET_CAPABILITY_ABSXMASK |
            NX_TABLET_CAPABILITY_ABSYMASK | NX_TABLET_CAPABILITY_BUTTONSMASK | NX_TABLET_CAPABILITY_TILTXMASK |
            NX_TABLET_CAPABILITY_TILTYMASK | NX_TABLET_CAPABILITY_PRESSUREMASK;
        data.proximity.pointerType = pen.eraser ? NX_TABLET_POINTER_ERASER : NX_TABLET_POINTER_PEN;
        data.proximity.enterProximity = pen.kind == PenEvent::Enter;
    } else {
        NXTabletPointData point{};
        point.x = pen.sample.point.x;
        point.y = pen.sample.point.y;
        point.buttons = (axes.flags & kTip ? NX_TABLET_BUTTON_PENTIPMASK : 0) |
                        (axes.flags & kBarrel ? NX_TABLET_BUTTON_PENLOWERSIDEMASK : 0);
        point.pressure = UInt16(axes.pressure * 65535 / kPressureMax);
        // The full range is the pen's; y grows away from the user, unlike the panel's.
        point.tilt.x = SInt16(axes.tiltX * 32767 / kTiltMax);
        point.tilt.y = SInt16(-axes.tiltY * 32767 / kTiltMax);
        point.deviceID = device;
        out.payload.location.x = SInt32(unitFloat(uint32_t(pen.sample.point.x), kXMax));
        out.payload.location.y = SInt32(unitFloat(uint32_t(pen.sample.point.y), kYMax));
        out.extension.flags = NX_EVENT_EXTENSION_LOCATION_TYPE_FLOAT | NX_EVENT_EXTENSION_LOCATION_DEVICE_SCALED;
        if (pen.kind == PenEvent::Down || pen.kind == PenEvent::Up) {
            const bool press = pen.kind == PenEvent::Down;
            out.payload.type = pen.right ? (press ? NX_RMOUSEDOWN : NX_RMOUSEUP) : (press ? NX_LMOUSEDOWN : NX_LMOUSEUP);
            data.mouse.eventNum = SInt16(pen.press);
            data.mouse.click = pen.clicks;
            data.mouse.pressure = UInt8(point.pressure ? max(point.pressure >> 8, 1) : 0);
            data.mouse.buttonNumber = pen.right;
            data.mouse.subType = NX_SUBTYPE_TABLET_POINT;
            data.mouse.tablet.point = point;
        } else {
            out.payload.type = pen.kind == PenEvent::Move ? NX_MOUSEMOVED : pen.right ? NX_RMOUSEDRAGGED : NX_LMOUSEDRAGGED;
            data.mouseMove.subType = NX_SUBTYPE_TABLET_POINT;
            data.mouseMove.tablet.point = point;
        }
    }
    IOHIDEvent *event = IOHIDEvent::vendorDefinedEvent(now, kPageAppleVendor, kUsageNXEvent, 0,
                                                       reinterpret_cast<UInt8 *>(&out), sizeof(out));
    if (!event) return;
    dispatchEvent(event);
    event->release();
}

class ErhaiTouchHID : public IOService {
    OSDeclareDefaultStructors(ErhaiTouchHID)
    SpiBus spi{};
    // From the trim reads, for the log of a failed one.
    touch_spi_levels busLevels{};
    Pin interrupt{};
    sm8750tlmm::Pin irqPin{};
    IOBufferMemoryDescriptor *firmware = nullptr;
    IONotifier *sleepNotifier = nullptr;
    void *pendingSleepRef = nullptr;
    volatile uint32_t stopping = 0, running = 0;
    volatile uint32_t systemAsleep = 0;
    bool configured = false, wide = false, recoveryPending = false;
    uint8_t bootFwVer = 0;
    TouchWakeMachine wakeState{};
    uint32_t publishedWakes = ~0u, publishedReloads = ~0u, publishedSkips = ~0u;
    bool publishedAsleep = false;
    sm8750display::Follow displayFollow{}, hallFollow{SM8750_KEYBOARD_SERVICE, "erhai-keyboard-hall"};   // 0: the cover is closed
    static void irqThread(void *context, wait_result_t);
    static void sleepChanged(void *context, int);
    static void displayPublished(void *context, IOService *display);
    static IOReturn sleepWakeEntry(void *target, void *, UInt32 type, IOService *, void *argument, vm_size_t);
    IOWorkLoop *pollLoop = nullptr;
    IOTimerEventSource *pollTimer = nullptr;
    bool pollAdded = false;
    bool shouldSleep() const {
        return displayFollow.dark() || hallFollow.dark() || __atomic_load_n(&systemAsleep, __ATOMIC_ACQUIRE) != 0;
    }
    bool irqHwArmed() const { return interrupt.regs && (interrupt.regs[2] & sm8750irq::tlmm::kCfgEnable) != 0; }
    void ackPendingSleep();
    bool checkFirmwareAlive();
    bool reloadCascadeFirmware();
    uint32_t serviceStep();
    void waitWorker(volatile uint32_t *event, uint32_t seen, uint32_t waitMs);
    static void pollTick(OSObject *owner, IOTimerEventSource *timer);
    uint64_t edges = 0;
    uint32_t badChecksums = 0, watchdogReports = 0;
    PatRotation rotation{};
    bool contactsDown = false;
    ErhaiPenService *pen=nullptr;
    erhaitouch::stylus::PenTracker penTracker{};
    erhaitouch::stylus::PenRange penRange{};
    uint32_t penWanted=0;
    uint8_t penApplied=0;
    bool penKnown=false;
    uint32_t penAngle=0;
    uint64_t spiReadCount = 0, spiReadTotalUs = 0;
    uint32_t spiReadMaxUs = 0;
    uint64_t penFrames = 0;
    uint32_t penReleases = 0, penIdFrames = 0, penBadChecksums = 0;

    // Native multi-touch screen and dev-only injection
    // (lenzhang/UniXNU-xiaomipad8pro@ba3f4c833e93e47a319d8a6668f6b2baf06d4311, 8 ms frame step).
    bool injectEnabled = false;
    static constexpr uint32_t injectPeriodMs = 8;
    TouchScreen screen{"ErhaiTouch", "NT36536 Touch Screen", "ErhaiTouchScreen"};

    // Dev-only touch frame injection (allocated dynamically when erhai-touch-inject=1).
    IOLock *injectLock = nullptr;
    InjectScript *injectNext = nullptr, *injectPlay = nullptr;
    volatile uint32_t injectPending = 0;
    uint32_t injectPlayed = 0, injectRefused = 0;
    char injectStatus[160] = "none";

    bool applyPenScan(){return applyPenScan(uint8_t(__atomic_load_n(&penWanted,__ATOMIC_ACQUIRE)));}
    bool applyPenScan(uint8_t wanted){
        if(!penKnown)__atomic_store_n(&penApplied,erhaitouch::stylus::kPenTypeOff,__ATOMIC_RELAXED);
        const uint8_t current=__atomic_load_n(&penApplied,__ATOMIC_RELAXED);
        if(current && current!=wanted)releasePen();
        // Stock nvt_enable_pen_mode sends the target 0x7f sub-command directly in one transaction.
        const bool ok=erhaitouch::stylus::scanModeCommand(wanted,
            [&](uint16_t command){nt36536_write_word(&spi,NT36536_HOST_COMMAND,command,2);},
            [&](){uint8_t value;nt36536_read(&spi,NT36536_HOST_COMMAND,&value,1);return value;},
            [](unsigned ms){IOSleep(ms);});
        penKnown=true;
        const uint8_t applied=ok?wanted:current;
        if(ok)__atomic_store_n(&penApplied,applied,__ATOMIC_RELAXED);
        setProperty("ErhaiPenType",uint64_t(applied),32);
        setProperty("ErhaiPenScanError",!ok);
        if(!applied)releasePen();
        return ok;
    }
    bool releasePen(){
        penRange.near=false;
        return penTracker.leave([this](const erhaitouch::stylus::PenEvent &e){if(pen)pen->post(e);});
    }
    void movePen(const erhaitouch::stylus::PenSample &sensor){
        if(!penRange.near)penAngle=__atomic_load_n(&rotation.requested,__ATOMIC_RELAXED);
        penRange.frame(nowMs());
        __atomic_add_fetch(&penFrames,1u,__ATOMIC_RELAXED);
        if(!pen)return;
        if(sensor.axes.flags & (erhaitouch::stylus::kTip | erhaitouch::stylus::kBarrel | erhaitouch::stylus::kEraser)) {
            sm8750_cpu_input_boost();sm8750_gpu_input_boost();
        } else {
            sm8750_cpu_key_boost();sm8750_gpu_key_boost();
        }
        sm8750_display_input();
        penTracker.frame(erhaitouch::stylus::mapPen(sensor,penAngle),penRange.lastMs,pen->doubleClickMs(),
                         [this](const erhaitouch::stylus::PenEvent &e){pen->post(e);});
    }
    static bool eventServicePublished(void *target, void *, IOService *service, IONotifier *);
    void publishNativeProps();
    void processContacts(const InjectPoint *pts, unsigned count);
    void cancelAllTouches();
    void playInject();
    void kickWorker() {
        if (irqPin.ok) sm8750irq::kick(&irqPin.s->gen[irqPin.slot]);
        else if (pollAdded && pollTimer && !__atomic_load_n(&stopping, __ATOMIC_ACQUIRE))
            pollTimer->setTimeoutMS(1);
    }
    IOReturn requestRotation(uint64_t degrees);
    static bool readFailed(const char *stage, const uint8_t *data, size_t length) {
        char hex[3*38 + 1]{};
        size_t used = 0;
        for (size_t n = 0; n < length && used + 3 < sizeof(hex); ++n)
            used += snprintf(hex + used, sizeof(hex) - used, "%02x ", data[n]);
        IOLog("ErhaiTouch: %s failed, raw RX %s\n", stage, hex);
        return false;
    }
    void dumpPins() const {
        constexpr const char *names[] = {"MISO","MOSI","CLK","CS"};
        for (unsigned n = 0; n < 4; ++n) logPin(spi.pin[n], miso + n, names[n]);
        logPin(interrupt, irq, "IRQ");
        Pin reset{};
        reset.open(panelReset, true);
        logPin(reset, panelReset, "panel RESET_N");
        OSSafeReleaseNULL(reset.map);
    }
    bool download(const uint8_t *image);
    bool report();
    void releaseBus();

public:
    void nativeStatus(char *out, size_t size);
    void injectStatusLine(char *out, size_t size);
    int injectWrite(const char *text, unsigned len);
    IOReturn setProperties(OSObject *properties) override;
    IOReturn callPlatformFunction(const OSSymbol *name, bool wait, void *p1, void *p2,
                                  void *p3, void *p4) override;
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
};
OSDefineMetaClassAndStructors(ErhaiTouchHID, IOService)

namespace {
ErhaiTouchHID *volatile gTouch = nullptr;
struct sysctl_oid gOidTouchNative{}, gOidTouchInject{};
bool gRegisteredNative = false, gRegisteredInject = false;

int sysctlTouchNative(struct sysctl_oid *, void *, int, struct sysctl_req *req) {
    ErhaiTouchHID *t = __atomic_load_n(&gTouch, __ATOMIC_ACQUIRE);
    if (!t) return ENOENT;
    char line[768];
    t->nativeStatus(line, sizeof(line));
    return SYSCTL_OUT(req, line, strlen(line) + 1);
}

int sysctlTouchInject(struct sysctl_oid *, void *, int, struct sysctl_req *req) {
    ErhaiTouchHID *t = __atomic_load_n(&gTouch, __ATOMIC_ACQUIRE);
    if (!t) return ENOENT;
    char line[320];
    t->injectStatusLine(line, sizeof(line));
    int e = SYSCTL_OUT(req, line, strlen(line) + 1);
    if (e || !req->newptr) return e;
    const size_t len = req->newlen;
    if (!len || len >= kInjectMaxText) return EINVAL;
    char *text = static_cast<char *>(IOMallocZeroData(kInjectMaxText));
    if (!text) return ENOMEM;
    e = SYSCTL_IN(req, text, len);
    if (!e) e = t->injectWrite(text, unsigned(len));
    IOFreeData(text, kInjectMaxText);
    return e;
}

void registerOid(struct sysctl_oid &oid, const char *name, int kind,
                 int (*handler)(struct sysctl_oid *, void *, int, struct sysctl_req *), const char *descr) {
    oid = {};
    oid.oid_parent = &sysctl__machdep_children;
    oid.oid_number = OID_AUTO;
    oid.oid_kind = kind;
    oid.oid_name = name;
    oid.oid_handler = handler;
    oid.oid_fmt = "A";
    oid.oid_descr = descr;
    oid.oid_version = SYSCTL_OID_VERSION;
    sysctl_register_oid(&oid);
}

void registerTouchSysctls(ErhaiTouchHID *t, bool inject) {
    __atomic_store_n(&gTouch, t, __ATOMIC_RELEASE);
    if (!gRegisteredNative) {
        registerOid(gOidTouchNative, "erhai_touch_native",
                    int(CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED | CTLFLAG_OID2), sysctlTouchNative,
                    "ErhaiTouch native touch screen status");
        gRegisteredNative = true;
    }
    if (inject && !gRegisteredInject) {
        registerOid(gOidTouchInject, "erhai_touch_inject",
                    int(CTLTYPE_STRING | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_OID2), sysctlTouchInject,
                    "DEV ONLY (erhai-touch-inject=1): root writes a keyframe touch script");
        gRegisteredInject = true;
    }
}

void unregisterTouchSysctls() {
    __atomic_store_n(&gTouch, nullptr, __ATOMIC_RELEASE);
    if (gRegisteredInject) { sysctl_unregister_oid(&gOidTouchInject); gRegisteredInject = false; }
    if (gRegisteredNative) { sysctl_unregister_oid(&gOidTouchNative); gRegisteredNative = false; }
}
}  // namespace

void ErhaiTouchHID::publishNativeProps() {
    char uuid[40]{};
    bool published = false;
    if (screen.lock) {
        IOLockLock(screen.lock);
        strlcpy(uuid, screen.uuid.uuid, sizeof(uuid));
        published = screen.device != nullptr;
        IOLockUnlock(screen.lock);
    }
    setProperty("ErhaiTouchNativePublished", published);
    setProperty("ErhaiTouchNativeDriver", screen.eventDriver);
    setProperty("ErhaiTouchNativeDisplayUUID", uuid[0] ? uuid : "none");
    setProperty("ErhaiTouchNativeUUIDOnService", uint64_t(screen.uuidOnService >= 0 ? screen.uuidOnService : 0), 32);
    setProperty("ErhaiTouchNativeDisplayIntegrated", screen.displayIntegrated == 1);
    setProperty("ErhaiTouchNativeBuiltIn", screen.builtIn == 1);
    setProperty("ErhaiTouchNativeCollectionDispatch", screen.collection == 1);
    setProperty("ErhaiTouchNativeReports", uint64_t(screen.router.reports), 64);
    setProperty("ErhaiTouchNativeSent", uint64_t(__atomic_load_n(&screen.sent, __ATOMIC_RELAXED)), 64);
    setProperty("ErhaiTouchNativeErrors", uint64_t(__atomic_load_n(&screen.errors, __ATOMIC_RELAXED)), 64);
    setProperty("ErhaiTouchNativeDowns", uint64_t(screen.router.downs), 64);
    setProperty("ErhaiTouchNativeUps", uint64_t(screen.router.ups), 64);
    setProperty("ErhaiTouchNativeCancels", uint64_t(screen.router.cancels), 64);
    setProperty("ErhaiTouchNativePalms", uint64_t(screen.router.palms), 64);
    setProperty("ErhaiTouchNativeMaxFingers", uint64_t(screen.router.maxFingers), 64);
    setProperty("ErhaiTouchInjectEnabled", injectEnabled);
    if (injectEnabled) {
        setProperty("ErhaiTouchInjectPlayed", uint64_t(injectPlayed), 64);
        setProperty("ErhaiTouchInjectRefused", uint64_t(injectRefused), 64);
        setProperty("ErhaiTouchInjectStatus", injectStatus);
    }
}

bool ErhaiTouchHID::eventServicePublished(void *target, void *, IOService *service, IONotifier *) {
    auto *self = static_cast<ErhaiTouchHID *>(target);
    if (self->screen.adopt(service)) self->publishNativeProps();
    return true;
}

void ErhaiTouchHID::displayPublished(void *context, IOService *display) {
    auto *self = static_cast<ErhaiTouchHID *>(context);
    if (!self || __atomic_load_n(&self->stopping, __ATOMIC_ACQUIRE)) return;
    if (self->screen.displayed(display)) self->kickWorker();
}

void ErhaiTouchHID::nativeStatus(char *out, size_t size) {
    char uuid[40]{};
    bool published = false;
    if (screen.lock) {
        IOLockLock(screen.lock);
        strlcpy(uuid, screen.uuid.uuid, sizeof(uuid));
        published = screen.device != nullptr;
        IOLockUnlock(screen.lock);
    }
    snprintf(out, size,
             "published=%u driver=%s dispint=%d builtin=%d collection=%d usage=%#x/%#x "
             "uuid=%s uuidservice=%d reports=%u sent=%u errors=%u dropped=%u "
             "downs=%u ups=%u cancels=%u palms=%u full=%u maxfingers=%u "
             "phase=%u wakes=%u reloads=%u skips=%u drained=%u "
             "irqlive=%u irqarmed=%u irqlatched=%u gpiolvl=%u intrcfg=%#x edges=%llu badcsum=%u "
             "pentype=%u penframes=%llu penrel=%u penf0=%u penbad=%u pengap=%u penlost=%u",
             published ? 1u : 0u, screen.eventDriver, screen.displayIntegrated, screen.builtIn, screen.collection,
             screen.usagePage, screen.usage, uuid[0] ? uuid : "none", screen.uuidOnService,
             screen.router.reports,
             __atomic_load_n(&screen.sent, __ATOMIC_RELAXED), __atomic_load_n(&screen.errors, __ATOMIC_RELAXED),
             __atomic_load_n(&screen.dropped, __ATOMIC_RELAXED), screen.router.downs, screen.router.ups,
             screen.router.cancels, screen.router.palms, screen.router.full, screen.router.maxFingers,
             unsigned(wakeState.phase), wakeState.wakes, wakeState.reloads,
             wakeState.aliveSkips, wakeState.drainedFrames,
             irqPin.live() ? 1u : 0u, irqHwArmed() ? 1u : 0u,
             (irqPin.ok && irqPin.latched()) ? 1u : 0u,
             interrupt.regs ? (interrupt.regs[1] & 1u) : 0u,
             interrupt.regs ? interrupt.regs[2] : 0u,
             (unsigned long long)edges, badChecksums,
             unsigned(__atomic_load_n(&penApplied, __ATOMIC_RELAXED)),
             (unsigned long long)__atomic_load_n(&penFrames, __ATOMIC_RELAXED),
             __atomic_load_n(&penReleases, __ATOMIC_RELAXED),
             __atomic_load_n(&penIdFrames, __ATOMIC_RELAXED),
             __atomic_load_n(&penBadChecksums, __ATOMIC_RELAXED), penRange.longestGapMs, penRange.lost);
}

void ErhaiTouchHID::injectStatusLine(char *out, size_t size) {
    snprintf(out, size, "inject=%u period_ms=%u played=%u refused=%u last=\"%s\"",
             injectEnabled ? 1u : 0u, injectPeriodMs, injectPlayed, injectRefused, injectStatus);
}

int ErhaiTouchHID::injectWrite(const char *text, unsigned len) {
    if (!injectEnabled || !injectLock || !injectNext || !irqPin.ok) return ENOTSUP;
    IOLockLock(injectLock);
    const unsigned err = injectParse(text, len, sm8750touchboard::panel_width, sm8750touchboard::panel_height, *injectNext);
    if (!err) __atomic_store_n(&injectPending, 1u, __ATOMIC_RELEASE);
    const unsigned segments = injectNext->count, ms = injectNext->totalMs;
    IOLockUnlock(injectLock);
    if (err) {
        snprintf(injectStatus, sizeof(injectStatus), "parse error at char %u", err);
        return EINVAL;
    }
    IOLog("ErhaiTouch: inject queued %u segments (%u ms)\n", segments, ms);
    kickWorker();
    return 0;
}

void ErhaiTouchHID::cancelAllTouches() {
    contactsDown = false;
    if (screen.cancel()) publishNativeProps();
}

void ErhaiTouchHID::processContacts(const InjectPoint *pts, unsigned count) {
    unsigned mask = 0;
    NativeContact nc[10];
    unsigned outCount = 0;
    for (unsigned i = 0; i < count && outCount < 10; ++i) {
        const unsigned id = pts[i].id;
        if (!id || id > 10 || (mask & (1u << (id - 1)))) continue;
        mask |= 1u << (id - 1);
        nc[outCount++] = NativeContact{uint8_t(id), pts[i].palm, pts[i].px, pts[i].py};
    }
    contactsDown = outCount != 0;
    if (penRange.near) {
        if (screen.hold(outCount)) publishNativeProps();
        return;
    }
    if (outCount) { sm8750_cpu_input_boost(); sm8750_gpu_input_boost(); sm8750_display_input(); }
    if (screen.update(nc, outCount, height, width)) publishNativeProps();
}

void ErhaiTouchHID::playInject() {
    IOLockLock(injectLock);
    *injectPlay = *injectNext;
    __atomic_store_n(&injectPending, 0u, __ATOMIC_RELEASE);
    IOLockUnlock(injectLock);

    const char *why = (shouldSleep() || wakeState.asleep()) ? "display asleep or cover closed"
                    : (recoveryPending || wakeState.reloading()) ? "firmware recovery pending"
                    : wakeState.phase != WakePhase::Active ? "touch wake state not active"
                    : (irqPin.live() && !irqHwArmed()) ? "touch GPIO162 interrupt not armed"
                    : !screen.device ? "native touch screen not published"
                    : contactsDown ? "a finger is on the panel"
                    : !nativeIdle(screen.router) ? "a touch is active" : nullptr;
    if (why) {
        ++injectRefused;
        snprintf(injectStatus, sizeof(injectStatus), "refused %u: %s", injectRefused, why);
        publishNativeProps();
        IOLog("ErhaiTouch: inject %s\n", injectStatus);
        return;
    }

    const InjectScript &sc = *injectPlay;
    const uint32_t downsBefore = screen.router.downs, upsBefore = screen.router.ups;
    const uint32_t cancelsBefore = screen.router.cancels;
    const uint32_t sentBefore = __atomic_load_n(&screen.sent, __ATOMIC_RELAXED);
    const uint64_t t0 = nowMs();
    uint32_t frames = 0;
    InjectPoint pts[kInjectMaxContacts], first[kInjectMaxContacts];
    unsigned firstCount = 0;
    uint64_t moveAbs = 0;
    for (uint32_t t = 0;; t += injectPeriodMs) {
        if (__atomic_load_n(&stopping, __ATOMIC_ACQUIRE)) break;
        if (t > sc.totalMs) t = sc.totalMs;
        const unsigned n = injectAt(sc, t, pts);
        if (!frames) {
            firstCount = n;
            memcpy(first, pts, sizeof(InjectPoint) * n);
        } else if (!moveAbs && n && n == firstCount) {
            for (unsigned j = 0; j < n; ++j)
                if (pts[j].px != first[j].px || pts[j].py != first[j].py) { moveAbs = mach_absolute_time(); break; }
        }
        unsigned fingers = 0;
        for (unsigned j = 0; j < n; ++j) {
            if (!pts[j].pen) { pts[fingers++] = pts[j]; continue; }
            using namespace erhaitouch::stylus;
            movePen({{kPanelH - 1 - 10 * pts[j].py, 10 * pts[j].px},
                     {uint8_t(pts[j].pressure ? kTip : 0), pts[j].pressure, 0, 0}});
        }
        if (penRange.expire(nowMs())) releasePen();
        processContacts(pts, fingers);
        ++frames;
        if (t >= sc.totalMs) break;
        // Pace synthetic keyframes to script timestamps (lenzhang/UniXNU-xiaomipad8pro@ba3f4c8).
        const uint64_t due = t0 + t + injectPeriodMs, cur = nowMs();
        if (due > cur) IOSleep(uint32_t(due - cur));
    }
    // Ensure every injected finger lifts cleanly after the final segment (lenzhang/UniXNU-xiaomipad8pro@ba3f4c8).
    for (unsigned k = 0; k < 4 && (contactsDown || !nativeIdle(screen.router)); ++k) {
        if (__atomic_load_n(&stopping, __ATOMIC_ACQUIRE)) break;
        IOSleep(injectPeriodMs);
        processContacts(nullptr, 0);
        ++frames;
    }
    ++injectPlayed;
    // move_abs: mach_absolute_time() just before the first frame whose contacts moved from the script's first frame went to HID
    // (0: nothing moved), the start of a touch-to-display latency sample (userland/bench touchlat).
    snprintf(injectStatus, sizeof(injectStatus),
             "played %u: %u frames in %llu ms; reports=%u downs=%u ups=%u cancels=%u move_abs=%llu",
             injectPlayed, frames, (unsigned long long)(nowMs() - t0),
             __atomic_load_n(&screen.sent, __ATOMIC_RELAXED) - sentBefore,
             screen.router.downs - downsBefore, screen.router.ups - upsBefore, screen.router.cancels - cancelsBefore,
             (unsigned long long)moveAbs);
    publishNativeProps();
    IOLog("ErhaiTouch: inject %s\n", injectStatus);
}

IOReturn ErhaiTouchHID::requestRotation(uint64_t degrees) {
    if (degrees > 270 || !pat_valid(degrees)) return kIOReturnBadArgument;
    lockForArbitration();
    bool published = setProperty(PAT_PROPERTY, degrees, 32);
    if (published) pat_request(&rotation, degrees);
    unlockForArbitration();
    return published ? kIOReturnSuccess : kIOReturnNoMemory;
}

IOReturn ErhaiTouchHID::setProperties(OSObject *properties) {
    auto *dict = OSDynamicCast(OSDictionary, properties);
    if(dict && dict->getObject("ErhaiPenType")){
        auto *type=OSDynamicCast(OSNumber,dict->getObject("ErhaiPenType"));
        if(!type || dict->getCount()!=1)return kIOReturnBadArgument;
        const uint64_t v=type->unsigned64BitValue();
        if(v>erhaitouch::stylus::kPenTypeMax)return kIOReturnBadArgument;
        if(callerPrivilege(current_task())==CallerPrivilege::None)return kIOReturnNotPrivileged;
        __atomic_store_n(&penWanted,uint32_t(v),__ATOMIC_RELEASE);
        kickWorker();
        return kIOReturnSuccess;
    }
    // ErhaiPen says when the pen is in hand. Its scan needs the panel at 120 Hz: a still picture leaves it there meanwhile, and
    // erhai-panel-rate, which hears of it here, takes it there.
    if(auto *inUse=OSDynamicCast(OSBoolean,dict ? dict->getObject(PEN_IN_USE) : nullptr)){
        if(dict->getCount()!=1)return kIOReturnBadArgument;
        if(callerPrivilege(current_task())==CallerPrivilege::None)return kIOReturnNotPrivileged;
        setProperty(PEN_IN_USE,inUse);
        OSDictionary *match=serviceMatching("Sm8750Dpu");
        IOService *display=match ? copyMatchingService(match) : nullptr;
        OSSafeReleaseNULL(match);
        if(display)display->callPlatformFunction(kSm8750DpuSteadyFunction,false,reinterpret_cast<void *>(uintptr_t(inUse->isTrue())),nullptr,nullptr,nullptr);
        OSSafeReleaseNULL(display);
        messageClients(kIOMessageServicePropertyChange,const_cast<char *>(PEN_IN_USE));
        return kIOReturnSuccess;
    }
    auto *value = dict ? dict->getObject(PAT_PROPERTY) : nullptr;
    if (!value) return IOService::setProperties(properties);
    auto *number = OSDynamicCast(OSNumber, value);
    if (!number || dict->getCount() != 1) return kIOReturnBadArgument;
    if (callerPrivilege(current_task()) == CallerPrivilege::None) return kIOReturnNotPrivileged;
    return requestRotation(number->unsigned64BitValue());
}

IOReturn ErhaiTouchHID::callPlatformFunction(const OSSymbol *name, bool wait, void *p1, void *p2,
                                             void *p3, void *p4) {
    if (name && name->isEqualTo(PAT_FUNCTION)) return requestRotation(reinterpret_cast<uintptr_t>(p1));
    return IOService::callPlatformFunction(name, wait, p1, p2, p3, p4);
}

bool ErhaiTouchHID::download(const uint8_t *image) {
    // The active GOP panel owns the rails and the shared reset GPIO (nt36536.c msleep(500)).
    IOSleep(NT36536_SETTLE_MS);
    const uint64_t dlStartMs = nowMs();
    if (__atomic_load_n(&stopping, __ATOMIC_ACQUIRE) || shouldSleep()) return false;
    nt36536_trim trim;
    const bool known = nt36536_read_trim(&spi, &trim, &busLevels);
    const uint8_t *id = trim.id;
    IOLog("ErhaiTouch: trim %02x %02x %02x %02x %02x %02x\n", id[0],id[1],id[2],id[3],id[4],id[5]);
    if (!known) {
        IOLog("ErhaiTouch: trim prefix RX %02x %02x; GPIO48..51 high mask=%x low mask=%x output mismatch=%x\n",
              trim.address_rx, trim.dummy_rx, busLevels.high, busLevels.low, busLevels.mismatched);
        return false;
    }
    nt36536_reply reply;
    if (const char *failed = nt36536_load(&spi, image, &reply)) return readFailed(failed, reply.bytes, reply.length);
    const uint8_t *info = reply.bytes;
    bootFwVer = info[0];
    wide = nt36536_wide_contacts(info);
    IOLog("ErhaiTouch: firmware %02x, %u-bit coordinates (%llu ms)\n",
          info[0], wide ? 16 : 12, (unsigned long long)(nowMs() - dlStartMs));
    IOSleep(35);
    nt36536_write_word(&spi,NT36536_HOST_COMMAND,0x017b,2);
    uint8_t state = 0xff;
    for (unsigned n=0; n<10; ++n) { IOSleep(10); nt36536_read(&spi,NT36536_HOST_COMMAND,&state,1); if (!state) {penKnown=false;applyPenScan();return true;} }
    return readFailed("pen mailbox", &state, 1);
}

bool ErhaiTouchHID::report() {
    uint8_t frame[120];
    // Touch contacts + checksum occupy bytes 0..64; read the 120-byte tail only while pen scan is active.
    const bool penActive = __atomic_load_n(&penApplied, __ATOMIC_RELAXED) != 0;
    const unsigned frameBytes = penActive ? sizeof(frame) : NT36536_TOUCH_BYTES;
    const uint64_t t0 = mach_absolute_time();
    nt36536_read(&spi, NT36536_REPORT, frame, frameBytes);
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time() - t0, &ns);
    const uint32_t readUs = uint32_t(ns / 1000);
    ++spiReadCount;
    spiReadTotalUs += readUs;
    if (readUs > spiReadMaxUs) spiReadMaxUs = readUs;
    if (spiReadCount == 1 || (spiReadCount & 63u) == 0) {
        setProperty("TouchSpiReadMeanUs", uint64_t(spiReadTotalUs / spiReadCount), 32);
        setProperty("TouchSpiReadMaxUs", uint64_t(spiReadMaxUs), 32);
    }
    watchdogReports = nt36536_watchdog_report(frame) ? watchdogReports + 1 : 0;
    if (nt36536_recovery_report(frame) || watchdogReports >= NT36536_WATCHDOG_REPORTS) {
        watchdogReports = 0;
        recoveryPending = true;
        releasePen();
        cancelAllTouches();
        return false;
    }
    // Validate the 65-byte touch half before parsing fingers or pen (yzddmr6/linux-sm8750@e87020348141
    // drivers/input/touchscreen/nt36536/nt36536.c:892-898, 1006).
    if (!nt36536_touch_checksum_ok(frame)) {
        ++badChecksums;
        return true;
    }
    if(penActive){
        const uint8_t penId = frame[65];
        erhaitouch::stylus::PenSample sample;
        const auto kind = erhaitouch::stylus::decodePen(frame, sizeof(frame), sample);
        if (kind == erhaitouch::stylus::PenDecode::Sample) {
            movePen(sample);
        } else if (kind == erhaitouch::stylus::PenDecode::Release) {
            if (releasePen()) __atomic_add_fetch(&penReleases, 1u, __ATOMIC_RELAXED);
        } else if (penId == 0xf0) {
            __atomic_add_fetch(&penIdFrames, 1u, __ATOMIC_RELAXED);
        } else if (penId == 0x01) {
            __atomic_add_fetch(&penBadChecksums, 1u, __ATOMIC_RELAXED);
        }
    }
    nt36536_contact contacts[NT36536_MAX_CONTACTS];
    InjectPoint pts[NT36536_MAX_CONTACTS];
    const unsigned count = nt36536_contacts(frame, wide, width, height, contacts);
    for (unsigned i = 0; i < count; ++i) pts[i] = InjectPoint{contacts[i].id, false, contacts[i].x, contacts[i].y};
    processContacts(pts, count);
    return true;
}

void ErhaiTouchHID::sleepChanged(void *context, int) {
    auto *t = static_cast<ErhaiTouchHID *>(context);
    if (!__atomic_load_n(&t->stopping, __ATOMIC_ACQUIRE)) t->kickWorker();
}

IOReturn ErhaiTouchHID::sleepWakeEntry(void *target, void *, UInt32 type, IOService *, void *argument, vm_size_t) {
    auto *self = static_cast<ErhaiTouchHID *>(target);
    auto *note = static_cast<IOPowerStateChangeNotification *>(argument);
    if (__atomic_load_n(&self->stopping, __ATOMIC_ACQUIRE)) return kIOReturnSuccess;
    switch (type) {
    case kIOMessageSystemWillSleep:
        __atomic_store_n(&self->systemAsleep, 1u, __ATOMIC_RELEASE);
        if ((self->irqPin.ok || self->pollAdded) && self->screen.lock && note && note->powerRef) {
            IOLockLock(self->screen.lock);
            void *stale = self->pendingSleepRef;
            self->pendingSleepRef = note->powerRef;
            IOLockUnlock(self->screen.lock);
            if (stale) acknowledgeSleepWakeNotification(stale);
            // ErhaiPump.cpp kSleepAckUs: allow up to 5 s for the worker to park SPI before s2idle.
            note->returnValue = 5000000;
        }
        self->kickWorker();
        break;
    case kIOMessageSystemWillNotSleep:
    case kIOMessageSystemHasPoweredOn:
        __atomic_store_n(&self->systemAsleep, 0u, __ATOMIC_RELEASE);
        self->kickWorker();
        break;
    default:
        break;
    }
    return kIOReturnSuccess;
}

void ErhaiTouchHID::ackPendingSleep() {
    if (!screen.lock) return;
    IOLockLock(screen.lock);
    void *ref = pendingSleepRef;
    pendingSleepRef = nullptr;
    IOLockUnlock(screen.lock);
    if (ref) acknowledgeSleepWakeNotification(ref);
}

bool ErhaiTouchHID::checkFirmwareAlive() {
    uint8_t resetState = 0;
    nt36536_read(&spi, NT36536_RESET_STATE, &resetState, 1);
    uint8_t fwPair[2]{};
    nt36536_read(&spi, NT36536_FIRMWARE_INFO, fwPair, sizeof(fwPair));
    return nt36536_running(resetState, fwPair[0], fwPair[1], bootFwVer);
}

bool ErhaiTouchHID::reloadCascadeFirmware() {
    IOBufferMemoryDescriptor *owned = nullptr;
    IOBufferMemoryDescriptor *img = firmware;
    if (!img) img = owned = loadImage();
    const bool ok = img && download(static_cast<const uint8_t *>(img->getBytesNoCopy()));
    OSSafeReleaseNULL(owned);
    if (ok && irqPin.ok) irqPin.clear();
    recoveryPending = !ok;
    setProperty("TouchRecoveryFailed", !ok);
    IOLog("ErhaiTouch: cascade firmware reload %s\n", ok ? "succeeded" : "failed");
    return ok;
}

// Both execution paths serialize SPI transfers on their sole worker through TouchWakeMachine.
uint32_t ErhaiTouchHID::serviceStep() {
    if (screen.sync(this)) publishNativeProps();
    if (penRange.expire(nowMs())) releasePen();
    struct Ops {
        ErhaiTouchHID *self;
        void onSleep() {
            if (self->irqPin.ok) self->irqPin.mask();
            self->releasePen();
            self->cancelAllTouches();
            self->ackPendingSleep();
        }
        void syncPen() {
            uint32_t want = __atomic_load_n(&self->penWanted, __ATOMIC_ACQUIRE);
            const uint8_t applied = __atomic_load_n(&self->penApplied, __ATOMIC_RELAXED);
            if (!self->penKnown || want != applied) {
                if (!self->applyPenScan(uint8_t(want))) {
                    const uint32_t current = __atomic_load_n(&self->penApplied, __ATOMIC_RELAXED);
                    __atomic_compare_exchange_n(&self->penWanted, &want, current, false,
                                                __ATOMIC_RELEASE, __ATOMIC_RELAXED);
                }
            }
        }
        bool checkFirmwareAlive() { return self->checkFirmwareAlive(); }
        bool reloadFirmware() { return self->reloadCascadeFirmware(); }
        bool irqLatched() { return self->irqPin.latched(); }
        void maskAndClearIrq() {
            self->irqPin.mask();
            self->irqPin.clear();
        }
        void armIrq() {
            if (self->irqPin.live()) self->irqPin.arm();
        }
        bool readFrame() {
            ++self->edges;
            return self->report();
        }
    } ops{this};

    if (recoveryPending) wakeState.requestRecovery();
    const uint32_t waitMs = wakeState.step(ops, shouldSleep(), irqPin.live());
    recoveryPending = wakeState.forceReload;
    const bool asleepNow = wakeState.asleep();
    if (asleepNow != publishedAsleep || wakeState.wakes != publishedWakes ||
        wakeState.reloads != publishedReloads || wakeState.aliveSkips != publishedSkips) {
        publishedAsleep = asleepNow;
        publishedWakes = wakeState.wakes;
        publishedReloads = wakeState.reloads;
        publishedSkips = wakeState.aliveSkips;
        setProperty("TouchDisplayAsleep", asleepNow);
        setProperty("TouchWakeCount", uint64_t(wakeState.wakes), 32);
        setProperty("TouchWakeReloads", uint64_t(wakeState.reloads), 32);
        setProperty("TouchWakeAliveSkips", uint64_t(wakeState.aliveSkips), 32);
        setProperty("TouchIrqLive", irqPin.live());
        setProperty("TouchIrqArmed", irqHwArmed());
    }
    return penRange.waitMs(nowMs(), waitMs);
}

void ErhaiTouchHID::pollTick(OSObject *owner, IOTimerEventSource *timer) {
    auto *dev = static_cast<ErhaiTouchHID *>(owner);
    if (__atomic_load_n(&dev->stopping, __ATOMIC_ACQUIRE)) return;
    const uint32_t waitMs = dev->serviceStep();
    if (!__atomic_load_n(&dev->stopping, __ATOMIC_ACQUIRE) && !dev->shouldSleep()) {
        const uint32_t nextMs = dev->wakeState.forceReload ? waitMs : kDrainYieldMs;
        timer->setTimeoutMS(nextMs ? nextMs : kDrainYieldMs);
    }
}

void ErhaiTouchHID::waitWorker(volatile uint32_t *event, uint32_t seen, uint32_t waitMs) {
    if (__atomic_load_n(&stopping, __ATOMIC_ACQUIRE) ||
        sm8750irq::generation(event) != seen ||
        screen.uuid.hasPending() ||
        (!shouldSleep() && irqHwArmed() && irqPin.latched()) ||
        (injectEnabled && __atomic_load_n(&injectPending, __ATOMIC_ACQUIRE)))
        return;
    const uint32_t clampedMs = waitMs ? waitMs : 1u;
    // Sm8750Irq.h waitFor: 1/8 leeway on intervals >= 20 ms for kernel timer coalescing.
    const uint32_t leewayMs = clampedMs >= kFallbackPollMs ? clampedMs / 8u : 0u;
    uint64_t waitAbs = 0, leewayAbs = 0;
    nanoseconds_to_absolutetime(uint64_t(clampedMs) * 1000000ULL, &waitAbs);
    nanoseconds_to_absolutetime(uint64_t(leewayMs) * 1000000ULL, &leewayAbs);
    assert_wait_deadline_with_leeway(reinterpret_cast<event_t>(const_cast<uint32_t *>(event)), THREAD_UNINT,
                                     leewayMs ? TIMEOUT_URGENCY_SYS_NORMAL | TIMEOUT_URGENCY_LEEWAY
                                              : TIMEOUT_URGENCY_SYS_NORMAL,
                                     mach_absolute_time() + waitAbs, leewayAbs);
    if (__atomic_load_n(&stopping, __ATOMIC_ACQUIRE) ||
        sm8750irq::generation(event) != seen ||
        screen.uuid.hasPending() ||
        (!shouldSleep() && irqHwArmed() && irqPin.latched()) ||
        (injectEnabled && __atomic_load_n(&injectPending, __ATOMIC_ACQUIRE))) {
        clear_wait(current_thread(), THREAD_AWAKENED);
        return;
    }
    thread_block(THREAD_CONTINUE_NULL);
}

// The shared primary handler masks GPIO162; this thread owns all SPI transfers.
void ErhaiTouchHID::irqThread(void *context, wait_result_t) {
    auto *dev = static_cast<ErhaiTouchHID *>(context);
    auto *event = &dev->irqPin.s->gen[dev->irqPin.slot];
    while (!__atomic_load_n(&dev->stopping, __ATOMIC_ACQUIRE)) {
        const uint32_t seen = sm8750irq::generation(event);
        const uint32_t waitMs = dev->serviceStep();
        if (dev->injectEnabled && __atomic_load_n(&dev->injectPending, __ATOMIC_ACQUIRE)) {
            dev->playInject();
            continue;
        }
        dev->waitWorker(event, seen, waitMs);
    }
    dev->irqPin.mask();
    dev->ackPendingSleep();
    __atomic_store_n(&dev->running, 0u, __ATOMIC_RELEASE);
    thread_terminate(current_thread());
}

void ErhaiTouchHID::releaseBus() {
    unregisterTouchSysctls();
    __atomic_store_n(&stopping, 1u, __ATOMIC_RELEASE);
    displayFollow.stop();
    hallFollow.stop();
    if (sleepNotifier) {
        sleepNotifier->remove();
        sleepNotifier = nullptr;
    }
    if (pollAdded) {
        pollTimer->cancelTimeout();
        pollLoop->removeEventSource(pollTimer);
        pollAdded = false;
    }
    OSSafeReleaseNULL(pollTimer);
    OSSafeReleaseNULL(pollLoop);
    if (irqPin.ok) {
        sm8750irq::kick(&irqPin.s->gen[irqPin.slot]);
        while (__atomic_load_n(&running, __ATOMIC_ACQUIRE)) IOSleep(1);
        irqPin.mask();
        // The shared dispatcher retains its slot storage for the life of the kernel.
        __atomic_store_n(&irqPin.s->gpio1[irqPin.slot], 0u, __ATOMIC_RELEASE);
        __atomic_fetch_and(&irqPin.s->claimed, ~(1u << irqPin.slot), __ATOMIC_RELEASE);
        irqPin.ok = false;
    }
    ackPendingSleep();
    OSSafeReleaseNULL(firmware);
    cancelAllTouches();
    screen.close();
    if (injectLock) { IOLockFree(injectLock); injectLock = nullptr; }
    if (injectNext) { IOFreeData(injectNext, sizeof(InjectScript)); injectNext = nullptr; }
    if (injectPlay) { IOFreeData(injectPlay, sizeof(InjectScript)); injectPlay = nullptr; }
    if(pen){releasePen();pen->terminate(kIOServiceSynchronous);pen->release();pen=nullptr;}
    if (configured) {
        // INTR_CFG stays masked: an enabled pin without a slot would hold the line that the other drivers share.
        interrupt.regs[0]=interrupt.control;
        for (auto &pin : spi.pin) pin.restore();
        configured=false;
    }
    OSSafeReleaseNULL(interrupt.map);
    for (auto &pin : spi.pin) OSSafeReleaseNULL(pin.map);
}

bool ErhaiTouchHID::start(IOService *provider) {
    injectEnabled = bootArgU32("erhai-touch-inject", 0) != 0;
    spi.setRate(spiMaxHz);

    char why[160]{};
    bool irqOk=false;
    bool ready=interrupt.open(irq);
    for (unsigned i=0; ready && i<4; ++i) ready=spi.open(i,miso+i);
    if (ready) {
        configured=true;
        // Claim the GPIO mux as inputs, preload CS inactive first, then enable outputs.
        for (unsigned i=0; i<4; ++i) {
            spi.pin[i].configure(i%2?1:2,false);
            // GPIO48..51 carry SPI, never an interrupt in this driver.
            spi.pin[i].regs[2] = spi.pin[i].intr & ~0x81u;
        }
        __builtin_arm_dsb(0xf);
        spi.pin[TOUCH_SPI_CS].set(true); spi.pin[TOUCH_SPI_CLK].set(false); spi.pin[TOUCH_SPI_MOSI].set(false);
        spi.pin[TOUCH_SPI_CS].configure(1,true);
        spi.pin[TOUCH_SPI_CLK].configure(2,true);
        spi.pin[TOUCH_SPI_MOSI].configure(1,true);
        interrupt.configure(3,false);
        __builtin_arm_dsb(0xf);
        // This publishes the interrupt table that the keyboard, the charge pump and the pen charger match on. They must not go
        // without because the controller or its firmware file fails below.
        irqOk = irqPin.open("ErhaiTouch", irq, reinterpret_cast<uintptr_t>(interrupt.regs),
                            sm8750irq::tlmm::Trigger::falling, why, sizeof why, false);
        ready = hasDirection(interrupt, false);
        for (unsigned i=0; i<4; ++i) ready &= hasDirection(spi.pin[i], i!=0);
        if (!ready) IOLog("ErhaiTouch: GPIO mux/direction readback failed\n");
    }
    if (ready) {
        firmware = loadImage();
        if (!firmware) IOLog("ErhaiTouch: missing or invalid %s\n", firmwarePath);
        ready = firmware && download(static_cast<const uint8_t *>(firmware->getBytesNoCopy()));
    }
    if (!ready) { dumpPins(); releaseBus(); IOLog("ErhaiTouch: controller startup failed\n"); return false; }
    interrupt.regs[3]=0;
    nativeReset(screen.router);
    setProperty(PAT_PROPERTY, 0ULL, 32);
    setProperty("Built-In",true);
    if (!IOService::start(provider)) { releaseBus(); return false; }
    pen=OSTypeAlloc(ErhaiPenService);
    if(!pen || !pen->init()){OSSafeReleaseNULL(pen);releaseBus();IOService::stop(provider);return false;}
    if(!pen->attach(this)){OSSafeReleaseNULL(pen);releaseBus();IOService::stop(provider);return false;}
    if(!pen->start(this)){pen->detach(this);OSSafeReleaseNULL(pen);releaseBus();IOService::stop(provider);return false;}

    if (!screen.open(eventServicePublished, this)) { releaseBus(); IOService::stop(provider); return false; }

    if (injectEnabled) {
        injectLock = IOLockAlloc();
        injectNext = static_cast<InjectScript *>(IOMallocZeroData(sizeof(InjectScript)));
        injectPlay = static_cast<InjectScript *>(IOMallocZeroData(sizeof(InjectScript)));
        if (!injectLock || !injectNext || !injectPlay) {
            injectEnabled = false;
            IOLog("ErhaiTouch: dev injection allocation failed\n");
        }
    }

    registerTouchSysctls(this, irqOk && injectEnabled);
    const bool watchingDisplay = displayFollow.start(&ErhaiTouchHID::sleepChanged, this, &ErhaiTouchHID::displayPublished);
    if (!watchingDisplay) {
        IOLog("ErhaiTouch: failed to watch NativeGopDisplay\n");
    }
    if (!hallFollow.start(&ErhaiTouchHID::sleepChanged, this)) IOLog("ErhaiTouch: failed to watch the keyboard cover\n");
    setName(SM8750_TOUCH_SERVICE);
    if (screen.sync(this)) publishNativeProps();
    if (!screen.device) {
        publishNativeProps();
        if (watchingDisplay) {
            IOLog("ErhaiTouch: waiting for NativeGopDisplay IOMFBUUID before publishing native touch screen\n");
        }
    }
    sleepNotifier = registerSleepWakeInterest(&ErhaiTouchHID::sleepWakeEntry, this);
    if (!irqOk) {
        IOLog("ErhaiTouch: IRQ setup failed: %s; falling back to 2 ms polling\n", why);
        // open() leaves the pin masked with raw-status latching enabled.
        pollLoop = IOWorkLoop::workLoop();
        pollTimer = IOTimerEventSource::timerEventSource(this, pollTick);
        pollAdded = pollLoop && pollTimer && pollLoop->addEventSource(pollTimer) == kIOReturnSuccess;
        if (!pollAdded) {
            IOLog("ErhaiTouch: polling worker setup failed\n");
            releaseBus(); IOService::stop(provider); return false;
        }
        pollTimer->setTimeoutMS(kDrainYieldMs);
        registerService();
        return true;
    }
    thread_t worker = nullptr;
    running = 1;
    if (kernel_thread_start(irqThread, this, &worker) != KERN_SUCCESS) {
        running = 0;
        releaseBus(); IOService::stop(provider); return false;
    }
    thread_deallocate(worker);
    registerService();
    return true;
}
void ErhaiTouchHID::stop(IOService *provider) {
    releaseBus();
    IOService::stop(provider);
}
