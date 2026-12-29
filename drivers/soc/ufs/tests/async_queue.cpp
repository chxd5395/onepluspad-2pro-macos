// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host ASan+UBSan tests for UfsAsyncQueue.h, UfsCpuQos.h, and RootTransportLayout.h:
//   1. Slot allocation, atomic batch allocation, reclamation, and panic slot (slot 31) isolation
//   2. Non-blocking 31-slot async submission, out-of-order IRQ completion, lazy one-shot watchdog, and timing counters
//   3. Direct primary-IRQ wakeup (zero thread_call hop); a timeout or fatal IRQ takes mixed direct/callback commands back for the
//      error handler, which rings them again (recovered) or fails them (not recovered)
//   4. Transient OCS=0x0F re-read after read barrier vs persistent OCS=0x0F I/O error
//   5. Timeout: no UTRLCLR, nothing completed or reused before the error handler's reset; the commands requeued after it and
//      completed; the requeue bound; commands submitted during the recovery held, then rung
//   6. Fatal controller interrupt handling (IE masked, fatal IS preserved, finished commands completed, the rest requeued)
//   7. CPU exit-latency QoS hold/linger/quiesce/resume state machine
#include "../UfsAsyncQueue.h"
#include "../UfsCpuQos.h"
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace {
#include "../RootTransportLayout.h"

struct FakeMmio {
  std::atomic<uint32_t> is {0};
  std::atomic<uint32_t> ie {0};
  std::atomic<uint32_t> db {0};
  std::atomic<unsigned> clearCalls {0};

  uint32_t read32 (unsigned offset) const
  {
    switch (offset) {
      case 0x20: return is.load (std::memory_order_acquire);
      case 0x24: return ie.load (std::memory_order_acquire);
      case 0x58: return db.load (std::memory_order_acquire);
      default: return 0;
    }
  }
  void write32 (unsigned offset, uint32_t value)
  {
    switch (offset) {
      case 0x20: is.fetch_and (~value, std::memory_order_acq_rel); break; // W1C
      case 0x24: ie.store (value, std::memory_order_release); break;
      case 0x58: db.fetch_or (value, std::memory_order_acq_rel); break;  // doorbell write-1-to-ring
      case 0x5C:                                                         // UTRLCLR: must not be used without device-side ABORT TASK
        clearCalls.fetch_add (1, std::memory_order_relaxed);
        db.fetch_and (value, std::memory_order_acq_rel);
        break;
      default: break;
    }
  }
};

struct DirectWakeRecord {
  unsigned slot = 0;
  int status = 99;
  uint32_t ocs = 99;
  bool live = false;
  bool woken = false;
};

struct FakePort {
  FakeMmio &mmio;
  explicit FakePort (FakeMmio &m) : mmio (m) {}
  uint64_t clockTick = 100;
  uint32_t ocs[kUfsMaxSlots] = {};
  uint32_t ocsSecond[kUfsMaxSlots] = {};
  bool useOcsSecond[kUfsMaxSlots] = {};
  unsigned ocsReads[kUfsMaxSlots] = {};
  unsigned deliveryScheduled = 0;
  unsigned lastDeliveryCount = 0;
  std::atomic<uint64_t> armedDeadline {0};
  std::atomic<unsigned> armCalls {0};
  std::atomic<unsigned> cancelCalls {0};
  std::mutex irqMu;
  std::mutex timeoutMu;
  std::atomic<std::thread::id> irqOwner {};
  std::atomic<std::thread::id> timeoutOwner {};
  std::function<void ()> onBeforeCancel;
  std::function<void ()> onAfterUnlockIrq;
  DirectWakeRecord directWakes[kUfsMaxSlots] = {};
  unsigned recoveriesScheduled = 0;
  unsigned prepared[kUfsMaxSlots] = {};
  void scheduleRecovery () { assert (irqOwner.load (std::memory_order_acquire) != std::this_thread::get_id ()); ++recoveriesScheduled; }
  void prepareRequeue (unsigned slot) { assert (irqOwner.load (std::memory_order_acquire) != std::this_thread::get_id ()); ++prepared[slot]; }

  void lockIrq ()
  {
    assert (irqOwner.load (std::memory_order_acquire) != std::this_thread::get_id ());
    irqMu.lock ();
    irqOwner.store (std::this_thread::get_id (), std::memory_order_release);
  }
  void unlockIrq ()
  {
    assert (irqOwner.load (std::memory_order_acquire) == std::this_thread::get_id ());
    irqOwner.store (std::thread::id {}, std::memory_order_release);
    auto hook = std::move (onAfterUnlockIrq);
    onAfterUnlockIrq = nullptr;
    irqMu.unlock ();
    if (hook) hook ();
  }
  void lockTimeout ()
  {
    assert (timeoutOwner.load (std::memory_order_acquire) != std::this_thread::get_id ());
    timeoutMu.lock ();
    timeoutOwner.store (std::this_thread::get_id (), std::memory_order_release);
  }
  void unlockTimeout ()
  {
    assert (timeoutOwner.load (std::memory_order_acquire) == std::this_thread::get_id ());
    timeoutOwner.store (std::thread::id {}, std::memory_order_release);
    timeoutMu.unlock ();
  }
  uint64_t now () const { return clockTick; }
  uint32_t readOcs (unsigned slot)
  {
    const unsigned n = ocsReads[slot]++;
    if (n > 0 && useOcsSecond[slot]) return ocsSecond[slot];
    return ocs[slot];
  }
  void wakeDirect (unsigned slot, int status, uint32_t ocsVal, bool live)
  {
    assert (irqOwner.load (std::memory_order_acquire) != std::this_thread::get_id ());
    assert (slot < kUfsMaxSlots && !directWakes[slot].woken);
    directWakes[slot] = { slot, status, ocsVal, live, true };
  }
  void scheduleDelivery (unsigned count)
  {
    assert (irqOwner.load (std::memory_order_acquire) != std::this_thread::get_id ());
    ++deliveryScheduled;
    lastDeliveryCount = count;
    std::lock_guard<std::mutex> hold (sleepMu);
    for (DeliverySleeper *s : sleepers) {
      if (!count) break;
      if (s->registered) { s->registered = false; --count; }
    }
    sleepCv.notify_all ();
  }
  // assert_wait, thread_wakeup and thread_block: a wake between the first and the last is not lost, one before the first is.
  struct DeliverySleeper { bool registered = false; };
  std::vector<DeliverySleeper *> sleepers;
  std::mutex sleepMu;
  std::condition_variable sleepCv;
  bool awake = false;               // ends the test's threads
  static inline thread_local DeliverySleeper *self = nullptr;
  void prepareDeliveryWait ()
  {
    assert (irqOwner.load (std::memory_order_acquire) == std::this_thread::get_id ());
    std::lock_guard<std::mutex> hold (sleepMu);
    self->registered = true;
  }
  void deliveryWait ()
  {
    assert (irqOwner.load (std::memory_order_acquire) != std::this_thread::get_id ());
    std::this_thread::yield ();
    std::unique_lock<std::mutex> hold (sleepMu);
    sleepCv.wait (hold, [this] { return awake || !self->registered; });
  }
  void armTimeout (uint64_t deadline)
  {
    assert (irqOwner.load (std::memory_order_acquire) != std::this_thread::get_id ());
    armedDeadline.store (deadline, std::memory_order_release);
    armCalls.fetch_add (1, std::memory_order_acq_rel);
  }
  void cancelTimeout ()
  {
    assert (irqOwner.load (std::memory_order_acquire) != std::this_thread::get_id ());
    auto hook = std::move (onBeforeCancel);
    onBeforeCancel = nullptr;
    if (hook) hook ();
    armedDeadline.store (0, std::memory_order_release);
    cancelCalls.fetch_add (1, std::memory_order_acq_rel);
  }
};

struct CompletionRecord {
  unsigned id = 0;
  int status = 99;
  uint32_t ocs = 99;
  bool live = false;
  bool called = false;
};

static std::mutex gOrderMu;
static std::vector<unsigned> gOrder;

static void recordCb (void *ctx, int status, uint32_t ocs, bool live)
{
  auto *r = static_cast<CompletionRecord *> (ctx);
  assert (!r->called);
  r->called = true;
  r->status = status;
  r->ocs = ocs;
  r->live = live;
  std::lock_guard<std::mutex> hold (gOrderMu);
  gOrder.push_back (r->id);
}

static void testTransportLayoutPrdCapacity ()
{
  // 256 PRDs per command fits a full 1 MiB transfer of completely scattered 4 KiB pages in one UFS command.
  static_assert ((kUcdStride - kPrdtOffset) / 16 == 256, "need 256 PRDs per UCD");
  static_assert (kRegionBDataOffset >= kRegionSlots * kUcdStride, "Region B overlap");
  static_assert ((kRegionBDataOffset & 4095) == 0, "Region B data not page aligned");
}

static void testRead10RangeBounds ()
{
  assert (!ufsRangeFitsRead10 (0, 0));
  assert (!ufsRangeFitsRead10 (10, 0));
  assert (ufsRangeFitsRead10 (0, 1));
  assert (ufsRangeFitsRead10 (0xffffffffULL, 1));
  assert (!ufsRangeFitsRead10 (0xffffffffULL, 2));
  assert (!ufsRangeFitsRead10 (0x100000000ULL, 1));
  assert (!ufsRangeFitsRead10 (UINT64_MAX, 1));
  assert (ufsRangeFitsRead10 (0, 0x100000000ULL));
  assert (!ufsRangeFitsRead10 (0, 0x100000001ULL));
  assert (!ufsRangeFitsRead10 (1, 0x100000000ULL));
  assert (ufsRangeFitsRead10 (0xfffffff0ULL, 16));
  assert (!ufsRangeFitsRead10 (0xfffffff1ULL, 16));
}

static void testSlotPoolAndRecoverySlot ()
{
  UfsSlotPool pool;
  pool.init (32);
  assert (pool.count == 32);
  assert (pool.poolCount () == 31);
  assert (pool.freeCount () == 31);
  assert (pool.recoverySlot == 31);
  assert (pool.poolMask == 0x7fffffffU);
  assert (pool.isIdle ());

  bool seen[32] = {};
  for (unsigned i = 0; i < 31; ++i) {
    const int s = pool.tryAlloc (false);
    assert (s >= 0 && s < 31);
    assert (!seen[s]);
    seen[s] = true;
  }
  // Recovery slot 31 must never be handed out by normal allocation.
  assert (!seen[31]);
  assert (pool.tryAlloc (false) == -1);
  assert (pool.freeCount () == 0);
  assert (pool.busy == 31 && pool.peak == 31);
  assert (!pool.isIdle ());

  // Freeing recovery slot 31 through normal pool must be refused.
  assert (!pool.free (31));

  // Free out of order and re-allocate.
  assert (pool.free (17));
  assert (!pool.free (17)); // double-free rejected
  assert (pool.free (0));
  assert (pool.tryAlloc (true) == -1); // held refuses allocation
  assert (pool.tryAlloc (false) == 0);
  assert (pool.tryAlloc (false) == 17);
  assert (pool.tryAlloc (false) == -1);

  for (unsigned i = 0; i < 31; ++i) assert (pool.free (i));
  assert (pool.isIdle ());
  assert (pool.recoverySlot == 31);

  // Atomic all-or-nothing batch allocation.
  unsigned batch[8] = {};
  assert (!pool.tryAllocBatch (0, batch, false));
  assert (!pool.tryAllocBatch (4, batch, true)); // held refuses
  assert (pool.freeCount () == 31);
  assert (pool.tryAllocBatch (4, batch, false));
  assert (pool.freeCount () == 27 && pool.busy == 4);
  for (unsigned i = 0; i < 4; ++i) assert (batch[i] < 31);
  // Requesting more than free must fail atomically without leaking slots.
  unsigned big[31] = {};
  assert (!pool.tryAllocBatch (28, big, false));
  assert (pool.freeCount () == 27 && pool.busy == 4);
  assert (pool.tryAllocBatch (27, big, false));
  assert (pool.freeCount () == 0 && pool.busy == 31);
  // Ensure recovery slot 31 was never returned in any batch.
  for (unsigned i = 0; i < 27; ++i) assert (big[i] < 31);
  for (unsigned i = 0; i < 4; ++i) assert (pool.free (batch[i]));
  for (unsigned i = 0; i < 27; ++i) assert (pool.free (big[i]));
  assert (pool.isIdle ());
}

static void testOutOfOrderAsyncCompletion ()
{
  FakeMmio mmio;
  FakePort port { mmio };
  UfsSdbQueue<FakeMmio> queue { mmio };
  UfsAsyncEngine<UfsSdbQueue<FakeMmio>, FakePort> engine (queue, port);
  engine.reset (32);
  queue.enableInterrupts ();
  assert (mmio.ie == kUfsIrqEnableMask);

  UfsSlotPool pool;
  pool.init (32);

  CompletionRecord recs[31];
  unsigned slots[31];
  port.clockTick = 100;
  for (unsigned i = 0; i < 31; ++i) {
    const int s = pool.tryAlloc ();
    assert (s >= 0 && s < 31);
    slots[i] = static_cast<unsigned> (s);
    recs[i].id = i;
    port.ocs[s] = 0;
    assert (engine.submit (slots[i], slots[i], 1000 + i, recordCb, &recs[i]));
  }
  assert (mmio.db == 0x7fffffffU);
  assert (engine.outstandingMask () == 0x7fffffffU);
  // Lazy one-shot watchdog armed once on the earliest deadline (1000), not re-armed on later deadlines.
  assert (port.armedDeadline == 1000 && port.armCalls == 1);

  // Complete out of order in batches: {30, 5, 0}, then {17}, then all remaining.
  gOrder.clear ();
  port.clockTick = 150;
  mmio.db.fetch_and (~((1U << 30) | (1U << 5) | (1U << 0)));
  mmio.is |= kUfsIrqUtrcs;
  const unsigned r1 = engine.handleInterrupt ();
  assert (r1 == 3);
  assert ((mmio.is & kUfsIrqUtrcs) == 0);
  // Callbacks must NOT have run inside handleInterrupt().
  assert (gOrder.empty ());
  assert (port.deliveryScheduled == 1 && port.lastDeliveryCount == 3);
  port.clockTick = 165;
  assert (engine.drainCompletions () == 3);
  assert (gOrder.size () == 3);
  assert (recs[0].called && recs[5].called && recs[30].called);
  assert (recs[0].status == kUfsAsyncOk && !recs[0].live);
  assert (pool.free (0) && pool.free (5) && pool.free (30));

  // Complete slot 17 with non-zero OCS (device transfer error).
  port.clockTick = 200;
  port.ocs[17] = 3;
  mmio.db.fetch_and (~(1U << 17));
  mmio.is |= kUfsIrqUtrcs;
  assert (engine.handleInterrupt () == 1);
  assert (port.lastDeliveryCount == 1);
  port.clockTick = 210;
  assert (engine.drainCompletions () == 1);
  assert (recs[17].called && recs[17].status == kUfsAsyncIoError && recs[17].ocs == 3 && !recs[17].live);
  assert (pool.free (17));

  // Complete all remaining 27 slots in one interrupt.
  port.clockTick = 250;
  mmio.db = 0;
  mmio.is |= kUfsIrqUtrcs;
  assert (engine.handleInterrupt () == 27);
  assert (port.lastDeliveryCount == 27);
  port.clockTick = 260;
  assert (engine.drainCompletions () == 27);
  assert (engine.outstandingMask () == 0);
  // Hot completion path must NOT call cancelTimeout(); lazy timer disarms cleanly if it fires idle.
  assert (port.cancelCalls == 0);
  assert (engine.checkTimeouts (1000) == 0);
  assert (!engine.isDown ());
  assert (engine.completions == 31);
  assert (engine.devTicks > 0 && engine.irq2cbCount == 31 && engine.irq2cbTicks > 0);
  for (unsigned i = 0; i < 31; ++i) assert (recs[i].called);

  // Explicit disarmTimeout() cancels an armed watchdog (suspend / stop).
  CompletionRecord rAfter { 99 };
  assert (engine.submit (0, 0, 5000, recordCb, &rAfter));
  assert (port.armedDeadline == 5000);
  mmio.db = 0;
  mmio.is |= kUfsIrqUtrcs;
  assert (engine.handleInterrupt () == 1);
  assert (engine.drainCompletions () == 1);
  engine.disarmTimeout ();
  assert (port.armedDeadline == 0 && port.cancelCalls == 1);
}

static void testDirectWaitWakeAndRecovery ()
{
  // Case 1: Direct-wait slot wakes directly from handleInterrupt() with zero scheduleDelivery().
  {
    FakeMmio mmio;
    FakePort port { mmio };
    UfsSdbQueue<FakeMmio> queue { mmio };
    UfsAsyncEngine<UfsSdbQueue<FakeMmio>, FakePort> engine (queue, port);
    engine.reset (32);
    queue.enableInterrupts ();

    port.clockTick = 100;
    port.ocs[2] = 0;
    assert (engine.submitDirect (2, 2, 1000));
    port.clockTick = 140;
    mmio.db.fetch_and (~(1U << 2));
    mmio.is |= kUfsIrqUtrcs;
    assert (engine.handleInterrupt () == 1);
    assert (port.deliveryScheduled == 0);
    assert (port.directWakes[2].woken && port.directWakes[2].status == kUfsAsyncOk &&
            port.directWakes[2].ocs == 0 && !port.directWakes[2].live);
    assert (engine.devTicks == 40 && engine.completions == 1 && engine.irq2cbCount == 0);
  }

  // Case 2: a timeout with mixed direct-wait and callback slots in flight: nothing completes, the error handler is scheduled; after
  // its reset both are rung again (prepared first) and complete normally.
  {
    FakeMmio mmio;
    FakePort port { mmio };
    UfsSdbQueue<FakeMmio> queue { mmio };
    UfsAsyncEngine<UfsSdbQueue<FakeMmio>, FakePort> engine (queue, port);
    engine.reset (32);
    queue.enableInterrupts ();

    CompletionRecord cbRec { 1 };
    port.clockTick = 100;
    assert (engine.submitDirect (0, 0, 200));
    assert (engine.submit (1, 1, 800, recordCb, &cbRec));
    assert (engine.checkTimeouts (250) == 0);
    assert (engine.isRecovering () && !engine.isDown () && mmio.ie == 0 && mmio.clearCalls == 0);
    assert (port.recoveriesScheduled == 1 && engine.outstandingMask () == 0);
    assert (!port.directWakes[0].woken && !cbRec.called);
    mmio.db = 0;   // the host reset cleared the doorbells
    port.clockTick = 300;
    assert (engine.finishRecovery (true, true) == 2);
    assert (!engine.isRecovering () && mmio.ie == kUfsIrqEnableMask && mmio.db == 0x3U);
    assert (port.prepared[0] == 1 && port.prepared[1] == 1 && engine.requeued == 2);
    assert (port.armedDeadline == 400);   // slot 0's own 100 ticks from the second ring
    port.ocs[0] = port.ocs[1] = 0;
    mmio.db = 0;
    mmio.is |= kUfsIrqUtrcs;
    assert (engine.handleInterrupt () == 2);
    assert (engine.drainCompletions () == 1);
    assert (port.directWakes[0].woken && port.directWakes[0].status == kUfsAsyncOk && !port.directWakes[0].live);
    assert (cbRec.called && cbRec.status == kUfsAsyncOk && !cbRec.live);
  }

  // Case 3: a fatal IRQ: the command the controller finished completes, the other is held; the recovery fails: it fails (not live:
  // the reset stopped the controller) and the transport stays down.
  {
    FakeMmio mmio;
    FakePort port { mmio };
    UfsSdbQueue<FakeMmio> queue { mmio };
    UfsAsyncEngine<UfsSdbQueue<FakeMmio>, FakePort> engine (queue, port);
    engine.reset (32);
    queue.enableInterrupts ();

    CompletionRecord cbRec { 3 };
    assert (engine.submitDirect (2, 2, 1000));
    assert (engine.submit (3, 3, 1000, recordCb, &cbRec));
    port.ocs[2] = 0;
    mmio.db.fetch_and (~(1U << 2));
    mmio.is |= 0x10000U;
    assert (engine.handleInterrupt () == 0);
    assert (engine.isRecovering () && mmio.ie == 0 && port.recoveriesScheduled == 1);
    assert (port.directWakes[2].woken && port.directWakes[2].status == kUfsAsyncOk && !port.directWakes[2].live);
    assert (!cbRec.called);
    assert (engine.finishRecovery (false, true) == 0);
    assert (engine.isDown () && !engine.isRecovering ());
    assert (cbRec.called && cbRec.status == kUfsAsyncFatal && !cbRec.live);
    CompletionRecord after { 4 };
    assert (!engine.submit (4, 4, 2000, recordCb, &after));
  }
}

static void testOcsInvalidReread ()
{
  FakeMmio mmio;
  FakePort port { mmio };
  UfsSdbQueue<FakeMmio> queue { mmio };
  UfsAsyncEngine<UfsSdbQueue<FakeMmio>, FakePort> engine (queue, port);
  engine.reset (32);
  queue.enableInterrupts ();

  // Slot 4: first OCS read sees stale 0x0F, re-read after barrier sees 0x00 -> must succeed.
  // Slot 5: both reads see 0x0F -> genuine I/O error.
  CompletionRecord r4 { 4 }, r5 { 5 };
  port.ocs[4] = kUfsOcsInvalid;
  port.ocsSecond[4] = 0;
  port.useOcsSecond[4] = true;
  port.ocs[5] = kUfsOcsInvalid;
  port.ocsSecond[5] = kUfsOcsInvalid;
  port.useOcsSecond[5] = true;

  assert (engine.submit (4, 4, 1000, recordCb, &r4));
  assert (engine.submit (5, 5, 1000, recordCb, &r5));
  mmio.db.fetch_and (~((1U << 4) | (1U << 5)));
  mmio.is |= kUfsIrqUtrcs;
  assert (engine.handleInterrupt () == 2);
  assert (engine.drainCompletions () == 2);
  assert (port.ocsReads[4] == 2 && port.ocsReads[5] == 2);
  assert (r4.called && r4.status == kUfsAsyncOk && r4.ocs == 0 && !r4.live);
  assert (r5.called && r5.status == kUfsAsyncIoError && r5.ocs == kUfsOcsInvalid && !r5.live);
  assert (!engine.isDown ());
}

static void testTimeoutRecoveryAndRequeue ()
{
  // Case 1: Early watchdog firing after the earliest slot already completed must not start a recovery
  // and must re-arm the timeout to the next active slot's deadline.
  {
    FakeMmio mmio;
    FakePort port { mmio };
    UfsSdbQueue<FakeMmio> queue { mmio };
    UfsAsyncEngine<UfsSdbQueue<FakeMmio>, FakePort> engine (queue, port);
    engine.reset (32);
    queue.enableInterrupts ();

    CompletionRecord r0 { 0 }, r1 { 1 };
    assert (engine.submit (0, 0, 100, recordCb, &r0));
    assert (engine.submit (1, 1, 500, recordCb, &r1));
    assert (port.armedDeadline == 100);

    // Slot 0 finishes before its deadline; watchdog still fires at t=100.
    port.ocs[0] = 0;
    mmio.db.fetch_and (~(1U << 0));
    mmio.is |= kUfsIrqUtrcs;
    assert (engine.handleInterrupt () == 1);
    assert (engine.drainCompletions () == 1);
    assert (r0.called && r0.status == kUfsAsyncOk && !r0.live);

    assert (engine.checkTimeouts (100) == 0);
    assert (!engine.isDown ());
    assert (mmio.ie == kUfsIrqEnableMask);
    assert (port.armedDeadline == 500);
    assert (!r1.called);

    // Slot 1 completes normally.
    port.ocs[1] = 0;
    mmio.db.fetch_and (~(1U << 1));
    mmio.is |= kUfsIrqUtrcs;
    assert (engine.handleInterrupt () == 1);
    assert (engine.drainCompletions () == 1);
    assert (r1.called && r1.status == kUfsAsyncOk && !r1.live);
  }

  // Case 2: a real timeout on tag 0 while tags 1 and 2 are in flight. No UTRLCLR and no completion: the device may still hold the
  // tasks until the error handler's reset. A stale completion meanwhile is ignored; a command submitted meanwhile is held, not rung.
  // After the reset all four are rung (only the three taken back are prepared) and complete.
  {
    FakeMmio mmio;
    FakePort port { mmio };
    UfsSdbQueue<FakeMmio> queue { mmio };
    UfsAsyncEngine<UfsSdbQueue<FakeMmio>, FakePort> engine (queue, port);
    engine.reset (32);
    queue.enableInterrupts ();

    CompletionRecord r0 { 0 }, r1 { 1 }, r2 { 2 }, r3 { 3 };
    assert (engine.submit (0, 0, 100, recordCb, &r0));
    assert (engine.submit (1, 1, 500, recordCb, &r1));
    assert (engine.submit (2, 2, 900, recordCb, &r2));
    assert (port.armedDeadline == 100);

    assert (engine.checkTimeouts (150) == 0);
    assert (mmio.clearCalls == 0 && engine.isRecovering () && mmio.ie == 0 && engine.outstandingMask () == 0);
    assert (port.armedDeadline == 0 && engine.timeouts == 1 && port.recoveriesScheduled == 1);
    assert (!r0.called && !r1.called && !r2.called);

    mmio.db.fetch_and (~(1U << 0));
    mmio.is |= kUfsIrqUtrcs;
    assert (engine.handleInterrupt () == 0 && engine.drainCompletions () == 0);
    assert (engine.checkTimeouts (5000) == 0 && port.recoveriesScheduled == 1);

    const uint32_t before = mmio.db;
    assert (engine.submit (3, 3, 1000, recordCb, &r3));
    assert (mmio.db == before && engine.heldSubmits == 1);

    mmio.db = 0;
    mmio.is = 0;
    assert (engine.finishRecovery (true, true) == 4);
    assert (mmio.db == 0xfU && engine.outstandingMask () == 0xfU && mmio.ie == kUfsIrqEnableMask);
    assert (port.prepared[0] == 1 && port.prepared[1] == 1 && port.prepared[2] == 1 && port.prepared[3] == 0);
    for (unsigned i = 0; i < 4; ++i) port.ocs[i] = 0;
    mmio.db = 0;
    mmio.is |= kUfsIrqUtrcs;
    assert (engine.handleInterrupt () == 4 && engine.drainCompletions () == 4);
    assert (r0.status == kUfsAsyncOk && r1.status == kUfsAsyncOk && r2.status == kUfsAsyncOk && r3.status == kUfsAsyncOk);
    assert (engine.recoveries == 1 && engine.recovered == 1 && engine.requeued == 3);
  }

  // Case 3: a command that times out after every recovery is rung kUfsRequeueMax times more, then fails (not live: the last reset
  // stopped the controller); the transport stays up.
  {
    FakeMmio mmio;
    FakePort port { mmio };
    UfsSdbQueue<FakeMmio> queue { mmio };
    UfsAsyncEngine<UfsSdbQueue<FakeMmio>, FakePort> engine (queue, port);
    engine.reset (32);
    queue.enableInterrupts ();

    CompletionRecord r0 { 0 };
    port.clockTick = 0;
    assert (engine.submit (0, 0, 100, recordCb, &r0));
    for (unsigned round = 0; round <= kUfsRequeueMax; ++round) {
      port.clockTick += 1000;
      assert (engine.checkTimeouts (port.clockTick) == 0 && engine.isRecovering ());
      mmio.db = 0;
      assert (engine.finishRecovery (true, true) == (round < kUfsRequeueMax ? 1U : 0U));
    }
    assert (r0.called && r0.status == kUfsAsyncTimeout && !r0.live);
    assert (port.prepared[0] == kUfsRequeueMax && !engine.isDown ());
    CompletionRecord again { 1 };
    assert (engine.submit (0, 0, port.clockTick + 100, recordCb, &again) && mmio.db == 1U);
  }
}

static void testFatalInterrupt ()
{
  FakeMmio mmio;
  FakePort port { mmio };
  UfsSdbQueue<FakeMmio> queue { mmio };
  UfsAsyncEngine<UfsSdbQueue<FakeMmio>, FakePort> engine (queue, port);
  engine.reset (32);
  queue.enableInterrupts ();

  CompletionRecord recs[4];
  for (unsigned i = 0; i < 4; ++i) {
    recs[i].id = i;
    assert (engine.submit (i, i, 1000, recordCb, &recs[i]));
  }
  mmio.is |= 0x10000U; // CONTROLLER_FATAL_ERROR
  assert (engine.handleInterrupt () == 0);
  assert (mmio.ie == 0);
  assert ((mmio.is & 0x10000U) != 0); // fatal evidence preserved for the error handler
  assert (engine.isRecovering () && !engine.isDown () && engine.fatalCount == 1);
  assert (engine.drainCompletions () == 0);
  // A second interrupt during the recovery changes nothing.
  assert (engine.handleInterrupt () == 0 && port.recoveriesScheduled == 1);
  mmio.db = 0;
  mmio.is = 0;
  assert (engine.finishRecovery (true, true) == 4 && mmio.db == 0xfU);
  for (unsigned i = 0; i < 4; ++i) port.ocs[i] = 0;
  mmio.db = 0;
  mmio.is |= kUfsIrqUtrcs;
  assert (engine.handleInterrupt () == 4 && engine.drainCompletions () == 4);
  for (unsigned i = 0; i < 4; ++i) assert (recs[i].called && recs[i].status == kUfsAsyncOk && !recs[i].live);
  // An externally started recovery (a register state before a command): the caller runs the handler itself.
  assert (engine.startRecovery () && !engine.startRecovery ());
  assert (port.recoveriesScheduled == 1 && engine.isRecovering ());
  assert (engine.finishRecovery (true, true) == 0 && !engine.isRecovering ());
}

static void testRetryVerdict ()
{
  assert (ufsRetryVerdict (true, false, false, 0, 0) == UfsRetry::Busy);
  assert (ufsRetryVerdict (true, false, false, 0, kUfsBusyWindowUs - 1) == UfsRetry::Busy);
  assert (ufsRetryVerdict (true, false, false, 0, kUfsBusyWindowUs) == UfsRetry::Final);
  assert (ufsRetryVerdict (false, true, false, 0, 0) == UfsRetry::Again);
  assert (ufsRetryVerdict (false, true, false, kUfsRequeueMax, 0) == UfsRetry::Final);
  assert (ufsRetryVerdict (false, true, true, 0, 0) == UfsRetry::Final);
  assert (ufsRetryVerdict (false, false, false, 0, 0) == UfsRetry::Final);
}

struct FakeQosPort {
  uint64_t nowUs = 1000;
  bool active = true;
  bool locked = false;
  int nextHandle = 1;
  int activeHandle = -1;
  uint32_t lastLimit = 0;
  unsigned holdCalls = 0;
  unsigned releaseCalls = 0;
  unsigned lockCalls = 0;
  unsigned armCalls = 0;
  unsigned cancelCalls = 0;
  uint64_t lastDelayUs = 0;

  uint64_t now () const { return nowUs; }
  uint64_t ticks (uint32_t us) const { return us; }
  int hold (uint32_t limitUs)
  {
    assert (locked && activeHandle < 0);
    lastLimit = limitUs;
    ++holdCalls;
    activeHandle = nextHandle++;
    return activeHandle;
  }
  void release (int handle)
  {
    assert (locked && handle == activeHandle);
    ++releaseCalls;
    activeHandle = -1;
  }
  bool wanted () const { return active; }
  void arm (uint64_t delayTicks)
  {
    assert (!locked);
    ++armCalls;
    lastDelayUs = delayTicks;
  }
  void cancel ()
  {
    assert (!locked);
    ++cancelCalls;
  }
  void lock () { assert (!locked); locked = true; ++lockCalls; }
  void unlock () { assert (locked); locked = false; }
};

static void testDisarmSubmitRace ()
{
  FakeMmio mmio;
  FakePort port { mmio };
  UfsSdbQueue<FakeMmio> queue { mmio };
  UfsAsyncEngine<UfsSdbQueue<FakeMmio>, FakePort> engine (queue, port);
  engine.reset (32);
  queue.enableInterrupts ();

  CompletionRecord r0 { 0 }, r1 { 1 }, r2 { 2 };
  assert (engine.submit (0, 0, 1000, recordCb, &r0));
  mmio.db.store (0);
  mmio.is |= kUfsIrqUtrcs;
  assert (engine.handleInterrupt () == 1);
  assert (engine.drainCompletions () == 1);
  assert (port.armedDeadline.load () == 1000);

  std::thread t2;
  const unsigned callsBefore = port.armCalls.load (std::memory_order_acquire);
  port.onBeforeCancel = [&] () {
    t2 = std::thread ([&] () {
      assert (engine.submit (1, 1, 500, recordCb, &r1));
    });
    while ((mmio.db.load (std::memory_order_acquire) & (1U << 1)) == 0) {
      std::this_thread::yield ();
    }
    for (int i = 0; i < 200; ++i) {
      if (port.armCalls.load (std::memory_order_acquire) > callsBefore) break;
      std::this_thread::sleep_for (std::chrono::microseconds (100));
    }
  };

  engine.disarmTimeout ();
  t2.join ();

  // A subsequent later command must not leave the queue un-armed if slot 1's timer was lost.
  assert (engine.submit (2, 2, 600, recordCb, &r2));
  assert (port.armedDeadline.load () != 0 && port.armedDeadline.load () <= 500);
  assert (engine.checkTimeouts (500) == 0 && engine.isRecovering () && port.recoveriesScheduled == 1);
  assert (engine.finishRecovery (false, false) == 0);
  assert (r1.called && r1.status == kUfsAsyncTimeout && r1.live);
  assert (r2.called && r2.status == kUfsAsyncTimeout && r2.live);
}

static void testMixedDeadlineNoLaterOverwrite ()
{
  FakeMmio mmio;
  FakePort port { mmio };
  UfsSdbQueue<FakeMmio> queue { mmio };
  UfsAsyncEngine<UfsSdbQueue<FakeMmio>, FakePort> engine (queue, port);
  engine.reset (32);
  queue.enableInterrupts ();

  CompletionRecord r0 { 0 };
  std::thread t2;
  port.onAfterUnlockIrq = [&] () {
    t2 = std::thread ([&] () {
      assert (engine.submitDirect (1, 1, 200));
    });
    t2.join ();
  };

  assert (engine.submit (0, 0, 30000, recordCb, &r0));
  assert (port.armedDeadline.load () == 200);
  assert (engine.checkTimeouts (200) == 0 && engine.isRecovering ());
  assert (engine.finishRecovery (false, false) == 0);
  assert (port.directWakes[1].woken && port.directWakes[1].status == kUfsAsyncTimeout && port.directWakes[1].live);
  assert (r0.called && r0.status == kUfsAsyncTimeout && r0.live);
}

static void testTimeoutStressConcurrency ()
{
  for (unsigned round = 0; round < 200; ++round) {
    FakeMmio mmio;
    FakePort port { mmio };
    UfsSdbQueue<FakeMmio> queue { mmio };
    UfsAsyncEngine<UfsSdbQueue<FakeMmio>, FakePort> engine (queue, port);
    engine.reset (32);
    queue.enableInterrupts ();

    CompletionRecord r0 { 0 }, r1 { 1 }, r2 { 2 };
    std::thread tDisarm ([&] () { engine.disarmTimeout (); });
    std::thread tSlow ([&] () { (void) engine.submit (0, 0, 30000, recordCb, &r0); });
    std::thread tFast ([&] () { (void) engine.submit (1, 1, 200, recordCb, &r1); });
    std::thread tMid ([&] () { (void) engine.submit (2, 2, 1500, recordCb, &r2); });
    tDisarm.join ();
    tSlow.join ();
    tFast.join ();
    tMid.join ();

    assert (engine.outstandingMask () == 0x7U);
    assert (port.armedDeadline.load () == 200);
    assert (engine.checkTimeouts (200) == 0 && engine.isRecovering ());
    assert (engine.finishRecovery (false, true) == 0);
    assert (r1.called && r1.status == kUfsAsyncTimeout && !r1.live);
    assert (r0.called && r2.called);
  }
}

// Four delivery threads and an interrupt that queues a completion between a thread's last look and its sleep: every one is delivered.
static void testDeliveryThreadsMissNoWake ()
{
  FakeMmio mmio;
  FakePort port { mmio };
  UfsSdbQueue<FakeMmio> queue { mmio };
  UfsAsyncEngine<UfsSdbQueue<FakeMmio>, FakePort> engine (queue, port);
  engine.reset (32);
  queue.enableInterrupts ();
  std::atomic<unsigned> delivered { 0 };
  std::atomic<bool> stop { false };
  FakePort::DeliverySleeper sleeper[4];
  for (auto &s : sleeper) port.sleepers.push_back (&s);
  std::vector<std::thread> threads;
  for (auto &s : sleeper)
    threads.emplace_back ([&] {
      FakePort::self = &s;
      while (!stop) { engine.drainCompletions (); engine.waitForCompletions (); }
    });
  const auto count = [] (void *ctx, int status, uint32_t, bool) {
    assert (status == kUfsAsyncOk);
    static_cast<std::atomic<unsigned> *> (ctx)->fetch_add (1);
  };
  constexpr unsigned kRounds = 5000;
  unsigned submitted = 0;
  for (unsigned round = 0; round < kRounds; ++round) {
    const unsigned n = 1 + round % 5;
    for (unsigned s = 0; s < n; ++s) { port.ocs[s] = 0; assert (engine.submit (s, s, 1000000, count, &delivered)); }
    submitted += n;
    mmio.db.fetch_and (~((1U << n) - 1U));
    mmio.is |= kUfsIrqUtrcs;
    assert (engine.handleInterrupt () == n);
    const auto limit = std::chrono::steady_clock::now () + std::chrono::seconds (10);
    while (delivered != submitted) { assert (std::chrono::steady_clock::now () < limit); std::this_thread::yield (); }
  }
  stop = true;
  {
    std::lock_guard<std::mutex> hold (port.sleepMu);
    port.awake = true;
  }
  port.sleepCv.notify_all ();
  for (auto &t : threads) t.join ();
}

static void testCpuQosLifecycle ()
{
  FakeQosPort port;
  UfsCpuQos q;

  // First command acquires latency hold; second concurrent command takes lockless fast path.
  ufsCpuQosBegin (port, q);
  assert (port.holdCalls == 1 && port.lastLimit == kUfsCpuQosLimitUs && port.activeHandle >= 0);
  const unsigned locksAfterFirst = port.lockCalls;
  ufsCpuQosBegin (port, q);
  assert (port.holdCalls == 1 && port.lockCalls == locksAfterFirst);

  // First command completes while second is still in flight -> no linger timer armed yet.
  port.nowUs += 50;
  ufsCpuQosEnd (port, q);
  assert (port.armCalls == 0 && port.activeHandle >= 0);

  // Last command completes -> arms one-shot 10 ms linger timer.
  port.nowUs += 50;
  ufsCpuQosEnd (port, q);
  assert (port.armCalls == 1 && port.lastDelayUs == kUfsCpuQosLingerUs && port.activeHandle >= 0);

  // New command runs within linger window -> fast path, no re-hold; early timer firing re-arms remaining window.
  port.nowUs += 4000;
  ufsCpuQosBegin (port, q);
  port.nowUs += 100;
  ufsCpuQosEnd (port, q);
  assert (port.holdCalls == 1 && port.armCalls == 1);
  port.nowUs += 2000; // only 2 ms idle since lastIdle, need 8 ms more
  ufsCpuQosTimer (port, q);
  assert (port.releaseCalls == 0 && port.activeHandle >= 0);
  assert (port.armCalls == 2 && port.lastDelayUs == kUfsCpuQosLingerUs - 2000);

  // Timer fires after full linger idle -> releases hold and accounts heldTicks.
  port.nowUs += kUfsCpuQosLingerUs;
  ufsCpuQosTimer (port, q);
  assert (port.releaseCalls == 1 && port.activeHandle < 0 && q.heldTicks > 0);

  // Re-acquires on next burst, then quiesce immediately releases and suppresses holds during sleep.
  port.nowUs += 50000;
  ufsCpuQosBegin (port, q);
  assert (port.holdCalls == 2 && port.activeHandle >= 0);
  ufsCpuQosEnd (port, q);
  ufsCpuQosQuiesce (port, q);
  assert (port.releaseCalls == 2 && port.activeHandle < 0 && port.cancelCalls == 1);

  ufsCpuQosBegin (port, q);
  assert (port.holdCalls == 2 && port.activeHandle < 0); // suppressed while quiesced
  ufsCpuQosEnd (port, q);

  // Resume re-enables holds.
  ufsCpuQosResume (port, q);
  ufsCpuQosBegin (port, q);
  assert (port.holdCalls == 3 && port.activeHandle >= 0);
  ufsCpuQosEnd (port, q);
  ufsCpuQosQuiesce (port, q);
  assert (port.activeHandle < 0);
}

} // namespace

int main ()
{
  testTransportLayoutPrdCapacity ();
  testRead10RangeBounds ();
  testSlotPoolAndRecoverySlot ();
  testOutOfOrderAsyncCompletion ();
  testDirectWaitWakeAndRecovery ();
  testOcsInvalidReread ();
  testTimeoutRecoveryAndRequeue ();
  testFatalInterrupt ();
  testDisarmSubmitRace ();
  testMixedDeadlineNoLaterOverwrite ();
  testTimeoutStressConcurrency ();
  testRetryVerdict ();
  testDeliveryThreadsMissNoWake ();
  // Timeout reap-before-recover: completed doorbells are reaped once without resetting the controller.
  {
    // 1) Single completed doorbell past deadline, plus delayed IRQ must deliver exactly once.
    FakeMmio mmio;
    FakePort port { mmio };
    UfsSdbQueue<FakeMmio> queue { mmio };
    UfsAsyncEngine<UfsSdbQueue<FakeMmio>, FakePort> engine (queue, port);
    engine.reset (32);
    queue.enableInterrupts ();
    CompletionRecord rec { 0 };
    port.ocs[0] = 0;
    port.clockTick = 100;
    assert (engine.submit (0, 0, 150, recordCb, &rec));
    mmio.db.fetch_and (~1U, std::memory_order_acq_rel);
    assert (engine.checkTimeouts (200) == 1);
    assert (engine.recoveries == 0 && engine.timeouts == 0 && !engine.isRecovering ());
    assert (engine.drainCompletions () == 1 && rec.called && rec.status == kUfsAsyncOk && rec.ocs == 0);
    mmio.is |= kUfsIrqUtrcs;
    assert (engine.handleInterrupt () == 0);
    assert ((mmio.is & kUfsIrqUtrcs) == 0 && engine.drainCompletions () == 0);
  }
  {
    // 2) Mixed completed slot and truly expired slot: reap the completed one and still recover for the expired one.
    FakeMmio mmio;
    FakePort port { mmio };
    UfsSdbQueue<FakeMmio> queue { mmio };
    UfsAsyncEngine<UfsSdbQueue<FakeMmio>, FakePort> engine (queue, port);
    engine.reset (32);
    queue.enableInterrupts ();
    CompletionRecord doneRec { 0 }, expRec { 0 };
    port.ocs[0] = 0;
    port.clockTick = 100;
    assert (engine.submit (0, 0, 150, recordCb, &doneRec));
    assert (engine.submit (1, 1, 160, recordCb, &expRec));
    mmio.db.fetch_and (~1U, std::memory_order_acq_rel);
    assert (engine.checkTimeouts (200) == 1);
    assert (engine.recoveries == 1 && engine.timeouts == 1 && engine.isRecovering ());
    assert (engine.drainCompletions () == 1);
    assert (doneRec.called && doneRec.status == kUfsAsyncOk);
    assert (!expRec.called);
    assert (engine.finishRecovery (false, true) == 0);
    assert (expRec.called && expRec.status == kUfsAsyncTimeout);
  }
  {
    // 3) Completed expired slot alongside a later non-expired slot: no recovery and rearm to remaining deadline.
    FakeMmio mmio;
    FakePort port { mmio };
    UfsSdbQueue<FakeMmio> queue { mmio };
    UfsAsyncEngine<UfsSdbQueue<FakeMmio>, FakePort> engine (queue, port);
    engine.reset (32);
    queue.enableInterrupts ();
    CompletionRecord doneRec { 0 }, liveRec { 0 };
    port.ocs[0] = 0;
    port.clockTick = 100;
    assert (engine.submit (0, 0, 150, recordCb, &doneRec));
    assert (engine.submit (1, 1, 500, recordCb, &liveRec));
    mmio.db.fetch_and (~1U, std::memory_order_acq_rel);
    assert (engine.checkTimeouts (200) == 1);
    assert (engine.recoveries == 0 && engine.timeouts == 0 && !engine.isRecovering ());
    assert (port.armedDeadline == 500);
    assert (engine.drainCompletions () == 1 && doneRec.called && doneRec.status == kUfsAsyncOk);
    assert (!liveRec.called);
  }
  testCpuQosLifecycle ();
  std::printf ("ufs-async-queue: all tests passed\n");
  return 0;
}
