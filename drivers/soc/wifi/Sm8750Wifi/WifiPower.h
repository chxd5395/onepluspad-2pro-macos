// SPDX-License-Identifier: BSD-2-Clause-Patent
// Sm8750Wifi mobile power management (portable, zero IOKit dependencies; host tests: tests/power_host.cpp):
//   1. PCIe ASPM L1, Clock PM, and L1 PM Substates (L1.1/L1.2) per PCIe Base Spec r5.0 §5.4.1.3, §5.5.4, §7.5.3, §7.8.3
//      and Linux drivers/pci/pcie/aspm.c + ath12k/pci.c (enabled after MHI/QMI boot, disabled EP-then-RC before suspend).
//   2. MHI Runtime PM (M0 <-> M1 <-> M2) per Qualcomm MHI spec and Linux drivers/bus/mhi/host/pm.c + ath12k/mhi.c:
//      releases device wake doorbell (ch 127) after 100 ms idle, answers M1 with M2 without re-asserting wake, steps SN4
//      NoC vote down to keep-alive after 500 ms sustained M2, and wakes back to M0 before host MMIO/doorbell writes.
//   3. Mobile idle-wakeup suppression: adaptive firmware stats refresh (5 s active / 60 s idle), exponential background
//      scan backoff on strong signal (>= -68 dBm, capped at 960 s), and adaptive STA PS inactivity (100 ms idle / 200 ms burst).
#pragma once
#include <stdint.h>
#include "WifiHw.h"
#include "WifiMhi.h"

namespace sm8750wifi {

// ------------------------------------------------------------------------------- 1. PCIe ASPM L1, Clock PM & L1SS
struct PcieAspmState {
  uint32_t rcExpCap = 0, epExpCap = 0;
  uint32_t rcL1ssCap = 0, epL1ssCap = 0;
  uint32_t rcLinkCap = 0, epLinkCap = 0;
  uint32_t rcL1ssCapReg = 0, epL1ssCapReg = 0;
  uint32_t commonL1ss = 0;       // bits 3:0 enabled in L1SS_CTL1 (PCI-PM/ASPM L1.1/L1.2)
  uint32_t cmRestoreUs = 0;      // max Common_Mode_Restore_Time programmed on RC
  uint32_t tpwrScale = 0, tpwrVal = 0;
  bool aspmL1 = false;
  bool clkPm = false;
  bool ltrEnabled = false;
  bool enabled = false;
};

namespace pwrdetail {

template <class Read>
inline uint32_t findExtCap(Read rd, uint16_t capId)
{
  uint32_t at = kExtCapStart;
  for (unsigned guard = 0; at >= kExtCapStart && at + 0x10 <= 0x1000 && !(at & 3) && guard < 48; ++guard) {
    const uint32_t h = rd(at);
    if (!h || h == 0xffffffffu) return 0;
    if ((h & 0xffffu) == capId) return at;
    at = (h >> 20) & 0xffcu;
  }
  return 0;
}

// PCIe Base Spec r5.0 §7.8.3.2 Table 7-115: T_POWER_ON scale encoding (0=2us, 1=10us, 2=100us).
inline uint32_t tpwrMicros(uint32_t scale, uint32_t val)
{
  const uint32_t mult = scale == 0 ? 2u : scale == 1 ? 10u : 100u;
  return val * mult;
}

}  // namespace pwrdetail

// Enable Clock PM, L1 PM Substates (L1.1/L1.2), and ASPM L1 on the PCIe0 root port + WCN7860 endpoint.
// Must run after MHI/QMI boot completes (ath12k_pci_aspm_restore). Follows PCIe r5.0 §5.5.4 / §5.4.1.3 ordering:
//   1. Program L1SS_CTL2 (T_POWER_ON) on both ends and L1SS_CTL1 (Common_Mode_Restore_Time + enables) while ASPM L1 is off.
//   2. Enable Clock PM on the endpoint if supported.
//   3. Enable ASPM L1 upstream (root port) first, then downstream (endpoint).
template <class RcRead, class RcWrite, class EpRead, class EpWrite>
inline bool pcieAspmEnable(PcieAspmState &s, uint32_t rcExpCap, uint32_t epExpCap,
                           RcRead rcRd, RcWrite rcWr, EpRead epRd, EpWrite epWr)
{
  s = PcieAspmState{};
  s.rcExpCap = rcExpCap;
  s.epExpCap = epExpCap;
  if (!rcExpCap || !epExpCap) return false;

  s.rcLinkCap = rcRd(rcExpCap + kExpLinkCap);
  s.epLinkCap = epRd(epExpCap + kExpLinkCap);
  if (s.rcLinkCap == 0xffffffffu || s.epLinkCap == 0xffffffffu) return false;

  const bool bothL1 = ((s.rcLinkCap & kExpLinkCapAspmL1) != 0) && ((s.epLinkCap & kExpLinkCapAspmL1) != 0);
  if (!bothL1) return false;

  // Ensure ASPM is disabled on both ends before programming L1SS (PCIe r5.0 §5.5.4).
  const uint32_t rcCtl0 = rcRd(rcExpCap + kExpLinkCtlSta) & 0xffffu;
  const uint32_t epCtl0 = epRd(epExpCap + kExpLinkCtlSta) & 0xffffu;
  if (epCtl0 & kExpLinkCtlAspmMask) epWr(epExpCap + kExpLinkCtlSta, epCtl0 & ~kExpLinkCtlAspmMask);
  if (rcCtl0 & kExpLinkCtlAspmMask) rcWr(rcExpCap + kExpLinkCtlSta, rcCtl0 & ~kExpLinkCtlAspmMask);

  // Discover and configure L1 PM Substates (Ext Cap 0x001e) if both ends support it.
  s.rcL1ssCap = pwrdetail::findExtCap(rcRd, kExtCapL1ss);
  s.epL1ssCap = pwrdetail::findExtCap(epRd, kExtCapL1ss);
  if (s.rcL1ssCap && s.epL1ssCap) {
    s.rcL1ssCapReg = rcRd(s.rcL1ssCap + kL1ssCap);
    s.epL1ssCapReg = epRd(s.epL1ssCap + kL1ssCap);
    const bool sup = (s.rcL1ssCapReg & kL1ssCapSupported) && (s.epL1ssCapReg & kL1ssCapSupported);
    uint32_t common = sup ? (s.rcL1ssCapReg & s.epL1ssCapReg & kL1ssCtl1EnableMask) : 0u;
    if (common) {
      const uint32_t rcCm = (s.rcL1ssCapReg & kL1ssCapCmRestoreMask) >> kL1ssCapCmRestoreShift;
      const uint32_t epCm = (s.epL1ssCapReg & kL1ssCapCmRestoreMask) >> kL1ssCapCmRestoreShift;
      s.cmRestoreUs = rcCm >= epCm ? rcCm : epCm;

      const uint32_t rcScale = (s.rcL1ssCapReg & kL1ssCapTpwrScaleMask) >> kL1ssCapTpwrScaleShift;
      const uint32_t rcVal = (s.rcL1ssCapReg & kL1ssCapTpwrValMask) >> kL1ssCapTpwrValShift;
      const uint32_t epScale = (s.epL1ssCapReg & kL1ssCapTpwrScaleMask) >> kL1ssCapTpwrScaleShift;
      const uint32_t epVal = (s.epL1ssCapReg & kL1ssCapTpwrValMask) >> kL1ssCapTpwrValShift;
      const uint32_t rcTpwrUs = pwrdetail::tpwrMicros(rcScale, rcVal);
      const uint32_t epTpwrUs = pwrdetail::tpwrMicros(epScale, epVal);
      uint32_t tpwrUs = rcTpwrUs;
      if (rcTpwrUs >= epTpwrUs) {
        s.tpwrScale = rcScale;
        s.tpwrVal = rcVal;
      } else {
        s.tpwrScale = epScale;
        s.tpwrVal = epVal;
        tpwrUs = epTpwrUs;
      }

      // PCIe Base Spec r5.0 §5.5.4: ASPM L1.2 requires LTR enabled on both ends plus a valid LTR_L1.2_THRESHOLD.
      uint32_t ltrField = 0;
      if (common & kL1ssCapAspmL12) {
        const uint32_t rcDevCap2 = rcRd(rcExpCap + kExpDevCap2);
        const uint32_t epDevCap2 = epRd(epExpCap + kExpDevCap2);
        const bool bothLtr = rcDevCap2 != 0xffffffffu && epDevCap2 != 0xffffffffu &&
                             ((rcDevCap2 & kExpDevCap2Ltr) != 0) && ((epDevCap2 & kExpDevCap2Ltr) != 0);
        if (bothLtr) {
          rcWr(rcExpCap + kExpDevCtl2, (rcRd(rcExpCap + kExpDevCtl2) & 0xffffu) | kExpDevCtl2LtrEn);
          epWr(epExpCap + kExpDevCtl2, (epRd(epExpCap + kExpDevCtl2) & 0xffffu) | kExpDevCtl2LtrEn);
          s.ltrEnabled = true;
          uint32_t thr = s.cmRestoreUs + tpwrUs + 3u;
          if (thr < 160u) thr = 160u;
          if (thr > 1023u) thr = 1023u;
          ltrField = (kL1ssCtl1LtrScale1024ns << kL1ssCtl1LtrScaleShift) | (thr << kL1ssCtl1LtrValShift);
        } else {
          common &= ~kL1ssCapAspmL12;
        }
      }

      if (common) {
        const uint32_t ctl2Val = (s.tpwrScale & kL1ssCtl2TpwrScaleMask) | ((s.tpwrVal << kL1ssCtl2TpwrValShift) & kL1ssCtl2TpwrValMask);
        rcWr(s.rcL1ssCap + kL1ssCtl2, ctl2Val);
        epWr(s.epL1ssCap + kL1ssCtl2, ctl2Val);

        const uint32_t clearMask = kL1ssCtl1EnableMask | kL1ssCtl1CmRestoreMask | kL1ssCtl1LtrValMask | kL1ssCtl1LtrScaleMask;
        const uint32_t rcCtl1 = (rcRd(s.rcL1ssCap + kL1ssCtl1) & ~clearMask) |
                                ((s.cmRestoreUs << kL1ssCtl1CmRestoreShift) & kL1ssCtl1CmRestoreMask) | ltrField | common;
        const uint32_t epCtl1 = (epRd(s.epL1ssCap + kL1ssCtl1) & ~(kL1ssCtl1EnableMask | kL1ssCtl1LtrValMask | kL1ssCtl1LtrScaleMask)) |
                                ltrField | common;
        rcWr(s.rcL1ssCap + kL1ssCtl1, rcCtl1);
        epWr(s.epL1ssCap + kL1ssCtl1, epCtl1);
        s.commonL1ss = common;
      }
    }
  }

  // Enable Clock Power Management (CLKREQ#) on the endpoint when supported.
  uint32_t epCtl = (epRd(epExpCap + kExpLinkCtlSta) & 0xffffu) & ~kExpLinkCtlAspmMask;
  if (s.epLinkCap & kExpLinkCapClkPm) {
    epCtl |= kExpLinkCtlClkPm;
    s.clkPm = true;
  }

  // Enable ASPM L1: upstream (root port) first, then downstream (endpoint) per PCIe r5.0 §5.4.1.3.
  const uint32_t rcCtl = ((rcRd(rcExpCap + kExpLinkCtlSta) & 0xffffu) & ~kExpLinkCtlAspmMask) | kExpLinkCtlAspmL1;
  rcWr(rcExpCap + kExpLinkCtlSta, rcCtl);
  epWr(epExpCap + kExpLinkCtlSta, epCtl | kExpLinkCtlAspmL1);

  s.aspmL1 = true;
  s.enabled = true;
  return true;
}

// Disable ASPM L1, Clock PM, and L1SS in reverse order (downstream EP first, then upstream RC) before link teardown/suspend.
template <class RcRead, class RcWrite, class EpRead, class EpWrite>
inline void pcieAspmDisable(PcieAspmState &s, RcRead rcRd, RcWrite rcWr, EpRead epRd, EpWrite epWr)
{
  if (!s.enabled) return;
  if (s.epExpCap) {
    const uint32_t epCtl = epRd(s.epExpCap + kExpLinkCtlSta);
    if (epCtl != 0xffffffffu)
      epWr(s.epExpCap + kExpLinkCtlSta, (epCtl & 0xffffu) & ~(kExpLinkCtlAspmMask | kExpLinkCtlClkPm));
  }
  if (s.rcExpCap) {
    const uint32_t rcCtl = rcRd(s.rcExpCap + kExpLinkCtlSta);
    if (rcCtl != 0xffffffffu)
      rcWr(s.rcExpCap + kExpLinkCtlSta, (rcCtl & 0xffffu) & ~kExpLinkCtlAspmMask);
  }
  if (s.epL1ssCap && s.commonL1ss) {
    const uint32_t epCtl1 = epRd(s.epL1ssCap + kL1ssCtl1);
    if (epCtl1 != 0xffffffffu) epWr(s.epL1ssCap + kL1ssCtl1, epCtl1 & ~kL1ssCtl1EnableMask);
  }
  if (s.rcL1ssCap && s.commonL1ss) {
    const uint32_t rcCtl1 = rcRd(s.rcL1ssCap + kL1ssCtl1);
    if (rcCtl1 != 0xffffffffu) rcWr(s.rcL1ssCap + kL1ssCtl1, rcCtl1 & ~kL1ssCtl1EnableMask);
  }
  s.enabled = false;
  s.aspmL1 = false;
  s.clkPm = false;
  s.ltrEnabled = false;
  s.commonL1ss = 0;
}

// ------------------------------------------------------------------------------- 2. MHI Runtime PM (M0 <-> M1 <-> M2)
// Linux ath12k/mhi.c + drivers/bus/mhi/host/pm.c: WCN7850/7860 autosuspend delay is 100 ms;
// SN4 NoC vote steps down after 500 ms sustained M2 to avoid RPMh churn on brief gaps.
constexpr uint32_t kMhiIdleMs = 100;
constexpr uint32_t kNocIdleMs = 500;
constexpr uint32_t kMhiWakePollUs = 50;
constexpr uint32_t kMhiWakeTimeoutMs = 50;
constexpr unsigned kNocRestoreRetries = 5;

enum class MhiPmState : uint8_t { M0Active = 0, M0IdleReleased, M2Sleep };

struct MhiRuntimePm {
  MhiPmState state = MhiPmState::M0Active;
  bool wakeAsserted = true;
  bool nocRestoreNeeded = false;
  uint64_t lastActivityMs = 0;
  uint64_t m2SinceMs = 0;

  void reset(uint64_t nowMs, bool wakeHeld = true)
  {
    state = wakeHeld ? MhiPmState::M0Active : MhiPmState::M0IdleReleased;
    wakeAsserted = wakeHeld;
    nocRestoreNeeded = false;
    lastActivityMs = nowMs;
    m2SinceMs = 0;
  }

  void noteActivity(uint64_t nowMs) { lastActivityMs = nowMs; }

  // Earliest future power-management deadline (0 when none is pending).
  uint64_t nextDeadlineMs() const
  {
    if (state == MhiPmState::M0Active && wakeAsserted) return lastActivityMs + kMhiIdleMs;
    if (state == MhiPmState::M2Sleep && !nocRestoreNeeded && m2SinceMs) return m2SinceMs + kNocIdleMs;
    return 0;
  }

  // Ensure the device is awake in M0 and SN4 NoC is at full bandwidth before any BAR0/CE/DP register access.
  template <class SetNoc, class DelayUs>
  bool ensureAwake(const MhiIo &io, uint32_t reglen, uint64_t nowMs, SetNoc setNoc, DelayUs udelay)
  {
    lastActivityMs = nowMs;
    if (nocRestoreNeeded) {
      // Retry transient RPMh TCS busy (-16) before failing closed so concurrent display/GPU/UFS
      // votes do not spuriously kill the radio or permanently disable runtime PM.
      int rc = -16;
      for (unsigned attempt = 0; attempt < kNocRestoreRetries; ++attempt) {
        rc = setNoc(false);
        if (rc != -16) break;
        if (attempt + 1u < kNocRestoreRetries) udelay(kMhiWakePollUs);
      }
      if (rc != 0) return false;   // no BAR access until peak SN4 is restored
      nocRestoreNeeded = false;
    }
    if (wakeAsserted && state == MhiPmState::M0Active) return true;
    const bool wasM2 = (state == MhiPmState::M2Sleep);
    if (!wakeAsserted) {
      if (!mhiDevWake(io, reglen, true)) return false;
      wakeAsserted = true;
    }
    if (!wasM2) {
      state = MhiPmState::M0Active;
      return true;
    }
    const unsigned maxPolls = (kMhiWakeTimeoutMs * 1000u) / kMhiWakePollUs;
    for (unsigned i = 0; i < maxPolls; ++i) {
      const uint32_t st = io.read(io.ctx, kMhiStatus);
      if (st != 0xffffffffu && ((st >> kMhiStateShift) & 0xffu) == kStateM0) {
        state = MhiPmState::M0Active;
        m2SinceMs = 0;
        return true;
      }
      udelay(kMhiWakePollUs);
    }
    return false;
  }

  // Called when the chip reports an MHI state-change event (kStateM1 or kStateM0) on the primary event ring.
  // When wake is released (M0IdleReleased), answers M1 with M2 and stays asleep; when wake is held, toggles wake back to M0.
  void onStateEvent(const MhiIo &io, uint32_t reglen, uint32_t mhiState, uint64_t nowMs)
  {
    if (mhiState == kStateM1) {
      mhiSetState(io, kStateM2);
      if (!wakeAsserted) {
        state = MhiPmState::M2Sleep;
        m2SinceMs = nowMs ? nowMs : 1u;
      } else {
        mhiDevWake(io, reglen, false);
        mhiDevWake(io, reglen, true);
        state = MhiPmState::M0Active;
      }
    } else if (mhiState == kStateM0) {
      if (state == MhiPmState::M2Sleep) {
        state = wakeAsserted ? MhiPmState::M0Active : MhiPmState::M0IdleReleased;
        m2SinceMs = 0;
      }
    }
  }

  // Called right before the ladder thread sleeps when no rings or state machines have pending work.
  template <class SetNoc>
  void maybeIdle(const MhiIo &io, uint32_t reglen, uint64_t nowMs, bool allowSleep, SetNoc setNoc)
  {
    if (!allowSleep) return;
    if (state == MhiPmState::M0Active && wakeAsserted && nowMs >= lastActivityMs + kMhiIdleMs) {
      if (mhiDevWake(io, reglen, false)) {
        wakeAsserted = false;
        state = MhiPmState::M0IdleReleased;
      }
    } else if (state == MhiPmState::M2Sleep && !nocRestoreNeeded && m2SinceMs && nowMs >= m2SinceMs + kNocIdleMs) {
      const int rc = setNoc(true);
      // rpmhSend can time out after triggering SN4. Restore even if the
      // completion was lost, unlike a busy request which was never sent.
      nocRestoreNeeded = rc == 0 || rc == -60;
      m2SinceMs = 0;   // one attempt per M2 entry, even when RPMh is busy
    }
  }
};

// ------------------------------------------------------------------------------- 3. Mobile Idle-Wakeup Policies
// Firmware stats refresh: 5 s while traffic is flowing or logging/UI requested; 60 s passive idle check
// (link loss is still signalled immediately by firmware WMI_ROAM_EVENTID kWmiRoamReasonBeaconMiss).
constexpr uint64_t kStatsActiveMs = 5000;
constexpr uint64_t kStatsIdleMs = 60000;

struct StatsPolicy {
  uint64_t lastAskMs = 0;
  uint32_t lastTxFrames = 0, lastRxFrames = 0;
  bool onDemand = false;

  void reset()
  {
    lastAskMs = 0;
    lastTxFrames = lastRxFrames = 0;
    onDemand = false;
  }

  void requestSoon() { onDemand = true; }

  uint64_t nextDueMs(uint32_t txFrames, uint32_t rxFrames, bool forceActive) const
  {
    if (!lastAskMs) return 1;
    const bool active = forceActive || onDemand || txFrames != lastTxFrames || rxFrames != lastRxFrames;
    return lastAskMs + (active ? kStatsActiveMs : kStatsIdleMs);
  }

  bool due(uint64_t nowMs, uint32_t txFrames, uint32_t rxFrames, bool forceActive) const
  {
    return !lastAskMs || nowMs >= nextDueMs(txFrames, rxFrames, forceActive);
  }

  void asked(uint64_t nowMs, uint32_t txFrames, uint32_t rxFrames)
  {
    lastAskMs = nowMs ? nowMs : 1u;
    lastTxFrames = txFrames;
    lastRxFrames = rxFrames;
    onDemand = false;
  }
};

// Mobile exponential background scan backoff (Android WifiConnectivityManager pattern):
// on strong signal (>= -68 dBm, above the -70 dBm weak-signal threshold), back off up to 960 s (16 min);
// reset immediately when signal degrades, when idle/unassociated, or on explicit scan request.
constexpr int32_t kBgScanGoodRssiDbm = -68;
constexpr uint32_t kBgScanMaxS = 960;

struct BgScanBackoff {
  uint8_t shift = 0;

  void reset() { shift = 0; }

  uint32_t nextIntervalS(uint32_t baseS, bool associated, int32_t rssiDbm)
  {
    if (!baseS) return 0;
    if (!associated || (rssiDbm && rssiDbm < kBgScanGoodRssiDbm)) {
      shift = 0;
      return baseS;
    }
    uint32_t interval = baseS << shift;
    if (interval > kBgScanMaxS) interval = kBgScanMaxS;
    if (shift < 3) ++shift;
    return interval;
  }
};

// Mobile adaptive STA PS inactivity timeout: 100 ms when quiet (deep idle), 200 ms under active traffic.
// Keeps STA PS enabled during AWDL standby (vdev exists but no peer heard and no sync beacons transmitting).
constexpr uint32_t kPsIdleDeepMs = 100;
constexpr uint32_t kPsBurstWindowMs = 2000;

inline uint32_t staPsInactivityMs(uint32_t configuredMs, uint64_t nowMs, uint64_t lastTrafficMs)
{
  if (configuredMs <= kPsIdleDeepMs) return configuredMs;
  if (lastTrafficMs && nowMs < lastTrafficMs + kPsBurstWindowMs) return configuredMs;
  return kPsIdleDeepMs;
}

}  // namespace sm8750wifi
