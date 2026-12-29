// SPDX-License-Identifier: BSD-2-Clause-Patent
// The charge pump driver. One kernel thread at the highest fixed priority owns the SUPERVOOC session of the two
// SC8547A (PumpSession.h), their two software I2C buses (Sm8750TlmmPins.h) and the primary pump's interrupt line; the charge model in ErhaiPower drives the session through PumpLink.h. The session's
// interrupt handler runs with interrupts masked on the thread's CPU, so the I2C of one frame is never interrupted.
// Hardware reference: linux-sm8750 923afcd8b90b809a1a2925408b03434fe92df3ce, drivers/power/supply/sc8547a.c (the
// threaded interrupt, the suspend), drivers/pinctrl/qcom/pinctrl-sm8750.c and arch/arm64/boot/dts/qcom/sm8750-erhai.dts.
// The D+/D- switch is Sm8750UsbHost's (Sm8750Usbss.h), which lends it to the pump.
#include <IOKit/IOService.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <Sm8750PowerContract.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <kern/clock.h>
#include <machine/machine_routines.h>
#include <mach/thread_act.h>
#include <kern/thread.h>
#include <kern/sched_prim.h>
#include <mach/thread_policy.h>
#include <sys/random.h>
#include <Sm8750TlmmIrq.h>
#include <Sm8750TlmmPins.h>
#include <Sm8750Usbss.h>
#include "PumpSession.h"
#include "ErhaiPumpCpuHold.h"
#include "PumpLink.h"
#include "ErhaiPumpBoard.h"
#include "PumpRegisters.h"
#include "UsbssSwitch.h"

// Sm8750Thermal: the last good reading of a connector thermistor by its name, with its uptime in ms; 0 or negative.
extern "C" int sm8750_thermal_connector(const char *name, int32_t *milliC, uint64_t *atMs);
// Kernel PSCI cpuidle exit-latency hold (sm8750_pm.c / sm8750_pm.h, matched with NativeUfs.cpp).
extern "C" int sm8750_cpuidle_latency_hold(uint32_t max_exit_us);
extern "C" void sm8750_cpuidle_latency_release(int handle);

namespace erhaipump {
namespace {
using erhaipower::PumpFeed;
using erhaipower::PumpPower;
using sm8750i2c::I2cTiming;
using sm8750i2c::kFastModeNs;
using sm8750tlmm::Gpio;
using sm8750tlmm::i2cTiming;
using sm8750tlmm::kCtlConfig;
using sm8750tlmm::kCtlFunction;
using sm8750tlmm::kCtlPullUp;
using Bus = sm8750tlmm::I2cBus;

constexpr uint8_t kRxDataDone = 0x02;     // the RX status byte (0x2f) of the primary
constexpr uint64_t kConnectorMaxAgeMs = 3000;     // Sm8750Thermal reads the thermistors about once a second
constexpr uint64_t kSleepWait5VMs = 10000;        // a PPS session closes and reverts: closeMs (7 s), ppsRevertRuns x ppsRecheckMs
constexpr uint32_t kSleepAckUs = 12000000;        // the answer to a sleep notification comes within this: a retried stop, the wait
constexpr uint64_t kSleepRetryMs = 1100;          // a failed stop is over once the pumps' 1 s watchdog ran out
constexpr uint32_t kTelemetryMs = 1000;
// Bounded idle wait when no pump or telemetry deadline is active (Sm8750Irq.h wakeLogMs 60 s window).
constexpr uint32_t kIdleWaitMs = 60000;
// The highest fixed priority a kernel thread gets: the kernel task's base (BASEPRI_KERNEL 81) plus this importance
// reaches its maximum, MAXPRI_KERNEL 95 (thread_policy.c thread_recompute_priority clamps there).
constexpr integer_t kImportance = 95 - 81;

struct KernelCpuLatencyPort {
    int hold(uint32_t limitUs) { return sm8750_cpuidle_latency_hold(limitUs); }
    void release(int handle) { sm8750_cpuidle_latency_release(handle); }
};

uint64_t uptimeMs()
{
    uint64_t ns;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000000;
}
uint64_t ticks(uint64_t ns)
{
    uint64_t t;
    nanoseconds_to_absolutetime(ns, &t);
    return t;
}

struct Props {
    OSDictionary *dict = OSDictionary::withCapacity(40);
    ~Props() { OSSafeReleaseNULL(dict); }
    void num(const char *key, uint64_t value, unsigned bits = 32)
    {
        OSNumber *n = OSNumber::withNumber(value, bits);
        if (dict && n) dict->setObject(key, n);
        OSSafeReleaseNULL(n);
    }
    void text(const char *key, const char *value)
    {
        OSString *s = OSString::withCString(value);
        if (dict && s) dict->setObject(key, s);
        OSSafeReleaseNULL(s);
    }
    void flag(const char *key, bool value)
    {
        if (dict) dict->setObject(key, value ? kOSBooleanTrue : kOSBooleanFalse);
    }
    void put(const char *key, Props &child)
    {
        if (dict && child.dict) dict->setObject(key, child.dict);
    }
    void publish(IOService *service, const char *key)
    {
        if (dict) service->setProperty(key, dict);
    }
};

// Pin ownership as found: CTL, its function number and eGPIO bits (bit 0 present, bit 1 apps enable).
void describe(Props &p, const Bus &b)
{
    const Gpio *pins[] = {&b.sda, &b.scl};
    const char *names[][3] = {{"sda-gpio", "sda-function", "sda-egpio"}, {"scl-gpio", "scl-function", "scl-egpio"}};
    for (unsigned i = 0; i < 2; ++i) {
        p.num(names[i][0], pins[i]->number);
        p.num(names[i][1], (pins[i]->ctl & kCtlFunction) >> 2);
        p.num(names[i][2], (pins[i]->ctl >> 11) & 3);
    }
    p.num("sda-ctl", b.sda.ctl);
    p.num("scl-ctl", b.scl.ctl);
    p.num("idle-lines", b.idle);
}

int scaled(const sc8547a::Adc &a, const uint8_t d[2])
{
    return int((uint32_t(d[0] & a.highMask) << 8 | d[1]) * a.num / a.den);
}

// What PumpSession publishes; compared as a whole, so it is built from zero every time.
struct Telemetry {
    bool ready, ppsReady, held, irqLive;
    uint8_t end;
    bool responded, delivering, needsBuckOff, buckReady, blocked, faulted;
    const char *lastExit, *lastRetry;
    int rearmDiffMv, rearmIbusMa;
    unsigned rearmSetMv;
    uint32_t exits, code, rehandshakes, rxErrors, txErrors, missedAsks, attachment;
    int32_t model, ibus[2], vbusMv, vbatMv, connectorMc[2], connectorResult[2];
    uint64_t frames, framesOver1Ms;
    uint32_t maxFrameUs, maxGapMs, i2cErrors[2];
};
}  // namespace
}  // namespace erhaipump

using namespace erhaipump;

class ErhaiPump : public IOService {
    OSDeclareDefaultStructors(ErhaiPump)
    // The pump thread's, once it runs.
    Bus pumps[2];
    Gpio irqGpio;
    sm8750tlmm::Pin irqPin{};
    sm8750irq::Waiter own{};
    volatile uint32_t *word = nullptr;   // the thread's wake-up word: the pin's while it has one
    Session *session = nullptr;
    CpuLatencyHold cpuHold{};
    KernelCpuLatencyPort cpuPort{};
    bool ready = false, irqAttached = false, switchPresent = false, held = false;
    bool usable = false;         // a session of either kind can open: SUPERVOOC (ready) or PPS (the primary pump)
    PumpStatus status{};
    uint8_t activeKind = PumpWant::Svooc;
    uint32_t attachment = 0;     // of the last step()
    uint64_t random = 0;
    // Telemetry taps.
    int32_t ibus[2] = {}, vbusMv = 0, vbatMv = 0, connectorMc[2] = {}, connectorResult[2] = {kENODATA, kENODATA};
    uint64_t frames = 0, framesOver1Ms = 0, lastFrameMs = 0;
    uint32_t maxFrameUs = 0, maxGapMs = 0;
    Telemetry published{};
    uint64_t publishedAt = 0;
    bool publishPending = false;
    // Shared with the other threads, under lock.
    IOLock *lock = nullptr;
    bool quit = false, finished = false, threadStarted = false;
    bool modelWoke = false;        // ErhaiPower changed its want
    bool powerJoined = false;
    bool powerSeenOn = false;      // first setPowerState(kOn) arrived (pre-kOn kOff is not a sleep)
    bool sleepPending = false;     // setPowerState(kOff) waiting for acknowledgeSetPowerState()
    IOOptionBits downPending = 0;  // systemWillShutdown(this) waiting for its answer
    bool resumed = false;          // setPowerState(kOn) woke the driver from s2idle

    static void entry(void *self, wait_result_t) { static_cast<ErhaiPump *>(self)->run(); }
    static void wakeEntry(void *self);
    void kick() { sm8750irq::kick(__atomic_load_n(&word, __ATOMIC_ACQUIRE)); }
    void run();
    void setUp();
    void tearDown();
    void probeBus(Bus &b, const unsigned pins[2], const I2cTiming &t, Props &p);
    bool frame(uint64_t wokeAt);
    void answerPending();
    void sleepRequest(uint64_t now, uint64_t &retryAt, uint64_t &wait5VSince, PumpFeed &feed);
    void telemetry(uint64_t now);
    void publishTelemetry(const Telemetry &t);
    void sleepUntil(uint32_t seen, uint64_t deadline);
    Hardware hardware();
    // Hardware.
    int pumpRead(unsigned chip, uint8_t reg, uint8_t *data, unsigned n);
    int pumpWrite(unsigned chip, const uint8_t *bytes, unsigned n);
    int connectorTemp(unsigned which, int *mc);
public:
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    void free() override;
    IOReturn setPowerState(unsigned long state, IOService *device) override;
    void systemWillShutdown(IOOptionBits specifier) override;
};
OSDefineMetaClassAndStructors(ErhaiPump, IOService)

// ---- the session's hardware ----

int ErhaiPump::pumpRead(unsigned chip, uint8_t reg, uint8_t *data, unsigned n)
{
    return pumps[chip & 1].read(kPumpAddress, reg, data, n);
}
int ErhaiPump::pumpWrite(unsigned chip, const uint8_t *bytes, unsigned n)
{
    return pumps[chip & 1].write(kPumpAddress, bytes, n);
}

int ErhaiPump::connectorTemp(unsigned which, int *mc)
{
    int32_t milliC = 0;
    uint64_t at = 0;
    int ret = sm8750_thermal_connector(kConnectors[which & 1], &milliC, &at);
    if (!ret && uptimeMs() > at + kConnectorMaxAgeMs) ret = kENODATA;
    connectorResult[which & 1] = ret;
    if (!ret) *mc = connectorMc[which & 1] = milliC;
    return ret;
}

Hardware ErhaiPump::hardware()
{
    return {this,
        [](void *ctx, unsigned chip, uint8_t reg, uint8_t *value) {
            return static_cast<ErhaiPump *>(ctx)->pumpRead(chip, reg, value, 1);
        },
        [](void *ctx, unsigned chip, uint8_t reg, uint8_t value) {
            const uint8_t tx[] = {reg, value};
            return static_cast<ErhaiPump *>(ctx)->pumpWrite(chip, tx, sizeof tx);
        },
        [](void *ctx, unsigned chip, uint8_t reg, uint16_t *value) {
            auto *self = static_cast<ErhaiPump *>(ctx);
            uint8_t d[2];
            const int ret = self->pumpRead(chip, reg, d, 2);
            if (ret) return ret;
            *value = uint16_t(d[0] | d[1] << 8);
            // Telemetry: the pump-side readings and the frames, as the session reads them.
            if (reg == sc8547a::kIbus.reg) self->ibus[chip & 1] = scaled(sc8547a::kIbus, d);
            else if (chip == 0 && reg == sc8547a::kVbus.reg) self->vbusMv = scaled(sc8547a::kVbus, d);
            else if (chip == 0 && reg == sc8547a::kVbat.reg) self->vbatMv = scaled(sc8547a::kVbat, d);
            else if (chip == 0 && reg == sc8547a::kRxBuffer && (d[1] & kRxDataDone)) {
                const uint64_t now = uptimeMs();
                ++self->frames;
                if (self->lastFrameMs && now - self->lastFrameMs > self->maxGapMs)
                    self->maxGapMs = uint32_t(now - self->lastFrameMs);
                self->lastFrameMs = now;
            }
            return 0;
        },
        [](void *ctx, unsigned chip, uint8_t reg, uint16_t value) {
            const uint8_t tx[] = {reg, uint8_t(value), uint8_t(value >> 8)};
            return static_cast<ErhaiPump *>(ctx)->pumpWrite(chip, tx, sizeof tx);
        },
        [](void *, bool pump) { return sm8750_usbss_route_dpdm(pump); },
        [](void *ctx, unsigned which, int *mc) { return static_cast<ErhaiPump *>(ctx)->connectorTemp(which, mc); },
        [](void *) { return uptimeMs(); },
        // Drawn before the frame path from the kernel's generator; read_random is not called with interrupts masked.
        [](void *ctx) {
            auto *self = static_cast<ErhaiPump *>(ctx);
            const uint16_t v = uint16_t(self->random);
            self->random = self->random >> 16 | self->random << 48;
            return v;
        }};
}

// ---- the thread ----

void ErhaiPump::probeBus(Bus &b, const unsigned pins[2], const I2cTiming &t, Props &p)
{
    if (!b.map(kTlmm, pins)) {
        p.text("refused", "TLMM page does not map");
        return;
    }
    b.take(t);
    describe(p, b);
}

void ErhaiPump::setUp()
{
    Props probe, primary, secondary, sw, irq;
    const I2cTiming fast = i2cTiming(kFastModeNs);
    probeBus(pumps[0], kPumpPins[0], fast, primary);
    probeBus(pumps[1], kPumpPins[1], fast, secondary);

    // The interrupt line: sm8750-erhai.dts pps_cp_irq_default (function gpio, bias-pull-up, drive-strength 2, input).
    if (irqGpio.open(kTlmm, kIrqGpio)) {
        irqGpio.snapshot();
        irq.num("gpio", kIrqGpio);
        irq.num("ctl-found", irqGpio.ctl);
        if (irqGpio.island()) irq.text("refused", "pin owned by the island TLMM (eGPIO)");
        else {
            irqGpio.write(0, (irqGpio.ctl & ~kCtlConfig) | kCtlPullUp);
            char why[160] = {};
            irqAttached = irqPin.open("ErhaiPump", kIrqGpio, reinterpret_cast<uintptr_t>(irqGpio.regs),
                                      sm8750irq::tlmm::Trigger::falling, why, sizeof why, true);
            if (irqAttached) __atomic_store_n(&word, &irqPin.s->gen[irqPin.slot], __ATOMIC_RELEASE);
            else irq.text("why", why);
        }
    } else irq.text("refused", "TLMM page does not map");
    irq.flag("attached", irqAttached);

    // D+/D- found on the pump (a session cut short) go back to the SoC.
    Sm8750UsbssState found = {};
    switchPresent = !sm8750_usbss_state(&found);
    if (switchPresent) {
        const bool on = (found.enable & sm8750usbss::kSwitchDpdmOn) == sm8750usbss::kSwitchDpdmOn;
        const bool pump = sm8750usbss::isPumpRouted(found.enable, found.select);
        sw.num("enable", found.enable);
        sw.num("select", found.select);
        sw.text("dpdm", !on ? "switches off" : pump ? "pump" : "soc");
        if (on && pump) sw.num("returned", uint64_t(int64_t(sm8750_usbss_route_dpdm(false))), 64);
    }
    sw.flag("ack", switchPresent);

    const bool pumpsMapped = pumps[0].taken && pumps[1].taken;
    if (pumpsMapped) {
        session = new Session(hardware(), kSessionConfig);
        ready = session && session->probe(irqAttached, switchPresent);
        // The first report says whether the primary pump answered: a PPS session needs nothing else.
        if (session) status = session->step(Input{}).status;
    }
    usable = ready || status.ppsReady;
    // Only a SUPERVOOC session needs the interrupt; without one the line stays latched-not-enabled.
    if (ready) {
        irqPin.clear();
        irqPin.arm();
    }
    status.ready = ready;
    Props *const props[] = {&primary, &secondary};
    for (unsigned i = 0; i < 2; ++i) {
        props[i]->num("errors", pumps[i].errors);
        props[i]->num("last", uint64_t(int64_t(pumps[i].last)), 64);
    }
    probe.put("primary", primary);
    probe.put("secondary", secondary);
    probe.put("switch", sw);
    probe.put("irq", irq);
    probe.flag("ready", ready);
    probe.flag("ppsReady", status.ppsReady);
    probe.publish(this, "PumpProbe");
    IOLog("ErhaiPump: %s (pumps %s, interrupt %s, switch %s)\n",
          ready ? "ready" : status.ppsReady ? "ready for PPS only" : "not ready",
          pumpsMapped ? (session ? "probed" : "no memory") : "unmapped", irqAttached ? "attached" : "none",
          switchPresent ? "present" : "absent");
}

// The session's interrupt handler for one falling edge, with interrupts masked on this CPU: no lock, no allocation,
// no sleep in there. wokeAt is when the thread woke for it.
bool ErhaiPump::frame(uint64_t wokeAt)
{
    read_random(&random, sizeof random);
    uint64_t ns;
    absolutetime_to_nanoseconds(wokeAt, &ns);
    const boolean_t enabled = ml_set_interrupts_enabled(FALSE);
    const bool stepNow = session->irq(ns / 1000000);
    const uint64_t done = mach_absolute_time();
    ml_set_interrupts_enabled(enabled);
    absolutetime_to_nanoseconds(done - wokeAt, &ns);
    if (ns / 1000 > maxFrameUs) maxFrameUs = uint32_t(ns / 1000);
    if (ns > 1000000) ++framesOver1Ms;
    return stepNow;
}

void ErhaiPump::answerPending()
{
    IOLockLock(lock);
    const bool sleep = sleepPending;
    const IOOptionBits down = downPending;
    sleepPending = false;
    downPending = 0;
    IOLockUnlock(lock);
    if (sleep) acknowledgeSetPowerState();
    if (down) IOService::systemWillShutdown(down);
}

// Before a shutdown or restart (systemWillShutdown), and before a power-tree sleep (setPowerState(kOff), only on
// real s2idle — never on Full->DarkWake where ErhaiPower holds kPMCPUAssertion so charging keeps running with the
// display off): stop any open pump session, let ErhaiPower release the buck input and see VBUS back at 5 V, so that
// the tablet does not sleep on a suspended input, then park the worker and acknowledge.
void ErhaiPump::sleepRequest(uint64_t now, uint64_t &retryAt, uint64_t &wait5VSince, PumpFeed &feed)
{
    IOLockLock(lock);
    const bool pending = sleepPending || downPending;
    IOLockUnlock(lock);
    if (!pending) {
        retryAt = 0;
        wait5VSince = 0;
        return;
    }
    if (!wait5VSince) {
        if (retryAt && now < retryAt) return;
        const bool wasRunning = usable && status.end == PumpStatus::Running;
        const int ret = wasRunning ? session->suspend() : 0;
        if (ret && !retryAt) {
            retryAt = now + kSleepRetryMs;
            return;
        }
        retryAt = 0;
        if (wasRunning && session) {
            status = session->currentStatus();
            if (ret) {
                status.delivering = false;
                status.needsBuckOff = false;
                if (status.end == PumpStatus::Running) status.end = PumpStatus::Failed;
            }
            lastFrameMs = 0;
            const PumpPower none = {0, 0, 0};
            erhai_power_pump_power(&none);
        }
        status.suspended = true;
        erhai_power_pump_sync(&status, true, &feed);
        if ((wasRunning || feed.want.online) && !feed.inputAt5V) {
            wait5VSince = now;
            return;
        }
    } else {
        erhai_power_pump_sync(&status, false, &feed);
        if (!feed.inputAt5V) {
            if (now < wait5VSince + kSleepWait5VMs) return;
            IOLog("ErhaiPump: the input is not back at 5 V before the sleep or shutdown\n");
        }
        wait5VSince = 0;
    }
    IOLockLock(lock);
    const bool answer = sleepPending || downPending;
    if (answer) held = true;
    IOLockUnlock(lock);
    if (!answer) return;
    cpuHold.release(cpuPort);
    if (irqAttached) irqPin.mask();
    answerPending();
}

IOReturn ErhaiPump::setPowerState(unsigned long state, IOService *)
{
    if (!lock) return sm8750power::kAckNow;
    if (state != sm8750power::kOff) {
        IOLockLock(lock);
        powerSeenOn = true;
        sleepPending = false;   // IOKit went on without an answer that came too late
        resumed = true;
        IOLockUnlock(lock);
        kick();
        return sm8750power::kAckNow;
    }
    IOLockLock(lock);
    if (!powerSeenOn || quit || finished) {
        IOLockUnlock(lock);
        return sm8750power::kAckNow;
    }
    sleepPending = true;
    IOLockUnlock(lock);
    kick();
    return kSleepAckUs;
}

// The adapter outlives the reset: left in a SUPERVOOC session or at a raised voltage it is found as a plain USB port
// after it. The stock driver ends both here too (oplus_vooc_shutdown, oplus_wired_shutdown).
void ErhaiPump::systemWillShutdown(IOOptionBits specifier)
{
    erhai_power_stop();
    bool live = false;
    if (lock) {
        IOLockLock(lock);
        live = threadStarted && !quit && !finished;
        if (live) downPending = specifier;
        IOLockUnlock(lock);
    }
    if (live) kick();
    else IOService::systemWillShutdown(specifier);
}

// ErhaiPower's worker, when the model's want changed.
void ErhaiPump::wakeEntry(void *target)
{
    auto *self = static_cast<ErhaiPump *>(target);
    IOLockLock(self->lock);
    self->modelWoke = true;
    IOLockUnlock(self->lock);
    self->kick();
}

// Sleeps until the word moves past `seen` or the deadline (absolute time, 0: bounded idle wait) passes.
// Active deadlines use TIMEOUT_URGENCY_SYS_CRITICAL with zero leeway so DarkWake timer coalescing
// (osfmk/kern/timer_call.c timer_call_slop) never stretches SUPERVOOC pump ticks into multi-second gaps.
void ErhaiPump::sleepUntil(uint32_t seen, uint64_t deadline)
{
    event_t event = reinterpret_cast<event_t>(const_cast<uint32_t *>(word));
    if (sm8750irq::generation(word) != seen) return;
    if (deadline) {
        assert_wait_deadline_with_leeway(event, THREAD_UNINT, TIMEOUT_URGENCY_SYS_CRITICAL, deadline, 0);
    } else {
        const uint64_t now = mach_absolute_time();
        const uint64_t waitTicks = ticks(uint64_t(kIdleWaitMs) * 1000000ULL);
        assert_wait_deadline_with_leeway(event, THREAD_UNINT,
                                         TIMEOUT_URGENCY_SYS_NORMAL | TIMEOUT_URGENCY_LEEWAY,
                                         now + waitTicks, waitTicks / 8);
    }
    if (sm8750irq::generation(word) != seen) {
        clear_wait(current_thread(), THREAD_AWAKENED);
        return;
    }
    thread_block(THREAD_CONTINUE_NULL);
}

void ErhaiPump::publishTelemetry(const Telemetry &t)
{
    Props p;
    p.flag("Ready", t.ready);
    p.flag("PpsReady", t.ppsReady);
    p.flag("SleepHeld", t.held);
    p.flag("InterruptLive", t.irqLive);
    p.num("End", t.end);   // PumpStatus::End: 0 running, 1 idle, 2 declined, 3 tail, 4 failed
    p.flag("Responded", t.responded);
    p.flag("Delivering", t.delivering);
    p.flag("NeedsBuckOff", t.needsBuckOff);
    p.flag("BuckReady", t.buckReady);
    p.flag("Blocked", t.blocked);
    p.flag("Faulted", t.faulted);
    if (t.lastExit) p.text("LastExit", t.lastExit);
    if (t.lastRetry) p.text("LastRetry", t.lastRetry);
    p.num("RearmDiffMV", uint64_t(int64_t(t.rearmDiffMv)), 64);
    p.num("RearmIbusMA", uint64_t(int64_t(t.rearmIbusMa)), 64);
    p.num("RearmSetMV", t.rearmSetMv);
    p.num("Exits", t.exits);
    p.num("RequestCode", t.code);
    if (t.model >= 0) p.num("AdapterModel", uint32_t(t.model));
    p.num("IbusPrimaryMA", uint64_t(int64_t(t.ibus[0])), 64);
    p.num("IbusSecondaryMA", uint64_t(int64_t(t.ibus[1])), 64);
    p.num("VbusMV", uint64_t(int64_t(t.vbusMv)), 64);
    p.num("VbatMV", uint64_t(int64_t(t.vbatMv)), 64);
    p.num("Frames", t.frames, 64);
    p.num("RxErrors", t.rxErrors);
    p.num("TxErrors", t.txErrors);
    p.num("MissedAsks", t.missedAsks);
    p.num("Rehandshakes", t.rehandshakes);
    p.num("MaxFrameGapMS", t.maxGapMs);
    p.num("MaxFrameUS", t.maxFrameUs);
    p.num("FramesOver1MS", t.framesOver1Ms, 64);
    const char *names[][2] = {{"BatteryConnectorMC", "BatteryConnectorResult"},
                              {"UsbConnectorMC", "UsbConnectorResult"}};
    for (unsigned i = 0; i < 2; ++i) {
        if (!t.connectorResult[i]) p.num(names[i][0], uint64_t(int64_t(t.connectorMc[i])), 64);
        p.num(names[i][1], uint64_t(int64_t(t.connectorResult[i])), 64);
    }
    p.num("Attachment", t.attachment);
    p.num("I2CErrorsPrimary", t.i2cErrors[0]);
    p.num("I2CErrorsSecondary", t.i2cErrors[1]);
    p.publish(this, "PumpSession");
}

void ErhaiPump::telemetry(uint64_t now)
{
    Telemetry t;
    bzero(&t, sizeof t);
    t.ready = status.ready;
    t.ppsReady = status.ppsReady;
    t.held = held;
    t.irqLive = irqPin.live();
    t.end = status.end;
    t.responded = status.responded;
    t.delivering = status.delivering;
    t.needsBuckOff = status.needsBuckOff;
    t.buckReady = status.buckReady;
    t.blocked = status.blocked;
    t.faulted = status.faulted;
    if (session) {
        t.lastExit = session->lastExit;
        t.lastRetry = session->lastRetry;
        t.rearmDiffMv = session->rearmDiffMv;
        t.rearmIbusMa = session->rearmIbusMa;
        t.rearmSetMv = session->rearmSetMv;
        t.exits = session->exits;
        t.code = session->requestCode();
        t.rehandshakes = session->rehandshakes;
        t.rxErrors = session->rxErrors;
        t.txErrors = session->txErrors;
        t.missedAsks = session->missedAsks;
        t.model = session->model();
    }
    t.ibus[0] = ibus[0];
    t.ibus[1] = ibus[1];
    t.vbusMv = vbusMv;
    t.vbatMv = vbatMv;
    for (unsigned i = 0; i < 2; ++i) {
        t.connectorMc[i] = connectorMc[i];
        t.connectorResult[i] = connectorResult[i];
    }
    t.frames = frames;
    t.framesOver1Ms = framesOver1Ms;
    t.maxFrameUs = maxFrameUs;
    t.maxGapMs = maxGapMs;
    t.i2cErrors[0] = pumps[0].errors;
    t.i2cErrors[1] = pumps[1].errors;
    t.attachment = attachment;
    publishPending = !publishedAt || memcmp(&t, &published, sizeof t) != 0;
    if (!publishPending || now < publishedAt + kTelemetryMs) return;
    publishTelemetry(t);
    published = t;
    publishedAt = now;
    publishPending = false;
    // The adapter details while the pump holds the input: the rating of a SUPERVOOC model or of the PPS source
    // (its APDO's highest voltage times the source limit); unknown, the adapter power is VBUS x IBUS.
    const PumpPower power = {status.delivering && vbusMv > 0 ? uint32_t(vbusMv) : 0,
                             status.delivering && ibus[0] + ibus[1] > 0 ? uint32_t(ibus[0] + ibus[1]) : 0,
                             status.delivering && session ? session->adapterWatts() : 0};
    erhai_power_pump_power(&power);
}

void ErhaiPump::run()
{
    setUp();
    erhai_power_pump_attach(wakeEntry, this);
    PumpFeed feed = {};
    bool stepDue = true;
    uint64_t nextAt = 0;         // absolute time of the next step(), 0 none
    uint64_t sleepRetryAt = 0;   // uptime ms
    uint64_t sleepWait5VSince = 0;   // uptime ms, 0 none
    for (;;) {
        const uint32_t seen = sm8750irq::generation(word);
        const uint64_t wokeAt = mach_absolute_time();
        IOLockLock(lock);
        const bool leaving = quit, resume = resumed && held;
        resumed = false;
        if (resume) held = false;
        if (modelWoke) stepDue = true;
        modelWoke = false;
        IOLockUnlock(lock);
        if (leaving) break;
        if (resume) {
            if (ready) irqPin.arm();
            stepDue = true;
        }
        // The frame: the latch is cleared and the line enabled again before the handler runs, so an edge during
        // it is not lost.
        if (ready && !held && irqPin.latched()) {
            irqPin.clear();
            irqPin.arm();
            if (frame(wokeAt)) stepDue = true;
        }
        sleepRequest(uptimeMs(), sleepRetryAt, sleepWait5VSince, feed);
        erhai_power_pump_sync(&status, false, &feed);
        if (!held && status.suspended && !sleepWait5VSince && !feed.want.session) {
            status.suspended = false;
            erhai_power_pump_sync(&status, true, &feed);
            stepDue = true;
        }
        if (usable && !held && !status.suspended && (stepDue || (nextAt && mach_absolute_time() >= nextAt))) {
            const bool openingSvooc = feed.want.session &&
                                      feed.want.kind == erhaipower::PumpWant::Svooc &&
                                      status.seen != feed.want.sequence;
            cpuHold.sync(cpuPort, CpuLatencyHold::shouldHold(usable, held, status, session->kind(), openingSvooc));
            Input in;
            in.want = feed.want;
            in.gauge = {feed.gaugeKnown, feed.soc, feed.temp, feed.mv, feed.ma, feed.gaugeAgeMs};
            in.irqPendingSinceMs = irqPin.latched() ? uptimeMs() : 0;
            read_random(&random, sizeof random);
            const Output out = session->step(in);
            activeKind = in.want.kind;
            attachment = in.want.attachment;
            stepDue = false;
            nextAt = out.nextMs == Session::kIdle ? 0 : mach_absolute_time() + ticks(uint64_t(out.nextMs) * 1000000);
            if (out.status.end != PumpStatus::Running) lastFrameMs = 0;   // frame gaps within one session only
            // The report goes over at once; ErhaiPower runs the model when it changed or the session asks.
            status = out.status;
            erhai_power_pump_sync(&status, out.recheck, &feed);
        }
        cpuHold.sync(cpuPort,
                     CpuLatencyHold::shouldHold(usable, held, status,
                                                session ? session->kind() : erhaipower::PumpWant::Svooc));
        telemetry(uptimeMs());
        if (usable && !held && !status.suspended && stepDue) continue;
        uint64_t deadline = (held || status.suspended) ? 0 : nextAt;
        const uint64_t nowAbs = mach_absolute_time(), nowMs = uptimeMs();
        auto sooner = [&](uint64_t atMs) {
            const uint64_t at = nowAbs + ticks((atMs > nowMs ? atMs - nowMs : 0) * 1000000);
            if (!deadline || at < deadline) deadline = at;
        };
        if (publishPending) sooner(publishedAt + kTelemetryMs);
        if (sleepRetryAt) sooner(sleepRetryAt);
        if (sleepWait5VSince) sooner(sleepWait5VSince + kSleepWait5VMs);
        sleepUntil(seen, deadline);
    }
    tearDown();
    IOLockLock(lock);
    finished = true;
    IOLockWakeup(lock, &finished, false);
    IOLockUnlock(lock);
}

// The session closes first, as on a detach: a new attachment without a session stops the pumps and returns D+/D-
// (a stop that is not acknowledged is retried once the pumps' own watchdog stopped them). Until then the model keeps
// the last report, so it does not let the buck draw while the pumps may still run (serial_stop's order). Then the
// model loses the pump, and the lines go back as found.
void ErhaiPump::tearDown()
{
    if (usable) {
        Input in;
        in.want.attachment = attachment + 1;
        for (unsigned i = 0; i < 4; ++i) {
            const Output out = session->step(in);
            if (out.status.end != PumpStatus::Running) break;
            IOSleep(out.nextMs < kSleepRetryMs ? (out.nextMs ? out.nextMs : 1) : uint32_t(kSleepRetryMs));
        }
    }
    status = {};
    cpuHold.release(cpuPort);
    PumpFeed feed = {};
    erhai_power_pump_sync(&status, true, &feed);
    erhai_power_pump_detach();
    const PumpPower none = {0, 0, 0};
    erhai_power_pump_power(&none);
    if (irqAttached) irqPin.mask();
    irqPin.ok = false;
    for (Bus &b : pumps) b.close();
    if (irqGpio.regs) irqGpio.write(0, irqGpio.ctl);
    irqGpio.close();
}

bool ErhaiPump::start(IOService *provider)
{
    if (!IOService::start(provider)) return false;
    lock = IOLockAlloc();
    if (!lock) return false;
    word = &own.gen;
    thread_t thread = nullptr;
    if (kernel_thread_start(entry, this, &thread) != KERN_SUCCESS) return false;
    threadStarted = true;
    // Fixed priority (no timeshare decay), then the highest a kernel thread gets.
    thread_extended_policy_data_t fixed = {FALSE};
    thread_precedence_policy_data_t precedence = {kImportance};
    const kern_return_t a = thread_policy_set(thread, THREAD_EXTENDED_POLICY,
                                              reinterpret_cast<thread_policy_t>(&fixed), THREAD_EXTENDED_POLICY_COUNT);
    const kern_return_t b = thread_policy_set(thread, THREAD_PRECEDENCE_POLICY,
                                              reinterpret_cast<thread_policy_t>(&precedence),
                                              THREAD_PRECEDENCE_POLICY_COUNT);
    thread_set_thread_name(thread, "ErhaiPump");
    thread_deallocate(thread);
    Props p;
    p.text("Policy", "fixed");
    p.num("Importance", uint64_t(kImportance));
    p.num("ExtendedResult", uint32_t(a));
    p.num("PrecedenceResult", uint32_t(b));
    p.publish(this, "PumpThread");
    // Join the power tree rather than registerSleepWakeInterest (gIOGeneralInterest / LegacyApp):
    // LegacyApp receives kIOMessageSystemWillSleep on Full->DarkWake transitions (Capabilities 15->9),
    // which would suspend fast-charge pumps while ErhaiPower holds kPMCPUAssertion to keep charging.
    powerJoined = sm8750power::join(this) == kIOReturnSuccess;
    if (!powerJoined) PMstop();
    registerService();
    return true;
}

void ErhaiPump::stop(IOService *provider)
{
    if (threadStarted) {
        IOLockLock(lock);
        quit = true;
        IOLockUnlock(lock);
        kick();
        IOLockLock(lock);
        while (!finished) IOLockSleep(lock, &finished, THREAD_UNINT);
        IOLockUnlock(lock);
        answerPending();
        threadStarted = false;
    }
    if (powerJoined) {
        PMstop();
        powerJoined = false;
    }
    cpuHold.release(cpuPort);
    IOService::stop(provider);
}

void ErhaiPump::free()
{
    if (session) {
        delete session;
        session = nullptr;
    }
    if (lock) {
        IOLockFree(lock);
        lock = nullptr;
    }
    IOService::free();
}
