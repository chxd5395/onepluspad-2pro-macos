// SPDX-License-Identifier: BSD-2-Clause-Patent
// Sm8750Dpu's cold path: the bonded DSI display powered off the way Linux powers it off, and rebuilt from power-off, so that system
// sleep can let MMCX (and with it CX) collapse. Portable (host tests in tests/cold-path.cpp): the hardware is reached through an
// Io; the caller stops both timing engines before the power-off and starts them after the power-on (dpu/SleepScanout.h).
//
// Depths, each adding to the one before:
//   1 panel  off: the hosts disabled (msm_dsi_host_disable), display-off, sleep-in, reset asserted, LCD bias off, vddio off.
//            On: vddio, bias, the reset pulse, the board's on-commands, sleep-out, display-on (csot_xn242_prepare). The DSI
//            hosts, PHYs, clocks and the DPU keep their power.
//   2 link   + off: both hosts' link clocks, the DSI PLL and both PHYs (msm_dsi_host_power_off, dsi_pll_7nm_vco_unprepare,
//            dsi_7nm_phy_disable). On: both PHYs, the PLL, the link clocks, the hosts, the PHY retime FIFOs and the bonded
//            controller reset, before the panel.
//   3 mdss   + off: VBIF's AXI port halted, the DPU and MDSS clocks off or parked, GCC's display AXI clock, the MDSS GDSC and the
//            DISPCC PLLs the MDP and AHB sources run on (dpu_runtime_suspend, msm_mdss_disable, gdsc_disable). The caller then lets
//            MMCX go in sleep. On: those PLLs, the GDSC, the clocks, MDSS's UBWC words, VBIF and, after the panel is up, the DPU's
//            configuration and its flush.
// Linux is read as the specification only: drm/msm dsi_manager.c, dsi_host.c, phy/dsi_phy_7nm.c (the 3 nm V7.2 PHY), disp/dpu1
// (dpu_kms.c, dpu_hw_ctl.c, dpu_hw_vbif.c), msm_mdss.c, clk/qcom dispcc-sm8750.c, clk-alpha-pll.c (TAYCAN_ELU: the Lucid EVO enable
// and disable), clk-rcg2.c, clk-branch.c, gdsc.c, and panel-novatek-nt36536.c. The values are the boot chain's, read from the running
// hardware at sleep entry (capture): where Linux computes a different word (PHY timing, CTRL_2, LANE_CTRL1, RESCODE_TOP, DPHY_SOT,
// CLK_CFG1; DSI LANE_CTRL; the DSC output buffer word), the boot's is the one this panel shows a picture with. The DPU words also
// carry what this driver programmed since boot (the flipped surfaces, the scalers, PCC).
//
// Power and clocks behind every access (nothing is loaded or stored outside these):
//   TLMM (the panel's three pins)     always on.
//   DISPCC, GCC                       MMCX and GCC's display AHB clock (critical): up while awake; after a sleep only behind the
//                                     caller's completed ACTIVE MMCX vote.
//   MDSS, DPU, VBIF, DSI PHY          the MDSS GDSC and the MDSS AHB clock: loaded before mdssOff starts, after mdssOn's GDSC poll.
//   DSI PLL                           + that PHY's CTRL_0 bits 6 and 5 (digital top and PLL bias), as Linux has before each access.
//   DSI host                          + the host's escape, byte and pixel clocks.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "DpuSurvey.h"
#include "DpuPanel.h"
#include "DpuUcsc.h"

namespace sm8750dpu {
namespace cold {

enum : unsigned { kHosts = 0, kPanel = 1, kLink = 2, kMdssDepth = 3 };   // kHosts: only the hosts' mode was changed

// ------------------------------------------------------------------------------------------------------------ the facts
// DISPCC PLLs (dispcc-sm8750.c disp_cc_pll0 / _pll1, CLK_ALPHA_PLL_TYPE_TAYCAN_ELU): MODE bit 0 OUTCTRL, 2 RESET_N, 8 PCAL_NOT_DONE,
// 31 LOCK_DET; OPMODE 0 standby, 1 run; USER_CTL bits 2:0 the outputs, bit 25 FSM voting.
constexpr uint32_t kCcPll[2] = {0x0000, 0x1000};   // pll0, pll1 (their .offset); pll2 (0x2000, the sleep clock's) is not the display's
constexpr uint32_t kPllMode = 0x00, kPllOpmode = 0x04, kPllUserCtl = 0x18;
constexpr uint32_t kPllOutctrl = 1u << 0, kPllResetN = 1u << 2, kPllPcalNotDone = 1u << 8, kPllLockDet = 1u << 31;
constexpr uint32_t kPllRun = 1u, kPllOutputs = 7u, kPllVote = 1u << 25;
// What an MMCX collapse loses, in clk_lucid_evo_pll_configure's order: L (with CAL_L), ALPHA, CONFIG_CTL, _U, _U1, USER_CTL, _U,
// TEST_CTL, _U.
constexpr uint32_t kPllWords[] = {0x10, 0x14, 0x20, 0x24, 0x28, 0x18, 0x1c, 0x2c, 0x30};
constexpr unsigned kPllWordCount = sizeof kPllWords / sizeof kPllWords[0], kPllUserCtlWord = 5;
static_assert(kPllWords[kPllUserCtlWord] == kPllUserCtl, "USER_CTL's place");
// RCGs (CMD; CFG +4, M +8, N +0xc, D +0x10). MDP, AHB and the escape sources are clk_rcg2_shared: parked on XO while off.
enum Rcg : unsigned { kRcgMdp, kRcgAhb, kRcgEsc0, kRcgEsc1, kRcgVsync, kRcgByte0, kRcgByte1, kRcgPclk0, kRcgPclk1, kRcgCount };
constexpr uint32_t kRcgCmd[kRcgCount] = {0x8150, 0x8360, 0x81b8, 0x81d0, 0x8168, 0x8180, 0x819c, 0x8108, 0x8120};
constexpr uint32_t kRcgUpdate = 1u << 0, kRcgRootEn = 1u << 1, kRcgRootOff = 1u << 31;
constexpr uint32_t kRcgSrcShift = 8, kRcgSrcMask = 7u << kRcgSrcShift;   // CFG SRC_SEL (clk-rcg2.c CFG_SRC_SEL_SHIFT)
constexpr unsigned rcgSource(uint32_t cfg) { return (cfg & kRcgSrcMask) >> kRcgSrcShift; }
// The DISPCC PLLs this display runs on are the ones its MDP and AHB sources select: they are the only RCGs here with a DISPCC PLL
// among their parents (dispcc-sm8750.c disp_cc_parent_map_9 for MDP: 0 XO, 1 PLL0, 4 PLL1 main, 6 PLL1 even; _7 for AHB: 0 XO,
// 4 PLL1 main, 6 PLL1 even). The escape, vsync, byte and pixel sources take XO or the DSI PHY's PLL. A PLL neither selects is not
// checked, stopped or restored.
enum : unsigned { kCcXo = 2, kCcOutside = 3 };
constexpr unsigned ccPllOf(bool mdp, uint32_t cfg)   // 0 or 1 (the PLL), kCcXo, kCcOutside (no parent of that source)
{
  return rcgSource(cfg) == 0 ? kCcXo : rcgSource(cfg) == 1 ? (mdp ? 0u : kCcOutside)
         : rcgSource(cfg) == 4 || rcgSource(cfg) == 6 ? 1u : kCcOutside;
}
// Running: trion_pll_is_enabled (OPMODE RUN and MODE OUTCTRL, what Linux's alpha_pll_lucid_evo_enable and clk_lucid_evo_pll_configure
// test) and locked.
constexpr bool pllRunning(uint32_t mode, uint32_t opmode)
{
  return (opmode & kPllRun) && (mode & (kPllLockDet | kPllOutctrl)) == (kPllLockDet | kPllOutctrl);
}
constexpr uint32_t kCcByteDiv[2] = {0x8198, 0x81b4};   // byte0_div / byte1_div, the byte_intf dividers
// Branches (bit 0 enable, bit 31 CLK_OFF; sm8750dpu::kCbcrEnable). mdss_mdp is clk_branch2_aon: Linux never turns it off.
constexpr uint32_t kCcMdpLut = 0x8020, kCcEsc1 = 0x8048;
constexpr uint32_t kCcEsc[2] = {kCcEsc0, kCcEsc1}, kCcByte[2] = {kCcByte0, kCcByte1}, kCcByteIntf[2] = {0x8038, 0x8040},
                   kCcPclk[2] = {kCcPclk0, kCcPclk1};
constexpr uint32_t kCbcrOff = 1u << 31;
// dsi_link_clk_enable_6g's order (esc, byte, pixel, byte_intf) and dsi_link_clk_disable_6g's (esc, pixel, byte_intf, byte).
constexpr const uint32_t *kCcLink[4] = {kCcEsc, kCcByte, kCcPclk, kCcByteIntf}, *kCcLinkOff[4] = {kCcEsc, kCcPclk, kCcByteIntf, kCcByte};
// The MDSS GDSC (POLL_CFG_GDSCR | HW_CTRL | RETAIN_FF_ENABLE): GDSCR bit 0 SW_COLLAPSE, 1 HW_CONTROL; CFG_GDSCR bit 16 power-up
// done, bit 15 power-down done.
constexpr uint32_t kCcGdscCfg = 0x9004, kGdscCollapse = 1u << 0, kGdscHwCtrl = 1u << 1;
constexpr uint32_t kGdscCfgUp = 1u << 16, kGdscCfgDown = 1u << 15;
// In MMCX but outside the GDSC: the critical branches qcom_cc_really_probe enables (sleep, xo, RSCC AHB / vsync) and MISC_CMD (the
// MDP clock gating bit dispcc's probe sets). Lost only with MMCX.
constexpr uint32_t kCcAon[] = {0xe07c, 0xe05c, 0xc00c, 0xc008, 0xf000};
constexpr unsigned kCcAonCount = sizeof kCcAon / sizeof kCcAon[0];

// VBIF (the downstream sde_hw_vbif.c set_axi_halt: CLKON bit 0 forced, AXI_HALT_CTRL0 bit 0 the request, CTRL1 bit 0 the ack).
constexpr uint32_t kVbifClkOn = 0x004, kVbifAxiHalt0 = 0x208, kVbifAxiHalt1 = 0x20c;
// VBIF configuration (dpu_hw_vbif.c): IN_RD_LIM_CONF0..3, IN_WR_LIM_CONF0..3, AMEMTYPE_CONF0/1, QOS_RP_REMAP and QOS_LVL_REMAP.
constexpr uint32_t vbifWord(unsigned i)
{
  return i < 4 ? 0x0b0 + 4 * i : i < 8 ? 0x0c0 + 4 * (i - 4) : i < 10 ? 0x160 + 4 * (i - 8) : 0x550 + 4 * (i - 10);
}
constexpr unsigned kVbifWords = 10 + 32;   // ... 0x5cc
// MDSS top (msm_mdss_setup_ubwc_dec, UBWC 5): UBWC_STATIC, UBWC_CTRL_2, UBWC_PREDICTION_MODE.
constexpr uint32_t kMdssUbwc[3] = {0x144, 0x150, 0x154};

// DSI host words (DpuHw.h offsets): what dsi_timing_setup, dsi_update_dsc_timing and dsi_ctrl_enable program (VID_CFG0/1, the
// timing, CMD_DMA_CTRL, TRIG_CTRL, LANE_CTRL, LANE_SWAP_CTRL, HS_TIMER_CTRL, CLKOUT_TIMING_CTRL, EOT_PACKET_CTRL, ERR_INT_MASK0,
// INTR_CTRL, CLK_CTRL, VIDEO_COMPRESSION_MODE_CTRL), the command DMA's second control word, and CTRL.
constexpr uint32_t kDsiWords[] = {kDsiVidCfg0, kDsiVidCfg1, kDsiActiveH, kDsiActiveV, kDsiTotal, kDsiActiveHsync, kDsiVsyncHpos,
                                  kDsiVsyncVpos, slices::kDsiCmdDmaCtrl, slices::kDsiTrigCtrl, kDsiLaneCtrl, 0x0b0, 0x0bc, 0x0c4,
                                  0x0cc, kDsiErrIntMask0, kDsiIntrCtrl, kDsiClkCtrl, kDsiVidCompress, slices::kDsiDmaCtrl1, kDsiCtrl};
constexpr unsigned kDsiWordCount = sizeof kDsiWords / sizeof kDsiWords[0];
constexpr unsigned dsiIndex(uint32_t off)
{
  for (unsigned k = 0; k < kDsiWordCount; ++k)
    if (kDsiWords[k] == off) return k;
  return kDsiWordCount;
}
static_assert(dsiIndex(kDsiCtrl) < kDsiWordCount && dsiIndex(kDsiIntrCtrl) < kDsiWordCount && dsiIndex(kDsiClkCtrl) < kDsiWordCount,
              "the DSI words");
constexpr uint32_t kDsiEnableClocks = 0x23f;      // DSI_CLK_CTRL_ENABLE_CLKS (dsi_sw_reset)
constexpr uint32_t kDsiIntrMasks = 0xaaaaaaaau;   // INTR_CTRL's mask bits; the even bits are write-one-to-clear status
// The command FIFO route DpuPanel.h sends through (downstream dsi_ctrl_hw_cmn_kickoff_fifo_command) is idle with
// TEST_PATTERN_GEN_CTRL at 0 and the TPG DMA FIFO out of reset (dsi_ctrl_hw_cmn_reset_cmd_fifo, after each command). Linux never
// takes that route (its commands are DMA from memory) and leaves both as a power-on finds them; an MDSS GDSC power-off resets the
// hosts, and the tablet's TEST_PATTERN_GEN_CTRL then reads non-zero, which the sender takes for a FIFO in use.
// The hosts' other configuration words in downstream's register map (dsi_ctrl_reg.h), none of them a status, a trigger, a FIFO
// port or a transfer's own word (DMA_CMD_OFFSET, the msm DMA_BASE of the boot chain's last command, is left out): the video mode
// data types, the command mode MDP words, DMA_FIFO_CTRL, the null packet, the command streams, EXT_MUX, the MISR controls,
// LP_TIMER, EOT_PACKET, DEBUG_BUS_CTL, AXI2AHB, LANE_MISR_CTRL, the test-pattern generator's control and configuration, MDP_CTRL2
// and stream 2, VBIF_CTRL, AES_CTRL, RDBK_DATA_CTRL, the timing flush and double-buffer words with the TPG FIFO reset, the scratch
// words, DYNAMIC_REFRESH_CTRL, the compression words, deskew, DEBUG_CTRL, the secure display colours, CPHY_MODE_CTRL,
// LOGICAL_LANE_SWAP_CTRL and SPLIT_LINK. Read at sleep entry; a rebuild writes each back as read (after Linux's words, so the
// image is the boot chain's whole), but TEST_PATTERN_GEN_CTRL and the TPG FIFO reset (the route's idle state above) and the
// timing flush (a trigger). On this tablet the boot chain sets the command engine's words for the video mode panel as Linux's
// dsi_ctrl_enable does for a command mode one (dsi_host.c, the !MIPI_DSI_MODE_VIDEO branch; downstream dsi_ctrl_hw_cmn.c
// cmd_engine_setup and setup_cmd_stream): CMD_CFG0 (+0x040, msm 0x03c) DST_FORMAT RGB888, CMD_CFG1 (+0x044) WR_MEM_START 0x2c,
// WR_MEM_CONTINUE 0x3c and INSERT_DCS_COMMAND, CMD_MODE_MDP_CTRL2 (+0x1b8) BURST_MODE and DATABUS_WIDEN (DSC on a wide bus);
// Linux and downstream leave them at the power-on value for a video mode panel, the engine they configure being off.
constexpr uint32_t kDsiCheckWords[] = {
  0x014, 0x018, 0x01c, 0x040, 0x044, 0x050, 0x054, 0x058, 0x05c, 0x060, 0x064, 0x088, 0x08c, 0x0a0, 0x0a4, 0x0b8, 0x0c8, 0x124,
  0x130, 0x144, 0x15c, 0x160, 0x164, 0x168, 0x16c, 0x170, 0x174, 0x178, 0x194, 0x19c, 0x1a0, 0x1a4, 0x1a8, 0x1ac, 0x1b0, 0x1b4,
  0x1b8, 0x1bc, 0x1c0, 0x1cc, 0x1d0, 0x1d4, 0x1e4, 0x1e8, 0x1ec, 0x1f0, 0x1f8, 0x1fc, 0x200, 0x2a4, 0x2a8, 0x2ac, 0x2b0, 0x2b4,
  0x2bc, 0x2c0, 0x2c8, 0x2d0, 0x2d4, 0x2d8, 0x310, 0x330};
constexpr unsigned kDsiCheckCount = sizeof kDsiCheckWords / sizeof kDsiCheckWords[0];
static_assert(slices::kDsiTpgCtrl == 0x15c && slices::kDsiShadow[2] == 0x1ec && slices::kDsiShadow[0] == kDsiTimingFlush,
              "the TPG and timing words");
constexpr bool rebuiltAsRead(uint32_t off) { return off != slices::kDsiTpgCtrl && off != slices::kDsiShadow[2] && off != kDsiTimingFlush; }

// PHY common (dsi_phy_7nm.xml): CLK_CFG0/1, RBUF_CTRL, CTRL_3, PLL_CNTRL, LANE_CTRL0, GLBL_DIGTOP_SPARE4 (the digital reset),
// PHY_STATUS bit 0 (REFGEN ready), GLBL_DIGTOP_SPARE10 (the REFGEN vote); lane LPRX_CTRL; PLL SYSTEM_MUXES, COMMON_STATUS_ONE bit 0.
constexpr uint32_t kPhyClkCfg0 = 0x010, kPhyClkCfg1 = 0x014, kPhyRbuf = 0x01c, kPhyCtrl3 = 0x030, kPhyPllCntrl = 0x03c,
                   kPhyLaneCtrl0 = 0x0a0, kPhyDigReset = 0x128, kPhyStatus = 0x140, kPhyRefgen = 0x1ac;
constexpr uint32_t kPhyClkEn = 1u << 5, kPhyDsiClkSel = 3u, kPhyPixDiv = 0xf0u, kPhyPllBias = 1u << 5, kPhyLanesOn = 0x1fu;
constexpr uint32_t kLaneLprx = 0x14;
constexpr uint32_t kPllSystemMuxes = 0x028, kPllOutdivRate = 0x154, kPllStatusOne = 0x1b0, kPllPerfOptimize = 0x260;
constexpr uint32_t kPllBiasOn = 0xc0;
// dsi_7nm_phy_enable's words between CTRL_0 = 0x60 and CTRL_0 = 0x7f: CTRL_4, LANE_CFG0/1, GLBL_CTRL, VREG_CTRL_0/1, CTRL_3, then the
// strength words (STR_SWI_CAL_SEL, HSTX_STR_0/1, PEMPH_0/1, RESCODE TOP/BOT/MID, LPTX_STR); after it LANE_CTRL0..4, CTRL_1, CTRL_2,
// CTRL_5 (set_usecase), DPHY_SOT and TIMING_CTRL_0..13. CLK_CFG0/1, RBUF and PLL_CNTRL follow the PLL.
constexpr uint32_t kPhyEarlyWords[] = {0x114, 0x034, 0x038, 0x018, 0x020, 0x110, 0x030, 0x10c, 0x0ec, 0x0f0, 0x104, 0x108, 0x0f4,
                                       0x0f8, 0x0fc, 0x100};
constexpr uint32_t kPhyLateWords[] = {0x0a0, 0x0a4, 0x0a8, 0x0ac, 0x0b0, 0x028, 0x02c, 0x1b0, 0x040, 0x0b4, 0x0b8, 0x0bc, 0x0c0,
                                      0x0c4, 0x0c8, 0x0cc, 0x0d0, 0x0d4, 0x0d8, 0x0dc, 0x0e0, 0x0e4, 0x0e8};
// The master PLL's words in dsi_pll_commit, dsi_pll_config_hzindep_reg, dsi_pll_ssc_commit order (SYSTEM_MUXES goes with the bias;
// COMMON_STATUS_ONE is status). The slave PLL is never started (its PHY takes the master's bit clock); dsi_pll_v7_2_program_slave
// still gives it the master's OUTDIV_RATE, pixel divider, DSI clock select and PERF_OPTIMIZE.
constexpr uint32_t kPllOrder[] = {0x0bc, 0x0e0, 0x0e4, 0x0e8, 0x0ec, 0x158, 0x194, 0x250, 0x248, 0x258, 0x240, 0x018, 0x004, 0x010,
                                  0x020, 0x024, 0x044, 0x068, 0x078, 0x0a8, 0x0b8, 0x0c8, 0x160, 0x168, 0x170, 0x178, 0x190, 0x090,
                                  0x094, kPllPerfOptimize, 0x150, kPllOutdivRate};

// The DPU words written back after the GDSC comes up, in msm's order (MDP_TOP, SSPP, LM, DSPP, PINGPONG, DSC, MERGE_3D, INTF, CTL):
// configuration only, never a flush, start, reset, status or interrupt clear. Offsets from kMdss; MDSS's UBWC words first.
constexpr uint32_t kTopWords[] = {kTopIntfSel, 0x028, kTopSplitEn, kTopSplitUpper, kTopSplitLower, kTopVsyncSel, kTopDceSel,
                                  kTopDpPhyIntfSel};
constexpr uint32_t kSsppWords[] = {kSrcSize, kSrcXy, kOutSize, kOutXy, kSrc0Addr, kSrc1Addr, kSrc2Addr, kSrc3Addr, kYStride0,
                                   kYStride1, kSrcFormat, kUnpack, kOpMode, kConstColor, kUbwcStatic, kFetchConfig, kDangerLut, kSafeLut,
                                   kQosCtrl, kCreqLut0, kCreqLut1, 0x100, 0x104, 0x108, 0x110, 0x114, 0x118, 0x120, 0x124, 0x128, kCdpCntl,
                                   kOutSizeRec1, kOutXyRec1, kSrcXyRec1, kSrcSizeRec1, kMultirect, kSrcFormatRec1, kUnpackRec1,
                                   kOpModeRec1, 0x330,
                                   // the scaler at +0xa00 (DpuScale.h's words)
                                   0xa04, 0xa10, 0xa14, 0xa18, 0xa1c, 0xa20, 0xa40, 0xa44, 0xa48, 0xa90, 0xa94, 0xa98, 0xa9c};
constexpr unsigned kCscWords = 18;   // CSC10 at +0x1a00 .. +0x1a44
constexpr unsigned kVigCount = 4, kMixers = 4, kPingpongs = 4;
constexpr uint32_t kPpBase = 0x69000, kPpStride = 0x1000, kPpDither = 0xe0;   // DITHER_EN .. the matrix (6 words)
constexpr uint32_t kIntfWords[] = {kIntfConfig, kIntfHsyncCtl, kIntfVsyncPeriod, kIntfVsyncWidth, kIntfDispVStart, kIntfDispVEnd,
                                   kIntfActVStart, kIntfActVEnd, kIntfDispHctl, kIntfActHctl, kIntfBorder, kIntfUnderflowColor,
                                   kIntfHsyncSkew, kIntfPolarity, kIntfConfig2, kIntfDataHctl, 0x068, kIntfPanelFormat, kIntfCountEn,
                                   kIntfProgFetch, kIntfProgDrStart, kIntfMux, kIntfAvrMode, kIntfAvrVtotal, kIntfIntrEn};
constexpr uint32_t kLmWords[] = {kLmOpMode, kLmOutSize, kLmBgSrcSel}, kLmStageWords[] = {kLmBlendOp, kLmFgSrcSel, kLmConstAlpha};
constexpr uint32_t kDscCtlWords[] = {0x00, 0x04, 0x10, 0x14};   // DSC_CTL, DSC_CFG, DSC_4HS_MERGE_EN / _CFG
constexpr uint32_t kCtlWords[] = {kCtlTop, kCtlMerge3dActive, kCtlDscActive, kCtlWbActive, kCtlCwbActive, kCtlIntfActive,
                                  kCtlCdmActive, kCtlFetchActive, kCtlPipeActive, kCtlLayerActive, kCtlIntfMaster};

struct DpuList {
  uint32_t off[1024] = {};
  unsigned n = 0;
  constexpr void add(uint64_t pa) { off[n++] = uint32_t(pa - kMdss); }
};
constexpr DpuList dpuList()
{
  DpuList l{};
  for (uint32_t w : kMdssUbwc) l.add(kMdss + w);
  for (uint32_t w : kTopWords) l.add(kMdp + w);
  for (unsigned v = 0; v < kVigCount; ++v) {
    for (uint32_t w : kSsppWords) l.add(kMdp + kPipes[v].base + w);
    for (unsigned k = 0; k < kCscWords; ++k) l.add(kMdp + kPipes[v].base + 0x1a00 + 4 * k);
  }
  for (unsigned m = 0; m < kMixers; ++m) {
    const uint64_t b = kMdp + kLmBase + kLmStride * m;
    for (uint32_t w : kLmWords) l.add(b + w);
    for (unsigned s = 0; s < kLmStages; ++s)
      for (uint32_t w : kLmStageWords) l.add(b + lmStage(s) + w);
  }
  for (unsigned d = 0; d < kDsppCount; ++d) {
    const uint64_t b = kMdp + kDsppBase + kDsppStride * d;
    for (unsigned k = 0; k < 13; ++k) l.add(b + kPcc + 4 * k);
    l.add(b + kGc);
  }
  for (unsigned p = 0; p < kPingpongs; ++p)
    for (unsigned k = 0; k < 6; ++k) l.add(kMdp + kPpBase + kPpStride * p + kPpDither + 4 * k);
  for (unsigned c = 0; c < kDscCount; ++c) {
    const uint64_t b = kMdp + kDscBase + kDscStride * c;
    l.add(b);
    for (unsigned e = 0; e < 2; ++e) {
      l.add(b + kDscEnc[e]);
      for (uint32_t w = 0x30; w <= 0x98; w += 4) l.add(b + kDscEnc[e] + w);
      for (uint32_t w : kDscCtlWords) l.add(b + kDscCtl[e] + w);
    }
  }
  for (uint32_t m : kMerge3dBase) {
    l.add(kMdp + m);
    l.add(kMdp + m + 4);
  }
  for (unsigned i = 1; i <= 2; ++i)
    for (uint32_t w : kIntfWords) l.add(kMdp + kIntfBase + kIntfStride * i + w);
  for (unsigned c = 0; c < kCtlCount; ++c)
    for (uint32_t w : kCtlWords) l.add(kMdp + kCtlBase + kCtlStride * c + w);
  for (uint64_t b : ucsc::kBlocks)   // last: kUcscFirst
    for (unsigned k = 0; k < kUcscWords; ++k) l.add(b + 4 * k);
  return l;
}
constexpr DpuList kDpu = dpuList();
constexpr unsigned kUcscFirst = kDpu.n - ucsc::kBlockCount * kUcscWords;
static_assert(kDpu.n < sizeof kDpu.off / sizeof kDpu.off[0], "the DPU word list");
constexpr unsigned kDpuUbwcWords = 3;   // kDpu.off[0..2]: MDSS top, written with the clocks, before VBIF

// The panel's pins (TLMM: CFG +0 function 5:2, output enable bit 9; IN_OUT +4 bit 1 the output).
constexpr unsigned kPins[3] = {kPanelResetGpio, kPanelVspGpio, kPanelVsnGpio};
constexpr uint64_t pinCfg(unsigned gpio) { return kTlmm + uint64_t(kTlmmStride) * gpio; }
constexpr uint64_t pinIo(unsigned gpio) { return pinCfg(gpio) + 4; }
constexpr uint32_t kPinFunc = 0xfu << 2, kPinOe = 1u << 9, kPinOut = 1u << 1;

// The stores the cold path may make: the three pins' output words, the DISPCC words named above, GCC's display AXI branch, and the
// MDSS-powered blocks (MDSS top's UBWC words, the DPU, VBIF, both DSI hosts, PHYs with their lanes, and PLLs). Never DP, REGDMA, the
// SMMU, another TLMM pin or another GCC word.
inline bool storeAllowed(uint64_t pa)
{
  if (pa & 3u) return false;
  for (unsigned g : kPins)
    if (pa == pinIo(g)) return true;
  if (pa == kGcc + kGccDispHfAxi) return true;
  if (pa >= kDispCc && pa < kDispCc + 0x10000) {
    const uint32_t o = uint32_t(pa - kDispCc);
    for (uint32_t p : kCcPll)
      if (o >= p && o <= p + 0x30) return true;
    for (uint32_t c : kRcgCmd)
      if (o >= c && o <= c + 0x10) return true;
    const uint32_t named[] = {kCcByteDiv[0], kCcByteDiv[1], kCcMdssGdsc, kCcAhb, kCcMdp, kCcMdpLut, kCcVsync, kCcEsc[0], kCcEsc[1],
                              kCcByte[0], kCcByte[1], kCcByteIntf[0], kCcByteIntf[1], kCcPclk[0], kCcPclk[1]};
    for (uint32_t n : named)
      if (o == n) return true;
    for (uint32_t n : kCcAon)
      if (o == n) return true;
    return false;
  }
  for (uint32_t w : kMdssUbwc)
    if (pa == kMdss + w) return true;
  if (pa >= kMdp && pa < kMdp + kMdpBytes) return true;
  if (pa >= kVbif && pa < kVbif + 0x1000) return true;
  for (unsigned l = 0; l < 2; ++l)
    if ((pa >= kDsi[l] && pa < kDsi[l] + kDsiBytes) || (pa >= kDsiPhy[l] && pa < kDsiPhy[l] + kDsiPhyLanes + 5 * kDsiPhyLaneStride) ||
        (pa >= kDsiPll[l] && pa < kDsiPll[l] + kDsiPllBytes))
      return true;
  return false;
}

// ------------------------------------------------------------------------------------------------------------ the capture
struct Snapshot {
  bool valid = false;
  unsigned depth = 0;
  uint32_t pinCfg[3] = {};
  uint32_t dsi[2][kDsiWordCount] = {};
  uint32_t dsiCheck[2][kDsiCheckCount] = {};    // kDsiCheckWords as read (depth 2 and 3)
  PhyRegs phy[2] = {};
  uint32_t pll[2][kPllWordCount] = {}, rcgCfg[kRcgCount] = {}, rcgMnd[kRcgCount][3] = {}, byteDiv[2] = {};
  bool ccRead = false;                          // the MDP and AHB sources and both DISPCC PLLs were read (readCcPlls)
  unsigned ccUse = 0;                           // bit p: DISPCC PLL p feeds the MDP or AHB source
  uint32_t ccMode[2] = {}, ccOpmode[2] = {};    // each PLL's MODE and OPMODE as read
  int ccRefused = -1;                           // the PLL in use the gate refused
  uint32_t gdscr = 0, aon[kCcAonCount] = {}, gccAxi = 0, mdp = 0, vsync = 0, mdpLut = 0;
  uint32_t vbifClkOn = 0, vbif[kVbifWords] = {};
  uint32_t dpu[kDpu.n] = {}, intrEn = 0, intr2En = 0;
  // The matrix's coefficients as the driver wrote them: Qualcomm's driver reads back the control word alone.
  void setUcsc(const ucsc::Words &words)
  {
    for (unsigned b = 0; b < ucsc::kBlockCount; ++b) {
      uint32_t *block = dpu + kUcscFirst + b * kUcscWords;
      if (block[0] & ucsc::kOn)
        for (unsigned k = 1; k < kUcscWords; ++k) block[k] = words.w[k];
    }
  }
  uint32_t dsiWord(unsigned l, uint32_t off) const { return dsi[l][dsiIndex(off)]; }
};
inline uint32_t phyWord(const PhyRegs &p, uint32_t off) { return p.cmn[wordIndex(kPhyCmnWords, off)]; }
inline uint32_t pllWord(const PhyRegs &p, uint32_t off) { return p.pll[wordIndex(kPhyPllWords, off)]; }

// The MDP and AHB sources' CFG and both DISPCC PLLs' words: loads only, DISPCC is in MMCX (up while awake). False when a source
// selects something its parent map does not have.
template <class Io>
bool readCcPlls(Io &io, Snapshot &s)
{
  s.rcgCfg[kRcgMdp] = io.rd(kDispCc + kRcgCmd[kRcgMdp] + 4);
  s.rcgCfg[kRcgAhb] = io.rd(kDispCc + kRcgCmd[kRcgAhb] + 4);
  for (unsigned p = 0; p < 2; ++p) {
    s.ccMode[p] = io.rd(kDispCc + kCcPll[p] + kPllMode);
    s.ccOpmode[p] = io.rd(kDispCc + kCcPll[p] + kPllOpmode);
    for (unsigned k = 0; k < kPllWordCount; ++k) s.pll[p][k] = io.rd(kDispCc + kCcPll[p] + kPllWords[k]);
  }
  s.ccRead = true;
  const unsigned mdp = ccPllOf(true, s.rcgCfg[kRcgMdp]), ahb = ccPllOf(false, s.rcgCfg[kRcgAhb]);
  s.ccUse = (mdp < 2 ? 1u << mdp : 0u) | (ahb < 2 ? 1u << ahb : 0u);
  return mdp != kCcOutside && ahb != kCcOutside;
}

// Loads only, all with the display running and both engines stopped: TLMM is always on; DISPCC and GCC are in MMCX (up while
// awake); the PHYs need the GDSC and the MDSS AHB clock (the caller's gate, SleepScanout.h clockGateOpen); a DSI host is loaded only
// after its escape, byte and pixel branches read running, a PLL only after its PHY's CTRL_0 reads 6 and 5 set.
template <class Io>
bool capture(Io &io, unsigned depth, Snapshot &s, const char **why)
{
  static constexpr Snapshot kEmpty;   // 5.7 KB: not for the stack
  s = kEmpty;
  s.depth = depth;
  for (unsigned i = 0; i < 3; ++i) {
    s.pinCfg[i] = io.rd(pinCfg(kPins[i]));
    if ((s.pinCfg[i] & (kPinFunc | kPinOe)) != kPinOe) return *why = "a panel pin (reset, VSP or VSN) is not a GPIO output", false;
  }
  for (unsigned l = 0; l < 2; ++l)
    for (const uint32_t *b : kCcLink)
      if (b != kCcByteIntf && (io.rd(kDispCc + b[l]) & kCbcrOff)) return *why = "a DSI link clock is off", false;
  for (unsigned l = 0; l < 2; ++l)
    for (unsigned k = 0; k < kDsiWordCount; ++k) s.dsi[l][k] = io.rd(kDsi[l] + kDsiWords[k]);
  for (unsigned l = 0; l < 2; ++l)
    if ((s.dsiWord(l, kDsiCtrl) & (panel::kCtrlEnable | panel::kCtrlVideo)) != (panel::kCtrlEnable | panel::kCtrlVideo))
      return *why = "a DSI host is not in video mode", false;
  if (depth >= kLink) {
    for (unsigned l = 0; l < 2; ++l) {
      PhyRegs &p = s.phy[l];
      for (unsigned k = 0; k < kPhyCmnCount; ++k) p.cmn[k] = io.rd(kDsiPhy[l] + kPhyCmnWords[k]);
      for (unsigned n = 0; n < kPhyLaneCount; ++n)
        for (unsigned k = 0; k < kPhyLaneWords; ++k) p.lane[n][k] = io.rd(kDsiPhy[l] + kDsiPhyLanes + kDsiPhyLaneStride * n + 4 * k);
      p.pllRead = (phyWord(p, kPhyCtrl0) & 0x60u) == 0x60u;
      if (!p.pllRead) return *why = "a DSI PHY's digital top or PLL bias is off", false;
      for (unsigned k = 0; k < kPhyPllCount; ++k) p.pll[k] = io.rd(kDsiPll[l] + kPhyPllWords[k]);
    }
    if (!(pllWord(s.phy[0], kPllStatusOne) & 1u)) return *why = "the DSI PLL is not locked", false;
    for (unsigned l = 0; l < 2; ++l)
      for (unsigned k = 0; k < kDsiCheckCount; ++k) s.dsiCheck[l][k] = io.rd(kDsi[l] + kDsiCheckWords[k]);
    for (unsigned r = 0; r < kRcgCount; ++r) {
      s.rcgCfg[r] = io.rd(kDispCc + kRcgCmd[r] + 4);
      for (unsigned k = 0; k < 3; ++k) s.rcgMnd[r][k] = io.rd(kDispCc + kRcgCmd[r] + 8 + 4 * k);
    }
    for (unsigned l = 0; l < 2; ++l) s.byteDiv[l] = io.rd(kDispCc + kCcByteDiv[l]);
  }
  if (depth >= kMdssDepth) {
    if (!readCcPlls(io, s)) return *why = "the MDP or AHB source selects no parent dispcc-sm8750 gives it", false;
    for (unsigned p = 0; p < 2; ++p) {
      if (!(s.ccUse & (1u << p))) continue;
      s.ccRefused = int(p);
      if (!pllRunning(s.ccMode[p], s.ccOpmode[p])) return *why = "a DISPCC PLL in use is not running and locked", false;
      if (s.pll[p][kPllUserCtlWord] & kPllVote) return *why = "a DISPCC PLL in use is in FSM voting mode", false;
      s.ccRefused = -1;
    }
    s.gdscr = io.rd(kDispCc + kCcMdssGdsc);
    for (unsigned k = 0; k < kCcAonCount; ++k) s.aon[k] = io.rd(kDispCc + kCcAon[k]);
    s.mdp = io.rd(kDispCc + kCcMdp);
    s.vsync = io.rd(kDispCc + kCcVsync);
    s.mdpLut = io.rd(kDispCc + kCcMdpLut);
    s.gccAxi = io.rd(kGcc + kGccDispHfAxi);
    s.vbifClkOn = io.rd(kVbif + kVbifClkOn);
    for (unsigned k = 0; k < kVbifWords; ++k) s.vbif[k] = io.rd(kVbif + vbifWord(k));
    for (unsigned k = 0; k < kDpu.n; ++k) s.dpu[k] = io.rd(kMdss + kDpu.off[k]);
    s.intrEn = io.rd(kMdp + kTopIntrEn);
    s.intr2En = io.rd(kMdp + kTopIntr2En);
  }
  s.valid = true;
  return true;
}

// ------------------------------------------------------------------------------------------------------------ a run
struct Report {
  bool ok = true;
  unsigned reached = kHosts;    // power-off: the deepest stage begun (what an undo rebuilds from)
  const char *failed = "";      // the first failure
  const char *step = "";        // the last step begun
  const char *dcsWhy = "";      // the last failed DCS write's reason
  uint32_t stores = 0, refused = 0, dcsSent = 0, dcsFailed = 0;
  uint8_t lastDcs = 0;          // its command
  uint64_t us = 0;
  // A rebuilt link: TEST_PATTERN_GEN_CTRL as the hosts' power-on left it; the kDsiCheckWords the power-on had changed (the boot
  // chain's words outside Linux's), the first twelve; and the configuration words (kDsiWords but CTRL and INTR_CTRL, then
  // kDsiCheckWords) that read otherwise than at sleep entry once the hosts are back, the first four.
  struct Diff {
    uint8_t link;
    uint16_t off;
    uint32_t was, now;
  };
  bool dsiChecked = false;
  uint32_t tpgFound[2] = {};
  unsigned resetDiffer[2] = {}, resets = 0;
  Diff reset[12] = {};
  unsigned dsiDiffer[2] = {}, diffs = 0;
  Diff diff[4] = {};
};

template <class Io>
struct Run {
  Io &io;
  const Snapshot &s;
  Report &r;
  uint64_t t0;
  Run(Io &i, const Snapshot &snap, Report &rep) : io(i), s(snap), r(rep), t0(i.nowUs()) {}
  ~Run() { r.us = io.nowUs() - t0; }

  void at(const char *step) { r.step = step; }
  bool fail(const char *what)
  {
    if (r.ok) r.failed = what;
    r.ok = false;
    return false;
  }
  void wr(uint64_t pa, uint32_t v)
  {
    ++r.stores;
    if (!io.wr(pa, v)) {
      ++r.refused;
      fail("a store was refused");
    }
  }
  void set(uint64_t pa, uint32_t bits) { wr(pa, io.rd(pa) | bits); }
  void clear(uint64_t pa, uint32_t bits) { wr(pa, io.rd(pa) & ~bits); }
  // Bounded: every `stepUs` until (load & mask) == want, at most `limitUs`.
  bool poll(uint64_t pa, uint32_t mask, uint32_t want, uint32_t stepUs, uint32_t limitUs, const char *what)
  {
    for (uint32_t t = 0;; t += stepUs) {
      if ((io.rd(pa) & mask) == want) return true;
      if (t >= limitUs) return fail(what);
      io.delayUs(stepUs);
    }
  }
  void ms(uint32_t n) { io.delayUs(1000 * n); }

  // ----------------------------------------------------------------------------------------------------- the hosts
  // dsi_sw_reset: the clocks forced on, RESET held 20 ms (both hosts together, the bonded pair).
  void swReset()
  {
    for (unsigned l = 0; l < 2; ++l) wr(kDsi[l] + kDsiClkCtrl, kDsiEnableClocks);
    for (unsigned l = 0; l < 2; ++l) wr(kDsi[l] + slices::kDsiSwReset, 1);
    ms(20);
    for (unsigned l = 0; l < 2; ++l) wr(kDsi[l] + slices::kDsiSwReset, 0);
  }
  // msm_dsi_host_reset_after_phy_sync on DSI0 then DSI1: enables off, the reset clocks forced, RESET pulsed, clocks and CTRL back.
  void resetHosts()
  {
    for (unsigned l = 0; l < 2; ++l) {
      const uint64_t d = kDsi[l];
      const uint32_t ctrl = io.rd(d + kDsiCtrl), clk = io.rd(d + kDsiClkCtrl);
      wr(d + kDsiCtrl, ctrl & ~panel::kCtrlRun);
      wr(d + kDsiClkCtrl, clk | slices::kDsiResetClocks);
      wr(d + slices::kDsiSwReset, 1);
      io.delayUs(1);
      wr(d + slices::kDsiSwReset, 0);
      wr(d + kDsiClkCtrl, clk);
      wr(d + kDsiCtrl, ctrl);
    }
  }
  // msm_dsi_host_xfer_prepare's mode for the transfers: enabled, command mode, no video.
  void commandMode()
  {
    for (unsigned l = 0; l < 2; ++l)
      wr(kDsi[l] + kDsiCtrl, (s.dsiWord(l, kDsiCtrl) & ~panel::kCtrlRun) | panel::kCtrlEnable | panel::kCtrlCommand);
  }
  void videoMode()
  {
    for (unsigned l = 0; l < 2; ++l) wr(kDsi[l] + kDsiCtrl, s.dsiWord(l, kDsiCtrl));
  }
  // One DCS write on both links, low power (DpuPanel.h's command FIFO route, the hosts in command mode). A command list entry is
  // a DCS write by construction (panel::dcsWrite): never a PPS or compression-mode packet.
  bool dcs(const uint8_t *bytes, unsigned n)
  {
    panel::Packet p;
    if (!panel::dcsWrite(bytes, n, &p)) return fail("a command that is not a DCS write");
    const panel::Sent sent = panel::sendPacket(io, p, bytes[0], panel::Options(), true);
    r.stores += sent.stores;
    r.refused += sent.refused;
    if (sent.ok) {
      ++r.dcsSent;
      return true;
    }
    ++r.dcsFailed;
    r.lastDcs = bytes[0];
    r.dcsWhy = sent.why;
    // A transfer that did not finish still owns its FIFO: the controllers reset, then that link's DMA words as they were
    // (DpuPanel.h panelOn's abort).
    if (sent.triggerAttempted && (!sent.done[0] || !sent.done[1])) {
      resetHosts();
      for (unsigned l = 0; l < 2; ++l)
        if (!sent.done[l]) panel::restoreDcsLink(io, l, sent.before[l], false, [this](uint64_t pa, uint32_t v) { wr(pa, v); });
    }
    return false;
  }
  bool dcs1(uint8_t command) { return dcs(&command, 1); }
  void pin(unsigned gpio, bool high) { wr(pinIo(gpio), high ? kPinOut : 0); }

  // ----------------------------------------------------------------------------------------------------- the panel
  // msm_dsi_host_disable (op mode off, dsi_sw_reset: the stopped INTF leaves the video engine holding the command engine), then
  // csot_xn242_unprepare. A display-off or sleep-in that does not go out stops here, before any supply changes.
  bool panelOff()
  {
    at("hosts disabled");
    for (unsigned l = 0; l < 2; ++l) wr(kDsi[l] + kDsiCtrl, s.dsiWord(l, kDsiCtrl) & ~panel::kCtrlRun);
    swReset();
    commandMode();
    at("display-off");
    if (!dcs1(panel::kDcsDisplayOff)) return fail("display-off was not sent");
    ms(kPanelDisplayOffMs);
    at("sleep-in");
    if (!dcs1(panel::kDcsSleepIn)) return fail("sleep-in was not sent");
    ms(kPanelSleepInMs);
    at("panel power off");
    r.reached = kPanel;
    pin(kPanelResetGpio, false);
    ms(kPanelOffMs[0]);
    pin(kPanelVsnGpio, false);
    ms(kPanelOffMs[1]);
    pin(kPanelVspGpio, false);
    ms(kPanelOffMs[2]);
    if (!io.vddio(false)) return fail("the vddio vote (off) did not complete");
    return r.ok;
  }

  // csot_xn242_power_on, _reset, _on, then the hosts' video mode as captured.
  bool panelOn()
  {
    at("panel power on");
    if (!io.vddio(true)) return fail("the vddio vote (on) did not complete");
    ms(kPanelOnMs[0]);
    pin(kPanelVspGpio, true);
    ms(kPanelOnMs[1]);
    pin(kPanelVsnGpio, true);
    ms(kPanelOnMs[2]);
    pin(kPanelResetGpio, true);
    ms(kPanelResetMs[0]);
    pin(kPanelResetGpio, false);
    ms(kPanelResetMs[1]);
    pin(kPanelResetGpio, true);
    ms(kPanelResetMs[2]);
    if (!r.ok) return false;
    commandMode();
    at("on-commands");
    const uint8_t *b = kPanelOn;
    for (unsigned c = 0; c < kPanelOnCount; ++c, b += 1 + b[0])
      if (!dcs(b + 1, b[0])) return fail("an on-command was not sent");
    at("sleep-out");
    if (!dcs1(panel::kDcsSleepOut)) return fail("sleep-out was not sent");
    ms(kPanelSleepOutMs);
    at("display-on");
    if (!dcs1(panel::kDcsDisplayOn)) return fail("display-on was not sent");
    ms(kPanelDisplayOnMs);
    videoMode();
    return r.ok;
  }

  // The undo of a power-off that stopped before the panel lost power: whatever of display-off / sleep-in went out is taken back.
  bool hostsBack()
  {
    at("panel resume");
    resetHosts();
    commandMode();
    if (!dcs1(panel::kDcsSleepOut)) return fail("sleep-out was not sent");
    ms(kPanelSleepOutMs);
    if (!dcs1(panel::kDcsDisplayOn)) return fail("display-on was not sent");
    ms(kPanelDisplayOnMs);
    videoMode();
    return r.ok;
  }

  // ------------------------------------------------------------------------------------------------------- clocks
  bool branch(uint32_t cbcr, bool on)
  {
    const uint64_t pa = kDispCc + cbcr;
    if (on) {
      set(pa, kCbcrEnable);
      return poll(pa, kCbcrOff, 0, 1, 200, "a display clock did not start");
    }
    clear(pa, kCbcrEnable);
    io.delayUs(10);
    return r.ok;
  }
  bool rcgUpdate(unsigned i)
  {
    set(kDispCc + kRcgCmd[i], kRcgUpdate);
    return poll(kDispCc + kRcgCmd[i], kRcgUpdate, 0, 1, 500, "a display clock source did not switch");
  }
  // clk_rcg2_shared_disable / _enable: the root forced on around the switch, parked on XO (CFG 0) while off.
  bool rcgPark(unsigned i, bool park)
  {
    const uint64_t cmd = kDispCc + kRcgCmd[i];
    set(cmd, kRcgRootEn);
    if (!poll(cmd, kRcgRootOff, 0, 1, 500, "a display clock source did not come on")) return false;
    wr(cmd + 4, park ? 0 : s.rcgCfg[i]);
    if (!rcgUpdate(i)) return false;
    clear(cmd, kRcgRootEn);
    return r.ok;
  }
  bool rcgRestore(unsigned i)
  {
    const uint64_t cmd = kDispCc + kRcgCmd[i];
    for (unsigned k = 0; k < 3; ++k) wr(cmd + 8 + 4 * k, s.rcgMnd[i][k]);
    wr(cmd + 4, s.rcgCfg[i]);
    return rcgUpdate(i);
  }

  // ------------------------------------------------------------------------------------------------------- the link
  bool linkOff()
  {
    at("link off");
    r.reached = kLink;
    // dsi_mgr_bridge_post_disable: each host's CTRL off and its link clocks (dsi_link_clk_disable_6g: esc, pixel, byte_intf,
    // byte); then the PLL (dsi_pll_7nm_vco_unprepare: the master's, then the slave's half) and both PHYs (dsi_7nm_phy_disable).
    for (int l = 1; l >= 0; --l) {
      wr(kDsi[l] + kDsiCtrl, 0);
      for (const uint32_t *b : kCcLinkOff)
        if (!branch(b[l], false)) return false;
    }
    for (unsigned l = 0; l < 2; ++l) {
      const uint64_t p = kDsiPhy[l];
      clear(p + kPhyClkCfg1, kPhyClkEn);
      if (!l) wr(p + kPhyPllCntrl, 0);
      wr(p + kPhyRbuf, 0);
      wr(kDsiPll[l] + kPllSystemMuxes, 0);   // dsi_pll_disable_pll_bias: still behind CTRL_0's bits 6 and 5
      clear(p + kPhyCtrl0, kPhyPllBias);
      io.delayUs(1);
    }
    for (int l = 1; l >= 0; --l) {
      const uint64_t p = kDsiPhy[l];
      wr(p + kDsiPhyLanes + kLaneLprx, 0);   // dsi_phy_hw_v4_0_config_lpcdrx(false): lane 0
      wr(p + kPhyRefgen, 0);
      io.delayUs(2);
      clear(p + kPhyCtrl0, kPhyLanesOn);
      wr(p + kPhyLaneCtrl0, 0);
      wr(p + kPhyCtrl0, 0);
    }
    return r.ok;
  }

  bool phyOn(unsigned l)
  {
    const uint64_t p = kDsiPhy[l];
    const PhyRegs &ph = s.phy[l];
    wr(p + kPhyRefgen, 1);
    io.delayUs(500);
    if (!poll(p + kPhyStatus, 1, 1, 5, 1000, "a DSI PHY's reference did not come up")) return false;
    wr(p + kPhyCtrl0, 0x60);
    wr(p + kPhyPllCntrl, 0);
    wr(p + kPhyRbuf, 0);
    for (uint32_t w : kPhyEarlyWords) wr(p + w, phyWord(ph, w));
    wr(p + kPhyCtrl0, phyWord(ph, kPhyCtrl0));
    for (uint32_t w : kPhyLateWords) wr(p + w, phyWord(ph, w));
    for (unsigned n = 0; n < kPhyLaneCount; ++n)
      for (unsigned k = 0; k < kPhyLaneWords; ++k) wr(p + kDsiPhyLanes + kDsiPhyLaneStride * n + 4 * k, ph.lane[n][k]);
    return r.ok;
  }

  bool linkOn()
  {
    at("PHYs on");
    for (unsigned l = 0; l < 2; ++l)
      if (!phyOn(l)) return false;
    at("PLL on");
    // dsi_pll_7nm_vco_set_rate (the master's rate words), restore_state (the master's dividers), vco_prepare: both biases,
    // dsi_pll_v7_2_program_slave (the slave's OUTDIV_RATE, CLK_CFG0, CLK_CFG1 DSICLK_SEL and PERF_OPTIMIZE from the master's), the
    // master started and locked, both digital resets, both global clocks (the slave keeps that DSICLK_SEL), both retime FIFOs.
    const PhyRegs &master = s.phy[0];
    const uint32_t dsiClkSel = phyWord(master, kPhyClkCfg1) & kPhyDsiClkSel;
    for (unsigned l = 0; l < 2; ++l) wr(kDsiPll[l] + kPllSystemMuxes, kPllBiasOn);
    io.delayUs(1);
    for (uint32_t w : kPllOrder) wr(kDsiPll[0] + w, pllWord(master, w));
    wr(kDsiPhy[0] + kPhyClkCfg0, phyWord(master, kPhyClkCfg0));
    wr(kDsiPll[1] + kPllOutdivRate, pllWord(master, kPllOutdivRate));
    wr(kDsiPhy[1] + kPhyClkCfg0, (phyWord(master, kPhyClkCfg0) & kPhyPixDiv) | 1u);
    wr(kDsiPhy[1] + kPhyClkCfg1, (io.rd(kDsiPhy[1] + kPhyClkCfg1) & ~kPhyDsiClkSel) | dsiClkSel);
    wr(kDsiPll[1] + kPllPerfOptimize, pllWord(master, kPllPerfOptimize));
    wr(kDsiPhy[0] + kPhyPllCntrl, 1);
    if (!poll(kDsiPll[0] + kPllStatusOne, 1, 1, 100, 5000, "the DSI PLL did not lock")) {
      wr(kDsiPhy[0] + kPhyPllCntrl, 0);
      return false;
    }
    for (unsigned l = 0; l < 2; ++l) {
      wr(kDsiPhy[l] + kPhyDigReset, 1);
      wr(kDsiPhy[l] + kPhyDigReset, 0);
    }
    for (unsigned l = 0; l < 2; ++l) {
      wr(kDsiPhy[l] + kPhyCtrl3, phyWord(s.phy[l], kPhyCtrl3));
      const uint32_t cfg1 = phyWord(s.phy[l], kPhyClkCfg1);
      wr(kDsiPhy[l] + kPhyClkCfg1, l ? (cfg1 & ~kPhyDsiClkSel) | dsiClkSel : cfg1);
    }
    for (unsigned l = 0; l < 2; ++l) wr(kDsiPhy[l] + kPhyRbuf, 1);
    at("link clocks on");
    // dsi_link_clk_set_rate_6g / _enable_6g per host: the byte and pixel sources (both on the DSI0 PLL, bonded), the byte_intf
    // divider, then esc, byte, pixel, byte_intf.
    for (unsigned l = 0; l < 2; ++l) {
      if (!rcgRestore(l ? kRcgByte1 : kRcgByte0) || !rcgRestore(l ? kRcgPclk1 : kRcgPclk0)) return false;
      wr(kDispCc + kCcByteDiv[l], s.byteDiv[l]);
      for (const uint32_t *b : kCcLink)
        if (!branch(b[l], true)) return false;
    }
    at("DSI hosts on");
    // Loads first, before any store (the clocks are on): what the hosts' power-on left (Report::tpgFound, Report::reset).
    for (unsigned l = 0; l < 2; ++l) {
      r.tpgFound[l] = io.rd(kDsi[l] + slices::kDsiTpgCtrl);
      for (unsigned k = 0; k < kDsiCheckCount; ++k) {
        const uint32_t found = io.rd(kDsi[l] + kDsiCheckWords[k]);
        if (found == s.dsiCheck[l][k] || !rebuiltAsRead(kDsiCheckWords[k])) continue;
        ++r.resetDiffer[l];
        if (r.resets < 12) r.reset[r.resets++] = {uint8_t(l), uint16_t(kDsiCheckWords[k]), found, s.dsiCheck[l][k]};
      }
    }
    // dsi_timing_setup (with the DSC word); the boot chain's other words as read at sleep entry (kDsiCheckWords); the command FIFO
    // route idle (dsi_ctrl_hw_cmn_reset_cmd_fifo: TEST_PATTERN_GEN_CTRL 0, the TPG DMA FIFO reset pulsed); dsi_sw_reset,
    // dsi_ctrl_enable (CTRL enabled, without the mode bits).
    for (unsigned l = 0; l < 2; ++l)
      for (unsigned k = 0; k < kDsiWordCount; ++k)
        if (kDsiWords[k] != kDsiCtrl && kDsiWords[k] != kDsiIntrCtrl) wr(kDsi[l] + kDsiWords[k], s.dsi[l][k]);
    for (unsigned l = 0; l < 2; ++l)
      for (unsigned k = 0; k < kDsiCheckCount; ++k)
        if (rebuiltAsRead(kDsiCheckWords[k])) wr(kDsi[l] + kDsiCheckWords[k], s.dsiCheck[l][k]);
    for (unsigned l = 0; l < 2; ++l) {
      wr(kDsi[l] + slices::kDsiTpgCtrl, 0);
      wr(kDsi[l] + slices::kDsiShadow[2], 1);
      io.delayUs(1);
      wr(kDsi[l] + slices::kDsiShadow[2], 0);
    }
    swReset();
    for (unsigned l = 0; l < 2; ++l) {
      wr(kDsi[l] + kDsiClkCtrl, s.dsiWord(l, kDsiClkCtrl));
      wr(kDsi[l] + kDsiIntrCtrl, s.dsiWord(l, kDsiIntrCtrl) & kDsiIntrMasks);
      wr(kDsi[l] + kDsiCtrl, (s.dsiWord(l, kDsiCtrl) & ~panel::kCtrlRun) | panel::kCtrlEnable);
    }
    // dsi_mgr_bridge_power_on on this board: both PHYs' retime FIFOs toggled, then each controller reset with its clocks forced.
    for (unsigned l = 0; l < 2; ++l) {
      wr(kDsiPhy[l] + kPhyRbuf, 0);
      wr(kDsiPhy[l] + kPhyRbuf, 1);
    }
    resetHosts();
    checkHosts();
    return r.ok;
  }
  // Loads only, the hosts' clocks on: what of their configuration reads otherwise than at sleep entry (Report::diff).
  void checkHosts()
  {
    r.dsiChecked = true;
    const auto same = [this](unsigned l, uint32_t off, uint32_t was) {
      const uint32_t now = io.rd(kDsi[l] + off);
      if (now == was) return;
      ++r.dsiDiffer[l];
      if (r.diffs < 4) r.diff[r.diffs++] = {uint8_t(l), uint16_t(off), was, now};
    };
    for (unsigned l = 0; l < 2; ++l) {
      for (unsigned k = 0; k < kDsiWordCount; ++k)
        if (kDsiWords[k] != kDsiCtrl && kDsiWords[k] != kDsiIntrCtrl) same(l, kDsiWords[k], s.dsi[l][k]);
      for (unsigned k = 0; k < kDsiCheckCount; ++k) same(l, kDsiCheckWords[k], s.dsiCheck[l][k]);
    }
  }

  // ------------------------------------------------------------------------------------------------------- MDSS
  void pllOff(unsigned p)   // _alpha_pll_lucid_evo_disable: output gated, outputs off, standby
  {
    const uint64_t b = kDispCc + kCcPll[p];
    clear(b + kPllMode, kPllOutctrl);
    clear(b + kPllUserCtl, kPllOutputs);
    wr(b + kPllOpmode, 0);
  }
  bool pllEnable(unsigned p)   // alpha_pll_lucid_evo_enable
  {
    const uint64_t b = kDispCc + kCcPll[p];
    set(b + kPllMode, kPllResetN);
    wr(b + kPllOpmode, kPllRun);
    if (!poll(b + kPllMode, kPllLockDet, kPllLockDet, 1, 1500, "a display PLL did not lock")) return false;
    set(b + kPllUserCtl, kPllOutputs);
    set(b + kPllMode, kPllOutctrl);
    return r.ok;
  }
  // A PLL in use (Snapshot::ccUse), as dispcc-sm8750's probe and the MDP or AHB source's prepare bring it up:
  // clk_lucid_evo_pll_configure (skipped while it runs: an MMCX that did not collapse; else the words, output off, standby, out of
  // reset), the calibration alpha_pll_lucid_evo_prepare runs when PCAL_NOT_DONE reads set, then the enable. The words are the
  // boot's for this PLL (its rate's L and ALPHA, which Linux's set_rate would write over the probe's, and the CONFIG_CTL words
  // it ran with).
  bool pllOn(unsigned p)
  {
    const uint64_t b = kDispCc + kCcPll[p];
    if (pllRunning(io.rd(b + kPllMode), io.rd(b + kPllOpmode))) return true;
    for (unsigned k = 0; k < kPllWordCount; ++k) wr(b + kPllWords[k], k == kPllUserCtlWord ? s.pll[p][k] & ~kPllOutputs : s.pll[p][k]);
    clear(b + kPllMode, kPllOutctrl);
    wr(b + kPllOpmode, 0);
    set(b + kPllMode, kPllResetN);
    if (io.rd(b + kPllMode) & kPllPcalNotDone) {
      if (!pllEnable(p)) return false;
      pllOff(p);
    }
    return pllEnable(p);
  }

  bool mdssOff()
  {
    at("MDSS off");
    // VBIF's AXI port halted, then dpu_runtime_suspend's clocks (vsync, LUT; MDP is aon, its source parked), msm_mdss's (GCC's
    // display AXI, the MDSS AHB, its source parked), the escape sources, the GDSC, the DISPCC PLLs in use to standby (both sources
    // are on XO by then). Only advance r.reached after VBIF halts; on timeout, release the halt and stay at kLink so the undo
    // rebuilds only the link and panel without running mdssOn() / dpuOn() against an uncollapsed MDSS GDSC.
    set(kVbif + kVbifClkOn, 1);
    wr(kVbif + kVbifAxiHalt0, 1);
    if (!poll(kVbif + kVbifAxiHalt1, 1, 1, 100, 4000, "VBIF's AXI port did not halt")) {
      wr(kVbif + kVbifAxiHalt0, 0);
      wr(kVbif + kVbifClkOn, s.vbifClkOn);
      return false;
    }
    r.reached = kMdssDepth;
    if (!branch(kCcVsync, false) || !branch(kCcMdpLut, false) || !rcgPark(kRcgMdp, true) || !rcgPark(kRcgEsc0, true) ||
        !rcgPark(kRcgEsc1, true))
      return false;
    wr(kGcc + kGccDispHfAxi, s.gccAxi & ~kCbcrEnable);
    if (!branch(kCcAhb, false) || !rcgPark(kRcgAhb, true)) return false;
    const uint64_t g = kDispCc + kCcMdssGdsc;
    if (io.rd(g) & kGdscHwCtrl) {
      clear(g, kGdscHwCtrl);
      io.delayUs(1);
    }
    set(g, kGdscCollapse);
    if (!poll(kDispCc + kCcGdscCfg, kGdscCfgDown, kGdscCfgDown, 1, 2000, "the MDSS GDSC did not power down")) return false;
    for (unsigned p = 0; p < 2; ++p)
      if (s.ccUse & (1u << p)) pllOff(p);
    return r.ok;
  }

  bool mdssOn()
  {
    at("MDSS on");
    for (unsigned k = 0; k < kCcAonCount; ++k) wr(kDispCc + kCcAon[k], s.aon[k]);
    for (unsigned p = 0; p < 2; ++p)   // before the sources leave XO for them
      if ((s.ccUse & (1u << p)) && !pllOn(p)) return false;
    const uint64_t g = kDispCc + kCcMdssGdsc;
    wr(g, s.gdscr & ~kGdscCollapse);
    if (!poll(kDispCc + kCcGdscCfg, kGdscCfgUp, kGdscCfgUp, 1, 2000, "the MDSS GDSC did not power up")) return false;
    io.delayUs(1);
    // msm_mdss_enable's clocks, dpu_runtime_resume's, the escape sources for the link that follows.
    if (!rcgPark(kRcgAhb, false) || !branch(kCcAhb, true)) return false;
    wr(kGcc + kGccDispHfAxi, s.gccAxi);
    if (!rcgPark(kRcgMdp, false) || ((s.mdp & kCbcrEnable) && !branch(kCcMdp, true)) || !rcgPark(kRcgEsc0, false) ||
        !rcgPark(kRcgEsc1, false))
      return false;
    if ((s.mdpLut & kCbcrEnable) && !branch(kCcMdpLut, true)) return false;
    if (!rcgRestore(kRcgVsync) || ((s.vsync & kCbcrEnable) && !branch(kCcVsync, true))) return false;
    // MDSS's UBWC words, VBIF's port released and its configuration.
    for (unsigned k = 0; k < kDpuUbwcWords; ++k) wr(kMdss + kDpu.off[k], s.dpu[k]);
    wr(kVbif + kVbifAxiHalt0, 0);
    for (unsigned k = 0; k < kVbifWords; ++k) wr(kVbif + vbifWord(k), s.vbif[k]);
    wr(kVbif + kVbifClkOn, s.vbifClkOn);
    return r.ok;
  }

  // The DPU's configuration written back, then flushed the way msm's trigger_flush does: the sub-flushes, CTL_FLUSH last. The
  // timing engines start in the caller; the interrupt enables after that (interruptsOn).
  uint32_t dpuWord(uint64_t pa) const
  {
    for (unsigned k = 0; k < kDpu.n; ++k)
      if (kMdss + kDpu.off[k] == pa) return s.dpu[k];
    return 0;
  }
  bool dpuOn()
  {
    at("DPU configuration");
    for (unsigned k = kDpuUbwcWords; k < kDpu.n; ++k) wr(kMdss + kDpu.off[k], s.dpu[k]);
    for (unsigned c = 0; c < kCtlCount; ++c) {
      const uint64_t b = kMdp + kCtlBase + kCtlStride * c;
      const uint32_t intf = dpuWord(b + kCtlIntfActive);
      if (!intf) continue;
      const uint32_t pipes = dpuWord(b + kCtlPipeActive) | dpuWord(b + kCtlFetchActive), lms = dpuWord(b + kCtlLayerActive);
      uint32_t flush = slices::kFlushIntf | 1u << 17;
      for (const Pipe &p : kPipes)
        if (pipes & (1u << p.activeBit)) flush |= 1u << p.flushBit;
      for (unsigned m = 0; m < kLmCount; ++m)
        if (lms & (1u << m)) flush |= 1u << kLmFlushBit[m];
      if (const uint32_t dsc = dpuWord(b + kCtlDscActive)) {
        wr(b + kCtlDscFlush, dsc);
        flush |= 1u << 22;
      }
      if (const uint32_t merge = dpuWord(b + kCtlMerge3dActive)) {
        wr(b + kCtlMerge3dFlush, merge);
        flush |= 1u << 23;
      }
      for (unsigned d = 0; d < kDsppCount; ++d)
        if (lms & (1u << d)) {
          wr(b + kCtlDspp0Flush + 4 * d, slices::kDsppFlushPcc);
          flush |= slices::kFlushDspp;
        }
      wr(b + kCtlIntfFlush, intf);
      wr(b + kCtlFlush, flush);
    }
    return r.ok;
  }
};

// Power-off down to the snapshot's depth; the caller stopped both timing engines and holds every other display access off.
// Stops at the first failure: Report::reached says what the undo (powerOn from that depth) has to bring back.
template <class Io>
Report powerOff(Io &io, const Snapshot &s)
{
  Report r;
  {
    Run<Io> run(io, s, r);
    if (!s.valid) run.fail("no capture");
    else if (run.panelOff() && s.depth >= kLink && run.linkOff() && s.depth >= kMdssDepth) run.mdssOff();
  }
  return r;
}

// Power-on from `depth` (the snapshot's after a sleep, a failed power-off's reached for its undo) to stopped engines with the panel
// on and the DPU flushed. Stops at the first failure (a later step would reach a block an earlier one left unpowered).
template <class Io>
Report powerOn(Io &io, const Snapshot &s, unsigned depth)
{
  Report r;
  {
    Run<Io> run(io, s, r);
    if (!s.valid || depth > s.depth) run.fail("no capture of that depth");
    else if (depth == kHosts) run.hostsBack();
    else if ((depth < kMdssDepth || run.mdssOn()) && (depth < kLink || run.linkOn())) {
      if (depth == kPanel) run.resetHosts();
      if (run.panelOn() && depth >= kMdssDepth) run.dpuOn();
    }
  }
  return r;
}

// After the engines started: the DPU's interrupt enables as captured (an MMCX collapse cleared them).
template <class Io>
void interruptsOn(Io &io, const Snapshot &s)
{
  if (!s.valid || s.depth < kMdssDepth) return;
  io.wr(kMdp + kTopIntr2En, s.intr2En);
  io.wr(kMdp + kTopIntrEn, s.intrEn);
}

}  // namespace cold
}  // namespace sm8750dpu
