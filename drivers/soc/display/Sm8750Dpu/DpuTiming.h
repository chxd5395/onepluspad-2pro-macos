// SPDX-License-Identifier: BSD-2-Clause-Patent
// A lit video-mode panel from one of the board's modes to another. They share the links' clock and differ in the blanking alone, which
// the panel follows without a command (the stock device tree's dfps_immediate_porch_mode_both_hv_porch), so the DSI hosts and the timing
// engines only have to take the new words at the same frame's start. Portable (tests/dpu_refresh_host.cpp); the Io is DpuSlices.h's
// with, instead of its guard,
//   void wr(uint64_t pa, uint32_t v)      a 32-bit store, done before the next one
//   bool bandwidth(uint32_t kbps)         the panel's scanout reads this much of the DRAM from now on; false when that is not granted
#pragma once
#include "DpuColdLink.h"
#include "DpuSlices.h"

namespace sm8750dpu {
namespace timing {

using namespace slices;

using sm8750dpu::kStillHz;
constexpr uint32_t kLatchUs = 84000;   // msm dpu_encoder_phys.h KICKOFF_TIMEOUT_MS
// INTF_CONFIG2 (sde_hw_intf_setup_timing_engine for DPU 12): the peripherals latch with the flush, and at INTF_PROG_DR_START's line.
constexpr uint32_t kDynamicRefresh = 1u << 24 | 1u << 28;

// The next frame's fetch starts on the second line of the front porch, where the boot loader has it. sde_encoder_phys_vid.c's
// programmable_fetch_get_num_lines() comes to the same line at 144 and 90 Hz, where the front porch is all there is to add.
constexpr unsigned fetchLine(const cold::LinkTiming &t) { return t.vtotal - t.vfp + 1; }

// sde_hw_intf_avr_setup extends the frame by whole lines before converting to pixel clocks.
constexpr uint32_t stillPeriod(const cold::LinkTiming &t, unsigned hz)
{
  return uint32_t(uint64_t(t.vtotal) * hz / kStillHz * t.htotal);
}

template <class Io>
void stage(Io &io, const cold::Image &to, unsigned hz)
{
  // Qualcomm dsi_ctrl_async_timing_update(), the clock's master first.
  for (unsigned l = 0; l < kPanelLinks; ++l) {
    io.wr(dsiReg(l, kDsiTimingDb), 1);
    io.wr(dsiReg(l, kDsiActiveH), to.dsi.activeH);
    io.wr(dsiReg(l, kDsiActiveV), to.dsi.activeV);
    io.wr(dsiReg(l, kDsiTotal), to.dsi.total);
    io.wr(dsiReg(l, kDsiActiveHsync), to.dsi.activeHsync);
    io.wr(dsiReg(l, kDsiVsyncVpos), to.dsi.vsyncVpos);
    io.wr(dsiReg(l, kDsiTimingFlush), 1);
  }
  const unsigned fetch = fetchLine(to.timing);
  for (unsigned i = 1; i <= kPanelLinks; ++i) {
    io.wr(intfReg(i, kIntfHsyncCtl), to.intf.hsyncCtl);
    io.wr(intfReg(i, kIntfVsyncPeriod), to.intf.vsyncPeriod);
    io.wr(intfReg(i, kIntfAvrVtotal), stillPeriod(to.timing, hz));
    io.wr(intfReg(i, kIntfVsyncWidth), to.intf.vsyncWidth);
    io.wr(intfReg(i, kIntfDispVStart), to.intf.dispVStart);
    io.wr(intfReg(i, kIntfDispVEnd), to.intf.dispVEnd);
    io.wr(intfReg(i, kIntfDispHctl), to.intf.dispHctl);
    io.wr(intfReg(i, kIntfDataHctl), to.intf.dataHctl);
    io.wr(intfReg(i, kIntfConfig2), io.rd(intfReg(i, kIntfConfig2)) | kDynamicRefresh);
    io.wr(intfReg(i, kIntfProgFetch), fetch * to.timing.htotal + 1);
    // One line earlier, sde's number, the engines take the words a frame after the hosts on this panel.
    io.wr(intfReg(i, kIntfProgDrStart), fetch);
  }
}

// Null once `to` is scanned out, else why not, and `from` runs on. The caller keeps every other flush of the CTL out.
template <class Io>
const char *change(Io &io, unsigned ctl, const Mode &from, const Mode &to)
{
  cold::Image now, next;
  if (!cold::image(from, &now) || !cold::image(to, &next)) return "no link timing for the mode";
  if (waitFlush(io, ctl, ~0u, kLatchUs) < 0) return "an earlier flush is still pending";
  if (scanoutKbps(to) > scanoutKbps(from) && !io.bandwidth(scanoutKbps(to))) return "no DRAM bandwidth";

  // All words in one frame: from the first half of its picture there is time for them before it ends.
  const cold::LinkTiming &t = now.timing;
  const unsigned first = t.vsync + t.vbp, last = first + t.vactive / 2;
  uintptr_t interrupts;
  for (;;) {
    if (!waitLines(io, first, last, t.vtotal, kLatchUs, uint32_t(t.htotal * 1000000000ull / now.rate.pclkHz))) return "the panel is not scanned";
    interrupts = io.irqOff();
    const uint32_t line = io.rd(intfReg(1, kIntfLineCount));
    if (line >= first && line <= last) break;
    io.irqRestore(interrupts);
  }
  const auto put = [&](const cold::Image &image, const Mode &mode) {
    stage(io, image, mode.hz);
    io.wr(ctlReg(ctl, kCtlIntfFlush), kIntfFlushDsi);
    io.wr(ctlReg(ctl, kCtlFlush), kFlushIntf);
  };
  const auto taken = [&]() -> const char * {
    // The frame's end, and dsi_ctrl_timing_db_update()'s longest wait after it.
    Frames edge;
    const bool ended = waitFrameEdge(io, kLatchUs, &edge);
    io.sleepMs(2);
    for (unsigned l = 0; l < kPanelLinks; ++l) {
      io.wr(dsiReg(l, kDsiTimingFlush), 0);
      io.wr(dsiReg(l, kDsiTimingDb), 0);
    }
    if (!ended) return "no frame followed";
    return waitFlush(io, ctl, kFlushIntf, kLatchUs) < 0 ? "the timing engines did not take the mode" : nullptr;
  };
  put(next, to);
  io.irqRestore(interrupts);
  const char *why = taken();
  if (why) {   // else the next wake starts the engines with the words of the mode that was refused
    put(now, from);
    taken();
  }
  const uint32_t runs = scanoutKbps(why ? from : to);
  if (runs < scanoutKbps(from) || runs < scanoutKbps(to)) io.bandwidth(runs);
  return why;
}

// The engines' adaptive refresh (Qualcomm sde_hw_intf_avr_setup(), continuous): from here on a 1 in INTF_AVR_CONTROL stretches the
// front porch up to kStillHz's frame, and a 0 in it starts the next frame at once. False: a 1 would stop the scanout.
template <class Io>
bool prepareStill(Io &io, unsigned ctl, const Mode &mode)
{
  cold::Image now;
  if (!cold::image(mode, &now) || waitFlush(io, ctl, ~0u, kLatchUs) < 0) return false;
  for (unsigned l = 0; l < kPanelLinks; ++l) io.wr(dsiReg(l, kDsiVidCfg0), io.rd(dsiReg(l, kDsiVidCfg0)) | kDsiVidAvr);
  for (unsigned i = 1; i <= kPanelLinks; ++i) {
    io.wr(intfReg(i, kIntfAvrMode), 0);
    io.wr(intfReg(i, kIntfAvrVtotal), stillPeriod(now.timing, mode.hz));
  }
  io.wr(ctlReg(ctl, kCtlIntfFlush), kIntfFlushDsi);
  io.wr(ctlReg(ctl, kCtlFlush), kFlushIntf);
  return waitFlush(io, ctl, kFlushIntf, kLatchUs) >= 0;
}

}  // namespace timing
}  // namespace sm8750dpu
