// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests for ErhaiBacklight synchronous sleep-off, dark wake, and KTZ8868 verification.

#include "BacklightLogic.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

using namespace erhaibacklight;

static unsigned gChecks = 0;
static unsigned gFailures = 0;

#define CHECK(cond)                                                                                   \
  do {                                                                                                \
    ++gChecks;                                                                                        \
    if (!(cond)) {                                                                                    \
      ++gFailures;                                                                                    \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                            \
    }                                                                                                 \
  } while (0)

struct FakeKtz8868 {
  uint8_t regs[2][0x16] = {};
  struct WriteOp { unsigned lamp; uint8_t reg; uint8_t val; };
  std::vector<WriteOp> writes;
  std::vector<unsigned> delaysMs;
  unsigned failRemainingWrites = 0;
  unsigned failAllReadsForLamp = 2; // 0 or 1 to simulate permanent NACK

  bool muxed = false;
  void finishBurst() { muxed = false; }

  void seedOn(unsigned code, uint8_t sinks = 0x77u) {
    for (unsigned i = 0; i < 2; ++i) {
      regs[i][0x01] = 1u;
      regs[i][0x02] = 0xb3u;
      regs[i][0x03] = 0xebu;
      regs[i][0x11] = 0x76u;
      regs[i][0x15] = 0xf8u;
      regs[i][0x04] = uint8_t(code & 7u);
      regs[i][0x05] = uint8_t(code >> 3);
      regs[i][0x08] = sinks;
    }
  }

  bool read(unsigned i, uint8_t reg, uint8_t &val) {
    muxed = true;
    if (i >= 2 || reg >= 0x16 || i == failAllReadsForLamp) return false;
    val = regs[i][reg];
    return true;
  }

  bool write(unsigned i, uint8_t reg, uint8_t val) {
    muxed = true;
    if (i >= 2 || reg >= 0x16) return false;
    if (failRemainingWrites > 0) {
      --failRemainingWrites;
      return false;
    }
    regs[i][reg] = val;
    writes.push_back({i, reg, val});
    return true;
  }
};

static void testSleepForcesOffEvenWithLitDisplayPower()
{
  FakeKtz8868 hw;
  hw.seedOn(1371u);
  PolicyState st{};
  st.ready = true;
  st.displayPower = true; // Simulate pmset sleepnow arriving before displayPower turns false
  st.systemAwake = true;
  st.target = 1371u;
  st.seq = 5u;

  // Enter system sleep synchronously: must turn lamps completely off even though displayPower==true.
  st.systemAwake = false;
  ++st.seq;
  LampState rb[2]{};
  uint64_t appliedSeq = 0;
  const bool ok = syncLamps(
      hw,
      [&](unsigned ms) { hw.delaysMs.push_back(ms); },
      0x37u,
      [&](bool &ready, unsigned &code, bool &on, uint64_t &seq) {
        ready = st.ready;
        code = st.wantCode();
        on = st.wantOn();
        seq = st.seq;
      },
      [&](uint64_t seq, bool, unsigned, bool, const LampState[2]) { appliedSeq = seq; },
      rb);

  CHECK(ok);
  CHECK(appliedSeq == st.seq);
  CHECK(rb[0].fullyOff() && rb[1].fullyOff());
  CHECK(!hw.delaysMs.empty() && hw.delaysMs[0] == 9u);

  char line[160];
  formatSleepLine(line, sizeof line, 1u, ok, rb);
  CHECK(!std::strcmp(line, "ErhaiBacklight: sleep #1: lamps off (code 0/0, control 0x0/0x0, sinks 0x0/0x0)"));
}

static void testDarkWakeStaysOffThenDisplayOnRestores()
{
  FakeKtz8868 hw;
  hw.seedOn(1371u);
  PolicyState st{};
  st.ready = true;
  st.displayPower = false;
  st.systemAwake = false;
  st.target = 1371u;
  st.seq = 1u;

  // Apply off for sleep first
  LampState rb[2]{};
  CHECK(applyLamps(hw, [&](unsigned) {}, 0u, false, 0x37u, rb));
  CHECK(!hw.muxed);
  CHECK(rb[0].fullyOff() && rb[1].fullyOff());

  // 1. System wakes up dark (systemAwake=true, displayPower=false) -> lamps MUST remain off.
  st.systemAwake = true;
  ++st.seq;
  hw.writes.clear();
  const bool wakeOk = syncLamps(
      hw, [&](unsigned ms) { hw.delaysMs.push_back(ms); }, 0x37u,
      [&](bool &ready, unsigned &code, bool &on, uint64_t &seq) {
        ready = st.ready;
        code = st.wantCode();
        on = st.wantOn();
        seq = st.seq;
      },
      [&](uint64_t, bool, unsigned, bool, const LampState[2]) {},
      rb);
  CHECK(wakeOk);
  CHECK(rb[0].fullyOff() && rb[1].fullyOff());
  CHECK(hw.writes.empty());

  // 2. User display turns on (displayPower=true) -> restores brightness to target=1371.
  st.displayPower = true;
  ++st.seq;
  hw.delaysMs.clear();
  const bool onOk = syncLamps(
      hw, [&](unsigned ms) { hw.delaysMs.push_back(ms); }, 0x37u,
      [&](bool &ready, unsigned &code, bool &on, uint64_t &seq) {
        ready = st.ready;
        code = st.wantCode();
        on = st.wantOn();
        seq = st.seq;
      },
      [&](uint64_t, bool, unsigned, bool, const LampState[2]) {},
      rb);
  CHECK(onOk);
  CHECK(rb[0].on() && rb[1].on());
  CHECK(rb[0].code == 1371u && rb[1].code == 1371u);
  CHECK(!hw.delaysMs.empty() && hw.delaysMs[0] == 15u);
}

static void testRetryAndFailureReporting()
{
  // 1. Transient single write NACK during sleep-off retries and succeeds cleanly.
  {
    FakeKtz8868 hw;
    hw.seedOn(900u);
    hw.failRemainingWrites = 1u;
    PolicyState st{};
    st.ready = true;
    st.displayPower = false;
    st.systemAwake = false;
    st.target = 900u;
    st.seq = 1u;
    LampState rb[2]{};
    const bool ok = syncLamps(
        hw, [&](unsigned) {}, 0x37u,
        [&](bool &ready, unsigned &code, bool &on, uint64_t &seq) {
          ready = st.ready;
          code = st.wantCode();
          on = st.wantOn();
          seq = st.seq;
        },
        [&](uint64_t, bool, unsigned, bool, const LampState[2]) {},
        rb);
    CHECK(ok);
    CHECK(!hw.muxed);
    CHECK(rb[0].fullyOff() && rb[1].fullyOff());
  }

  // 2. Persistent read failure -> syncLamps returns false and sleep line reports ON (not fake off).
  {
    FakeKtz8868 hw;
    hw.seedOn(900u);
    hw.failAllReadsForLamp = 1u;
    PolicyState st{};
    st.ready = true;
    st.systemAwake = false;
    st.seq = 1u;
    LampState rb[2]{};
    const bool ok = syncLamps(
        hw, [&](unsigned) {}, 0x37u,
        [&](bool &ready, unsigned &code, bool &on, uint64_t &seq) {
          ready = st.ready;
          code = st.wantCode();
          on = st.wantOn();
          seq = st.seq;
        },
        [&](uint64_t, bool, unsigned, bool, const LampState[2]) {},
        rb);
    CHECK(!ok);
    char line[160];
    formatSleepLine(line, sizeof line, 2u, ok, rb);
    CHECK(std::strstr(line, "ErhaiBacklight: sleep #2: lamps ON ") == line);
  }
}

static void testConcurrentSequenceCoalescing()
{
  FakeKtz8868 hw;
  // Starting from off so sleepMs(15) executes while lighting, mid-way through which sleep arrives.
  PolicyState st{};
  st.ready = true;
  st.systemAwake = true;
  st.displayPower = true;
  st.target = 500u;
  st.seq = 1u;
  LampState rb[2]{};
  unsigned calls = 0;

  // Simulate another thread requesting sleep-off midway through the first write batch.
  const bool ok = syncLamps(
      hw,
      [&](unsigned) {
        if (++calls == 1u) {
          st.systemAwake = false;
          ++st.seq;
        }
      },
      0x37u,
      [&](bool &ready, unsigned &code, bool &on, uint64_t &seq) {
        ready = st.ready;
        code = st.wantCode();
        on = st.wantOn();
        seq = st.seq;
      },
      [&](uint64_t seq, bool, unsigned, bool, const LampState[2]) { st.appliedSeq = seq; },
      rb);
  CHECK(ok);
  CHECK(st.appliedSeq == st.seq);
  CHECK(rb[0].fullyOff() && rb[1].fullyOff());
}

static void testRequestDeduplication()
{
  PolicyState st{};
  // 1. Steady state (cleanly applied at 1488) -> repeated same-code async requests are coalesced.
  st.ready = true;
  st.displayPower = true;
  st.systemAwake = true;
  st.target = 1488u;
  st.seq = 0u;
  st.appliedSeq = 0u;
  st.appliedOk = true;
  CHECK(!st.updateRequest(false, 1488u, false));
  CHECK(st.seq == 0u);

  // 2. Real target change -> bumps seq; duplicate same-code request while in flight is coalesced.
  CHECK(st.updateRequest(false, 1489u, false));
  CHECK(st.seq == 1u && st.wantCode() == 1489u);
  CHECK(!st.updateRequest(false, 1489u, false));
  CHECK(st.seq == 1u);

  // 3. Target reverses while previous sync is still in flight -> bumps seq so worker picks up new target.
  CHECK(st.updateRequest(false, 1488u, false));
  CHECK(st.seq == 2u && st.wantCode() == 1488u);

  // 4. Previous sync failed (appliedOk == false) -> same target retries instead of being coalesced.
  st.appliedSeq = st.seq;
  st.appliedOk = false;
  CHECK(st.updateRequest(false, 1488u, false));
  CHECK(st.seq == 3u);
  st.appliedSeq = st.seq;
  st.appliedOk = true;

  // 5. While display is off, target updates are stored without waking I2C, and display-on restores the new target.
  CHECK(st.updateRequest(true, 0u, false));
  CHECK(st.seq == 4u && !st.wantOn() && st.wantCode() == 0u);
  st.appliedSeq = st.seq;
  st.appliedOk = true;
  CHECK(!st.updateRequest(false, 1200u, false));
  CHECK(st.seq == 4u && st.target == 1200u && !st.wantOn());
  CHECK(st.updateRequest(true, 0u, true));
  CHECK(st.seq == 5u && st.wantOn() && st.wantCode() == 1200u);
  st.appliedSeq = st.seq;
  st.appliedOk = true;

  // 6. Forced synchronous request on unchanged state still bumps seq so hardware readback executes.
  CHECK(st.updateRequest(true, 0u, true, true));
  CHECK(st.seq == 6u);

  // 7. End-to-end handshake with syncLamps(): transient failure leaves appliedOk=false so same-code
  //    request retries and succeeds, after which repeated same-code requests trigger zero I2C writes.
  FakeKtz8868 hw;
  hw.seedOn(1488u);
  hw.failAllReadsForLamp = 1u;
  PolicyState e2e{};
  e2e.ready = true;
  e2e.displayPower = true;
  e2e.systemAwake = true;
  e2e.target = 1488u;
  e2e.seq = 0u;
  e2e.appliedSeq = 0u;
  e2e.appliedOk = true;
  LampState rb[2]{};
  auto runSync = [&]() {
    return syncLamps(
        hw, [&](unsigned) {}, 0x37u,
        [&](bool &ready, unsigned &code, bool &on, uint64_t &seq) {
          ready = e2e.ready;
          code = e2e.wantCode();
          on = e2e.wantOn();
          seq = e2e.seq;
        },
        [&](uint64_t seq, bool appliedOk, unsigned, bool, const LampState[2]) {
          CHECK(!hw.muxed);  // both on a failed read and on the successful request that follows
          e2e.appliedSeq = seq;
          e2e.appliedOk = appliedOk;
        },
        rb);
  };
  CHECK(e2e.updateRequest(false, 1500u, false));
  CHECK(!runSync());
  CHECK(e2e.appliedSeq == 1u && !e2e.appliedOk);
  // Hardware recovers; same code 1500 must NOT be coalesced because appliedOk == false.
  hw.failAllReadsForLamp = 2u;
  hw.writes.clear();
  CHECK(e2e.updateRequest(false, 1500u, false));
  CHECK(e2e.seq == 2u);
  CHECK(runSync());
  CHECK(e2e.appliedSeq == 2u && e2e.appliedOk);
  CHECK(rb[0].code == 1500u && rb[1].code == 1500u);
  // Subsequent same-code micro-ramp requests are coalesced with zero further syncs.
  hw.writes.clear();
  CHECK(!e2e.updateRequest(false, 1500u, false));
  CHECK(e2e.seq == 2u && hw.writes.empty());
}

int main()
{
  testSleepForcesOffEvenWithLitDisplayPower();
  testDarkWakeStaysOffThenDisplayOnRestores();
  testRetryAndFailureReporting();
  testConcurrentSequenceCoalescing();
  testRequestDeduplication();
  if (gFailures) {
    std::fprintf(stderr, "erhai-backlight: %u failures in %u checks\n", gFailures, gChecks);
    return 1;
  }
  std::printf("erhai-backlight: ok (%u checks, 0 failures)\n", gChecks);
  return 0;
}
