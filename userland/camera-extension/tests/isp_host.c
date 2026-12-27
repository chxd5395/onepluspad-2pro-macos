// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests for ErhaiCameraIsp.h (RAW10 unpack, 5x5 Malvar-He-Cutler demosaic,
// row-normalized 3x3 CCM, filmic tone LUT, warm-preserving AWB, 180-deg flip, lens shading, 420v/BGRA, bounds).
#include "CameraFrame.h"
#include "ErhaiCameraIsp.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static void pack_raw10_row(uint8_t *dst, const uint16_t *px, uint32_t width)
{
  for (uint32_t x = 0; x < width; x += 4u) {
    uint8_t *g = dst + (size_t)(x / 4u) * 5u;
    g[0] = (uint8_t)(px[x + 0] >> 2);
    g[1] = (uint8_t)(px[x + 1] >> 2);
    g[2] = (uint8_t)(px[x + 2] >> 2);
    g[3] = (uint8_t)(px[x + 3] >> 2);
    g[4] = (uint8_t)((px[x + 0] & 3u) | ((px[x + 1] & 3u) << 2) |
                     ((px[x + 2] & 3u) << 4) | ((px[x + 3] & 3u) << 6));
  }
}

static void fill_bggr_color(uint8_t *raw, uint32_t w, uint32_t h, uint32_t stride,
                            uint16_t rVal, uint16_t gVal, uint16_t bVal)
{
  uint16_t *row = (uint16_t *)malloc((size_t)w * sizeof(uint16_t));
  assert(row != NULL);
  for (uint32_t y = 0; y < h; ++y) {
    for (uint32_t x = 0; x < w; ++x) {
      // BGGR: (0,0)=B, (0,1)=G, (1,0)=G, (1,1)=R
      if ((y & 1u) == 0u)
        row[x] = (x & 1u) == 0u ? bVal : gVal;
      else
        row[x] = (x & 1u) == 0u ? gVal : rVal;
    }
    pack_raw10_row(raw + (size_t)y * stride, row, w);
  }
  free(row);
}

static void test_ccm_and_tone_lut_invariants(void)
{
  // Every CCM row must sum strictly to 256 so neutral gray has zero color shift.
  assert(ERHAI_CCM_RR + ERHAI_CCM_RG + ERHAI_CCM_RB == 256);
  assert(ERHAI_CCM_GR + ERHAI_CCM_GG + ERHAI_CCM_GB == 256);
  assert(ERHAI_CCM_BR + ERHAI_CCM_BG + ERHAI_CCM_BB == 256);

  const uint8_t *lut = erhaiIspToneLut4096();
  assert(lut[0] == 0);
  assert(lut[4095] == 255);
  for (unsigned i = 1; i < 4096u; ++i) {
    assert(lut[i] >= lut[i - 1u]);
  }

  // Every adaptive CCM level (including out-of-range inputs clamped to 256) must preserve exact row sum == 256.
  for (uint32_t nl = 0; nl <= 256u; nl += 32u) {
    ErhaiIspCcm m = erhaiIspBuildCcm(nl);
    assert(m.rr + m.rg + m.rb == 256);
    assert(m.gr + m.gg + m.gb == 256);
    assert(m.br + m.bg + m.bb == 256);
  }
  const ErhaiIspCcm mMax = erhaiIspBuildCcm(256u);
  const ErhaiIspCcm mClamped = erhaiIspBuildCcm(500u);
  assert(mClamped.rr == mMax.rr && mClamped.rg == mMax.rg && mClamped.rb == mMax.rb);
  assert(mClamped.gr == mMax.gr && mClamped.gg == mMax.gg && mClamped.gb == mMax.gb);
  assert(mClamped.br == mMax.br && mClamped.bg == mMax.bg && mClamped.bb == mMax.bb);

  // BT.709 video-range Cb/Cr conversion must map neutral gray (R == G == B) to exact 128/128.
  {
    uint16_t lin[16 * 16];
    for (size_t i = 0; i < 256; ++i) lin[i] = 400u;
    uint8_t yBuf[8 * 8] = {0};
    uint8_t uvBuf[8 * 4] = {0};
    ErhaiIspRenderJob job = {
        lin, lut, yBuf, uvBuf, 8u, 8u,
        16u, 16u, 0u, 0u, 16u, 16u,
        8u, 8u, 3u,
        3215u, 3215u, 3215u, erhaiIspBuildCcm(0u),
        1u, 1, 0,
    };
    erhaiIspRenderBlocks(&job, 0u, 4u);
    assert(uvBuf[0] == 128u && uvBuf[1] == 128u);
    assert(uvBuf[2 * 8 + 4] == 128u && uvBuf[2 * 8 + 5] == 128u);
  }

  // Exact neutral invariance through erhaiIspShadePixel with equal gains.
  for (uint32_t v = 0; v <= 959u; v += 37u) {
    uint8_t r8 = 0, g8 = 0, b8 = 0;
    erhaiIspShadePixel(v, v, v, 3215u, 3215u, 3215u, lut, &r8, &g8, &b8);
    assert(r8 == g8 && g8 == b8);
  }

  // Highlight clip protection: saturated sensor white under strong indoor AWB gains
  // must stay near-white (no magenta dip on G).
  uint8_t hr = 0, hg = 0, hb = 0;
  erhaiIspShadePixel(959u, 959u, 959u, 5200u, 3900u, 7800u, lut, &hr, &hg, &hb);
  assert(hr == 255u && hb == 255u && hg >= 245u);

  // CCM improves channel separation for a desaturated raw skin/red tone (R=500, G=350, B=260).
  uint8_t sr = 0, sg = 0, sb = 0;
  erhaiIspShadePixel(500u, 350u, 260u, 3215u, 3215u, 3215u, lut, &sr, &sg, &sb);
  assert(sr > sg + 25u && sg > sb + 25u);
}

static void test_malvar_demosaic_invariants(void)
{
  const uint32_t w = 16, h = 16;
  uint16_t lin[16 * 16];
  for (size_t i = 0; i < 256; ++i) lin[i] = 420u;
  for (uint32_t bayer = 0; bayer < 4u; ++bayer) {
    for (uint32_t y = 2; y <= h - 3u; ++y) {
      for (uint32_t x = 2; x <= w - 3u; ++x) {
        uint32_t r = 0, g = 0, b = 0;
        erhaiIspSampleRgb(lin, w, x, y, bayer, &r, &g, &b);
        assert(r == 420u && g == 420u && b == 420u);
      }
    }
  }
}

static void test_bggr_rotation_and_colors(void)
{
  const uint32_t sw = 160, sh = 120, stride = (sw / 4u) * 5u;
  const size_t rawBytes = (size_t)stride * sh;
  uint8_t *raw = (uint8_t *)calloc(1, rawBytes);
  uint16_t *lin = (uint16_t *)calloc((size_t)sw * sh, sizeof(uint16_t));
  assert(raw && lin);

  uint16_t *row = (uint16_t *)malloc((size_t)sw * sizeof(uint16_t));
  assert(row);
  for (uint32_t y = 0; y < sh; ++y) {
    for (uint32_t x = 0; x < sw; ++x) {
      const int br = (y >= sh / 2u && x >= sw / 2u);
      uint16_t v = 164;
      if (br) {
        if ((y & 1u) == 1u && (x & 1u) == 1u) v = 700;      // R in BGGR
        else if ((y & 1u) == 0u && (x & 1u) == 0u) v = 164; // B in BGGR
        else v = 400;                                       // G in BGGR
      }
      row[x] = v;
    }
    pack_raw10_row(raw + (size_t)y * stride, row, sw);
  }
  free(row);

  const uint32_t dw = 80, dh = 60;
  uint8_t *bgra = (uint8_t *)calloc((size_t)dw * dh * 4u, 1);
  assert(bgra);
  ErhaiIspAwbState awb = {0};
  int rc = erhaiIspRender(raw, rawBytes, sw, sh, stride, 3u /* BGGR */, 64u, 1 /* rotate180 */,
                          lin, (size_t)sw * sh, &awb, 0 /* BGRA */, bgra, (size_t)dw * 4u, NULL, 0, dw, dh);
  assert(rc == 0);

  // Top-left pixel (10, 10) corresponds to bottom-right of raw -> bright and R > G > B!
  const uint8_t *tl = bgra + ((size_t)10 * dw + 10) * 4u;
  // Bottom-right pixel (70, 50) corresponds to top-left of raw -> dark neutral!
  const uint8_t *br = bgra + ((size_t)50 * dw + 70) * 4u;
  assert(tl[3] == 255 && br[3] == 255);
  assert(tl[2] > tl[0] + 60); // R > B in BGRA (enhanced by CCM)
  assert(tl[2] > br[2] + 50); // Top-left brighter than bottom-right (180 deg rotation confirmed)

  free(raw);
  free(lin);
  free(bgra);
}

static void test_warm_awb_and_sc820cs_420v_bounds(void)
{
  const uint32_t sw = 1632, sh = 1224, stride = 2048;
  const size_t rawBytes = (size_t)stride * sh;
  uint8_t *raw = (uint8_t *)calloc(1, rawBytes);
  uint16_t *lin = (uint16_t *)calloc((size_t)sw * sh, sizeof(uint16_t));
  assert(raw && lin);

  // 1) Flat neutral gray: Cb/Cr remain cleanly neutral (within warm-bias tolerance).
  fill_bggr_color(raw, sw, sh, stride, 364, 364, 364);
  const uint32_t dw = 1280, dh = 720;
  uint8_t *yPlane = (uint8_t *)calloc((size_t)dw * dh, 1);
  uint8_t *uvPlane = (uint8_t *)calloc((size_t)dw * (dh / 2u), 1);
  assert(yPlane && uvPlane);

  ErhaiIspAwbState awb = {0};
  int rc = erhaiIspRender(raw, rawBytes, sw, sh, stride, 3u, 64u, 1,
                          lin, (size_t)sw * sh, &awb, 1 /* 420v */,
                          yPlane, dw, uvPlane, dw, dw, dh);
  assert(rc == 0);
  const uint8_t midY = yPlane[(dh / 2u) * dw + (dw / 2u)];
  const uint8_t midCb = uvPlane[(dh / 4u) * dw + (dw / 2u)];
  const uint8_t midCr = uvPlane[(dh / 4u) * dw + (dw / 2u) + 1u];
  assert(midY >= 100 && midY <= 220);
  assert(midCb >= 122 && midCb <= 134);
  assert(midCr >= 122 && midCr <= 134);

  // 2) Warm indoor scene (R=464, G=364, B=214 -> raw 400/300/150 above black):
  // AWB strongly corrects blue upward while retaining gentle warm ambience.
  fill_bggr_color(raw, sw, sh, stride, 464, 364, 214);
  ErhaiIspAwbState warmAwb = {0};
  rc = erhaiIspRender(raw, rawBytes, sw, sh, stride, 3u, 64u, 1,
                      lin, (size_t)sw * sh, &warmAwb, 1,
                      yPlane, dw, uvPlane, dw, dw, dh);
  assert(rc == 0);
  assert(warmAwb.gainB > 1.5f && warmAwb.gainB < 2.0f); // corrected upward, but not over-cooled to 2.0
  assert(warmAwb.gainR > 0.70f && warmAwb.gainR < 0.90f);

  // 3) Bounds rejections
  assert(erhaiIspRender(raw, rawBytes - 1, sw, sh, stride, 3u, 64u, 1, lin, (size_t)sw * sh, &awb, 1, yPlane, dw, uvPlane, dw, dw, dh) != 0);
  assert(erhaiIspRender(raw, rawBytes, sw, sh, stride, 4u, 64u, 1, lin, (size_t)sw * sh, &awb, 1, yPlane, dw, uvPlane, dw, dw, dh) != 0);
  assert(erhaiIspRender(raw, rawBytes, sw, sh, stride, 3u, 1023u, 1, lin, (size_t)sw * sh, &awb, 1, yPlane, dw, uvPlane, dw, dw, dh) != 0);
  assert(erhaiIspRender(raw, rawBytes, sw, sh, stride, 3u, 64u, 1, lin, (size_t)sw * sh - 1, &awb, 1, yPlane, dw, uvPlane, dw, dw, dh) != 0);
  assert(erhaiIspRender(raw, rawBytes, sw, sh, stride, 3u, 64u, 1, lin, (size_t)sw * sh, &awb, 1, yPlane, dw, NULL, dw, dw, dh) != 0);

  free(raw);
  free(lin);
  free(yPlane);
  free(uvPlane);
}

static uint32_t lcg_next(uint32_t *state)
{
  *state = (*state * 1664525u) + 1013904223u;
  return *state >> 16;
}

static void fill_noisy_bggr_with_edge(uint8_t *raw, uint32_t w, uint32_t h, uint32_t stride,
                                      uint32_t *rng, int flipRight)
{
  uint16_t *row = (uint16_t *)malloc((size_t)w * sizeof(uint16_t));
  assert(row);
  for (uint32_t y = 0; y < h; ++y) {
    for (uint32_t x = 0; x < w; ++x) {
      // Left half: dim gray with high-ISO shot noise; right half: sharp bright block (or dark when flipped).
      int base = (x < w / 2u) ? 184 : (flipRight ? 184 : 620);
      int noise = (int)(lcg_next(rng) % 111u) - 55; // +-55 raw counts (~ISO 1600 shot noise)
      int v = base + noise;
      if (v < 64) v = 64;
      if (v > 1023) v = 1023;
      row[x] = (uint16_t)v;
    }
    pack_raw10_row(raw + (size_t)y * stride, row, w);
  }
  free(row);
}

static double plane_variance(const uint8_t *p, uint32_t stride, uint32_t x0, uint32_t x1, uint32_t y0, uint32_t y1)
{
  double sum = 0.0, sum2 = 0.0;
  size_t n = 0;
  for (uint32_t y = y0; y < y1; ++y) {
    for (uint32_t x = x0; x < x1; ++x) {
      double v = (double)p[(size_t)y * stride + x];
      sum += v;
      sum2 += v * v;
      ++n;
    }
  }
  double mean = sum / (double)n;
  return (sum2 / (double)n) - mean * mean;
}

static void test_denoise_2d_3d_edge_and_motion(void)
{
  const uint32_t sw = 160, sh = 120, stride = (sw / 4u) * 5u;
  const size_t rawBytes = (size_t)stride * sh;
  uint8_t *raw = (uint8_t *)calloc(1, rawBytes);
  uint16_t *lin = (uint16_t *)calloc((size_t)sw * sh, sizeof(uint16_t));
  const uint32_t dw = 128, dh = 96;
  uint8_t *yNoDn = (uint8_t *)calloc((size_t)dw * dh, 1);
  uint8_t *uvNoDn = (uint8_t *)calloc((size_t)dw * (dh / 2u), 1);
  uint8_t *yDn = (uint8_t *)calloc((size_t)dw * dh, 1);
  uint8_t *uvDn = (uint8_t *)calloc((size_t)dw * (dh / 2u), 1);
  assert(raw && lin && yNoDn && uvNoDn && yDn && uvDn);

  uint32_t rng = 0x12345678u;
  fill_noisy_bggr_with_edge(raw, sw, sh, stride, &rng, 0);

  // Baseline without denoise at 16x gain
  ErhaiIspAwbState awb0 = {0};
  assert(erhaiIspRenderEx(raw, rawBytes, sw, sh, stride, 3u, 64u, 1, lin, (size_t)sw * sh, &awb0, 16.0f, NULL,
                          1, yNoDn, dw, uvNoDn, dw, dw, dh) == 0);
  // Note: rotate180 flips raw left (dim noisy) -> output right half [dw/2+8 .. dw-8].
  const double varRaw = plane_variance(yNoDn, dw, dw / 2u + 8u, dw - 8u, 8u, dh - 8u);

  // With 2D+3D denoise over 6 noisy frames of the same static scene
  ErhaiIspAwbState awb1 = {0};
  ErhaiIspDenoiseBuf dn = {0};
  double varF1 = 0.0, varF6 = 0.0;
  for (int f = 0; f < 6; ++f) {
    fill_noisy_bggr_with_edge(raw, sw, sh, stride, &rng, 0);
    assert(erhaiIspRenderEx(raw, rawBytes, sw, sh, stride, 3u, 64u, 1, lin, (size_t)sw * sh, &awb1, 16.0f, &dn,
                            1, yDn, dw, uvDn, dw, dw, dh) == 0);
    double v = plane_variance(yDn, dw, dw / 2u + 8u, dw - 8u, 8u, dh - 8u);
    if (f == 0) varF1 = v;
    if (f == 5) varF6 = v;
  }
  printf("denoise variance: raw=%.2f frame1_2d=%.2f frame6_3d=%.2f\n", varRaw, varF1, varF6);
  assert(varRaw > 15.0);
  assert(varF1 < varRaw * 0.45); // 2D spatial denoise cuts variance >2x on frame 1
  assert(varF6 < varF1 * 0.85);  // ghost-free 3DNR cuts static variance further without lag

  // Sharp vertical edge at x = dw/2 must remain crisp (bright left vs dim right after 180 flip).
  const uint8_t brightSide = yDn[(dh / 2u) * dw + (dw / 2u - 3u)];
  const uint8_t darkSide = yDn[(dh / 2u) * dw + (dw / 2u + 3u)];
  assert(brightSide > darkSide + 60u);

  // Motion test 1 (high contrast): suddenly darken bright half -> immediate transition, zero ghosting.
  fill_noisy_bggr_with_edge(raw, sw, sh, stride, &rng, 1);
  assert(erhaiIspRenderEx(raw, rawBytes, sw, sh, stride, 3u, 64u, 1, lin, (size_t)sw * sh, &awb1, 16.0f, &dn,
                          1, yDn, dw, uvDn, dw, dw, dh) == 0);
  const uint8_t movedLeft = yDn[(dh / 2u) * dw + 16u];
  const uint8_t staticRight = yDn[(dh / 2u) * dw + (dw - 16u)];
  assert(erhaiIspAbsI32((int32_t)movedLeft - (int32_t)staticRight) < 16);

  // Motion test 2 (dim-room low contrast, ~+18 luma shift): moving hand/face must NOT ghost!
  fill_bggr_color(raw, sw, sh, stride, 164, 164, 164); // dim flat Y
  ErhaiIspAwbState awbLow = {0};
  erhaiIspDenoiseReset(&dn);
  for (int f = 0; f < 4; ++f) {
    assert(erhaiIspRenderEx(raw, rawBytes, sw, sh, stride, 3u, 64u, 1, lin, (size_t)sw * sh, &awbLow, 16.0f, &dn,
                            1, yDn, dw, uvDn, dw, dw, dh) == 0);
  }
  // Now shift the frame slightly brighter by only +35 raw counts (~+16 Y counts in sRGB)
  fill_bggr_color(raw, sw, sh, stride, 199, 199, 199);
  ErhaiIspAwbState awbRef = awbLow;
  assert(erhaiIspRenderEx(raw, rawBytes, sw, sh, stride, 3u, 64u, 1, lin, (size_t)sw * sh, &awbRef, 16.0f, NULL,
                          1, yNoDn, dw, uvNoDn, dw, dw, dh) == 0);
  assert(erhaiIspRenderEx(raw, rawBytes, sw, sh, stride, 3u, 64u, 1, lin, (size_t)sw * sh, &awbLow, 16.0f, &dn,
                          1, yDn, dw, uvDn, dw, dw, dh) == 0);
  const uint8_t refY = yNoDn[(dh / 2u) * dw + (dw / 2u)];
  const uint8_t dnY = yDn[(dh / 2u) * dw + (dw / 2u)];
  printf("low-contrast motion: refY=%u dnY=%u delta=%d\n", refY, dnY, erhaiIspAbsI32((int32_t)refY - (int32_t)dnY));
  assert(erhaiIspAbsI32((int32_t)refY - (int32_t)dnY) <= 2);

  // Format switch (resize + BGRA + back to 420v) must reallocate/reset cleanly under ASan.
  uint8_t *bgra = (uint8_t *)calloc(80u * 60u * 4u, 1);
  assert(bgra);
  assert(erhaiIspRenderEx(raw, rawBytes, sw, sh, stride, 3u, 64u, 1, lin, (size_t)sw * sh, &awb1, 16.0f, &dn,
                          0, bgra, 80u * 4u, NULL, 0, 80u, 60u) == 0);
  assert(dn.prevValid == 0);
  assert(erhaiIspRenderEx(raw, rawBytes, sw, sh, stride, 3u, 64u, 1, lin, (size_t)sw * sh, &awb1, 16.0f, &dn,
                          1, yDn, dw, uvDn, dw, dw, dh) == 0);
  assert(dn.prevValid == 1);

  erhaiIspDenoiseFree(&dn);
  free(bgra);
  free(raw);
  free(lin);
  free(yNoDn);
  free(uvNoDn);
  free(yDn);
  free(uvDn);
}

static void test_edge_cases_strides_and_sanitization(void)
{
  const uint32_t sw = 160, sh = 120, stride = (sw / 4u) * 5u;
  const size_t rawBytes = (size_t)stride * sh;
  uint8_t *raw = (uint8_t *)calloc(1, rawBytes);
  uint16_t *lin = (uint16_t *)calloc((size_t)sw * sh, sizeof(uint16_t));
  assert(raw && lin);
  fill_bggr_color(raw, sw, sh, stride, 364, 364, 364);

  // 1) Non-finite sensorGain and corrupted AWB state must be sanitized cleanly without NaN propagation.
  const uint32_t dw = 32, dh = 24;
  const size_t padStride = dw + 16u;
  uint8_t *yPad = (uint8_t *)malloc(padStride * dh);
  uint8_t *uvPad = (uint8_t *)malloc(padStride * (dh / 2u));
  assert(yPad && uvPad);
  memset(yPad, 0xA5, padStride * dh);
  memset(uvPad, 0x5A, padStride * (dh / 2u));

  ErhaiIspAwbState badAwb = {NAN, -1.0f, INFINITY, 1.0f, 1};
  ErhaiIspDenoiseBuf dn = {0};
  assert(erhaiIspRenderEx(raw, rawBytes, sw, sh, stride, 3u, 64u, 0 /* rotate180=0 */,
                          lin, (size_t)sw * sh, &badAwb, NAN, &dn, 1,
                          yPad, padStride, uvPad, padStride, dw, dh) == 0);
  assert(isfinite(badAwb.gainR) && badAwb.gainR > 0.0f);
  assert(isfinite(badAwb.gainB) && badAwb.gainB > 0.0f);
  assert(isfinite(badAwb.digital) && badAwb.digital > 0.0f);
  // Padding bytes past dstW must remain untouched.
  for (uint32_t y = 0; y < dh; ++y) {
    assert(yPad[(size_t)y * padStride + dw] == 0xA5);
  }
  for (uint32_t y = 0; y < dh / 2u; ++y) {
    assert(uvPad[(size_t)y * padStride + dw] == 0x5A);
  }

  // 2) Padded stride with denoise enabled (high gain), huge finite AWB clamp, and minimum 4x4 output geometry.
  ErhaiIspAwbState hugeAwb = {1e30f, 1e30f, 1e30f, 1.0f, 1};
  assert(erhaiIspRenderEx(raw, rawBytes, sw, sh, stride, 3u, 64u, 0,
                          lin, (size_t)sw * sh, &hugeAwb, 16.0f, &dn, 1,
                          yPad, padStride, uvPad, padStride, dw, dh) == 0);
  assert(hugeAwb.gainR <= 16.0f && hugeAwb.gainB <= 16.0f && hugeAwb.digital <= 16.0f);
  for (uint32_t y = 0; y < dh; ++y) {
    assert(yPad[(size_t)y * padStride + dw] == 0xA5);
  }
  for (uint32_t y = 0; y < dh / 2u; ++y) {
    assert(uvPad[(size_t)y * padStride + dw] == 0x5A);
  }

  uint8_t yMin[4 * 4] = {0};
  uint8_t uvMin[4 * 2] = {0};
  assert(erhaiIspRenderEx(raw, rawBytes, sw, sh, stride, 3u, 64u, 0,
                          lin, (size_t)sw * sh, &badAwb, 16.0f, &dn, 1,
                          yMin, 4u, uvMin, 4u, 4u, 4u) == 0);
  assert(yMin[0] >= 16u && yMin[0] <= 235u);

  erhaiIspDenoiseFree(&dn);
  free(yPad);
  free(uvPad);
  free(raw);
  free(lin);
}

static void test_camera_app_matches_extension_bgra(void)
{
  const uint32_t sw = 1632, sh = 1224, stride = 2048;
  const size_t rawBytes = (size_t)stride * sh;
  uint8_t *raw = (uint8_t *)calloc(1, rawBytes);
  uint16_t *linApp = (uint16_t *)calloc((size_t)sw * sh, sizeof(uint16_t));
  uint16_t *linExt = (uint16_t *)calloc((size_t)sw * sh, sizeof(uint16_t));
  assert(raw && linApp && linExt);

  // Check default half-resolution geometry for front (1632x1224) and rear (2104x1560).
  Sm8750CameraLiveFrame f = {0};
  f.version = kSm8750CameraLiveVersion;
  f.sensor = kSm8750CameraFront;
  f.slot = 1u;
  f.width = sw;
  f.height = sh;
  f.stride = stride;
  f.bayer = kSm8750CameraBGGR;
  f.black = 64u;
  f.bytes = (uint32_t)rawBytes;
  uint32_t defW = 0, defH = 0;
  assert(erhaiCameraDefaultSize(&f, &defW, &defH) == 0 && defW == 816u && defH == 612u);
  Sm8750CameraLiveFrame rearF = f;
  rearF.sensor = kSm8750CameraRear;
  rearF.width = 2104u;
  rearF.height = 1560u;
  assert(erhaiCameraDefaultSize(&rearF, &defW, &defH) == 0 && defW == 1052u && defH == 780u);

  // Feed identical multi-frame sequences (normal 3x gain, high 12x gain, and gainUnit=0 fallback)
  // at both the app's 816x612 resolution and the extension's 640x480 BGRA format (with padded stride).
  static const uint32_t dims[2][2] = {{816u, 612u}, {640u, 480u}};
  static const uint32_t gains[3][2] = {{3072u, 1024u}, {12288u, 1024u}, {2048u, 0u}};
  static const uint16_t colors[3][3] = {{520u, 340u, 220u}, {320u, 360u, 480u}, {440u, 420u, 380u}};

  for (unsigned d = 0; d < 2u; ++d) {
    const uint32_t dw = dims[d][0], dh = dims[d][1];
    const size_t bgraStride = (size_t)dw * 4u + (d == 1u ? 64u : 0u);
    uint8_t *bgraApp = (uint8_t *)malloc(bgraStride * dh);
    uint8_t *bgraExt = (uint8_t *)malloc(bgraStride * dh);
    assert(bgraApp && bgraExt);

    ErhaiIspAwbState awbApp = {0}, awbExt = {0};
    ErhaiIspDenoiseBuf dnExt = {0};
    for (unsigned step = 0; step < 3u; ++step) {
      fill_bggr_color(raw, sw, sh, stride, colors[step][0], colors[step][1], colors[step][2]);
      f.gain = gains[step][0];
      f.gainUnit = gains[step][1];
      memset(bgraApp, 0xA5, bgraStride * dh);
      memset(bgraExt, 0xA5, bgraStride * dh);

      assert(erhaiCameraRenderBgra(&f, raw, rawBytes, linApp, (size_t)sw * sh, &awbApp,
                                   bgraApp, bgraStride, dw, dh) == 0);
      const float sensorGain = erhaiIspSensorGain(f.gain, f.gainUnit);
      assert(erhaiIspRenderSensor(f.sensor, raw, f.bytes, f.width, f.height, f.stride, f.bayer, f.black,
                                  linExt, (size_t)sw * sh, &awbExt, sensorGain, f.exposure, &dnExt,
                                  0 /* BGRA */, bgraExt, bgraStride, NULL, 0, dw, dh) == 0);

      assert(memcmp(bgraApp, bgraExt, bgraStride * dh) == 0);
      assert(memcmp(&awbApp, &awbExt, sizeof(awbApp)) == 0);
    }
    erhaiIspDenoiseFree(&dnExt);
    free(bgraApp);
    free(bgraExt);
  }

  // Invalid frame descriptors and truncated ring buffers must be rejected before ISP execution.
  uint8_t tinyBgra[64 * 4];
  ErhaiIspAwbState awbBad = {0};
  Sm8750CameraLiveFrame bad = f;
  bad.version = 1u;
  assert(erhaiCameraRenderBgra(&bad, raw, rawBytes, linApp, (size_t)sw * sh, &awbBad, tinyBgra, 32u, 8u, 8u) != 0);
  bad = f;
  bad.slot = kSm8750CameraSlots;
  assert(erhaiCameraRenderBgra(&bad, raw, rawBytes, linApp, (size_t)sw * sh, &awbBad, tinyBgra, 32u, 8u, 8u) != 0);
  bad = f;
  bad.height = 4u;
  assert(erhaiCameraDefaultSize(&bad, &defW, &defH) != 0);
  assert(erhaiCameraRenderBgra(&bad, raw, rawBytes, linApp, (size_t)sw * sh, &awbBad, tinyBgra, 32u, 8u, 8u) != 0);
  assert(erhaiCameraRenderBgra(&f, raw, rawBytes - 1u, linApp, (size_t)sw * sh, &awbBad, tinyBgra, 32u, 8u, 8u) != 0);

  free(raw);
  free(linApp);
  free(linExt);
}

static void test_sensor_table_and_rear_formats(void)
{
  // Invalid sensor IDs must return NULL and be rejected by erhaiIspRenderSensor / erhaiCameraFrameValid.
  assert(erhaiIspSensorParams(0u) == NULL);
  assert(erhaiIspSensorParams(3u) == NULL);
  assert(erhaiIspSensorParams(UINT32_MAX) == NULL);

  const uint32_t sensors[2] = {kSm8750CameraRear, kSm8750CameraFront};
  for (unsigned i = 0; i < 2u; ++i) {
    const ErhaiIspSensorParams *sp = erhaiIspSensorParams(sensors[i]);
    assert(sp != NULL);
    assert(sp->rotate180 == 1);
    for (uint32_t nl = 0u; nl <= 256u; nl += 32u) {
      ErhaiIspCcm m = erhaiIspAdaptCcm(sp->ccm, nl);
      assert(m.rr + m.rg + m.rb == 256);
      assert(m.gr + m.gg + m.gb == 256);
      assert(m.br + m.bg + m.bb == 256);
    }
  }

  // Full-resolution SC1300CS 2x2 binned rear frame (2104x1560, stride 2640, BGGR) with asymmetric
  // bright red bottom-right quadrant (rotates 180 degrees to top-left).
  const uint32_t sw = 2104u, sh = 1560u, stride = 2640u;
  const size_t rawBytes = (size_t)stride * sh;
  uint8_t *raw = (uint8_t *)calloc(1, rawBytes);
  uint16_t *lin = (uint16_t *)calloc((size_t)sw * sh, sizeof(uint16_t));
  assert(raw && lin);

  uint16_t *row = (uint16_t *)malloc((size_t)sw * sizeof(uint16_t));
  assert(row);
  for (uint32_t y = 0; y < sh; ++y) {
    for (uint32_t x = 0; x < sw; ++x) {
      const int br = (y >= sh / 2u && x >= sw / 2u);
      uint16_t v = 164u;
      if (br) {
        if ((y & 1u) == 1u && (x & 1u) == 1u) v = 700u;      // R in BGGR
        else if ((y & 1u) == 0u && (x & 1u) == 0u) v = 164u; // B in BGGR
        else v = 400u;                                       // G in BGGR
      }
      row[x] = v;
    }
    pack_raw10_row(raw + (size_t)y * stride, row, sw);
  }
  free(row);

  static const struct {
    uint32_t w, h;
    int is420v;
  } fmts[4] = {
      {1280u, 720u, 1},
      {1280u, 960u, 1},
      {640u, 480u, 1},
      {640u, 480u, 0},
  };

  ErhaiIspDenoiseBuf dn = {0};
  for (unsigned i = 0; i < 4u; ++i) {
    const uint32_t dw = fmts[i].w, dh = fmts[i].h;
    ErhaiIspAwbState awb = {0};
    if (fmts[i].is420v) {
      uint8_t *yPlane = (uint8_t *)calloc((size_t)dw * dh, 1);
      uint8_t *uvPlane = (uint8_t *)calloc((size_t)dw * (dh / 2u), 1);
      assert(yPlane && uvPlane);
      assert(erhaiIspRenderSensor(kSm8750CameraRear, raw, rawBytes, sw, sh, stride, kSm8750CameraBGGR, 64u,
                                  lin, (size_t)sw * sh, &awb, 12.0f, 0u, &dn, 1,
                                  yPlane, dw, uvPlane, dw, dw, dh) == 0);
      const uint8_t tlY = yPlane[(dh / 6u) * dw + (dw / 6u)];
      const uint8_t brY = yPlane[((dh * 5u) / 6u) * dw + ((dw * 5u) / 6u)];
      const uint8_t tlCr = uvPlane[(dh / 12u) * dw + ((dw / 6u) & ~1u) + 1u];
      assert(tlY >= 16u && tlY <= 235u && brY >= 16u && brY <= 235u);
      assert(tlY > brY + 30u);
      assert(tlCr > 140u && tlCr <= 240u);
      free(yPlane);
      free(uvPlane);
    } else {
      const size_t bgraStride = (size_t)dw * 4u;
      uint8_t *bgraSensor = (uint8_t *)calloc(bgraStride * dh, 1);
      uint8_t *bgraApp = (uint8_t *)calloc(bgraStride * dh, 1);
      assert(bgraSensor && bgraApp);
      assert(erhaiIspRenderSensor(kSm8750CameraRear, raw, rawBytes, sw, sh, stride, kSm8750CameraBGGR, 64u,
                                  lin, (size_t)sw * sh, &awb, 3.0f, 0u, &dn, 0,
                                  bgraSensor, bgraStride, NULL, 0, dw, dh) == 0);
      const uint8_t *tl = bgraSensor + ((size_t)(dh / 6u) * dw + (dw / 6u)) * 4u;
      const uint8_t *br = bgraSensor + ((size_t)((dh * 5u) / 6u) * dw + ((dw * 5u) / 6u)) * 4u;
      assert(tl[3] == 255u && br[3] == 255u);
      assert(tl[2] > tl[0] + 60u && tl[2] > br[2] + 50u);

      Sm8750CameraLiveFrame rearF = {0};
      rearF.version = kSm8750CameraLiveVersion;
      rearF.sensor = kSm8750CameraRear;
      rearF.slot = 0u;
      rearF.width = sw;
      rearF.height = sh;
      rearF.stride = stride;
      rearF.bayer = kSm8750CameraBGGR;
      rearF.black = 64u;
      rearF.gain = 3072u;
      rearF.gainUnit = 1024u;
      rearF.bytes = (uint32_t)rawBytes;
      ErhaiIspAwbState awbApp = {0};
      assert(erhaiCameraFrameValid(&rearF, rawBytes) == 1);
      assert(erhaiCameraRenderBgra(&rearF, raw, rawBytes, lin, (size_t)sw * sh, &awbApp,
                                   bgraApp, bgraStride, dw, dh) == 0);
      assert(memcmp(bgraSensor, bgraApp, bgraStride * dh) == 0);

      // Invalid sensor IDs must be rejected by both helpers.
      assert(erhaiIspRenderSensor(0u, raw, rawBytes, sw, sh, stride, kSm8750CameraBGGR, 64u,
                                  lin, (size_t)sw * sh, &awbApp, 3.0f, 0u, NULL, 0,
                                  bgraApp, bgraStride, NULL, 0, dw, dh) != 0);
      rearF.sensor = 0u;
      assert(erhaiCameraFrameValid(&rearF, rawBytes) == 0);
      assert(erhaiCameraRenderBgra(&rearF, raw, rawBytes, lin, (size_t)sw * sh, &awbApp,
                                   bgraApp, bgraStride, dw, dh) != 0);
      rearF.sensor = 3u;
      assert(erhaiCameraFrameValid(&rearF, rawBytes) == 0);

      free(bgraSensor);
      free(bgraApp);
    }
  }

  erhaiIspDenoiseFree(&dn);
  free(raw);
  free(lin);
}

// Natural cubic spline through n points, so that the test field does not share the ISP's interpolation.
static void spline_fit(const double *y, uint32_t n, double *m)
{
  double c[17] = {0}, d[17] = {0};
  for (uint32_t i = 1; i + 1u < n; ++i) {
    const double p = 4.0 - c[i - 1u];
    c[i] = 1.0 / p;
    d[i] = (6.0 * (y[i + 1u] - 2.0 * y[i] + y[i - 1u]) - d[i - 1u]) / p;
  }
  m[n - 1u] = 0.0;
  for (uint32_t i = n - 1u; i-- > 0u;) m[i] = i ? d[i] - c[i] * m[i + 1u] : 0.0;
}

static double spline_at(const double *y, const double *m, uint32_t n, double u)
{
  uint32_t i = u < 0.0 ? 0u : (uint32_t)u;
  if (i > n - 2u) i = n - 2u;
  const double t = u - i, a = 1.0 - t;
  return a * y[i] + t * y[i + 1u] + ((a * a * a - a) * m[i] + (t * t * t - t) * m[i + 1u]) / 6.0;
}

// An evenly lit BGGR frame as seen through the lens of this table, whose field covers `field` columns of the readout.
// gain[] receives the table's gain at each site, in the output's 180-degree orientation.
static void fill_shaded(const float table[4][13][17], uint32_t w, uint32_t h, uint32_t stride, double field, double level,
                        uint8_t *raw, float *gain)
{
  static const uint32_t kChannel[2][2] = {{3u, 2u}, {1u, 0u}}; // B Gb / Gr R in a table ordered R, Gr, Gb, B
  uint16_t *row = (uint16_t *)malloc((size_t)w * sizeof(uint16_t));
  assert(row);
  static double col[4][17][13], colM[4][17][13];
  for (uint32_t c = 0; c < 4u; ++c) {
    for (uint32_t i = 0; i < 17u; ++i) {
      for (uint32_t j = 0; j < 13u; ++j) col[c][i][j] = table[c][j][i];
      spline_fit(col[c][i], 13u, colM[c][i]);
    }
  }
  for (uint32_t y = 0; y < h; ++y) {
    double node[2][17], nodeM[2][17];
    for (uint32_t k = 0; k < 2u; ++k) {
      const uint32_t c = kChannel[y & 1u][k];
      for (uint32_t i = 0; i < 17u; ++i) node[k][i] = spline_at(col[c][i], colM[c][i], 13u, (y + 0.5) * 12.0 / h);
      spline_fit(node[k], 17u, nodeM[k]);
    }
    for (uint32_t x = 0; x < w; ++x) {
      const double u = (x + 0.5 - (w - field) / 2.0) * 16.0 / field;
      const double g = spline_at(node[x & 1u], nodeM[x & 1u], 17u, u);
      row[x] = (uint16_t)(64 + lrint(level / g));
      gain[(size_t)(h - 1u - y) * w + (w - 1u - x)] = (float)g;
    }
    pack_raw10_row(raw + (size_t)y * stride, row, w);
  }
  free(row);
}

static void test_lens_shading(void)
{
  // Bright light, where the stock tuning corrects in full; the sensor's highest gain; and a scene too dark even for that.
  static const struct {
    const char *name;
    const float (*table)[13][17];
    uint32_t sensor, w, h, stride;
    double field;
    float gain;
    uint32_t exposure;
    ErhaiIspAwbState awb;
    double keep;
  } kCases[] = {
      {"rear", kErhaiShadingRear, kSm8750CameraRear, 2104u, 1560u, 2640u, 2080.0, 1.0f, 500u, {0.0f, 0.0f, 0.0f, 0.0f, 0}, 1.0},
      {"rear dim", kErhaiShadingRear, kSm8750CameraRear, 2104u, 1560u, 2640u, 2080.0, 16.0f, 3195u, {0.0f, 0.0f, 0.0f, 0.0f, 0}, 0.416},
      {"rear dark", kErhaiShadingRear, kSm8750CameraRear, 2104u, 1560u, 2640u, 2080.0, 16.0f, 3195u,
       {1.0f, 1.0f, 2.0f, 16.0f, 1}, 0.0},
      {"front", kErhaiShadingFront, kSm8750CameraFront, 1632u, 1224u, 2048u, 1632.0, 1.0f, 1000u, {0.0f, 0.0f, 0.0f, 0.0f, 0}, 1.0},
      {"front warm", kErhaiShadingFrontWarm, kSm8750CameraFront, 1632u, 1224u, 2048u, 1632.0, 1.0f, 1000u,
       {1.24f, 2.40f, 1.0f, 1.0f, 1}, 1.0},
  };
  const uint32_t dw = 1280u, dh = 720u, block = 8u;
  uint8_t *raw = (uint8_t *)malloc((size_t)2640u * 1560u);
  uint16_t *lin = (uint16_t *)malloc((size_t)2104u * 1560u * sizeof(uint16_t));
  float *gain = (float *)malloc((size_t)2104u * 1560u * sizeof(float));
  uint8_t *yuv = (uint8_t *)malloc((size_t)dw * dh * 3u / 2u);
  assert(raw && lin && gain && yuv);

  for (unsigned n = 0; n < sizeof(kCases) / sizeof(kCases[0]); ++n) {
    const uint32_t w = kCases[n].w, h = kCases[n].h;
    const double level = 800.0;
    fill_shaded(kCases[n].table, w, h, kCases[n].stride, kCases[n].field, level, raw, gain);
    ErhaiIspAwbState awb = kCases[n].awb;
    assert(erhaiIspRenderSensor(kCases[n].sensor, raw, (size_t)kCases[n].stride * h, w, h, kCases[n].stride,
                                kSm8750CameraBGGR, 64u, lin, (size_t)w * h, &awb, kCases[n].gain, kCases[n].exposure,
                                NULL, 1, yuv, dw, yuv + (size_t)dw * dh, dw, dw, dh) == 0);
    double worst = 0.0;
    for (uint32_t y = 0; y < h; y += block) {
      for (uint32_t x = 0; x < w; x += block) {
        double got[4] = {0}, want[4] = {0};
        for (uint32_t j = y; j < y + block; ++j) {
          for (uint32_t i = x; i < x + block; ++i) {
            const uint32_t c = ((j & 1u) << 1) | (i & 1u);
            const double g = gain[(size_t)j * w + i];
            got[c] += lin[(size_t)j * w + i];
            want[c] += level * (1.0 + kCases[n].keep * (g - 1.0)) / g;
          }
        }
        for (unsigned c = 0; c < 4u; ++c) worst = fmax(worst, fabs(got[c] / want[c] - 1.0));
      }
    }
    printf("lens shading, %s: at most %.2f %% off\n", kCases[n].name, worst * 100.0);
    assert(worst < 0.01);
  }

  // Zero-strength shading in dark rear and front scenes skips building the shading mesh entirely.
  {
    const ErhaiIspSensorParams *sp = erhaiIspSensorParams(kSm8750CameraRear);
    const ErhaiIspSensorParams *fp = erhaiIspSensorParams(kSm8750CameraFront);
    ErhaiIspAwbState darkAwb = {1.0f, 1.0f, 2.0f, 16.0f, 1};
    ErhaiIspShading scratch;
    assert(sp && erhaiIspShadingPrepare(&sp->shading, sp->rotate180, 2104u, 1560u, 16.0f, 3195u, &darkAwb, &scratch) == 0);
    assert(erhaiIspShadingPrepare(&sp->shading, sp->rotate180, 2104u, 1560u, 1.0f, 500u, &darkAwb, &scratch) == 1);
    assert(fp && erhaiIspShadingPrepare(&fp->shading, fp->rotate180, 1632u, 1224u, 64.0f, 10000u, &darkAwb, &scratch) == 0);
    assert(erhaiIspShadingPrepare(&fp->shading, fp->rotate180, 1632u, 1224u, 1.0f, 1000u, &darkAwb, &scratch) == 1);
  }

  // A clipped site stays at the clipping level, so that a blown highlight in a corner stays white.
  memset(raw, 0xff, (size_t)2640u * 1560u);
  ErhaiIspAwbState awb = {0};
  assert(erhaiIspRenderSensor(kSm8750CameraRear, raw, (size_t)2640u * 1560u, 2104u, 1560u, 2640u, kSm8750CameraBGGR, 64u,
                              lin, (size_t)2104u * 1560u, &awb, 1.0f, 500u, NULL, 1,
                              yuv, dw, yuv + (size_t)dw * dh, dw, dw, dh) == 0);
  for (size_t i = 0; i < (size_t)2104u * 1560u; ++i) assert(lin[i] == 1023u - 64u);

  free(raw);
  free(lin);
  free(gain);
  free(yuv);
}

int main(void)
{
  test_ccm_and_tone_lut_invariants();
  test_malvar_demosaic_invariants();
  test_bggr_rotation_and_colors();
  test_warm_awb_and_sc820cs_420v_bounds();
  test_denoise_2d_3d_edge_and_motion();
  test_edge_cases_strides_and_sanitization();
  test_camera_app_matches_extension_bgra();
  test_sensor_table_and_rear_formats();
  test_lens_shading();
  puts("erhai-camera-isp-host: PASS");
  return 0;
}
