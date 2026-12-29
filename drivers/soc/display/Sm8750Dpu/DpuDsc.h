// SPDX-License-Identifier: BSD-2-Clause-Patent
// The external picture's DSC encoders, both of the third DSC block: the first two blocks are the panel's. Registers and values: Linux
// drm/msm/disp/dpu1 dpu_hw_dsc_1_2.c and dpu_encoder.c for two encoders that share a line (DSC_MODE_SPLIT_PANEL), multiplexed into one
// stream (DSC_MODE_MULTIPLEX) for a video interface.
#pragma once
#include "DpuHw.h"
#include "Sm8750DpuOutput.h"

namespace sm8750dpu {
namespace dsc {

constexpr uint32_t kEncoders = 3u << 4;   // CTL's bits
constexpr uint64_t kBlock = kMdp + kDscBase + kDscStride * 2;
constexpr uint32_t kDfCtrl = 0x00, kMainConf = 0x30;                                   // DSC_ENC
constexpr uint32_t kMux = 0x00, kCfg = 0x04, kMergeEn = 0x10, kMergeCfg = 0x14;        // DSC_CTL
constexpr uint32_t kNoPingpong = 0xf;

// dpu_encoder_dsc_initial_line_calc. The multiplexer holds a chunk back, a byte per pixel.
constexpr uint32_t initialLines(const Sm8750DpuDscConfig &c)
{
  constexpr uint32_t kMuxWord = 48, kSsmDelay = 4 * (Sm8750DpuDscConfig::kBpc + 3) + kMuxWord - 1, kOutputBits = 64;
  const uint32_t latency = c.kInitialXmitDelay + 28 + 3 * (kSsmDelay + 2) * (c.slices / 2) + (9 * kOutputBits + kMuxWord + c.kBpp - 1) / c.kBpp + 1;
  return (latency + c.sliceWidth + c.sliceWidth - 1) / c.sliceWidth;
}

// An encoder, 0 or 1, for the half of the picture its PINGPONG brings.
template <class Hw>
void start(Hw &hw, unsigned encoder, const Sm8750DpuDscConfig &c, unsigned pingpong)
{
  const uint64_t enc = kBlock + kDscEnc[encoder], ctl = kBlock + kDscCtl[encoder];
  const uint32_t slices = c.slices / 2u;
  hw.wr(kBlock, slices << 7 | 3);
  hw.wr(enc + kDfCtrl, (2400 / slices / 2 - 1) << 18 | 1u << 9 | initialLines(c));   // the output buffer's last address; video

  const auto &r = c.rcRanges();
  const auto &t = c.kRcBufThresh;
  const auto minQp = [&r](unsigned i) { return r[i].minQp | r[i + 1].minQp << 5 | r[i + 2].minQp << 10 | r[i + 3].minQp << 15 | r[i + 4].minQp << 20; };
  const auto maxQp = [&r](unsigned i) { return r[i].maxQp | r[i + 1].maxQp << 5 | r[i + 2].maxQp << 10 | r[i + 3].maxQp << 15 | r[i + 4].maxQp << 20; };
  const auto bpg = [&r](unsigned i) {
    uint32_t v = 0;
    for (unsigned k = 0; k < 5; ++k) v |= (uint32_t(r[i + k].bpgOffset) & 0x3f) << 6 * k;
    return v;
  };
  const uint32_t words[] = {
    uint32_t(c.versionMinor) << 28 | uint32_t(c.blockPred) << 20 | c.kBpp << 14 | uint32_t(c.lineBufDepth) << 6 | 1u << 4 | c.kBpc,
    uint32_t(c.height) << 16 | c.width,
    uint32_t(c.sliceHeight) << 16 | c.sliceWidth,
    c.sliceWidth,
    uint32_t(c.initialDecDelay) << 16 | c.kInitialXmitDelay,
    c.kInitialScaleValue,
    uint32_t(c.scaleDecrementInterval) << 16 | c.scaleIncrementInterval,
    c.kFirstLineBpgOffset,
    uint32_t(c.sliceBpgOffset) << 16 | c.nflBpgOffset,
    uint32_t(c.finalOffset) << 16 | c.kInitialOffset,
    0,
    2u << 10 | c.kFlatnessMaxQp << 5 | c.kFlatnessMinQp,
    c.kRcModelSize,
    c.kRcTgtOffset << 24 | c.kRcTgtOffset << 20 | c.kRcQuantIncrLimit << 13 | c.kRcQuantIncrLimit << 8 | c.kRcEdgeFactor,
    uint32_t(t[3]) << 24 | t[2] << 16 | t[1] << 8 | t[0],
    uint32_t(t[7]) << 24 | t[6] << 16 | t[5] << 8 | t[4],
    uint32_t(t[11]) << 24 | t[10] << 16 | t[9] << 8 | t[8],
    uint32_t(t[13]) << 8 | t[12],
    uint32_t(minQp(0)), uint32_t(minQp(5)), uint32_t(minQp(10)),
    uint32_t(maxQp(0)), uint32_t(maxQp(5)), uint32_t(maxQp(10)),
    bpg(0), bpg(5), bpg(10),
  };
  uint64_t at = enc + kMainConf;
  for (const uint32_t word : words) {
    hw.wr(at, word);
    at += 4;
  }
  hw.wr(ctl + kCfg, 1u << 13 | 1u << 12 | 1u << 11 | 1);   // multiplexed, split, 8 bits per component, on
  hw.wr(ctl + kMergeCfg, 0);
  hw.wr(ctl + kMergeEn, 0);
  hw.wr(ctl + kMux, pingpong & 7);
}

template <class Hw>
void stop(Hw &hw, unsigned encoder)
{
  const uint64_t enc = kBlock + kDscEnc[encoder], ctl = kBlock + kDscCtl[encoder];
  hw.wr(ctl + kCfg, 0);
  hw.wr(enc + kDfCtrl, 0);
  hw.wr(enc + kMainConf, 0);
  hw.wr(ctl + kMux, kNoPingpong);
}

}  // namespace dsc
}  // namespace sm8750dpu
