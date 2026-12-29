// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests for DpuCold.h against a register model of the display's power: DISPCC and the display blocks answer only while MMCX
// is up, MDSS / DPU / VBIF / DSI / PHY only with the MDSS GDSC and AHB clock on, a DSI host only with its link clocks on, a DSI PLL
// only with its PHY's bias on (every other access is a violation, the hardware's bus hang). The model's PLLs lock, GDSC, RCGs and
// branches switch, VBIF acknowledges its halt, the command FIFO decodes each DCS packet; an MMCX collapse resets every word. The
// MDP and AHB sources switch, and their branches run, only with the DISPCC PLL they select running; stopping a PLL a source still
// selects is a violation.
// The boot words are the tablet's (the PHY, PLL and DSI words of a boot readout, the MDP source's CFG) where they matter, a pattern
// elsewhere. The tablet's MDP source is on PLL0; its AHB source's parent was never read, so both XO (PLL1 unused and off) and PLL1
// are run.
#include "DpuCold.h"

#include <algorithm>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

using namespace sm8750dpu;
using namespace sm8750dpu::cold;

static unsigned gChecks, gFailures;
#define CHECK(cond)                                                                                              \
  do {                                                                                                           \
    ++gChecks;                                                                                                   \
    if (!(cond)) {                                                                                               \
      ++gFailures;                                                                                               \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                       \
    }                                                                                                            \
  } while (0)

using Bytes = std::vector<uint8_t>;
constexpr uint32_t kTpgPowerOn = 0x00000004;   // a host's TEST_PATTERN_GEN_CTRL after a power-on (the tablet's: TPG_DMA_FIFO_MODE)
// The command engine words the tablet's boot chain sets (CMD_CFG0, CMD_CFG1, CMD_MODE_MDP_CTRL2) and the values a power-on leaves
// in them, as the tablet read them; DMA_CMD_OFFSET, the boot chain's last command buffer (not rebuilt, not compared).
struct BootWord {
  uint32_t off, boot, powerOn;
};
constexpr BootWord kBootWords[] = {{0x040, 0x06100008, 0x06100006}, {0x044, 0x00013c2c, 0x00003c2c}, {0x1b8, 0x00110006, 0x00000006}};
constexpr uint32_t kDmaCmdOffset = 0x048, kDmaCmdOffsetBoot = 0xd3611000;

struct Model {
  std::map<uint64_t, uint32_t> reg;
  uint64_t now = 0;
  bool mmcx = true, vddioOn = true;
  bool ucscWriteOnly = false;   // the UCSC's coefficients read as 0: nothing says that they read back
  bool failDsiPll = false, failVbif = false, failDcs = false;
  uint32_t slaveAtStart[4] = {};   // the slave's OUTDIV_RATE, CLK_CFG0, CLK_CFG1 DSICLK_SEL, PERF_OPTIMIZE as the master PLL starts
  std::vector<std::string> violations;
  std::vector<Bytes> dcs[2];
  std::vector<uint32_t> fifo[2];
  struct Event {
    uint64_t us;
    int what;   // a gpio, or -1 vddio
    bool on;
  };
  std::vector<Event> events;
  std::vector<uint64_t> stored;
  unsigned storesIn(uint64_t lo, uint64_t hi) const
  {
    unsigned n = 0;
    for (uint64_t pa : stored) n += pa >= lo && pa < hi;
    return n;
  }

  uint32_t get(uint64_t pa) const
  {
    const auto it = reg.find(pa);
    return it == reg.end() ? 0 : it->second;
  }
  static bool dispcc(uint64_t pa) { return pa >= kDispCc && pa < kDispCc + 0x20000; }
  static int dsiHost(uint64_t pa)
  {
    for (unsigned l = 0; l < 2; ++l)
      if (pa >= kDsi[l] && pa < kDsi[l] + kDsiBytes) return int(l);
    return -1;
  }
  static int pll(uint64_t pa)
  {
    for (unsigned l = 0; l < 2; ++l)
      if (pa >= kDsiPll[l] && pa < kDsiPll[l] + kDsiPllBytes) return int(l);
    return -1;
  }
  static bool mdss(uint64_t pa)
  {
    return (pa >= kMdss && pa < kMdp + kMdpBytes) || (pa >= kVbif && pa < kVbif + 0x1000) || (pa >= kDsi[0] && pa < kDsi[1] + 0x2000);
  }
  bool branchOn(uint32_t cbcr) const { return !(get(kDispCc + cbcr) & kCbcrOff); }
  bool gdscOn() const { return get(kDispCc + kCcMdssGdsc) >> 31; }
  void check(uint64_t pa, const char *op)
  {
    char what[160] = "";
    if ((dispcc(pa) || mdss(pa)) && !mmcx) std::snprintf(what, sizeof what, "%s %#llx with MMCX down", op, (unsigned long long)pa);
    else if (mdss(pa) && (!gdscOn() || !branchOn(kCcAhb)))
      std::snprintf(what, sizeof what, "%s %#llx with the GDSC or MDSS AHB off", op, (unsigned long long)pa);
    else if (const int l = dsiHost(pa); l >= 0 && (!branchOn(kCcEsc[l]) || !branchOn(kCcByte[l]) || !branchOn(kCcPclk[l])))
      std::snprintf(what, sizeof what, "%s %#llx with DSI%d's link clocks off", op, (unsigned long long)pa, l);
    else if (const int p = pll(pa); p >= 0 && (get(kDsiPhy[p] + kPhyCtrl0) & 0x60u) != 0x60u)
      std::snprintf(what, sizeof what, "%s %#llx with PLL%d's bias off", op, (unsigned long long)pa, p);
    if (*what) violations.push_back(what);
  }

  // ------------------------------------------------------------------------------------------------- the Io
  uint32_t rd(uint64_t pa)
  {
    check(pa, "load");
    if (ucscWriteOnly)
      for (uint64_t block : ucsc::kBlocks)
        if (pa > block && pa < block + 4 * kUcscWords) return 0;
    return get(pa);
  }
  bool wr(uint64_t pa, uint32_t v, int = -1)
  {
    if (!storeAllowed(pa)) {
      char what[96];
      std::snprintf(what, sizeof what, "store %#llx outside the cold path's list", (unsigned long long)pa);
      violations.push_back(what);
      return false;
    }
    check(pa, "store");
    stored.push_back(pa);
    store(pa, v);
    return true;
  }
  void delayUs(uint32_t us) { now += us; }
  void sleepMs(uint32_t ms) { now += 1000ull * ms; }
  uint64_t nowUs() { return now; }
  uintptr_t irqOff() { return 0; }
  void irqRestore(uintptr_t) {}
  bool vddio(bool on)
  {
    events.push_back({now, -1, on});
    vddioOn = on;
    return true;
  }

  // ------------------------------------------------------------------------------------------------- the hardware
  void store(uint64_t pa, uint32_t v)
  {
    if (dispcc(pa)) return storeCc(uint32_t(pa - kDispCc), v);
    for (unsigned g : kPins)
      if (pa == pinIo(g)) events.push_back({now, int(g), (v & kPinOut) != 0});
    if (pa == kVbif + kVbifAxiHalt0) reg[kVbif + kVbifAxiHalt1] = failVbif ? 0 : v & 1u;
    for (unsigned l = 0; l < 2; ++l) {
      const uint64_t p = kDsiPhy[l];
      if (pa == p + kPhyRefgen) reg[p + kPhyStatus] = v & 1u;
      if (pa == p + kPhyPllCntrl && !l) {
        if (v & 1u) {
          const uint32_t at[4] = {get(kDsiPll[1] + 0x154), get(kDsiPhy[1] + kPhyClkCfg0), get(kDsiPhy[1] + kPhyClkCfg1) & 3u,
                                  get(kDsiPll[1] + 0x260)};
          std::copy(at, at + 4, slaveAtStart);
        }
        const bool lock = (v & 1u) && !failDsiPll && get(kDsiPll[0] + kPllSystemMuxes) == kPllBiasOn && (get(p + kPhyCtrl0) & 0x20u);
        reg[kDsiPll[0] + kPllStatusOne] = (get(kDsiPll[0] + kPllStatusOne) & ~1u) | (lock ? 1u : 0u);
      }
      const uint64_t d = kDsi[l];
      if (pa == d + kDsiIntrCtrl) {   // the even bits are write-one-to-clear status, the odd ones the masks
        reg[pa] = (get(pa) & 0x55555555u & ~v) | (v & 0xaaaaaaaau);
        return;
      }
      if (pa == d + slices::kDsiTpgFifo) {
        fifo[l].push_back(v);
        return;
      }
      if (pa == d + slices::kDsiTrigDma && (v & 1u)) return trigger(l);
    }
    reg[pa] = v;
  }
  void trigger(unsigned l)
  {
    const uint64_t d = kDsi[l];
    const uint32_t ctrl = get(d + kDsiCtrl);
    std::vector<uint32_t> words;
    words.swap(fifo[l]);
    if (failDcs || (ctrl & 5u) != 5u || get(d + slices::kDsiTpgCtrl) != panel::kTpgFifo || words.empty()) return;
    const uint32_t w0 = words[0], type = (w0 >> 16) & 0x3f;
    Bytes b;
    if (type == 0x05 || type == 0x15) {
      b.push_back(uint8_t(w0));
      if (type == 0x15) b.push_back(uint8_t(w0 >> 8));
      if (w0 & 0x40000000u) violations.push_back("a short write marked long");
    } else if (type == 0x39 && (w0 & 0x40000000u)) {
      const unsigned wc = w0 & 0xffffu;
      for (unsigned i = 0; i < wc; ++i) b.push_back(1 + i / 4 < words.size() ? uint8_t(words[1 + i / 4] >> (8 * (i % 4))) : 0);
      if (get(d + slices::kDsiDmaLength) != 4 + 4 * ((wc + 3) / 4)) violations.push_back("a long write's DMA length");
    } else {
      char what[64];
      std::snprintf(what, sizeof what, "a packet of data type %#x", type);   // a PPS (0x0a) or compression mode (0x07) among them
      violations.push_back(what);
      return;
    }
    dcs[l].push_back(b);
    reg[d + kDsiIntrCtrl] |= 1u;   // CMD_DMA_DONE
  }
  bool pllRuns(unsigned p) const { return pllRunning(get(kDispCc + kCcPll[p] + kPllMode), get(kDispCc + kCcPll[p] + kPllOpmode)); }
  // The MDP and AHB sources' DISPCC PLL, when they select one (any other source's parent is not modelled: it runs).
  bool sourceRuns(unsigned r) const
  {
    if (r != kRcgMdp && r != kRcgAhb) return true;
    const unsigned p = ccPllOf(r == kRcgMdp, get(kDispCc + kRcgCmd[r] + 4));
    return p == kCcXo || (p < 2 && pllRuns(p));
  }
  void storeCc(uint32_t o, uint32_t v)
  {
    const uint64_t pa = kDispCc + o;
    for (unsigned r = 0; r < kRcgCount; ++r)
      if (o == kRcgCmd[r]) {
        reg[pa] = (v & ~kRcgUpdate & ~kRcgRootOff) | ((v & kRcgRootEn) ? 0 : (get(pa) & kRcgRootOff));
        if ((v & kRcgUpdate) && !sourceRuns(r)) reg[pa] |= kRcgUpdate;   // the switch waits for its new source
        return;
      }
    if (o == kCcMdssGdsc) {
      const bool on = !(v & kGdscCollapse);
      reg[pa] = (v & 0x7fffffffu) | (on ? 1u << 31 : 0);
      reg[kDispCc + kCcGdscCfg] = on ? kGdscCfgUp : kGdscCfgDown;
      if (!on) collapseGdsc();
      return;
    }
    for (uint32_t p : kCcPll)
      if (o == p + kPllMode || o == p + kPllOpmode) {
        reg[pa] = v;
        const uint32_t mode = get(kDispCc + p + kPllMode);
        const bool lock = get(kDispCc + p + kPllOpmode) == kPllRun && (mode & kPllResetN) && (get(kDispCc + p + 0x10) & 0xffffu);
        reg[kDispCc + p + kPllMode] = (mode & ~kPllLockDet & ~(lock ? kPllPcalNotDone : 0u)) | (lock ? kPllLockDet : 0u);
        const unsigned n = p ? 1 : 0;
        if (!pllRuns(n) && (ccPllOf(true, get(kDispCc + kRcgCmd[kRcgMdp] + 4)) == n ||
                            ccPllOf(false, get(kDispCc + kRcgCmd[kRcgAhb] + 4)) == n)) {
          char what[80];
          std::snprintf(what, sizeof what, "DISPCC PLL%u stopped under the MDP or AHB source", n);
          violations.push_back(what);
        }
        return;
      }
    // A branch: CLK_OFF follows its enable.
    const uint32_t branches[] = {kCcAhb, kCcMdp, kCcMdpLut, kCcVsync, kCcEsc[0], kCcEsc[1], kCcByte[0], kCcByte[1],
                                 kCcByteIntf[0], kCcByteIntf[1], kCcPclk[0], kCcPclk[1]};
    for (uint32_t b : branches)
      if (o == b) {
        const bool runs = (v & kCbcrEnable) && (b == kCcMdp ? sourceRuns(kRcgMdp) : b == kCcAhb ? sourceRuns(kRcgAhb) : true);
        reg[pa] = (v & ~kCbcrOff) | (runs ? 0 : kCbcrOff);
        return;
      }
    reg[pa] = v;
  }
  // The GDSC's domain loses its words (the retention flops kept nothing the cold path relies on); the hosts' TEST_PATTERN_GEN_CTRL
  // comes back non-zero, as on the tablet.
  void collapseGdsc()
  {
    for (auto it = reg.begin(); it != reg.end();)
      it = mdss(it->first) ? reg.erase(it) : std::next(it);
    powerOnHosts();
  }
  void powerOnHosts()
  {
    for (uint64_t pll : kDsiPll) reg[pll + 0x260] = 0x23;   // PERF_OPTIMIZE as the tablet reads it back
    for (unsigned l = 0; l < 2; ++l) {
      reg[kDsi[l] + slices::kDsiTpgCtrl] = kTpgPowerOn;
      for (const BootWord &w : kBootWords)
        reg[kDsi[l] + w.off] = w.powerOn;
    }
  }
  // MMCX collapsed and came back: DISPCC at its reset values, the display blocks with it.
  void collapseMmcx()
  {
    for (auto it = reg.begin(); it != reg.end();)
      it = dispcc(it->first) || mdss(it->first) ? reg.erase(it) : std::next(it);
    powerOnHosts();
    for (uint32_t c : kRcgCmd) reg[kDispCc + c] = kRcgRootOff;
    const uint32_t branches[] = {kCcAhb, kCcMdp, kCcMdpLut, kCcVsync, kCcEsc[0], kCcEsc[1], kCcByte[0], kCcByte[1],
                                 kCcByteIntf[0], kCcByteIntf[1], kCcPclk[0], kCcPclk[1]};
    for (uint32_t b : branches) reg[kDispCc + b] = kCbcrOff;
    for (uint32_t p : kCcPll) reg[kDispCc + p + kPllMode] = kPllPcalNotDone;
    reg[kDispCc + kCcMdssGdsc] = kGdscCollapse;
    reg[kDispCc + kCcGdscCfg] = kGdscCfgDown;
  }
};

// ------------------------------------------------------------------------------------------------------- the boot
static uint32_t pattern(uint64_t pa) { return uint32_t(pa * 2654435761u) | 1u; }

struct Boot {
  std::map<uint64_t, uint32_t> words;   // what a rebuild must give back
  void set(Model &m, uint64_t pa, uint32_t v)
  {
    m.reg[pa] = v;
    words[pa] = v;
  }
};

// The boot readout's PHY words (both PHYs; the slave differs in CLK_CFG1, PLL_CNTRL and PHY_STATUS) and the master PLL's.
static const std::map<uint32_t, uint32_t> kPhy0 = {
    {0x010, 0x31}, {0x014, 0x31}, {0x018, 0x00}, {0x01c, 0x01}, {0x020, 0x56}, {0x024, 0x7f}, {0x028, 0x00}, {0x02c, 0x00},
    {0x030, 0x04}, {0x034, 0x21}, {0x038, 0x84}, {0x03c, 0x01}, {0x040, 0xb8}, {0x0a0, 0x1f}, {0x0a4, 0x00}, {0x0a8, 0x00},
    {0x0ac, 0x00}, {0x0b0, 0x00}, {0x0b4, 0x00}, {0x0b8, 0x2c}, {0x0bc, 0x0c}, {0x0c0, 0x0c}, {0x0c4, 0x1d}, {0x0c8, 0x1a},
    {0x0cc, 0x0c}, {0x0d0, 0x0c}, {0x0d4, 0x0b}, {0x0d8, 0x02}, {0x0dc, 0x04}, {0x0e0, 0x00}, {0x0e4, 0x24}, {0x0e8, 0x11},
    {0x0ec, 0x88}, {0x0f0, 0x00}, {0x0f4, 0x3d}, {0x0f8, 0x38}, {0x0fc, 0x00}, {0x100, 0x55}, {0x104, 0x00}, {0x108, 0x00},
    {0x10c, 0x00}, {0x110, 0x19}, {0x114, 0x04}, {0x128, 0x00}, {0x140, 0x1f}, {0x148, 0x1f}, {0x14c, 0x3f}, {0x1ac, 0x01},
    {0x1b0, 0x07}};
static const std::map<uint32_t, uint32_t> kPll0 = {
    {0x004, 0x03}, {0x010, 0x00}, {0x018, 0x01}, {0x020, 0x00}, {0x024, 0x4e}, {0x028, 0xc0}, {0x044, 0x40}, {0x068, 0xba},
    {0x078, 0x0c}, {0x090, 0x2f}, {0x094, 0x3f}, {0x0a8, 0x00}, {0x0b8, 0x00}, {0x0bc, 0x12}, {0x0c8, 0x08}, {0x0e0, 0x23},
    {0x0e4, 0x09}, {0x0e8, 0xef}, {0x0ec, 0x01}, {0x150, 0x00}, {0x154, 0x00}, {0x158, 0x40}, {0x160, 0x0a}, {0x168, 0xc0},
    {0x170, 0x82}, {0x178, 0x4c}, {0x190, 0x80}, {0x194, 0x06}, {0x1b0, 0x51}, {0x240, 0x08}, {0x248, 0x20}, {0x250, 0x10},
    {0x258, 0x01}, {0x260, 0x22}};
static const uint32_t kLane[5][7] = {{0, 0, 0x0a, 0, 0, 3, 0x40}, {0, 0, 0x0a, 0, 0, 0, 0x40}, {0, 0, 0x0a, 0, 0, 0, 0x40},
                                     {0, 0, 0x0a, 0, 0, 0, 0x46}, {0, 0, 0x8a, 0, 0, 0, 0x41}};
constexpr uint32_t kCtrlVideo = 0x1f7;

constexpr uint32_t kMdpCfg = 0x00100105;                    // the boot readout's: PLL0, divider 3
constexpr uint32_t kAhbOnXo = 0x00000000, kAhbOnPll1 = 0x41f;   // XO; PLL1 main / 16 (dispcc-sm8750's 37.5 MHz)

static Boot boot(Model &m, uint32_t ahbCfg = kAhbOnXo)
{
  Boot b;
  const bool pll1 = ccPllOf(false, ahbCfg) == 1;
  for (unsigned g : kPins) {
    m.reg[pinCfg(g)] = kPinOe | 0x1c0u;   // GPIO, output, 16 mA
    b.set(m, pinIo(g), kPinOut);
  }
  // DISPCC: the PLLs the sources select locked and on (an unused PLL1 off, its words not the rebuild's), the sources configured,
  // every branch running, the GDSC on, the always-on words.
  for (unsigned p = 0; p < 2; ++p) {
    const bool used = !p || pll1;
    for (unsigned k = 0; k < kPllWordCount; ++k) {
      const uint64_t pa = kDispCc + kCcPll[p] + kPllWords[k];
      m.reg[pa] = k == kPllUserCtlWord ? (used ? kPllOutputs : 0u) : k == 0 ? 0x00440059u + p : pattern(pa);   // L with CAL_L
      if (used) b.words[pa] = m.reg[pa];
    }
    m.reg[kDispCc + kCcPll[p] + kPllOpmode] = used ? kPllRun : 0;
    m.reg[kDispCc + kCcPll[p] + kPllMode] = used ? kPllLockDet | kPllResetN | 2u | kPllOutctrl : kPllPcalNotDone;
  }
  for (unsigned r = 0; r < kRcgCount; ++r) {   // the parked (shared) sources have no M/N/D the rebuild writes
    m.reg[kDispCc + kRcgCmd[r]] = 0;
    for (unsigned k = 1; k <= (r < kRcgVsync ? 1u : 4u); ++k)
      b.set(m, kDispCc + kRcgCmd[r] + 4 * k, pattern(kDispCc + kRcgCmd[r] + 4 * k) & 0xffffu);
  }
  b.set(m, kDispCc + kRcgCmd[kRcgMdp] + 4, kMdpCfg);
  b.set(m, kDispCc + kRcgCmd[kRcgAhb] + 4, ahbCfg);
  for (uint32_t d : kCcByteDiv) b.set(m, kDispCc + d, 1);
  for (uint32_t br : {kCcAhb, kCcMdp, kCcMdpLut, kCcVsync, kCcEsc[0], kCcEsc[1], kCcByte[0], kCcByte[1], kCcByteIntf[0],
                      kCcByteIntf[1], kCcPclk[0], kCcPclk[1]})
    b.set(m, kDispCc + br, kCbcrEnable);
  b.set(m, kDispCc + kCcMdssGdsc, 0x80000000u | 0x00222800u);
  m.reg[kDispCc + kCcGdscCfg] = kGdscCfgUp;
  for (uint32_t a : kCcAon) b.set(m, kDispCc + a, a == 0xf000 ? 0x10 : 1);
  b.set(m, kGcc + kGccDispHfAxi, 1);
  // VBIF, MDSS UBWC, the DPU: a pattern; CTL0 drives the bonded pair from four pipes, four mixers, two DSC cores.
  m.reg[kVbif + kVbifClkOn] = 0;
  b.words[kVbif + kVbifClkOn] = 0;
  for (unsigned k = 0; k < kVbifWords; ++k) b.set(m, kVbif + vbifWord(k), pattern(kVbif + vbifWord(k)));
  for (unsigned k = 0; k < kDpu.n; ++k) b.set(m, kMdss + kDpu.off[k], pattern(kMdss + kDpu.off[k]));
  const uint64_t ctl0 = kMdp + kCtlBase;
  for (unsigned c = 0; c < kCtlCount; ++c) b.set(m, kMdp + kCtlBase + kCtlStride * c + kCtlIntfActive, 0);
  b.set(m, ctl0 + kCtlIntfActive, slices::kIntfFlushDsi);
  b.set(m, ctl0 + kCtlIntfMaster, slices::kDsiIntfMaster);
  b.set(m, ctl0 + kCtlPipeActive, 0xf0000);
  b.set(m, ctl0 + kCtlFetchActive, 0xf0000);
  b.set(m, ctl0 + kCtlLayerActive, 0xf);
  b.set(m, ctl0 + kCtlDscActive, 0x3);
  b.set(m, ctl0 + kCtlMerge3dActive, 0);
  b.set(m, kMdp + kTopIntrEn, 0);
  b.set(m, kMdp + kTopIntr2En, 0);
  // The DSI hosts (the boot readout's words where it has them) and PHYs.
  for (unsigned l = 0; l < 2; ++l) {
    for (unsigned k = 0; k < kDsiWordCount; ++k) b.set(m, kDsi[l] + kDsiWords[k], pattern(kDsi[l] + kDsiWords[k]) & 0xffffu);
    b.set(m, kDsi[l] + kDsiCtrl, kCtrlVideo);
    b.set(m, kDsi[l] + kDsiVidCfg0, 0x22009130);
    b.set(m, kDsi[l] + kDsiActiveH, 0x02960060);
    b.set(m, kDsi[l] + kDsiTotal, 0x0a6102c7);
    b.set(m, kDsi[l] + kDsiClkCtrl, 0x23f);
    b.words.erase(kDsi[l] + kDsiIntrCtrl);   // its masks are checked apart: the even bits are status
    b.set(m, kDsi[l] + kDsiVidCompress, 0x06a00b11);
    b.set(m, kDsi[l] + slices::kDsiTrigCtrl, 0x4);
    for (const BootWord &w : kBootWords) b.set(m, kDsi[l] + w.off, w.boot);
    m.reg[kDsi[l] + kDmaCmdOffset] = kDmaCmdOffsetBoot;
    m.reg[kDsi[l] + kDsiIntrCtrl] = 0x00010000;   // VIDEO_DONE latched: status, not configuration
    for (const auto &[o, v] : kPhy0) {
      uint32_t w = v;
      if (l && o == 0x014) w = 0x34;
      if (l && o == 0x03c) w = 0;
      if (l && o == 0x140) w = 0x19;
      m.reg[kDsiPhy[l] + o] = w;
      if (o != kPhyStatus && o != 0x148 && o != 0x14c && o != kPhyRefgen && o != kPhyPllCntrl && o != kPhyDigReset) b.words[kDsiPhy[l] + o] = w;
    }
    for (unsigned n = 0; n < 5; ++n)
      for (unsigned k = 0; k < 7; ++k) b.set(m, kDsiPhy[l] + kDsiPhyLanes + kDsiPhyLaneStride * n + 4 * k, kLane[n][k]);
    for (const auto &[o, v] : kPll0)   // the slave's PLL was never started: other rate words, its bias the same
      m.reg[kDsiPll[l] + o] = !l || o == kPllSystemMuxes ? v : o == kPllStatusOne ? 0x22 : v ^ 0x5;
  }
  for (uint32_t o : kPllOrder) b.words[kDsiPll[0] + o] = kPll0.at(o);
  b.words[kDsiPll[0] + kPllSystemMuxes] = kPllBiasOn;
  b.words[kDsiPll[1] + kPllSystemMuxes] = kPllBiasOn;
  b.words[kDsiPhy[0] + kPhyPllCntrl] = 1;
  return b;
}

// What a link rebuild gives the slave instead of the boot chain's words: dsi_pll_v7_2_program_slave's, from the master's.
static void slaveAsLinux(Boot &b)
{
  b.words[kDsiPll[1] + 0x154] = kPll0.at(0x154);
  b.words[kDsiPll[1] + 0x260] = kPll0.at(0x260);
  b.words[kDsiPhy[1] + kPhyClkCfg0] = (kPhy0.at(kPhyClkCfg0) & 0xf0u) | 1u;
  b.words[kDsiPhy[1] + kPhyClkCfg1] = (b.words[kDsiPhy[1] + kPhyClkCfg1] & ~3u) | (kPhy0.at(kPhyClkCfg1) & 3u);
}

static unsigned differences(const Model &m, const Boot &b, bool print)
{
  unsigned n = 0;
  for (const auto &[pa, v] : b.words)
    if (m.get(pa) != v && !(pa == kDispCc + kCcMdssGdsc && (m.get(pa) & 0x7fffffffu) == (v & 0x7fffffffu) && m.gdscOn())) {
      if (print && n < 8) std::fprintf(stderr, "  %#llx: %#x, the boot's %#x\n", (unsigned long long)pa, m.get(pa), v);
      ++n;
    }
  return n;
}

static std::vector<Bytes> expectedOn()
{
  std::vector<Bytes> v;
  const uint8_t *b = kPanelOn;
  for (unsigned c = 0; c < kPanelOnCount; ++c, b += 1 + b[0]) v.push_back(Bytes(b + 1, b + 1 + b[0]));
  v.push_back({panel::kDcsSleepOut});
  v.push_back({panel::kDcsDisplayOn});
  return v;
}

static void noViolations(const Model &m)
{
  CHECK(m.violations.empty());
  for (size_t i = 0; i < m.violations.size() && i < 6; ++i) std::fprintf(stderr, "  %s\n", m.violations[i].c_str());
}

// ------------------------------------------------------------------------------------------------------- the tests
static void packets()
{
  panel::Packet p;
  const uint8_t one[] = {0x28}, two[] = {0xff, 0x20}, ten[] = {0x3b, 0, 0x16, 0, 0xe6, 0x08, 0x08, 0x00, 0x00, 0x00};
  CHECK(panel::dcsWrite(one, 1, &p) && p.count == 2 && p.bytes == 4 && p.words[0] == panel::dcsShort(0x28).words[0]);
  CHECK(panel::dcsWrite(two, 2, &p) && p.count == 2 && p.bytes == 4 && p.words[0] == 0x801520ffu && p.words[1] == 0);
  CHECK(panel::dcsWrite(ten, 10, &p) && p.count == 4 && p.bytes == 16 && p.words[0] == 0xc039000au);
  CHECK(p.words[1] == 0x0016003bu && p.words[2] == 0x000808e6u && p.words[3] == 0xffff0000u);
  uint8_t seventeen[17];
  for (unsigned i = 0; i < 17; ++i) seventeen[i] = uint8_t(0x91 + i);
  CHECK(panel::dcsWrite(seventeen, 17, &p) && p.count == 6 && p.bytes == 24 && p.words[5] == 0xffffffa1u);
  uint8_t big[29] = {};
  CHECK(!panel::dcsWrite(big, 29, &p) && !panel::dcsWrite(big, 0, &p));
  // The light sleep's guard is unchanged: only its four commands.
  Model m;
  CHECK(!panel::sendDcs(m, 0x51, panel::Options()).ok && m.reg.empty());
}

static void guard()
{
  CHECK(storeAllowed(pinIo(kPanelResetGpio)) && !storeAllowed(pinCfg(kPanelResetGpio)) && !storeAllowed(pinIo(15)));
  CHECK(storeAllowed(kGcc + kGccDispHfAxi) && !storeAllowed(kGcc + kGccDispAhb));
  CHECK(!storeAllowed(kSmmu) && !storeAllowed(kRegDma) && !storeAllowed(0x0aea0000) && !storeAllowed(kDispCc + 0x2000));
  CHECK(!storeAllowed(kDispCc + kCcNonGdscAhb) && storeAllowed(kDispCc + kCcMdssGdsc) && !storeAllowed(kMdss));
  CHECK(storeAllowed(kDsiPll[1] + kPllSystemMuxes) && storeAllowed(kDsiPhy[1] + kDsiPhyLanes + 4 * kDsiPhyLaneStride + 0x18));
}

static void cycle(unsigned depth, uint32_t ahbCfg = kAhbOnXo)
{
  Model m;
  Boot b = boot(m, ahbCfg);
  if (depth >= kLink) slaveAsLinux(b);
  const bool pll1 = ahbCfg != kAhbOnXo;
  Snapshot s;
  const char *why = "";
  CHECK(capture(m, depth, s, &why) && s.valid);
  if (depth >= kMdssDepth) CHECK(s.ccUse == (pll1 ? 3u : 1u) && s.ccRefused < 0);
  const Report off = powerOff(m, s);
  CHECK(off.ok && off.reached == depth && !off.refused);
  CHECK(!m.vddioOn);
  for (unsigned g : kPins) CHECK(!(m.get(pinIo(g)) & kPinOut));
  if (depth >= kLink) CHECK(!(m.get(kDsiPll[0] + kPllStatusOne) & 1u) && m.get(kDsiPhy[0] + kPhyCtrl0) == 0 && !m.branchOn(kCcByte[0]));
  if (depth >= kMdssDepth) {
    CHECK(!m.gdscOn() && m.get(kDispCc + kCcPll[0] + kPllOpmode) == 0 && !(m.get(kDispCc + kCcPll[1] + kPllMode) & kPllOutctrl));
    CHECK(!(m.get(kGcc + kGccDispHfAxi) & kCbcrEnable));
    m.mmcx = false;
    m.collapseMmcx();
    m.mmcx = true;   // the caller's completed ACTIVE vote
  }
  for (unsigned l = 0; l < 2; ++l) CHECK(m.dcs[l] == std::vector<Bytes>({{panel::kDcsDisplayOff}, {panel::kDcsSleepIn}}));
  for (auto &d : m.dcs) d.clear();
  const size_t first = m.events.size();
  const Report on = powerOn(m, s, depth);
  CHECK(on.ok && !on.refused && on.dcsSent == kPanelOnCount + 2 && !on.dcsFailed);
  interruptsOn(m, s);
  for (unsigned l = 0; l < 2; ++l) CHECK(m.dcs[l] == expectedOn());
  CHECK(m.vddioOn && m.get(kDsi[0] + kDsiCtrl) == kCtrlVideo && m.get(kDsi[1] + kDsiCtrl) == kCtrlVideo);
  CHECK(differences(m, b, true) == 0);
  CHECK(!(m.get(kDsi[0] + kDsiIntrCtrl) & kDsiIntrMasks) && !(m.get(kDsi[1] + kDsiIntrCtrl) & kDsiIntrMasks));
  // csot_xn242_power_on and _reset: vddio, 2 ms, VSP, 8 ms, VSN, 10 ms, reset high 10 ms, low 5 ms, high 10 ms, then commands.
  const std::vector<Model::Event> up(m.events.begin() + long(first), m.events.end());
  CHECK(up.size() == 6 && up[0].what == -1 && up[1].what == int(kPanelVspGpio) && up[2].what == int(kPanelVsnGpio));
  if (up.size() == 6) {
    CHECK(up[1].us - up[0].us >= 2000 && up[2].us - up[1].us >= 8000 && up[3].us - up[2].us >= 10000);
    CHECK(up[3].what == int(kPanelResetGpio) && up[3].on && !up[4].on && up[5].on && up[4].us - up[3].us >= 10000 &&
          up[5].us - up[4].us >= 5000);
  }
  // The rebuilt hosts: the power-on's TEST_PATTERN_GEN_CTRL and the boot chain's words it changed reported, every configuration
  // word back as the boot chain left it (the command engine's as the tablet's boot chain sets them), DMA_CMD_OFFSET left alone.
  if (depth >= kLink) {
    CHECK(on.dsiChecked && on.tpgFound[0] == (depth >= kMdssDepth ? kTpgPowerOn : 0u) && on.tpgFound[1] == on.tpgFound[0]);
    const unsigned reset = depth >= kMdssDepth ? 3u : 0u;
    CHECK(on.resetDiffer[0] == reset && on.resetDiffer[1] == reset && on.resets == 2 * reset);
    if (reset) CHECK(on.reset[0].off == 0x040 && on.reset[0].was == 0x06100006u && on.reset[0].now == 0x06100008u);
    CHECK(on.dsiDiffer[0] == 0 && on.dsiDiffer[1] == 0 && on.diffs == 0);
    for (unsigned l = 0; l < 2; ++l) {
      CHECK(m.get(kDsi[l] + 0x040) == 0x06100008u && (m.get(kDsi[l] + 0x040) & 0xfu) == 8u);   // CMD_CFG0 DST_FORMAT RGB888
      CHECK(m.get(kDsi[l] + 0x044) == 0x00013c2cu);   // CMD_CFG1: 0x2c, 0x3c, INSERT_DCS_COMMAND
      CHECK(m.get(kDsi[l] + 0x1b8) == 0x00110006u);   // CMD_MODE_MDP_CTRL2: BURST_MODE, DATABUS_WIDEN
      CHECK(!std::count(m.stored.begin(), m.stored.end(), kDsi[l] + kDmaCmdOffset));
    }
  } else {
    CHECK(!on.dsiChecked);
  }
  if (depth >= kMdssDepth) {
    CHECK(m.pllRuns(0) && m.pllRuns(1) == pll1);
    // An unused PLL is neither stopped nor rebuilt.
    if (!pll1) CHECK(m.storesIn(kDispCc + kCcPll[1], kDispCc + kCcPll[1] + 0x40) == 0);
    CHECK(m.get(kMdp + kCtlBase + kCtlFlush) == 0xa04603c7u);
    CHECK(m.get(kMdp + kCtlBase + kCtlIntfFlush) == slices::kIntfFlushDsi && m.get(kMdp + kCtlBase + kCtlDscFlush) == 3);
  }
  noViolations(m);
}

// True Tone's matrix on through a sleep: every pipe's UCSC comes back as the driver wrote it, also if only its control word reads back.
static void ucscKept()
{
  Model m;
  Boot b = boot(m);
  slaveAsLinux(b);
  m.ucscWriteOnly = true;
  pcc::Matrix warm = pcc::identity();
  warm.m[0][1] = pcc::kOne / 8;
  warm.m[2][2] = pcc::kOne / 2;
  const ucsc::Words words = ucsc::words(warm);
  for (uint64_t block : ucsc::kBlocks)
    for (unsigned k = 0; k < kUcscWords; ++k) b.set(m, block + 4 * k, words.w[k]);
  Snapshot s;
  const char *why = "";
  CHECK(capture(m, kMdssDepth, s, &why));
  s.setUcsc(words);
  CHECK(powerOff(m, s).ok);
  m.collapseMmcx();
  CHECK(powerOn(m, s, kMdssDepth).ok && differences(m, b, true) == 0);
  noViolations(m);
}

// dsi_pll_vco_prepare with a bonded slave: both biases, then dsi_pll_v7_2_program_slave (the slave's OUTDIV_RATE from the master's,
// CLK_CFG0 the master's pixel divider with bit divider 1, CLK_CFG1's DSICLK_SEL from the master's, PERF_OPTIMIZE as the master's),
// then the master PLL started. The slave's own words, kept or lost with the GDSC, are not what it gets back.
static void slavePll()
{
  for (unsigned depth : {kLink, kMdssDepth}) {
    Model m;
    boot(m);
    m.reg[kDsiPll[0] + 0x154] = 0x01;
    m.reg[kDsiPhy[1] + kPhyClkCfg0] = 0x52;
    m.reg[kDsiPll[1] + 0x260] = 0x24;
    Snapshot s;
    const char *why = "";
    CHECK(capture(m, depth, s, &why));
    CHECK(powerOff(m, s).ok);
    if (depth >= kMdssDepth) m.collapseMmcx();
    CHECK(powerOn(m, s, depth).ok);
    const uint32_t want[4] = {0x01, 0x31, 0x01, 0x22};
    for (unsigned k = 0; k < 4; ++k) CHECK(m.slaveAtStart[k] == want[k]);
    CHECK(m.get(kDsiPll[1] + 0x154) == 0x01 && m.get(kDsiPhy[1] + kPhyClkCfg0) == 0x31 && m.get(kDsiPhy[1] + kPhyClkCfg1) == 0x35 &&
          m.get(kDsiPll[1] + 0x260) == 0x22);
    noViolations(m);
  }
}

// A DSI PLL that does not lock: the rebuild stops there, with no access to the hosts behind their never-started clocks.
static void pllFails()
{
  Model m;
  boot(m);
  Snapshot s;
  const char *why = "";
  CHECK(capture(m, kMdssDepth, s, &why));
  CHECK(powerOff(m, s).ok);
  m.collapseMmcx();
  m.failDsiPll = true;
  const Report on = powerOn(m, s, kMdssDepth);
  CHECK(!on.ok && std::string(on.failed) == "the DSI PLL did not lock" && std::string(on.step) == "PLL on");
  CHECK(m.dcs[0].size() == 2 && !(m.get(kDsiPhy[0] + kPhyPllCntrl) & 1u));
  noViolations(m);
}

// A power-off step that fails (VBIF never acknowledges) releases the halt and stays at kLink; the undo rebuilds only the link and
// panel without touching MDP or VBIF on the uncollapsed MDSS GDSC, giving the boot's state back.
static void offFailsUndo()
{
  Model m;
  Boot b = boot(m);
  b.set(m, kMdp + kTopIntrEn, 0x100);
  slaveAsLinux(b);
  Snapshot s;
  const char *why = "";
  CHECK(capture(m, kMdssDepth, s, &why));
  m.failVbif = true;
  const Report off = powerOff(m, s);
  CHECK(!off.ok && off.reached == kLink && std::string(off.failed) == "VBIF's AXI port did not halt" && m.gdscOn());
  CHECK(!(m.get(kVbif + kVbifAxiHalt0) & 1u) && m.get(kVbif + kVbifClkOn) == 0);
  m.failVbif = false;
  m.stored.clear();
  const Report undo = powerOn(m, s, off.reached);
  CHECK(undo.ok && m.storesIn(kMdp, kMdp + kMdpBytes) == 0 && m.storesIn(kVbif, kVbif + 0x1000) == 0 && differences(m, b, true) == 0);
  noViolations(m);
}

// Display-off that does not go out: no supply changed; the undo resumes the hosts and the panel.
static void dcsFailsUndo()
{
  Model m;
  const Boot b = boot(m);
  Snapshot s;
  const char *why = "";
  CHECK(capture(m, kMdssDepth, s, &why));
  m.failDcs = true;
  const Report off = powerOff(m, s);
  CHECK(!off.ok && off.reached == kHosts && off.dcsFailed == 1 && off.lastDcs == panel::kDcsDisplayOff && m.vddioOn);
  for (unsigned g : kPins) CHECK(m.get(pinIo(g)) & kPinOut);
  m.failDcs = false;
  const Report undo = powerOn(m, s, off.reached);
  CHECK(undo.ok && m.dcs[0] == std::vector<Bytes>({{panel::kDcsSleepOut}, {panel::kDcsDisplayOn}}));
  CHECK(differences(m, b, true) == 0);
  noViolations(m);
}

static void refusals()
{
  const char *why = "";
  Snapshot s;
  {
    Model m;
    boot(m);
    m.reg[pinCfg(kPanelVsnGpio)] = 1u << 2;   // a function other than GPIO
    CHECK(!capture(m, kPanel, s, &why) && !s.valid);
  }
  {
    Model m;
    boot(m);
    m.reg[kDsiPll[0] + kPllStatusOne] = 0x50;
    CHECK(!capture(m, kLink, s, &why) && std::string(why) == "the DSI PLL is not locked");
    CHECK(capture(m, kPanel, s, &why));   // the panel alone does not need it
  }
  {
    Model m;
    boot(m);
    m.reg[kDispCc + kCcByte[1]] = kCbcrOff;
    CHECK(!capture(m, kPanel, s, &why) && std::string(why) == "a DSI link clock is off");
    noViolations(m);
  }
  // The DISPCC PLL gate: only the PLLs the MDP and AHB sources select, and their words kept for the log.
  {
    Model m;   // the tablet's sleep entries: PLL1 off, the AHB source on XO
    boot(m);
    CHECK(capture(m, kMdssDepth, s, &why) && s.ccUse == 1u && !m.pllRuns(1) && s.ccMode[1] == kPllPcalNotDone);
  }
  {
    Model m;
    boot(m);
    m.reg[kDispCc + kCcPll[0] + kPllOpmode] = 0;
    CHECK(!capture(m, kMdssDepth, s, &why) && std::string(why) == "a DISPCC PLL in use is not running and locked");
    CHECK(s.ccRefused == 0 && s.ccRead && s.ccOpmode[0] == 0 && s.ccMode[0] == (kPllLockDet | kPllResetN | 2u | kPllOutctrl));
    CHECK(capture(m, kLink, s, &why));   // the link alone does not need it
  }
  {
    Model m;
    boot(m, kAhbOnPll1);
    m.reg[kDispCc + kCcPll[1] + kPllUserCtl] |= kPllVote;
    CHECK(!capture(m, kMdssDepth, s, &why) && std::string(why) == "a DISPCC PLL in use is in FSM voting mode" && s.ccRefused == 1);
  }
  {
    Model m;
    boot(m);
    m.reg[kDispCc + kRcgCmd[kRcgMdp] + 4] = 0x00100205;   // source 2: not a parent of the MDP source
    CHECK(!capture(m, kMdssDepth, s, &why) && std::string(why) == "the MDP or AHB source selects no parent dispcc-sm8750 gives it");
    noViolations(m);
  }
  {
    Model m;
    boot(m);
    Snapshot none;
    CHECK(!powerOff(m, none).ok && !powerOn(m, none, kPanel).ok && m.events.empty());
  }
}

int main()
{
  packets();
  guard();
  for (unsigned depth : {kPanel, kLink, kMdssDepth}) cycle(depth);
  cycle(kMdssDepth, kAhbOnPll1);
  ucscKept();
  slavePll();
  pllFails();
  offFailsUndo();
  dcsFailsUndo();
  refusals();
  std::printf("cold-path: %u checks, %u failures\n", gChecks, gFailures);
  return gFailures ? 1 : 0;
}
