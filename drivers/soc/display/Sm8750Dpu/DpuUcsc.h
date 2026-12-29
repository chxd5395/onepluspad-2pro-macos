// SPDX-License-Identifier: BSD-2-Clause-Patent
// UCSC v1.1, the colour block of every VIG and DMA pipe: de-gamma, a matrix, re-gamma, in floating point, before the blend. Registers:
// Qualcomm's sde_hw_color_proc_v4.c (sde_setup_ucsc_{igc,csc,gc}v1_common, ucsc_setup_int2fp_fp2int), offsets in its sun-sde-common.dtsi.
#pragma once
#include "DpuCursor.h"
#include "DpuPcc.h"

namespace sm8750dpu {
namespace ucsc {

// The panel's blocks: the VIG pipes' two rects and the cursor's pipes.
constexpr uint64_t kBlocks[] = {
  slices::ucscReg(0, 0, 0), slices::ucscReg(0, 1, 0), slices::ucscReg(1, 0, 0), slices::ucscReg(1, 1, 0), slices::ucscReg(2, 0, 0),
  slices::ucscReg(2, 1, 0), slices::ucscReg(3, 0, 0), slices::ucscReg(3, 1, 0), slices::ucscReg(cursor::kPanelPlane.side[0].pipe, 0, 0),
  slices::ucscReg(cursor::kPanelPlane.side[1].pipe, 0, 0)};
constexpr unsigned kBlockCount = sizeof kBlocks / sizeof kBlocks[0];

// The control word: IGC enable and gamma 2.2; CSC enable; GC enable and gamma 2.2; the conversions from and to the pipe's integers,
// which any of these needs. kOwned: those fields whole. Un-premultiply (bits 0, 18) is never used, alpha dither (17) not touched.
constexpr uint32_t kIgc = 1u << 1 | 1u << 9, kOn = 1u << 2, kGc = 1u << 4 | 1u << 6, kConvert = 1u << 20 | 1u << 21;
constexpr uint32_t kControl = kIgc | kOn | kGc | kConvert, kOwned = 0x702u | kOn | 0xf8u | kConvert;

// Q16.16 to an IEEE half float, rounded to nearest. The magnitude is below 2^15.
constexpr uint32_t half(int32_t q16)
{
  const uint32_t sign = q16 < 0 ? 0x8000u : 0, a = q16 < 0 ? 0u - uint32_t(q16) : uint32_t(q16);
  if (a < 4) return a ? sign | a << 8 : 0;   // below 2^-14: subnormal, in steps of 2^-24
  const unsigned top = 31 - unsigned(__builtin_clz(a));
  const uint32_t m = top <= 10 ? a << (10 - top) : (a + (1u << (top - 11))) >> (top - 10);
  return sign | (((top - 1) << 10) + (m - 1024));   // a mantissa rounded up to 2 carries into the exponent
}

// The block's words from +0. The coefficients are drm_msm_ucsc_csc's, the type of drm_msm_fp16_csc: half floats, two a word, low half
// first: rows for R, G, B of three gains and an offset, then the lowest and highest value of R, G, B and a fourth pair (the matrices of
// Qualcomm's display HAL, sde-drm/drm_plane.cpp csc_fp16_convert). That UCSC reads them as FP16's block does is inferred from the
// shared type. All zero: off.
struct Words {
  uint32_t w[kUcscWords] = {};
  constexpr bool operator==(const Words &) const = default;
};
constexpr Words words(const pcc::Matrix &linear)
{
  Words r;
  r.w[0] = kControl;
  for (unsigned o = 0; o < 3; ++o) {
    r.w[1 + 2 * o] = half(linear.m[o][0]) | half(linear.m[o][1]) << 16;
    r.w[2 + 2 * o] = half(linear.m[o][2]);
  }
  for (unsigned k = 7; k < kUcscWords; ++k) r.w[k] = half(pcc::kOne) << 16;   // 0 to 1
  return r;
}

struct Staged {
  uint32_t flush = 0;                    // CTL_FLUSH bits of the pipes that scan
  unsigned refused = 0;
  uint64_t control[2 * kPipeCount] = {};
  unsigned count = 0;
  uint32_t readback[kUcscWords] = {};    // of the first block (holds())
};
// Every rect the panel's CTL scans, and the cursor's pipes: one that is idle latches its words with the flush that starts it.
template <class Io>
Staged stage(Io &io, unsigned ctl, const Words &words)
{
  Staged s;
  const auto wr = [&](uint64_t pa, uint32_t v) { s.refused += !io.wr(pa, v); };
  const uint32_t active = io.rd(slices::ctlReg(ctl, kCtlFetchActive)) | io.rd(slices::ctlReg(ctl, kCtlPipeActive));
  for (unsigned p = 0; p < kPipeCount; ++p) {
    const bool scans = active >> kPipes[p].activeBit & 1u;
    bool cursor = false;
    for (unsigned i = 0; i < cursor::kPanelPlane.sides; ++i) cursor |= cursor::kPanelPlane.side[i].pipe == p;
    if (!scans && !cursor) continue;
    if (scans) s.flush |= 1u << kPipes[p].flushBit;
    const unsigned rects = scans && (io.rd(kMdp + kPipes[p].base + kMultirect) & 1u) ? 2 : 1;
    for (unsigned r = 0; r < rects; ++r) {
      const uint64_t control = s.control[s.count++] = slices::ucscReg(p, r, 0);
      if (words.w[0])
        for (unsigned k = 1; k < kUcscWords; ++k) wr(control + 4 * k, words.w[k]);
      wr(control, (io.rd(control) & ~kOwned) | words.w[0]);
    }
  }
  return s;
}
// Whether the control words read back as staged. Qualcomm's driver reads that word alone, so the coefficients are only reported.
template <class Io>
bool holds(Io &io, Staged &s, const Words &words)
{
  bool same = true;
  for (unsigned i = 0; i < s.count; ++i) same &= (io.rd(s.control[i]) & kOwned) == words.w[0];
  for (unsigned k = 0; k < kUcscWords; ++k) s.readback[k] = io.rd(s.control[0] + 4 * k);
  return same;
}

}  // namespace ucsc
}  // namespace sm8750dpu
