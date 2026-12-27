// SPDX-License-Identifier: BSD-2-Clause-Patent
// One ADSP client services the speaker, the microphones and the external display and dispatches their graph and data replies.
// Portable AudioReach encoders, sequencing and completion tracking are from Sm8750Audio.
#include <IOKit/IOService.h>
#include <IOKit/IOMessage.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <kern/thread.h>
#include <LogLine.h>
#include "Hardware.h"
#include "HardwareJobs.h"
#include "AudioRecovery.h"
#include "AudioPcm.h"
#include "CapturePipeline.h"
#include "Playback.h"
#include "OutputVolume.h"
#include "SpeakerRoute.h"
#include "TouchRotation.h"
#include "../../common/privilege/CallerPrivilege.h"
#include "AudioSequence.h"
#include "Sm8750Gpr.h"
#include "Sm8750AdspContract.h"
#include "Sm8750DpClient.h"
#include "Sm8750PowerContract.h"
extern "C" void erhai_adsp_irq_counters(uint64_t *irqs,uint64_t *wakeups,uint64_t *fallbacks);
namespace {
using namespace erhai;
constexpr unsigned queueSize=40, spfPauseMs=500;
constexpr const char *speakerRotationKey="erhai-speaker-rotation";
static_assert(slots*periodBytes<=pcmDirectionBytes,"periods must fit their actual mapping");
IOService *service;
IOLock *lock;
Sm8750AdspChannel *channel;
struct Message { uint8_t bytes[GPR_MAX_PACKET]; unsigned size; uint64_t rxTime; };
RxRing<Message,queueSize> rx;
uint64_t rxOversize;
DspLink link;
unsigned volume=100;
uint32_t speakerDegrees;
bool wakeup, mute, available, inputAvailable, servicePublished;
// This predicate is shared with a free worker function, not IOService's PM state.
bool gChannelRegistrationComplete;
GprSpfProbe probe;
uint64_t probeDeadline, probeSentAt;
DspSession dsp;

void wake() {
    wakeup=true;
    IOLockWakeup(lock,&wakeup,true);
}
void linkState(void *,int state) {
    IOLockLock(lock);
    const bool changed=link.state(state);
    wake(); IOLockUnlock(lock);
    if(changed) IOLog("ErhaiAudio: adsp_apps link callback up=%d\n",state);
}
void receive(void *,const uint8_t *data,uint32_t size) {
    const uint64_t rxTime=mach_absolute_time();
    IOLockLock(lock);
    Message *m=size>GPR_MAX_PACKET?nullptr:rx.reserve();
    if(size>GPR_MAX_PACKET) ++rxOversize;
    if(m) { m->size=size; m->rxTime=rxTime; memcpy(m->bytes,data,size); rx.commit(); }
    wake(); IOLockUnlock(lock);
}
void control(void *,int level,int muted) {
    IOLockLock(lock);
    if(level>=0) volume=level>100?100:level;
    if(muted>=0) mute=muted;
    const uint32_t gainQ15=mute?0u:uint32_t(erhai_output_volume_q15(int(volume)));
    IOLockUnlock(lock);
    if(service) service->setProperty("PlaybackGainQ15",gainQ15,32);
}
unsigned capture(void *,int16_t *stereo,unsigned count) {
    IOLockLock(lock);
    unsigned n=inputAvailable ? erhaicapture::popLocked(stereo,count) : 0;
    IOLockUnlock(lock);
    return n;
}
void inputControl(void *,int level,int muted) {
    IOLockLock(lock);
    erhaicapture::controlLocked(level,muted);
    IOLockUnlock(lock);
}
void publishReady(bool out,bool input) {
    IOLockLock(lock);
    bool outChanged=available!=out, inputChanged=inputAvailable!=input;
    available=out; inputAvailable=input;
    IOLockUnlock(lock);
    if(!outChanged && !inputChanged) return;
    if(outChanged) service->setProperty("PlaybackTransportReady",out?kOSBooleanTrue:kOSBooleanFalse);
    if(inputChanged) service->setProperty("CaptureTransportReady",input?kOSBooleanTrue:kOSBooleanFalse);
    if(!servicePublished && (out || input)) { servicePublished=true; service->registerService(); }
    service->messageClients(kIOMessageServicePropertyChange);
}
struct Env {
    static constexpr uint32_t kIova=pcmIova;
    static constexpr unsigned kWindow=pcmDirectionBytes;
    static void lock() { IOLockLock(::lock); }
    static void unlock() { IOLockUnlock(::lock); }
    static void sleep(void *event) { IOLockSleep(::lock,event,THREAD_UNINT); }
    static void wakeup(void *event) { IOLockWakeup(::lock,event,false); }
    static int send(const uint8_t *bytes,unsigned size) { return sm8750_adsp_send(channel,bytes,size); }
    static void property(const char *name,uint32_t value) { service->setProperty(name,value,32); }
    static void property(const char *name,uint64_t value) { service->setProperty(name,value,64); }
    static void property(const char *name,bool value) { service->setProperty(name,value?kOSBooleanTrue:kOSBooleanFalse); }
    template<class... A> static void log(const char *format,A... a) { erhai_log::logf("ErhaiAudio: ",format,a...); }
    static void irqs(uint64_t (&counters)[3]) { erhai_adsp_irq_counters(&counters[0],&counters[1],&counters[2]); }
    static uint64_t nowUs() { return nowNs()/1000; }
    static void *at(unsigned offset) { return pcmAt(offset); }
    static void clean(void *address,unsigned bytes) { dmaClean(address,bytes); }
};

int ampsOnJob(void *context) { return runHardwareAction(ampsOn,context); }
int ampsOffJob(void *context) { return runHardwareAction(ampsOff,context); }
struct Speaker {
    static constexpr const char *kName="speaker", *kTag="", *kProperties="Playback";
    static constexpr uint32_t kTokens=0, kPort=AR_PORT_DATA;
    static constexpr unsigned kOffset=0;
    Amplifiers amps;
    bool clockHeld=false, acquiring=false, releasing=false;   // the TDM's clock at PRM

    bool usable() const { return true; }
    bool probe() {
        if(amps.probeAtOpen()) {
            amps.probed(ampsProbe());
            service->setProperty("PlaybackAmplifiers",amps.ready?"ready":"probe failed; probed again at the next open");
        }
        return amps.ready;
    }
    bool prepare() {
        if(!preparePlaybackHardware()) {
            IOLog("ErhaiAudio: playback hardware preparation failed\n");
            service->setProperty("PlaybackStartupPhase","hardware preparation failed; tried again at the next open");
            return false;
        }
        return probe();
    }
    void release() { releasePlaybackHardware(); }
    void plan(ArPlaybackPlan &p) {
        ar_speaker_defaults(&p);
        p.sink_on=ampsOnJob; p.sink_off=ampsOffJob;
    }
    const ArStep *steps(bool cleanup,unsigned *count) {
        if(cleanup) return ar_speaker_steps(count);
        const bool hold=!sm8750power::llccIslandReady();
        acquiring=!clockHeld && hold;
        releasing=clockHeld && !hold;
        return ar_speaker_steps_held(clockHeld?1:0,hold?1:0,count);
    }
    void closed(const ArSeq &seq,bool uncertain) {
        if(acquiring && seq.done>=1 && !seq.dsp_down) {
            clockHeld=true;
            service->setProperty("PlaybackPRMHeldForIsland",kOSBooleanTrue);
            IOLog("ErhaiAudio: holding TDM PRM clock across closes (LLCC ISLAND1 not reserved)\n");
        }
        if(releasing && !seq.undo_errors && !seq.dsp_down) {
            clockHeld=false;
            service->setProperty("PlaybackPRMHeldForIsland",kOSBooleanFalse);
        }
        acquiring=releasing=false;
        amps.closed(seq);
        if(uncertain) clockHeld=false;   // the cleanup at the next open releases it
        if(!clockHeld) releasePlaybackHardware();
    }
    void cleaned() { clockHeld=false; }
    void lost() { clockHeld=acquiring=releasing=false; }
    unsigned fill(void *slot,const Sm8750OutputSink &sink,uint64_t hostTime) {
        // The device's stereo goes into the slot's second half and is spread from the front: each frame is read before it is overwritten.
        auto *dst=static_cast<int16_t *>(slot), *stereo=dst+2*periodFrames;
        const unsigned pulled=sink.pull(sink.context,stereo,periodFrames,hostTime);
        const unsigned n=pulled<periodFrames?pulled:periodFrames;
        IOLockLock(lock);
        const int32_t gain=mute?0:erhai_output_volume_q15(int(volume));
        IOLockUnlock(lock);
        const unsigned *route=erhai_speaker_route_for(__atomic_load_n(&speakerDegrees,__ATOMIC_ACQUIRE));
        for(unsigned j=0;j<n;++j,dst+=4)
            erhai_speaker_frame(dst,erhai_output_scale_sample(stereo[2*j],gain),erhai_output_scale_sample(stereo[2*j+1],gain),route);
        return n;
    }
};

// What Sm8750Dp said last, under the lock.
IOService *displayPort;
Sm8750DpSound sound;
Sm8750PcmDisplay display;
void askDisplayPort(Sm8750DpDisplayOp op,bool on);
struct Display {
    static constexpr const char *kName="display", *kTag="display ", *kProperties="DisplayPlayback";
    static constexpr uint32_t kTokens=0x40000000, kPort=AR_PORT_DATA+2;
    static constexpr unsigned kOffset=2*pcmDirectionBytes;
    static_assert(kOffset+pcmDirectionBytes<=pcmBytes,"the display's window must be mapped");
    bool asked=false;

    bool usable() const { return sound==kSm8750DpSoundReady || sound==kSm8750DpSoundOn; }
    bool prepare() { return preparePcmWindow(); }
    void release() {}
    void plan(ArPlaybackPlan &p) {
        ar_display_defaults(&p);
        p.owner=this; p.sink_on=linkOn; p.sink_off=linkOff;
    }
    const ArStep *steps(bool,unsigned *count) { return ar_display_steps(count); }
    void closed(const ArSeq &,bool) {}
    void cleaned() {}
    void lost() {}
    // The DSP takes 24 bits at the bottom of 32, the HAL's are at the top.
    unsigned fill(void *slot,const Sm8750OutputSink &sink,uint64_t hostTime) {
        const unsigned n=sink.pull(sink.context,slot,periodFrames,hostTime);
        auto *sample=static_cast<int32_t *>(slot);
        for(unsigned i=0;i<2*n;++i) sample[i]>>=8;
        return n;
    }
private:
    static Sm8750DpSound now() {
        IOLockLock(lock);
        const Sm8750DpSound s=sound;
        IOLockUnlock(lock);
        return s;
    }
    // Pending until Sm8750Dp's thread has done it and said so.
    static int linkOn(void *owner) {
        auto *self=static_cast<Display *>(owner);
        const Sm8750DpSound s=now();
        if(s==kSm8750DpSoundOn) return 0;
        if(s!=kSm8750DpSoundReady) return -1;
        if(!self->asked) askDisplayPort(kSm8750DpSoundRun,self->asked=true);
        return ArLocalPending;
    }
    static int linkOff(void *owner) {
        auto *self=static_cast<Display *>(owner);
        if(self->asked) askDisplayPort(kSm8750DpSoundRun,self->asked=false);
        return now()==kSm8750DpSoundOn?ArLocalPending:0;
    }
};

Playback<Env,Speaker> speakerPlayback;
Playback<Env,Display> displayPlayback;

void running(void *,int out,int input) {
    IOLockLock(lock);
    speakerPlayback.requestLocked(out);
    erhaicapture::requestLocked(input);
    wake(); IOLockUnlock(lock);
}
unsigned play(void *,const int16_t *,unsigned count) {
    IOLockLock(lock);
    speakerPlayback.dropLocked(count);
    IOLockUnlock(lock);
    return 0;
}
void bindOutput(void *,const Sm8750OutputSink *sink) { speakerPlayback.bind(sink); }
const Sm8750PcmTransport transport={"Erhai AudioReach",nullptr,periodFrames*depth,240u*4u,
                                    running,play,capture,control,inputControl,bindOutput};
void displayRunning(void *,int out,int) {
    IOLockLock(lock);
    displayPlayback.requestLocked(out);
    wake(); IOLockUnlock(lock);
}
void bindDisplayOutput(void *,const Sm8750OutputSink *sink) { displayPlayback.bind(sink); }
const Sm8750PcmTransport displayTransport={"Erhai AudioReach DisplayPort",nullptr,periodFrames*depth,0,
                                           displayRunning,nullptr,nullptr,nullptr,nullptr,bindDisplayOutput};

// Sm8750Dp's thread. The link and its clock stay up until this returned: the DSP's graph closes first.
void soundChanged(void *,Sm8750DpSound to,const Sm8750DpDisplay *shown) {
    IOLockLock(lock);
    const bool was=sound!=kSm8750DpSoundNone, is=to!=kSm8750DpSoundNone;
    sound=to;
    if(is && !was) {
        ++display.generation;
        display.product=shown->product;
        display.serial=shown->serial;
        strlcpy(display.vendor,shown->vendor,sizeof display.vendor);
        strlcpy(display.name,shown->name,sizeof display.name);
    }
    wake();
    if(!displayPlayback.route.usable()) {
        // Linux waits as long for its audio driver (dp_display.c, msm_dp_display_audio_notify_disable).
        uint64_t deadline;
        clock_interval_to_deadline(5000,kMillisecondScale,&deadline);
        while(displayPlayback.open &&
              IOLockSleepDeadline(lock,&displayPlayback.open,deadline,THREAD_UNINT)!=THREAD_TIMED_OUT) {}
    }
    IOLockUnlock(lock);
    if(is!=was) service->messageClients(kIOMessageServicePropertyChange);
}
void askDisplayPort(Sm8750DpDisplayOp op,bool on) {
    static constexpr Sm8750DpSoundClient client={soundChanged};
    Sm8750DpDisplayRequest request={};
    request.size=sizeof request;
    request.version=kSm8750DpDisplayVersion;
    request.op=op;
    request.on=on;
    request.soundClient=&client;
    displayPort->callPlatformFunction(kSm8750DpDisplayFunction,false,&request,nullptr,nullptr,nullptr);
}
bool displayPortFound(void *,void *,IOService *found,IONotifier *) {
    if(!displayPort) {
        found->retain();
        displayPort=found;
        askDisplayPort(kSm8750DpAttachSound,false);
    }
    return true;
}
void packet(const Message &m) {
    if(probe.state!=SpfReady) {
        const unsigned replies=probe.answers+probe.errors+probe.ignored;
        const int result=gpr_spf_receive(&probe,m.bytes,m.size);
        if(probe.state==SpfIdle) probeDeadline=probeSentAt+spfPauseMs;
        if(!replies || result==SpfIsReady) {
            GprPacket packet={};
            const int decoded=gpr_decode(m.bytes,m.size,&packet);
            IOLog("ErhaiAudio: SPF rx decode %d result %d opcode %#x token %u dst_port %#x status %#x\n",
                  decoded,result,packet.opcode,packet.token,packet.dst_port,probe.last_status);
        }
        return;
    }
    ArAnswer answer={};
    int kind=ar_parse(m.bytes,m.size,&answer);
    if(answer.src_domain!=GPR_DOMAIN_ADSP || answer.dst_domain!=GPR_DOMAIN_APPS) return;
    speakerPlayback.packet(m.bytes,m.size,m.rxTime,answer,kind);
    displayPlayback.packet(m.bytes,m.size,m.rxTime,answer,kind);
    erhaicapture::packet(m.bytes,m.size,answer,kind);
}
void worker(void *,wait_result_t) {
    service->setProperty("PlaybackStartupPhase","waiting for channel registration");
    IOLog("ErhaiAudio: playback worker entered\n");
    IOLockLock(lock);
    while (!gChannelRegistrationComplete)
        IOLockSleep(lock,&gChannelRegistrationComplete,THREAD_UNINT);
    bool registered = channel != nullptr;
    IOLockUnlock(lock);
    IOLog("ErhaiAudio: initialization gate released, channel registered=%d\n",registered);
    if (!registered) {
        IOLockFree(lock);
        lock = nullptr;
        return;
    }
    uint64_t periodTicks;
    nanoseconds_to_absolutetime(uint64_t(periodFrames)*1000000000ULL/48000ULL,&periodTicks);
    service->setProperty("PlaybackStartupPhase","waiting for channel up");
    const bool captureResources=erhaicapture::initialize(service,lock,channel,wake);
    bool spfAnnounced=false;
    uint64_t dspCheck=0, droppedSeen=0;
    Sm8750AdspHealth health={};
    for(;;) {
        Message m;
        bool has;
        DspLink seen;
        uint64_t dropped;
        IOLockLock(lock);
        has=rx.pop(m); seen=link; dropped=rx.dropped+rxOversize;
        IOLockUnlock(lock);
        if(dropped!=droppedSeen) {
            droppedSeen=dropped;
            service->setProperty("AdspReceiveDropped",dropped,64);
        }
        const uint64_t now=nowMs();
        if(now>=dspCheck) { sm8750_adsp_health(&health); dspCheck=now+100; }
        const unsigned events=dsp.observe(seen,health.fatal_reports,health.fatal!=0);
        if(events&DspSession::Lost) {
            IOLog("ErhaiAudio: DSP state lost (channel %s, fatal reports %u%s): graphs unwound, rebuilt on the next link\n",
                  seen.up?"up":"down",health.fatal_reports,health.fatal?", fatal now":"");
            speakerPlayback.lost();
            displayPlayback.lost();
            erhaicapture::disconnect(true);
            service->setProperty("PlaybackStartupPhase","waiting for the DSP to come back");
            service->setProperty("CaptureStartupPhase","waiting for the DSP to come back");
        }
        if(events&DspSession::Back) {
            IOLog("ErhaiAudio: adsp_apps link up: probing SPF\n");
            gpr_spf_init(&probe,GPR_PORT_APM,0);
            probeDeadline=0; spfAnnounced=false;
            speakerPlayback.back();
            displayPlayback.back();
            erhaicapture::reconnect();
            service->setProperty("PlaybackStartupPhase","probing SPF");
        }
        if(has) packet(m);
        if(!dsp.down && probe.state!=SpfReady && now>=probeDeadline) {
            if(probe.state==SpfWaiting) gpr_spf_timeout(&probe);
            uint8_t message[GPR_HEADER_BYTES];
            const unsigned bytes=gpr_spf_next(&probe,message);
            if(bytes) {
                const int result=sm8750_adsp_send(channel,message,bytes);
                if(probe.queries==1) {
                    IOLog("ErhaiAudio: first SPF enqueue rc %d token %u port %#x bytes %u\n",result,probe.token,probe.port,bytes);
                    service->setProperty("PlaybackFirstSpfEnqueueResult",uint64_t(uint32_t(result)),32);
                }
                service->setProperty("PlaybackSpfQueries",probe.queries,32);
                if(result) gpr_spf_timeout(&probe);
                probeSentAt=now;
                probeDeadline=now+(result?spfPauseMs:answerMs);
            }
        }
        if(!dsp.down && !spfAnnounced && probe.state==SpfReady) {
            spfAnnounced=true;
            if(captureResources) service->setProperty("CaptureStartupPhase","idle");
            const bool amplifiers=speakerPlayback.route.probe();
            service->setProperty("PlaybackStartupPhase","ready");
            IOLog("ErhaiAudio: AudioReach transports ready (amplifiers %s)\n",amplifiers?"ready":"probed again at the next open");
        }
        const bool ready=!dsp.down && spfAnnounced;
        speakerPlayback.run(now,ready,!erhaicapture::commandPending() && !displayPlayback.commandPending(),periodTicks);
        displayPlayback.run(now,ready,!erhaicapture::commandPending() && !speakerPlayback.commandPending(),periodTicks);
        if(probe.state==SpfReady || erhaicapture::active())
            erhaicapture::advance(now,!speakerPlayback.commandPending() && !displayPlayback.commandPending());
        publishReady(ready,ready && erhaicapture::usable());
        IOLockLock(lock);
        // Run a pending new open after its previous graph has finished unwinding.
        bool needStart=(available && (speakerPlayback.wantsStartLocked() || displayPlayback.wantsStartLocked())) ||
                       (inputAvailable && !erhaicapture::active() && erhaicapture::needsStartLocked());
        if(!wakeup && !rx.count && !needStart) {
            const bool active=speakerPlayback.active() || displayPlayback.active() || erhaicapture::active();
            if(active || (link.up && !dsp.down && probe.state!=SpfReady)) {
                const unsigned waitMs=active?10:100;
                const uint64_t sleepStart=nowMs();
                uint64_t deadline;
                clock_interval_to_deadline(waitMs,kMillisecondScale,&deadline);
                IOLockSleepDeadline(lock,&wakeup,deadline,THREAD_UNINT);
                const uint64_t wokeAt=nowMs();
                if(wokeAt>sleepStart+waitMs+1500) {
                    const uint64_t slept=wokeAt-sleepStart;
                    speakerPlayback.slept(slept);
                    displayPlayback.slept(slept);
                    if(probeDeadline) probeDeadline+=slept;
                }
            } else IOLockSleep(lock,&wakeup,THREAD_UNINT);
        }
        wakeup=false; IOLockUnlock(lock);
    }
}
}
extern "C" const Sm8750PcmTransport *sm8750_pcm_dsp() {
    if(!lock) return nullptr;
    IOLockLock(lock); bool ready=available||inputAvailable; IOLockUnlock(lock);
    return ready?&transport:nullptr;
}
extern "C" const Sm8750PcmTransport *sm8750_pcm_display(Sm8750PcmDisplay *shown) {
    if(!lock) return nullptr;
    IOLockLock(lock);
    *shown=display;
    const bool there=sound!=kSm8750DpSoundNone;
    IOLockUnlock(lock);
    return there?&displayTransport:nullptr;
}
class ErhaiAudio : public IOService {
    OSDeclareDefaultStructors(ErhaiAudio);
public:
    IOReturn setProperties(OSObject *properties) override {
        auto *dict=OSDynamicCast(OSDictionary,properties);
        auto *value=dict?dict->getObject(speakerRotationKey):nullptr;
        if(!value) return IOService::setProperties(properties);
        auto *number=OSDynamicCast(OSNumber,value);
        if(!number || dict->getCount()!=1) return kIOReturnBadArgument;
        if(callerPrivilege(current_task())==CallerPrivilege::None) return kIOReturnNotPrivileged;
        const uint64_t degrees=number->unsigned64BitValue();
        if(degrees>270 || !pat_valid(uint32_t(degrees))) return kIOReturnBadArgument;
        lockForArbitration();
        const bool published=setProperty(speakerRotationKey,degrees,32);
        if(published) __atomic_store_n(&speakerDegrees,uint32_t(degrees),__ATOMIC_RELEASE);
        unlockForArbitration();
        return published?kIOReturnSuccess:kIOReturnNoMemory;
    }
    bool start(IOService *provider) override {
        if(!IOService::start(provider)||service) return false;
        lock=IOLockAlloc(); if(!lock) return false;
        static const Sm8750AdspClient client={linkState,receive};
        service=this;
        setProperty("PlaybackStartupPhase","starting worker");
        setProperty("PlaybackTransportReady",kOSBooleanFalse);
        setProperty("CaptureTransportReady",kOSBooleanFalse);
        setProperty("PlaybackGainQ15",uint64_t(erhai_output_volume_q15(int(volume))),32);
        thread_t th=THREAD_NULL;
        if(kernel_thread_start(worker,nullptr,&th)!=KERN_SUCCESS) {
            service=nullptr; IOLockFree(lock); lock=nullptr;
            return false;
        }
        thread_deallocate(th);
        // The contract may notify synchronously and retains registered clients for the boot.
        Sm8750AdspChannel *registered=sm8750_adsp_channel("adsp_apps",GPR_MAX_PACKET,16,0,&client,nullptr);
        if(registered) retain();
        IOLockLock(lock);
        channel=registered; gChannelRegistrationComplete=true;
        IOLockWakeup(lock,&gChannelRegistrationComplete,true);
        IOLockUnlock(lock);
        if(!registered) return false;
        if(OSDictionary *match=serviceMatching(kSm8750DpClass)) {
            addMatchingNotification(gIOPublishNotification,match,displayPortFound,nullptr);
            match->release();
        }
        return true;
    }
};
OSDefineMetaClassAndStructors(ErhaiAudio,IOService)
