// SPDX-License-Identifier: BSD-2-Clause-Patent
// Surfaces in Qualcomm's compression (UBWC 5.0) on the pipes that show the boot framebuffer: what MDSS and a pipe hold for them, and
// the pipe's words for plain rows, kept from the boot. Register facts: Linux msm (msm_mdss.c msm_mdss_6x_setup_ubwc, dpu_hw_sspp.c
// dpu_hw_setup_format_impl, dpu_hw_util.c dpu_setup_cdp, dpu_hw_catalog.c sc7180_qos_macrotile) for the SM8750's ubwc_5_0_hbb16.
#pragma once
#include "DpuHw.h"

namespace sm8750dpu {
namespace ubwc {

struct Word {
  uint32_t offset, value;
};
constexpr uint32_t kHighestBankBit = 16 - 13;
// MDSS top, one setting for every pipe: UBWC_STATIC (swizzle of levels 2 and 3, bank spread, highest bank bit, macrotiles), CTRL_2 (the
// version), PREDICTION_MODE. The GPU's NC_MODE_CNTL words (A830Regs.h) say the same.
constexpr Word kMdssWords[] = {{0x144, 6u | 1u << 3 | kHighestBankBit << 4 | 1u << 12}, {0x150, 4}, {0x154, 1}};
constexpr bool isMdssWord(uint64_t pa)
{
  for (const Word &w : kMdssWords)
    if (pa == kMdss + w.offset) return true;
  return false;
}

constexpr uint32_t kFormatFrameMask = 3u << 30, kFormatFrameUbwc = 2u << 30;   // SRC_FORMAT
// SRC_FORMAT: ten bits a colour and two of alpha, whatever the fields of each channel say (dpu_hw_sspp.c, MSM_FORMAT_IS_DX). All
// compressed frames have them (SurfacePixels.h), and the pingpong blocks' dither makes the panel's eight of them.
constexpr uint32_t kFormatTenBit = 1u << 14;
constexpr uint32_t kOpModeDecompress = 1;                                       // SRC_OP_MODE
constexpr uint32_t kErrorClear = 1u << 31;                                      // UBWC_ERROR_STATUS
// The unpack order is R, G, B, A, the only one the decoder knows.
constexpr Word kPipeWords[] = {
  {kUnpack, 3u << 24 | 1u << 16 | 0u << 8 | 2u}, {kUbwcStatic, 1u << 31 | 1u << 30}, {kFetchConfig, 0x87u | kHighestBankBit << 18},
  {kCdpCntl, 0xf}, {kCreqLut0, 0x44556677}, {kCreqLut1, 0x00112233},
};
constexpr unsigned kPipeWordCount = sizeof kPipeWords / sizeof kPipeWords[0];

// The boot's words of one pipe, for plain rows.
struct PlainRows {
  uint32_t word[kPipeWordCount] = {}, opMode = 0, flagsAddress = 0, flagsStride = 0;
  template <class Hw>
  void capture(Hw &hw, uint64_t pipe)
  {
    for (unsigned i = 0; i < kPipeWordCount; ++i) word[i] = hw.rd(pipe + kPipeWords[i].offset);
    opMode = hw.rd(pipe + kOpMode);
    flagsAddress = hw.rd(pipe + kSrc2Addr);
    flagsStride = hw.rd(pipe + kYStride1);
  }
  template <class Hw>
  void restore(Hw &hw, uint64_t pipe) const
  {
    for (unsigned i = 0; i < kPipeWordCount; ++i) hw.wr(pipe + kPipeWords[i].offset, word[i]);
    hw.wr(pipe + kSrc2Addr, flagsAddress);
    hw.wr(pipe + kYStride1, flagsStride);
  }
};

}  // namespace ubwc
}  // namespace sm8750dpu
