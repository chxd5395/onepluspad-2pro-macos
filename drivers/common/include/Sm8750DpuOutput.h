// SPDX-License-Identifier: BSD-2-Clause-Patent
// The Sm8750Dpu service's external output, header only: no link dependency. The driver of the DisplayPort controller finds the service
// by its class name and calls
//   service->callPlatformFunction("Sm8750DpuOutput", false, request, nullptr, nullptr, nullptr)
// Hold comes before any register of the display subsystem is touched and release after the last: the display's power stays in between,
// also through a sleep of the panel. Start wants the pixel clock running and stop wants it running still. Between the two the output
// shows black, then what the flips that name it bring (Sm8750DpuFlipClient.h). All block: call them from a thread.
#ifndef SM8750_DPU_OUTPUT_H
#define SM8750_DPU_OUTPUT_H
#include <stdint.h>

#define kSm8750DpuOutputFunction "Sm8750DpuOutput"
#define kSm8750DpuOutputVersion 1u

struct Sm8750DpuTiming {
  uint32_t width, hfp, hsync, hbp;
  uint32_t height, vfp, vsync, vbp;
  uint32_t pixelKhz;
  bool hsyncLow, vsyncLow;   // the pulse is low
  constexpr bool operator==(const Sm8750DpuTiming &) const = default;
  constexpr uint32_t htotal() const { return width + hfp + hsync + hbp; }
  constexpr uint32_t vtotal() const { return height + vfp + vsync + vbp; }
};

// The mixers a timing takes, 0 when two are too few. Linux: DEFAULT_DPU_OUTPUT_LINE_WIDTH a mixer, and its part of the lines at
// dpu_plane.c _dpu_plane_calc_clk's rate with clk_inefficiency_factor 105, under the MDP clock's 575 MHz. A compressed timing takes
// both: each has an encoder behind it.
constexpr uint32_t kSm8750DpuMixerWidth = 2560, kSm8750DpuMdpKhz = 575000;
constexpr unsigned sm8750DpuMixers(const Sm8750DpuTiming &t, bool dsc = false)
{
  if (!t.width || !t.height || !t.pixelKhz) return 0;
  const uint64_t khz = uint64_t(t.pixelKhz) * t.width / t.htotal() * 105 / 100;
  for (unsigned n = dsc ? 2 : 1; n <= 2; ++n)
    if (t.width <= n * kSm8750DpuMixerWidth && khz <= uint64_t(n) * kSm8750DpuMdpKhz && t.width % n == 0) return n;
  return 0;
}

// A picture compressed with VESA DSC at 8 bits per component and per pixel, RGB, in the terms of Linux's drm_dsc_config. The constants are
// the rate control of drm_dsc_helper.c at these depths, which the encoders and the sink's picture parameter set are both given.
struct Sm8750DpuDscConfig {
  static constexpr uint32_t kBpc = 8, kBpp = 8;
  static constexpr uint32_t kInitialXmitDelay = 512, kInitialScaleValue = 32, kInitialOffset = 6144, kFirstLineBpgOffset = 12;
  static constexpr uint32_t kFlatnessMinQp = 3, kFlatnessMaxQp = 12, kRcModelSize = 8192, kRcEdgeFactor = 6, kRcQuantIncrLimit = 11,
                            kRcTgtOffset = 3;
  static constexpr uint8_t kRcBufThresh[14] = {14, 28, 42, 56, 70, 84, 98, 105, 112, 119, 121, 123, 125, 126};
  struct Range {
    uint8_t minQp, maxQp;
    int8_t bpgOffset;
  };
  // rc_parameters_pre_scr and rc_parameters_1_2_444, which differ in the last five.
  static constexpr Range kRcRanges[2][15] = {
    {{0, 4, 2}, {0, 4, 0}, {1, 5, 0}, {1, 6, -2}, {3, 7, -4}, {3, 7, -6}, {3, 7, -8}, {3, 8, -8}, {3, 9, -8}, {3, 10, -10},
     {5, 11, -10}, {5, 12, -12}, {5, 13, -12}, {7, 13, -12}, {13, 15, -12}},
    {{0, 4, 2}, {0, 4, 0}, {1, 5, 0}, {1, 6, -2}, {3, 7, -4}, {3, 7, -6}, {3, 7, -8}, {3, 8, -8}, {3, 9, -8}, {3, 10, -10},
     {5, 10, -10}, {5, 11, -12}, {5, 11, -12}, {9, 12, -12}, {12, 13, -12}},
  };

  uint8_t slices;         // of a line, 2 or 4; 0: not compressed
  uint8_t versionMinor;   // DSC 1.1 or 1.2
  uint8_t lineBufDepth;
  bool blockPred;
  uint16_t width, height, sliceWidth, sliceHeight;   // at a byte per pixel a slice's chunk is as long as it is wide
  uint16_t initialDecDelay, scaleIncrementInterval, scaleDecrementInterval, nflBpgOffset, sliceBpgOffset, finalOffset;

  constexpr const Range (&rcRanges() const)[15] { return kRcRanges[versionMinor == 2]; }
  constexpr uint32_t lineClocks() const { return (width + 5u) / 6; }   // INTF0's of two pixels, six bytes each
};

enum Sm8750DpuOutputOp : uint32_t {
  kSm8750DpuOutputHold = 0,    // waits a second for the panel's path, whose translation the output shares: kIOReturnNotReady
  kSm8750DpuOutputStart,       // the timing
  kSm8750DpuOutputStop,        // every window let go when it returns
  kSm8750DpuOutputRelease,
};

struct Sm8750DpuOutputRequest {
  uint32_t size;      // sizeof(Sm8750DpuOutputRequest)
  uint32_t version;   // kSm8750DpuOutputVersion
  uint32_t op;        // Sm8750DpuOutputOp
  Sm8750DpuTiming timing;
  Sm8750DpuDscConfig dsc;
};

#endif
