// SPDX-License-Identifier: BSD-2-Clause-Patent
// Portable helpers for Sm8750Bluetooth's QUP2 SE6 GIC SPI 461 (INTID 493) RX interrupt wakeup
// (Linux sm8750.dtsi serial@898000, include/linux/soc/qcom/geni-se.h, drivers/tty/serial/qcom_geni_serial.c).
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "../../common/geni/GeniSerial.h"
#ifdef KERNEL
#include <kern/clock.h>
#include "BtBringup.h"
#include <IOKit/IOLocks.h>
#include <IOKit/IOService.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include "BtHw.h"
#include "GeniUart.h"
extern "C" IOReturn armcpu_spi_attach(uint32_t, bool, void (*)(void *), void *, uint32_t *, uint64_t *);
#endif

namespace sm8750bt {

// Race-free wait generation gate (same assert_wait + generation recheck pattern as KeyboardUart.cpp).
struct ErhaiBtWakeGate {
  volatile uint32_t gen = 0;

  uint32_t load() const { return __atomic_load_n(&gen, __ATOMIC_SEQ_CST); }

  template <class WakeFn>
  void kick(WakeFn wake)
  {
    __atomic_add_fetch(&gen, 1u, __ATOMIC_SEQ_CST);
    wake();
  }

  template <class ArmFn, class ReadyFn, class AssertFn, class UnlockFn, class BlockFn, class LockFn, class ClearFn, class DisarmFn>
  bool waitIfIdle(bool canSleep, uint32_t obs, bool rxPending, ArmFn arm, ReadyFn ready, AssertFn assertWait,
                  UnlockFn unlock, BlockFn block, LockFn lock, ClearFn clearWait, DisarmFn disarm)
  {
    if (!canSleep || rxPending || load() != obs) return false;
    if (!arm()) return false;
    bool slept = false;
    if (load() == obs && !ready() && assertWait()) {
      if (load() == obs && !ready()) {
        unlock();
        block();
        lock();
        slept = true;
      } else {
        clearWait();
      }
    }
    disarm();
    return slept;
  }
};

// SM8750 GENI UART S_IRQ_EN narrowing and W1C clearing (Linux include/linux/soc/qcom/geni-se.h, qcom_geni_serial.c).
struct ErhaiBtGeniIrqOps {
  static constexpr uint32_t kRegSIrqStatus = 0x640u, kRegSIrqEn = 0x644u, kRegSIrqClear = 0x648u,
                            kRegSIrqEnSet = 0x64cu, kRegSIrqEnClear = 0x650u,
                            kRegRxFifoStatus = 0x804u, kRegSeIrqEn = 0xe1cu;
  static constexpr uint32_t kBitRxIrqs = (1u << 26) | (1u << 27);
  static constexpr uint32_t kBitRxWords = (1u << 25) - 1u;
  static constexpr uint32_t kBitSeSIrqOut = 1u << 3;

  template <class Rd, class Wr>
  static void maskInIsr(Rd rd, Wr wr)
  {
    wr(kRegSeIrqEn, 0u);
    (void)rd(kRegSeIrqEn);
  }

  template <class Rd, class Wr>
  static void disarm(Rd rd, Wr wr, uint32_t &savedEn, bool &hasSaved)
  {
    maskInIsr(rd, wr);
    if (!hasSaved) return;
    const uint32_t cur = rd(kRegSIrqEn);
    if (const uint32_t d = cur & ~savedEn) wr(kRegSIrqEnClear, d);
    if (const uint32_t a = savedEn & ~cur) wr(kRegSIrqEnSet, a);
    hasSaved = false;
  }

  struct TxState {
    uint32_t mEn, sEn, watermark;
    bool done, rx;
  };

  template <class Rd, class Wr>
  static TxState armTx(Rd rd, Wr wr, bool done, bool rx)
  {
    using namespace geni;
    const TxState saved{rd(kMIrqEn), rd(kSIrqEn), rd(kTxWatermark), done, rx};
    if (!done) {
      // qcom_geni_serial.c DEF_TX_WM and handle_tx_fifo: level-triggered, latched watermark.
      wr(kTxWatermark, 2u);
      wr(kMIrqClear, kMTxFifoWatermark);
    }
    wr(kMIrqEn, done ? kMCmdDone : kMTxFifoWatermark);
    if (rx) {
      wr(kSIrqEn, kBitRxIrqs);
      if (!(rd(kRxFifoStatus) & kBitRxWords)) wr(kSIrqClear, kBitRxIrqs);
    }
    wr(kSeIrqEn, rx ? kSeIrqGeni : kSeIrqGeni & ~kBitSeSIrqOut);
    (void)rd(kSeIrqEn);
    return saved;
  }

  template <class Rd, class Wr>
  static void disarmTx(Rd rd, Wr wr, const TxState &saved)
  {
    using namespace geni;
    maskInIsr(rd, wr);
    wr(kMIrqEn, saved.mEn);
    if (saved.rx) wr(kSIrqEn, saved.sEn);
    if (!saved.done) wr(kTxWatermark, saved.watermark);
  }

  template <class Rd, class Fits, class Arm, class Assert, class Block, class Clear, class Disarm>
  static bool waitTx(ErhaiBtWakeGate &wake, bool done, uint32_t depth, bool rxOn, bool rxSpace,
                     uint64_t deadlineUs, Rd rd, Fits fits, Arm arm, Assert assertWait, Block block,
                     Clear clear, Disarm disarm)
  {
    using namespace geni;
    const uint32_t obs = wake.load();
    auto ready = [&] {
      if (done ? (rd(kMIrqStatus) & kMCmdDone) != 0 : (rd(kTxFifoStatus) & kTxWordsMask) < depth) return true;
      if (!rxOn) return false;
      const RxStatus rs = decodeRxStatus(rd(kRxFifoStatus));
      return rs.words && fits(rs);
    };
    // An already backpressured RX FIFO must not wake every TX wait.
    const bool rx = rxOn && rxSpace && !(rd(kRxFifoStatus) & kRxWordsMask);
    return wake.waitIfIdle(true, obs, ready(), [&] { return arm(done, rx); }, ready,
                           [&] { return assertWait(deadlineUs); }, [] {}, block, [] {}, clear, disarm);
  }

  template <class Rd, class Wr>
  static bool arm(Rd rd, Wr wr, uint32_t &savedEn, bool &hasSaved)
  {
    if ((rd(kRegRxFifoStatus) & kBitRxWords) != 0u) return false;
    const uint32_t curEn = rd(kRegSIrqEn);
    if (!hasSaved) {
      savedEn = curEn;
      hasSaved = true;
    }
    if (const uint32_t d = curEn & ~kBitRxIrqs) wr(kRegSIrqEnClear, d);
    if (const uint32_t a = kBitRxIrqs & ~curEn) wr(kRegSIrqEnSet, a);
    if (const uint32_t st = rd(kRegSIrqStatus)) wr(kRegSIrqClear, st);
    if ((rd(kRegRxFifoStatus) & kBitRxWords) != 0u) {
      disarm(rd, wr, savedEn, hasSaved);
      return false;
    }
    wr(kRegSeIrqEn, kBitSeSIrqOut);
    (void)rd(kRegSeIrqEn);
    return true;
  }
};

#ifdef KERNEL
static_assert(ErhaiBtGeniIrqOps::kRegSIrqStatus == kSIrqStatus &&
              ErhaiBtGeniIrqOps::kRegSIrqEn == kSIrqEn &&
              ErhaiBtGeniIrqOps::kRegSIrqClear == kSIrqClear &&
              ErhaiBtGeniIrqOps::kRegRxFifoStatus == kRxFifoStatus &&
              ErhaiBtGeniIrqOps::kRegSeIrqEn == kSeIrqEn &&
              ErhaiBtGeniIrqOps::kBitRxIrqs == (kSRxFifoWatermark | kSRxFifoLast),
              "GENI IRQ register mismatch");

struct ErhaiBtUartIrq {
  IOSimpleLock *lock = nullptr;
  IOLock *wakeLock = nullptr;
  void *wakeEvent = nullptr;
  uintptr_t seVa = 0;
  bool attached = false, hasSavedSIrqEn = false, hasSavedTx = false;
  uint32_t savedSIrqEn = 0;
  ErhaiBtGeniIrqOps::TxState savedTx{};
  uint64_t irqCount = 0;
  ErhaiBtWakeGate wake;

  static uint32_t mmioRd(uintptr_t a)
  {
    uint32_t v;
    __asm__ volatile("ldr %w0, [%1]" : "=r"(v) : "r"(a) : "memory");
    return v;
  }
  static void mmioWr(uintptr_t a, uint32_t v)
  {
    __asm__ volatile("str %w0, [%1]\n dsb sy" : : "r"(v), "r"(a) : "memory");
  }

  bool init(IOLock *wl, void *we)
  {
    wakeLock = wl;
    wakeEvent = we;
    return (lock = IOSimpleLockAlloc()) != nullptr;
  }

  void destroy()
  {
    mask(true);
    if (lock) {
      IOSimpleLockFree(lock);
      lock = nullptr;
    }
  }

  void kick()
  {
    wake.kick([&] {
      if (wakeEvent) thread_wakeup_prim(static_cast<event_t>(wakeEvent), FALSE, THREAD_AWAKENED);
    });
  }

  static void onIrq(void *ctx)
  {
    auto *s = static_cast<ErhaiBtUartIrq *>(ctx);
    IOSimpleLockLock(s->lock);
    if (s->seVa) {
      ErhaiBtGeniIrqOps::maskInIsr([&](uint32_t r) { return mmioRd(s->seVa + r); },
                                   [&](uint32_t r, uint32_t v) { mmioWr(s->seVa + r, v); });
    }
    IOSimpleLockUnlock(s->lock);
    __atomic_add_fetch(&s->irqCount, 1u, __ATOMIC_RELAXED);
    s->kick();
  }

  void mask(bool clearVa)
  {
    if (!lock) return;
    const IOInterruptState s = IOSimpleLockLockDisableInterrupt(lock);
    if (seVa) {
      auto rd = [&](uint32_t r) { return mmioRd(seVa + r); };
      auto wr = [&](uint32_t r, uint32_t v) { mmioWr(seVa + r, v); };
      if (hasSavedTx) {
        ErhaiBtGeniIrqOps::disarmTx(rd, wr, savedTx);
        hasSavedTx = false;
      } else {
        ErhaiBtGeniIrqOps::disarm(rd, wr, savedSIrqEn, hasSavedSIrqEn);
      }
    }
    if (clearVa) {
      seVa = 0;
      hasSavedSIrqEn = false;
      hasSavedTx = false;
    }
    IOSimpleLockUnlockEnableInterrupt(lock, s);
  }

  IOReturn bindAndAttach(uintptr_t va, uint32_t &rb)
  {
    if (!lock) return kIOReturnNotReady;
    const IOInterruptState s = IOSimpleLockLockDisableInterrupt(lock);
    seVa = va;
    hasSavedSIrqEn = false;
    hasSavedTx = false;
    IOSimpleLockUnlockEnableInterrupt(lock, s);
    if (attached) return kIOReturnSuccess;
    uint64_t router = 0;
    const IOReturn rc = armcpu_spi_attach(kSpiUart14 + 32u, false, onIrq, this, &rb, &router);
    attached = rc == kIOReturnSuccess;
    return rc;
  }

  bool sleepIfIdle(bool canSleep, uint32_t obs, bool rxPending)
  {
    return wake.waitIfIdle(
        canSleep, obs, rxPending,
        [&]() -> bool {
          if (!lock || !attached) return false;
          const IOInterruptState s = IOSimpleLockLockDisableInterrupt(lock);
          const bool ok = seVa != 0 &&
                          ErhaiBtGeniIrqOps::arm([&](uint32_t r) { return mmioRd(seVa + r); },
                                                 [&](uint32_t r, uint32_t v) { mmioWr(seVa + r, v); },
                                                 savedSIrqEn, hasSavedSIrqEn);
          IOSimpleLockUnlockEnableInterrupt(lock, s);
          return ok;
        },
        [&] { return seVa && (mmioRd(seVa + kRxFifoStatus) & kRxWordsMask); },
        [&] { return assert_wait(static_cast<event_t>(wakeEvent), THREAD_UNINT) == THREAD_WAITING; },
        [&] { IOLockUnlock(wakeLock); },
        [&] { thread_block(THREAD_CONTINUE_NULL); },
        [&] { IOLockLock(wakeLock); },
        [&] { clear_wait(current_thread(), THREAD_AWAKENED); },
        [&] { mask(false); });
  }

  void waitTx(Port &p, bool done, uint64_t deadlineUs)
  {
    // Unlike idle sleep, retain fLock so suspend cannot truncate an in-flight H4 frame.
    ErhaiBtGeniIrqOps::waitTx(
        wake, done, p.txDepth, p.rxOn, !p.raw || p.rawHave < p.rawCap, deadlineUs,
        [&](uint32_t r) { return detail::seRd(p, r); },
        [&](const RxStatus &rs) { return portRxFits(p, rs); },
        [&](bool finish, bool rx) {
          if (!lock || !attached) return false;
          const IOInterruptState s = IOSimpleLockLockDisableInterrupt(lock);
          const bool ok = seVa != 0;
          if (ok) {
            savedTx = ErhaiBtGeniIrqOps::armTx([&](uint32_t r) { return mmioRd(seVa + r); },
                                               [&](uint32_t r, uint32_t v) { mmioWr(seVa + r, v); }, finish, rx);
            hasSavedTx = true;
          }
          IOSimpleLockUnlockEnableInterrupt(lock, s);
          return ok;
        },
        [&](uint64_t us) {
          uint64_t deadline = 0;
          nanoseconds_to_absolutetime(us * 1000, &deadline);
          return assert_wait_deadline(static_cast<event_t>(wakeEvent), THREAD_UNINT, deadline) == THREAD_WAITING;
        },
        [&] { thread_block(THREAD_CONTINUE_NULL); },
        [&] { clear_wait(current_thread(), THREAD_AWAKENED); },
        [&] { mask(false); });
  }

  void publish(IOService *svc) const
  {
    svc->setProperty("sm8750-bt-irq-active", attached);
    svc->setProperty("sm8750-bt-irq-count", __atomic_load_n(&irqCount, __ATOMIC_RELAXED), 64);
  }
};
#endif

}  // namespace sm8750bt
