// SPDX-License-Identifier: BSD-2-Clause-Patent
// CPU demand of an SCMI performance domain.
//
// The cores of a domain share one clock, so the domain must run fast enough
// for the most demanding task on any of its cores. Busy time per core over a
// sampling window loses a task that moves between cores: a thread that never
// stops running but hops between two cores leaves each of them partly idle,
// and the window says neither core needs the clock. The demand has to follow
// the task. The scheduler reports every context switch to the performance
// controller (sched_perfcontrol csw), with the thread's own controller state;
// from those on-core intervals each thread keeps a utilisation that travels
// with it, as Linux PELT does (kernel/sched/pelt.c): geometric decay with a
// 16 ms half-life, running time adds, waiting and sleeping time decays.
// In addition, each core maintains decaying per-CPU runqueue busy utilisation
// across multi-thread handoffs (effective_util = max(cpu_rq_util, thread_util))
// so rapid WindowServer / Metal / worker context switches do not reset core
// demand, plus a Perf-only decaying ~1.69 GHz interactive activity floor and
// two-stage Prime peak gating (3.072 GHz hispeed before sustained 4.32 GHz)
// strictly subordinate to Sm8750Thermal's thermal ceiling.
#pragma once
#include <stdint.h>
#include "Scmi.h"

namespace sm8750thermal::governor {

constexpr unsigned kFracBits = 30;
constexpr uint64_t kOneFrac = uint64_t(1) << kFracBits;
constexpr unsigned kPeltHalfLifeMs = 16;  // WALT-like burst response and half the post-burst OPP tail
constexpr uint32_t kUtilOne = 1u << 20;   // thread utilisation 1.0
constexpr uint32_t kInitUtil = kUtilOne / 4;             // 25% initial util for background/non-UI GCD/XPC tasks
constexpr uint32_t kInitUtilInteractive = kUtilOne / 2;  // 50% initial util for UI/UserInitiated/RT/launch bursts
constexpr uint32_t kSlotOne = 1u << 10;   // per-core snapshot 1.0

// Interactive burst activity floor (~1.69 GHz Perf OPP 7), applied to the 6-core Perf cluster (domain 0)
// only and decaying with halfLife/4 back to 384 MHz idle minimum; strictly subordinate to thermalCapKhz.
constexpr uint32_t kInteractiveFloorKhz = 1689600;
constexpr uint32_t kInteractiveThreshold = 512;
constexpr uint32_t kInteractiveMax = 1024;
constexpr uint32_t kHandoffBoost = 384;
constexpr uint32_t kRapidWakeBoost = 256;
// Touch/trackpad/pen input boost on the 6-core Perf cluster only (1.9968 GHz, OPP 8, 120 ms),
// strictly subordinate to thermalCapKhz via effectiveTargetKhz. Prime stays at 0 so routine gestures
// never wake or pin the 2-core Prime cluster; heavy UI/compositor work promotes via ClusterPolicy.
constexpr uint32_t kInputBoostFloorPerfKhz = 1996800;
constexpr uint32_t kInputBoostFloorPrimeKhz = 0;
constexpr uint32_t kInputBoostDurationMs = 120;
// Lightweight keyboard typing boost on the 6-core Perf cluster only (1.3632 GHz, OPP 5, 80 ms):
// stays within the 1555 MHz DDR memory step (kMemorySteps[0]) and avoids triggering warmInteractiveBurst.
constexpr uint32_t kKeyBoostFloorPerfKhz = 1363200;
constexpr uint32_t kKeyBoostDurationMs = 80;
// Explicit idle-clear (2 ms) and rapid-wake (1 ms) thresholds for the 1.69 GHz interactive burst score.
constexpr unsigned kBurstIdleClearMs = 2;
constexpr unsigned kRapidWakeMs = 1;

// Storage commands in flight ask for the same floor: a thread that waits for the disk loads its core too little for the clock to
// follow, and each wait then costs more CPU time (Linux: schedutil's iowait boost).
constexpr uint32_t boostTargetKhz(unsigned domain)
{
  return domain ? kInputBoostFloorPrimeKhz : kInputBoostFloorPerfKhz;
}
constexpr uint32_t keyBoostTargetKhz(unsigned domain)
{
  return domain ? 0u : kKeyBoostFloorPerfKhz;
}

// Unified SM8750 dual-cluster DVFS configuration (0 = 6x Oryon Perf, 1 = 2x Oryon Prime):
// - Perf sweet spot 1.9-2.1 GHz -> OPP 8 (1.9968 GHz), uncapped top 3.5328 GHz (OPP 15).
// - Prime sweet spot 2.5-2.7 GHz -> OPP 7 (2.6496 GHz), default ceiling OPP 13 (3.8016 GHz, nearest ~3.7 GHz).
// - Low Power Mode ceilings: Perf 1.9968 GHz (OPP 8) and Prime 2.2464 GHz (OPP 5).
struct ClusterDvfsConfig {
  uint32_t hispeedKhz;      // first-stage sweet-spot OPP before sustained peak dwell
  uint32_t peakHoldMs;      // sustained heavy dwell (ms) at hispeed before unlocking peak OPPs
  uint32_t defaultCapKhz;   // default ceiling (0 = hardware/firmware maximum)
  uint32_t lowPowerCapKhz;  // macOS Low Power Mode ceiling
  unsigned targetPermille;  // schedutil target utilisation (headroom = 1000/target - 1)
};

constexpr ClusterDvfsConfig kClusterConfig[2] = {
  {1996800u, 16u, 0u,       1996800u, 800u},  // Perf (domain 0): 25% headroom
  {2649600u, 32u, 3801600u, 2246400u, 850u},  // Prime (domain 1): ~17.6% headroom
};

constexpr const ClusterDvfsConfig &clusterConfig(unsigned domain)
{
  return kClusterConfig[domain ? 1u : 0u];
}

constexpr uint32_t kLowPowerCapPerfKhz = kClusterConfig[0].lowPowerCapKhz;
constexpr uint32_t kLowPowerCapPrimeKhz = kClusterConfig[1].lowPowerCapKhz;
constexpr uint32_t kPrimeDefaultCapKhz = kClusterConfig[1].defaultCapKhz;

constexpr uint32_t lowPowerCapKhz(unsigned domain)
{
  return clusterConfig(domain).lowPowerCapKhz;
}

// The ceiling in force: the user's cap*_khz (0 none) and Low Power Mode's per-domain ceiling, whichever is lower.
constexpr uint32_t effectiveCapKhz(uint32_t userCapKhz, bool lowPower, unsigned domain = 0)
{
  const uint32_t lpCap = lowPowerCapKhz(domain);
  return lowPower && (!userCapKhz || userCapKhz > lpCap) ? lpCap : userCapKhz;
}

constexpr uint32_t effectiveTargetKhz(uint32_t thermalCapKhz, uint32_t utilFreqKhz, uint32_t interactiveFloorKhz)
{
  const uint32_t demand = utilFreqKhz > interactiveFloorKhz ? utilFreqKhz : interactiveFloorKhz;
  return (thermalCapKhz && demand > thermalCapKhz) ? thermalCapKhz : demand;
}

// 2^(-k/32), 2^(-k/1024) and 2^(-k/32768) in Q30, k = 0..31.
constexpr uint32_t kHalf32[32] = {
  1073741824, 1050733751, 1028218693, 1006186087, 984625594, 963527098, 942880699, 922676710,
  902905651, 883558244, 864625413, 846098274, 827968132, 810226483, 792865000, 775875538,
  759250125, 742980960, 727060411, 711481005, 696235434, 681316545, 666717336, 652430958,
  638450708, 624770026, 611382493, 598281827, 585461881, 572916640, 560640218, 548626854};
constexpr uint32_t kHalf1024[32] = {
  1073741824, 1073015252, 1072289173, 1071563584, 1070838486, 1070113879, 1069389763, 1068666136,
  1067942999, 1067220351, 1066498193, 1065776523, 1065055341, 1064334647, 1063614442, 1062894723,
  1062175491, 1061456746, 1060738488, 1060020715, 1059303428, 1058586627, 1057870310, 1057154479,
  1056439131, 1055724268, 1055009888, 1054295992, 1053582579, 1052869649, 1052157201, 1051445235};
constexpr uint32_t kHalf32768[32] = {
  1073741824, 1073719111, 1073696399, 1073673687, 1073650976, 1073628265, 1073605554, 1073582844,
  1073560135, 1073537426, 1073514718, 1073492010, 1073469302, 1073446595, 1073423888, 1073401182,
  1073378477, 1073355772, 1073333067, 1073310363, 1073287659, 1073264956, 1073242253, 1073219551,
  1073196849, 1073174148, 1073151447, 1073128747, 1073106047, 1073083348, 1073060649, 1073037950};

// What remains after dt of something that halves every halfLife (same units), in Q30.
inline uint64_t remains(uint64_t dt, uint64_t halfLife)
{
  if (!halfLife) return 0;
  uint64_t halvings = dt / halfLife;
  if (halvings >= kFracBits) return 0;
  uint64_t step = ((dt - halvings * halfLife) * 32768 + halfLife / 2) / halfLife;
  if (step >= 32768) { step = 0; ++halvings; }
  uint64_t f = kHalf32[step >> 10];
  f = (f * kHalf1024[(step >> 5) & 31] + kOneFrac / 2) >> kFracBits;
  f = (f * kHalf32768[step & 31] + kOneFrac / 2) >> kFracBits;
  return f >> halvings;
}

inline uint32_t grow(uint32_t util, uint32_t one, uint64_t f)
{
  return one - uint32_t((uint64_t(one - util) * f + kOneFrac / 2) >> kFracBits);
}
inline uint32_t fade(uint32_t util, uint64_t f)
{
  return uint32_t((uint64_t(util) * f + kOneFrac / 2) >> kFracBits);
}
inline uint32_t moveToward(uint32_t util, uint32_t target, uint64_t f)
{
  const uint64_t num = uint64_t(util) * f + uint64_t(target) * (kOneFrac - f) + kOneFrac / 2;
  return uint32_t(num >> kFracBits);
}

// Hardware rate limit matching Linux drivers/cpufreq/scmi-cpufreq.c + drivers/cpufreq/cpufreq.c
// cpufreq_policy_transition_delay_us(): FC rate_limit if nonzero, else SCMI domain rate_limit_us
// if nonzero, else 1.5x max-OPP transition latency (defaulting to CPUFREQ_DEFAULT_TRANSITION_LATENCY_NS = 1000 us).
// It holds for rising and falling alike (kernel/sched/cpufreq_schedutil.c sugov_should_update_freq).
constexpr uint32_t kDefaultLatencyUs = 1000;
inline uint32_t rateLimitUs(const scmi::Domain &dom, uint32_t fcRateLimitUs = 0)
{
  if (fcRateLimitUs) return fcRateLimitUs;
  if (dom.rateLimitUs) return dom.rateLimitUs;
  const uint32_t latUs = (dom.count && dom.levels[dom.count - 1].latencyUs)
                             ? dom.levels[dom.count - 1].latencyUs
                             : kDefaultLatencyUs;
  const uint32_t delayUs = latUs + (latUs >> 1);
  return delayUs ? delayUs : kDefaultLatencyUs;
}

// Kept in the thread's perfcontrol state (<= 64 B); only the core switching the thread touches it.
struct ThreadLoad {
  uint64_t stamp;          // last update; 0 before the first switch seen
  uint32_t util;           // wall-clock PELT, kUtilOne = always running
  uint32_t fiUtil;         // frequency-invariant PELT (kernel/sched/pelt.c), kUtilOne = 100% at cluster max OPP
  uint32_t fiEst;          // UTIL_EST EWMA of fiUtil (kernel/sched/fair.c util_est_update)
  uint32_t lastMaxKhz;     // cluster maxKhz of last run (0 = unknown); used to rescale fiUtil/fiEst across clusters
  uint64_t highLoadSince = 0;  // timestamp when this thread began sustained heavy load (0 = inactive)
};

// One core (64 B cacheline-aligned to prevent cross-core false sharing in cores[kCores]).
// slot/fiSlot = (stamp - base) << 12 | running << 11 | utilisation in kSlotOne units.
struct alignas(64) CoreLoad {
  uint64_t slot;
  uint64_t fiSlot;
  uint64_t burstSlot;      // (stamp - base) << 12 | floorEligible << 11 | interactive burst score (0..1024)
  uint64_t highLoadSince;  // atomic timestamp when sustained heavy load began (follows task or rq; 0 = inactive)
  uint64_t bgInheritUntil; // atomic deadline until which a lowQosCap preemptor may inherit outgoing foreground peak
  uint64_t rqHighSince;    // single-writer (core csw): sustained heavy runqueue busy start
  uint64_t rqStamp;        // single-writer (core csw): last runqueue busy update
  uint64_t lastIdleStamp;  // single-writer (core csw): timestamp when core entered idle
  uint32_t rqUtil;         // single-writer (core csw): decaying per-CPU busy wall util (kUtilOne)
  uint32_t rqFiUtil;       // single-writer (core csw): decaying per-CPU busy freq-invariant util (kUtilOne)
  uint32_t peak;           // kSlotOne units
  bool rqRunning;          // single-writer (core csw): whether a non-idle thread was running
  uint8_t fastPeak;        // atomic bitmask: bit 0 bypasses Perf hispeed gate, bit 1 bypasses Prime hispeed gate
  uint8_t lowQosCap;       // atomic: BACKGROUND/UTILITY thread keeps Perf inside its 1.9-2.1 GHz sweet spot
};

constexpr uint8_t kFastPeakNone  = 0u;
constexpr uint8_t kFastPeakPerf  = 1u << 0;  // UI / UserInitiated / Realtime / Critical / Game / Launch on Perf
constexpr uint8_t kFastPeakPrime = 1u << 1;  // Launch / Critical / Game / Realtime on Prime

constexpr unsigned kTargetPermille = kClusterConfig[0].targetPermille;       // Perf cluster: 25% headroom
constexpr unsigned kPrimeTargetPermille = kClusterConfig[1].targetPermille;  // Prime cluster: ~17.6% headroom
constexpr unsigned kBoostPermille = 900;        // saturation jump threshold
// Two-stage sweet-spot peak gates derived from kClusterConfig:
constexpr unsigned kPrimeHighWallPermille = 850;
constexpr unsigned kPrimeClearWallPermille = 700;
constexpr unsigned kPerfPeakHoldMs = kClusterConfig[0].peakHoldMs;
constexpr unsigned kPrimePeakHoldMs = kClusterConfig[1].peakHoldMs;
constexpr uint32_t kPerfHispeedKhz = kClusterConfig[0].hispeedKhz;
constexpr uint32_t kPrimeHispeedKhz = kClusterConfig[1].hispeedKhz;
// Maximum time (ms) a BACKGROUND/UTILITY preemptor may inherit a preempted foreground thread's peak OPP on Perf.
constexpr unsigned kBgInheritMs = 12;
// Core-load thresholds for Perf cluster busy detection and Prime saturation admission control.
constexpr unsigned kCoreBusyThresholdPermille = 800;
constexpr unsigned kPerfClusterBusyAvgPermille = 750;
constexpr unsigned kPerfClusterBusyMinCores = 4;
// Perf frequency threshold for interactive wall-clock assist (OPP 8, 1.9968 GHz).
constexpr uint32_t kPerfHighOppKhz = kClusterConfig[0].hispeedKhz;

struct DomainLoadSummary {
  uint32_t avgPermille = 0;  // mean live wall util across all cores in mask (idle = 0), 0..1000
  uint8_t busyCores = 0;     // count of running cores with live wall util >= busyThresholdPermille
  uint8_t totalCores = 0;
  bool allBusy = false;      // true when totalCores > 0 && busyCores == totalCores
};

class Tracker {
 public:
  static constexpr unsigned kCores = 64;
  uint64_t halfLife = 0;          // timestamp units
  uint64_t perfPeakHoldAbs = 0;   // timestamp units (0 defaults to halfLife)
  uint64_t primePeakHoldAbs = 0;  // timestamp units (0 defaults to 2 * halfLife)
  uint64_t bgInheritAbs = 0;      // timestamp units (0 defaults to 3/4 * halfLife = 12 ms at 16 ms halfLife)
  uint64_t burstClearAbs = 0;     // timestamp units (0 defaults to halfLife >> 3 = 2 ms at 16 ms halfLife)
  uint64_t rapidWakeAbs = 0;      // timestamp units (0 defaults to halfLife >> 4 = 1 ms at 16 ms halfLife)
  uint64_t base = 0;              // a timestamp before the first switch
  uint64_t inputBoostUntilAbs = 0;
  uint64_t keyBoostUntilAbs = 0;
  bool storageBusy = false;
  CoreLoad cores[kCores]{};

  void boostInput(uint64_t now, uint64_t durationAbs)
  {
    if (!durationAbs) return;
    const uint64_t until = now + durationAbs;
    uint64_t prev = __atomic_load_n(&inputBoostUntilAbs, __ATOMIC_RELAXED);
    while (until > prev &&
           !__atomic_compare_exchange_n(&inputBoostUntilAbs, &prev, until, true, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {
    }
  }

  void boostKey(uint64_t now, uint64_t durationAbs)
  {
    if (!durationAbs) return;
    const uint64_t until = now + durationAbs;
    uint64_t prev = __atomic_load_n(&keyBoostUntilAbs, __ATOMIC_RELAXED);
    while (until > prev &&
           !__atomic_compare_exchange_n(&keyBoostUntilAbs, &prev, until, true, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {
    }
  }

  bool inputBoostActive(uint64_t now) const
  {
    const uint64_t until = __atomic_load_n(&inputBoostUntilAbs, __ATOMIC_ACQUIRE);
    return until != 0 && now < until;
  }

  bool keyBoostActive(uint64_t now) const
  {
    const uint64_t until = __atomic_load_n(&keyBoostUntilAbs, __ATOMIC_ACQUIRE);
    return until != 0 && now < until;
  }

  uint32_t boostFloorKhz(unsigned domain, uint64_t now) const
  {
    if (__atomic_load_n(&storageBusy, __ATOMIC_ACQUIRE)) return boostTargetKhz(domain);
    if (inputBoostActive(now)) return boostTargetKhz(domain);
    return keyBoostActive(now) ? keyBoostTargetKhz(domain) : 0u;
  }

  // A switch on core `cpu` at `now`; nullptr for the idle thread. `on` had been runnable for `onWait`.
  void contextSwitch(unsigned cpu, uint64_t now, ThreadLoad *off, ThreadLoad *on,
                     uint32_t curKhz = 0, uint32_t maxKhz = 0, bool floorEligible = true, uint64_t onWait = 0,
                     bool interactiveInit = false, uint8_t fastPeakFlags = kFastPeakNone, bool lowQosCap = false)
  {
    if (cpu >= kCores) return;
    CoreLoad &core = cores[cpu];
    const bool prevLowQosCap = __atomic_load_n(&core.lowQosCap, __ATOMIC_RELAXED) != 0;
    const uint32_t scale =
        (maxKhz && curKhz) ? (curKhz >= maxKhz ? kUtilOne : uint32_t(uint64_t(kUtilOne) * curKhz / maxKhz))
                           : kUtilOne;

    // Update decaying per-CPU runqueue busy utilisation before switching threads so multi-thread
    // handoffs (WindowServer -> Metal -> worker) preserve core busy demand instead of resetting.
    if (core.rqStamp && now > core.rqStamp) {
      const uint64_t rf = remains(now - core.rqStamp, halfLife);
      if (off != nullptr || core.rqRunning) {
        core.rqUtil = grow(core.rqUtil, kUtilOne, rf);
        core.rqFiUtil = moveToward(core.rqFiUtil, scale, rf);
      } else {
        core.rqUtil = fade(core.rqUtil, rf);
        core.rqFiUtil = fade(core.rqFiUtil, rf);
      }
    }
    core.rqStamp = now;
    core.rqRunning = (on != nullptr);
    const uint32_t rqWallSlot = core.rqUtil >> 10;
    const uint32_t rqFiSlot = core.rqFiUtil >> 10;
    if (rqWallSlot * 1000u >= kPrimeHighWallPermille * kSlotOne) {
      if (!core.rqHighSince) core.rqHighSince = now;
    } else if (rqWallSlot * 1000u < kPrimeClearWallPermille * kSlotOne) {
      core.rqHighSince = 0;
    }

    uint32_t leftWall = 0, leftFi = 0;
    if (off) {
      if (off->stamp && now > off->stamp) {
        const uint64_t f = remains(now - off->stamp, halfLife);
        off->util = grow(off->util, kUtilOne, f);
        off->fiUtil = moveToward(off->fiUtil, scale, f);
      }
      off->stamp = now;
      if (maxKhz) off->lastMaxKhz = maxKhz;
      if (off->fiUtil > off->fiEst) off->fiEst = off->fiUtil;
      leftWall = off->util >> 10;
      leftFi = off->fiUtil >> 10;
      if (leftWall * 1000u >= kPrimeHighWallPermille * kSlotOne) {
        if (!off->highLoadSince) off->highLoadSince = now;
      } else if (leftWall * 1000u < kPrimeClearWallPermille * kSlotOne) {
        off->highLoadSince = 0;
      }
      const uint32_t peakWall = leftWall > rqWallSlot ? leftWall : rqWallSlot;
      uint32_t seen = __atomic_load_n(&core.peak, __ATOMIC_RELAXED);
      while (peakWall > seen &&
             !__atomic_compare_exchange_n(&core.peak, &seen, peakWall, true, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
      }
    }

    const uint64_t since = now > base ? now - base : 0;
    const uint64_t prevBurstSlot = __atomic_load_n(&core.burstSlot, __ATOMIC_RELAXED);
    const uint64_t bStamp = base + (prevBurstSlot >> 12);
    uint32_t burst = uint32_t(prevBurstSlot & 2047u);
    const uint64_t clearThreshold = burstClearAbs ? burstClearAbs : (halfLife >> 3);
    const uint64_t rapidThreshold = rapidWakeAbs ? rapidWakeAbs : (halfLife >> 4);
    if (!off && on && clearThreshold && core.lastIdleStamp && now >= core.lastIdleStamp &&
        (now - core.lastIdleStamp) >= clearThreshold) {
      // Clear stale burst history when waking from >= 2 ms idle so periodic background timers
      // across the 6-core cluster cannot accumulate into a permanent 1.69 GHz cluster floor.
      burst = 0;
    } else if (halfLife && now > bStamp) {
      burst = fade(burst, remains(now - bStamp, halfLife >> 2));
    }
    if (on && floorEligible) {
      if (off) {
        burst += kHandoffBoost;
      } else if (rapidThreshold && core.lastIdleStamp && now >= core.lastIdleStamp &&
                 (now - core.lastIdleStamp) < rapidThreshold) {
        burst += kRapidWakeBoost;
      }
    }
    if (burst > kInteractiveMax) burst = kInteractiveMax;
    const uint64_t burstActive = (on && floorEligible) ? (1u << 11) : 0u;
    __atomic_store_n(&core.burstSlot, (since << 12) | burstActive | burst, __ATOMIC_RELAXED);

    const uint32_t idleWall = rqWallSlot > leftWall ? rqWallSlot : leftWall;
    const uint32_t idleFi = rqFiSlot > leftFi ? rqFiSlot : leftFi;
    uint64_t slot = since << 12 | idleWall;
    uint64_t fiSlot = since << 12 | idleFi;
    if (on) {
      core.lastIdleStamp = 0;
      if (!on->stamp) {
        const uint32_t initU = interactiveInit ? kInitUtilInteractive : kInitUtil;
        on->util = initU;
        on->fiUtil = initU;
      } else if (now > on->stamp) {
        // The estimate follows a lower load once per sleep, not per preemption (kernel/sched/fair.c dequeue_entity,
        // util_est_update): a thread runnable all the time it was off the core did not sleep.
        if (now - on->stamp > onWait && on->fiEst > on->fiUtil) {
          const uint32_t diff = on->fiEst - on->fiUtil;
          if (diff >= kUtilOne / 100) on->fiEst -= diff >> 2;
        }
        const uint64_t f = remains(now - on->stamp, halfLife);
        on->util = fade(on->util, f);
        on->fiUtil = fade(on->fiUtil, f);
      }
      on->stamp = now;
      if (maxKhz && on->lastMaxKhz && on->lastMaxKhz != maxKhz) {
        // Rescale cluster-relative frequency-invariant load across Perf <-> Prime migration so
        // Perf 3.53 GHz doesn't overshoot Prime to 4.32 GHz and Prime -> Perf doesn't undershoot.
        auto rescale = [&](uint32_t v) -> uint32_t {
          const uint64_t scaled = (uint64_t(v) * on->lastMaxKhz + maxKhz / 2u) / maxKhz;
          return scaled > kUtilOne ? kUtilOne : uint32_t(scaled);
        };
        on->fiUtil = rescale(on->fiUtil);
        on->fiEst = rescale(on->fiEst);
      }
      if (maxKhz) on->lastMaxKhz = maxKhz;
      const uint32_t activeFi = on->fiEst > on->fiUtil ? on->fiEst : on->fiUtil;
      const uint32_t inWallSlot = on->util >> 10;
      const uint32_t inFiSlot = activeFi >> 10;
      const uint32_t effWall = idleWall > inWallSlot ? idleWall : inWallSlot;
      const uint32_t effFi = idleFi > inFiSlot ? idleFi : inFiSlot;
      slot = since << 12 | 1u << 11 | effWall;
      fiSlot = since << 12 | 1u << 11 | effFi;
      if (inWallSlot * 1000u >= kPrimeHighWallPermille * kSlotOne) {
        if (!on->highLoadSince) on->highLoadSince = now;
      } else if (inWallSlot * 1000u < kPrimeClearWallPermille * kSlotOne) {
        on->highLoadSince = 0;
      }
      uint64_t highSince = on->highLoadSince;
      if (core.rqHighSince && (!highSince || core.rqHighSince < highSince)) highSince = core.rqHighSince;
      if (!highSince && effWall * 1000u >= kPrimeHighWallPermille * kSlotOne) highSince = now;
      __atomic_store_n(&core.highLoadSince, highSince, __ATOMIC_RELAXED);
      __atomic_store_n(&core.fastPeak, fastPeakFlags, __ATOMIC_RELAXED);
      // Bound background inheritance of an outgoing high-load foreground peak to 12 ms:
      // - High-load foreground -> BG/Utility starts a 12 ms window.
      // - BG -> BG preserves the existing deadline without renewing it.
      // - Idle -> BG or light foreground -> BG clears the window for immediate sweet-spot clamping.
      // - Any switch to a foreground thread clears the background cap immediately.
      if (lowQosCap) {
        if (off && !prevLowQosCap) {
          const bool highFg = (leftFi * 1000u >= kBoostPermille * kSlotOne) ||
                              (leftWall * 1000u >= kPrimeHighWallPermille * kSlotOne);
          const uint64_t inheritDur = bgInheritAbs ? bgInheritAbs : (halfLife * 3u / 4u);
          __atomic_store_n(&core.bgInheritUntil, (highFg && inheritDur) ? (now + inheritDur) : 0ULL, __ATOMIC_RELAXED);
        } else if (!off) {
          __atomic_store_n(&core.bgInheritUntil, 0ULL, __ATOMIC_RELAXED);
        }
      } else {
        __atomic_store_n(&core.bgInheritUntil, 0ULL, __ATOMIC_RELAXED);
      }
      __atomic_store_n(&core.lowQosCap, lowQosCap ? uint8_t(1) : uint8_t(0), __ATOMIC_RELAXED);
    } else {
      core.lastIdleStamp = now;
      core.rqHighSince = 0;
      __atomic_store_n(&core.highLoadSince, 0ULL, __ATOMIC_RELAXED);
      __atomic_store_n(&core.fastPeak, kFastPeakNone, __ATOMIC_RELAXED);
      __atomic_store_n(&core.bgInheritUntil, 0ULL, __ATOMIC_RELAXED);
      __atomic_store_n(&core.lowQosCap, uint8_t(0), __ATOMIC_RELAXED);
    }
    __atomic_store_n(&core.slot, slot, __ATOMIC_RELAXED);
    __atomic_store_n(&core.fiSlot, fiSlot, __ATOMIC_RELAXED);
  }

  // Called on QUANTUM_EXPIRY so an uninterrupted thread that crossed kPrimeHighWallPermille
  // mid-run starts its sustained-load dwell timer without waiting for another context switch.
  void noteQuantumRunning(unsigned cpu, uint64_t now)
  {
    if (cpu >= kCores) return;
    CoreLoad &core = cores[cpu];
    const uint64_t slot = __atomic_load_n(&core.slot, __ATOMIC_RELAXED);
    if (!(slot >> 11 & 1)) return;
    const uint64_t wStamp = base + (slot >> 12);
    const uint32_t wUtil0 = uint32_t(slot & 2047);
    const uint64_t wf = now > wStamp ? remains(now - wStamp, halfLife) : kOneFrac;
    const uint32_t wall = grow(wUtil0, kSlotOne, wf);
    if (wall * 1000u >= kPrimeHighWallPermille * kSlotOne) {
      if (!__atomic_load_n(&core.highLoadSince, __ATOMIC_RELAXED))
        __atomic_store_n(&core.highLoadSince, now, __ATOMIC_RELAXED);
    }
  }

  // Non-destructive live wall-clock utilisation of `t` at `now`, in kSlotOne units (0..1024).
  uint32_t liveThreadWallSlot(const ThreadLoad *t, uint64_t now, bool running) const
  {
    if (!t) return 0u;
    uint32_t w = t->util;
    if (t->stamp && now > t->stamp) {
      const uint64_t f = remains(now - t->stamp, halfLife);
      w = running ? grow(w, kUtilOne, f) : fade(w, f);
    }
    return w >> 10;
  }

  // Non-destructive live frequency-invariant utilisation of `t` at `now`, in kSlotOne units (0..1024).
  uint32_t liveThreadFiSlot(const ThreadLoad *t, uint64_t now, uint32_t curKhz, uint32_t maxKhz, bool running) const
  {
    if (!t) return 0u;
    uint32_t fi = t->fiUtil;
    if (t->stamp && now > t->stamp) {
      const uint64_t f = remains(now - t->stamp, halfLife);
      if (running) {
        const uint32_t scale =
            (maxKhz && curKhz) ? (curKhz >= maxKhz ? kUtilOne : uint32_t(uint64_t(kUtilOne) * curKhz / maxKhz))
                               : kUtilOne;
        fi = moveToward(fi, scale, f);
      } else {
        fi = fade(fi, f);
      }
    }
    return fi >> 10;
  }

  // The core's task demand at `now`, kSlotOne units; starts the next peak window.
  uint32_t sample(unsigned cpu, uint64_t now)
  {
    if (cpu >= kCores) return 0;
    CoreLoad &core = cores[cpu];
    const uint64_t slot = __atomic_load_n(&core.slot, __ATOMIC_RELAXED);
    const uint32_t peak = __atomic_exchange_n(&core.peak, 0, __ATOMIC_RELAXED);
    const uint64_t stamp = base + (slot >> 12);
    const uint32_t util = uint32_t(slot & 2047);
    const uint64_t f = now > stamp ? remains(now - stamp, halfLife) : kOneFrac;
    const uint32_t current = (slot >> 11 & 1) ? grow(util, kSlotOne, f) : fade(util, f);
    return current > peak ? current : peak;
  }

  // Called on PERFCONTROL_ATTR_UPDATE / THREAD_GROUP_UPDATE when a running thread changes QoS class
  // (e.g. priority/voucher inheritance) or adopts a new thread group (config_sched_auto_join).
  // Lock-free and wake-safe: clears lowQosCap immediately on upgrade to prevent priority inversion.
  // Returns true only when frequency constraints actually relaxed (lowQosCap cleared, fastPeak gained,
  // or interactive floor newly enabled on an active burst).
  bool updateRunningAttrs(unsigned cpu, uint8_t fastPeakFlags, bool lowQosCap, bool floorEligible)
  {
    if (cpu >= kCores) return false;
    CoreLoad &core = cores[cpu];
    const uint64_t slot = __atomic_load_n(&core.slot, __ATOMIC_RELAXED);
    if (!(slot >> 11 & 1)) return false;
    const uint8_t prevFast = __atomic_load_n(&core.fastPeak, __ATOMIC_RELAXED);
    const bool prevLowQos = __atomic_load_n(&core.lowQosCap, __ATOMIC_RELAXED) != 0;
    const uint64_t prevBurst = __atomic_load_n(&core.burstSlot, __ATOMIC_RELAXED);
    const bool prevFloor = (prevBurst >> 11 & 1) != 0;
    if (fastPeakFlags != prevFast) __atomic_store_n(&core.fastPeak, fastPeakFlags, __ATOMIC_RELAXED);
    if (!lowQosCap && prevLowQos) __atomic_store_n(&core.bgInheritUntil, 0ULL, __ATOMIC_RELAXED);
    if (lowQosCap != prevLowQos)
      __atomic_store_n(&core.lowQosCap, lowQosCap ? uint8_t(1) : uint8_t(0), __ATOMIC_RELAXED);
    const uint64_t nextBurst = floorEligible ? (prevBurst | (1ULL << 11)) : (prevBurst & ~(1ULL << 11));
    if (nextBurst != prevBurst) __atomic_store_n(&core.burstSlot, nextBurst, __ATOMIC_RELAXED);
    return (prevLowQos && !lowQosCap) ||
           ((fastPeakFlags & ~prevFast) != 0) ||
           (!prevFloor && floorEligible && (prevBurst & 2047u) >= kInteractiveThreshold);
  }

  // Non-destructive per-core frequency request at `now` matching schedutil's max(util_avg, util_est)
  // with per-domain headroom (25% Perf, ~17.6% Prime), saturation jump, and two-stage sweet-spot peak gate.
  uint32_t liveKhz(unsigned cpu, uint64_t now, uint32_t curKhz, uint32_t maxKhz,
                   unsigned domain = 0, uint32_t effMaxKhz = 0) const
  {
    if (cpu >= kCores || !maxKhz) return 0;
    const CoreLoad &core = cores[cpu];
    const uint64_t slot = __atomic_load_n(&core.slot, __ATOMIC_RELAXED);
    const uint64_t fiSlot = __atomic_load_n(&core.fiSlot, __ATOMIC_RELAXED);

    const ClusterDvfsConfig &cfg = clusterConfig(domain);
    const unsigned targetPermille = cfg.targetPermille;
    const uint64_t wStamp = base + (slot >> 12);
    const uint32_t wUtil0 = uint32_t(slot & 2047);
    const uint64_t wf = now > wStamp ? remains(now - wStamp, halfLife) : kOneFrac;
    const bool running = (slot >> 11 & 1) != 0;
    const uint32_t wall = running ? grow(wUtil0, kSlotOne, wf) : fade(wUtil0, wf);

    const uint64_t fStamp = base + (fiSlot >> 12);
    const uint32_t fUtil0 = uint32_t(fiSlot & 2047);
    const uint64_t ff = now > fStamp ? remains(now - fStamp, halfLife) : kOneFrac;
    uint32_t fi = 0;
    if (fiSlot >> 11 & 1) {
      const uint32_t scaleSlot =
          curKhz ? (curKhz >= maxKhz ? kSlotOne : uint32_t(uint64_t(kSlotOne) * curKhz / maxKhz)) : kSlotOne;
      const uint32_t moved = moveToward(fUtil0, scaleSlot, ff);
      fi = moved > fUtil0 ? moved : fUtil0;
    } else {
      fi = fade(fUtil0, ff);
    }

    uint32_t req = 0;
    if (wall * 1000u >= kBoostPermille * kSlotOne) {
      req = maxKhz;
    } else {
      const uint32_t effCur = curKhz ? curKhz : maxKhz;
      const uint32_t wallKhz = uint32_t(uint64_t(effCur) * wall * 1000u / (uint64_t(targetPermille) * kSlotOne));
      const uint32_t fiKhz = uint32_t(uint64_t(maxKhz) * fi * 1000u / (uint64_t(targetPermille) * kSlotOne));
      req = wallKhz > fiKhz ? wallKhz : fiKhz;
      if (req > maxKhz) req = maxKhz;
    }

    // Two-stage sweet-spot peak gate on both clusters (parameters from kClusterConfig):
    // - Perf (domain 0): hold short non-interactive bursts at 1.9968 GHz (OPP 8) until 16 ms sustained load;
    //   BACKGROUND/UTILITY threads may only inherit an outgoing foreground peak during the 12 ms window.
    // - Prime (domain 1): hold short bursts at 2.6496 GHz (OPP 7) until 32 ms sustained load.
    // Established peak threads (fi >= 90% of effective ceiling) and cluster-appropriate fast-peak workloads bypass the gate.
    const uint32_t hispeedKhz = cfg.hispeedKhz;
    if (req > hispeedKhz && maxKhz > hispeedKhz) {
      const uint64_t holdAbs = domain ? (primePeakHoldAbs ? primePeakHoldAbs : (halfLife * 2))
                                      : (perfPeakHoldAbs ? perfPeakHoldAbs : halfLife);
      const uint64_t sinceHigh = __atomic_load_n(&core.highLoadSince, __ATOMIC_RELAXED);
      const bool lowQos = domain == 0 && __atomic_load_n(&core.lowQosCap, __ATOMIC_RELAXED) != 0;
      const uint64_t inheritUntil = lowQos ? __atomic_load_n(&core.bgInheritUntil, __ATOMIC_RELAXED) : 0ULL;
      const bool allowBgInherit = !lowQos || (inheritUntil != 0ULL && now < inheritUntil);
      const bool sustainedCsw = allowBgInherit && running && sinceHigh && now >= sinceHigh && (now - sinceHigh) >= holdAbs;
      const bool sustainedRun =
          allowBgInherit && running && wall * 1000u >= kPrimeHighWallPermille * kSlotOne &&
          now >= wStamp && (now - wStamp) >= (holdAbs + halfLife);
      const uint32_t peakRefKhz = (effMaxKhz && effMaxKhz < maxKhz) ? effMaxKhz : maxKhz;
      const bool establishedPeak =
          running && allowBgInherit &&
          uint64_t(maxKhz) * fi * 1000u >= uint64_t(peakRefKhz) * kBoostPermille * kSlotOne;
      const uint8_t fastMask = domain ? kFastPeakPrime : kFastPeakPerf;
      const bool fastTrack = !lowQos && running && (__atomic_load_n(&core.fastPeak, __ATOMIC_RELAXED) & fastMask) != 0;
      if (!sustainedCsw && !sustainedRun && !establishedPeak && !fastTrack) req = hispeedKhz;
    }
    return req;
  }

  uint32_t coreInteractiveFloorKhz(unsigned cpu, uint64_t now) const
  {
    if (cpu >= kCores || !halfLife) return 0;
    // Only actively running cores may request the interactive floor; entering idle releases the
    // domain immediately to 384 MHz / 1.018 GHz instead of holding 1.69 GHz across quiet gaps.
    const uint64_t slot = __atomic_load_n(&cores[cpu].slot, __ATOMIC_RELAXED);
    if (!(slot >> 11 & 1)) return 0u;
    const uint64_t bSlot = __atomic_load_n(&cores[cpu].burstSlot, __ATOMIC_RELAXED);
    if (!(bSlot >> 11 & 1)) return 0u;
    uint32_t burst = uint32_t(bSlot & 2047u);
    if (!burst) return 0;
    const uint64_t bStamp = base + (bSlot >> 12);
    if (now > bStamp) burst = fade(burst, remains(now - bStamp, halfLife >> 2));
    return burst >= kInteractiveThreshold ? kInteractiveFloorKhz : 0u;
  }

  uint32_t domainInteractiveFloorKhz(uint64_t coreMask, uint64_t now) const
  {
    for (uint64_t m = coreMask; m; m &= m - 1) {
      const unsigned cpu = unsigned(__builtin_ctzll(m));
      if (coreInteractiveFloorKhz(cpu, now)) return kInteractiveFloorKhz;
    }
    return 0u;
  }

  // Summarizes live per-core wall utilisation across `coreMask` (idle cores count as 0).
  DomainLoadSummary domainLoadSummary(uint64_t coreMask, uint64_t now,
                                      unsigned busyThresholdPermille = kCoreBusyThresholdPermille) const
  {
    DomainLoadSummary s{};
    if (!coreMask) return s;
    uint32_t sumPm = 0;
    for (uint64_t m = coreMask; m; m &= m - 1) {
      const unsigned cpu = unsigned(__builtin_ctzll(m));
      if (cpu >= kCores) return DomainLoadSummary{};
      ++s.totalCores;
      const uint64_t slot = __atomic_load_n(&cores[cpu].slot, __ATOMIC_RELAXED);
      if (!(slot >> 11 & 1)) continue;
      const uint64_t wStamp = base + (slot >> 12);
      const uint32_t wUtil0 = uint32_t(slot & 2047u);
      const uint64_t wf = now > wStamp ? remains(now - wStamp, halfLife) : kOneFrac;
      const uint32_t wall = grow(wUtil0, kSlotOne, wf);
      uint32_t pm = (wall * 1000u) / kSlotOne;
      if (pm > 1000u) pm = 1000u;
      sumPm += pm;
      if (wall * 1000u >= busyThresholdPermille * kSlotOne) ++s.busyCores;
    }
    if (s.totalCores) {
      s.avgPermille = sumPm / s.totalCores;
      s.allBusy = (s.busyCores == s.totalCores);
    }
    return s;
  }

  // True when every core in `coreMask` is actively running with live wall util >= thresholdPermille.
  // Used to avoid bouncing normal thread groups onto a saturated 2-core Prime cluster.
  bool domainAllCoresBusy(uint64_t coreMask, uint64_t now,
                          unsigned thresholdPermille = kCoreBusyThresholdPermille) const
  {
    return domainLoadSummary(coreMask, now, thresholdPermille).allBusy;
  }

  // Max requested frequency across all cores in a shared-clock domain (sugov_next_freq_shared).
  // On Perf (domain 0), each core merges its interactive burst floor and enforces its own lowQosCap
  // (after any 12 ms foreground-inheritance window) before taking the max across all cores, so one
  // background core never depresses a sibling foreground core, and thermalCapKhz always dominates.
  uint32_t domainDemandKhz(uint64_t coreMask, uint64_t now, uint32_t curKhz, uint32_t maxKhz,
                           uint32_t thermalCapKhz = 0, unsigned domain = 0) const
  {
    const uint32_t cap = thermalCapKhz ? thermalCapKhz : maxKhz;
    uint32_t peak = 0;
    for (uint64_t m = coreMask; m; m &= m - 1) {
      const unsigned cpu = unsigned(__builtin_ctzll(m));
      if (cpu >= kCores) continue;
      uint32_t req = liveKhz(cpu, now, curKhz, maxKhz, domain, cap);
      if (domain == 0) {
        const uint32_t burstFloor = coreInteractiveFloorKhz(cpu, now);
        if (burstFloor > req) req = burstFloor;
        if (__atomic_load_n(&cores[cpu].lowQosCap, __ATOMIC_RELAXED) != 0) {
          const uint64_t inheritUntil = __atomic_load_n(&cores[cpu].bgInheritUntil, __ATOMIC_RELAXED);
          if (!(inheritUntil && now < inheritUntil) && req > kPerfHispeedKhz) req = kPerfHispeedKhz;
        }
      }
      if (req > peak) peak = req;
    }
    const uint32_t boostFloor = boostFloorKhz(domain, now);
    return effectiveTargetKhz(cap, peak, boostFloor);
  }
};

// The level for a load (permille of the current level's time); 25% headroom as Linux schedutil,
// a saturated domain goes straight to its fastest level.
inline unsigned loadLevel(const scmi::Domain &dom, unsigned current, unsigned permille)
{
  if (!dom.count) return 0;
  if (permille >= kBoostPermille || current >= dom.count) return dom.count - 1;
  return scmi::slowestAtLeast(dom, uint32_t(uint64_t(dom.levels[current].khz) * permille / kTargetPermille));
}

enum class FastRequest { Demand, RiseOnly, SetUnknown, Clamp };

// The DRAM's rate that a cluster needs at a frequency, up to each entry's: sun-v2.dtsi qcom_memlat, ddr, gold and prime. There gold ends
// at 3686 MHz and the bandwidth monitor (bwmon) raises a DRAM found busy. Nothing measures it here, so gold's last step is the most.
// Align Perf's 2092 MHz DDR step with OPP 8 (1996.8 MHz: hispeed, touch boost, and Low Power Mode ceiling) so routine 2 GHz interactive
// bursts stay at 8368 MB/s instead of bumping LPDDR5X to 3187 MHz (12748 MB/s).
struct MemoryStep {
  uint32_t khz, mhz;
};
constexpr MemoryStep kMemorySteps[2][7] = {
  {{748800, 547}, {960000, 1353}, {1363200, 1555}, {1996800, 2092}, {2572800, 3187}, {3072000, 3686}, {UINT32_MAX, 4761}},
  {{1017600, 547}, {1344000, 1353}, {1689600, 2092}, {2246400, 3187}, {2841600, 3686}, {3513600, 4224}, {UINT32_MAX, 4761}},
};
// kB/s of each channel, which is 4 bytes wide.
constexpr uint32_t memoryKbps(unsigned domain, uint32_t khz)
{
  const MemoryStep *step = kMemorySteps[domain];
  while (step->khz < khz) ++step;
  return step->mhz * 4000;
}

// Per-domain schedutil state shared between IRQ-disabled csw fast-switch and the 100 ms poll loop.
struct SchedutilDomain {
  uint64_t rateLimitAbs = 0;
  uint64_t lastUpdate = 0;
  uint32_t nextLevel = 0;
  uint32_t maxLevel = 0;   // atomic upper OPP ceiling (thermal / cap* / fixed* / mode 0/1)

  bool shouldUpdate(uint64_t now) const
  {
    const uint64_t prev = __atomic_load_n(&lastUpdate, __ATOMIC_ACQUIRE);
    return !prev || (now >= prev && now - prev >= rateLimitAbs);
  }

  unsigned clampLevel(unsigned target) const
  {
    const uint32_t cap = __atomic_load_n(&maxLevel, __ATOMIC_ACQUIRE);
    return target > cap ? cap : target;
  }

  // Caller holds the domain lock. Measure the firmware interval from the completed
  // register/doorbell write, even when the load sample originated much earlier.
  template <typename Clock>
  int commitFast(const scmi::FastChannel &fc, const scmi::Domain &dom, unsigned target,
                 Clock clock, FastRequest request = FastRequest::Demand)
  {
    target = clampLevel(target);
    const unsigned current = __atomic_load_n(&nextLevel, __ATOMIC_RELAXED);
    if ((request == FastRequest::RiseOnly && target <= current) ||
        (request == FastRequest::Demand && target == current) ||
        (request != FastRequest::Clamp && !shouldUpdate(clock())) ||
        !scmi::fastLevelSet(fc, dom, target)) return -1;
    __atomic_store_n(&lastUpdate, clock(), __ATOMIC_RELEASE);
    __atomic_store_n(&nextLevel, uint32_t(target), __ATOMIC_RELEASE);
    return int(target);
  }
};

}  // namespace sm8750thermal::governor
