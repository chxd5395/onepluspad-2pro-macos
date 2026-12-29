// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests for ErhaiBtGeniIrqOps and ErhaiBtWakeGate (ASan + UBSan).
#include "ErhaiBtUartIrq.h"
#include <cassert>
#include <cstdio>

namespace {

using sm8750bt::ErhaiBtGeniIrqOps;
using sm8750bt::ErhaiBtWakeGate;

static void testGeniSIrqNarrowAndFlush()
{
  struct MockSe {
    uint32_t sIrqStatus = 0, sIrqEn = 0, rxFifoStatus = 0, seIrqEn = 0;
    uint32_t seIrqReads = 0, sIrqClearWrites = 0, sIrqEnClearWrites = 0, sIrqEnSetWrites = 0;
    uint32_t injectRxOnClear = 0;
    uint32_t rd(uint32_t reg)
    {
      if (reg == ErhaiBtGeniIrqOps::kRegSIrqStatus) return sIrqStatus;
      if (reg == ErhaiBtGeniIrqOps::kRegSIrqEn) return sIrqEn;
      if (reg == ErhaiBtGeniIrqOps::kRegRxFifoStatus) return rxFifoStatus;
      if (reg == ErhaiBtGeniIrqOps::kRegSeIrqEn) {
        ++seIrqReads;
        return seIrqEn;
      }
      return 0u;
    }
    void wr(uint32_t reg, uint32_t val)
    {
      if (reg == ErhaiBtGeniIrqOps::kRegSIrqEnClear) {
        sIrqEn &= ~val;
        ++sIrqEnClearWrites;
      } else if (reg == ErhaiBtGeniIrqOps::kRegSIrqEnSet) {
        sIrqEn |= val;
        ++sIrqEnSetWrites;
      } else if (reg == ErhaiBtGeniIrqOps::kRegSIrqClear) {
        sIrqStatus &= ~val;
        ++sIrqClearWrites;
        if (injectRxOnClear) {
          rxFifoStatus = injectRxOnClear;
          injectRxOnClear = 0;
        }
      } else if (reg == ErhaiBtGeniIrqOps::kRegSeIrqEn) {
        seIrqEn = val;
      }
    }
    bool spiLineAsserted() const { return (seIrqEn & ErhaiBtGeniIrqOps::kBitSeSIrqOut) && (sIrqStatus & sIrqEn); }
  };

  // Case 1: Polled mode leaves kSCommonIrqs enabled and stale RX_FIFO_LAST latched with empty FIFO.
  // Arming must narrow S_IRQ_EN to RX bits only, clear all stale S_IRQ_STATUS, and keep SPI line quiet.
  MockSe se;
  const uint32_t kPolledSIrqEn = 0x3eu | 0x3e00u | (1u << 24) | (1u << 25) | ErhaiBtGeniIrqOps::kBitRxIrqs;
  se.sIrqEn = kPolledSIrqEn;
  se.sIrqStatus = (1u << 27) | (1u << 4) | (1u << 10);
  se.rxFifoStatus = 0;
  uint32_t savedEn = 0;
  bool hasSaved = false;
  auto rd = [&](uint32_t r) { return se.rd(r); };
  auto wr = [&](uint32_t r, uint32_t v) { se.wr(r, v); };
  assert(ErhaiBtGeniIrqOps::arm(rd, wr, savedEn, hasSaved));
  assert(hasSaved && savedEn == kPolledSIrqEn);
  assert(se.sIrqEn == ErhaiBtGeniIrqOps::kBitRxIrqs);
  assert(se.sIrqStatus == 0u);
  assert(se.seIrqEn == ErhaiBtGeniIrqOps::kBitSeSIrqOut);
  assert(!se.spiLineAsserted());
  assert(se.sIrqEnClearWrites == 1u && se.sIrqClearWrites == 1u && se.seIrqReads == 1u);

  // Incoming RX asserts SPI line; ISR masks SE_IRQ_EN and flushes via readback before EOI.
  se.sIrqStatus = 1u << 27;
  se.rxFifoStatus = 2u;
  assert(se.spiLineAsserted());
  ErhaiBtGeniIrqOps::maskInIsr(rd, wr);
  assert(se.seIrqEn == 0u && !se.spiLineAsserted() && se.seIrqReads == 2u);

  // Disarm restores the original polled S_IRQ_EN mask.
  ErhaiBtGeniIrqOps::disarm(rd, wr, savedEn, hasSaved);
  assert(!hasSaved && se.sIrqEn == kPolledSIrqEn && se.seIrqEn == 0u);

  // Case 2: Non-empty FIFO before arm refuses to arm and leaves SE_IRQ_EN untouched.
  assert(!ErhaiBtGeniIrqOps::arm(rd, wr, savedEn, hasSaved));
  assert(!hasSaved && se.seIrqEn == 0u);

  // Case 3: Race where RX arrives right as S_IRQ_CLEAR runs -> aborts arm, restores S_IRQ_EN, never enables SE_IRQ_EN.
  se.rxFifoStatus = 0u;
  se.sIrqStatus = 1u << 26;
  se.injectRxOnClear = 1u;
  assert(!ErhaiBtGeniIrqOps::arm(rd, wr, savedEn, hasSaved));
  assert(!hasSaved && se.seIrqEn == 0u && se.sIrqEn == kPolledSIrqEn);
}

static void testTxIrqs()
{
  using namespace geni;
  uint32_t mEn = kMCommonIrqs | kMCmdDone, sEn = kSCommonIrqs | kSRxFifoLast | kSRxFifoWatermark;
  const uint32_t originalM = mEn, originalS = sEn;
  const uint32_t originalWm = 7;
  uint32_t watermark = originalWm, outputs = 0, mStatus = kMCmdDone | kMTxFifoWatermark, sStatus = kSRxFifoLast;
  uint32_t rxStatus = 0, txStatus = 16;
  auto rd = [&](uint32_t r) -> uint32_t {
    switch (r) {
    case kMIrqEn: return mEn;
    case kSIrqEn: return sEn;
    case kTxWatermark: return watermark;
    case kMIrqStatus: return mStatus;
    case kTxFifoStatus: return txStatus;
    case kRxFifoStatus: return rxStatus;
    case kSeIrqEn: return outputs;
    default: assert(false); return 0;
    }
  };
  bool room = false;
  auto wr = [&](uint32_t r, uint32_t v) {
    switch (r) {
    case kMIrqEn: mEn = v; break;
    case kSIrqEn: sEn = v; break;
    case kTxWatermark: watermark = v; break;
    case kSeIrqEn: outputs = v; break;
    case kMIrqClear: mStatus &= ~v; if (room) txStatus = 15; break;
    case kSIrqClear: sStatus &= ~v; break;
    default: assert(false);
    }
  };
  auto saved = ErhaiBtGeniIrqOps::armTx(rd, wr, false, true);
  // Only the watermark is cleared; DONE remains latched for the port owner.
  assert(mEn == kMTxFifoWatermark && watermark == 2 && mStatus == kMCmdDone);
  assert(sEn == ErhaiBtGeniIrqOps::kBitRxIrqs && sStatus == 0 && outputs == kSeIrqGeni);
  ErhaiBtGeniIrqOps::maskInIsr(rd, wr);
  assert(outputs == 0);
  ErhaiBtGeniIrqOps::disarmTx(rd, wr, saved);
  assert(mEn == originalM && sEn == originalS && watermark == originalWm && outputs == 0);

  // A full raw owner excludes secondary output; a pending DONE is never cleared when arming.
  rxStatus = 1;
  sStatus = kSRxFifoLast;
  saved = ErhaiBtGeniIrqOps::armTx(rd, wr, true, false);
  assert(mEn == kMCmdDone && mStatus == kMCmdDone && outputs == (kSeIrqGeni & ~ErhaiBtGeniIrqOps::kBitSeSIrqOut));
  assert(sEn == originalS && sStatus == kSRxFifoLast && watermark == originalWm);
  ErhaiBtGeniIrqOps::disarmTx(rd, wr, saved);
  assert(mEn == originalM && sEn == originalS && outputs == 0);

  ErhaiBtWakeGate gate;
  const uint64_t deadline = 123456;
  unsigned armed = 0, asserted = 0, blocked = 0, cleared = 0;
  unsigned capacity = 1;
  bool doneAtAssert = false, rxArmed = false;
  auto run = [&](bool done, bool space) {
    return ErhaiBtGeniIrqOps::waitTx(
        gate, done, 16, true, space, deadline, rd,
        [&](const RxStatus &rs) { return rxBytes(rs) <= capacity; },
        [&](bool finish, bool rx) {
          ++armed;
          rxArmed = rx;
          saved = ErhaiBtGeniIrqOps::armTx(rd, wr, finish, rx);
          return true;
        },
        [&](uint64_t us) {
          assert(us == deadline);
          ++asserted;
          if (doneAtAssert) mStatus |= kMCmdDone;
          return true;
        },
        [&] { ++blocked; }, [&] { ++cleared; }, [&] { ErhaiBtGeniIrqOps::disarmTx(rd, wr, saved); });
  };

  // A stale watermark clears while room appears; production FIFO readiness recheck prevents sleep.
  room = true;
  txStatus = 16;
  rxStatus = 0;
  mStatus = kMTxFifoWatermark;
  assert(!run(false, true) && armed == 1 && asserted == 0 && blocked == 0 && txStatus == 15);
  assert(mEn == originalM && sEn == originalS && watermark == originalWm && outputs == 0);

  // Existing full word with only one byte of raw capacity: arm TX only and genuinely wait.
  room = false;
  txStatus = 16;
  rxStatus = 1;
  mStatus = 0;
  assert(run(false, true) && armed == 2 && !rxArmed && asserted == 1 && blocked == 1);

  // LAST with exactly one valid byte fits; a partial final word is ready without blocking.
  rxStatus = 1 | kRxLast | (1u << kRxLastValidShift);
  assert(!run(false, true) && armed == 2 && blocked == 1);

  // DONE before arm, and DONE during assert, both avoid blocking; clear the registered wait only in the latter case.
  rxStatus = 0;
  mStatus = kMCmdDone;
  assert(!run(true, true) && armed == 2);
  mStatus = 0;
  doneAtAssert = true;
  assert(!run(true, true) && armed == 3 && rxArmed && asserted == 2 && blocked == 1 && cleared == 1);
  assert(mStatus == kMCmdDone && mEn == originalM && sEn == originalS && outputs == 0);
}

static void testWakeGateRaceFree()
{
  ErhaiBtWakeGate gate;
  int wakes = 0, arms = 0, asserts = 0, unlocks = 0, blocks = 0, locks = 0, clears = 0, disarms = 0;
  bool armOk = true, rxReady = false, kickInArm = false, kickInAssert = false, rxInAssert = false;
  auto reset = [&] {
    wakes = arms = asserts = unlocks = blocks = locks = clears = disarms = 0;
    armOk = true;
    rxReady = kickInArm = kickInAssert = rxInAssert = false;
  };
  auto run = [&](bool canSleep, uint32_t obs, bool rxPending) {
    return gate.waitIfIdle(
        canSleep, obs, rxPending,
        [&] {
          ++arms;
          if (kickInArm) gate.kick([&] { ++wakes; });
          return armOk;
        },
        [&] { return rxReady; },
        [&] {
          ++asserts;
          if (kickInAssert) gate.kick([&] { ++wakes; });
          if (rxInAssert) rxReady = true;
          return true;
        },
        [&] { ++unlocks; },
        [&] {
          assert(unlocks == locks + 1);
          ++blocks;
        },
        [&] { ++locks; }, [&] { ++clears; }, [&] { ++disarms; });
  };

  // Case 1: Normal idle sleep -> arms, asserts wait under lock, unlocks, blocks, relocks, disarms.
  reset();
  assert(run(true, gate.load(), false));
  assert(arms == 1 && asserts == 1 && unlocks == 1 && blocks == 1 && locks == 1 && clears == 0 && disarms == 1);

  // Case 2: Wake arrives after obs snapshot, before waitIfIdle -> returns false immediately without arming.
  reset();
  const uint32_t obsBeforeKick = gate.load();
  gate.kick([&] { ++wakes; });
  assert(!run(true, obsBeforeKick, false));
  assert(wakes == 1 && arms == 0 && asserts == 0 && blocks == 0 && disarms == 0);

  // Case 3: arm() returns false (unattached or RX arrived during arm) -> returns false without sleeping.
  reset();
  armOk = false;
  assert(!run(true, gate.load(), false));
  assert(arms == 1 && asserts == 0 && blocks == 0 && clears == 0 && disarms == 0);

  // Case 4: Wake arrives during arm() -> skips assert_wait and block, still disarms cleanly.
  reset();
  kickInArm = true;
  assert(!run(true, gate.load(), false));
  assert(wakes == 1 && arms == 1 && asserts == 0 && blocks == 0 && clears == 0 && disarms == 1);

  // Case 5: Lost-wakeup race window — IRQ/TX kicks right after assert_wait registers thread ->
  // must call clear_wait, never unlock/block, and disarm cleanly.
  reset();
  kickInAssert = true;
  assert(!run(true, gate.load(), false));
  assert(wakes == 1 && arms == 1 && asserts == 1 && unlocks == 0 && blocks == 0 && locks == 0 && clears == 1 && disarms == 1);

  // Case 6: RX arrives between assert_wait and recheck -> clear_wait, no block, disarm.
  reset();
  rxInAssert = true;
  assert(!run(true, gate.load(), false));
  assert(arms == 1 && asserts == 1 && blocks == 0 && clears == 1 && disarms == 1);

  // Case 7: !canSleep or rxPending returns false immediately with zero side effects.
  reset();
  assert(!run(false, gate.load(), false));
  assert(!run(true, gate.load(), true));
  assert(arms == 0 && asserts == 0 && blocks == 0 && disarms == 0);
}

}  // namespace

int main()
{
  testGeniSIrqNarrowAndFlush();
  testTxIrqs();
  testWakeGateRaceFree();
  std::puts("uart_irq: GENI S_IRQ narrowing and race-free wake gate PASS");
  return 0;
}
