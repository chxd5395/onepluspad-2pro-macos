// SPDX-License-Identifier: GPL-2.0-only
// The stream arithmetic of Linux's DisplayPort driver: the pixel clock as a fraction of the PHY's, MSA M/N and the transfer unit.
// From drivers/gpu/drm/msm/dp/dp_ctrl.c, include/drm/drm_fixed.h and lib/math/rational.c in yzddmr6/linux-sm8750@erhai-v1.0.2, for
// 8 bpc RGB; a compressed stream's transfer unit from Qualcomm's msm/dp/dp_panel.c. The results are bit for bit theirs
// (tests/dp_d0_host.cpp).
// Copyright (c) 2012-2020, The Linux Foundation. All rights reserved.
// Copyright 2009 Red Hat Inc. (drm_fixed.h: MIT); Copyright (C) 2009 emlix GmbH; Copyright (C) 2019 Trent Piepho
#pragma once
#include <stdint.h>

namespace sm8750dp {

struct DpFraction {
  uint32_t m = 0, n = 0;   // both 16 bits
};

// rational_best_approximation(parent, clock) with 16-bit terms: the convergent or semi-convergent nearest to clock / parent.
inline DpFraction dpPixelFraction(uint32_t clockKhz, uint32_t parentKhz)
{
  constexpr uint64_t kMax = 0xffff;
  uint64_t n = parentKhz, d = clockKhz, n0 = 0, d1 = 0, n1 = 1, d0 = 1;
  while (d) {
    const uint64_t dp = d, a = n / d;
    d = n % d;
    n = dp;
    const uint64_t n2 = n0 + a * n1, d2 = d0 + a * d1;
    if (n2 > kMax || d2 > kMax) {
      uint64_t t = UINT64_MAX;
      if (d1) t = (kMax - d0) / d1;
      if (n1 && (kMax - n0) / n1 < t) t = (kMax - n0) / n1;
      if (!d1 || 2 * t > a || (2 * t == a && d0 * dp > d1 * d)) {
        n1 = n0 + t * n1;
        d1 = d0 + t * d1;
      }
      break;
    }
    n0 = n1;
    n1 = n2;
    d0 = d1;
    d1 = d2;
  }
  return {uint32_t(d1), uint32_t(n1)};
}

struct DpMvidNvid {
  uint32_t m = 0, n = 0;
};

// msm_dp_ctrl_config_msa: M/N of the pixel clock to the link symbol clock, from the fraction the clock really runs at.
inline DpMvidNvid dpMvidNvid(DpFraction f, uint32_t rateKhz)
{
  uint32_t m = f.m * 5, n = f.n;
  if (!n) return {};
  if (n < 0x8000) {
    const uint32_t scale = 0x8000 / n;
    m *= scale;
    n *= scale;
  }
  return {m, n * (rateKhz == 810000 ? 3 : rateKhz == 540000 ? 2 : 1)};
}

struct DpTransferUnit {
  uint32_t tu = 0, validBoundary = 0, validBoundary2 = 0;   // the registers' words
};

namespace dp_tu_detail {

constexpr int64_t kOne = int64_t{1} << 32;
constexpr int64_t whole(int64_t a) { return a * kOne; }
constexpr int toInt(int64_t a) { return int(a >> 32); }
constexpr int ceilInt(int64_t a) { return a >= 0 ? toInt(a + (kOne - 1)) : toInt(a - (kOne - 1)); }

constexpr unsigned msbset(int64_t a)
{
  const unsigned sign = a < 0;
  for (unsigned shift = 62; shift; --shift)
    if (((a >> shift) & 1) != sign) return shift;
  return 0;
}

constexpr int64_t mul(int64_t a, int64_t b)
{
  unsigned shift = msbset(a) + msbset(b);
  if (shift > 61) {
    shift -= 61;
    a >>= (shift >> 1) + (shift & 1);
    b >>= shift >> 1;
  } else {
    shift = 0;
  }
  const int64_t r = a * b;
  return shift > 32 ? int64_t(uint64_t(r) << (shift - 32)) : r >> (32 - shift);
}

constexpr int64_t div(int64_t a, int64_t b)
{
  const unsigned shift = 62 - msbset(a);
  a = int64_t(uint64_t(a) << shift);
  if (shift < 32) b >>= 32 - shift;
  const int64_t r = a / b;
  return shift > 32 ? r >> (shift - 32) : r;
}

constexpr int64_t fraction(uint32_t a, uint32_t b)
{
  uint64_t r = a / b, rem = a % b;
  for (unsigned i = 0; i < 32; ++i) {
    rem <<= 1;
    r <<= 1;
    if (rem >= b) {
      r |= 1;
      rem -= b;
    }
  }
  return int64_t(r + ((rem << 1) >= b));
}

// _dp_ctrl_calc_tu and _tu_valid_boundary_calc: a TU size whose average of valid symbols, alternating between a boundary and one
// less, comes closest above the stream's ratio, and the link's start delay that never starves it.
struct Tu {
  int64_t lclk, pclk, width, hblank, symbols;
  int lanes;
  int64_t ratio, originalRatio, err, diffAbs, hbpTime;
  int size = 0, boundary = 0, upper = 0, lower = 0, delay = 0, margin = 0;
  bool moderated = false, evenLegacy = false, evenBruteForce = false, hblankViolated = false, lowerErr = false;

  void boundaryTry(int tuSize, int up, int low)
  {
    const int64_t want = mul(ratio, whole(tuSize)), wantOriginal = mul(originalRatio, whole(tuSize));
    const int next = ceilInt(want);
    const int64_t average = fraction(uint32_t(up * next + low * (next - 1)), uint32_t(up + low));
    const int64_t units = div(symbols, average);
    const int tus = toInt(units) + ((units & 0xffffffff) > 0xfffff000);
    const int64_t left = div(whole(ceilInt(symbols)) - mul(whole(tus), average), whole(lanes));
    const int perLane = toInt(fraction(uint32_t(tus), uint32_t(lanes)));
    const int pairs = perLane / (up + low), rest = perLane - pairs * (up + low);
    const int restUp = rest > up ? up : rest, restLow = rest > up ? rest - up : 0;
    const int64_t valid = whole(int64_t(pairs) * (up * next + low * (next - 1)) + restUp * next + restLow * (next - 1));
    const int64_t effective = left ? div(valid + left, whole(perLane) + div(left, whole(tuSize))) : div(valid, whole(perLane));
    const int64_t effectiveErr = effective - want, averageErr = average - want;
    const int64_t extraAverage = mul(whole(units ? ceilInt(units) : 0), average - wantOriginal);
    const int64_t extraUpper = mul(whole(up * lanes), whole(next) - wantOriginal);
    const int extraBytes = ceilInt(extraAverage) + ceilInt(extraUpper);
    const int extraPixels = ceilInt(mul(whole(extraBytes), fraction(8, 24)));
    const int delayTry = ceilInt(mul(whole(extraPixels), div(lclk, pclk))) + (tuSize - next + 1) + margin;
    if ((tus % lanes == 0 || (!evenBruteForce && !evenLegacy)) && averageErr >= 0 && effectiveErr >= 0 && effectiveErr < err &&
        (effectiveErr < diffAbs || hblankViolated) && next > 1 && hbpTime >= div(whole(delayTry), lclk) && delayTry <= 1023) {
      upper = up;
      lower = low;
      err = effectiveErr;
      moderated = evenBruteForce = true;
      size = tuSize;
      boundary = next;
      delay = delayTry;
    } else if (effectiveErr < diffAbs) {
      lowerErr = true;
    }
  }
};

}  // namespace dp_tu_detail

// dscSlices: of a compressed line, 0 when it is not.
inline DpTransferUnit dpTransferUnit(uint32_t pixelKhz, unsigned hActive, unsigned hBlank, uint32_t rateKhz, unsigned lanes,
                                     unsigned dscSlices = 0)
{
  using namespace dp_tu_detail;
  if (dscSlices && rateKhz == 540000 && lanes == 1 && hActive == 3840) return {31, 32 | 7 << 16, 0};   // _dp_panel_calc_tu's own words
  Tu t{};
  t.lclk = whole(rateKhz / 1000);
  t.pclk = fraction(pixelKhz, 1000);
  t.width = whole(hActive);
  t.hblank = whole(hBlank);
  if (dscSlices) {   // dp_panel_update_tu_timings: every slice's bytes filled up to the lanes and an end of chunk on each, under FEC
    const unsigned chunk = hActive / dscSlices, over = chunk % lanes;
    t.width = fraction((chunk + lanes + (over ? lanes - over : 0)) * dscSlices, 3);
    const int64_t pclk = div(mul(t.pclk, t.width), whole(hActive));
    t.hblank = mul(t.hblank, div(pclk, t.pclk));
    t.pclk = pclk;
    t.lclk = mul(t.lclk, fraction(976, 1000));
  }
  t.symbols = mul(t.width, whole(3));
  t.lanes = int(lanes);
  t.margin = ceilInt(div(mul(whole(4), t.lclk), t.pclk));
  t.ratio = t.originalRatio = div(div(mul(t.pclk, whole(3)), whole(lanes)), t.lclk);
  if (!dscSlices && hActive % lanes && !toInt(t.ratio)) {
    t.ratio = mul(t.ratio, fraction(1001, 1000));
    if (toInt(t.ratio)) t.ratio = kOne;
  }

  t.err = whole(1000);
  for (int size = 32; size <= 64; ++size) {
    const int64_t want = mul(t.ratio, whole(size)), err = whole(ceilInt(want)) - want;
    if (err < t.err) {
      t.err = err;
      t.size = size;
    }
  }
  t.boundary = ceilInt(mul(t.ratio, whole(t.size)));
  const int64_t units = div(t.symbols, whole(t.boundary));
  const int tus = toInt(units) + ((units & 0xffffffff) > 0xfffff000);
  t.evenLegacy = tus % int(lanes) == 0;
  const int64_t extra = mul(whole(tus + 1), whole(t.boundary) - mul(t.originalRatio, whole(t.size)));
  const int64_t extraPixels = mul(whole(toInt(extra) ? ceilInt(extra) : 0), fraction(8, 24));
  t.delay = ceilInt(mul(whole(toInt(extra) ? ceilInt(extraPixels) : toInt(extraPixels)), div(t.lclk, t.pclk))) +
            (t.size - t.boundary) + t.margin;

  const int64_t delayTime = div(whole(t.delay), t.lclk);
  t.hbpTime = div(t.hblank - whole(4), t.pclk);
  t.hblankViolated = t.hbpTime < delayTime || div(t.width, t.pclk) < delayTime;
  t.diffAbs = whole(t.boundary) - mul(t.ratio, whole(t.size));
  if (!toInt(t.diffAbs) && t.diffAbs <= 0xffff) t.diffAbs = 0;
  if (t.diffAbs || t.hblankViolated) {
    for (int pixels = 4; pixels; --pixels) {
      t.err = whole(1000);
      t.margin = ceilInt(mul(whole(pixels), div(t.lclk, t.pclk)));
      for (int size = 32; size <= 64; ++size)
        for (int up = 1; up <= 15; ++up)
          for (int low = 1; low <= 15; ++low) t.boundaryTry(size, up, low);
      if (t.moderated || !t.lowerErr) break;
    }
  }
  return {uint32_t(t.size - 1), uint32_t(t.boundary) | uint32_t(t.delay) << 16,
          t.moderated ? 1u | uint32_t(t.boundary - 1) << 1 | uint32_t(t.upper) << 16 | uint32_t(t.lower) << 20 : 0u};
}

}  // namespace sm8750dp
