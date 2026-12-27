// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of Sm8750Dpu B1d and M4 (DpuPcc.h and DpuNightShift.h):
//   - macOS's fixed matrix: S31.32 words, both sign conventions, the +-4 limit, rounding to Q16.16;
//   - the matrix product, the linear-to-encoded gain table against pow(x, 1 / 2.2), the diagonal kept exact, others flagged;
//   - the PCC's S3.15 words: rounding, saturation, negative coefficients clamped unless allowed;
//   - the stores on the register model: both DSPPs of the path identical, enable, CTL_DSPP0/1_FLUSH bit 4, CTL_FLUSH bit 29,
//     latched at the next frame, read back, nothing else written; the survey's decoder reads the words back as written;
//   - what macOS has set: one matrix per function, their product, the identity clearing a slot, the gamma fit (scaled ramps =
//     a diagonal; curves, non-monotonic or empty tables refused).
//   c++ -std=c++20 -Wall -Wextra -Werror -I.. dpu_pcc_host.cpp -o /tmp/dpu_pcc_host && /tmp/dpu_pcc_host
#include "DpuPcc.h"
#include "DpuNightShift.h"
#include "dpu_model.h"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

using namespace sm8750dpu;
using namespace sm8750dpu::pcc;
static int failures;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

static uint64_t s3132(double v)   // two's complement
{
  return uint64_t(int64_t(std::llround(v * 4294967296.0)));
}
static uint64_t signMagnitude(double v)
{
  const uint64_t m = uint64_t(std::llround(std::fabs(v) * 4294967296.0));
  return v < 0 ? m | (1ull << 63) : m;
}

static void testDecode()
{
  uint64_t raw[9] = {1ull << 32, 0, 0, 0, 1ull << 32, 0, 0, 0, 1ull << 32};
  Decoded d = decodeS3132(raw);
  CHECK(d.ok && isIdentity(d.m));
  raw[4] = s3132(0.5);
  raw[8] = s3132(0.45);
  d = decodeS3132(raw);
  CHECK(d.ok && d.m.m[1][1] == 32768 && d.m.m[2][2] == 29491 && isDiagonal(d.m));   // 0.45 * 65536 = 29491.2
  raw[1] = s3132(-0.25);                          // output R from input G, two's complement
  raw[5] = signMagnitude(-0.125);                 // output G from input B, sign-magnitude (DRM's CTM)
  d = decodeS3132(raw);
  CHECK(d.ok && d.m.m[0][1] == -16384 && d.m.m[1][2] == -8192 && d.negativeTwos == 1 && d.negativeSignMagnitude == 1);
  CHECK(!isDiagonal(d.m));
  raw[1] = s3132(4.0);
  CHECK(decodeS3132(raw).ok);                     // exactly 4.0 is in range
  raw[1] = s3132(4.5);
  CHECK(!decodeS3132(raw).ok);
  raw[1] = s3132(-4.5);
  CHECK(!decodeS3132(raw).ok);
  raw[1] = 0x8000000500000000ull;                 // -5 sign-magnitude
  CHECK(!decodeS3132(raw).ok);
  raw[1] = 0x7fffffffffffffffull;
  CHECK(!decodeS3132(raw).ok);
  raw[1] = 0x8000;                                // half a Q16.16 step: rounds up
  CHECK(decodeS3132(raw).ok && decodeS3132(raw).m.m[0][1] == 1);
  raw[1] = 0x7fff;
  CHECK(decodeS3132(raw).m.m[0][1] == 0);
  raw[1] = 1ull << 63;                            // -0 in sign-magnitude
  CHECK(decodeS3132(raw).ok && decodeS3132(raw).m.m[0][1] == 0);
  const uint64_t invalidWords[] = {kS3132Limit + 1, 0ull - kS3132Limit - 1,
                                   0x7ff8000000000000ull, 0xfff8000000000000ull};
  for (uint64_t invalid : invalidWords) {
    raw[1] = invalid;
    CHECK(!decodeS3132(raw).ok);
  }
}

static void testMath()
{
  const Matrix a = diagonal(kOne, fromMilli(730), fromMilli(450)), b = diagonal(fromMilli(500), kOne, fromMilli(500));
  const Matrix ab = multiply(a, b);
  CHECK(std::abs(ab.m[0][0] - fromMilli(500)) <= 1 && std::abs(ab.m[2][2] - fromMilli(225)) <= 1 && isDiagonal(ab));
  CHECK(same(multiply(identity(), a), a) && same(multiply(a, identity()), a));
  Matrix p{{{kOne, kOne / 2, 0}, {0, kOne, 0}, {0, 0, kOne}}}, q{{{kOne, 0, 0}, {kOne / 4, kOne, 0}, {0, 0, 2 * kOne}}};
  const Matrix pq = multiply(p, q);   // [[1.125, .5, 0], [.25, 1, 0], [0, 0, 2]]
  CHECK(pq.m[0][0] == kOne + kOne / 8 && pq.m[0][1] == kOne / 2 && pq.m[1][0] == kOne / 4 && pq.m[2][2] == 2 * kOne);
  CHECK(milli(fromMilli(730)) == 730 && milli(-kOne / 2) == -500);
  // the gain table: pow(d, 1/2.2), monotonic, ends exact
  CHECK(encodeGain(0) == 0 && encodeGain(kOne) == kOne && encodeGain(kOne / 2) == 47824 && encodeGain(-5) == 0);
  CHECK(encodeGain(2 * kOne) == 2 * kOne);   // a gain above 1 is not a white-point reduction: kept
  int32_t last = -1;
  double worst = 0;
  for (int32_t d = 0; d <= kOne; d += 37) {
    const int32_t e = encodeGain(d);
    CHECK(e >= last);
    last = e;
    if (d >= kOne / 50) {
      const double want = std::pow(double(d) / kOne, 1 / 2.2), got = double(e) / kOne;
      worst = std::fmax(worst, std::fabs(got - want) / want);
    }
  }
  CHECK(worst < 0.005);
  // a Night Shift diagonal, linear 1.0 / 0.73 / 0.45 -> encoded 1.0 / 0.867 / 0.696, exact
  const Matrix e = encode(diagonal(kOne, fromMilli(730), fromMilli(450)));
  CHECK(e.m[0][0] == kOne && std::abs(milli(e.m[1][1]) - 867) <= 1 && std::abs(milli(e.m[2][2]) - 696) <= 1);
  CHECK(same(encode(p), p) && same(encode(identity()), identity()));   // rows that sum to 1 or more
  // Near-unity Bradford ramp (t = 0.05 of harmony toward identity, max |offdiag| <= kOne / 256): must not snap
  // to diagonal and drop off-diagonals (which would dip gray red below 1.000).
  Matrix tinyOff{{{kOne - fromMilli(3) - fromMilli(1), fromMilli(3), fromMilli(1)},
                  {0, fromMilli(992), 0},
                  {0, -fromMilli(1), fromMilli(986)}}};
  const Matrix tinyEnc = encode(tinyOff);
  CHECK(tinyEnc.m[0][1] == fromMilli(3));
  CHECK(tinyEnc.m[0][0] + tinyEnc.m[0][1] + tinyEnc.m[0][2] == kOne);
  // Grayscale (row sums = 1.0) passes through unchanged; grayscale composed with a warm white point keeps all
  // three rows proportional (warm gray) at exact gamma-2.2 encoded white-point ratios.
  const Matrix gray{{{fromMilli(213), fromMilli(715), fromMilli(72)},
                     {fromMilli(213), fromMilli(715), fromMilli(72)},
                     {fromMilli(213), fromMilli(715), fromMilli(72)}}};
  CHECK(same(encode(gray), gray));
  const Matrix warmGray = multiply(diagonal(kOne, fromMilli(700), fromMilli(400)), gray);
  const Matrix warmGrayEnc = encode(warmGray);
  CHECK(std::abs((warmGrayEnc.m[0][0] + warmGrayEnc.m[0][1] + warmGrayEnc.m[0][2]) - kOne) <= 2);
  CHECK(std::abs((warmGrayEnc.m[1][0] + warmGrayEnc.m[1][1] + warmGrayEnc.m[1][2]) - encodeGain(fromMilli(700))) <= 2);
  CHECK(std::abs((warmGrayEnc.m[2][0] + warmGrayEnc.m[2][1] + warmGrayEnc.m[2][2]) - encodeGain(fromMilli(400))) <= 2);
  for (unsigned c = 0; c < 3; ++c) {
    CHECK(std::abs(milli(warmGrayEnc.m[1][c]) - int32_t(std::lround(milli(gray.m[1][c]) * std::pow(0.7, 1.0 / 2.2)))) <= 1);
    CHECK(std::abs(milli(warmGrayEnc.m[2][c]) - int32_t(std::lround(milli(gray.m[2][c]) * std::pow(0.4, 1.0 / 2.2)))) <= 1);
  }
  // Near-unity row with negative off-diagonals scales cleanly (gray sum exact, slight >1.0 diagonal).
  const Matrix nearOneNeg{{{kOne, 0, 0}, {0, kOne, 0}, {-fromMilli(5), -fromMilli(15), fromMilli(990)}}};
  const Matrix nearOneNegEnc = encode(nearOneNeg);
  CHECK(std::abs((nearOneNegEnc.m[2][0] + nearOneNegEnc.m[2][1] + nearOneNegEnc.m[2][2]) - encodeGain(fromMilli(970))) <= 2);
  CHECK(nearOneNegEnc.m[2][2] > kOne && nearOneNegEnc.m[2][2] < fromMilli(1010));
}

static void testWords()
{
  Words w = pccWords(identity(), false);
  CHECK(w.w[0][0] == 0x8000 && w.w[1][1] == 0x8000 && w.w[2][2] == 0x8000 && w.w[0][1] == 0 && w.w[2][0] == 0);
  CHECK(w.clampedNegative == 0 && w.saturated == 0);
  w = pccWords(diagonal(kOne / 2, 3, 4 * kOne), false);
  CHECK(w.w[0][0] == 0x4000 && w.w[1][1] == 2 && w.w[2][2] == 0x1ffff && w.saturated == 1);   // 3/2 rounds to 2; 4.0 saturates
  Matrix n = identity();
  n.m[0][1] = -kOne / 2;
  w = pccWords(n, false);
  CHECK(w.w[0][1] == 0 && w.clampedNegative == 1);
  w = pccWords(n, true);
  CHECK(w.w[0][1] == 0x3c000 && w.clampedNegative == 0 && pccMilli(w.w[0][1]) == -500);
  n.m[0][1] = -8 * kOne;
  CHECK(pccWords(n, true).w[0][1] == 0x20000 && pccWords(n, true).saturated == 1);
  w = pccWords(diagonal(INT32_MAX, INT32_MIN, -1), true);
  CHECK(w.w[0][0] == 0x1ffff && w.w[1][1] == 0x20000 && w.w[2][2] == 0x3ffff && w.saturated == 2);

  const Matrix minRow{{{INT32_MIN, INT32_MIN, INT32_MIN}, {}, {}}};
  const Matrix extremes{{{INT32_MIN, INT32_MAX, INT32_MAX},
                         {INT32_MIN, INT32_MAX, 1},
                         {INT32_MAX, INT32_MAX, INT32_MIN}}};
  const Matrix product = multiply(minRow, extremes);
  CHECK(product.m[0][0] == 8 * kOne && product.m[0][1] == -8 * kOne && product.m[0][2] == 0);
  const Matrix rounded = multiply(diagonal(1, -1, 1), diagonal(kOne / 2, kOne / 2, kOne / 2 - 1));
  CHECK(same(rounded, diagonal(1, -1, 0)));
  Matrix extremeCrossTerm = identity();
  extremeCrossTerm.m[0][1] = INT32_MIN;
  CHECK(!isDiagonal(extremeCrossTerm, INT32_MIN));
  CHECK(same(multiply(identity(), identity(), INT32_MIN), Matrix{}));
}

static void testApply()
{
  model::Dpu m;
  m.sleepMs(3);
  const LivePath p = readPath(m);
  CHECK(p.ok && p.dspps == 0x3);
  const size_t before = m.stores.size();
  Apply a = apply(m, p, identity(), false);
  CHECK(a.ok && a.refused == 0 && a.dspps == 0x3 && a.latchUs >= 0 && a.latchUs < 9000);
  CHECK(m.stores.size() - before == 2 * 10 + 3 && a.stores == 23);
  for (unsigned d = 0; d < 2; ++d) {
    CHECK(m.pccActive[d][0] == 1 && m.pccActive[d][0x10 / 4] == 0x8000 && m.pccActive[d][0x20 / 4] == 0x8000 &&
          m.pccActive[d][0x30 / 4] == 0x8000 && m.pccActive[d][0x14 / 4] == 0);
    CHECK(m.pccActive[d][1] == 0 && m.pccActive[d][2] == 0 && m.pccActive[d][3] == 0);   // the constants are not written
  }
  CHECK(m.storesTo(pccReg(2, 0)) == 0 && m.storesTo(pccReg(3, 0x10)) == 0);             // DSPP2/3 untouched
  CHECK(m.firstStore(ctlReg(0, kCtlDspp0Flush), kDsppFlushPcc) >= 0 && m.firstStore(ctlReg(0, kCtlDspp0Flush + 4), kDsppFlushPcc) >= 0);
  CHECK(m.firstStore(ctlReg(0, kCtlFlush), kFlushDspp) > m.firstStore(ctlReg(0, kCtlDspp0Flush + 4), kDsppFlushPcc));
  CHECK(m.firstStore(pccReg(0, 0), 1) > m.firstStore(pccReg(0, 0x30), 0x8000));   // the matrix before the enable
  // a warm white point with an off-diagonal term: both halves the same, read back by the survey's decoder as written
  Matrix warm = diagonal(kOne, fromMilli(867), fromMilli(696));
  warm.m[0][1] = kOne / 8;
  a = apply(m, p, warm, false);
  CHECK(a.ok);
  for (unsigned d = 0; d < 2; ++d) {
    DsppRegs r{};
    for (unsigned k = 0; k < 13; ++k) r.pcc[k] = m.pccActive[d][k];
    const PccView v = viewPcc(r);
    CHECK(v.enabled && !v.identity && v.m[0][0] == 1000 && v.m[0][1] == 125 && v.m[1][0] == 0 && v.m[1][1] == 867 && v.m[2][2] == 696);
  }
  CHECK(std::memcmp(m.pccActive[0], m.pccActive[1], sizeof m.pccActive[0]) == 0);
  CHECK(m.glitches == 0 && m.refused.empty());
  CHECK(!m.anyStoreIn(kTlmm, 0x200000) && !m.anyStoreIn(kDsi[0], 0x3000) && !m.anyStoreIn(kMdp + kIntfBase, 0x4000));
  {   // engines stopped: the flush cannot latch (the caller keeps the matrix for the wake)
    model::Dpu s;
    s.sleepMs(2);
    const LivePath q = readPath(s);
    s.wr(intfReg(1, kIntfEn), 0);
    s.wr(intfReg(2, kIntfEn), 0);
    s.sleepMs(20);
    const Apply b = apply(s, q, identity(), false);
    CHECK(!b.ok && std::strstr(b.why, "bit 29"));
    s.wr(intfReg(1, kIntfEn), 1);   // the start latches what was pending
    s.wr(intfReg(2, kIntfEn), 1);
    CHECK(s.pccActive[0][0] == 1 && s.ctlFlush == 0);
  }
  {   // a path whose LMs have no DSPP: refused, nothing written
    model::Dpu s;
    s.regs[ctlReg(0, kCtlLayerActive)] = 0x30;   // LM4 + LM5
    s.sleepMs(2);
    const LivePath q = readPath(s);
    CHECK(q.ok && q.dspps == 0);
    const Apply b = apply(s, q, identity(), false);
    CHECK(!b.ok && s.stores.empty());
  }
  {   // LM2 + LM3: DSPP2 + DSPP3
    model::Dpu s;
    s.regs[ctlReg(0, kCtlLayerActive)] = 0xc;
    s.sleepMs(2);
    const LivePath q = readPath(s);
    CHECK(q.dspps == 0xc && apply(s, q, identity(), false).ok && s.storesTo(pccReg(2, 0)) == 1 && s.storesTo(pccReg(0, 0)) == 0);
  }
}

struct ReadbackFault : model::Dpu {
  bool corruptOnce = false;
  uint32_t rd(uint64_t at)
  {
    const uint32_t value = model::Dpu::rd(at);
    if (corruptOnce && at == pccReg(1, 0x1c)) {
      corruptOnce = false;
      return value ^ 1;
    }
    return value;
  }
};

static void testNightShift()
{
  uint64_t warm[9] = {s3132(1), s3132(0.125), 0, s3132(-0.25), s3132(0.75), 0, 0, 0, s3132(0.5)};
  const uint64_t unity[9] = {s3132(1), 0, 0, 0, s3132(1), 0, 0, 0, s3132(1)};
  const uint64_t blank[9] = {};
  NightShift state;
  CHECK(state.neutral());
  CHECK(state.setMatrix(unity) == NightShift::Input::accepted && state.neutral());
  const Matrix neutral = state.corrected();
  CHECK(neutral.m[0][0] == kOne && neutral.m[1][1] == kOne && neutral.m[2][2] == kOne);
  std::puts("Night Shift neutral gains: 1000 1000 1000");
  CHECK(state.setMatrix(warm) == NightShift::Input::accepted && !state.neutral());
  CHECK(state.corrected().m[1][0] == -23912 && state.corrected().m[0][1] == kOne / 8 && state.corrected().m[2][2] == 47824);
  warm[3] = signMagnitude(-0.25);
  CHECK(state.setMatrix(warm) == NightShift::Input::invalid && state.corrected().m[1][0] == -23912);
  warm[3] = s3132(-0.25);
  CHECK(state.setMatrix(blank) == NightShift::Input::blank && state.corrected().m[1][0] == -23912);

  const auto words = pccWords(diagonal(-4 * kOne, 0, 4 * kOne), true);
  CHECK(words.w[0][0] == 0x20000 && words.w[2][2] == 0x1ffff && words.saturated == 1);

  ReadbackFault io;
  io.pccShadow[0][4] = io.pccActive[0][4] = 0x1234;   // disabled firmware state with different dormant coefficients
  io.pccShadow[1][4] = io.pccActive[1][4] = 0x5678;
  const LivePath path = readPath(io);
  PanelPcc base;
  CHECK(capturePanelPcc(io, path, base) && io.stores.empty());
  PanelPcc last = base;
  PanelPcc wanted = nightShiftPrograms(base, state);
  io.corruptOnce = true;
  auto update = updateNightShift(io, path, wanted, last, false);
  CHECK(update.attempted && !update.result.ok && update.restored && same(last, base));
  CHECK(io.pccActive[0][4] == 0x1234 && io.pccActive[1][4] == 0x5678);
  const unsigned flushes = io.storesTo(ctlReg(0, kCtlFlush));
  update = updateNightShift(io, path, wanted, last, false);
  CHECK(update.result.ok && update.result.stores == 23 && same(last, wanted));
  CHECK(io.storesTo(ctlReg(0, kCtlFlush)) == flushes + 1);
  CHECK(io.storesTo(pccReg(2, 0)) == 0 && io.storesTo(pccReg(3, 0)) == 0);
  for (unsigned d = 0; d < 2; ++d) {
    const uint32_t *pcc = io.pccActive[d];
    CHECK(pcc[0] == 1 && pcc[4] == 0x8000 && pcc[7] == 0x1000);
    CHECK(pcc[5] == 0x3d14c && pcc[8] == 0x8c1c && pcc[12] == 0x5d68);
  }

  // A slider operation with no callbacks leaves the last colour in place. A repeat also needs no stores.
  CHECK(!updateNightShift(io, path, nightShiftPrograms(base, state), last, false).attempted);
  state.setCorrection(kOne);
  CHECK(!updateNightShift(io, path, nightShiftPrograms(base, state), last, false).attempted);
  CHECK(state.setMatrix(warm) == NightShift::Input::accepted);
  CHECK(!updateNightShift(io, path, nightShiftPrograms(base, state), last, false).attempted);
  // Slot 314 alone updates the existing matrix. A later slot 309 update uses the retained correction.
  state.setCorrection(kOne / 2);
  CHECK(updateNightShift(io, path, nightShiftPrograms(base, state), last, false).result.ok);
  CHECK(io.pccActive[0][4] == 0x4000 && io.pccActive[1][5] == 0x3e8a6);
  warm[8] = s3132(0.75);
  CHECK(state.setMatrix(warm) == NightShift::Input::accepted);
  wanted = nightShiftPrograms(base, state);
  CHECK(updateNightShift(io, path, wanted, last, false).result.ok && io.pccActive[1][12] == 0x3828);

  // Power blanking keeps the colour. Both wake and mode-set replay it after a hardware reset.
  CHECK(state.setMatrix(blank) == NightShift::Input::blank);
  for (unsigned event = 0; event < 2; ++event) {
    for (unsigned d = 0; d < 2; ++d) io.pccShadow[d][0] = io.pccActive[d][0] = 0;
    CHECK(updateNightShift(io, path, nightShiftPrograms(base, state), last, true).result.ok);
    CHECK(io.pccActive[0][0] == 1 && io.pccActive[1][12] == 0x3828);
  }
  CHECK(state.setMatrix(unity) == NightShift::Input::accepted && state.neutral());
  CHECK(updateNightShift(io, path, nightShiftPrograms(base, state), last, false).result.ok && same(last, base));
  CHECK(io.pccActive[0][0] == 0 && io.pccActive[1][0] == 0);
  CHECK(io.pccActive[0][4] == 0x1234 && io.pccActive[1][4] == 0x5678);

  // An enabled base keeps its matrix when Night Shift is off. Active colour composes with the base.
  base.dspp[0] = {pccWords(diagonal(kOne / 2, kOne, kOne), true), true};
  base.dspp[0].words.w[2][0] = 0x3e000;   // firmware blue from red = -0.25
  CHECK(nightShiftPrograms(base, state).dspp[0].words.w[0][0] == 0x4000);
  CHECK(state.setMatrix(warm) == NightShift::Input::accepted);
  CHECK(nightShiftPrograms(base, state).dspp[0].words.w[0][1] == 0x0800);
  CHECK(nightShiftPrograms(base, state).dspp[0].words.w[2][1] == 0x3fc00);
  state.setCorrection(6 * kOne);
  CHECK(nightShiftPrograms(base, state).dspp[0].words.w[0][0] == 0x18000);
  state.setCorrection(UINT32_MAX);
  CHECK(state.corrected().m[0][0] == 4 * kOne && state.corrected().m[1][0] == -4 * kOne);
  state.setCorrection(0);
  CHECK(same(state.corrected(), Matrix{}) && !state.neutral());
  CHECK(state.setMatrix(blank) == NightShift::Input::blank && !state.neutral());
  CHECK(state.setMatrix(unity) == NightShift::Input::accepted && state.neutral());
  CHECK(same(state.corrected(), identity()));

  model::Dpu enabled;
  const LivePath enabledPath = readPath(enabled);
  CHECK(apply(enabled, enabledPath, identity(), true).ok);
  PanelPcc enabledBase;
  CHECK(capturePanelPcc(enabled, enabledPath, enabledBase));
  PanelPcc enabledLast = enabledBase;
  CHECK(state.setMatrix(warm) == NightShift::Input::accepted);
  CHECK(updateNightShift(enabled, enabledPath, nightShiftPrograms(enabledBase, state), enabledLast, false).result.ok);
  CHECK(state.setMatrix(unity) == NightShift::Input::accepted);
  CHECK(updateNightShift(enabled, enabledPath, nightShiftPrograms(enabledBase, state), enabledLast, false).result.ok);
  for (unsigned d = 0; d < 2; ++d) {
    CHECK(enabled.pccActive[d][0] == 1);
    for (unsigned k = 0; k < 9; ++k)
      CHECK(enabled.pccActive[d][4 + k] == (k % 4 == 0 ? 0x8000u : 0u));
  }

  LivePath incomplete = path;
  incomplete.dspps = 1;
  CHECK(!capturePanelPcc(io, incomplete, base));
  CHECK(!updateNightShift(io, incomplete, wanted, last, true).attempted);
}

static void testNightShiftQuadLm()
{
  const uint64_t warm[9] = {s3132(1), s3132(0.125), 0, s3132(-0.25), s3132(0.75), 0, 0, 0, s3132(0.5)};
  const uint64_t unity[9] = {s3132(1), 0, 0, 0, s3132(1), 0, 0, 0, s3132(1)};
  const uint64_t blank[9] = {};

  // 4-LM quad-pipe panel path (LM0+LM1+LM2+LM3 -> DSPP0..DSPP3, mask 0xf).
  model::Dpu io;
  io.regs[ctlReg(0, kCtlLayerActive)] = 0xf;
  const LivePath path = readPath(io);
  CHECK(path.ok && path.lms == 0xf && path.dspps == 0xf);

  // Distinct bypassed residues across all four DSPPs must survive capture and neutral restore.
  for (unsigned d = 0; d < kDsppCount; ++d)
    io.pccActive[d][4] = io.pccShadow[d][4] = 0x1111u * (d + 1);

  // Non-zero constant offset in a bypassed high DSPP (DSPP3) must refuse capture without mutating an existing baseline.
  io.pccActive[3][2] = io.pccShadow[3][2] = 0x42;
  PanelPcc base;
  base.dspps = 0x3;
  base.dspp[0].enabled = true;
  base.dspp[0].words.w[0][0] = 0x7777;
  const PanelPcc sentinel = base;
  CHECK(!capturePanelPcc(io, path, base) && same(base, sentinel));
  io.pccActive[3][2] = io.pccShadow[3][2] = 0;

  // An active LM without a DSPP (LM4..LM7, e.g. 0x1f -> dspps 0xf != lms 0x1f) must be refused without mutating base.
  {
    model::Dpu partial = io;
    partial.regs[ctlReg(0, kCtlLayerActive)] = 0x1f;
    const LivePath partialPath = readPath(partial);
    CHECK(partialPath.ok && partialPath.lms == 0x1f && partialPath.dspps == 0xf);
    CHECK(!capturePanelPcc(partial, partialPath, base) && same(base, sentinel));
  }

  CHECK(capturePanelPcc(io, path, base));
  PanelPcc last = base;

  NightShift state;
  CHECK(state.setMatrix(unity) == NightShift::Input::accepted && state.neutral());
  CHECK(state.setMatrix(warm) == NightShift::Input::accepted && !state.neutral());
  PanelPcc wanted = nightShiftPrograms(base, state);
  const NightShiftApply first = updateNightShift(io, path, wanted, last, false);
  CHECK(first.attempted && first.result.ok && first.result.dspps == 0xf && io.refused.empty());
  for (unsigned d = 0; d < kDsppCount; ++d) {
    CHECK(io.storesTo(ctlReg(0, kCtlDspp0Flush + 4 * d)) == 1);
    const uint32_t *pcc = io.pccActive[d];
    CHECK(pcc[0] == 1 && pcc[4] == 0x8000 && pcc[7] == 0x1000);
    CHECK(pcc[5] == 0x3d14c && pcc[8] == 0x8c1c && pcc[12] == 0x5d68);
  }

  // Deduplication must detect changes that affect only high DSPPs (DSPP2/DSPP3).
  PanelPcc highOnly = wanted;
  highOnly.dspp[3].words.w[2][2] = 0x3000;
  CHECK(!same(highOnly, last));
  const NightShiftApply highUpdate = updateNightShift(io, path, highOnly, last, false);
  CHECK(highUpdate.attempted && highUpdate.result.ok && io.pccActive[3][12] == 0x3000);

  // Topology mismatch between two individually valid paths (0xf -> 0x3 via real readPath) writes nothing.
  {
    model::Dpu dual = io;
    dual.regs[ctlReg(0, kCtlLayerActive)] = 0x3;
    const LivePath dualPath = readPath(dual);
    CHECK(dualPath.ok && dualPath.lms == 0x3 && dualPath.dspps == 0x3);
    const size_t storesBefore = dual.stores.size();
    CHECK(!updateNightShift(dual, dualPath, wanted, last, true).attempted);
    CHECK(dual.stores.size() == storesBefore);
  }

  // Dropped store on DSPP3 must fail readback and restore all four DSPPs to the previous programmed state.
  PanelPcc next = highOnly;
  for (unsigned d = 0; d < kDsppCount; ++d) next.dspp[d].words.w[2][2] = 0x5000;
  io.dropStore = pccReg(3, 0x30);
  io.dropValue = 0x5000;
  io.dropCount = 1;
  const NightShiftApply fail = updateNightShift(io, path, next, last, false);
  CHECK(fail.attempted && !fail.result.ok && fail.restored && same(last, highOnly));
  CHECK(io.pccActive[0][12] == 0x5d68 && io.pccActive[1][12] == 0x5d68 && io.pccActive[2][12] == 0x5d68 &&
        io.pccActive[3][12] == 0x3000);

  // Brightness correction, blanking, wake/mode replay across all four DSPPs, and neutral restore.
  state.setCorrection(kOne / 2);
  wanted = nightShiftPrograms(base, state);
  CHECK(updateNightShift(io, path, wanted, last, false).result.ok);
  for (unsigned d = 0; d < kDsppCount; ++d)
    CHECK(io.pccActive[d][4] == 0x4000 && io.pccActive[d][5] == 0x3e8a6 && io.pccActive[d][12] == 0x2eb4);

  CHECK(state.setMatrix(blank) == NightShift::Input::blank);
  for (unsigned d = 0; d < kDsppCount; ++d) io.pccShadow[d][0] = io.pccActive[d][0] = 0;
  CHECK(updateNightShift(io, path, nightShiftPrograms(base, state), last, true).result.ok);
  for (unsigned d = 0; d < kDsppCount; ++d)
    CHECK(io.pccActive[d][0] == 1 && io.pccActive[d][12] == 0x2eb4);

  CHECK(state.setMatrix(unity) == NightShift::Input::accepted && state.neutral());
  CHECK(updateNightShift(io, path, nightShiftPrograms(base, state), last, false).result.ok && same(last, base));
  for (unsigned d = 0; d < kDsppCount; ++d)
    CHECK(io.pccActive[d][0] == 0 && io.pccActive[d][4] == 0x1111u * (d + 1));
}

static void testNightShiftRegisterWords()
{
  // y12q qual2. #1 has seven intact S31.32 words. The last two use the exact
  // magnitudes from the matching PCC snapshot, lifted back to S31.32.
  const uint64_t first[9] = {
    0x00000000e93fd100, 0x00000000135c95a0, 0x0000000003639998,
    0xffffffffff149e71, 0x00000000d906a900, 0x0000000000719d4f,
    0xfffffffffe28c2ca, 0xfffffffff94e0000, 0x00000000b7520000,
  };
  // The stronger post-login sample is reconstructed from both DSPPs' read-back
  // at PCC precision, undoing y12q's sign-magnitude packing.
  const uint64_t stronger[9] = {
    0x00000000a6920000, 0x000000004fb20000, 0x0000000009bc0000,
    0xfffffffffc2a0000, 0x0000000061aa0000, 0x0000000000ce0000,
    0xfffffffffb600000, 0xfffffffff1860000, 0x00000000224a0000,
  };
  const uint64_t unity[9] = {1ull << 32, 0, 0, 0, 1ull << 32, 0, 0, 0, 1ull << 32};
  const uint32_t identityWords[9] = {0x8000, 0, 0, 0, 0x8000, 0, 0, 0, 0x8000};
  // Physical order +0x10..+0x30, independent of kPccCoef: expected S3.15 words after gamma-2.2 row-sum encoding.
  const uint32_t firstWords[9] = {
    0x074a0, 0x3ff7f, 0x3fede, 0x009af, 0x076e3, 0x3fbe0, 0x001b2, 0x0003f, 0x070df,
  };
  const uint32_t strongerWords[9] = {
    0x05349, 0x3fcb3, 0x3f534, 0x027d9, 0x05409, 0x3de37, 0x004de, 0x000b2, 0x05007,
  };
  const uint32_t oldWords[9] = {
    0x05349, 0x027d9, 0x004de, 0x201eb, 0x030d5, 0x00067, 0x20250, 0x2073d, 0x01125,
  };
  auto grey = [](const uint32_t (&regs)[9], unsigned output) {
    return pccSignedQ15(regs[output]) + pccSignedQ15(regs[output + 3]) + pccSignedQ15(regs[output + 6]);
  };
  CHECK(grey(oldWords, 0) < 0 && grey(oldWords, 1) < 0 && grey(oldWords, 2) > 0);

  model::Dpu io;
  const LivePath path = readPath(io);
  for (unsigned d = 0; d < 2; ++d) {
    io.pccActive[d][0] = io.pccShadow[d][0] = 1;
    for (unsigned k = 0; k < 9; ++k)
      io.pccActive[d][4 + k] = io.pccShadow[d][4 + k] = identityWords[k];
  }
  PanelPcc base;
  CHECK(capturePanelPcc(io, path, base));
  PanelPcc last = base;
  NightShift state;
  CHECK(state.setMatrix(unity) == NightShift::Input::accepted);   // neutral boot reference for the serialization fixtures
  const struct {
    const uint64_t (&raw)[9];
    const uint32_t (&regs)[9];
  } cases[] = {{first, firstWords}, {stronger, strongerWords}, {unity, identityWords}};
  for (const auto &fixture : cases) {
    CHECK(state.setMatrix(fixture.raw) == NightShift::Input::accepted);
    state.setCorrection(0x10000);   // the logged slot 314 value
    const PanelPcc wanted = nightShiftPrograms(base, state);
    const NightShiftApply update = updateNightShift(io, path, wanted, last, false);
    CHECK(update.attempted && update.result.ok);
    for (unsigned d = 0; d < 2; ++d) {
      CHECK(update.result.enable[d] == 1);
      for (unsigned k = 0; k < 9; ++k) {
        CHECK(io.pccActive[d][4 + k] == fixture.regs[k]);
        CHECK(update.result.readback[d][k % 3][k / 3] == fixture.regs[k]);
      }
    }
    CHECK(fixture.regs[0] >= fixture.regs[8]);   // red gain >= blue gain
    CHECK(grey(fixture.regs, 0) >= grey(fixture.regs, 1) && grey(fixture.regs, 1) >= grey(fixture.regs, 2));
    CHECK(grey(fixture.regs, 2) > 0);
  }
  CHECK(state.neutral() && same(last, base));
}

static void testNightShiftBootReference(const char *outputDirectory)
{
  // OPD2413 (v0.15.0 / macOS 27.3, issue #592) live location-9 captures:
  // corebrightnessd enables True Tone (Harmony) during LoginWindow boot, ramping from
  // identity to harmony (~[911 76 13 | -4 848 2 | -7 -26 716]). When True Tone and Night
  // Shift are both OFF, macOS sends exact identity.
  const uint64_t call1[9] = {
    0x00000000f6db2800, 0x0000000007cbebe0, 0x000000000158ecb0,
    0xffffffffffa12bf2, 0x00000000f0508300, 0x00000000002caccf,
    0xffffffffff4559e8, s3132(-0.010), s3132(0.887),
  };
  const uint64_t harmony[9] = {
    0xe93ec600, 0x135d7980, 0x0363c088,
    0xffffffffff1493b5, 0xd904d800, 0x0071a262,
    0xfffffffffe28adb0, 0xfffffffff94e0000, 0xb74e0000,
  };
  const uint64_t nearUnity[9] = {
    0x00000000fe566f00, 0x00000000016be5d6, 0x00000000003dab7f,
    0xffffffffffeeb65d, 0x00000000fd248500, 0x000000000007db81,
    0xffffffffffded2e6, s3132(-0.002), s3132(0.980),
  };
  const uint64_t half[9] = {
    0xc5fa0000, 0x322c0000, 0x07dc0000,
    0xfffffffffd9a0000, 0x9b780000, 0x00ee0000,
    0xfffffffffbe00000, 0xfffffffff1860000, 0x54a60000,
  };
  const uint64_t warm[9] = {
    0xa69c0000, 0x4fa80000, 0x09bc0000,
    0xfffffffffc2a0000, 0x61be0000, 0x00ce0000,
    0xfffffffffb600000, 0xfffffffff1840000, 0x22540000,
  };
  const uint64_t unity[9] = {1ull << 32, 0, 0, 0, 1ull << 32, 0, 0, 0, 1ull << 32};
  const uint64_t blank[9] = {};
  const uint64_t outOfRange[9] = {s3132(5.0), 0, 0, 0, s3132(1), 0, 0, 0, s3132(1)};

  auto gray = [](const model::Dpu &io, unsigned d, unsigned output) {
    if (!(io.pccActive[d][0] & 1u)) return 1.0;
    const auto *regs = io.pccActive[d] + 4;
    return (pccSignedQ15(regs[output]) + pccSignedQ15(regs[output + 3]) + pccSignedQ15(regs[output + 6])) / 32768.0;
  };
  auto expectedGray = [](const uint64_t (&raw)[9], unsigned output) {
    const Matrix m = decodeS3132(raw, false).m;
    const double linear = (m.m[output][0] + m.m[output][1] + m.m[output][2]) / double(kOne);
    return linear > 0.0 && linear < 1.0 ? std::pow(linear, 1.0 / 2.2) : linear;
  };

  model::Dpu io;
  const LivePath path = readPath(io);
  PanelPcc base;
  CHECK(capturePanelPcc(io, path, base));
  PanelPcc last = base;
  NightShift state;

  // Blanking and out-of-range inputs are refused without changing neutral state.
  CHECK(state.setMatrix(blank) == NightShift::Input::blank && state.neutral());
  CHECK(state.setMatrix(outOfRange) == NightShift::Input::invalid && state.neutral());
  CHECK(!updateNightShift(io, path, nightShiftPrograms(base, state), last, false).attempted && io.stores.empty());

  // OPD2413 boot mid-ramp -> True Tone ON (harmony) -> ramping OFF (nearUnity) -> OFF (unity),
  // then True Tone ON (harmony), Night Shift half/warm, and back to OFF (unity).
  const struct {
    const char *name;
    const uint64_t (&raw)[9];
    bool neutral;
  } cases[] = {
    {"boot-mid", call1, false},
    {"harmony", harmony, false},
    {"near-unity", nearUnity, false},
    {"off", unity, true},
    {"harmony-on", harmony, false},
    {"half", half, false},
    {"warm", warm, false},
    {"off-again", unity, true},
  };
  for (const auto &fixture : cases) {
    CHECK(state.setMatrix(fixture.raw) == NightShift::Input::accepted);
    CHECK(state.neutral() == fixture.neutral);
    state.setCorrection(kOne);   // every observed slot 314 correction is unity
    CHECK(updateNightShift(io, path, nightShiftPrograms(base, state), last, false).result.ok);
    FILE *snapshot = nullptr;
    if (outputDirectory) {
      char filename[1024];
      std::snprintf(filename, sizeof filename, "%s/ns-%s-dpu.txt", outputDirectory, fixture.name);
      snapshot = std::fopen(filename, "w");
      CHECK(snapshot);
    }
    for (unsigned d = 0; d < 2; ++d) {
      const double r = gray(io, d, 0), g = gray(io, d, 1), b = gray(io, d, 2);
      for (unsigned o = 0; o < 3; ++o) {
        const double exp = expectedGray(fixture.raw, o);
        CHECK(std::abs(gray(io, d, o) - exp) < .002);
        // No cold-blue overshoot above 1.0 relative to the neutral base.
        CHECK(gray(io, d, o) <= 1.002);
      }
      if (fixture.neutral) CHECK(io.pccActive[d][0] == 0 && same(last, base));
      else CHECK(r >= g && g >= b && r >= .99);
      if (snapshot) {
        std::fprintf(snapshot, "dspp%u: pcc en %08x c", d, io.pccActive[d][0]);
        for (unsigned k = 0; k < 9; ++k) std::fprintf(snapshot, "%s %08x", k && k % 3 == 0 ? " |" : "", io.pccActive[d][4 + k]);
        std::fprintf(snapshot, " (+00000000 00000000 00000000); gc en 00000000\n");
      }
      std::printf("ns-direct %s dspp%u gray R %.3f G %.3f B %.3f\n", fixture.name, d, r, g, b);
    }
    if (snapshot) std::fclose(snapshot);
    const PanelPcc beforeReplay = last;
    CHECK(state.setMatrix(blank) == NightShift::Input::blank);
    for (unsigned d = 0; d < 2; ++d) io.pccActive[d][0] = io.pccShadow[d][0] = 0;
    CHECK(updateNightShift(io, path, nightShiftPrograms(base, state), last, true).result.ok && same(last, beforeReplay));
  }

  // Exact nearUnity check: ramping from harmony -> call1 -> nearUnity -> unity stays monotonic with no overshoot > 1.0.
  CHECK(state.setMatrix(harmony) == NightShift::Input::accepted);
  const Matrix mHarmony = state.corrected();
  CHECK(state.setMatrix(call1) == NightShift::Input::accepted);
  const Matrix mCall1 = state.corrected();
  CHECK(state.setMatrix(nearUnity) == NightShift::Input::accepted);
  const Matrix mNear = state.corrected();
  for (unsigned o = 0; o < 3; ++o) {
    CHECK(mHarmony.m[o][o] < mCall1.m[o][o] && mCall1.m[o][o] < mNear.m[o][o]);
    CHECK(mNear.m[o][o] <= kOne);
  }
  CHECK(std::abs(milli(mNear.m[2][2]) - 992) <= 1);
  // An invalid matrix while non-neutral must not disturb the active matrix.
  const uint64_t negOutOfRange[9] = {s3132(-4.5), 0, 0, 0, s3132(1), 0, 0, 0, s3132(1)};
  CHECK(state.setMatrix(negOutOfRange) == NightShift::Input::invalid);
  CHECK(same(state.corrected(), mNear));
  CHECK(state.setMatrix(unity) == NightShift::Input::accepted && state.neutral());

  // Non-diagonal shear, permutation, grayscale+dimming, and maximum valid S31.32 inputs.
  NightShift direct;
  const uint64_t shear[9] = {s3132(1), s3132(.25), s3132(.03125), s3132(-.25), s3132(.71875), s3132(.1875), 0, 0, s3132(.5)};
  CHECK(direct.setMatrix(shear) == NightShift::Input::accepted);
  CHECK(direct.corrected().m[0][1] == kOne / 4 && direct.corrected().m[1][0] == -20616);
  CHECK(direct.corrected().m[1][1] == 59270 && direct.corrected().m[0][2] == kOne / 32 && direct.corrected().m[1][2] == 15462);
  CHECK(direct.corrected().m[2][2] == 47824);
  const uint64_t scaledSwap[9] = {0, s3132(.5), 0, s3132(.75), 0, 0, 0, 0, s3132(1)};
  CHECK(direct.setMatrix(scaledSwap) == NightShift::Input::accepted);
  CHECK(direct.corrected().m[0][1] == 47824 && direct.corrected().m[1][0] == 57503 && direct.corrected().m[2][2] == kOne);
  const uint64_t grayRaw[9] = {s3132(0.2126), s3132(0.7152), s3132(0.0722),
                               s3132(0.2126), s3132(0.7152), s3132(0.0722),
                               s3132(0.2126), s3132(0.7152), s3132(0.0722)};
  const Matrix grayDecoded = decodeS3132(grayRaw, false).m;
  CHECK(direct.setMatrix(grayRaw) == NightShift::Input::accepted);
  direct.setCorrection(kOne / 2);
  const Matrix dimmedGray = direct.corrected();
  for (unsigned o = 0; o < 3; ++o)
    for (unsigned c = 0; c < 3; ++c) {
      CHECK(dimmedGray.m[o][c] == dimmedGray.m[0][c]);
      CHECK(std::abs(dimmedGray.m[o][c] - grayDecoded.m[0][c] / 2) <= 1);
    }
  direct.setCorrection(kOne);
  const uint64_t four[9] = {s3132(4), 0, 0, 0, s3132(4), 0, 0, 0, s3132(4)};
  CHECK(direct.setMatrix(four) == NightShift::Input::accepted);
  CHECK(same(direct.corrected(), diagonal(4 * kOne, 4 * kOne, 4 * kOne)));

  // Independent scalar correction works when it arrives before the first matrix, and unity resets it.
  NightShift pending;
  pending.setCorrection(kOne / 2);
  CHECK(pending.setMatrix(harmony) == NightShift::Input::accepted);
  CHECK(std::abs(milli(pending.corrected().m[0][0]) - milli(decodeS3132(harmony, false).m.m[0][0]) / 2) <= 1);
  CHECK(pending.setMatrix(unity) == NightShift::Input::accepted && pending.neutral());
  CHECK(same(pending.corrected(), identity()));
}

static void testState()
{
  State s;
  bool approximate = true;
  CHECK(isIdentity(s.linear()) && isIdentity(s.pcc(true, &approximate)) && !approximate);
  CHECK(s.setMatrix(2, diagonal(kOne, fromMilli(730), fromMilli(450))));   // Night Shift (say)
  Matrix filter = identity();
  filter.m[1][1] = kOne / 2;
  CHECK(s.setMatrix(5, filter) && s.functions() == ((1u << 2) | (1u << 5)));
  CHECK(std::abs(milli(s.linear().m[1][1]) - 365) <= 1 && milli(s.linear().m[2][2]) == 450);
  const Matrix pc = s.pcc(true, &approximate);
  CHECK(!approximate && std::abs(milli(pc.m[1][1]) - 633) <= 1);   // 0.365 ^ (1 / 2.2)
  CHECK(s.setMatrix(5, identity()) && s.functions() == (1u << 2));
  CHECK(!s.setMatrix(16, filter));
  Matrix grey{{{kOne / 3, kOne / 3, kOne / 3}, {kOne / 3, kOne / 3, kOne / 3}, {kOne / 3, kOne / 3, kOne / 3}}};
  s.setMatrix(7, grey);
  s.pcc(true, &approximate);
  CHECK(approximate);
  s.setMatrix(7, identity());
  s.setMatrix(2, identity());
  s.setGamma(diagonal(kOne, fromMilli(800), fromMilli(500)));
  const Matrix g = s.pcc(true, &approximate);
  CHECK(!approximate && milli(g.m[1][1]) == 800 && milli(g.m[2][2]) == 500);   // the gamma fit is encoded already
}

static std::vector<uint32_t> table(double r, double g, double b, bool curveB = false)
{
  std::vector<uint32_t> t(kGammaWords, 0);
  const double gain[3] = {r, g, b};
  for (unsigned c = 0; c < 3; ++c) {
    t[c * kGammaChannelWords] = 0x100;   // the channel's first word (unknown meaning): ignored
    for (unsigned k = 0; k < kGammaEntries; ++k) {
      double x = double(k) / 255;
      if (curveB && c == 2) x = x * x;
      t[c * kGammaChannelWords + 1 + k] = uint32_t(std::lround(x * gain[c] * 1023));
    }
  }
  return t;
}

static void testGamma()
{
  std::vector<uint32_t> t = table(1.0, 0.8, 0.5);
  GammaFit f = fitGamma(t.data(), unsigned(t.size()));
  CHECK(f.ok && f.reference == 0 && milli(f.m.m[0][0]) == 1000 && std::abs(milli(f.m.m[1][1]) - 800) <= 2 &&
        std::abs(milli(f.m.m[2][2]) - 500) <= 2 && isDiagonal(f.m));
  t = table(0.6, 0.9, 0.3);   // the brightest channel is the reference
  f = fitGamma(t.data(), unsigned(t.size()));
  CHECK(f.ok && f.reference == 1 && milli(f.m.m[1][1]) == 1000 && std::abs(milli(f.m.m[0][0]) - 667) <= 2);
  t = table(1.0, 1.0, 1.0, true);
  f = fitGamma(t.data(), unsigned(t.size()));
  CHECK(!f.ok && std::strstr(f.why, "scaled copies"));
  t = table(1.0, 1.0, 1.0);
  t[1 + 100] = 0;
  CHECK(!fitGamma(t.data(), unsigned(t.size())).ok);   // not monotonic
  t.assign(kGammaWords, 0);
  CHECK(!fitGamma(t.data(), unsigned(t.size())).ok);
  CHECK(!fitGamma(t.data(), 64).ok && !fitGamma(nullptr, kGammaWords).ok);
  t = table(1.0, 1.0, 1.0);
  f = fitGamma(t.data(), unsigned(t.size()));
  CHECK(f.ok && isIdentity(f.m));
}

int main(int argc, char **argv)
{
  testDecode();
  testMath();
  testWords();
  testApply();
  testNightShift();
  testNightShiftQuadLm();
  testNightShiftRegisterWords();
  testNightShiftBootReference(argc == 2 ? argv[1] : nullptr);
  testState();
  testGamma();
  if (failures) {
    std::printf("%d failures\n", failures);
    return 1;
  }
  std::printf("Sm8750Dpu PCC host tests: all passed\n");
  return 0;
}
