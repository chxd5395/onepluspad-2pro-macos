// SPDX-License-Identifier: BSD-2-Clause-Patent
// The DWC3 and xHCI registers host mode uses. Board data comes from the board manifest.
// The shared USB facts (GCC clocks, QSCRATCH, SPMI windows) are Sm8750Dwc3's (package/Sm8750Dwc3/Sm8750UsbHw.h, included).
#pragma once
#include <stdint.h>
#include "Sm8750UsbHw.h"
#include "ErhaiUsbHostBoard.h"

namespace sm8750usbhost {

// ------------------------------------------------------------------------------------------------------ DWC3 core (DT, LNX)
// usb@a600000: the xHCI registers are the first 32 KiB (DWC3_XHCI_REGS_END 0x7fff), the global registers start at +0xc100.
constexpr uint64_t kXhci = sm8750hw::kDwc3;
constexpr uint32_t kXhciBytes = 0x8000;
constexpr uint32_t kGctlPrtcapShift = 12, kGctlPrtcapMask = 3u << 12;   // GCTL[13:12]: 1 host, 2 device, 3 OTG (DRD)
enum Prtcap : uint32_t { kPrtcapNone = 0, kPrtcapHost = 1, kPrtcapDevice = 2, kPrtcapOtg = 3 };
constexpr uint32_t kGctlCoreSoftReset = 1u << 11, kGctlDsblClkGtng = 1u << 0;
constexpr uint32_t kGstsCurmodMask = 3u;                                // GSTS[1:0]: 0 device, 1 host
constexpr uint32_t kGusb2PhySusphy = 1u << 6, kGusb2PhyEnblslpm = 1u << 8;
constexpr uint32_t kGusb3PipeSusphy = 1u << 17, kGusb3PipeUxExitPx = 1u << 27, kGusb3PipeDisRxDetInP3 = 1u << 28;

// ------------------------------------------------------------------------------------------------------------- xHCI (XHCI)
// Operational registers (from CAPLENGTH)
constexpr uint32_t kOpUsbCmd = 0x00, kOpUsbSts = 0x04, kOpPortBase = 0x400, kOpPortStride = 0x10;
constexpr uint32_t kUsbCmdRun = 1u << 0, kUsbCmdHcrst = 1u << 1, kUsbCmdInte = 1u << 2, kUsbStsHalted = 1u << 0;
// PORTSC
constexpr uint32_t kPortCcs = 1u << 0, kPortPed = 1u << 1, kPortPr = 1u << 4, kPortPp = 1u << 9;
constexpr uint32_t portSpeed(uint32_t portsc) { return (portsc >> 10) & 0xfu; }
// ------------------------------------------------------------------------------------- host mode: DWC3 side (LNX, SUN, H5)
// The register words the host switch (XhciHost.h) writes, offsets from the core base. LNX core.h/core.c/drd.c (behaviour only):
// a core leaving device mode has its device controller stopped (DCTL.RUN_STOP 0, DSTS.DEVCTRLHLT) and soft reset (DCTL.CSFTRST,
// which clears itself; DWC_usb31 1.90a and later may take > 50 ms, before 1.90a 50 ms more are needed before the PHY is touched);
// GCTL.CORESOFTRESET is pulsed for 100 ms on a role change only for DWC_usb3 and DWC_usb31 before 1.90a (GVERSION 0x3139302a);
// GUSB2PHYCFG.SUSPHY/ENBLSLPM and GUSB3PIPECTL.SUSPHY off (snps,dis_u2_susphy_quirk, snps,dis_enblslpm_quirk on piano); then
// GCTL.PRTCAPDIR = 1. GUCTL.HSTINAUTORETRY stays off: with it a core that meets transaction errors can stop answering endpoint
// commands, and the controller is dead then (LNX 734ae15ab95a).
constexpr uint32_t kGsbusCfg0 = 0xc100, kGctl = 0xc110, kGsts = 0xc118, kGsnpsid = 0xc120, kGversion = 0xc1a0,
                   kGusb2PhyCfg = 0xc200, kGusb3PipeCtl = 0xc2c0, kGevntSiz = 0xc408, kDctl = 0xc704, kDsts = 0xc70c;
constexpr uint32_t kDctlRunStop = 1u << 31, kDctlCsftrst = 1u << 30, kDctlUlstChngReqMask = 0xfu << 5;
constexpr uint32_t kDstsDevCtrlHlt = 1u << 22;
constexpr uint32_t kGevntSizIntMask = 1u << 31;
// GUCTL1.RESUME_OPMODE_HS_HOST (bit 10): the host keeps high-speed terminations through a resume, or the first packets after
// it can be sent with a bad CRC (LNX dwc3 core.c, snps,resume-hs-terminations, which sm8750.dtsi sets). Host role only.
constexpr uint32_t kGuctl1 = 0xc11c, kGuctl1ResumeOpmodeHsHost = 1u << 10;
// GCTL.DSBLCLKGTNG (kGctlDsblClkGtng) in host mode on DWC_usb31 2.00a, this SoC's core: a CSR read that coincides with the core's
// RAM clock gating entry times out (Synopsys STAR 4846132), so Linux turns the clock gating off on that version for a core that can
// be a host (LNX dwc3 core.c, dwc3_core_setup_global_control).
constexpr uint32_t kDwc31Version190a = 0x3139302a, kDwc31Version200a = 0x3230302a;
// DWC3_LLUCTL(n) for port n = 0 (SM8750 has one USB3 port) and FORCE_GEN1 (linux-sm8750 @ e87020348141 drivers/usb/dwc3/core.h:183,679).
constexpr uint32_t kLluCtl = 0xd024, kLluCtlForceGen1 = 1u << 10;
constexpr uint32_t kIpDwc3 = 0x5533, kIpDwc31 = 0x3331, kIpDwc32 = 0x3332;   // GSNPSID[31:16]

}  // namespace sm8750usbhost
