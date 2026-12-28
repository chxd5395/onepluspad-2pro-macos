// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests for WifiPower.h:
//   - PCIe ASPM L1, Clock PM, LTR, and L1 PM Substates (L1.1/L1.2) enable/disable ordering & capability intersection
//   - MHI Runtime PM (M0 <-> M1 <-> M2), SN4 NoC step-down & restore, wake doorbell, timeout, and M1-while-held toggle
//   - Mobile idle wakeup policies: adaptive stats cadence, exponential background scan backoff, and STA PS inactivity
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "WifiPower.h"

using namespace sm8750wifi;

namespace {

struct CfgSpace {
  uint32_t words[0x1000 / 4] = {};
  std::vector<uint32_t> writeLog;

  uint32_t rd(uint32_t off) const { return off < 0x1000 ? words[off / 4] : 0xffffffffu; }
  void wr(uint32_t off, uint32_t v)
  {
    assert(off < 0x1000 && !(off & 3));
    words[off / 4] = v;
    writeLog.push_back(off);
  }
};

struct OrderEvent {
  char side;   // 'R' or 'E'
  uint32_t off;
  uint32_t val;
};

void testPcieAspmAndL1ss()
{
  CfgSpace rc, ep;
  std::vector<OrderEvent> ops;
  const uint32_t kRcExp = 0x70, kEpExp = 0x70;
  const uint32_t kRcL1ss = 0x150, kEpL1ss = 0x180;

  // Root port supports L1, LTR, L1SS (all 4 bits), cm_restore=32 us, tpwr=10us*5 (50 us).
  rc.words[(kRcExp + kExpLinkCap) / 4] = kExpLinkCapAspmL1 | kExpLinkCapAspmL0s;
  rc.words[(kRcExp + kExpLinkCtlSta) / 4] = kExpLinkCtlCommonClk | kExpLinkCtlAspmL0s;  // stale L0s bit to clear first
  rc.words[(kRcExp + kExpDevCap2) / 4] = kExpDevCap2Ltr;
  rc.words[kExtCapStart / 4] = (kRcL1ss << 20) | 0x0001u;  // AER -> L1SS
  rc.words[kRcL1ss / 4] = kExtCapL1ss;
  rc.words[(kRcL1ss + kL1ssCap) / 4] =
      kL1ssCapSupported | kL1ssCapPcpmL12 | kL1ssCapPcpmL11 | kL1ssCapAspmL12 | kL1ssCapAspmL11 |
      (32u << kL1ssCapCmRestoreShift) | (1u << kL1ssCapTpwrScaleShift) | (5u << kL1ssCapTpwrValShift);

  // Endpoint supports L1, Clock PM, LTR, L1SS (all except PCI-PM L1.1), cm_restore=40 us, tpwr=100us*2 (200 us).
  ep.words[(kEpExp + kExpLinkCap) / 4] = kExpLinkCapAspmL1 | kExpLinkCapClkPm;
  ep.words[(kEpExp + kExpLinkCtlSta) / 4] = kExpLinkCtlCommonClk;
  ep.words[(kEpExp + kExpDevCap2) / 4] = kExpDevCap2Ltr;
  ep.words[kExtCapStart / 4] = (kEpL1ss << 20) | 0x0001u;
  ep.words[kEpL1ss / 4] = kExtCapL1ss;
  ep.words[(kEpL1ss + kL1ssCap) / 4] =
      kL1ssCapSupported | kL1ssCapPcpmL12 | kL1ssCapAspmL12 | kL1ssCapAspmL11 |
      (40u << kL1ssCapCmRestoreShift) | (2u << kL1ssCapTpwrScaleShift) | (2u << kL1ssCapTpwrValShift);

  auto rcRd = [&](uint32_t off) { return rc.rd(off); };
  auto epRd = [&](uint32_t off) { return ep.rd(off); };
  auto rcWr = [&](uint32_t off, uint32_t v) { rc.wr(off, v); ops.push_back({'R', off, v}); };
  auto epWr = [&](uint32_t off, uint32_t v) { ep.wr(off, v); ops.push_back({'E', off, v}); };

  PcieAspmState s;
  assert(pcieAspmEnable(s, kRcExp, kEpExp, rcRd, rcWr, epRd, epWr));
  assert(s.enabled && s.aspmL1 && s.clkPm && s.ltrEnabled);
  // Common L1SS intersection excludes PCI-PM L1.1 (absent on EP).
  assert(s.commonL1ss == (kL1ssCapPcpmL12 | kL1ssCapAspmL12 | kL1ssCapAspmL11));
  assert(s.cmRestoreUs == 40u);
  assert(s.tpwrScale == 2u && s.tpwrVal == 2u);  // 200 us > 50 us

  // Verify DEVCTL2.LTR enabled on both RC and EP.
  assert((rc.rd(kRcExp + kExpDevCtl2) & kExpDevCtl2LtrEn) != 0);
  assert((ep.rd(kEpExp + kExpDevCtl2) & kExpDevCtl2LtrEn) != 0);
  // Verify L1SS_CTL2 matches max T_POWER_ON on both ends.
  const uint32_t expectCtl2 = 2u | (2u << kL1ssCtl2TpwrValShift);
  assert(rc.rd(kRcL1ss + kL1ssCtl2) == expectCtl2);
  assert(ep.rd(kEpL1ss + kL1ssCtl2) == expectCtl2);
  // Verify L1SS_CTL1 has Common_Mode_Restore_Time on RC, LTR threshold (40 + 200 + 3 = 243 * 1024 ns) on both.
  const uint32_t rcCtl1 = rc.rd(kRcL1ss + kL1ssCtl1);
  const uint32_t epCtl1 = ep.rd(kEpL1ss + kL1ssCtl1);
  assert((rcCtl1 & kL1ssCtl1EnableMask) == s.commonL1ss);
  assert((epCtl1 & kL1ssCtl1EnableMask) == s.commonL1ss);
  assert(((rcCtl1 & kL1ssCtl1CmRestoreMask) >> kL1ssCtl1CmRestoreShift) == 40u);
  assert(((rcCtl1 & kL1ssCtl1LtrScaleMask) >> kL1ssCtl1LtrScaleShift) == kL1ssCtl1LtrScale1024ns);
  assert(((rcCtl1 & kL1ssCtl1LtrValMask) >> kL1ssCtl1LtrValShift) == 243u);
  assert(((epCtl1 & kL1ssCtl1LtrValMask) >> kL1ssCtl1LtrValShift) == 243u);
  // Verify Common Clock bit preserved and L1 + Clock PM enabled.
  assert((rc.rd(kRcExp + kExpLinkCtlSta) & (kExpLinkCtlCommonClk | kExpLinkCtlAspmMask)) ==
         (kExpLinkCtlCommonClk | kExpLinkCtlAspmL1));
  assert((ep.rd(kEpExp + kExpLinkCtlSta) & (kExpLinkCtlCommonClk | kExpLinkCtlClkPm | kExpLinkCtlAspmMask)) ==
         (kExpLinkCtlCommonClk | kExpLinkCtlClkPm | kExpLinkCtlAspmL1));

  // Verify PCIe r5.0 ordering: ASPM cleared before L1SS, L1SS programmed before ASPM L1 enable, RC L1 before EP L1.
  int idxL1ssRc = -1, idxL1ssEp = -1, idxRcL1 = -1, idxEpL1 = -1;
  for (int i = 0; i < int(ops.size()); ++i) {
    if (ops[i].side == 'R' && ops[i].off == kRcL1ss + kL1ssCtl1) idxL1ssRc = i;
    if (ops[i].side == 'E' && ops[i].off == kEpL1ss + kL1ssCtl1) idxL1ssEp = i;
    if (ops[i].side == 'R' && ops[i].off == kRcExp + kExpLinkCtlSta && (ops[i].val & kExpLinkCtlAspmL1)) idxRcL1 = i;
    if (ops[i].side == 'E' && ops[i].off == kEpExp + kExpLinkCtlSta && (ops[i].val & kExpLinkCtlAspmL1)) idxEpL1 = i;
  }
  assert(idxL1ssRc >= 0 && idxL1ssEp > idxL1ssRc);
  assert(idxRcL1 > idxL1ssEp && idxEpL1 > idxRcL1);

  // Verify disable order: EP ASPM/ClkPM off BEFORE RC ASPM off, then EP L1SS off BEFORE RC L1SS off.
  ops.clear();
  pcieAspmDisable(s, rcRd, rcWr, epRd, epWr);
  assert(!s.enabled && !s.aspmL1 && !s.clkPm && !s.ltrEnabled && s.commonL1ss == 0u);
  assert(ops.size() == 4);
  assert(ops[0].side == 'E' && ops[0].off == kEpExp + kExpLinkCtlSta);
  assert(ops[1].side == 'R' && ops[1].off == kRcExp + kExpLinkCtlSta);
  assert(ops[2].side == 'E' && ops[2].off == kEpL1ss + kL1ssCtl1);
  assert(ops[3].side == 'R' && ops[3].off == kRcL1ss + kL1ssCtl1);
  assert((ep.rd(kEpExp + kExpLinkCtlSta) & (kExpLinkCtlAspmMask | kExpLinkCtlClkPm)) == 0u);
  assert((rc.rd(kRcExp + kExpLinkCtlSta) & kExpLinkCtlAspmMask) == 0u);
  assert((ep.rd(kEpL1ss + kL1ssCtl1) & kL1ssCtl1EnableMask) == 0u);
  assert((rc.rd(kRcL1ss + kL1ssCtl1) & kL1ssCtl1EnableMask) == 0u);

  // Without LTR support on EP, ASPM L1.2 MUST be masked off while L1.1 / PCI-PM L1.2 stay enabled.
  ep.words[(kEpExp + kExpDevCap2) / 4] = 0u;
  assert(pcieAspmEnable(s, kRcExp, kEpExp, rcRd, rcWr, epRd, epWr));
  assert(!s.ltrEnabled);
  assert((s.commonL1ss & kL1ssCapAspmL12) == 0u);
  assert(s.commonL1ss == (kL1ssCapPcpmL12 | kL1ssCapAspmL11));

  // If either side lacks ASPM L1 capability, pcieAspmEnable returns false without touching registers.
  ep.words[(kEpExp + kExpLinkCap) / 4] = kExpLinkCapAspmL0s;
  ops.clear();
  assert(!pcieAspmEnable(s, kRcExp, kEpExp, rcRd, rcWr, epRd, epWr));
  assert(!s.enabled && ops.empty());
}

struct FakeMhi {
  uint32_t mhiCtrl = 0;
  uint32_t mhiStatus = (kStateM0 << kMhiStateShift) | kMhiStatusReady;
  uint32_t wakeDb = 1;
  uint32_t wakeWrites = 0;
  uint32_t ctrlWrites = 0;
  unsigned pollsUntilM0 = 0;
  bool stayDead = false;
  uint32_t reglen = 0x1000;
  uint32_t wakeOff = 0x0800 + 8u * 127u;  // kMhiWakeDb = 127, chdb at 0x0800

  static uint32_t rd(void *ctx, uint32_t off)
  {
    auto *m = static_cast<FakeMhi *>(ctx);
    if (off == kMhiChdbOff) return 0x0800u;
    if (off == kMhiCtrl) return m->mhiCtrl;
    if (off == kMhiStatus) {
      if (m->stayDead) return 0xffffffffu;
      if (m->pollsUntilM0 > 0) {
        --m->pollsUntilM0;
        if (m->pollsUntilM0 == 0) m->mhiStatus = (kStateM0 << kMhiStateShift) | kMhiStatusReady;
      }
      return m->mhiStatus;
    }
    return 0u;
  }
  static void wr(void *ctx, uint32_t off, uint32_t v)
  {
    auto *m = static_cast<FakeMhi *>(ctx);
    if (off == kMhiCtrl) {
      m->mhiCtrl = v;
      ++m->ctrlWrites;
      if (((v >> kMhiStateShift) & 0xffu) == kStateM2)
        m->mhiStatus = (kStateM2 << kMhiStateShift) | kMhiStatusReady;
    } else if (off == m->wakeOff) {
      m->wakeDb = v;
      ++m->wakeWrites;
    }
  }
};

void testMhiRuntimePm()
{
  FakeMhi hw;
  const MhiIo io = {&hw, FakeMhi::rd, FakeMhi::wr};
  MhiRuntimePm pm;
  pm.reset(1000, true);
  assert(pm.state == MhiPmState::M0Active && pm.wakeAsserted && !pm.nocRestoreNeeded);
  assert(pm.nextDeadlineMs() == 1000 + kMhiIdleMs);

  bool nocIsLow = false;
  unsigned nocCalls = 0;
  auto setNoc = [&](bool low) { nocIsLow = low; ++nocCalls; return 0; };
  unsigned sleptUs = 0;
  auto udelay = [&](unsigned us) { sleptUs += us; };

  // Before 100 ms idle: wake stays asserted.
  pm.maybeIdle(io, hw.reglen, 1050, true, setNoc);
  assert(pm.state == MhiPmState::M0Active && pm.wakeAsserted && hw.wakeWrites == 0);

  // If sleep is disallowed (e.g., AWDL radio busy), wake stays asserted even past 100 ms.
  pm.maybeIdle(io, hw.reglen, 1200, false, setNoc);
  assert(pm.state == MhiPmState::M0Active && pm.wakeAsserted);

  // At >= 100 ms idle with sleep allowed: wake doorbell released (0).
  pm.maybeIdle(io, hw.reglen, 1100, true, setNoc);
  assert(pm.state == MhiPmState::M0IdleReleased && !pm.wakeAsserted && hw.wakeDb == 0u);
  assert(pm.nextDeadlineMs() == 0u);  // waiting for device M1 event

  // Device sends M1 event while wake is released -> host writes M2 and does NOT re-assert wake!
  const uint32_t wakesBeforeM1 = hw.wakeWrites;
  pm.onStateEvent(io, hw.reglen, kStateM1, 1120);
  assert(pm.state == MhiPmState::M2Sleep && !pm.wakeAsserted);
  assert(((hw.mhiCtrl >> kMhiStateShift) & 0xffu) == kStateM2);
  assert(hw.wakeWrites == wakesBeforeM1);
  assert(pm.nextDeadlineMs() == 1120 + kNocIdleMs);

  // Before 500 ms sustained M2: SN4 stays high.
  pm.maybeIdle(io, hw.reglen, 1500, true, setNoc);
  assert(!pm.nocRestoreNeeded && !nocIsLow && nocCalls == 0);

  auto reject = [](bool) { return -16; };
  auto busy = pm;
  busy.maybeIdle(io, hw.reglen, 1620, true, reject);
  assert(!busy.nocRestoreNeeded && busy.nextDeadlineMs() == 0);
  auto uncertain = pm;
  uncertain.maybeIdle(io, hw.reglen, 1620, true, [](bool) { return -60; });
  assert(uncertain.nocRestoreNeeded && uncertain.nextDeadlineMs() == 0);

  // At >= 500 ms sustained M2: SN4 steps down to low keep-alive vote.
  pm.maybeIdle(io, hw.reglen, 1620, true, setNoc);
  assert(pm.nocRestoreNeeded && nocIsLow && pm.nextDeadlineMs() == 0u);

  // Host needs BAR0/CE/DP access -> ensureAwake retries transient RPMh busy (-16) before failing closed.
  unsigned rejectCalls = 0;
  auto rejectCounted = [&](bool) { ++rejectCalls; return -16; };
  assert(!pm.ensureAwake(io, hw.reglen, 1998, rejectCounted, udelay));
  assert(rejectCalls == kNocRestoreRetries && pm.nocRestoreNeeded && !pm.wakeAsserted);
  assert(sleptUs == (kNocRestoreRetries - 1u) * kMhiWakePollUs);
  unsigned timeoutCalls = 0;
  assert(!pm.ensureAwake(io, hw.reglen, 1999, [&](bool) { ++timeoutCalls; return -60; }, udelay));
  assert(timeoutCalls == 1u && pm.nocRestoreNeeded && !pm.wakeAsserted);
  sleptUs = 0;
  unsigned busyThenOkCalls = 0;
  auto busyThenOk = [&](bool low) {
    if (++busyThenOkCalls <= 2u) return -16;
    return setNoc(low);
  };
  hw.pollsUntilM0 = 4;
  assert(pm.ensureAwake(io, hw.reglen, 2000, busyThenOk, udelay));
  assert(busyThenOkCalls == 3u && !pm.nocRestoreNeeded && !nocIsLow);
  assert(pm.state == MhiPmState::M0Active && pm.wakeAsserted && hw.wakeDb == 1u);
  assert(sleptUs == (2u + 3u) * kMhiWakePollUs);
  assert(pm.nextDeadlineMs() == 2000 + kMhiIdleMs);

  // M1 while wake is held (e.g., busy race) -> answers M2 then toggles wake 0->1 to bring chip back to M0.
  const uint32_t wakesBeforeToggle = hw.wakeWrites;
  pm.onStateEvent(io, hw.reglen, kStateM1, 2010);
  assert(pm.state == MhiPmState::M0Active && pm.wakeAsserted && hw.wakeDb == 1u);
  assert(hw.wakeWrites == wakesBeforeToggle + 2u);

  // Wake timeout path when chip stays unresponsive (0xffffffff).
  pm.maybeIdle(io, hw.reglen, 2200, true, setNoc);
  pm.onStateEvent(io, hw.reglen, kStateM1, 2210);
  assert(pm.state == MhiPmState::M2Sleep);
  hw.stayDead = true;
  assert(!pm.ensureAwake(io, hw.reglen, 2300, setNoc, udelay));
  assert(pm.state == MhiPmState::M2Sleep);
}

void testIdlePolicies()
{
  // 1. Adaptive stats cadence: 5 s active / forced / on-demand, 60 s idle.
  StatsPolicy sp;
  sp.asked(1000, 10, 20);
  assert(!sp.due(5999, 10, 20, false));
  assert(sp.due(6000, 11, 20, false));   // TX moved -> 5 s
  assert(!sp.due(6000, 10, 20, false));  // idle -> not due at 5 s
  assert(sp.nextDueMs(10, 20, false) == 1000 + kStatsIdleMs);
  assert(sp.nextDueMs(10, 21, false) == 1000 + kStatsActiveMs);
  assert(sp.due(1000 + kStatsIdleMs, 10, 20, false));
  sp.requestSoon();
  assert(sp.due(6000, 10, 20, false));   // UI demand overrides idle cadence back to 5 s
  sp.asked(6000, 10, 20);
  assert(!sp.onDemand);

  // 2. Exponential background scan backoff on strong RSSI (>= -68 dBm), capped at 960 s.
  BgScanBackoff bg;
  assert(bg.nextIntervalS(120, false, -55) == 120u);
  assert(bg.nextIntervalS(120, true, -55) == 120u);
  assert(bg.nextIntervalS(120, true, -55) == 240u);
  assert(bg.nextIntervalS(120, true, -68) == 480u);
  assert(bg.nextIntervalS(120, true, -60) == 960u);
  assert(bg.nextIntervalS(120, true, -60) == 960u);  // capped at 960 s
  // Weak RSSI (< -68 dBm) immediately drops back to base interval for fast roaming.
  assert(bg.nextIntervalS(120, true, -72) == 120u);
  assert(bg.shift == 0u);
  // Disassociation also resets backoff.
  assert(bg.nextIntervalS(120, true, -55) == 120u);
  assert(bg.nextIntervalS(120, false, 0) == 120u);
  assert(bg.shift == 0u);

  // 3. Adaptive STA PS inactivity timeout: configured (200 ms) within 2 s burst, 100 ms when quiet.
  assert(staPsInactivityMs(200, 5000, 4500) == 200u);
  assert(staPsInactivityMs(200, 5000, 3001) == 200u);
  assert(staPsInactivityMs(200, 5000, 3000) == kPsIdleDeepMs);
  assert(staPsInactivityMs(200, 5000, 0) == kPsIdleDeepMs);
  assert(staPsInactivityMs(80, 5000, 4500) == 80u);  // never increases below configured value
}

}  // namespace

int main()
{
  testPcieAspmAndL1ss();
  testMhiRuntimePm();
  testIdlePolicies();
  printf("power_host: all passed\n");
  return 0;
}
