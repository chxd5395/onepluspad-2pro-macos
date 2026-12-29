// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host stand-ins for the XNU entry points used by the scheduler callbacks.
namespace registered_callbacks {

enum perfcontrol_event { IDLE, CONTEXT_SWITCH, QUANTUM_EXPIRY, THREAD_GROUP_UPDATE, PERFCONTROL_ATTR_UPDATE };
enum cluster_type_t { CLUSTER_TYPE_SMP = 0, CLUSTER_TYPE_E = 1, CLUSTER_TYPE_P = 2 };
enum {
    PERFCONTROL_CLASS_IDLE = 1,
    PERFCONTROL_CLASS_KERNEL = 2,
    PERFCONTROL_CLASS_REALTIME = 3,
    PERFCONTROL_CLASS_BACKGROUND = 4,
    PERFCONTROL_CLASS_UTILITY = 5,
    PERFCONTROL_CLASS_NONUI = 6,
    PERFCONTROL_CLASS_UI = 7,
    PERFCONTROL_CLASS_ABOVEUI = 8,
    PERFCONTROL_CLASS_USER_INITIATED = 9,
    SCHED_PERFCONTROL_CALLBACKS_VERSION_5 = 5,
    SCHED_PERFCONTROL_CALLBACKS_VERSION_6 = 6,
};
struct thread_group_data {
    uint64_t thread_group_id;
    void *thread_group_data;
    uint32_t thread_group_size;
    uint32_t thread_group_flags;
};
using thread_group_data_t = thread_group_data *;
struct perfcontrol_thread_data {
    int perfctl_class;
    void *perfctl_state;
    uint64_t scheduling_latency_at_same_basepri = 0;
    void *thread_group_data = nullptr;
};
struct perfcontrol_cpu_counters {};
struct sched_perfcontrol_callbacks {
    unsigned version;
    void (*thread_group_init)(thread_group_data_t);
    void (*thread_group_deinit)(thread_group_data_t);
    void (*thread_group_flags_update)(thread_group_data_t);
    void (*csw)(perfcontrol_event, uint32_t, uint64_t, uint32_t, perfcontrol_thread_data *,
                perfcontrol_thread_data *, perfcontrol_cpu_counters *, uint64_t *);
    void (*state_update)(perfcontrol_event, uint32_t, uint64_t, uint32_t, perfcontrol_thread_data *, uint64_t *);
};
struct MockTg {
    uint64_t machineData = 0;
    uint64_t id = 0;
    uint32_t flags = 0;
    cluster_type_t rec = CLUSTER_TYPE_SMP;
    unsigned recCalls = 0;
    thread_group_data descriptor() { return {id, &machineData, sizeof(machineData), flags}; }
};
constexpr unsigned kMaxMockTgs = 16;
MockTg *registeredMockTgs[kMaxMockTgs]{};
unsigned registeredMockTgCount = 0;
void sched_perfcontrol_thread_group_recommend(void *data, cluster_type_t recommendation)
{
    for (unsigned i = 0; i < registeredMockTgCount; ++i) {
        if (registeredMockTgs[i] && &registeredMockTgs[i]->machineData == data) {
            registeredMockTgs[i]->rec = recommendation;
            ++registeredMockTgs[i]->recCalls;
            return;
        }
    }
    CHECK(false);
}
sched_perfcontrol_callbacks installed{};
[[maybe_unused]] void sched_perfcontrol_register_callbacks(sched_perfcontrol_callbacks *table, unsigned bytes)
{
    CHECK(bytes == (table ? sizeof(governor::ThreadLoad) : 0));
    if (table) {
        installed = *table;
        if (installed.thread_group_init) {
            for (unsigned i = 0; i < registeredMockTgCount; ++i) {
                if (registeredMockTgs[i]) {
                    auto d = registeredMockTgs[i]->descriptor();
                    installed.thread_group_init(&d);
                }
            }
        }
    } else {
        if (installed.thread_group_deinit) {
            for (unsigned i = 0; i < registeredMockTgCount; ++i) {
                if (registeredMockTgs[i]) {
                    auto d = registeredMockTgs[i]->descriptor();
                    installed.thread_group_deinit(&d);
                }
            }
        }
        installed = sched_perfcontrol_callbacks{};
    }
}
struct IOSimpleLock { bool held = false; unsigned misses = 0; };
using IOInterruptState = bool;
bool IOSimpleLockTryLock(IOSimpleLock *lock)
{
    if (lock->held) {
        ++lock->misses;
        return false;
    }
    lock->held = true;
    return true;
}
IOInterruptState IOSimpleLockLockDisableInterrupt(IOSimpleLock *lock)
{
    CHECK(!lock->held);
    lock->held = true;
    return false;
}
void IOSimpleLockUnlock(IOSimpleLock *lock)
{
    CHECK(lock->held);
    lock->held = false;
}
void IOSimpleLockUnlockEnableInterrupt(IOSimpleLock *lock, IOInterruptState) { IOSimpleLockUnlock(lock); }
// A CPU cannot service an interrupt cross-call from the time XNU loads its
// callback pointer at splsched until it returns and restores interrupts.
struct Dispatch {
    std::mutex irq, callback;
    bool skipIpi = false, slept = false;
    std::promise<bool> first;
    std::once_flag reported;
    std::future<void> stop;
    void report(bool waiting) {
        std::call_once(reported, [&] { first.set_value(waiting); });
    }
    void startStop();
};
Dispatch *remoteCpu;
bool stopOnClock;
uint64_t clockNow;
uint64_t mach_absolute_time()
{
    if (stopOnClock) {
        stopOnClock = false;
        remoteCpu->startStop();
    }
    return clockNow;
}
constexpr bool FALSE = false;
void cpu_broadcast_xcall_simple(bool self, void (*call)(void *), void *arg)
{
    CHECK(!self);
    if (remoteCpu && !remoteCpu->skipIpi) {
        remoteCpu->report(true);
        std::lock_guard<std::mutex> irq(remoteCpu->irq);
        call(arg);
    }
}
void IOSleep(unsigned)
{
    // The secondary does not accept IPIs yet. Resume stop once its admitted
    // callback has returned, even while this CPU still masks interrupts.
    CHECK(remoteCpu && remoteCpu->skipIpi && !remoteCpu->slept);
    remoteCpu->slept = true;
    remoteCpu->report(true);
    std::lock_guard<std::mutex> callback(remoteCpu->callback);
}
int cpuMode = 2;
int allClusters = 0;
int clusterPolicyEnabled = 1;
uint32_t memoryPeak[2];

#include "../SchedulerCallbacks.inc"

// sm8750_bandwidth(). Under the domain's lock: no older frequency can be the last one reported.
void reportMemory(unsigned user, uint32_t average, uint32_t peak)
{
    CHECK(user >= SM8750_BANDWIDTH_CPU0 && user <= SM8750_BANDWIDTH_CPU1 && !average);
    const unsigned d = user - SM8750_BANDWIDTH_CPU0;
    CHECK(schedState.fcLock[d]->held && peak == governor::memoryKbps(d, schedState.curKhz[d]));
    memoryPeak[d] = peak;
}

void Dispatch::startStop()
{
    stop = std::async(std::launch::async, [&] {
        unregisterPerfcontrol();
        report(false);  // Detect removal of the rendezvous without hanging.
    });
    CHECK(first.get_future().get());
}

struct IOService { bool start(IOService *) { return true; } };
struct Sm8750Thermal : IOService {
    bool taskDemand = false, fastSwitchReady = true;
    bool start(IOService *);
    void startPolling() {}
    IOSimpleLock lock, lock1, tgLock;
    uint32_t mmio = 0, mmio1 = 0;
    bool prepareHardware() {
        schedState = {};
        tracker = {};
        auto &domain = schedState.domains[0];
        domain = makeDomain(kPerfOpps);
        schedState.fcLock[0] = &lock;
        schedState.fcSet[0].chan = &mmio;
        schedState.domainMask[0] = 1;
        schedState.curKhz[0] = kPerfOpps[0];
        schedState.maxKhz[0] = kPerfOpps[15];
        schedState.sched[0].rateLimitAbs = governor::rateLimitUs(domain);
        schedState.sched[0].maxLevel = 15;
        auto &prime = schedState.domains[1];
        prime = makeDomain(kPrimeOpps);
        schedState.fcLock[1] = &lock1;
        schedState.tgTrackLock = &tgLock;
        schedState.fcSet[1].chan = &mmio1;
        schedState.domainMask[1] = 1ULL << 6;
        schedState.curKhz[1] = kPrimeOpps[0];
        schedState.maxKhz[1] = kPrimeOpps[15];
        schedState.sched[1].rateLimitAbs = governor::rateLimitUs(prime);
        schedState.sched[1].maxLevel = 15;
        schedState.fastSwitchReady = 1;
        schedState.inputBoostDurationAbs = uint64_t(governor::kInputBoostDurationMs) * 1000ULL;
        schedState.keyBoostDurationAbs = uint64_t(governor::kKeyBoostDurationMs) * 1000ULL;
        schedState.ticksPerMs = 1000ULL;
        clusterPolicy.reset();
        tracker.halfLife = uint64_t(governor::kPeltHalfLifeMs) * 1000ULL;
        tracker.perfPeakHoldAbs = uint64_t(governor::kPerfPeakHoldMs) * 1000ULL;
        tracker.primePeakHoldAbs = uint64_t(governor::kPrimePeakHoldMs) * 1000ULL;
        tracker.bgInheritAbs = uint64_t(governor::kBgInheritMs) * 1000ULL;
        tracker.burstClearAbs = uint64_t(governor::kBurstIdleClearMs) * 1000ULL;
        tracker.rapidWakeAbs = uint64_t(governor::kRapidWakeMs) * 1000ULL;
        tracker.base = mach_absolute_time();
        return true;
    }
};

#include "../ThermalServiceStart.inc"

struct TestDomain : Sm8750Thermal {
    TestDomain() {
        clockNow = 0;
        allClusters = 0;
        clusterPolicyEnabled = 1;
        registeredMockTgCount = 0;
        CHECK(start(nullptr));
        CHECK(installed.version == SCHED_PERFCONTROL_CALLBACKS_VERSION_6 && installed.csw && installed.state_update &&
              installed.thread_group_init && installed.thread_group_deinit && installed.thread_group_flags_update);
    }
    ~TestDomain() {
        unregisterPerfcontrol();
        registeredMockTgCount = 0;
    }
};

void testRegisteredQuantum()
{
    TestDomain hw;
    auto &domain = schedState.domains[0];
    constexpr uint64_t dispatch = 1000000;
    governor::ThreadLoad load{dispatch, governor::kUtilOne * 25 / 32, governor::kUtilOne / 16, 0, 0};
    perfcontrol_thread_data worker{PERFCONTROL_CLASS_NONUI, &load}, idle{PERFCONTROL_CLASS_IDLE, &load};
    clockNow = dispatch;
    installed.csw(CONTEXT_SWITCH, 0, dispatch, 0, &idle, &worker, nullptr, nullptr);
    CHECK(hw.mmio == domain.levels[0].key && schedState.levelChanges[0] == 0);
    const auto core = tracker.cores[0];
    const uint64_t quantum = dispatch + 10000;   // Normal AMP quantum, before the first 100 ms poll.
    clockNow = quantum + 1;
    installed.state_update(THREAD_GROUP_UPDATE, 0, quantum, 0, &worker, nullptr);
    installed.state_update(PERFCONTROL_ATTR_UPDATE, 0, quantum, 0, &worker, nullptr);
    installed.state_update(QUANTUM_EXPIRY, 0, quantum, 0, &idle, nullptr);
    installed.state_update(QUANTUM_EXPIRY, 0, quantum, 0, nullptr, nullptr);
    CHECK(hw.mmio == domain.levels[0].key && schedState.levelChanges[0] == 0);

    hw.lock.held = true;
    installed.state_update(QUANTUM_EXPIRY, 0, quantum, 0, &worker, nullptr);
    CHECK(hw.lock.held && hw.lock.misses == 1 && hw.mmio == domain.levels[0].key);
    hw.lock.held = false;
    installed.state_update(QUANTUM_EXPIRY, 0, quantum, 0, &worker, nullptr);
    CHECK(hw.mmio == domain.levels[1].key && schedState.sched[0].lastUpdate == clockNow);
    CHECK(schedState.levelChanges[0] == 1 && schedState.cswUpdates[0] == 0);
    CHECK(tracker.cores[0].slot == core.slot && tracker.cores[0].burstSlot == core.burstSlot &&
          load.stamp == dispatch);
}
// Stop between XNU loading the pointer and calling it, or after the callback
// has passed admission and is sampling the clock. Both dispatches still own IRQ.
void testUnregister(bool alreadyInside, bool skipIpi = false)
{
    TestDomain hw;
    Dispatch dispatch;
    remoteCpu = &dispatch;
    dispatch.skipIpi = skipIpi;
    governor::ThreadLoad load{};
    perfcontrol_thread_data worker{PERFCONTROL_CLASS_NONUI, &load};
    clockNow = 2000000;
    {
        std::lock_guard<std::mutex> irq(dispatch.irq);
        std::unique_lock<std::mutex> callback(dispatch.callback);
        const auto oldCsw = installed.csw;
        if (alreadyInside) stopOnClock = true;
        else dispatch.startStop();
        oldCsw(CONTEXT_SWITCH, 0, clockNow, 0, nullptr, &worker, nullptr, nullptr);
        CHECK(!installed.csw && !installed.state_update);
        CHECK(tracker.cores[0].rqRunning == alreadyInside);
        CHECK(dispatch.stop.wait_for(std::chrono::seconds(0)) == std::future_status::timeout);
        callback.unlock();
        if (skipIpi) dispatch.stop.wait();
    }
    dispatch.stop.get();
    CHECK(dispatch.slept == skipIpi);
    remoteCpu = nullptr;
    CHECK(hw.start(nullptr));
    CHECK(installed.csw && installed.state_update);
    installed.csw(CONTEXT_SWITCH, 0, ++clockNow, 0, nullptr, &worker, nullptr, nullptr);
    CHECK(tracker.cores[0].rqStamp == clockNow);
}

// A pre-IPI secondary can hold a callback pointer across stop and restart.
void testOldDispatchAfterRestart()
{
    TestDomain hw;
    Dispatch dispatch;
    dispatch.skipIpi = true;
    remoteCpu = &dispatch;
    std::lock_guard<std::mutex> irq(dispatch.irq);
    const auto old = installed;
    clockNow = 3000000;
    unregisterPerfcontrol();
    CHECK(hw.start(nullptr));

    // The new worker is already saturated at the minimum OPP. Releasing
    // that ceiling makes a wrongly admitted stale quantum observable in MMIO.
    ++clockNow;
    governor::ThreadLoad load{clockNow, governor::kUtilOne, governor::kUtilOne, 0, 0};
    perfcontrol_thread_data worker{PERFCONTROL_CLASS_NONUI, &load};
    auto &policy = schedState.sched[0];
    policy.maxLevel = 0;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, nullptr, &worker, nullptr, nullptr);
    CHECK(tracker.cores[0].rqRunning && schedState.levelChanges[0] == 0);
    policy.maxLevel = 15;
    for (uint64_t stale : {tracker.base - 1, tracker.base}) {
        old.state_update(QUANTUM_EXPIRY, 0, stale, 0, &worker, nullptr);
        CHECK(hw.mmio == schedState.domains[0].levels[0].key && schedState.levelChanges[0] == 0);
        old.csw(CONTEXT_SWITCH, 0, stale, 0, &worker, nullptr, nullptr, nullptr);
        CHECK(tracker.cores[0].rqRunning && tracker.cores[0].rqStamp == clockNow && load.stamp == clockNow);
    }
    installed.state_update(QUANTUM_EXPIRY, 0, ++clockNow, 0, &worker, nullptr);
    CHECK(hw.mmio == schedState.domains[0].levels[15].key && schedState.levelChanges[0] == 1);
    remoteCpu = nullptr;
}

void testInputBoost()
{
    TestDomain hw;
    const auto &perf = schedState.domains[0];
    const unsigned wantPerf = scmi::slowestAtLeast(perf, governor::kInputBoostFloorPerfKhz);
    CHECK(wantPerf > 0 && perf.levels[wantPerf].khz == governor::kInputBoostFloorPerfKhz);
    CHECK(governor::kInputBoostFloorPrimeKhz == 0u);

    // Touch/keyboard events boost the 6-core Perf cluster only; Prime stays untouched in idle/CPC.
    clockNow = 500000;
    boostInputNow();
    CHECK(hw.mmio == perf.levels[wantPerf].key && hw.mmio1 == 0u);
    CHECK(schedState.levelChanges[0] == 1 && schedState.levelChanges[1] == 0 && schedState.inputBoosts == 1);
    CHECK(memoryPeak[0] == 2092 * 4000);
    CHECK(tracker.boostFloorKhz(0, clockNow) == governor::kInputBoostFloorPerfKhz);
    CHECK(tracker.boostFloorKhz(1, clockNow) == 0u);
    CHECK(tracker.domainDemandKhz(1, clockNow, kPerfOpps[0], kPerfOpps[15], 0, 0) == governor::kInputBoostFloorPerfKhz);
    CHECK(tracker.domainDemandKhz(1ULL << 6, clockNow, kPrimeOpps[0], kPrimeOpps[15], 0, 1) == 0u);

    // Continuous drag extends the 120 ms deadline without issuing redundant MMIO writes.
    clockNow += 50000;
    boostInputNow();
    CHECK(schedState.levelChanges[0] == 1 && schedState.levelChanges[1] == 0 && schedState.inputBoosts == 2);
    CHECK(tracker.boostFloorKhz(0, clockNow + 119999) == governor::kInputBoostFloorPerfKhz);
    CHECK(tracker.boostFloorKhz(0, clockNow + 120000) == 0u);
    CHECK(tracker.boostFloorKhz(1, clockNow + 120000) == 0u);

    // Thermal ceiling strictly caps input boost.
    schedState.sched[0].maxLevel = 3;
    schedState.sched[0].nextLevel = 0;
    hw.mmio = 0;
    clockNow += 250000;
    boostInputNow();
    CHECK(hw.mmio == perf.levels[3].key);
    CHECK(tracker.domainDemandKhz(1, clockNow, kPerfOpps[0], kPerfOpps[15], perf.levels[3].khz, 0) ==
          perf.levels[3].khz);
}

void testStorageBoost()
{
    TestDomain hw;
    const auto &perf = schedState.domains[0];
    const unsigned wantPerf = scmi::slowestAtLeast(perf, governor::kInputBoostFloorPerfKhz);

    // The floor holds on Perf for as long as commands are in flight (Prime stays untouched),
    // and the next switch after them lowers the clock.
    clockNow = 500000;
    boostStorage(true);
    CHECK(hw.mmio == perf.levels[wantPerf].key && hw.mmio1 == 0u);
    CHECK(tracker.boostFloorKhz(0, clockNow) == governor::kInputBoostFloorPerfKhz);
    CHECK(tracker.boostFloorKhz(1, clockNow) == 0u);
    CHECK(!tracker.inputBoostActive(clockNow));
    governor::ThreadLoad light{clockNow, 0, 0, 0, 0};
    perfcontrol_thread_data waiter{PERFCONTROL_CLASS_NONUI, &light};
    clockNow += 5000000;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, nullptr, &waiter, nullptr, nullptr);
    CHECK(schedState.sched[0].nextLevel == wantPerf);
    boostStorage(false);
    CHECK(schedState.sched[0].nextLevel == wantPerf && tracker.boostFloorKhz(0, clockNow) == 0u);
    clockNow += 10000;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &waiter, nullptr, nullptr, nullptr);
    CHECK(schedState.sched[0].nextLevel < wantPerf);

    // Not while the governor is off.
    cpuMode = 1;
    hw.mmio = 0;
    boostStorage(true);
    CHECK(hw.mmio == 0);
    boostStorage(false);
    cpuMode = 2;
}

void testDropWithoutIdleAndBackgroundFloorExclusion()
{
    TestDomain hw;
    const auto &perf = schedState.domains[0];

    // 1. Dropping demand lowers OPP on a thread->thread switch without an intervening idle.
    const unsigned boostLevel = scmi::slowestAtLeast(perf, governor::kInputBoostFloorPerfKhz);
    schedState.inputBoostDurationAbs = 500;
    schedState.sched[0].rateLimitAbs = 1000;
    governor::ThreadLoad bg1{100000, governor::kUtilOne / 16, governor::kUtilOne / 16, 0, 0};
    governor::ThreadLoad bg2{100000, governor::kUtilOne / 16, governor::kUtilOne / 16, 0, 0};
    perfcontrol_thread_data bgT{PERFCONTROL_CLASS_BACKGROUND, &bg1};
    perfcontrol_thread_data bg2T{PERFCONTROL_CLASS_BACKGROUND, &bg2};
    clockNow = 900000;
    boostInputNow();
    CHECK(schedState.sched[0].nextLevel == boostLevel);
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, nullptr, &bgT, nullptr, nullptr);
    clockNow += 1000;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &bgT, &bg2T, nullptr, nullptr);
    CHECK(schedState.sched[0].nextLevel < boostLevel && memoryPeak[0] < 3187 * 4000);
    CHECK(hw.mmio == perf.levels[schedState.sched[0].nextLevel].key);

    // 2. BACKGROUND and UTILITY handoffs/rapid wakes never build burst or request the 1.69 GHz interactive floor.
    governor::ThreadLoad bgA{100000, governor::kUtilOne / 32, governor::kUtilOne / 32, 0, 0};
    governor::ThreadLoad bgB{100000, governor::kUtilOne / 32, governor::kUtilOne / 32, 0, 0};
    perfcontrol_thread_data bgAT{PERFCONTROL_CLASS_BACKGROUND, &bgA};
    perfcontrol_thread_data utilBT{PERFCONTROL_CLASS_UTILITY, &bgB};
    perfcontrol_thread_data idleT{PERFCONTROL_CLASS_IDLE, nullptr};
    clockNow += 500000;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &bg2T, &idleT, nullptr, nullptr);
    clockNow += 200;  // rapid wake (< 1 ms)
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &idleT, &bgAT, nullptr, nullptr);
    clockNow += 200;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &bgAT, &utilBT, nullptr, nullptr);
    clockNow += 200;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &utilBT, &bgAT, nullptr, nullptr);
    CHECK(tracker.coreInteractiveFloorKhz(0, clockNow) == 0u);
    CHECK((tracker.cores[0].burstSlot & 2047u) == 0u);

    // 3. NONUI, KERNEL, and REALTIME remain floor-eligible; switching to BACKGROUND/UTILITY drops the floor immediately.
    governor::ThreadLoad uiA{100000, governor::kUtilOne / 32, governor::kUtilOne / 32, 0, 0};
    governor::ThreadLoad uiB{100000, governor::kUtilOne / 32, governor::kUtilOne / 32, 0, 0};
    governor::ThreadLoad kernA{100000, governor::kUtilOne / 32, governor::kUtilOne / 32, 0, 0};
    governor::ThreadLoad rtA{100000, governor::kUtilOne / 32, governor::kUtilOne / 32, 0, 0};
    perfcontrol_thread_data uiAT{PERFCONTROL_CLASS_NONUI, &uiA};
    perfcontrol_thread_data uiBT{PERFCONTROL_CLASS_NONUI, &uiB};
    perfcontrol_thread_data kernT{PERFCONTROL_CLASS_KERNEL, &kernA};
    perfcontrol_thread_data rtT{PERFCONTROL_CLASS_REALTIME, &rtA};
    clockNow += 200;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &bgAT, &uiAT, nullptr, nullptr);
    clockNow += 200;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &uiAT, &uiBT, nullptr, nullptr);
    CHECK(tracker.coreInteractiveFloorKhz(0, clockNow) == governor::kInteractiveFloorKhz);
    clockNow += 200;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &uiBT, &kernT, nullptr, nullptr);
    CHECK(tracker.coreInteractiveFloorKhz(0, clockNow) == governor::kInteractiveFloorKhz);
    clockNow += 200;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &kernT, &rtT, nullptr, nullptr);
    CHECK(tracker.coreInteractiveFloorKhz(0, clockNow) == governor::kInteractiveFloorKhz);
    clockNow += 200;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &rtT, &utilBT, nullptr, nullptr);
    CHECK(tracker.coreInteractiveFloorKhz(0, clockNow) == 0u);

    // 4. Preempting a migrated high-util thread on a cold core must not dip below going idle,
    //    and demand must fall cleanly once the low-util preemptor switches out.
    clockNow += 500000;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &utilBT, &idleT, nullptr, nullptr);
    clockNow += 500000;
    governor::ThreadLoad heavy{clockNow, governor::kUtilOne, governor::kUtilOne, 0, 0};
    governor::ThreadLoad lightA{clockNow, governor::kUtilOne / 16, governor::kUtilOne / 16, 0, 0};
    governor::ThreadLoad lightB{clockNow, governor::kUtilOne / 16, governor::kUtilOne / 16, 0, 0};
    perfcontrol_thread_data heavyT{PERFCONTROL_CLASS_NONUI, &heavy};
    perfcontrol_thread_data lightAT{PERFCONTROL_CLASS_BACKGROUND, &lightA};
    perfcontrol_thread_data lightBT{PERFCONTROL_CLASS_BACKGROUND, &lightB};
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &idleT, &heavyT, nullptr, nullptr);
    const uint32_t busyKhz =
        tracker.domainDemandKhz(1, clockNow, kPerfOpps[15], kPerfOpps[15], 0, 0);
    CHECK(busyKhz == kPerfOpps[15]);
    clockNow += 100;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &heavyT, &lightAT, nullptr, nullptr);
    CHECK((tracker.cores[0].slot & 2047u) >= governor::kSlotOne * 9 / 10);
    CHECK((tracker.cores[0].fiSlot & 2047u) >= governor::kSlotOne * 9 / 10);
    CHECK(tracker.domainDemandKhz(1, clockNow, kPerfOpps[15], kPerfOpps[15], 0, 0) == kPerfOpps[15]);
    clockNow += 2000;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &lightAT, &lightBT, nullptr, nullptr);
    CHECK((tracker.cores[0].slot & 2047u) < governor::kSlotOne / 2);
    CHECK(tracker.domainDemandKhz(1, clockNow, kPerfOpps[15], kPerfOpps[15], 0, 0) < kPerfOpps[15] / 2);
}

void testShortBurstIdleDropWithoutStuckClock()
{
    TestDomain hw;
    schedState.coreDomain[6] = 1;
    const auto &perf = schedState.domains[0];
    const auto &prime = schedState.domains[1];
    perfcontrol_thread_data idleT{PERFCONTROL_CLASS_IDLE, nullptr};

    // 1. A 2.5 ms burst raises Prime; once its cores idle, the switch to idle itself must lower the cluster to
    //    OPP 0: no later switch would, and the next poll is up to 100 ms away.
    governor::ThreadLoad warm{10000, governor::kUtilOne / 32, governor::kUtilOne / 32,
                              (governor::kUtilOne * 85) / 100, 0};
    perfcontrol_thread_data warmT{PERFCONTROL_CLASS_NONUI, &warm};
    clockNow = 200000;
    installed.csw(CONTEXT_SWITCH, 6, clockNow, 0, &idleT, &warmT, nullptr, nullptr);
    CHECK(schedState.sched[1].nextLevel > 0 && hw.mmio1 == prime.levels[schedState.sched[1].nextLevel].key);

    // XNU thread_csw_callout passes event = IDLE when switching to an idle thread.
    clockNow += 2500;
    installed.csw(IDLE, 6, clockNow, 0, &warmT, &idleT, nullptr, nullptr);
    CHECK((tracker.cores[6].slot & (1ULL << 11)) == 0);
    CHECK(schedState.sched[1].nextLevel == 0);
    CHECK(hw.mmio1 == prime.levels[0].key);

    // 2. The same for a 460 us UI hand-off that had raised Perf to kInteractiveFloorKhz.
    governor::ThreadLoad uiA{10000, governor::kUtilOne / 32, governor::kUtilOne / 32, 0, 0};
    governor::ThreadLoad uiB{10000, governor::kUtilOne / 32, governor::kUtilOne / 32, 0, 0};
    perfcontrol_thread_data uiAT{PERFCONTROL_CLASS_UI, &uiA};
    perfcontrol_thread_data uiBT{PERFCONTROL_CLASS_UI, &uiB};
    clockNow = 500000;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &idleT, &uiAT, nullptr, nullptr);
    clockNow += 200;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &uiAT, &uiBT, nullptr, nullptr);
    clockNow += 200;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &uiBT, &uiAT, nullptr, nullptr);
    CHECK(schedState.sched[0].nextLevel > 0 && perf.levels[schedState.sched[0].nextLevel].khz >= governor::kInteractiveFloorKhz);

    clockNow += 60;
    installed.csw(IDLE, 0, clockNow, 0, &uiAT, &idleT, nullptr, nullptr);
    CHECK((tracker.cores[0].slot & (1ULL << 11)) == 0);
    CHECK(schedState.sched[0].nextLevel == 0);
    CHECK(hw.mmio == perf.levels[0].key);

    // After staying idle across a 100 ms poll interval, neither cluster may climb back up.
    clockNow += 100000;
    CHECK(tracker.domainDemandKhz(schedState.domainMask[0], clockNow, perf.levels[0].khz, schedState.maxKhz[0], 0, 0) <= perf.levels[0].khz);
    CHECK(tracker.domainDemandKhz(schedState.domainMask[1], clockNow, prime.levels[0].khz, schedState.maxKhz[1], 0, 1) <= prime.levels[0].khz);
}

void testEstimateFallsPerSleepNotPerPreemption()
{
    TestDomain hw;
    constexpr uint32_t est = (governor::kUtilOne * 85) / 100, low = governor::kUtilOne / 32;
    governor::ThreadLoad heavy{10000, low, low, est, 0}, other{10000, low, low, 0, 0};
    perfcontrol_thread_data idleT{PERFCONTROL_CLASS_IDLE, nullptr};
    perfcontrol_thread_data heavyT{PERFCONTROL_CLASS_NONUI, &heavy}, otherT{PERFCONTROL_CLASS_KERNEL, &other};
    clockNow = 200000;
    heavyT.scheduling_latency_at_same_basepri = clockNow - heavy.stamp;   // runnable since it left the core
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &idleT, &heavyT, nullptr, nullptr);
    for (unsigned i = 0; i < 4; ++i) {
        clockNow += 100;
        installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &heavyT, &otherT, nullptr, nullptr);
        clockNow += 300;
        heavyT.scheduling_latency_at_same_basepri = 300;
        installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &otherT, &heavyT, nullptr, nullptr);
    }
    CHECK(heavy.fiEst == est);

    clockNow += 100;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &heavyT, &idleT, nullptr, nullptr);
    const uint32_t left = heavy.fiUtil;
    CHECK(left < est / 2);
    clockNow += 10000;
    heavyT.scheduling_latency_at_same_basepri = 10;   // woken 10 us ago
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &idleT, &heavyT, nullptr, nullptr);
    CHECK(heavy.fiEst == est - ((est - left) >> 2));
}

void testThreadGroupDynamicPlacement()
{
    MockTg tgApp{0, 100, cluster::kTgFlagApplication, CLUSTER_TYPE_SMP, 0};
    MockTg tgCrit{0, 101, cluster::kTgFlagCritical, CLUSTER_TYPE_SMP, 0};
    MockTg tgBg{0, cluster::kTgIdBackground, 0, CLUSTER_TYPE_SMP, 0};
    MockTg tgGame{0, 102, cluster::kTgFlagGameMode, CLUSTER_TYPE_SMP, 0};

    // Register existing TGs before start() to verify thread_group_resync(TRUE) initializes all to E.
    Sm8750Thermal hw;
    clockNow = 100000;
    allClusters = 0;
    clusterPolicyEnabled = 1;
    registeredMockTgs[0] = &tgApp;
    registeredMockTgs[1] = &tgCrit;
    registeredMockTgs[2] = &tgBg;
    registeredMockTgs[3] = &tgGame;
    registeredMockTgCount = 4;
    CHECK(hw.start(nullptr));
    CHECK(tgApp.rec == CLUSTER_TYPE_E && tgCrit.rec == CLUSTER_TYPE_E &&
          tgBg.rec == CLUSTER_TYPE_E && tgGame.rec == CLUSTER_TYPE_E);

    // 1. Heavy background TG stays pinned to E even at 100% utilisation.
    schedState.curKhz[0] = kPerfOpps[15];
    governor::ThreadLoad bgLoad{clockNow, governor::kUtilOne, governor::kUtilOne, governor::kUtilOne, 0};
    perfcontrol_thread_data bgT{PERFCONTROL_CLASS_NONUI, &bgLoad, 0, &tgBg.machineData};
    for (unsigned i = 0; i < 6; ++i) {
        clockNow += 10000;
        installed.state_update(QUANTUM_EXPIRY, 0, clockNow, 0, &bgT, nullptr);
    }
    CHECK(tgBg.rec == CLUSTER_TYPE_E);

    // 2. Uninterrupted heavy App thread on Perf promotes E -> P via QUANTUM_EXPIRY (~20 ms) and cools back to E.
    governor::ThreadLoad appLoad{clockNow, governor::kUtilOne, governor::kUtilOne, governor::kUtilOne, 0};
    perfcontrol_thread_data appT{PERFCONTROL_CLASS_NONUI, &appLoad, 0, &tgApp.machineData};
    perfcontrol_thread_data idleT{PERFCONTROL_CLASS_IDLE, nullptr, 0, nullptr};
    // First quantum (10 ms): dwell = 10 ms < 16 ms -> stays on E.
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &idleT, &appT, nullptr, nullptr);
    clockNow += 10000;
    installed.state_update(QUANTUM_EXPIRY, 0, clockNow, 0, &appT, nullptr);
    CHECK(tgApp.rec == CLUSTER_TYPE_E);
    // Second quantum (+10 ms -> dwell = 20 ms >= 16 ms): promotes to Prime!
    clockNow += 10000;
    installed.state_update(QUANTUM_EXPIRY, 0, clockNow, 0, &appT, nullptr);
    CHECK(tgApp.rec == CLUSTER_TYPE_P && clusterPolicy.upMigrations == 1u);

    // Low-load phase: stays on P briefly, then demotes back to E after 48 ms below 45%.
    appLoad.util = governor::kUtilOne / 8;
    appLoad.fiUtil = governor::kUtilOne / 8;
    appLoad.fiEst = governor::kUtilOne / 8;
    for (unsigned i = 0; i < 10; ++i) {
        clockNow += 12000;
        appLoad.stamp = clockNow;
        installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &idleT, &appT, nullptr, nullptr);
    }
    CHECK(tgApp.rec == CLUSTER_TYPE_E && clusterPolicy.downMigrations == 1u);

    // 3. Critical (WindowServer) promotes immediately when scheduling latency >= 2 ms.
    governor::ThreadLoad wsLoad{clockNow, governor::kUtilOne / 2, governor::kUtilOne / 2, governor::kUtilOne / 2, 0};
    perfcontrol_thread_data wsT{PERFCONTROL_CLASS_UI, &wsLoad, 2500, &tgCrit.machineData};
    clockNow += 5000;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &idleT, &wsT, nullptr, nullptr);
    CHECK(tgCrit.rec == CLUSTER_TYPE_P);

    // 4. Game mode promotes rapidly at 50% util (>= 8 ms), and flags_update adding EFFICIENT demotes it to E.
    governor::ThreadLoad gameLoad{clockNow, governor::kUtilOne / 2, governor::kUtilOne / 2, governor::kUtilOne / 2, 0};
    perfcontrol_thread_data gameT{PERFCONTROL_CLASS_USER_INITIATED, &gameLoad, 0, &tgGame.machineData};
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &idleT, &gameT, nullptr, nullptr);
    clockNow += 10000;
    installed.state_update(QUANTUM_EXPIRY, 0, clockNow, 0, &gameT, nullptr);
    CHECK(tgGame.rec == CLUSTER_TYPE_P);
    tgGame.flags = cluster::kTgFlagEfficient;
    auto desc = tgGame.descriptor();
    installed.thread_group_flags_update(&desc);
    CHECK(tgGame.rec == CLUSTER_TYPE_E);

    // 5. Low Power Mode immediately demotes non-critical P-group back to E while letting stalled Critical survive.
    appLoad.util = governor::kUtilOne;
    appLoad.fiUtil = governor::kUtilOne;
    appLoad.fiEst = governor::kUtilOne;
    clockNow += 40000;  // let 32 ms post-demotion cooldown expire before re-promoting
    for (unsigned i = 0; i < 3; ++i) {
        clockNow += 10000;
        appLoad.stamp = clockNow;
        installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &idleT, &appT, nullptr, nullptr);
    }
    CHECK(tgApp.rec == CLUSTER_TYPE_P);
    __atomic_store_n(&schedState.primePolicy, uint8_t(cluster::PrimePolicy::LowPower), __ATOMIC_RELEASE);
    clockNow += 10000;
    installed.state_update(QUANTUM_EXPIRY, 0, clockNow, 0, &appT, nullptr);
    CHECK(tgApp.rec == CLUSTER_TYPE_E);

    // 6. Cold launch after boot resync: a newly spawned UI_APP starts immediately on Prime with fastPeak
    //    and 50% interactive initial util, then demotes to E after the 250 ms launch window if idle.
    __atomic_store_n(&schedState.primePolicy, uint8_t(cluster::PrimePolicy::Normal), __ATOMIC_RELEASE);
    MockTg tgCold{0, 103, cluster::kTgFlagUiApp, CLUSTER_TYPE_SMP, 0};
    registeredMockTgs[4] = &tgCold;
    registeredMockTgCount = 5;
    auto coldDesc = tgCold.descriptor();
    clockNow += 10000;
    installed.thread_group_init(&coldDesc);
    CHECK(tgCold.rec == CLUSTER_TYPE_P && clusterPolicy.launchBoosts >= 1u);
    CHECK(cluster::ClusterPolicy::launchActive(&tgCold.machineData));
    governor::ThreadLoad coldMain{};
    perfcontrol_thread_data coldT{PERFCONTROL_CLASS_UI, &coldMain, 0, &tgCold.machineData};
    schedState.coreDomain[6] = 1;
    installed.csw(CONTEXT_SWITCH, 6, clockNow, 0, &idleT, &coldT, nullptr, nullptr);
    CHECK(coldMain.util == governor::kInitUtilInteractive &&
          tracker.cores[6].fastPeak == (governor::kFastPeakPerf | governor::kFastPeakPrime));
    // After 250 ms launch window with idle load, cold-launched app clears launch flag and returns to Perf.
    coldMain.util = governor::kUtilOne / 16;
    coldMain.fiUtil = governor::kUtilOne / 16;
    coldMain.fiEst = governor::kUtilOne / 16;
    clockNow += 260000;
    coldMain.stamp = clockNow;
    installed.csw(CONTEXT_SWITCH, 6, clockNow, 0, &idleT, &coldT, nullptr, nullptr);
    CHECK(!cluster::ClusterPolicy::launchActive(&tgCold.machineData) && tgCold.rec == CLUSTER_TYPE_E);

    // 7. Atomic cluster load summary caches within 4 ms and refreshes after 4 ms, and gates cold-launch
    //    when both Prime cores are saturated.
    schedState.domainMask[0] = 0x3fULL;
    schedState.domainMask[1] = (1ULL << 6) | (1ULL << 7);
    schedState.coreDomain[7] = 1;
    clockNow += 20000;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &appT, &idleT, nullptr, nullptr);
    __atomic_store_n(&schedState.clusterSummaryWord, 0ULL, __ATOMIC_RELEASE);
    governor::ThreadLoad p6{clockNow, governor::kUtilOne, governor::kUtilOne, governor::kUtilOne, 0};
    governor::ThreadLoad p7{clockNow, governor::kUtilOne, governor::kUtilOne, governor::kUtilOne, 0};
    perfcontrol_thread_data p6T{PERFCONTROL_CLASS_NONUI, &p6}, p7T{PERFCONTROL_CLASS_NONUI, &p7};
    installed.csw(CONTEXT_SWITCH, 6, clockNow, 0, &idleT, &p6T, nullptr, nullptr);
    installed.csw(CONTEXT_SWITCH, 7, clockNow, 0, &idleT, &p7T, nullptr, nullptr);
    const auto sumNow = readClusterSummary(clockNow);
    CHECK(sumNow.valid && sumNow.primeSaturated && sumNow.perfBusyCores == 0);
    // Launch boost is rejected while Prime is saturated.
    MockTg tgColdSat{0, 104, cluster::kTgFlagUiApp, CLUSTER_TYPE_SMP, 0};
    registeredMockTgs[5] = &tgColdSat;
    registeredMockTgCount = 6;
    auto satDesc = tgColdSat.descriptor();
    installed.thread_group_init(&satDesc);
    CHECK(tgColdSat.rec == CLUSTER_TYPE_E && !cluster::ClusterPolicy::launchActive(&tgColdSat.machineData));
    // Releasing core 7 within < 4 ms still reads cached summary until 4 ms elapses.
    clockNow += 2000;
    installed.csw(CONTEXT_SWITCH, 7, clockNow, 0, &p7T, &idleT, nullptr, nullptr);
    CHECK(readClusterSummary(clockNow).primeSaturated);
    // Active input uses 2 ms TTL (no per-csw stampede): at +2 ms it refreshes cleanly without force-bypassing < 2 ms.
    CHECK(!readClusterSummary(clockNow, 2u).primeSaturated);
    clockNow += 3000;  // +5 ms total -> refreshes under 4 ms TTL too
    CHECK(!readClusterSummary(clockNow).primeSaturated);

    // 7b. Idle P-group sweep demotes sleeping P-groups at >= 120 ms, ThermalTrim sweep sheds non-Critical
    //     medium/light P-groups immediately, and LowPower sweep sheds all non-Critical while keeping Critical.
    MockTg tgIdleP{0, 105, cluster::kTgFlagUiApp, CLUSTER_TYPE_SMP, 0};
    registeredMockTgs[6] = &tgIdleP;
    registeredMockTgCount = 7;
    auto idlePDesc = tgIdleP.descriptor();
    installed.thread_group_init(&idlePDesc);
    CHECK(tgIdleP.rec == CLUSTER_TYPE_P);
    clockNow += 100000;  // 100 ms < 120 ms -> stays on P
    sweepTrackedPrimeTgs(clockNow, cluster::PrimePolicy::Normal, false);
    CHECK(tgIdleP.rec == CLUSTER_TYPE_P);
    clockNow += 25000;   // 125 ms >= 120 ms -> idle sweep demotes to E before next light wakeup!
    sweepTrackedPrimeTgs(clockNow, cluster::PrimePolicy::Normal, false);
    CHECK(tgIdleP.rec == CLUSTER_TYPE_E && clusterPolicy.idleDemotes >= 1u);
    // ThermalTrim sweep demotes a non-Critical light/medium P-group immediately while keeping Critical intact.
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &idleT, &wsT, nullptr, nullptr);
    MockTg tgLpmP{0, 106, cluster::kTgFlagUiApp, CLUSTER_TYPE_SMP, 0};
    registeredMockTgs[7] = &tgLpmP;
    registeredMockTgCount = 8;
    auto lpmPDesc = tgLpmP.descriptor();
    installed.thread_group_init(&lpmPDesc);
    CHECK(tgLpmP.rec == CLUSTER_TYPE_P && tgCrit.rec == CLUSTER_TYPE_P);
    clockNow += 10000;
    sweepTrackedPrimeTgs(clockNow, cluster::PrimePolicy::ThermalTrim, false);
    CHECK(tgLpmP.rec == CLUSTER_TYPE_E && tgCrit.rec == CLUSTER_TYPE_P);
    // LowPower sweep also sheds non-Critical P-group while preserving active Critical group (tgCrit).
    installed.thread_group_init(&lpmPDesc);
    CHECK(tgLpmP.rec == CLUSTER_TYPE_P && tgCrit.rec == CLUSTER_TYPE_P);
    clockNow += 10000;
    sweepTrackedPrimeTgs(clockNow, cluster::PrimePolicy::LowPower, false);
    CHECK(tgLpmP.rec == CLUSTER_TYPE_E && tgCrit.rec == CLUSTER_TYPE_P);

    // 7b2. End-to-end contextSwitch stale-fiEst test: a UI_APP thread on Prime whose burst ended (fiEst = 90%)
    //      waking after 150 ms sleep for a 200 us light slice must demote to E on that wakeup rather than
    //      remaining pinned on Prime across 5+ sleeps while fiEst steps down 0.75x per sleep.
    MockTg tgPeriodic{0, 107, cluster::kTgFlagUiApp, CLUSTER_TYPE_SMP, 0};
    registeredMockTgs[8] = &tgPeriodic;
    registeredMockTgCount = 9;
    auto periodicDesc = tgPeriodic.descriptor();
    installed.thread_group_init(&periodicDesc);
    CHECK(tgPeriodic.rec == CLUSTER_TYPE_P);
    // Clear launch flag by transitioning tgPeriodic into steady-state Prime with high prior demand (900).
    tgPeriodic.machineData = cluster::detail::pack(
        ticksToMs(clockNow), 900u, 0u, cluster::detail::kClsInitialized | cluster::detail::kClsUiApp,
        cluster::detail::kRecP);
    governor::ThreadLoad periodicLoad{clockNow, governor::kUtilOne * 9 / 10, governor::kUtilOne * 9 / 10,
                                      governor::kUtilOne * 9 / 10, kPrimeOpps[15]};
    perfcontrol_thread_data periodicT{PERFCONTROL_CLASS_UI, &periodicLoad, 0, &tgPeriodic.machineData};
    clockNow += 150000;  // 150 ms sleep: fiUtil decays < 1%, while fiEst only drops ~25% (to ~68%)
    periodicT.scheduling_latency_at_same_basepri = 50;
    installed.csw(CONTEXT_SWITCH, 6, clockNow, 0, &idleT, &periodicT, nullptr, nullptr);
    CHECK(periodicLoad.fiEst > governor::kUtilOne * 6 / 10 && periodicLoad.fiUtil < governor::kUtilOne / 16);
    CHECK(tgPeriodic.rec == CLUSTER_TYPE_E);

    // 7c. PERFCONTROL_ATTR_UPDATE / THREAD_GROUP_UPDATE clears lowQosCap on QoS inheritance and raises OPP.
    governor::ThreadLoad piLoad{clockNow, governor::kUtilOne, governor::kUtilOne, governor::kUtilOne, kPerfOpps[15]};
    perfcontrol_thread_data piBg{PERFCONTROL_CLASS_BACKGROUND, &piLoad, 0, &tgBg.machineData};
    clockNow += 20000;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &idleT, &piBg, nullptr, nullptr);
    CHECK(tracker.cores[0].lowQosCap == 1 &&
          schedState.domains[0].levels[schedState.sched[0].nextLevel].khz <= governor::kPerfHispeedKhz);
    perfcontrol_thread_data piUpgraded{PERFCONTROL_CLASS_UI, &piLoad, 0, &tgApp.machineData};
    clockNow += 2000;
    installed.state_update(PERFCONTROL_ATTR_UPDATE, 0, clockNow, 0, &piUpgraded, nullptr);
    CHECK(tracker.cores[0].lowQosCap == 0 &&
          (tracker.cores[0].fastPeak & governor::kFastPeakPerf) != 0 &&
          schedState.domains[0].levels[schedState.sched[0].nextLevel].khz > governor::kPerfHispeedKhz);

    // 7d. Lightweight keyboard boost raises Perf to 1.3632 GHz (1555 MHz DDR step, NOT 3187 MHz) for 80 ms
    //     without activating inputBoostActive().
    installed.csw(CONTEXT_SWITCH, 0, clockNow + 1000, 0, &piUpgraded, &idleT, nullptr, nullptr);
    clockNow += 5000;
    installed.csw(CONTEXT_SWITCH, 0, clockNow, 0, &idleT, &idleT, nullptr, nullptr);
    schedState.sched[0].nextLevel = 0;
    schedState.sched[0].lastUpdate = 0;
    boostKeyNow();
    const uint32_t keyKhz = schedState.domains[0].levels[schedState.sched[0].nextLevel].khz;
    CHECK(keyKhz == governor::kKeyBoostFloorPerfKhz && memoryPeak[0] == 1555 * 4000 &&
          !tracker.inputBoostActive(clockNow) && tracker.keyBoostActive(clockNow) && schedState.keyBoosts == 1u);
    CHECK(!tracker.keyBoostActive(clockNow + uint64_t(governor::kKeyBoostDurationMs) * 1000ULL));

    // 7e. Live cluster_policy=0 A/B toggle restores CLUSTER_TYPE_SMP cleanly.
    __atomic_store_n(&clusterPolicyEnabled, 0, __ATOMIC_RELEASE);
    sweepTrackedPrimeTgs(clockNow, cluster::PrimePolicy::Normal, true);
    CHECK(tgCrit.rec == CLUSTER_TYPE_SMP);
    evaluateThreadGroup(&appT, 500, 500, 0, clockNow);
    CHECK(tgApp.rec == CLUSTER_TYPE_SMP);
    __atomic_store_n(&clusterPolicyEnabled, 1, __ATOMIC_RELEASE);

    clockNow += 20000;
    evaluateThreadGroup(&appT, 0, 0, 0, clockNow);
    CHECK(tgApp.rec == CLUSTER_TYPE_E);
    // An obsolete demotion cannot remove a later promotion. A full registry backs off cleanly without stranding P.
    for (auto &entry : schedState.trackedPrimeTgs) entry = &tgBg.machineData;
    installed.thread_group_init(&idlePDesc);
    CHECK(tgIdleP.rec == CLUSTER_TYPE_E);
    CHECK(cluster::detail::unpackRec(tgIdleP.machineData) == cluster::detail::kRecE);
    CHECK((cluster::detail::unpackHold(tgIdleP.machineData) & cluster::detail::kHoldCooldownBit) != 0u);
    const uint64_t upBeforeRetry = clusterPolicy.upMigrations;
    perfcontrol_thread_data idlePT{PERFCONTROL_CLASS_UI, &appLoad, 0, &tgIdleP.machineData};
    evaluateThreadGroup(&idlePT, 950, 950, 0, clockNow + 5000);
    CHECK(tgIdleP.rec == CLUSTER_TYPE_E && clusterPolicy.upMigrations == upBeforeRetry);
    for (auto &entry : schedState.trackedPrimeTgs) entry = nullptr;
    installed.thread_group_init(&idlePDesc);
    CHECK(tgIdleP.rec == CLUSTER_TYPE_P);
    publishTg(&tgIdleP.machineData, cluster::Recommendation::E);
    CHECK(tgIdleP.rec == CLUSTER_TYPE_P);
    sweepTrackedPrimeTgs(clockNow, cluster::PrimePolicy::LowPower, false);
    CHECK(tgIdleP.rec == CLUSTER_TYPE_E);

    // 8. Unregister triggers thread_group_resync(FALSE) -> tgDeinit restores CLUSTER_TYPE_SMP on all groups.
    unregisterPerfcontrol();
    CHECK(tgApp.rec == CLUSTER_TYPE_SMP && tgCrit.rec == CLUSTER_TYPE_SMP &&
          tgBg.rec == CLUSTER_TYPE_SMP && tgGame.rec == CLUSTER_TYPE_SMP &&
          tgCold.rec == CLUSTER_TYPE_SMP && tgColdSat.rec == CLUSTER_TYPE_SMP &&
          tgIdleP.rec == CLUSTER_TYPE_SMP && tgLpmP.rec == CLUSTER_TYPE_SMP &&
          tgPeriodic.rec == CLUSTER_TYPE_SMP);
    CHECK(tgApp.machineData == 0ULL && tgCrit.machineData == 0ULL &&
          tgBg.machineData == 0ULL && tgGame.machineData == 0ULL &&
          tgCold.machineData == 0ULL && tgColdSat.machineData == 0ULL &&
          tgIdleP.machineData == 0ULL && tgLpmP.machineData == 0ULL &&
          tgPeriodic.machineData == 0ULL);
    registeredMockTgCount = 0;
}

}  // namespace registered_callbacks
