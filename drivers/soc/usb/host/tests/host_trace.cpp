// SPDX-License-Identifier: BSD-2-Clause-Patent
// HostTrace.h against a model of the three SDAM2 bytes: what a loan writes, what survives a reset, what the next boot reads.
#include "HostTrace.h"
#include <cassert>
#include <cstring>
using namespace sm8750usbhost::trace;

namespace {
uint8_t gSdam[kBytes];
unsigned gWrites;
struct Store {
  void operator()(unsigned off, uint8_t v) const { assert(off < kBytes); gSdam[off] = v; ++gWrites; }
};
Previous afterReset()
{
  Previous p;
  memcpy(p.bytes, gSdam, kBytes);
  return p;
}
bool has(const char *line, const char *what) { return strstr(line, what) != nullptr; }
}  // namespace

int main()
{
  char line[400];
  {   // A loan reset at the root port's reset: the step, the time and no panic survive.
    Writer<Store> w;
    w.advance(kSwitch, 10);   // nothing before a begin
    assert(gWrites == 0 && !w.running());
    w.begin(1000, 1);
    w.advance(kRelease, 1100);
    w.advance(kReleased, 1200);
    w.advance(kSwitch, 1300);
    w.advance(kApple, 1700);
    w.advance(kPortConnect, 2000);
    w.advance(kPortReset, 2300);
    w.advance(kPortConnect, 2350);   // no step back
    w.tick(2800);
    Previous p = afterReset();
    assert(p.outstanding() && p.step() == kPortReset && !p.panicked() && p.bytes[1] == 18);
    describe(line, sizeof line, p);
    assert(has(line, "step 8 (root port in reset) at +1.8 s") && has(line, "no kernel panic") && has(line, "we source VBUS") &&
           has(line, "loan 1 of that boot"));
  }
  {   // A panic during the session marks the step once.
    Writer<Store> w;
    w.begin(0, 0);
    w.advance(kDevice, 900);
    w.mark(kPanicked);
    const unsigned writes = gWrites;
    w.mark(kPanicked);
    assert(gWrites == writes);
    Previous p = afterReset();
    assert(p.panicked() && p.outstanding());
    describe(line, sizeof line, p);
    assert(has(line, "step 10 (device enumerated)") && has(line, "kernel panic,") && has(line, "we sink"));
  }
  {   // A loan that returned leaves nothing outstanding; an orderly restart during a session is not a fault.
    Writer<Store> w;
    w.begin(0, -1);
    w.advance(kPortEnabled, 400);
    w.advance(kAppleUp, 500);   // ports sampled during Apple's start may come first
    assert(gSdam[0] == kPortEnabled);
    w.advance(kReturn, 600);
    assert(afterReset().step() == kReturn);
    w.end();
    assert(!w.running() && !afterReset().outstanding());
    const uint8_t zero[kBytes] = {};
    assert(!memcmp(gSdam, zero, kBytes));   // all three bytes: what Ubuntu reads after a loan that came back
    describe(line, sizeof line, afterReset());
    assert(!strcmp(line, "no loan outstanding"));
    w.mark(kHalted);   // nothing outstanding: no write
    assert(gSdam[0] == 0);
    w.begin(0, -1);
    w.advance(kDevice, 100);
    w.mark(kHalted);
    Previous p = afterReset();
    assert(p.halted() && !p.outstanding() && (p.bytes[2] >> 2) == 2);
    describe(line, sizeof line, p);
    assert(has(line, "an orderly halt or restart") && has(line, "power direction unknown"));
    w.mark(kPanicked);   // the restart then panicked: a crash, reported like a reset during the session
    p = afterReset();
    assert(p.halted() && p.panicked() && p.outstanding() && gSdam[0] == (kDevice | kHalted | kPanicked));
  }
  {   // The time saturates; the heartbeat moves it while the CPU that runs the loan is stuck.
    Writer<Store> w;
    w.begin(0, 1);
    w.advance(kSwitch, 100);
    for (uint64_t t = 600; t <= 40000; t += kTickMs) w.tick(t);
    assert(gSdam[0] == kSwitch && gSdam[1] == 255);
    describe(line, sizeof line, afterReset());
    assert(has(line, "at +25.5 s or later"));
    assert(flags(1, 80) == (2 | 63 << 2) && tenths(99) == 0 && tenths(25499) == 254 && tenths(25500) == 255);
  }
  {   // The last loan's steps with their times survive its end, for the registry; a new loan starts them afresh.
    Writer<Store> w;
    w.begin(10000, 1);
    w.advance(kRelease, 10100);
    w.advance(kAppleUp, 13250);
    w.advance(kAppleUp, 14000);   // the first arrival counts
    w.advance(kReturn, 70120);
    w.end();
    char loan[600];
    loanLine(loan, sizeof loan, w);
    assert(!strcmp(loan, "loan 1: 1 loan begun +0.0 s, 2 gadget release asked +0.1 s, 6 Apple xHCI running +3.2 s, "
                         "11 loan returning +60.1 s"));
    w.begin(80000, 1);
    loanLine(loan, sizeof loan, w);
    assert(!strcmp(loan, "loan 2: 1 loan begun +0.0 s"));
  }
  {   // Every report line fits the log's 255 characters with the driver's prefix: all steps, both bits, the widest fields.
    static_assert(sizeof "Sm8750UsbHost: " - 1 + kLineMax == 254, "the log's line (LogLine.h kMaxLine)");
    const uint8_t times[] = {0, 99, 255}, flagBytes[] = {0, 0xff, 0xfb};
    size_t widest = 0;
    const auto measure = [&widest](size_t n) { widest = n > widest ? n : widest; };
    for (unsigned step = 0; step <= kReturn; ++step)
      for (unsigned bits = 0; bits < 4; ++bits)
        for (uint8_t time : times)
          for (uint8_t f : flagBytes) {
            Previous p;
            p.bytes[0] = uint8_t(step | bits << 6);
            p.bytes[1] = time;
            p.bytes[2] = f;
            char out[2 * kLineMax];
            measure(reportLine(out, sizeof out, p));
          }
    assert(widest <= kLineMax);
  }
  return 0;
}
