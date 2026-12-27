// SPDX-License-Identifier: BSD-2-Clause-Patent
// What Sm8750Dwc3::setPowerState leaves for the USB thread to do. tests/host-tests.toml takes the function from the driver's source
// into usb-sleep-ask.inc; the thread here is one that is busy for longer than setPowerState waits.
#include "UsbSleep.h"
#include <cassert>
#include <cstdio>

using namespace sm8750usb;
using IOReturn = int;
struct IOService;
struct Sm8750Dwc3 { IOReturn setPowerState(unsigned long state, IOService *); };
namespace sm8750power {
enum : unsigned long { kOff, kOn };
constexpr IOReturn kAckNow = 0;
}

struct IOLock { bool held = false; } gLockStorage, *gSleepLock = &gLockStorage;
enum { THREAD_UNINT, THREAD_TIMED_OUT, kMillisecondScale };
static void IOLockLock(IOLock *l) { assert(!l->held); l->held = true; }
static void IOLockUnlock(IOLock *l) { assert(l->held); l->held = false; }
static void IOLockWakeup(IOLock *l, void *, bool) { assert(l->held); }
static int IOLockSleepDeadline(IOLock *l, void *, uint64_t, int) { assert(l->held); return THREAD_TIMED_OUT; }
static void clock_interval_to_deadline(uint32_t, int, uint64_t *) {}
static void usbKick() {}
static void note(const char *, ...) {}

static UsbSleep gSleep;
static bool gRunning = true;
static uint32_t gHandoffState;
#include "usb-sleep-ask.inc"

int main()
{
  Sm8750Dwc3 usb;
  usb.setPowerState(sm8750power::kOff, nullptr);
  assert(gSleepAsk == kAskOff && gSleep.state() == SleepState::awake);
  usb.setPowerState(sm8750power::kOn, nullptr);
  assert(gSleepAsk == kAskNone);   // else the thread powers USB down after the wake

  gSleep.off(true);   // an off the thread did carry out
  usb.setPowerState(sm8750power::kOn, nullptr);
  assert(gSleepAsk == kAskOn);
  gSleepAsk = kAskNone;   // the thread has taken it and is still restoring when the next sleep comes
  usb.setPowerState(sm8750power::kOff, nullptr);
  assert(gSleepAsk == kAskOff);
  std::puts("usb_sleep_ask_host: ok");
}
