// SPDX-License-Identifier: BSD-2-Clause-Patent
// The host hand-off's trace across a reset. A reset while a USB device is attached leaves no panic report and no log on disk, and
// DRAM loses bits across a reset; PMIC SDAM2 keeps its bytes, which is why the boot stages and the sleep forensics live there too.
// Three bytes at [usb.host] trace_sdam_offset:
//   +0 the last hand-off step reached (Step, bits 0..5); bit 6: an orderly halt or restart began; bit 7: the kernel panicked
//   +1 tenths of a second from the loan's begin to the last write (255: 25.5 s or more). A timer rewrites it every 500 ms while the
//      hand-off runs, so an immediate reset (a panic, a firmware or PMIC reset) reads close to the step's own time and a stalled
//      CPU (the boot guard or the Gunyah watchdog resets it 10 to 32 s later) reads well past it
//   +2 bits 0..1 the power direction at the begin (0 unknown, 1 sink, 2 source), bits 2..7 the loans of this boot (saturating)
// The next boot reports the bytes and clears them; who made the reset is machdep.sm8750_last_reset's to say. A loan that ends with the
// controller back in device mode clears them too, byte 0 first: step 0 is what "no loan outstanding" reads, the other two describe a
// loan that has not come back.
// Portable: tests/host_trace.cpp.
#pragma once
#include <stddef.h>
#include <stdint.h>
#ifndef KERNEL
#include <stdio.h>
#endif

namespace sm8750usbhost {
namespace trace {

enum Step : uint8_t {
  kIdle = 0,
  kBegin = 1,         // the host role decided and the shared SMMU domain verified: the loan begins
  kRelease = 2,       // Sm8750Dwc3 asked to release: the gadget halted, the eUSB2 repeater set to host mode over SPMI
  kReleased = 3,      // the controller free
  kSwitch = 4,        // the DWC3 host switch: GDSC and clocks re-read on, glue override, soft resets, PRTCAPDIR
  kApple = 5,         // Apple's xHCI starting on the nub
  kAppleUp = 6,       // Apple's xHCI running with its root ports powered
  kPortConnect = 7,   // a root port reads a device connected (sampled from Apple's start on)
  kPortReset = 8,     // a root port in reset
  kPortEnabled = 9,   // a root port enabled after its reset
  kDevice = 10,       // a USB device enumerated
  kReturn = 11,       // the loan ending: Apple's stop, then device mode
};
constexpr uint8_t kStepMask = 0x3f, kHalted = 0x40, kPanicked = 0x80;
constexpr unsigned kBytes = 3, kTickMs = 500;
// A console line holds 254 characters (drivers/common/log/LogLine.h kMaxLine), the driver's "Sm8750UsbHost: " included: each line
// of the report stays within this, so the splitter never cuts one.
constexpr size_t kLineMax = 254 - 15;

inline const char *stepName(uint8_t step)
{
  static const char *const names[] = {
      "idle", "loan begun", "gadget release asked", "controller released", "DWC3 host switch",
      "Apple xHCI starting", "Apple xHCI running", "root port connected", "root port in reset", "root port enabled",
      "device enumerated", "loan returning",
  };
  step &= kStepMask;
  return step < sizeof names / sizeof names[0] ? names[step] : "?";
}

inline uint8_t tenths(uint64_t ms) { return ms / 100 >= 255 ? 255 : uint8_t(ms / 100); }
inline uint8_t flags(int vbus, unsigned loans)
{
  const uint8_t dir = vbus == 1 ? 2 : vbus == 0 ? 1 : 0;
  return uint8_t(dir | (loans > 63 ? 63 : loans) << 2);
}

// The writer: write(offset, value) stores one byte of the trace. One thread runs the loan (begin, advance, end); the timer calls
// tick, the panic and halt actions mark.
template <class Write> struct Writer {
  static constexpr uint32_t kNotReached = 0xffffffffu;
  Write write;
  uint8_t step = 0, loans = 0;
  uint64_t beginMs = 0;
  uint32_t reachedMs[kReturn + 1];   // this loan's first arrival at each step, ms after the begin (kept after the end)

  void begin(uint64_t now, int vbus)
  {
    if (loans < 255) ++loans;
    beginMs = now;
    for (uint32_t &t : reachedMs) t = kNotReached;
    write(2, flags(vbus, loans));
    store(kBegin, now);
  }
  // Steps only move forward within a loan, except the return.
  void advance(Step s, uint64_t now)
  {
    const uint8_t at = __atomic_load_n(&step, __ATOMIC_ACQUIRE) & kStepMask;
    if (at == kIdle || (s <= at && s != kReturn)) return;
    store(s, now);
  }
  // The controller is back in device mode: nothing outstanding, all three bytes 0 (step 0 first).
  void end()
  {
    store(kIdle, 0);
    write(2, 0);
  }
  bool running() const { return (__atomic_load_n(&step, __ATOMIC_ACQUIRE) & kStepMask) != kIdle; }
  void tick(uint64_t now)
  {
    if (running()) write(1, tenths(now - beginMs));
  }
  // An orderly halt or restart, or a panic, while a loan is outstanding: once.
  void mark(uint8_t bit)
  {
    const uint8_t s = __atomic_load_n(&step, __ATOMIC_ACQUIRE);
    if (!(s & kStepMask) || (s & bit)) return;
    __atomic_store_n(&step, uint8_t(s | bit), __ATOMIC_RELEASE);
    write(0, uint8_t(s | bit));
  }

 private:
  void store(uint8_t s, uint64_t now)
  {
    if (s != kIdle && s <= kReturn && reachedMs[s] == kNotReached)
      reachedMs[s] = now - beginMs > 0xfffffffeu ? 0xfffffffeu : uint32_t(now - beginMs);
    const uint8_t v = s == kIdle ? 0 : uint8_t(s | (__atomic_load_n(&step, __ATOMIC_ACQUIRE) & ~kStepMask));
    __atomic_store_n(&step, v, __ATOMIC_RELEASE);
    write(0, v);
    write(1, s == kIdle ? 0 : tenths(now - beginMs));
  }
};

// The last loan's steps as one line, for the registry once it ends: the boot's log loses them (dmesg is a ring a minute of the
// loan's lines overruns, and the debug console is gone during it). "loan N: step +seconds, ..." in step order.
template <class Write> size_t loanLine(char *buf, size_t size, const Writer<Write> &w)
{
  if (!size) return 0;
  size_t n = 0;
  const auto put = [&](int c) { if (c > 0) n = n + size_t(c) < size ? n + size_t(c) : size - 1; };
  buf[0] = 0;
  put(snprintf(buf, size, "loan %u:", w.loans));
  for (unsigned s = kBegin; s <= kReturn && n + 1 < size; ++s) {
    const uint32_t t = w.reachedMs[s];
    if (t != Writer<Write>::kNotReached)
      put(snprintf(buf + n, size - n, " %u %s +%u.%u s,", s, stepName(uint8_t(s)), t / 1000, t % 1000 / 100));
  }
  if (n && buf[n - 1] == ',') buf[--n] = 0;
  return n;
}

// The previous boot's trace: what the next boot logs (reportLine) and publishes (describe).
struct Previous {
  uint8_t bytes[kBytes] = {};

  uint8_t step() const { return bytes[0] & kStepMask; }
  bool panicked() const { return bytes[0] & kPanicked; }
  bool halted() const { return bytes[0] & kHalted; }
  // A loan that did not come back, and no orderly restart or one that panicked: the reset happened during the hand-off or the session,
  // or the restart crashed. The halt action marks the restart's start (the paging-off stage on macOS), so a panic after it keeps both.
  bool outstanding() const { return step() != kIdle && (!halted() || panicked()); }
};

// The step, the time, the panic and halt bits, the loan.
inline size_t describe(char *buf, size_t size, const Previous &p)
{
  if (!size) return 0;
  int w;
  if (p.step() == kIdle) {
    w = snprintf(buf, size, "no loan outstanding");
  } else {
    const uint8_t f = p.bytes[2];
    static const char *const dirs[] = {"power direction unknown", "we sink", "we source VBUS", "?"};
    w = snprintf(buf, size, "step %u (%s) at +%u.%u s%s, %s, %s, %s, loan %u of that boot", p.step(), stepName(p.step()),
                 p.bytes[1] / 10, p.bytes[1] % 10, p.bytes[1] == 255 ? " or later" : "",
                 p.panicked() ? "kernel panic" : "no kernel panic", p.halted() ? "an orderly halt or restart" : "no orderly restart",
                 dirs[f & 3], f >> 2);
  }
  return w < 0 ? 0 : size_t(w) < size ? size_t(w) : size - 1;
}

// The log line, within kLineMax: the raw bytes and describe.
inline size_t reportLine(char *buf, size_t size, const Previous &p)
{
  char text[kLineMax + 1];
  describe(text, sizeof text, p);
  const int w = snprintf(buf, size, "trace: SDAM2 %02x %02x %02x [Sm8750UsbHostTrace] previous boot: %s", p.bytes[0], p.bytes[1],
                         p.bytes[2], text);
  return w < 0 ? 0 : size_t(w) < size ? size_t(w) : size - 1;
}

}  // namespace trace
}  // namespace sm8750usbhost
