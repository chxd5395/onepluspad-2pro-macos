// SPDX-License-Identifier: BSD-2-Clause-Patent
// The thread-load snapshots advance only on real context switches.
governor::Tracker tracker;
cluster::ClusterPolicy clusterPolicy;
// Shared by scheduler callbacks and the thermal work loop.
struct SchedState {
    scmi::Domain domains[2]{};
    scmi::FastChannel fcSet[2]{};
    int8_t coreDomain[governor::Tracker::kCores]{};
    uint64_t domainMask[2]{};
    uint32_t maxKhz[2]{};
    uint32_t curKhz[2]{};
    governor::SchedutilDomain sched[2]{};
    IOSimpleLock *fcLock[2]{};
    IOSimpleLock *tgTrackLock = nullptr;
    static constexpr unsigned kMaxTrackedPrimeTgs = 16;
    void *trackedPrimeTgs[kMaxTrackedPrimeTgs]{};
    uint64_t levelChanges[2]{};
    uint64_t cswUpdates[2]{};
    uint64_t inputBoostDurationAbs = 0;
    uint64_t keyBoostDurationAbs = 0;
    uint64_t inputBoosts = 0;
    uint64_t keyBoosts = 0;
    uint64_t ticksPerMs = 0;
    // Lock-free 64-bit cluster load snapshot shared across all CPUs (refreshed lazily <= 4 ms):
    //   [63:28] stampMs (36b) | [27:18] perfAvgPm (10b) | [17:14] perfBusyCores (4b) |
    //   [13] primeSaturated (1b) | [12] valid (1b)
    uint64_t clusterSummaryWord = 0;
    uint32_t callbackState = 0;  // bit 0 admits callbacks, the upper bits count users
    uint32_t fastSwitchReady = 0;
    uint32_t tgDataReady = 0;
    uint32_t resyncingTgs = 0;
    uint8_t primePolicy = 0;     // cluster::PrimePolicy
} schedState;
// Admission and counting share one atomic operation so stop cannot see zero
// between an entrant observing the open gate and acquiring its reference.
constexpr uint32_t kOpen = 1, kUser = 2;
struct CallbackScope {
    const bool admitted = (__atomic_fetch_add(&schedState.callbackState, kUser, __ATOMIC_ACQUIRE) & kOpen) != 0;
    ~CallbackScope() { __atomic_fetch_sub(&schedState.callbackState, kUser, __ATOMIC_RELEASE); }
    bool accepts(uint64_t timestamp) const {
        // XNU samples the event before it loads the function pointer. A saved
        // pointer invoked after restart still carries the previous run's time.
        return admitted && timestamp > tracker.base;
    }
};
// Serialises a domain's fast-channel writers (Linux sugov_update_shared's update_lock): the scheduler
// callbacks on its cores and the thermal poll. Allocated once and never freed.
struct FcGuard {
    IOSimpleLock *lock;
    IOInterruptState state;
    explicit FcGuard(IOSimpleLock *l) : lock(l), state(IOSimpleLockLockDisableInterrupt(l)) {}
    ~FcGuard() { IOSimpleLockUnlockEnableInterrupt(lock, state); }
    FcGuard(const FcGuard &) = delete;
    FcGuard &operator=(const FcGuard &) = delete;
};
// The scheduler keeps 64 bytes per thread for the controller (osfmk/arm/thread.h perfcontrol_state).
static_assert(sizeof(governor::ThreadLoad) <= 64, "perfcontrol state");
// With the domain's lock held once the callbacks are in: the last report is then the last frequency's.
void setFrequency(unsigned d, uint32_t khz) {
    __atomic_store_n(&schedState.curKhz[d], khz, __ATOMIC_RELEASE);
    sm8750_bandwidth(SM8750_BANDWIDTH_CPU0 + d, 0, governor::memoryKbps(d, khz));
}
governor::ThreadLoad *threadLoad(struct perfcontrol_thread_data *thread) {
    return thread && thread->perfctl_class != PERFCONTROL_CLASS_IDLE ?
        static_cast<governor::ThreadLoad *>(thread->perfctl_state) : nullptr;
}
bool interactiveFloorEligible(const struct perfcontrol_thread_data *thread) {
    return thread &&
           thread->perfctl_class != PERFCONTROL_CLASS_IDLE &&
           thread->perfctl_class != PERFCONTROL_CLASS_BACKGROUND &&
           thread->perfctl_class != PERFCONTROL_CLASS_UTILITY;
}
cluster::PrimePolicy currentPrimePolicy() {
    return static_cast<cluster::PrimePolicy>(__atomic_load_n(&schedState.primePolicy, __ATOMIC_RELAXED));
}
bool interactiveInitEligible(const struct perfcontrol_thread_data *thread) {
    if (!thread) return false;
    switch (thread->perfctl_class) {
        case PERFCONTROL_CLASS_REALTIME:
        case PERFCONTROL_CLASS_ABOVEUI:
        case PERFCONTROL_CLASS_UI:
        case PERFCONTROL_CLASS_USER_INITIATED:
            return true;
        default:
            break;
    }
    return thread->thread_group_data &&
           __atomic_load_n(&schedState.tgDataReady, __ATOMIC_ACQUIRE) &&
           cluster::ClusterPolicy::launchActive(thread->thread_group_data);
}
uint8_t fastPeakFlags(const struct perfcontrol_thread_data *thread) {
    if (!thread || currentPrimePolicy() != cluster::PrimePolicy::Normal) return governor::kFastPeakNone;
    uint8_t flags = interactiveInitEligible(thread) ? governor::kFastPeakPerf : governor::kFastPeakNone;
    if (thread->perfctl_class == PERFCONTROL_CLASS_REALTIME ||
        (thread->thread_group_data &&
         __atomic_load_n(&schedState.tgDataReady, __ATOMIC_ACQUIRE) &&
         cluster::ClusterPolicy::fastPeakEligible(thread->thread_group_data))) {
        flags |= governor::kFastPeakPerf | governor::kFastPeakPrime;
    }
    return flags;
}
cluster::PerfClass toPerfClass(int cls) {
    switch (cls) {
        case PERFCONTROL_CLASS_IDLE:           return cluster::PerfClass::Idle;
        case PERFCONTROL_CLASS_BACKGROUND:     return cluster::PerfClass::Background;
        case PERFCONTROL_CLASS_UTILITY:        return cluster::PerfClass::Utility;
        case PERFCONTROL_CLASS_NONUI:          return cluster::PerfClass::NonUi;
        case PERFCONTROL_CLASS_USER_INITIATED: return cluster::PerfClass::UserInitiated;
        case PERFCONTROL_CLASS_UI:             return cluster::PerfClass::Ui;
        case PERFCONTROL_CLASS_ABOVEUI:        return cluster::PerfClass::AboveUi;
        case PERFCONTROL_CLASS_REALTIME:       return cluster::PerfClass::Realtime;
        case PERFCONTROL_CLASS_KERNEL:         return cluster::PerfClass::Kernel;
        default:                               return cluster::PerfClass::NonUi;
    }
}
uint64_t ticksToMs(uint64_t ticks) {
    const uint64_t perMs = schedState.ticksPerMs;
    return perMs ? (ticks / perMs) : (ticks / 1000ULL);
}
uint64_t ticksToUs(uint64_t ticks) {
    const uint64_t perMs = schedState.ticksPerMs;
    if (!perMs) return ticks;
    const uint64_t cap = perMs * 1000ULL;
    if (ticks > cap) ticks = cap;
    return (ticks * 1000ULL) / perMs;
}
constexpr uint32_t kClusterSummaryRefreshMs = 4u;
struct ClusterLoadSnapshot {
    uint64_t stampMs = 0;
    uint32_t perfAvgPm = 0;
    uint8_t perfBusyCores = 0;
    bool primeSaturated = false;
    bool valid = false;
};
ClusterLoadSnapshot unpackClusterSummary(uint64_t w) {
    ClusterLoadSnapshot s;
    s.stampMs = w >> 28;
    s.perfAvgPm = uint32_t((w >> 18) & 1023u);
    s.perfBusyCores = uint8_t((w >> 14) & 15u);
    s.primeSaturated = ((w >> 13) & 1u) != 0;
    s.valid = ((w >> 12) & 1u) != 0;
    return s;
}
uint64_t packClusterSummary(uint64_t stampMs, uint32_t perfAvgPm, uint8_t perfBusyCores, bool primeSaturated) {
    const uint64_t ms = stampMs & cluster::detail::kMsMask;
    const uint64_t avg = perfAvgPm > 1000u ? 1000u : perfAvgPm;
    const uint64_t busy = perfBusyCores > 15u ? 15u : perfBusyCores;
    return (ms << 28) | (avg << 18) | (busy << 14) | (uint64_t(primeSaturated ? 1u : 0u) << 13) | (1ULL << 12);
}
ClusterLoadSnapshot readClusterSummary(uint64_t timestamp, uint32_t maxAgeMs = kClusterSummaryRefreshMs) {
    const uint64_t nowMs = ticksToMs(timestamp);
    const uint64_t raw = __atomic_load_n(&schedState.clusterSummaryWord, __ATOMIC_ACQUIRE);
    ClusterLoadSnapshot s = unpackClusterSummary(raw);
    if (s.valid && cluster::detail::elapsedMs(s.stampMs, nowMs) < maxAgeMs)
        return s;
    const auto perfSum = tracker.domainLoadSummary(schedState.domainMask[0], timestamp,
                                                   governor::kCoreBusyThresholdPermille);
    const auto primeSum = tracker.domainLoadSummary(schedState.domainMask[1], timestamp,
                                                    governor::kCoreBusyThresholdPermille);
    const uint64_t next = packClusterSummary(nowMs, perfSum.avgPermille, perfSum.busyCores, primeSum.allBusy);
    __atomic_store_n(&schedState.clusterSummaryWord, next, __ATOMIC_RELEASE);
    return unpackClusterSummary(next);
}
bool trackPrimeTgLocked(void *tgData) {
    int freeIdx = -1;
    for (unsigned i = 0; i < SchedState::kMaxTrackedPrimeTgs; ++i) {
        if (schedState.trackedPrimeTgs[i] == tgData) return true;
        if (freeIdx < 0 && !schedState.trackedPrimeTgs[i]) freeIdx = int(i);
    }
    if (freeIdx < 0) return false;
    schedState.trackedPrimeTgs[freeIdx] = tgData;
    return true;
}
void untrackPrimeTgLocked(void *tgData) {
    for (unsigned i = 0; i < SchedState::kMaxTrackedPrimeTgs; ++i) {
        if (schedState.trackedPrimeTgs[i] == tgData) schedState.trackedPrimeTgs[i] = nullptr;
    }
}
void applyTgRecommendation(void *tgData, cluster::Recommendation rec) {
    if (!tgData || rec == cluster::Recommendation::None) return;
    const cluster_type_t target = rec == cluster::Recommendation::P ? CLUSTER_TYPE_P
                                : rec == cluster::Recommendation::E ? CLUSTER_TYPE_E
                                                                    : CLUSTER_TYPE_SMP;
    sched_perfcontrol_thread_group_recommend(tgData, target);
}
// Only transitions take this lock. XNU's P recommendation takes the pset lock,
// so publish P outside the tracking lock and reconcile a concurrent sweep afterwards.
void publishTg(void *tgData, cluster::Recommendation change) {
    using namespace cluster;
    if (!tgData || !schedState.tgTrackLock || change == Recommendation::None) return;
    auto *slot = static_cast<uint64_t *>(tgData);
    {
        FcGuard guard(schedState.tgTrackLock);
        uint64_t word = __atomic_load_n(slot, __ATOMIC_ACQUIRE);
        if (detail::unpackRec(word) != uint8_t(change)) return;
        if (change != Recommendation::P) {
            untrackPrimeTgLocked(tgData);
            applyTgRecommendation(tgData, change);
            return;
        }
        if (!trackPrimeTgLocked(tgData)) {
            // A full table cannot expire a new P group. Back off briefly (30 ms) so hot csw paths
            // do not spin-retry promotion on every switch while waiting for a slot to free.
            constexpr uint32_t kFullTableBackoff = detail::kHoldCooldownBit | 30u;
            while (detail::unpackRec(word) == detail::kRecP) {
                const auto next = detail::pack(detail::unpackMs(word), detail::unpackUtil(word), kFullTableBackoff,
                                               detail::unpackCls(word) & ~detail::kClsLaunch, detail::kRecE);
                if (__atomic_compare_exchange_n(slot, &word, next, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                    applyTgRecommendation(tgData, Recommendation::E);
                    break;
                }
            }
            return;
        }
    }
    applyTgRecommendation(tgData, Recommendation::P);
    if (detail::unpackRec(__atomic_load_n(slot, __ATOMIC_ACQUIRE)) != detail::kRecP) {
        FcGuard guard(schedState.tgTrackLock);
        const auto current = Recommendation(detail::unpackRec(__atomic_load_n(slot, __ATOMIC_ACQUIRE)));
        if (current != Recommendation::P) {
            untrackPrimeTgLocked(tgData);
            applyTgRecommendation(tgData, current);
        }
    }
}
// Safe to call from 100 ms poll or policy switch: only ever emits CLUSTER_TYPE_E / CLUSTER_TYPE_SMP,
// which in XNU sched_amp is a single lock-free relaxed atomic store (no pset_lock, no IPI).
void sweepTrackedPrimeTgs(uint64_t now, cluster::PrimePolicy policy, bool resetSmp) {
    if (!schedState.tgTrackLock || !__atomic_load_n(&schedState.tgDataReady, __ATOMIC_ACQUIRE)) return;
    const uint64_t nowMs = ticksToMs(now);
    FcGuard guard(schedState.tgTrackLock);
    for (unsigned i = 0; i < SchedState::kMaxTrackedPrimeTgs; ++i) {
        void *tgData = schedState.trackedPrimeTgs[i];
        if (!tgData) continue;
        bool keep = false;
        const auto rec = clusterPolicy.sweepTrackedPrime(tgData, nowMs, policy, resetSmp, &keep);
        if (rec != cluster::Recommendation::None) applyTgRecommendation(tgData, rec);
        if (!keep) schedState.trackedPrimeTgs[i] = nullptr;
    }
}
void evaluateThreadGroup(const struct perfcontrol_thread_data *thread, uint32_t fiSlot,
                         uint32_t wallSlot, uint64_t latencyTicks, uint64_t timestamp,
                         uint32_t actualFiSlot = cluster::detail::kUtilMax + 1u) {
    if (!thread || !thread->thread_group_data ||
        !__atomic_load_n(&schedState.tgDataReady, __ATOMIC_ACQUIRE)) return;
    if (!__atomic_load_n(&clusterPolicyEnabled, __ATOMIC_RELAXED)) {
        const auto rec = clusterPolicy.resetToSmp(thread->thread_group_data, ticksToMs(timestamp));
        publishTg(thread->thread_group_data, rec);
        return;
    }
    const uint32_t perfKhz = __atomic_load_n(&schedState.curKhz[0], __ATOMIC_RELAXED);
    const bool perfAtHighOpp = perfKhz >= governor::kPerfHighOppKhz;
    const bool inputActive = tracker.inputBoostActive(timestamp);
    const auto policy = currentPrimePolicy();
    const uint64_t latencyUs = ticksToUs(latencyTicks);
    const uint32_t summaryTtlMs =
        (policy != cluster::PrimePolicy::Normal ||
         latencyUs >= cluster::detail::kLaunchContinueLatencyUs ||
         thread->perfctl_class == PERFCONTROL_CLASS_REALTIME)
            ? 1u
            : (inputActive ? 2u : kClusterSummaryRefreshMs);
    const ClusterLoadSnapshot summary = readClusterSummary(timestamp, summaryTtlMs);
    const bool perfBusy = summary.perfAvgPm >= governor::kPerfClusterBusyAvgPermille &&
                          summary.perfBusyCores >= governor::kPerfClusterBusyMinCores;
    const bool allowBgUtilP = __atomic_load_n(&allClusters, __ATOMIC_RELAXED) != 0;
    const auto rec = clusterPolicy.evaluate(
        thread->thread_group_data, toPerfClass(thread->perfctl_class), fiSlot,
        latencyUs, perfBusy, allowBgUtilP, ticksToMs(timestamp), policy,
        wallSlot, perfAtHighOpp, inputActive, summary.primeSaturated, actualFiSlot);
    publishTg(thread->thread_group_data, rec);
}
void tgInit(thread_group_data_t tg) {
    CallbackScope scope;
    if (!scope.admitted || !tg || !tg->thread_group_data ||
        tg->thread_group_size < sizeof(uint64_t)) return;
    __atomic_store_n(&schedState.tgDataReady, 1u, __ATOMIC_RELEASE);
    const bool enabled = __atomic_load_n(&clusterPolicyEnabled, __ATOMIC_RELAXED) != 0;
    const bool allowLaunchBoost = enabled && (__atomic_load_n(&schedState.resyncingTgs, __ATOMIC_ACQUIRE) == 0);
    const uint64_t now = mach_absolute_time();
    const ClusterLoadSnapshot summary = readClusterSummary(now);
    auto rec = clusterPolicy.onInit(
        tg->thread_group_data, tg->thread_group_id, tg->thread_group_flags,
        tg->thread_group_size, ticksToMs(now), currentPrimePolicy(), allowLaunchBoost,
        summary.primeSaturated);
    if (!enabled) rec = clusterPolicy.resetToSmp(tg->thread_group_data, ticksToMs(now));
    publishTg(tg->thread_group_data, rec);
}
void tgFlagsUpdate(thread_group_data_t tg) {
    CallbackScope scope;
    if (!scope.admitted || !tg || !tg->thread_group_data ||
        tg->thread_group_size < sizeof(uint64_t)) return;
    const uint64_t now = mach_absolute_time();
    const ClusterLoadSnapshot summary = readClusterSummary(now);
    auto rec = clusterPolicy.onFlagsUpdate(
        tg->thread_group_data, tg->thread_group_flags, tg->thread_group_size,
        ticksToMs(now), currentPrimePolicy(), summary.primeSaturated);
    if (!__atomic_load_n(&clusterPolicyEnabled, __ATOMIC_RELAXED)) {
        rec = clusterPolicy.resetToSmp(tg->thread_group_data, ticksToMs(now));
    }
    publishTg(tg->thread_group_data, rec);
}
void tgDeinit(thread_group_data_t tg) {
    // Invoked synchronously from sched_perfcontrol_register_callbacks(nullptr, 0) via
    // thread_group_resync(FALSE) after kOpen is cleared, so do not gate on scope.admitted.
    CallbackScope scope;
    if (!tg || !tg->thread_group_data || tg->thread_group_size < sizeof(uint64_t)) return;
    const auto rec = clusterPolicy.onDeinit(tg->thread_group_data, tg->thread_group_size);
    publishTg(tg->thread_group_data, rec);
}
bool lowQosEfficiencyCap(const struct perfcontrol_thread_data *thread) {
    if (!thread || __atomic_load_n(&allClusters, __ATOMIC_RELAXED) != 0) return false;
    return thread->perfctl_class == PERFCONTROL_CLASS_BACKGROUND ||
           thread->perfctl_class == PERFCONTROL_CLASS_UTILITY;
}
void updateFrequency(bool stateEvt, uint32_t cpu, uint64_t timestamp,
                     governor::ThreadLoad *off, governor::ThreadLoad *on, bool floorEligible, uint64_t onWait,
                     bool interactiveInit = false, uint8_t fastPeak = governor::kFastPeakNone,
                     bool lowQosCap = false) {
    const int8_t d = cpu < governor::Tracker::kCores ? schedState.coreDomain[cpu] : -1;
    const uint32_t curKhz = d >= 0 ? __atomic_load_n(&schedState.curKhz[d], __ATOMIC_RELAXED) : 0;
    const uint32_t maxKhz = d >= 0 ? schedState.maxKhz[d] : 0;
    // State updates (QUANTUM_EXPIRY / ATTR_UPDATE / THREAD_GROUP_UPDATE) continue the same run;
    // csw delivers both CONTEXT_SWITCH and IDLE (switch to idle thread), so pass stateEvt explicitly.
    if (!stateEvt) tracker.contextSwitch(cpu, timestamp, off, on, curKhz, maxKhz, floorEligible, onWait,
                                         interactiveInit, fastPeak, lowQosCap);
    if (d < 0 || !schedState.domains[d].count ||
        !__atomic_load_n(&schedState.fastSwitchReady, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&cpuMode, __ATOMIC_RELAXED) != 2) return;
    auto &ds = schedState.sched[d];
    if (!ds.shouldUpdate(mach_absolute_time())) return;
    const uint32_t capIdx = __atomic_load_n(&ds.maxLevel, __ATOMIC_ACQUIRE);
    const uint32_t thermalCapKhz =
        capIdx < schedState.domains[d].count ? schedState.domains[d].levels[capIdx].khz : maxKhz;
    const uint32_t reqKhz =
        tracker.domainDemandKhz(schedState.domainMask[d], timestamp, curKhz, maxKhz, thermalCapKhz, unsigned(d));
    unsigned target = scmi::slowestAtLeast(schedState.domains[d], reqKhz);
    const uint32_t curTarget = __atomic_load_n(&ds.nextLevel, __ATOMIC_RELAXED);
    target = ds.clampLevel(target);
    if (target == curTarget || (stateEvt && target < curTarget)) return;
    auto commit = [&] {
        if (!(__atomic_load_n(&schedState.callbackState, __ATOMIC_RELAXED) & kOpen) ||
            !__atomic_load_n(&schedState.fastSwitchReady, __ATOMIC_ACQUIRE) ||
            __atomic_load_n(&cpuMode, __ATOMIC_RELAXED) != 2 ||
            !schedState.fcSet[d].ready()) return;
        const auto request = stateEvt ? governor::FastRequest::RiseOnly : governor::FastRequest::Demand;
        const int appliedTarget = ds.commitFast(schedState.fcSet[d], schedState.domains[d], target,
                                                mach_absolute_time, request);
        if (appliedTarget >= 0) {
            setFrequency(unsigned(d), schedState.domains[d].levels[appliedTarget].khz);
            __atomic_fetch_add(&schedState.levelChanges[d], 1u, __ATOMIC_RELAXED);
            if (!stateEvt) __atomic_fetch_add(&schedState.cswUpdates[d], 1u, __ATOMIC_RELAXED);
        }
    };
    if (stateEvt) {
        // State updates run at splsched or under thread_lock: never spin-wait on another domain writer.
        if (!IOSimpleLockTryLock(schedState.fcLock[d])) return;
        commit();
        IOSimpleLockUnlock(schedState.fcLock[d]);
    } else {
        FcGuard guard(schedState.fcLock[d]);
        commit();
    }
}
void contextSwitch(perfcontrol_event, uint32_t cpu, uint64_t timestamp, uint32_t,
                   struct perfcontrol_thread_data *offcore, struct perfcontrol_thread_data *oncore,
                   struct perfcontrol_cpu_counters *, uint64_t *) {
    CallbackScope scope;
    if (!scope.accepts(timestamp)) return;
    auto *off = threadLoad(offcore);
    auto *on = threadLoad(oncore);
    const uint64_t onWait = oncore ? oncore->scheduling_latency_at_same_basepri : 0;
    updateFrequency(false, cpu, timestamp, off, on, interactiveFloorEligible(oncore), onWait,
                    interactiveInitEligible(oncore), fastPeakFlags(oncore), lowQosEfficiencyCap(oncore));
    if (off && offcore->thread_group_data &&
        (!on || !oncore->thread_group_data ||
         offcore->thread_group_data != oncore->thread_group_data)) {
        const uint32_t offActualFi = off->fiUtil >> 10;
        const uint32_t offFi = (off->fiEst > off->fiUtil ? off->fiEst : off->fiUtil) >> 10;
        const uint32_t offWall = off->util >> 10;
        evaluateThreadGroup(offcore, offFi, offWall, 0, timestamp, offActualFi);
    }
    if (on && oncore->thread_group_data) {
        uint32_t onActualFi = on->fiUtil >> 10;
        uint32_t onFi = (on->fiEst > on->fiUtil ? on->fiEst : on->fiUtil) >> 10;
        uint32_t onWall = on->util >> 10;
        if (off && offcore->thread_group_data == oncore->thread_group_data) {
            const uint32_t offActualFi = off->fiUtil >> 10;
            const uint32_t offFi = (off->fiEst > off->fiUtil ? off->fiEst : off->fiUtil) >> 10;
            const uint32_t offWall = off->util >> 10;
            if (offActualFi > onActualFi) onActualFi = offActualFi;
            if (offFi > onFi) onFi = offFi;
            if (offWall > onWall) onWall = offWall;
        }
        evaluateThreadGroup(oncore, onFi, onWall, onWait, timestamp, onActualFi);
    }
}
void stateUpdate(perfcontrol_event event, uint32_t cpu, uint64_t timestamp, uint32_t flags,
                 struct perfcontrol_thread_data *thread, uint64_t *) {
    CallbackScope scope;
    if (!scope.accepts(timestamp)) return;
    auto *load = threadLoad(thread);
    if (!load) return;
    if (event == QUANTUM_EXPIRY) {
        tracker.noteQuantumRunning(cpu, timestamp);
        updateFrequency(true, cpu, timestamp, nullptr, nullptr, false, 0);
        if (flags == 0 && thread->thread_group_data) {
            const int8_t d = cpu < governor::Tracker::kCores ? schedState.coreDomain[cpu] : -1;
            const uint32_t curKhz = d >= 0 ? __atomic_load_n(&schedState.curKhz[d], __ATOMIC_RELAXED) : 0;
            const uint32_t maxKhz = d >= 0 ? schedState.maxKhz[d] : 0;
            const uint32_t liveFi = tracker.liveThreadFiSlot(load, timestamp, curKhz, maxKhz, true);
            const uint32_t liveWall = tracker.liveThreadWallSlot(load, timestamp, true);
            const uint32_t estimatedFi = load->fiEst >> 10;
            evaluateThreadGroup(thread, estimatedFi > liveFi ? estimatedFi : liveFi, liveWall, 0, timestamp, liveFi);
        }
    } else if (event == PERFCONTROL_ATTR_UPDATE || event == THREAD_GROUP_UPDATE) {
        // Refresh per-core fastPeak / lowQosCap / interactiveFloor immediately on QoS inheritance or
        // thread-group adoption (config_sched_auto_join) to prevent priority inversion under lowQosCap.
        const bool lifted =
            tracker.updateRunningAttrs(cpu, fastPeakFlags(thread), lowQosEfficiencyCap(thread),
                                       interactiveFloorEligible(thread));
        if (flags == 0 && lifted) updateFrequency(true, cpu, timestamp, nullptr, nullptr, false, 0);
    }
}
bool governing(const CallbackScope &scope) {
    return scope.admitted && __atomic_load_n(&schedState.fastSwitchReady, __ATOMIC_ACQUIRE) &&
           __atomic_load_n(&cpuMode, __ATOMIC_RELAXED) == 2;
}
void raiseToBoost(uint64_t now, bool keyOnly = false) {
    for (unsigned d = 0; d < 2; ++d) {
        const uint32_t boostKhz = keyOnly ? governor::keyBoostTargetKhz(d) : governor::boostTargetKhz(d);
        if (!boostKhz) continue;
        const auto &dom = schedState.domains[d];
        if (!dom.count || !schedState.fcSet[d].ready() || !schedState.fcLock[d]) continue;
        auto &ds = schedState.sched[d];
        const unsigned target = ds.clampLevel(scmi::slowestAtLeast(dom, boostKhz));
        if (target <= __atomic_load_n(&ds.nextLevel, __ATOMIC_RELAXED)) continue;
        if (!ds.shouldUpdate(now)) continue;
        FcGuard guard(schedState.fcLock[d]);
        if (!(__atomic_load_n(&schedState.callbackState, __ATOMIC_RELAXED) & kOpen) ||
            !__atomic_load_n(&schedState.fastSwitchReady, __ATOMIC_ACQUIRE) ||
            __atomic_load_n(&cpuMode, __ATOMIC_RELAXED) != 2 ||
            !schedState.fcSet[d].ready()) return;
        const int appliedTarget = ds.commitFast(schedState.fcSet[d], dom, target,
                                                mach_absolute_time, governor::FastRequest::RiseOnly);
        if (appliedTarget >= 0) {
            setFrequency(d, dom.levels[appliedTarget].khz);
            __atomic_fetch_add(&schedState.levelChanges[d], 1u, __ATOMIC_RELAXED);
        }
    }
}
void boostInputNow() {
    CallbackScope scope;
    const uint64_t duration = __atomic_load_n(&schedState.inputBoostDurationAbs, __ATOMIC_RELAXED);
    if (!governing(scope) || !duration) return;
    const uint64_t now = mach_absolute_time();
    tracker.boostInput(now, duration);
    __atomic_fetch_add(&schedState.inputBoosts, 1u, __ATOMIC_RELAXED);
    raiseToBoost(now, false);
}
void boostKeyNow() {
    CallbackScope scope;
    const uint64_t duration = __atomic_load_n(&schedState.keyBoostDurationAbs, __ATOMIC_RELAXED);
    if (!governing(scope) || !duration) return;
    const uint64_t now = mach_absolute_time();
    tracker.boostKey(now, duration);
    __atomic_fetch_add(&schedState.keyBoosts, 1u, __ATOMIC_RELAXED);
    raiseToBoost(now, true);
}
// The next context switches lower the clock again.
void boostStorage(bool busy) {
    CallbackScope scope;
    __atomic_store_n(&tracker.storageBusy, busy, __ATOMIC_RELEASE);
    if (busy && governing(scope)) raiseToBoost(mach_absolute_time());
}
struct sched_perfcontrol_callbacks callbacks;

void registerPerfcontrol() {
    callbacks = {};
    callbacks.version = SCHED_PERFCONTROL_CALLBACKS_VERSION_6;
    callbacks.thread_group_init = tgInit;
    callbacks.thread_group_deinit = tgDeinit;
    callbacks.thread_group_flags_update = tgFlagsUpdate;
    callbacks.csw = contextSwitch;
    callbacks.state_update = stateUpdate;
    __atomic_store_n(&schedState.resyncingTgs, 1u, __ATOMIC_RELEASE);
    __atomic_fetch_or(&schedState.callbackState, kOpen, __ATOMIC_RELEASE);
    sched_perfcontrol_register_callbacks(&callbacks, sizeof(governor::ThreadLoad));
    __atomic_store_n(&schedState.resyncingTgs, 0u, __ATOMIC_RELEASE);
}

void unregisterPerfcontrol() {
    __atomic_fetch_and(&schedState.callbackState, ~kOpen, __ATOMIC_ACQ_REL);
    __atomic_store_n(&schedState.tgDataReady, 0u, __ATOMIC_RELEASE);
    sched_perfcontrol_register_callbacks(nullptr, 0);
    // XNU dispatches at splsched. Cross the IRQ-masked pointer load and return
    // on CPUs accepting IPIs. A secondary can schedule before its first IPI
    // (kern/startup.c, processor_start_thread), so also drain admitted users.
    cpu_broadcast_xcall_simple(FALSE, [](void *) {}, nullptr);
    while (__atomic_load_n(&schedState.callbackState, __ATOMIC_ACQUIRE) != 0)
        IOSleep(1);
    for (auto &slot : schedState.trackedPrimeTgs) slot = nullptr;
}
