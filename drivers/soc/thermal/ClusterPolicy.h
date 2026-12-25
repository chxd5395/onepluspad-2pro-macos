// SPDX-License-Identifier: BSD-2-Clause-Patent
// Dynamic thread-group cluster placement policy for SM8750 (6x Oryon Perf + 2x Oryon Prime).
//
// Under XNU's sched_amp (CONFIG_SCHED_EDGE_OPT_OUT=1), every thread group with no
// recommendation (CLUSTER_TYPE_SMP) places NONUI/UI/ABOVEUI threads on the 2-core Prime
// cluster first and spills to the 6-core Perf cluster. On SM8750 the six Perf cores run up
// to 3.53 GHz at much lower energy per unit work than the two Prime cores (4.32 GHz), so
// defaulting to Prime wakes the 2-core cluster out of Cluster Power Collapse for routine
// desktop, web, and short-burst work.
//
// This controller starts every thread group on CLUSTER_TYPE_E (the 6x Perf cluster) and
// promotes groups dynamically to CLUSTER_TYPE_P (2x Prime + spill across all 6x Perf) only
// when frequency-invariant demand or scheduling latency sustains past class-specific
// hysteresis thresholds, shedding non-critical work back to Perf under thermal pressure or
// macOS Low Power Mode.
//
// All per-group state packs lock-free into XNU's default 8-byte tg->tg_machine_data word
// (zero heap allocations, zero spinlocks, zero kernel patches).
#pragma once
#include <stdint.h>

namespace sm8750thermal::cluster {

// Verified against xnu-12377.121.6 osfmk/kern/thread_group.h.
constexpr uint64_t kTgIdSystem         = 0;  // kernel (-VM) + launchd
constexpr uint64_t kTgIdBackground     = 1;  // background daemons
constexpr uint64_t kTgIdVm             = 3;  // kernel VM threads
constexpr uint64_t kTgIdIoStorage      = 4;  // kernel IO storage threads
constexpr uint64_t kTgIdPerfController = 5;  // kernel CLPC threads
constexpr uint64_t kTgIdCellular       = 6;  // kernel cellular threads

constexpr uint32_t kTgFlagEfficient    = 0x0001u;  // THREAD_GROUP_FLAGS_EFFICIENT
constexpr uint32_t kTgFlagApplication  = 0x0002u;  // THREAD_GROUP_FLAGS_APPLICATION
constexpr uint32_t kTgFlagCritical     = 0x0004u;  // THREAD_GROUP_FLAGS_CRITICAL
constexpr uint32_t kTgFlagBestEffort   = 0x0008u;  // THREAD_GROUP_FLAGS_BEST_EFFORT
constexpr uint32_t kTgFlagUiApp        = 0x0100u;  // THREAD_GROUP_FLAGS_UI_APP
constexpr uint32_t kTgFlagGameMode     = 0x0800u;  // THREAD_GROUP_FLAGS_GAME_MODE

enum class PrimePolicy : uint8_t {
  Normal = 0,       // Nominal thermal, Low Power Mode off
  ThermalTrim = 1,  // Thermal Fair or Prime cooling state > 0: tighten non-critical promotion
  LowPower = 2,     // Low Power Mode or Thermal Serious+: demote non-critical to Perf
};

enum class PerfClass : uint8_t {
  Idle = 0,
  Background,
  Utility,
  NonUi,
  UserInitiated,
  Ui,
  AboveUi,
  Realtime,
  Kernel,
};

// Matches XNU cluster_type_t (SMP=0, E=1, P=2), plus None for no change.
enum class Recommendation : int8_t {
  None = -1,
  Smp  = 0,
  E    = 1,
  P    = 2,
};

// stage matches envelope::Stage (0=Nominal, 1=Fair, 2=Serious, 3=Critical).
constexpr PrimePolicy primePolicyFor(bool lowPower, unsigned thermalStage, unsigned primeCoolingState)
{
  if (lowPower || thermalStage >= 2u) return PrimePolicy::LowPower;
  if (thermalStage >= 1u || primeCoolingState > 0u) return PrimePolicy::ThermalTrim;
  return PrimePolicy::Normal;
}

constexpr const char *primePolicyName(PrimePolicy policy)
{
  switch (policy) {
    case PrimePolicy::Normal:      return "normal";
    case PrimePolicy::ThermalTrim: return "thermal-trim";
    case PrimePolicy::LowPower:    return "low-power";
  }
  return "normal";
}

// 8-byte atomic word packed in tg->tg_machine_data:
//   [63:28] 36 bits: lastMs     (monotonic ms; wraps after ~2.17 years)
//   [27:18] 10 bits: utilSlot   (0..1023, decaying group demand in kSlotOne units)
//   [17:10]  8 bits: holdMs     (0..255 ms hysteresis dwell timer)
//   [9:2]    8 bits: classBits  (cached TG classification)
//   [1:0]    2 bits: rec        (0=Smp/unset, 1=E, 2=P)
namespace detail {

constexpr uint64_t kMsMask        = (uint64_t(1) << 36) - 1u;
constexpr uint32_t kUtilMax       = 1023u;
constexpr uint32_t kHoldMax       = 255u;
// When rec == E, bit 7 of holdMs encodes post-demotion cooldown (lower 7 bits = remaining ms)
// to prevent E <-> P ping-pong, 12 MB L2 cache thrashing, and rebalance IPI storms.
constexpr uint32_t kHoldCooldownBit = 0x80u;
constexpr uint32_t kHoldValueMask   = 0x7fu;
constexpr uint32_t kDemoteCooldownMs = 32u;

constexpr uint8_t kClsPinnedE     = 1u << 0;  // pinned to Perf cluster (BG/VM/IO/CLPC/Cellular/Efficient/BestEffort)
constexpr uint8_t kClsCritical    = 1u << 1;  // THREAD_GROUP_FLAGS_CRITICAL (WindowServer/compositor)
constexpr uint8_t kClsGame        = 1u << 2;  // THREAD_GROUP_FLAGS_GAME_MODE
constexpr uint8_t kClsUiApp       = 1u << 3;  // THREAD_GROUP_FLAGS_UI_APP / APPLICATION
constexpr uint8_t kClsSystem      = 1u << 4;  // THREAD_GROUP_SYSTEM
constexpr uint8_t kClsStaticPin   = 1u << 5;  // pinned by static tgId (preserved across flags_update)
constexpr uint8_t kClsInitialized = 1u << 6;  // initialized by onInit
constexpr uint8_t kClsLaunch      = 1u << 7;  // short UI_APP / GAME_MODE cold-launch burst window (250 ms)

constexpr uint8_t kRecSmp = 0u;
constexpr uint8_t kRecE   = 1u;
constexpr uint8_t kRecP   = 2u;

// Maximum single-step accumulation for up-migration hysteresis so waking from a long sleep
// starts a fresh promotion dwell instead of counting sleep time as continuous busy time.
constexpr uint32_t kMaxUpStepMs = 32u;
// Cold-launch burst window for newly created / foreground-promoted UI_APP or GAME_MODE groups.
constexpr uint32_t kLaunchWindowMs = 250u;
// Wall-clock saturation bypass thresholds when Perf is already at >= input-boost OPP (1.997 GHz).
constexpr uint32_t kWallBypassBusySlot = 850u;
constexpr uint32_t kWallBypassInputSlot = 750u;

// Thresholds in kSlotOne (0..1024) units and dwell times in ms.
struct Thresholds {
  uint32_t upUtil;
  uint32_t upHoldMs;
  uint32_t downUtil;
  uint32_t downHoldMs;
  bool urgentPromote;
  bool forceDemote;
};

constexpr bool isStaticPinnedTgId(uint64_t tgId)
{
  return tgId == kTgIdBackground || tgId == kTgIdVm || tgId == kTgIdIoStorage ||
         tgId == kTgIdPerfController || tgId == kTgIdCellular;
}

constexpr uint8_t classifyFlags(uint32_t tgFlags, bool staticPin, bool isSystem)
{
  uint8_t cls = kClsInitialized;
  if (staticPin) cls |= kClsStaticPin | kClsPinnedE;
  if (isSystem) cls |= kClsSystem;
  if (tgFlags & (kTgFlagEfficient | kTgFlagBestEffort)) cls |= kClsPinnedE;
  if (tgFlags & kTgFlagCritical) cls |= kClsCritical;
  if (tgFlags & kTgFlagGameMode) cls |= kClsGame;
  if (tgFlags & (kTgFlagUiApp | kTgFlagApplication)) cls |= kClsUiApp;
  return cls;
}

constexpr uint64_t pack(uint64_t lastMs, uint32_t utilSlot, uint32_t holdMs, uint8_t classBits, uint8_t rec)
{
  const uint64_t ms = lastMs & kMsMask;
  const uint64_t u = utilSlot > kUtilMax ? kUtilMax : utilSlot;
  const uint64_t h = holdMs > kHoldMax ? kHoldMax : holdMs;
  return (ms << 28) | (u << 18) | (h << 10) | (uint64_t(classBits) << 2) | (rec & 3u);
}

constexpr uint64_t unpackMs(uint64_t w) { return w >> 28; }
constexpr uint32_t unpackUtil(uint64_t w) { return uint32_t((w >> 18) & 1023u); }
constexpr uint32_t unpackHold(uint64_t w) { return uint32_t((w >> 10) & 255u); }
constexpr uint8_t unpackCls(uint64_t w) { return uint8_t((w >> 2) & 255u); }
constexpr uint8_t unpackRec(uint64_t w) { return uint8_t(w & 3u); }

constexpr uint32_t elapsedMs(uint64_t prevMs, uint64_t nowMs)
{
  const uint64_t cur = nowMs & kMsMask;
  if (cur >= prevMs) {
    const uint64_t d = cur - prevMs;
    return d > 10000u ? 10000u : uint32_t(d);
  }
  const uint64_t back = prevMs - cur;
  if (back > (kMsMask >> 1)) {
    const uint64_t d = (kMsMask + 1u - prevMs) + cur;
    return d > 10000u ? 10000u : uint32_t(d);
  }
  return 0u;  // stale timestamp from another core
}

// Fast 16 ms half-life decay for 10-bit utilSlot: exact at every 16 ms boundary, linear between.
constexpr uint32_t decayUtil16ms(uint32_t util, uint32_t dtMs)
{
  if (!util || !dtMs) return util;
  const uint32_t shifts = dtMs >> 4;
  if (shifts >= 10u) return 0u;
  const uint32_t base = util >> shifts;
  const uint32_t rem = dtMs & 15u;
  return base - ((base * rem) >> 5);
}

constexpr bool isInteractiveClass(PerfClass perfClass)
{
  return perfClass == PerfClass::Realtime || perfClass == PerfClass::AboveUi ||
         perfClass == PerfClass::Ui || perfClass == PerfClass::UserInitiated;
}

constexpr Thresholds thresholdsFor(uint8_t cls, PerfClass perfClass, uint32_t nextUtil,
                                   uint64_t schedLatencyUs, bool perfClusterBusy,
                                   bool inputActive, PrimePolicy policy)
{
  const bool isCritical = (cls & kClsCritical) != 0;
  const bool isRealtime = perfClass == PerfClass::Realtime;
  if (policy == PrimePolicy::LowPower) {
    if (isCritical || isRealtime) {
      // Under Low Power Mode / Serious thermal, only a severely stalled compositor or realtime
      // audio/render thread may touch Prime (still bounded by the Low Power / thermal cap).
      return {750u, 16u, 500u, 20u, (schedLatencyUs >= 4000u && (isRealtime || nextUtil >= 750u)), false};
    }
    return {1025u, 255u, 1025u, 0u, false, true};
  }

  if (policy == PrimePolicy::ThermalTrim && !isCritical && !isRealtime) {
    return {900u, 40u, 650u, 20u, false, false};
  }

  if (cls & kClsGame) {
    return {450u, 8u, 250u, 64u, schedLatencyUs >= 1500u && nextUtil >= 300u, false};
  }

  // Realtime (CoreAudio, stylus/video deadlines) and Critical (WindowServer 120/144 Hz compositor):
  // protect against >= 1.5 ms scheduling stalls immediately without pinning idle work on Prime.
  if (isRealtime) {
    return {550u, 8u, 300u, 48u, schedLatencyUs >= 1500u, false};
  }

  if (isCritical || perfClass == PerfClass::AboveUi || perfClass == PerfClass::Ui) {
    const bool urgent = isCritical && schedLatencyUs >= 1500u && nextUtil >= 250u;
    const uint32_t hold = isCritical ? 8u : (inputActive ? 8u : 10u);
    return {550u, hold, 300u, 48u, urgent, false};
  }

  if ((cls & kClsSystem) || perfClass == PerfClass::Kernel) {
    const bool kernelSpill = perfClusterBusy && schedLatencyUs >= 3000u && nextUtil >= 700u;
    return {820u, 24u, 500u, 40u, kernelSpill, false};
  }

  // Application / UserInitiated / NonUi workload:
  // Perf is more power-efficient than Prime at equal clocks (up to 3.53 GHz uncapped), so routine
  // work stays on Perf until demand exceeds ~2.75 GHz equivalent (780/1024) for 16 ms, and returns
  // to Perf once demand drops below ~50% (inside Perf's efficiency zone).
  // - Immediate spill when all 6 Perf cores are saturated (>= 2.92 GHz) and queuing >= 3 ms (make -j8).
  // - Fast spill (6 ms) when Perf is saturated (>= 2.92 GHz) and queuing >= 1.5 ms.
  // - Faster interactive burst (8 ms) for foreground UI/UserInitiated during an active input gesture.
  if (perfClusterBusy && schedLatencyUs >= 3000u && nextUtil >= 550u) {
    return {550u, 6u, 500u, 48u, true, false};
  }
  if (perfClusterBusy && schedLatencyUs >= 1500u && nextUtil >= 550u) {
    return {550u, 6u, 500u, 48u, false, false};
  }
  const bool warmInteractiveBurst =
      inputActive && ((cls & kClsUiApp) || perfClass == PerfClass::UserInitiated);
  return {warmInteractiveBurst ? 650u : 780u, warmInteractiveBurst ? 8u : 16u, 500u, 48u, false, false};
}

}  // namespace detail

class ClusterPolicy {
 public:
  uint64_t upMigrations = 0;
  uint64_t downMigrations = 0;
  uint64_t launchBoosts = 0;
  uint64_t primeSaturatedSkips = 0;

  void reset()
  {
    __atomic_store_n(&upMigrations, 0ULL, __ATOMIC_RELAXED);
    __atomic_store_n(&downMigrations, 0ULL, __ATOMIC_RELAXED);
    __atomic_store_n(&launchBoosts, 0ULL, __ATOMIC_RELAXED);
    __atomic_store_n(&primeSaturatedSkips, 0ULL, __ATOMIC_RELAXED);
  }

  // Returns true when `tgData` belongs to a group that should bypass the 32 ms Prime peak gate
  // (active UI_APP/GAME_MODE cold launch, Critical compositor, or Game Mode).
  static bool fastPeakEligible(const void *tgData)
  {
    if (!tgData) return false;
    const uint64_t cur = __atomic_load_n(static_cast<const uint64_t *>(tgData), __ATOMIC_RELAXED);
    const uint8_t cls = detail::unpackCls(cur);
    return (cls & detail::kClsInitialized) != 0 &&
           (cls & (detail::kClsLaunch | detail::kClsCritical | detail::kClsGame)) != 0;
  }

  // Returns true while `tgData` is inside its 250 ms cold-launch window.
  static bool launchActive(const void *tgData)
  {
    if (!tgData) return false;
    const uint64_t cur = __atomic_load_n(static_cast<const uint64_t *>(tgData), __ATOMIC_RELAXED);
    const uint8_t cls = detail::unpackCls(cur);
    return (cls & detail::kClsInitialized) != 0 && (cls & detail::kClsLaunch) != 0;
  }

  // Called from sched_perfcontrol thread_group_init (including thread_group_resync(TRUE)).
  // Starts normal groups on CLUSTER_TYPE_E (6x Perf); newly spawned UI_APP or GAME_MODE groups
  // under Normal policy start immediately on CLUSTER_TYPE_P with a 250 ms launch burst window.
  Recommendation onInit(void *tgData, uint64_t tgId, uint32_t tgFlags, uint32_t tgSize, uint64_t nowMs,
                        PrimePolicy policy = PrimePolicy::Normal, bool allowLaunchBoost = false)
  {
    if (!tgData || tgSize < sizeof(uint64_t)) return Recommendation::None;
    uint8_t cls = detail::classifyFlags(tgFlags, detail::isStaticPinnedTgId(tgId), tgId == kTgIdSystem);
    const bool startOnPrime =
        allowLaunchBoost && policy == PrimePolicy::Normal && !(cls & detail::kClsPinnedE) &&
        ((tgFlags & (kTgFlagUiApp | kTgFlagGameMode)) != 0);
    if (startOnPrime) {
      cls |= detail::kClsLaunch;
      const uint64_t word = detail::pack(nowMs, 0u, 0u, cls, detail::kRecP);
      __atomic_store_n(static_cast<uint64_t *>(tgData), word, __ATOMIC_RELEASE);
      __atomic_fetch_add(&launchBoosts, 1ULL, __ATOMIC_RELAXED);
      return Recommendation::P;
    }
    const uint64_t word = detail::pack(nowMs, 0u, 0u, cls, detail::kRecE);
    __atomic_store_n(static_cast<uint64_t *>(tgData), word, __ATOMIC_RELEASE);
    return Recommendation::E;
  }

  // Called from sched_perfcontrol thread_group_flags_update.
  // Promotes newly foregrounded UI_APP / GAME_MODE groups immediately on Normal policy,
  // and immediately demotes groups marked EFFICIENT / BEST_EFFORT back to Perf.
  Recommendation onFlagsUpdate(void *tgData, uint32_t tgFlags, uint32_t tgSize, uint64_t nowMs,
                               PrimePolicy policy = PrimePolicy::Normal)
  {
    if (!tgData || tgSize < sizeof(uint64_t)) return Recommendation::None;
    auto *slot = static_cast<uint64_t *>(tgData);
    uint64_t cur = __atomic_load_n(slot, __ATOMIC_ACQUIRE);
    for (unsigned attempt = 0; attempt < 8; ++attempt) {
      const uint8_t oldCls = detail::unpackCls(cur);
      if (!(oldCls & detail::kClsInitialized)) return Recommendation::None;
      uint8_t newCls = detail::classifyFlags(
          tgFlags, (oldCls & detail::kClsStaticPin) != 0, (oldCls & detail::kClsSystem) != 0);
      const uint8_t oldRec = detail::unpackRec(cur);
      const bool pinned = (newCls & detail::kClsPinnedE) != 0;
      const bool gainedLaunchFlag =
          !pinned && policy == PrimePolicy::Normal &&
          (((tgFlags & kTgFlagUiApp) && !(oldCls & detail::kClsUiApp)) ||
           ((tgFlags & kTgFlagGameMode) && !(oldCls & detail::kClsGame)));

      if (pinned) {
        const bool mustDemote = oldRec == detail::kRecP;
        const uint64_t next = detail::pack(nowMs, detail::unpackUtil(cur), 0u, newCls, detail::kRecE);
        if (__atomic_compare_exchange_n(slot, &cur, next, true, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
          if (mustDemote) {
            __atomic_fetch_add(&downMigrations, 1ULL, __ATOMIC_RELAXED);
            return Recommendation::E;
          }
          return Recommendation::None;
        }
        continue;
      }

      if (gainedLaunchFlag) {
        newCls |= detail::kClsLaunch;
        const bool promote = oldRec != detail::kRecP;
        const uint64_t next = detail::pack(nowMs, detail::unpackUtil(cur), 0u, newCls, detail::kRecP);
        if (__atomic_compare_exchange_n(slot, &cur, next, true, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
          __atomic_fetch_add(&launchBoosts, 1ULL, __ATOMIC_RELAXED);
          if (promote) {
            __atomic_fetch_add(&upMigrations, 1ULL, __ATOMIC_RELAXED);
            return Recommendation::P;
          }
          return Recommendation::None;
        }
        continue;
      }

      if (oldCls & detail::kClsLaunch) newCls |= detail::kClsLaunch;
      const uint64_t next = detail::pack(nowMs, detail::unpackUtil(cur), detail::unpackHold(cur), newCls, oldRec);
      if (__atomic_compare_exchange_n(slot, &cur, next, true, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        return Recommendation::None;
      }
    }
    return Recommendation::None;
  }

  // Called from sched_perfcontrol thread_group_deinit (including thread_group_resync(FALSE) on stop).
  // Clears per-group state and restores XNU's default CLUSTER_TYPE_SMP recommendation.
  Recommendation onDeinit(void *tgData, uint32_t tgSize)
  {
    if (!tgData || tgSize < sizeof(uint64_t)) return Recommendation::None;
    __atomic_store_n(static_cast<uint64_t *>(tgData), 0ULL, __ATOMIC_RELEASE);
    return Recommendation::Smp;
  }

  // Evaluates whether a thread group should transition between Perf (E) and Prime (P).
  // Lock-free: safe to invoke from splsched csw and QUANTUM_EXPIRY callouts.
  Recommendation evaluate(void *tgData, PerfClass perfClass, uint32_t threadFiSlot,
                          uint64_t schedLatencyUs, bool perfClusterBusy, bool allowBgUtilP,
                          uint64_t nowMs, PrimePolicy policy, uint32_t threadWallSlot = 0,
                          bool perfAtHighOpp = false, bool inputActive = false,
                          bool primeSaturated = false)
  {
    if (!tgData || perfClass == PerfClass::Idle) return Recommendation::None;
    const bool isLowQos = (perfClass == PerfClass::Background || perfClass == PerfClass::Utility);
    if (threadFiSlot > detail::kUtilMax) threadFiSlot = detail::kUtilMax;
    if (threadWallSlot > detail::kUtilMax) threadWallSlot = detail::kUtilMax;
    if (perfClusterBusy) perfAtHighOpp = true;

    auto *slot = static_cast<uint64_t *>(tgData);
    uint64_t cur = __atomic_load_n(slot, __ATOMIC_ACQUIRE);
    for (unsigned attempt = 0; attempt < 4; ++attempt) {
      uint8_t cls = detail::unpackCls(cur);
      if (!(cls & detail::kClsInitialized)) return Recommendation::None;

      const uint8_t rec = detail::unpackRec(cur);
      const uint64_t prevMs = detail::unpackMs(cur);
      const uint32_t dtMs = detail::elapsedMs(prevMs, nowMs);
      const uint64_t storeMs = dtMs ? (nowMs & detail::kMsMask) : prevMs;
      const uint32_t decayed = detail::decayUtil16ms(detail::unpackUtil(cur), dtMs);

      // Net-benefit wall-clock bypass:
      // - Non-interactive tasks only bypass fiUtil once Perf is near full speed (>= 2.75 GHz),
      //   so work Perf handles comfortably at 2.0-2.4 GHz never pays cross-cluster L2/CPC cost.
      // - During active user input, foreground UI/UserInitiated bursts may bypass at >= 1.997 GHz.
      uint32_t effectiveSlot = threadFiSlot;
      if (!isLowQos) {
        const bool wallBurst =
            (perfClusterBusy && threadWallSlot >= detail::kWallBypassBusySlot) ||
            (inputActive && perfAtHighOpp &&
             (detail::isInteractiveClass(perfClass) || (cls & detail::kClsUiApp)) &&
             threadWallSlot >= detail::kWallBypassInputSlot);
        if (wallBurst && threadWallSlot > effectiveSlot) effectiveSlot = threadWallSlot;
      }

      // Low-QoS threads do not inflate their parent group's demand unless all_clusters is enabled,
      // preventing background helpers inside an app group from dragging the group onto Prime.
      const uint32_t sampleUtil = (isLowQos && !allowBgUtilP) ? 0u : effectiveSlot;
      const uint32_t nextUtil = sampleUtil > decayed ? sampleUtil : decayed;

      // Pinned-E groups stay on the 6-core Perf cluster unless all_clusters is explicitly enabled.
      if ((cls & detail::kClsPinnedE) && !allowBgUtilP) {
        cls &= ~detail::kClsLaunch;
        const bool demote = (rec == detail::kRecP);
        const uint64_t next = detail::pack(storeMs, nextUtil, 0u, cls, detail::kRecE);
        if (__atomic_compare_exchange_n(slot, &cur, next, true, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
          if (demote) {
            __atomic_fetch_add(&downMigrations, 1ULL, __ATOMIC_RELAXED);
            return Recommendation::E;
          }
          return Recommendation::None;
        }
        continue;
      }

      uint32_t nextHold = detail::unpackHold(cur);
      // Cold-launch burst window: hold on Prime for up to kLaunchWindowMs (250 ms) under Normal policy
      // so brief disk/Mach-O I/O stalls during app launch do not bounce the app back to Perf mid-launch.
      if (cls & detail::kClsLaunch) {
        if (policy != PrimePolicy::Normal) {
          cls &= ~detail::kClsLaunch;
          nextHold = 0u;
        } else {
          const uint32_t step = dtMs > detail::kHoldMax ? detail::kHoldMax : dtMs;
          const uint32_t age = nextHold + step > detail::kHoldMax ? detail::kHoldMax : nextHold + step;
          if (age < detail::kLaunchWindowMs) {
            const uint8_t targetRec = detail::kRecP;
            const bool promote = rec != detail::kRecP;
            const uint64_t next = detail::pack(storeMs, nextUtil, age, cls, targetRec);
            if (__atomic_compare_exchange_n(slot, &cur, next, true, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
              if (promote) {
                __atomic_fetch_add(&upMigrations, 1ULL, __ATOMIC_RELAXED);
                return Recommendation::P;
              }
              return Recommendation::None;
            }
            continue;
          }
          // Launch window expired: clear launch flag and hand off cleanly to normal hysteresis.
          cls &= ~detail::kClsLaunch;
          nextHold = 0u;
        }
      }

      const detail::Thresholds th = detail::thresholdsFor(
          cls, perfClass, nextUtil, schedLatencyUs, perfClusterBusy, inputActive, policy);

      uint8_t nextRec = rec ? rec : detail::kRecE;
      Recommendation change = Recommendation::None;
      bool skippedSaturated = false;

      if (th.forceDemote) {
        if (nextRec == detail::kRecP) {
          nextRec = detail::kRecE;
          nextHold = detail::kHoldCooldownBit | detail::kDemoteCooldownMs;
          change = Recommendation::E;
        } else if (nextHold & detail::kHoldCooldownBit) {
          const uint32_t rem = nextHold & detail::kHoldValueMask;
          nextHold = dtMs >= rem ? 0u : (detail::kHoldCooldownBit | (rem - dtMs));
        } else {
          nextHold = 0u;
        }
      } else if (nextRec == detail::kRecE) {
        const bool preemptsPrime =
            (cls & (detail::kClsCritical | detail::kClsGame)) != 0 || perfClass == PerfClass::Realtime;
        const bool latencyEmergency =
            ((cls & detail::kClsCritical) != 0 || perfClass == PerfClass::Realtime) && th.urgentPromote;

        // Tick down post-demotion cooldown; normal groups wait out the 32 ms cooldown to prevent
        // E <-> P ping-pong, while Critical/Realtime latency emergencies may still override it.
        bool coolingDown = false;
        if (nextHold & detail::kHoldCooldownBit) {
          const uint32_t rem = nextHold & detail::kHoldValueMask;
          if (dtMs >= rem) {
            nextHold = 0u;
          } else {
            nextHold = detail::kHoldCooldownBit | (rem - dtMs);
            coolingDown = true;
          }
        }

        if (isLowQos && !allowBgUtilP) {
          if (!coolingDown) nextHold = 0u;
        } else if (coolingDown) {
          if (latencyEmergency) {
            nextRec = detail::kRecP;
            nextHold = 0u;
            change = Recommendation::P;
          }
        } else if (primeSaturated && !preemptsPrime) {
          // Both Prime cores are already saturated: keep normal groups on Perf's warm 12 MB L2
          // instead of paying rebalance IPI + cache miss cost only to spill back to Perf.
          if (th.urgentPromote || nextUtil >= th.upUtil) skippedSaturated = true;
          nextHold = 0u;
        } else if (th.urgentPromote) {
          nextRec = detail::kRecP;
          nextHold = 0u;
          change = Recommendation::P;
        } else if (nextUtil >= th.upUtil) {
          if (dtMs > detail::kMaxUpStepMs) {
            nextHold = 1u;
          } else {
            nextHold = nextHold + dtMs > detail::kHoldValueMask ? detail::kHoldValueMask : nextHold + dtMs;
          }
          if (nextHold >= th.upHoldMs) {
            nextRec = detail::kRecP;
            nextHold = 0u;
            change = Recommendation::P;
          }
        } else {
          nextHold = 0u;
        }
      } else if (nextRec == detail::kRecP) {
        if (nextUtil < th.downUtil) {
          const uint32_t step = dtMs > detail::kHoldValueMask ? detail::kHoldValueMask : dtMs;
          nextHold = nextHold + step > detail::kHoldValueMask ? detail::kHoldValueMask : nextHold + step;
          if (nextHold >= th.downHoldMs) {
            nextRec = detail::kRecE;
            nextHold = detail::kHoldCooldownBit | detail::kDemoteCooldownMs;
            change = Recommendation::E;
          }
        } else {
          nextHold = 0u;
        }
      }

      const uint64_t next = detail::pack(storeMs, nextUtil, nextHold, cls, nextRec);
      if (__atomic_compare_exchange_n(slot, &cur, next, true, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        if (change == Recommendation::P) __atomic_fetch_add(&upMigrations, 1ULL, __ATOMIC_RELAXED);
        else if (change == Recommendation::E) __atomic_fetch_add(&downMigrations, 1ULL, __ATOMIC_RELAXED);
        else if (skippedSaturated) __atomic_fetch_add(&primeSaturatedSkips, 1ULL, __ATOMIC_RELAXED);
        return change;
      }
    }
    return Recommendation::None;
  }
};

}  // namespace sm8750thermal::cluster
