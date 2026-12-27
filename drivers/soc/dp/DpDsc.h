// SPDX-License-Identifier: GPL-2.0-only
// VESA DSC for a DisplayPort stream the link cannot carry as it is, 8 bits per component and per pixel: what the sink decodes, the
// slices and rate control for a timing and the picture parameter set. Linux drivers/gpu/drm/display/drm_dsc_helper.c; the slices and
// their height are Qualcomm's (msm/dp/dp_panel.c dp_panel_dsc_prepare_basic_params).
#pragma once
#include <Sm8750DpuOutput.h>
#include <stddef.h>
#include <stdint.h>

namespace sm8750dp {

struct DpDscSinkCaps {
  uint8_t versionMinor = 0;   // DSC 1.1 or 1.2; 0: nothing this driver sends
  uint8_t slices = 0;         // DP_DSC_SLICE_CAP_1
  uint8_t lineBufDepth = 0;
  bool blockPred = false;
  uint32_t maxSliceWidth = 0, sliceKhz = 0;
};

// DPCD 0x060 on (drm_dp.h DP_DSC_*).
constexpr DpDscSinkCaps dpDscSinkCaps(const uint8_t (&dpcd)[16])
{
  constexpr uint16_t kSliceMhz[16] = {0, 340, 400, 450, 500, 550, 600, 650, 700, 750, 800, 850, 900, 950, 1000, 170};
  const uint8_t minor = dpcd[1] >> 4;
  const bool rgb8 = dpcd[9] & 1 && dpcd[10] & 2;
  if (!(dpcd[0] & 1) || (dpcd[1] & 0xf) != 1 || (minor != 1 && minor != 2) || !rgb8) return {};
  // The depth is 9 to 16 bits by its code, or 8 at code 8. RGB of 8 bits needs no more than 9.
  return {minor, dpcd[4], uint8_t((dpcd[5] & 0xf) == 8 ? 8 : 9), bool(dpcd[6] & 1), dpcd[12] * 320u,
          kSliceMhz[dpcd[11] & 0xf] * 1000u};
}

// Its slices are 0 when the sink or the encoders cannot do it: the two make one or two of a line each, at slice_per_line_tbl's 340 MHz.
constexpr Sm8750DpuDscConfig dpDscConfig(uint16_t width, uint16_t height, uint32_t pixelKhz, const DpDscSinkCaps &sink)
{
  using Dsc = Sm8750DpuDscConfig;
  Dsc c{};
  constexpr uint16_t kHeights[] = {108, 16, 12, 15};
  const uint32_t sliceKhz = sink.sliceKhz < 340000 ? sink.sliceKhz : 340000;
  for (uint8_t n = 2; n <= 4 && !c.slices; n *= 2)
    if (sink.slices >> (n - 1) & 1 && width % n == 0 && width / n <= sink.maxSliceWidth && pixelKhz <= n * sliceKhz) c.slices = n;
  for (const uint16_t h : kHeights)
    if (!c.sliceHeight && height % h == 0) c.sliceHeight = h;
  if (!sink.versionMinor || !c.slices || !c.sliceHeight) return {};
  c.versionMinor = sink.versionMinor;
  c.lineBufDepth = sink.lineBufDepth;
  c.blockPred = sink.blockPred;
  c.width = width;
  c.height = height;
  c.sliceWidth = uint16_t(width / c.slices);

  // drm_dsc_compute_rc_parameters
  constexpr uint32_t kMuxWord = 48;
  const uint32_t groups = (c.sliceWidth + 2u) / 3, sliceBits = 8u * c.sliceWidth * c.sliceHeight;
  uint32_t extra = 3 * (kMuxWord + (4 * Dsc::kBpc + 4) - 2);
  while (extra && (sliceBits - extra) % kMuxWord) --extra;
  const uint32_t transmitted = Dsc::kInitialXmitDelay * Dsc::kBpp;
  c.finalOffset = uint16_t(Dsc::kRcModelSize - transmitted + extra);
  c.nflBpgOffset = uint16_t(((Dsc::kFirstLineBpgOffset << 11) + c.sliceHeight - 2) / (c.sliceHeight - 1u));
  c.sliceBpgOffset = uint16_t((((Dsc::kRcModelSize - Dsc::kInitialOffset + extra) << 11) + groups * c.sliceHeight - 1) / (groups * c.sliceHeight));
  const uint32_t finalScale = 8 * Dsc::kRcModelSize / (Dsc::kRcModelSize - c.finalOffset);
  c.scaleIncrementInterval = uint16_t((uint32_t(c.finalOffset) << 11) / ((uint32_t(c.nflBpgOffset) + c.sliceBpgOffset) * (finalScale - 9)));
  c.scaleDecrementInterval = uint16_t(groups / (Dsc::kInitialScaleValue - 8));
  const uint32_t buffered = Dsc::kRcModelSize - Dsc::kInitialOffset + transmitted + groups * Dsc::kFirstLineBpgOffset;
  c.initialDecDelay = uint16_t((buffered + Dsc::kBpp - 1) / Dsc::kBpp - Dsc::kInitialXmitDelay);
  return c;
}

constexpr size_t kDpPpsBytes = 88;   // of the packet's 128, the rest 0 for RGB

// drm_dsc_pps_payload_pack: big-endian fields, those left out are 0.
constexpr void dpDscPps(const Sm8750DpuDscConfig &c, uint8_t (&pps)[kDpPpsBytes])
{
  using Dsc = Sm8750DpuDscConfig;
  for (uint8_t &byte : pps) byte = 0;
  const auto put = [&pps](size_t at, uint32_t v) {
    pps[at] = uint8_t(v >> 8);
    pps[at + 1] = uint8_t(v);
  };
  pps[0] = uint8_t(1 << 4 | c.versionMinor);
  pps[3] = uint8_t(Dsc::kBpc << 4 | c.lineBufDepth);
  put(4, uint32_t(c.blockPred) << 13 | 1 << 12 | Dsc::kBpp << 4);   // convert_rgb
  put(6, c.height);
  put(8, c.width);
  put(10, c.sliceHeight);
  put(12, c.sliceWidth);
  put(14, c.sliceWidth);
  put(16, Dsc::kInitialXmitDelay);
  put(18, c.initialDecDelay);
  pps[21] = Dsc::kInitialScaleValue;
  put(22, c.scaleIncrementInterval);
  put(24, c.scaleDecrementInterval);
  pps[27] = Dsc::kFirstLineBpgOffset;
  put(28, c.nflBpgOffset);
  put(30, c.sliceBpgOffset);
  put(32, Dsc::kInitialOffset);
  put(34, c.finalOffset);
  pps[36] = Dsc::kFlatnessMinQp;
  pps[37] = Dsc::kFlatnessMaxQp;
  put(38, Dsc::kRcModelSize);
  pps[40] = Dsc::kRcEdgeFactor;
  pps[41] = pps[42] = Dsc::kRcQuantIncrLimit;
  pps[43] = Dsc::kRcTgtOffset << 4 | Dsc::kRcTgtOffset;
  for (size_t i = 0; i < 14; ++i) pps[44 + i] = Dsc::kRcBufThresh[i];
  for (size_t i = 0; i < 15; ++i) {
    const Dsc::Range &r = c.rcRanges()[i];
    put(58 + 2 * i, uint32_t(r.minQp) << 11 | uint32_t(r.maxQp) << 6 | (uint8_t(r.bpgOffset) & 0x3f));
  }
}

}  // namespace sm8750dp
