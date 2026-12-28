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
// When rec == E, bit 7 of holdMs encodes post-demotion cooldown (lower 7 bits = remaining ms, max 127 ms)
// to prevent E <-> P ping-pong, 12 MB L2 cache thrashing, and rebalance IPI storms.
// When kClsLaunch is active, bit 7 tracks one prior valid low-util sample (< 25%) and lower 7 bits
// store launch age in 2 ms units (0..127 -> 0..254 ms).
constexpr uint32_t kHoldCooldownBit    = 0x80u;
constexpr uint32_t kLaunchLowSampleBit = 0x80u;
constexpr uint32_t kHoldValueMask      = 0x7fu;

// Per-class post-demotion cooldowns (ms), clamped to kHoldValueMask (127 ms).
// Note: xnu-12377.121.6 osfmk/kern/thread_group.h defines no media playback TG flag, so three real
// classes cover interactive/UI, normal foreground, and background/system work.
constexpr uint32_t kCooldownInteractiveMs = 24u;
constexpr uint32_t kCooldownForegroundMs  = 32u;
constexpr uint32_t kCooldownBackgroundMs  = 120u;

// Evaluation throttle intervals (ms) for steady-state non-urgent callbacks (zero atomic RMW while cached).
constexpr uint32_t kEvalThrottleFgMs = 4u;
constexpr uint32_t kEvalThrottleBgMs = 16u;

constexpr uint8_t kClsPinnedE     = 1u << 0;  // pinned to Perf cluster (BG/VM/IO/CLPC/Cellular/Efficient/BestEffort)
constexpr uint8_t kClsCritical    = 1u << 1;  // THREAD_GROUP_FLAGS_CRITICAL (WindowServer/compositor)
constexpr uint8_t kClsGame        = 1u << 2;  // THREAD_GROUP_FLAGS_GAME_MODE
constexpr uint8_t kClsUiApp       = 1u << 3;  // THREAD_GROUP_FLAGS_UI_APP (foreground UI app)
constexpr uint8_t kClsSystem      = 1u << 4;  // THREAD_GROUP_SYSTEM
constexpr uint8_t kClsStaticPin   = 1u << 5;  // pinned by static tgId (preserved across flags_update)
constexpr uint8_t kClsInitialized = 1u << 6;  // initialized by onInit
constexpr uint8_t kClsLaunch      = 1u << 7;  // on-demand staged UI_APP / GAME_MODE cold-launch window (32->64->150->250 ms)

constexpr uint8_t kRecSmp = 0u;
constexpr uint8_t kRecE   = 1u;
constexpr uint8_t kRecP   = 2u;

// Maximum single-step accumulation for up-migration hysteresis so waking from a long sleep
// starts a fresh promotion dwell instead of counting sleep time as continuous busy time.
constexpr uint32_t kMaxUpStepMs = 32u;
// On-demand staged cold-launch checkpoints (ms from launch start) and thresholds in kSlotOne (0..1024).
constexpr uint32_t kLaunchStage1Ms          = 32u;
constexpr uint32_t kLaunchStage2Ms          = 64u;
constexpr uint32_t kLaunchStage3Ms          = 150u;
constexpr uint32_t kLaunchWindowMs          = 250u;
constexpr uint32_t kLaunchContinueSlot      = 614u;   // 60% demand to extend past a stage boundary
constexpr uint32_t kLaunchLowSlot           = 256u;   // 25% demand; 2 consecutive valid samples clear launch early
constexpr uint64_t kLaunchContinueLatencyUs = 1500u;  // >= 1.5 ms wait also extends launch past a stage boundary
// Foreground flags_update launch gating: admit freshly spawned groups receiving their initial UI_APP flag
// within 500 ms or already-busy groups (>= 30%), avoiding spurious Prime wakes on idle Cmd+Tab switches.
constexpr uint32_t kFreshSpawnLaunchMs      = 500u;
constexpr uint32_t kFgSwitchLaunchSlot      = 300u;
// Idle sweep threshold (ms): sleeping P-recommended groups revert to E so their next light wakeup stays on Perf.
constexpr uint32_t kIdlePrimeSweepMs        = 120u;
// Wall-clock saturation bypass thresholds (kSlotOne = 1024):
// - Independent single-thread foreground heavy path: >= 85% (870/1024) continuous 16 ms even if Perf cluster isn't busy.
// - Perf-busy spillover and input-assisted foreground bursts.
constexpr uint32_t kSingleThreadHeavySlot = 870u;
constexpr uint32_t kWallBypassBusySlot    = 850u;
constexpr uint32_t kWallBypassInputSlot   = 750u;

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
  if (tgFlags & kTgFlagUiApp) cls |= kClsUiApp;
  return cls;
}

// Shared launch admission rule used by both onInit() and onFlagsUpdate().
constexpr bool canAdmitLaunch(uint8_t cls, uint32_t tgFlags, PrimePolicy policy, bool primeSaturated)
{
  return policy == PrimePolicy::Normal && !primeSaturated && !(cls & kClsPinnedE) &&
         ((tgFlags & (kTgFlagUiApp | kTgFlagGameMode)) != 0);
}

constexpr uint32_t demoteCooldownMs(uint8_t cls, PerfClass perfClass, bool inputActive)
{
  uint32_t ms = kCooldownForegroundMs;
  if ((cls & (kClsPinnedE | kClsSystem)) ||
      perfClass == PerfClass::Background || perfClass == PerfClass::Utility ||
      perfClass == PerfClass::Kernel) {
    ms = kCooldownBackgroundMs;
  } else if (inputActive ||
             (cls & (kClsCritical | kClsGame | kClsUiApp)) ||
             perfClass == PerfClass::Realtime ||
             perfClass == PerfClass::AboveUi ||
             perfClass == PerfClass::Ui) {
    ms = kCooldownInteractiveMs;
  }
  return ms > kHoldValueMask ? kHoldValueMask : ms;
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
    return {450u, 8u, 320u, 64u, schedLatencyUs >= 1500u && nextUtil >= 300u, false};
  }

  // Realtime (CoreAudio, stylus/video deadlines) and Critical (WindowServer 120/144 Hz compositor):
  // protect against >= 1.5 ms scheduling stalls immediately without pinning idle work on Prime.
  if (isRealtime) {
    return {550u, 8u, 400u, 48u, schedLatencyUs >= 1500u, false};
  }

  if (isCritical || perfClass == PerfClass::AboveUi || perfClass == PerfClass::Ui) {
    const bool urgent = isCritical && schedLatencyUs >= 1500u && nextUtil >= 250u;
    const uint32_t hold = isCritical ? 8u : (inputActive ? 8u : 10u);
    return {550u, hold, 400u, 48u, urgent, false};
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
  uint64_t idleDemotes = 0;
  uint64_t launchEarlyExits = 0;

  void reset()
  {
    __atomic_store_n(&upMigrations, 0ULL, __ATOMIC_RELAXED);
    __atomic_store_n(&downMigrations, 0ULL, __ATOMIC_RELAXED);
    __atomic_store_n(&launchBoosts, 0ULL, __ATOMIC_RELAXED);
    __atomic_store_n(&primeSaturatedSkips, 0ULL, __ATOMIC_RELAXED);
    __atomic_store_n(&idleDemotes, 0ULL, __ATOMIC_RELAXED);
    __atomic_store_n(&launchEarlyExits, 0ULL, __ATOMIC_RELAXED);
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
  // under Normal policy with Prime headroom start on CLUSTER_TYPE_P with an on-demand staged launch window.
  Recommendation onInit(void *tgData, uint64_t tgId, uint32_t tgFlags, uint32_t tgSize, uint64_t nowMs,
                        PrimePolicy policy = PrimePolicy::Normal, bool allowLaunchBoost = false,
                        bool primeSaturated = false)
  {
    if (!tgData || tgSize < sizeof(uint64_t)) return Recommendation::None;
    uint8_t cls = detail::classifyFlags(tgFlags, detail::isStaticPinnedTgId(tgId), tgId == kTgIdSystem);
    const bool startOnPrime =
        allowLaunchBoost && detail::canAdmitLaunch(cls, tgFlags, policy, primeSaturated);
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
  // Promotes newly foregrounded UI_APP / GAME_MODE groups on Normal policy when Prime has headroom,
  // preserves an existing launch window without resetting its start time on repeated foreground flag
  // updates, clears launch on backgrounding or non-Normal policy, and immediately demotes EFFICIENT /
  // BEST_EFFORT groups back to Perf.
  Recommendation onFlagsUpdate(void *tgData, uint32_t tgFlags, uint32_t tgSize, uint64_t nowMs,
                               PrimePolicy policy = PrimePolicy::Normal, bool primeSaturated = false)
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
      const bool hadFg = (oldCls & (detail::kClsUiApp | detail::kClsGame)) != 0;
      const bool hasFg = (tgFlags & (kTgFlagUiApp | kTgFlagGameMode)) != 0;
      const bool newlyForeground = !hadFg && hasFg;

      if (pinned) {
        const bool mustDemote = oldRec == detail::kRecP;
        const uint32_t nextHold =
            mustDemote ? (detail::kHoldCooldownBit | detail::kCooldownBackgroundMs) : 0u;
        const uint64_t next = detail::pack(nowMs, detail::unpackUtil(cur), nextHold, newCls, detail::kRecE);
        if (__atomic_compare_exchange_n(slot, &cur, next, true, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
          if (mustDemote) {
            __atomic_fetch_add(&downMigrations, 1ULL, __ATOMIC_RELAXED);
            return Recommendation::E;
          }
          return oldRec == detail::kRecSmp ? Recommendation::E : Recommendation::None;
        }
        continue;
      }

      const uint32_t dtMs = detail::elapsedMs(detail::unpackMs(cur), nowMs);
      const uint32_t prevUtil = detail::unpackUtil(cur);
      const uint32_t decayed = detail::decayUtil16ms(prevUtil, dtMs);

      if (newlyForeground && !(oldCls & detail::kClsLaunch) &&
          detail::canAdmitLaunch(newCls, tgFlags, policy, primeSaturated)) {
        const bool isGameEnter = (tgFlags & kTgFlagGameMode) != 0;
        const bool freshSpawnFg =
            (prevUtil == 0u && detail::unpackHold(cur) == 0u && dtMs <= detail::kFreshSpawnLaunchMs);
        const bool busyFgSwitch = (decayed >= detail::kFgSwitchLaunchSlot);
        if (isGameEnter || freshSpawnFg || busyFgSwitch) {
          newCls |= detail::kClsLaunch;
          const bool promote = oldRec != detail::kRecP;
          const uint64_t next = detail::pack(nowMs, prevUtil, 0u, newCls, detail::kRecP);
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
      }

      const bool demoteBgOrPolicy =
          oldRec == detail::kRecP && !(newCls & detail::kClsCritical) &&
          ((hadFg && !hasFg && ((oldCls & detail::kClsLaunch) != 0 || decayed < 500u)) ||
           (policy == PrimePolicy::LowPower) ||
           ((oldCls & detail::kClsLaunch) != 0 && policy == PrimePolicy::ThermalTrim && decayed < 650u));
      if (demoteBgOrPolicy) {
        const uint32_t nextHold = detail::kHoldCooldownBit | detail::kCooldownForegroundMs;
        const uint64_t next = detail::pack(nowMs, decayed, nextHold, newCls, detail::kRecE);
        if (__atomic_compare_exchange_n(slot, &cur, next, true, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
          __atomic_fetch_add(&downMigrations, 1ULL, __ATOMIC_RELAXED);
          return Recommendation::E;
        }
        continue;
      }

      const uint64_t storeMs = detail::unpackMs(cur);
      uint32_t storeHold = detail::unpackHold(cur);
      if (oldCls & detail::kClsLaunch) {
        if (hasFg && policy == PrimePolicy::Normal) {
          // Preserve existing launch window and start anchor on repeated foreground flag updates.
          newCls |= detail::kClsLaunch;
        } else {
          // Remaining heavy or Critical group leaving launch boost: clear launch without extending idle timer.
          storeHold = 0u;
        }
      }
      const uint64_t next = detail::pack(storeMs, prevUtil, storeHold, newCls, oldRec);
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

  // Resets a group back to CLUSTER_TYPE_SMP while preserving its initialized class bits (for live A/B disable).
  Recommendation resetToSmp(void *tgData, uint64_t nowMs)
  {
    if (!tgData) return Recommendation::None;
    auto *slot = static_cast<uint64_t *>(tgData);
    uint64_t cur = __atomic_load_n(slot, __ATOMIC_ACQUIRE);
    for (unsigned attempt = 0; attempt < 4; ++attempt) {
      uint8_t cls = detail::unpackCls(cur);
      if (!(cls & detail::kClsInitialized)) return Recommendation::None;
      const uint8_t rec = detail::unpackRec(cur);
      if (rec == detail::kRecSmp && !(cls & detail::kClsLaunch)) return Recommendation::None;
      cls &= ~detail::kClsLaunch;
      const uint64_t next = detail::pack(nowMs, 0u, 0u, cls, detail::kRecSmp);
      if (__atomic_compare_exchange_n(slot, &cur, next, true, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        return Recommendation::Smp;
      }
    }
    return Recommendation::None;
  }

  // Periodic / policy-change sweep for tracked P-recommended groups:
  // - If resetSmp: restores CLUSTER_TYPE_SMP and tells caller to untrack.
  // - If group is no longer on P: tells caller to untrack (returns None).
  // - If LowPower (non-Critical), ThermalTrim (non-Critical, decayed < 650), or silent for
  //   >= kIdlePrimeSweepMs (120 ms): demotes cleanly to E so a sleeping or thermally trimmed group
  //   does not wake or linger on the Prime cluster.
  Recommendation sweepTrackedPrime(void *tgData, uint64_t nowMs, PrimePolicy policy, bool resetSmp, bool *keepTracked)
  {
    if (keepTracked) *keepTracked = false;
    if (!tgData) return Recommendation::None;
    if (resetSmp) return resetToSmp(tgData, nowMs);
    auto *slot = static_cast<uint64_t *>(tgData);
    uint64_t cur = __atomic_load_n(slot, __ATOMIC_ACQUIRE);
    for (unsigned attempt = 0; attempt < 4; ++attempt) {
      uint8_t cls = detail::unpackCls(cur);
      if (!(cls & detail::kClsInitialized)) return Recommendation::None;
      if (detail::unpackRec(cur) != detail::kRecP) return Recommendation::None;

      const uint32_t dtMs = detail::elapsedMs(detail::unpackMs(cur), nowMs);
      const uint32_t decayed = detail::decayUtil16ms(detail::unpackUtil(cur), dtMs);
      const bool forceLpm = (policy == PrimePolicy::LowPower) && !(cls & detail::kClsCritical);
      const bool trimDemote =
          (policy == PrimePolicy::ThermalTrim) && !(cls & detail::kClsCritical) && (decayed < 650u);
      const bool idleExpired = (dtMs >= detail::kIdlePrimeSweepMs);
      if (!forceLpm && !trimDemote && !idleExpired) {
        if (keepTracked) *keepTracked = true;
        return Recommendation::None;
      }

      cls &= ~detail::kClsLaunch;
      const uint64_t storeMs = (idleExpired && !forceLpm && !trimDemote) ? detail::unpackMs(cur) : nowMs;
      const uint32_t nextHold =
          (forceLpm || trimDemote) ? (detail::kHoldCooldownBit | detail::kCooldownForegroundMs) : 0u;
      const uint64_t next = detail::pack(storeMs, decayed, nextHold, cls, detail::kRecE);
      if (__atomic_compare_exchange_n(slot, &cur, next, true, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        __atomic_fetch_add(&downMigrations, 1ULL, __ATOMIC_RELAXED);
        if (idleExpired) __atomic_fetch_add(&idleDemotes, 1ULL, __ATOMIC_RELAXED);
        return Recommendation::E;
      }
    }
    if (keepTracked) *keepTracked = true;
    return Recommendation::None;
  }

  // Evaluates whether a thread group should transition between Perf (E) and Prime (P).
  // Lock-free: safe to invoke from splsched csw and QUANTUM_EXPIRY callouts.
  Recommendation evaluate(void *tgData, PerfClass perfClass, uint32_t threadFiSlot,
                          uint64_t schedLatencyUs, bool perfClusterBusy, bool allowBgUtilP,
                          uint64_t nowMs, PrimePolicy policy, uint32_t threadWallSlot = 0,
                          bool perfAtHighOpp = false, bool inputActive = false,
                          bool primeSaturated = false,
                          uint32_t threadActualFiSlot = detail::kUtilMax + 1u)
  {
    if (!tgData || perfClass == PerfClass::Idle) return Recommendation::None;
    const bool isLowQos = (perfClass == PerfClass::Background || perfClass == PerfClass::Utility);
    const bool hasActualFi = threadActualFiSlot <= detail::kUtilMax;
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

      // Net-benefit wall-clock bypass + independent single-thread heavy foreground path:
      // - When already on Prime (kRecP), evaluate retention/demotion from actual PELT fiUtil rather
      //   than sticky fiEst so finished bursts waking on periodic light timers demote promptly.
      // - Independent single-thread foreground heavy path: >= 85% wall util while Perf is at/above
      //   sweet-spot OPP qualifies for Prime after 16 ms dwell even if the 6-core Perf cluster isn't busy.
      // - Perf cluster busy spillover: >= 850/1024 wall util when Perf cluster is saturated.
      // - Active user input: foreground UI/UserInitiated bursts bypass at >= 750/1024.
      uint32_t effectiveSlot = (rec == detail::kRecP && hasActualFi) ? threadActualFiSlot : threadFiSlot;
      if (!isLowQos) {
        const bool fgSingleHeavy =
            perfAtHighOpp && !(cls & (detail::kClsPinnedE | detail::kClsSystem)) &&
            perfClass != PerfClass::Kernel &&
            threadWallSlot >= detail::kSingleThreadHeavySlot;
        const bool wallBurst =
            fgSingleHeavy ||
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

      const detail::Thresholds preTh = detail::thresholdsFor(
          cls, perfClass, nextUtil, schedLatencyUs, perfClusterBusy, inputActive, policy);

      // Fast-path evaluation throttle (zero atomic RMW while cached):
      // steady-state foreground evaluates at most every 4 ms and background every 16 ms, with
      // immediate bypass for input, Realtime/Critical/Game/Launch, >= 1.5 ms wait, non-Normal policy,
      // or demand crossing a promotion/demotion threshold.
      const uint32_t throttleMs =
          (isLowQos || (cls & detail::kClsPinnedE)) ? detail::kEvalThrottleBgMs : detail::kEvalThrottleFgMs;
      if (dtMs < throttleMs) {
        const uint32_t hold = detail::unpackHold(cur);
        const bool buildingUp = rec == detail::kRecE && hold && !(hold & detail::kHoldCooldownBit);
        const bool urgent =
            rec == detail::kRecSmp || buildingUp ||
            (rec == detail::kRecP && nextUtil >= preTh.upUtil &&
             (hold || detail::unpackUtil(cur) < preTh.upUtil)) ||
            (rec == detail::kRecP && detail::unpackUtil(cur) < preTh.downUtil && nextUtil >= preTh.downUtil) ||
            inputActive ||
            perfClass == PerfClass::Realtime ||
            (cls & (detail::kClsCritical | detail::kClsGame | detail::kClsLaunch)) != 0 ||
            schedLatencyUs >= detail::kLaunchContinueLatencyUs ||
            policy != PrimePolicy::Normal ||
            preTh.forceDemote ||
            preTh.urgentPromote ||
            ((cls & detail::kClsPinnedE) && !allowBgUtilP && rec == detail::kRecP) ||
            (rec == detail::kRecE && !isLowQos && !(cls & detail::kClsPinnedE) && !primeSaturated &&
             nextUtil >= preTh.upUtil) ||
            (rec == detail::kRecP && nextUtil < preTh.downUtil);
        if (!urgent) return Recommendation::None;
      }

      // Pinned-E groups stay on the 6-core Perf cluster unless all_clusters is explicitly enabled.
      if ((cls & detail::kClsPinnedE) && !allowBgUtilP) {
        cls &= ~detail::kClsLaunch;
        const bool demote = (rec == detail::kRecP);
        const uint32_t pinHold =
            demote ? (detail::kHoldCooldownBit | detail::demoteCooldownMs(cls, perfClass, inputActive)) : 0u;
        const uint64_t next = detail::pack(storeMs, nextUtil, pinHold, cls, detail::kRecE);
        if (__atomic_compare_exchange_n(slot, &cur, next, true, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
          if (demote) {
            __atomic_fetch_add(&downMigrations, 1ULL, __ATOMIC_RELAXED);
            return Recommendation::E;
          }
          return rec == detail::kRecSmp ? Recommendation::E : Recommendation::None;
        }
        continue;
      }

      uint32_t nextHold = detail::unpackHold(cur);
      // On-demand staged cold-launch window (32 -> 64 -> 150 -> 250 ms from launch start):
      // - Initial grant is 32 ms; crossing 32/64/150 ms extends only if demand >= 60% or wait >= 1.5 ms.
      // - Hard cap at 250 ms.
      // - Two consecutive valid foreground samples (dt >= 2 ms) below 25%, or non-Normal policy, clears early.
      bool launchExitedEarly = false;
      bool launchEnded = false;
      if (cls & detail::kClsLaunch) {
        if (policy != PrimePolicy::Normal) {
          cls &= ~detail::kClsLaunch;
          nextHold = 0u;
          launchExitedEarly = true;
          launchEnded = true;
        } else {
          const uint32_t prevAgeTicks = nextHold & detail::kHoldValueMask;
          const uint32_t prevAgeMs = prevAgeTicks * 2u;
          const bool prevLow = (nextHold & detail::kLaunchLowSampleBit) != 0;
          const uint32_t totalMs = prevAgeMs + dtMs;

          bool exitLaunch = (totalMs >= detail::kLaunchWindowMs);
          bool nextLow = prevLow;
          if (!exitLaunch && !isLowQos && dtMs >= 2u) {
            if (nextUtil < detail::kLaunchLowSlot) {
              if (prevLow) {
                exitLaunch = true;
                launchExitedEarly = true;
              } else {
                nextLow = true;
              }
            } else {
              nextLow = false;
            }
          }
          if (!exitLaunch) {
            const bool crossedGate =
                (prevAgeMs < detail::kLaunchStage1Ms && totalMs >= detail::kLaunchStage1Ms) ||
                (prevAgeMs < detail::kLaunchStage2Ms && totalMs >= detail::kLaunchStage2Ms) ||
                (prevAgeMs < detail::kLaunchStage3Ms && totalMs >= detail::kLaunchStage3Ms);
            if (crossedGate) {
              const bool keepLaunch =
                  (!isLowQos && nextUtil >= detail::kLaunchContinueSlot) ||
                  (schedLatencyUs >= detail::kLaunchContinueLatencyUs);
              if (!keepLaunch) {
                exitLaunch = true;
                launchExitedEarly = true;
              }
            }
          }

          if (!exitLaunch) {
            uint32_t newAgeTicks = totalMs / 2u;
            if (newAgeTicks > detail::kHoldValueMask) newAgeTicks = detail::kHoldValueMask;
            const uint32_t deltaTicks = newAgeTicks >= prevAgeTicks ? (newAgeTicks - prevAgeTicks) : 0u;
            // Advance stored timestamp strictly by 2 ms ticks so odd-ms remainders accumulate without drift.
            const uint64_t launchMs = (prevMs + uint64_t(deltaTicks) * 2u) & detail::kMsMask;
            const uint32_t launchHold = newAgeTicks | (nextLow ? detail::kLaunchLowSampleBit : 0u);
            const bool promote = rec != detail::kRecP;
            const uint64_t next = detail::pack(launchMs, nextUtil, launchHold, cls, detail::kRecP);
            if (__atomic_compare_exchange_n(slot, &cur, next, true, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
              if (promote) {
                __atomic_fetch_add(&upMigrations, 1ULL, __ATOMIC_RELAXED);
                return Recommendation::P;
              }
              return Recommendation::None;
            }
            continue;
          }
          // Launch window ended (cap, stage gate, or 2 consecutive low samples): hand off to normal hysteresis.
          cls &= ~detail::kClsLaunch;
          nextHold = 0u;
          launchEnded = true;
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
          nextHold = detail::kHoldCooldownBit | detail::demoteCooldownMs(cls, perfClass, inputActive);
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
        // Under sched_amp, CLUSTER_TYPE_E cannot spill to idle Prime cores: if Perf is genuinely saturated
        // with >= 3 ms queueing (urgentPromote) and Prime has idle headroom, let foreground work override cooldown.
        const bool perfSpillEmergency =
            perfClusterBusy && !primeSaturated && th.urgentPromote && !isLowQos &&
            !(cls & (detail::kClsPinnedE | detail::kClsSystem)) && perfClass != PerfClass::Kernel;

        // Tick down per-class post-demotion cooldown; normal groups wait out cooldown to prevent
        // E <-> P ping-pong, while Critical/Realtime or saturated-Perf queueing emergencies may override it.
        bool coolingDown = false;
        uint32_t upDt = dtMs;
        if (nextHold & detail::kHoldCooldownBit) {
          const uint32_t rem = nextHold & detail::kHoldValueMask;
          if (dtMs >= rem) {
            nextHold = 0u;
            upDt = dtMs - rem;
          } else {
            nextHold = detail::kHoldCooldownBit | (rem - dtMs);
            coolingDown = true;
          }
        }

        if (isLowQos && !allowBgUtilP) {
          if (!coolingDown) nextHold = 0u;
        } else if (coolingDown) {
          if (latencyEmergency || perfSpillEmergency) {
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
            nextHold = nextHold + upDt > detail::kHoldValueMask ? detail::kHoldValueMask : nextHold + upDt;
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
        if (nextUtil < th.downUtil && !th.urgentPromote) {
          if (launchEnded) {
            nextRec = detail::kRecE;
            nextHold = detail::kHoldCooldownBit | detail::demoteCooldownMs(cls, perfClass, inputActive);
            change = Recommendation::E;
          } else {
            uint32_t step = dtMs > detail::kHoldValueMask ? detail::kHoldValueMask : dtMs;
            if (nextUtil < (th.downUtil >> 1)) {
              step = step * 2u > detail::kHoldValueMask ? detail::kHoldValueMask : step * 2u;
            }
            nextHold = nextHold + step > detail::kHoldValueMask ? detail::kHoldValueMask : nextHold + step;
            if (nextHold >= th.downHoldMs) {
              nextRec = detail::kRecE;
              nextHold = detail::kHoldCooldownBit | detail::demoteCooldownMs(cls, perfClass, inputActive);
              change = Recommendation::E;
            }
          }
        } else if (nextUtil >= th.upUtil || th.urgentPromote) {
          // Between the thresholds, keep credit earned by earlier light frames.
          nextHold = 0u;
        }
      }

      const uint64_t next = detail::pack(storeMs, nextUtil, nextHold, cls, nextRec);
      if (__atomic_compare_exchange_n(slot, &cur, next, true, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        if (launchExitedEarly) __atomic_fetch_add(&launchEarlyExits, 1ULL, __ATOMIC_RELAXED);
        if (change == Recommendation::P) __atomic_fetch_add(&upMigrations, 1ULL, __ATOMIC_RELAXED);
        else if (change == Recommendation::E) __atomic_fetch_add(&downMigrations, 1ULL, __ATOMIC_RELAXED);
        else if (skippedSaturated) __atomic_fetch_add(&primeSaturatedSkips, 1ULL, __ATOMIC_RELAXED);
        return rec == detail::kRecSmp && nextRec == detail::kRecE ? Recommendation::E : change;
      }
    }
    return Recommendation::None;
  }
};

}  // namespace sm8750thermal::cluster
