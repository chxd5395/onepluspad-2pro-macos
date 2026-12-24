// SPDX-License-Identifier: BSD-2-Clause-Patent
// Sm8750Wifi's interrupt, the portable part (host tests: tests/irq_host.cpp): the root port's MSI receiver, taken as ath12k
// takes its one MSI vector (wifi7/pci.c, pci.c ath12k_pci_ext_interrupt_handler and ath12k_pci_ext_grp_napi_poll). The first
// MSI masks the receiver and wakes the ladder's thread; the thread empties the rings and takes the mask off only before it
// sleeps. An MSI that comes in between latches in the status and fires as the mask goes.
#pragma once
#include <stdint.h>
#include "WifiHw.h"

namespace sm8750wifi {

// `io` is {read(off), write(off, value)} on the root port's DBI space. The owner serializes the calls: the interrupt handler
// runs on another CPU than the ladder's thread, and no register may be touched once the controller has lost its power.
struct MsiReceiver {
  bool open = false, masked = false;
  uint64_t taken = 0, takenMhi = 0, takenCe = 0, takenDp = 0;

  // `address`: where the endpoint is told to write its MSIs. The receiver keeps such a write from the bus.
  template <class Io>
  void start(const Io &io, uint64_t address)
  {
    io.write(kDbiMsiMask, ~0u);
    io.write(kDbiMsiAddrLo, uint32_t(address));
    io.write(kDbiMsiAddrHi, uint32_t(address >> 32));
    io.write(kDbiMsiStatus, ~0u);
    io.write(kDbiMsiEnable, ~0u);
    io.write(kDbiMsiMask, 0);
    masked = false;
    open = true;
  }
  template <class Io>
  void stop(const Io &io)
  {
    if (!open) return;
    open = false;
    io.write(kDbiMsiMask, ~0u);
    io.write(kDbiMsiEnable, 0);
    io.write(kDbiMsiStatus, ~0u);
    (void)io.read(kDbiMsiMask);   // the line is down before the owner goes on to the power
  }
  // From the handler: the vectors that had latched, 0 when the line was not the receiver's.
  template <class Io>
  uint32_t take(const Io &io)
  {
    if (!open) return 0;
    const uint32_t vectors = io.read(kDbiMsiStatus);
    if (!vectors) return 0;
    masked = true;
    io.write(kDbiMsiMask, ~0u);
    io.write(kDbiMsiStatus, vectors);
    (void)io.read(kDbiMsiMask);   // a level line: down before the end of the interrupt
    ++taken;
    if (vectors & ((1u << kMsiVectorCe) - 1)) __atomic_add_fetch(&takenMhi, 1ull, __ATOMIC_RELEASE);
    if (vectors & 1u << kMsiVectorCe) ++takenCe;
    if (vectors & 1u << kMsiVectorDp) ++takenDp;
    return vectors;
  }
  // The rings are empty and the thread is about to sleep.
  template <class Io>
  void arm(const Io &io)
  {
    if (!open || !masked) return;
    masked = false;
    io.write(kDbiMsiMask, 0);
  }
};

// The longest sleep when no shorter timer or deadline is armed (matching Sm8750Irq.h kLongestWaitMs = 60 s):
// callers pass exact upcoming deadlines (scan, stats, AWDL sync, MHI idle) so an idle desktop wakes at most once a minute.
constexpr uint32_t kSleepMaxMs = 60000;
// The longest sleep after an interrupt was lost, until one comes again: the receive ring's 2048 entries hold 12 ms at 2 Gbit/s.
constexpr uint32_t kSleepLostMs = 10;
// A ring's interrupt waits at most 4 ms (kCeStatusIrqUs): a shorter sleep says nothing about a lost one.
constexpr uint32_t kSleepJudgedMs = 5;

enum class Slept : uint8_t { no, interrupt, kick, clock, lost };   // what ended the sleep; lost: the clock, with entries nobody announced

// MHI health costs two endpoint reads. During stable service, data-only
// interrupts and mailbox kicks need not pull the link out of low power for
// status. Preserve the existing idle deadline, even with continuous traffic.
struct MhiWatch {
  uint64_t until = 0, interrupts = 0;
  uint32_t wake = 0;
  bool due(uint64_t now, uint64_t mhi, uint32_t generation, bool stable)
  {
    if (stable && now < until && interrupts == mhi && wake == generation) return false;
    interrupts = mhi;
    wake = generation;
    until = stable ? now + kSleepMaxMs : 0;
    return true;
  }
};

struct SleepWatch {
  uint32_t lost = 0, inARow = 0;   // interrupts lost since the boot, and since the last one that came
  uint64_t taken = 0;              // the receiver's count as the last sleep ended

  uint32_t longest() const { return inARow ? kSleepLostMs : kSleepMaxMs; }
};

// The ladder's thread's sleep after a turn, `ms` at most, unless there is something for another turn. `port`:
//   kicked()      an interrupt or another thread came since the turn began
//   entries()     a ring has something for the next turn
//   arm()         the receiver may interrupt again
//   wait(ms)      sleeps until kicked() or the time is up; true when kicked
//   live()        the interrupt's line is attached and on
//   interrupts()  the receiver's count
template <class Port>
inline Slept sleepForWork(SleepWatch &watch, const Port &port, uint32_t ms)
{
  if (port.kicked() || port.entries()) return Slept::no;
  port.arm();
  if (port.entries()) return Slept::no;   // written while the receiver was masked
  const uint32_t longest = port.live() ? watch.longest() : kSleepLostMs;
  if (ms > longest) ms = longest;
  const bool kicked = port.wait(ms);
  const uint64_t taken = port.interrupts();
  const bool interrupted = taken != watch.taken;
  watch.taken = taken;
  if (interrupted) watch.inARow = 0;
  if (interrupted) return Slept::interrupt;
  if (kicked) return Slept::kick;
  if (ms < kSleepJudgedMs || !port.entries()) return Slept::clock;
  ++watch.lost;
  ++watch.inARow;
  return Slept::lost;
}

}  // namespace sm8750wifi
