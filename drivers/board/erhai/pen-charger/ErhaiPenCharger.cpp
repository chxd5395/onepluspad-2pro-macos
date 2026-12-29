// SPDX-License-Identifier: BSD-2-Clause-Patent
// Board-level driver for the ConvenientPower CPS8601 inductive pen charger on OPD2413 (erhai).
// One kernel thread owns the CPS8601 state machine (PenChargerSession.h), the 100 kHz software
// I2C bus (Sm8750TlmmPins.h on GPIO 70/71), the four TLMM control outputs (sleep/scan/sw_en/off_state),
// and the falling-edge TLMM summary interrupt (Sm8750TlmmIrq.h on GPIO 172, never PDC wake).
// The PMIC hboost rail (0x8011 / 0x10007) is requested through ErhaiPower (PenLink.h).
// Hardware reference: linux-sm8750 drivers/power/supply/cps8601.c, arch/arm64/boot/dts/qcom/sm8750-erhai.dts,
// drivers/pinctrl/qcom/pinctrl-sm8750.c, and stock OPD2413 oplus_wireless_pen.ko.
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMessage.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <kern/sched_prim.h>
#include <Sm8750DisplayFollow.h>
#include <Sm8750TlmmIrq.h>
#include <Sm8750TlmmPins.h>
#include "PenLink.h"
#include "PenChargerSession.h"
#include "ErhaiPenChargerBoard.h"

namespace erhaipencharger {
namespace {

using sm8750tlmm::Gpio;
using sm8750tlmm::I2cBus;
using sm8750tlmm::kCtlConfig;
using sm8750tlmm::kCtlEgpioEnable;
using sm8750tlmm::kCtlEgpioPresent;
using sm8750tlmm::kCtlPullUp;

// Thread wait bounds matched to ErhaiPump.cpp and Sm8750Irq.h.
constexpr uint32_t kSleepAckUs = 5000000u;    // covers the two kHboostTimeoutMs (512 ms) windows of Session::beginSuspend
constexpr uint32_t kTelemetryMs = 1000u;      // ErhaiPump.cpp kTelemetryMs: 1 Hz IORegistry publish cap
constexpr uint32_t kIdleWaitMs = 60000u;      // Sm8750Irq.h wakeLogMs / ErhaiPump.cpp kIdleWaitMs: 60 s bounded idle

uint64_t uptimeMs()
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000000ULL;
}

uint64_t ticks(uint64_t ns)
{
    uint64_t t = 0;
    nanoseconds_to_absolutetime(ns, &t);
    return t;
}

// CPS8601 registers: a 16-bit big-endian address and one data byte per transfer (cps8601.c cps8601_regmap_cfg).
int readReg(I2cBus &bus, uint16_t reg, uint8_t *val)
{
    const uint8_t addr[2] = {uint8_t(reg >> 8), uint8_t(reg)};
    return bus.writeRead(kI2cAddress, addr, sizeof addr, val, 1);
}

int writeReg(I2cBus &bus, uint16_t reg, uint8_t val)
{
    const uint8_t tx[3] = {uint8_t(reg >> 8), uint8_t(reg), val};
    return bus.write(kI2cAddress, tx, sizeof tx);
}

struct Props {
    OSDictionary *dict = OSDictionary::withCapacity(32);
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
    void publish(IOService *service, const char *key)
    {
        if (dict) service->setProperty(key, dict);
    }
};

struct Telemetry {
    Status status{};
    bool irqLive = false;
    uint32_t i2cErrors = 0;
    int32_t i2cLast = 0;

    bool operator==(const Telemetry &o) const
    {
        return status == o.status && irqLive == o.irqLive && i2cErrors == o.i2cErrors && i2cLast == o.i2cLast;
    }
    bool operator!=(const Telemetry &o) const { return !(*this == o); }
};

}  // namespace
}  // namespace erhaipencharger

using namespace erhaipencharger;

class ErhaiPenCharger : public IOService {
    OSDeclareDefaultStructors(ErhaiPenCharger)
    // Worker-thread state.
    I2cBus bus;
    Gpio sleepGpio, scanGpio, swEnGpio, offStateGpio, irqGpio;
    sm8750tlmm::Pin irqPin{};
    sm8750irq::Waiter own{};
    volatile uint32_t *word = nullptr;
    Session *session = nullptr;
    sm8750display::Follow display;
    bool hardwareOk = false;
    bool irqAttached = false;
    Telemetry published{};
    uint64_t publishedAt = 0;
    bool hasPublished = false;
    bool publishPending = false;

    // Shared handoff state under lock.
    IOLock *lock = nullptr;
    bool quit = false, finished = false, threadStarted = false;
    bool wantSleep = false, wantResume = false;
    void *sleepRef = nullptr;
    IONotifier *sleepNotifier = nullptr;

    static void entry(void *self, wait_result_t) { static_cast<ErhaiPenCharger *>(self)->run(); }
    static void wakeEntry(void *self);
    static IOReturn sleepEntry(void *target, void *, UInt32 type, IOService *, void *argument, vm_size_t);
    void kick() { sm8750irq::kick(__atomic_load_n(&word, __ATOMIC_ACQUIRE)); }
    void run();
    void setUp();
    void tearDown();
    void publishTelemetry(const Telemetry &t);
    void telemetry(uint64_t now);
    void ackSleepIfReady();
    void sleepUntil(uint32_t seen, uint64_t deadline);
    Hardware hardware();

public:
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    void free() override;
};
OSDefineMetaClassAndStructors(ErhaiPenCharger, IOService)

Hardware ErhaiPenCharger::hardware()
{
    return {this,
        [](void *ctx, uint16_t reg, uint8_t *val) {
            return readReg(static_cast<ErhaiPenCharger *>(ctx)->bus, reg, val);
        },
        [](void *ctx, uint16_t reg, uint8_t val) {
            return writeReg(static_cast<ErhaiPenCharger *>(ctx)->bus, reg, val);
        },
        [](void *ctx, bool high) { static_cast<ErhaiPenCharger *>(ctx)->sleepGpio.set(high); },
        [](void *ctx, bool high) { static_cast<ErhaiPenCharger *>(ctx)->scanGpio.set(high); },
        [](void *ctx, bool high) { static_cast<ErhaiPenCharger *>(ctx)->swEnGpio.set(high); },
        [](void *ctx, bool high) { static_cast<ErhaiPenCharger *>(ctx)->offStateGpio.set(high); },
        [](void *ctx, bool clearLatch) {
            auto *self = static_cast<ErhaiPenCharger *>(ctx);
            if (!self->irqAttached) return;
            if (clearLatch) self->irqPin.clear();
            self->irqPin.arm();
        },
        [](void *ctx) {
            auto *self = static_cast<ErhaiPenCharger *>(ctx);
            if (self->irqAttached) self->irqPin.mask();
        },
        [](void *, uint8_t code) { return erhai_power_pen_hboost_request(code); }};
}

void ErhaiPenCharger::wakeEntry(void *target)
{
    static_cast<ErhaiPenCharger *>(target)->kick();
}

IOReturn ErhaiPenCharger::sleepEntry(void *target, void *, UInt32 type, IOService *, void *argument, vm_size_t)
{
    auto *self = static_cast<ErhaiPenCharger *>(target);
    auto *note = static_cast<IOPowerStateChangeNotification *>(argument);
    switch (type) {
    case kIOMessageSystemWillSleep: {
        void *stale = nullptr;
        IOLockLock(self->lock);
        self->wantSleep = true;
        self->wantResume = false;
        if (note && note->powerRef) {
            stale = self->sleepRef;
            self->sleepRef = note->powerRef;
            note->returnValue = kSleepAckUs;
        }
        IOLockUnlock(self->lock);
        if (stale) acknowledgeSleepWakeNotification(stale);
        self->kick();
        break;
    }
    case kIOMessageSystemWillNotSleep:
    case kIOMessageSystemWillPowerOn:
    case kIOMessageSystemHasPoweredOn: {
        void *stale = nullptr;
        IOLockLock(self->lock);
        self->wantSleep = false;
        self->wantResume = true;
        stale = self->sleepRef;
        self->sleepRef = nullptr;
        IOLockUnlock(self->lock);
        if (stale) acknowledgeSleepWakeNotification(stale);
        self->kick();
        break;
    }
    default:
        // Never veto kIOMessageCanSystemSleep; return immediately so idle sleep proceeds.
        break;
    }
    return kIOReturnSuccess;
}

void ErhaiPenCharger::setUp()
{
    Props probe;
    const bool busOk = bus.map(kTlmm, kI2cPins);
    // i2c_hub_3 has no clock-frequency override in sm8750-erhai.dts -> 100 kHz standard mode.
    if (busOk) bus.take(sm8750tlmm::i2cTiming(sm8750i2c::kStandardModeNs));
    else probe.text("i2c", "TLMM page does not map");

    Gpio *const outs[4] = {&sleepGpio, &scanGpio, &swEnGpio, &offStateGpio};
    const unsigned outPins[4] = {kSleepGpio, kScanGpio, kSwEnGpio, kOffStateGpio};
    bool gpiosOk = true;
    for (unsigned i = 0; i < 4; ++i) {
        if (outs[i]->open(kTlmm, outPins[i])) outs[i]->snapshot();
        else gpiosOk = false;
    }
    if (gpiosOk) {
        for (Gpio *g : outs) g->takeOutput();
    } else {
        probe.text("gpios", "TLMM page does not map");
    }

    if (irqGpio.open(kTlmm, kIrqGpio)) {
        irqGpio.snapshot();
        // Claim APSS TLMM ownership when eGPIO-capable so summary interrupts route to APSS.
        const uint32_t irqCtl =
            (irqGpio.ctl & ~kCtlConfig) | kCtlPullUp | ((irqGpio.ctl & kCtlEgpioPresent) ? kCtlEgpioEnable : 0u);
        irqGpio.write(0, irqCtl);
        char why[160] = {};
        // Falling-edge summary IRQ only, wakeupEnable = false so stylus attach never wakes s2idle.
        irqAttached = irqPin.open("ErhaiPenCharger", kIrqGpio, reinterpret_cast<uintptr_t>(irqGpio.regs),
                                  sm8750irq::tlmm::Trigger::falling, why, sizeof why, false);
        if (irqAttached) __atomic_store_n(&word, &irqPin.s->gen[irqPin.slot], __ATOMIC_RELEASE);
        else probe.text("irq", why);
    } else {
        probe.text("irq", "TLMM page does not map");
    }

    if (busOk && gpiosOk && irqAttached) {
        session = new Session(hardware(), kBoardConfig);
        hardwareOk = session != nullptr;
    }

    probe.flag("ready", hardwareOk);
    probe.publish(this, "PenChargerProbe");
    IOLog("ErhaiPenCharger: %s (i2c %s, gpios %s, irq %s)\n", hardwareOk ? "hardware ready" : "unavailable",
          busOk ? "ok" : "failed", gpiosOk ? "ok" : "failed", irqAttached ? "attached" : "failed");
}

void ErhaiPenCharger::publishTelemetry(const Telemetry &t)
{
    Props p;
    const Status &s = t.status;
    p.text("Phase", phaseName(s.phase));
    p.flag("Ready", s.ready);
    p.flag("Attached", s.attached);
    p.flag("Charging", s.charging);
    p.flag("Full", s.full);
    p.flag("Mislocated", s.mislocated);
    p.flag("Scan", s.scan);
    p.text("StopReason", stopReasonName(s.stopReason));
    p.num("FirmwareVersion", s.fwVersion);
    p.num("CalibrationTimes", s.caliTimes);
    if (s.penSoc >= 0) p.num("PenSOC", uint64_t(s.penSoc));
    if (s.bleMac != 0) {
        char mac[18];
        formatBleMac(s.bleMac, mac);
        p.text("BleMacAddress", mac);
    }
    p.num("HboostCode", s.hboostCode);
    p.num("HboostMV", erhaipower::hboostMvFromCode(s.hboostCode));
    p.num("TxVoltageMV", s.txVoltageMv);
    p.num("TxCurrentMA", s.txCurrentMa);
    p.num("PingCount", s.pingCount);
    p.num("PingWidth", s.pingWidth);
    p.num("EptCode", s.eptCode);
    p.num("HboostErrors", s.hboostErrors);
    p.num("MislocatedCount", s.mislocatedCount);
    p.num("IrqCount", s.irqCount, 64);
    p.flag("IrqLive", t.irqLive);
    p.num("InitRetries", s.initRetries);
    p.num("LastError", s.lastError);
    p.num("I2CErrors", t.i2cErrors);
    p.num("I2CLast", uint64_t(int64_t(t.i2cLast)), 64);
    p.publish(this, "PenCharger");
}

void ErhaiPenCharger::telemetry(uint64_t now)
{
    if (!session) return;
    Telemetry t{};
    t.status = session->status();
    t.irqLive = irqPin.live();
    t.i2cErrors = bus.errors;
    t.i2cLast = bus.last;
    const bool attachChanged = !hasPublished || t.status.attached != published.status.attached;
    publishPending = !hasPublished || t != published;
    if (!publishPending || (!attachChanged && hasPublished && now < publishedAt + kTelemetryMs)) return;
    publishTelemetry(t);
    published = t;
    publishedAt = now;
    hasPublished = true;
    publishPending = false;
    if (attachChanged) messageClients(kIOMessageServicePropertyChange, const_cast<char *>("PenCharger"));
}

void ErhaiPenCharger::ackSleepIfReady()
{
    if (!session || !session->sleepAckReady()) return;
    void *ref = nullptr;
    IOLockLock(lock);
    ref = sleepRef;
    sleepRef = nullptr;
    IOLockUnlock(lock);
    if (ref) acknowledgeSleepWakeNotification(ref);
}

// Bounded sleep until wakeup word moves past `seen` or `deadline` (0: 60 s idle window, ErhaiPump.cpp).
void ErhaiPenCharger::sleepUntil(uint32_t seen, uint64_t deadline)
{
    volatile uint32_t *w = __atomic_load_n(&word, __ATOMIC_ACQUIRE);
    event_t event = reinterpret_cast<event_t>(const_cast<uint32_t *>(w));
    if (sm8750irq::generation(w) != seen) return;
    if (deadline) {
        // Bounded state-machine deadline (cps8601.c wake/reset/hboost timeouts); no coalescing drift.
        assert_wait_deadline_with_leeway(event, THREAD_UNINT, TIMEOUT_URGENCY_SYS_CRITICAL, deadline, 0);
    } else {
        const uint64_t now = mach_absolute_time();
        const uint64_t waitTicks = ticks(uint64_t(kIdleWaitMs) * 1000000ULL);
        // Idle wait capped by Sm8750Irq.h wakeLogMs (60 s) with 1/8 leeway for timer coalescing.
        assert_wait_deadline_with_leeway(event, THREAD_UNINT,
                                         TIMEOUT_URGENCY_SYS_NORMAL | TIMEOUT_URGENCY_LEEWAY,
                                         now + waitTicks, waitTicks / 8);
    }
    if (sm8750irq::generation(w) != seen) {
        clear_wait(current_thread(), THREAD_AWAKENED);
        return;
    }
    thread_block(THREAD_CONTINUE_NULL);
}

void ErhaiPenCharger::run()
{
    setUp();
    if (!hardwareOk) {
        tearDown();
        IOLockLock(lock);
        finished = true;
        IOLockWakeup(lock, &finished, false);
        IOLockUnlock(lock);
        return;
    }

    erhai_power_pen_attach(wakeEntry, this);
    sleepNotifier = registerSleepWakeInterest(sleepEntry, this);
    display.start([](void *ctx, int) { wakeEntry(ctx); }, this);

    for (;;) {
        volatile uint32_t *w = __atomic_load_n(&word, __ATOMIC_ACQUIRE);
        const uint32_t seen = sm8750irq::generation(w);

        IOLockLock(lock);
        const bool leaving = quit;
        const bool doSleep = wantSleep;
        const bool doResume = wantResume;
        wantSleep = false;
        wantResume = false;
        IOLockUnlock(lock);
        if (leaving) break;

        erhaipower::PenHboostState hb = {};
        erhai_power_pen_hboost_state(&hb);

        if (doSleep) session->beginSuspend(uptimeMs(), hb);
        else if (doResume) session->resume();
        session->setDisplay(!display.dark());

        bool irqPending = false;
        if (session->status().phase == Phase::Running && irqPin.latched()) {
            irqPin.clear();
            irqPin.arm();
            irqPending = true;
        }

        const uint32_t nextMs = session->step(uptimeMs(), hb, irqPending);

        ackSleepIfReady();
        telemetry(uptimeMs());

        if (nextMs == 0) continue;

        uint64_t deadline = 0;
        const uint64_t nowAbs = mach_absolute_time();
        const uint64_t nowMs = uptimeMs();
        auto sooner = [&](uint64_t targetAbs) {
            if (!deadline || targetAbs < deadline) deadline = targetAbs;
        };
        if (nextMs != Session::kIdle) sooner(nowAbs + ticks(uint64_t(nextMs) * 1000000ULL));
        if (publishPending) {
            const uint64_t dueMs = publishedAt + kTelemetryMs;
            sooner(nowAbs + ticks((dueMs > nowMs ? dueMs - nowMs : 0ULL) * 1000000ULL));
        }
        sleepUntil(seen, deadline);
    }

    display.stop();
    if (sleepNotifier) {
        sleepNotifier->remove();
        sleepNotifier = nullptr;
    }
    tearDown();
    void *ref = nullptr;
    IOLockLock(lock);
    ref = sleepRef;
    sleepRef = nullptr;
    finished = true;
    IOLockWakeup(lock, &finished, false);
    IOLockUnlock(lock);
    if (ref) acknowledgeSleepWakeNotification(ref);
}

void ErhaiPenCharger::tearDown()
{
    if (session) {
        erhaipower::PenHboostState hb = {};
        erhai_power_pen_hboost_state(&hb);
        const uint64_t startMs = uptimeMs();
        session->beginSuspend(startMs, hb);
        // Two cps8601.c:276 kHboostTimeoutMs (512 ms) windows: drain any serialized in-flight request + code=0.
        const uint64_t unloadBudgetMs = 2ULL * kHboostTimeoutMs;
        const uint64_t limitAbs = mach_absolute_time() + ticks(unloadBudgetMs * 1000000ULL);
        while (!session->sleepAckReady()) {
            volatile uint32_t *w = __atomic_load_n(&word, __ATOMIC_ACQUIRE);
            const uint32_t seen = sm8750irq::generation(w);
            erhai_power_pen_hboost_state(&hb);
            const uint32_t nextMs = session->step(uptimeMs(), hb, false);
            if (session->sleepAckReady()) break;
            const uint64_t nowAbs = mach_absolute_time();
            if (nowAbs >= limitAbs) {
                (void)session->step(startMs + unloadBudgetMs, hb, false);
                break;
            }
            const uint64_t targetAbs =
                nextMs != Session::kIdle ? nowAbs + ticks(uint64_t(nextMs) * 1000000ULL) : limitAbs;
            sleepUntil(seen, targetAbs < limitAbs ? targetAbs : limitAbs);
        }
    }
    erhai_power_pen_detach();
    if (irqAttached) irqPin.mask();
    irqPin.ok = false;

    // Release control lines in safe order: sw_en low first (cps8601.c:340-343), then restore originals.
    swEnGpio.set(false);
    sleepGpio.set(false);
    scanGpio.set(false);
    offStateGpio.set(false);
    swEnGpio.restore();
    sleepGpio.restore();
    scanGpio.restore();
    offStateGpio.restore();
    swEnGpio.close();
    sleepGpio.close();
    scanGpio.close();
    offStateGpio.close();

    bus.close();
    if (irqGpio.regs) irqGpio.write(0, irqGpio.ctl);
    irqGpio.close();
}

bool ErhaiPenCharger::start(IOService *provider)
{
    if (!IOService::start(provider)) return false;
    lock = IOLockAlloc();
    if (!lock) return false;
    word = &own.gen;
    thread_t thread = nullptr;
    if (kernel_thread_start(entry, this, &thread) != KERN_SUCCESS) return false;
    threadStarted = true;
    thread_set_thread_name(thread, "ErhaiPenCharger");
    thread_deallocate(thread);
    registerService();
    return true;
}

void ErhaiPenCharger::stop(IOService *provider)
{
    if (threadStarted) {
        IOLockLock(lock);
        quit = true;
        IOLockUnlock(lock);
        kick();
        IOLockLock(lock);
        while (!finished) IOLockSleep(lock, &finished, THREAD_UNINT);
        void *ref = sleepRef;
        sleepRef = nullptr;
        IOLockUnlock(lock);
        if (ref) acknowledgeSleepWakeNotification(ref);
        threadStarted = false;
    }
    IOService::stop(provider);
}

void ErhaiPenCharger::free()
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
