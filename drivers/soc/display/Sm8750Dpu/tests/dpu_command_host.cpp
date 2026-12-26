// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of a command-mode panel (DpuCommand.h, DpuCommandPanel.h, and DpuFlip.h and DpuPcc.h on one) against a model of the path:
//   - the DPU: CTL_FLUSH pending until a frame begins; a frame begins at the panel's tearing-effect pulse (TE) when autorefresh is on or a
//     CTL_START waits, and is on the link for kSendUs; the read pointer, frame-start and frame-done interrupts at those moments;
//   - DSI0: command DMA from the FIFO, its packets taken apart, the reply to a DCS read;
//   - the panel: its memory (the picture of the last whole frame), refresh rate, brightness, display off and sleep. No TE while asleep.
// It counts what must never happen: a START beside a frame on the link, another START or autorefresh; a DCS transfer beside a frame or
// where one may begin; a frame while the display is off; any store to the second link. The board is ../../tests/command-panel.
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <functional>
#include <string>
#include "flip_model.h"
#include "DpuCommandPanel.h"
#include "DpuPcc.h"

namespace cmd = sm8750dpu::command;
using namespace sm8750dpu::slices;
static int failures;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

constexpr uint64_t kSendUs = 6850;   // a whole frame: 6.8 to 6.9 ms on a PJZ110 (EriDeLee/hackios-oneplus-13 at 35e6b20ac7a6)
constexpr uint64_t kCtl0 = kMdp + kCtlBase, kCtl0Flush = kCtl0 + sm8750dpu::kCtlFlush, kCtl0Start = kCtl0 + kCtlStart;

struct Dcs {
  uint64_t at;
  bool lowPower;
  std::vector<uint8_t> bytes;
};

struct Phone {
  std::map<uint64_t, uint32_t> regs, active;
  SmmuModel &smmu;
  uint64_t now = 0, nextTe = 5000, sendEnd = 0, dmaEnd = 0, replyAt = 0, resetEnd = 0;
  uint32_t flush = 0, top = 0, top2 = 0, tear = 0, frames = 0;
  bool startWaits = false, sending = false, started = false, dma = false;   // started: the frame on the link is a START's
  std::vector<uint32_t> fifo;
  std::function<void()> interrupt;
  bool inHandler = false;
  // the panel
  unsigned hz = 60, level = 0, page = 0;
  bool off = false, asleep = false;
  uint64_t offAt = 0, wokeAt = 0, wholeAt = 0;
  uint64_t onLink[2] = {}, memory[2] = {};   // the first pixel of each pipe's half, as physical addresses
  uint8_t identity[4] = {0x9c, 0x5e, 0x76, 0x01};
  std::vector<Dcs> dcs;
  std::vector<std::vector<uint32_t>> packets;
  // what happened, and what must not
  unsigned starts = 0, sent = 0, badStarts = 0, overlaps = 0, darkFrames = 0, foreign = 0, badTiming = 0;
  // what goes wrong
  unsigned loseDone = 0, ignoreStarts = 0, dropDma = 0;
  bool hang = false;

  explicit Phone(SmmuModel &s) : smmu(s)
  {
    auto set = [&](uint64_t pa, uint32_t v) { regs[pa] = v; };
    set(kGcc + kGccDispAhb, 1);
    set(kDispCc + kCcMdssGdsc, 0x80000000);
    for (uint32_t cc : {kCcAhb, kCcMdp, kCcByte0, kCcPclk0}) set(kDispCc + cc, 1);
    set(kCtl0 + kCtlTop, 0xf0020000);
    set(kCtl0 + kCtlIntfActive, 2);
    set(kCtl0 + kCtlLayerActive, 3);
    set(kCtl0 + kCtlDscActive, 1);
    set(kCtl0 + kCtlPipeActive, 3u << 16);
    set(kCtl0 + kCtlFetchActive, 3u << 16);
    for (unsigned l = 0; l < kLmCount; ++l)
      for (unsigned st = 0; st < kLmStages; ++st) set(kMdp + kLmBase + kLmStride * l + lmStage(st) + kLmFgSrcSel, 0xc0c0);
    for (unsigned v = 0; v < 2; ++v) {
      const uint64_t b = kMdp + kPipes[v].base, lm = kMdp + kLmBase + kLmStride * v;
      set(b + 0xa00, scale::kQseed4Version);
      set(b + kSrcSize, kPanelHeight << 16 | 720);
      set(b + kOutSize, kPanelHeight << 16 | 720);
      set(b + kSrcXy, v * 720);
      set(b + kSrc0Addr, uint32_t(kSplash));
      set(b + kYStride0, kSplashStride);
      set(b + kSrcFormat, 0x000237ff);
      set(b + kUnpack, 0x03020001);
      set(lm + lmStage(0) + kLmFgSrcSel, 0xc040u | v);
      set(lm + kLmOutSize, kPanelHeight << 16 | 720);
      set(lm + kLmOpMode, v ? 0x80000000u : 0u);
      latch(v);
    }
    set(cmd::kTearCheckEn, 1);
    set(cmd::kTearVsync, 0x180064);      // the hand-over at 60 Hz, there too
    set(cmd::kTearAutorefresh, 0x80000001);
    set(dsiReg(0, kDsiCtrl), 0x175);     // on, command mode, four lanes
    set(dsiReg(0, kDsiTrigCtrl), 4);
  }

  uint32_t reg(uint64_t pa) const
  {
    auto it = regs.find(pa);
    return it == regs.end() ? 0 : it->second;
  }
  bool autorefresh() const { return reg(cmd::kTearAutorefresh) & cmd::kAutorefreshOn; }
  bool teConnected() const { return reg(cmd::kTearVsync) & cmd::kTeConnected; }
  bool shows(uint64_t picture, uint32_t stride = kSplashStride) const
  {
    (void)stride;
    return memory[0] == picture && memory[1] == picture + 720 * 4;
  }
  void latch(unsigned pipe)
  {
    const uint64_t b = kMdp + kPipes[pipe].base;
    for (uint32_t r : {kSrc0Addr, kYStride0, kSrcXy, kSrcFormat}) active[b + r] = reg(b + r);
  }

  uint32_t rd(uint64_t pa)
  {
    if (pa == kCtl0Flush) return flush;
    if (pa == kCtl0 + kCtlSwReset) return now < resetEnd;
    if (pa == kMdp + kTopIntrStatus) return top;
    if (pa == kMdp + kTopIntr2Status) return top2;
    if (pa == cmd::kTearIntrStatus) return tear;
    if (pa == kMdss + kMdssIntrStatus)
      return (top & reg(kMdp + kTopIntrEn)) || (top2 & reg(kMdp + kTopIntr2En)) || (tear & reg(cmd::kTearIntrEn)) ? 1 : 0;
    if (pa == cmd::kTearPointer) return frames << 16;
    if (pa == cmd::kTearSentLine) return sending ? uint32_t(1 + (kPanelHeight - 2) * (kSendUs - std::min(kSendUs, sendEnd - now)) / kSendUs) : 0;
    if (pa == dsiReg(0, kDsiStatus0)) return (dma ? 2u : 0) | (sending ? 4u : 0);
    if (pa == dsiReg(0, kDsiReadData) && now < replyAt) return 0;
    return reg(pa);
  }
  void wr(uint64_t pa, uint32_t v)
  {
    foreign += (pa >= kDsi[1] && pa < kDsi[1] + 0x1000) || (pa >= intfReg(2, 0) && pa < intfReg(3, 0));
    if (pa == kCtl0Flush) {
      flush |= v;
    } else if (pa == kCtl0Start) {
      ++starts;
      badStarts += sending || startWaits || autorefresh();
      if (ignoreStarts) --ignoreStarts;
      else startWaits = true;
    } else if (pa == kCtl0 + kCtlSwReset) {
      sending = startWaits = hang = false;
      flush = 0;
      resetEnd = now + 30;
    } else if (pa == kMdp + kTopIntrClear) {
      top &= ~v;
    } else if (pa == kMdp + kTopIntr2Clear) {
      top2 &= ~v;
    } else if (pa == cmd::kTearIntrClear) {
      tear &= ~v;
    } else if (pa == dsiReg(0, kDsiIntrCtrl)) {
      regs[pa] = (reg(pa) & ~(v & 1u) & 1u) | (v & ~1u);
    } else if (pa == dsiReg(0, kDsiTpgFifo)) {
      fifo.push_back(v);
    } else if (pa == dsiReg(0, kDsiTrigDma)) {
      const bool lowPower = reg(dsiReg(0, kDsiCmdDmaCtrl)) & panel::kDmaLowPower;
      overlaps += sending || startWaits || (autorefresh() && teConnected());
      if (dropDma) {
        --dropDma;
        return;
      }
      dma = true;
      dmaEnd = now + (lowPower ? 60 : 5);
    } else if (pa == cmd::kTearAutorefresh) {
      badStarts += (v & cmd::kAutorefreshOn) && (startWaits || (sending && started));
      regs[pa] = v;
    } else {
      regs[pa] = v;
    }
    raise();
  }
  void raise()
  {
    if (!interrupt || inHandler || !rd(kMdss + kMdssIntrStatus)) return;
    inHandler = true;
    interrupt();
    inHandler = false;
  }
  void begin()
  {
    overlaps += dma;
    darkFrames += off;
    started = startWaits;
    startWaits = false;
    sending = true;
    sendEnd = now + kSendUs;
    for (unsigned i = 0; i < 2; ++i)
      if ((flush >> kPipes[i].flushBit) & 1u) latch(i);
    if (flush & kFlushDspp)
      for (unsigned d = 0; d < 2; ++d) active[pccReg(d, 0)] = reg(pccReg(d, 0));
    flush = 0;
    top2 |= 1u << 9;
    for (unsigned i = 0; i < 2; ++i) {
      const uint64_t b = kMdp + kPipes[i].base;
      const uint32_t at = active[b + kSrc0Addr] + (active[b + kSrcXy] & 0xffffu) * 4;
      if (!smmu.translate(at, &onLink[i])) onLink[i] = 0;
    }
  }
  void end()
  {
    sending = false;
    ++sent;
    memory[0] = onLink[0];
    memory[1] = onLink[1];
    wholeAt = now;
    if (loseDone) --loseDone;
    else top |= 1u << 8;
  }
  void pulse()
  {
    nextTe += 1000000 / hz;
    if (asleep || !teConnected()) return;
    ++frames;
    if (reg(cmd::kTearIrqLine) == kPanelHeight + 1) tear |= cmd::kReadPointer;
    if (!sending && (autorefresh() || startWaits)) begin();
  }
  void take()
  {
    dma = false;
    regs[dsiReg(0, kDsiIntrCtrl)] |= 1;
    const uint32_t length = reg(dsiReg(0, kDsiDmaLength));
    const bool lowPower = reg(dsiReg(0, kDsiCmdDmaCtrl)) & panel::kDmaLowPower;
    CHECK(fifo.size() * 4 >= length && fifo.size() * 4 - length < 8 && fifo.size() % 2 == 0);
    packets.emplace_back(fifo.begin(), fifo.begin() + length / 4);
    for (size_t w = 0; w < length / 4;) {
      const uint32_t header = fifo[w++], type = header >> 16 & 0x3f;
      CHECK(bool(header >> 31) == (w + ((header >> 30 & 1) ? ((header & 0xffff) + 3) / 4 : 0) == length / 4));   // the last alone says so
      std::vector<uint8_t> bytes;
      if (header >> 30 & 1) {
        const unsigned n = header & 0xffff;
        for (unsigned i = 0; i < n; ++i) bytes.push_back(uint8_t(fifo[w + i / 4] >> 8 * (i % 4)));
        w += (n + 3) / 4;
      } else {
        bytes.push_back(uint8_t(header));
        if (type == 0x15) bytes.push_back(uint8_t(header >> 8));
      }
      if (type == 0x06) reply(bytes[0], header >> 29 & 1);
      else if (type != 0x37) command({now, lowPower, bytes});
    }
    fifo.clear();
  }
  void reply(uint8_t reg, bool turnaround)
  {
    if (!turnaround) return;
    for (unsigned i = 0; i < 4; ++i)
      if (reg == kPanelIdentity[i].reg) regs[dsiReg(0, kDsiReadData)] = 0x21000000u | uint32_t(identity[i]) << 16;
    replyAt = now + 150;
  }
  void command(const Dcs &c)
  {
    dcs.push_back(c);
    const auto &b = c.bytes;
    switch (b[0]) {
      case 0x28:
        off = true;
        offAt = now;
        break;
      case 0x10:
        badTiming += !off || now - offAt < 20000;
        asleep = true;
        break;
      case 0x11:
        off = asleep = false;   // frames are for the panel's memory from here on
        wokeAt = now;
        break;
      case 0x29: badTiming += now - wokeAt < 120000 || wholeAt < wokeAt; break;
      case 0x51: level = unsigned(b[1]) << 8 | b[2]; break;
      case 0xff: page = b[3]; break;
      case 0xf2:
        if (page == 0x2d) hz = b[1] ? 60 : 120;
        break;
    }
  }
  void advance(uint64_t us)
  {
    const uint64_t target = now + us;
    for (;;) {
      uint64_t next = std::min(target, nextTe);
      if (sending && !hang) next = std::min(next, sendEnd);
      if (dma) next = std::min(next, dmaEnd);
      now = std::max(now, next);
      const bool ended = sending && !hang && now >= sendEnd, taken = dma && now >= dmaEnd, te = now >= nextTe;
      if (ended) end();
      if (taken) take();
      if (te) pulse();
      if (ended || taken || te) raise();
      else if (now >= target) return;
    }
  }
  unsigned commands(uint8_t code) const
  {
    return unsigned(std::count_if(dcs.begin(), dcs.end(), [&](const Dcs &d) { return d.bytes[0] == code; }));
  }
  bool clean() const { return !badStarts && !overlaps && !darkFrames && !foreign && !badTiming; }
};

struct HostHw {
  Phone &phone;
  Ram &ram;
  Flipper<HostHw> *flipper = nullptr;
  bool attached = false, irq = true, deliver = true;
  unsigned misses = 0, kicks = 0;
  uint32_t gen = 0, armed = 0, sticky = 0;
  uint64_t vsyncSeq = 0;
  std::vector<std::string> notes{};
  FakeSurface testBuf{0x900000000ull, uint64_t(kPanelHeight) * kSplashStride};

  uint32_t rd(uint64_t pa) { return phone.rd(pa); }
  void wr(uint64_t pa, uint32_t v) { phone.wr(pa, v); }
  void barrier() {}
  uint32_t smmuRd(uint32_t off) { return phone.smmu.rd(off); }
  void smmuWr(uint32_t off, uint32_t v) { phone.smmu.wr(off, v); }
  uint64_t lastVsyncAbs() const { return vsyncSeq; }
  uint64_t lastVsyncSeq() const { return vsyncSeq; }
  template <class Fn>
  void withIntrLock(Fn &&fn) { fn(); }
  template <class Fn>
  void withTlbLock(Fn &&fn) { fn(); }
  uint64_t nowUs() { return phone.now; }
  void delayUs(uint32_t us) { phone.advance(us); }
  void sleepMs(uint32_t ms) { phone.advance(uint64_t(ms) * 1000); }
  void handler()   // DpuFlip.cpp's KernelHw::handler
  {
    if (!attached || !deliver) return;
    const uint32_t bits = serviceIrq([&](uint64_t pa) { return phone.rd(pa); }, [&](uint64_t pa, uint32_t v) { phone.wr(pa, v); });
    if (!bits) return;
    sticky |= bits;
    if (bits & flipper->link.doneIrq()) flipper->link.finished();
    else if (flipper->link.overdue()) ++kicks;
    if (bits & kVsyncIntf1) {
      ++vsyncSeq;
      if (flipper->vblank.onVsyncIrq()) flipper->irqEnable(flipper->intrEn &= ~kVsyncIntf1);
    }
    ++gen;
  }
  void attachIrq() { attached = irq; }
  bool irqLive() const { return attached; }
  void irqMiss() { ++misses; }
  void irqDelivered() {}
  uint64_t irqCount() const { return gen; }
  uint32_t takeIrqBits() { return std::exchange(sticky, 0u); }
  void vsyncArm() { armed = gen; }
  bool waitVsync(uint32_t us)
  {
    if (!irqLive()) {
      phone.advance(1000);
      return false;
    }
    for (const uint64_t target = phone.now + us; phone.now < target && gen == armed;) phone.advance(20);
    const bool woke = gen != armed;
    armed = gen;
    return woke;
  }
  void clean(const void *p, size_t n) { ram.clean(p, n); }
  bool allocTables(uint64_t **cpu, uint64_t *pa)
  {
    ram.alloc(size_t(sm::kTablePages) * 512);
    *cpu = ram.cpu.data();
    *pa = ram.pa;
    return true;
  }
  bool allocGuard(uint64_t *pa)
  {
    *pa = 0x8c2000000ull;
    return true;
  }
  uint64_t surfaceLength(const Sm8750DpuFlipRequest &r) { return static_cast<FakeSurface *>(r.surface)->length; }
  bool list(FakeSurface *s, uint64_t *pages, unsigned *count, void **cookie)
  {
    std::copy(s->pages.begin(), s->pages.end(), pages);
    *count = unsigned(s->pages.size());
    *cookie = s;
    return true;
  }
  bool surfaceMap(const Sm8750DpuFlipRequest &r, uint64_t *pages, unsigned, unsigned *count, void **cookie, const char **)
  {
    return list(static_cast<FakeSurface *>(r.surface), pages, count, cookie);
  }
  uint32_t surfaceCacheMode(void *) { return 0; }
  CleanPages surfaceAttributes(const uint64_t *, unsigned) { return {}; }
  bool surfaceCleanPhysical(const uint64_t *, uint64_t, uint64_t) { return true; }
  void surfaceRelease(void *) {}
  bool testBuffer(uint64_t *pages, unsigned, unsigned *count, void **cookie) { return list(&testBuf, pages, count, cookie); }
  void note(const char *fmt, ...) __attribute__((format(printf, 2, 3)))
  {
    char line[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    notes.push_back(line);
  }
  size_t said(const char *what) const
  {
    return size_t(std::count_if(notes.begin(), notes.end(), [&](const std::string &n) { return n.find(what) != std::string::npos; }));
  }
};

struct Rig {
  Ram ram;
  SmmuModel smmu;
  Phone phone{smmu};
  HostHw hw{phone, ram};
  flip::Shared shared;
  Flipper<HostHw> f{hw, shared};
  std::vector<uint64_t> pageList = std::vector<uint64_t>(sm::kSurfaces.slotPages());
  FakeSurface a{0x8d0000000ull, uint64_t(kPanelHeight) * kSplashStride}, b{0x8e0000000ull, uint64_t(kPanelHeight) * kSplashStride};
  bool paused = false;

  // DpuFlipKernel.h's PanelLink
  struct Link {
    Rig &r;
    bool stop()
    {
      const bool free = r.f.link.ready() && r.f.link.stop(r.f.wholeFlush());
      CHECK(!free || (!r.phone.sending && !r.phone.startWaits && !r.phone.autorefresh()));
      return free;
    }
    void resume() { r.f.link.resume(); }
    void dark() { r.f.link.dark = true; }
    bool show()
    {
      const bool whole = r.f.link.show(r.f.wholeFlush());
      return stop() && whole;
    }
    void setTeCount(uint32_t clocks) { r.f.link.setTeCount(clocks); }
  } link{*this};
  // DpuSlices.cpp's KernelIo
  struct Io {
    Rig &r;
    unsigned refused = 0;
    uint32_t rd(uint64_t pa) { return r.phone.rd(pa); }
    bool wr(uint64_t pa, uint32_t v)
    {
      if (!storeAllowed(pa, v)) {
        ++refused;
        return false;
      }
      r.phone.wr(pa, v);
      return true;
    }
    void delayUs(uint32_t us) { r.phone.advance(us); }
    void sleepMs(uint32_t ms) { r.phone.advance(uint64_t(ms) * 1000); }
    uint64_t nowUs() { return r.phone.now; }
    uintptr_t irqOff() { return 0; }
    void irqRestore(uintptr_t) {}
    void beforeFlush() { r.f.beforeFlush(r.f.programmed); }
    void afterFlush() { r.f.afterFlush(); }
  } io{*this};
  panel::CommandPanel<Io, Link> panel{io, link};

  explicit Rig(unsigned level = 4, const std::function<void(Rig &)> &before = nullptr)
  {
    f.pages = pageList.data();
    smmu.ram = &ram;
    hw.flipper = &f;
    phone.interrupt = [this] { hw.handler(); };
    f.cfg.level = level;
    f.cfg.reflushes = 1;
    f.cfg.holdMs = 100;
    f.cfg.minuteMs = 1000;
    f.cfg.underrun = level < 4;
    if (before) before(*this);
    Survey s;
    survey(s, [&](uint64_t pa) { return phone.rd(pa); });
    const SmmuSurvey m = surveySmmu(2, [&](uint32_t off) { return smmu.rd(off); });
    CHECK(f.ladder(s, m, false));
  }
  uint32_t show(FakeSurface *s)
  {
    Sm8750DpuFlipRequest r{};
    r.size = sizeof r;
    r.version = kSm8750DpuFlipVersion;
    r.surface = s;
    r.memory = s ? &s->length : nullptr;
    r.rowBytes = kSplashStride;
    r.width = kPanelWidth;
    r.height = kPanelHeight;
    r.format = kFourccBgra;
    return f.request(r);
  }
  void ms(unsigned n) { phone.advance(n * 1000ull); }
  unsigned sentIn(unsigned n)
  {
    const unsigned before = phone.sent;
    ms(n);
    return phone.sent - before;
  }
};

// The boot loader's autorefresh goes on: what the CPU draws keeps going out, without one START.
static void testAutomatic()
{
  Rig r;
  CHECK(r.f.state == State::ready && r.f.link.ready() && !r.f.link.demand && r.f.scaleReady && r.f.cursorReady && r.f.rawLatch);
  CHECK(r.sentIn(1000) >= 59 && r.phone.autorefresh() && !r.phone.starts && r.phone.shows(kSplash) && r.phone.clean());
  CHECK(r.show(nullptr) == kSm8750DpuFlipShown && !r.phone.starts);
  // Handed over without it: turned on.
  Rig off(4, [](Rig &q) { q.phone.regs[cmd::kTearAutorefresh] = 0; });
  CHECK(off.phone.autorefresh() && off.sentIn(100) >= 5 && !off.phone.starts && off.phone.clean());
}

// A surface: autorefresh off, one START a picture, and nothing on the link without a new one.
static void testDemand()
{
  Rig r;
  CHECK(r.show(&r.a) == kSm8750DpuFlipShown && r.f.link.demand && r.phone.starts == 1 && !r.phone.autorefresh());
  r.ms(20);
  CHECK(r.phone.shows(r.a.pages[0]) && r.sentIn(1000) == 0);
  CHECK(r.show(&r.a) == kSm8750DpuFlipShown && r.phone.starts == 1);   // the same picture again
  const unsigned before = r.phone.sent;
  const uint64_t t0 = r.phone.now;
  bool all = true;
  for (unsigned i = 0; i < 120; ++i) all &= r.show(i % 2 ? &r.a : &r.b) == kSm8750DpuFlipShown;
  const uint64_t took = r.phone.now - t0;
  r.ms(20);
  CHECK(all && r.phone.sent - before == 120 && r.phone.starts == 121 && r.phone.shows(r.a.pages[0]));
  CHECK(took > 1900000 && took < 2050000);   // one a TE, 60 Hz here
  CHECK(r.f.st.latchTimeouts == 0 && r.f.link.st.lost == 0 && r.hw.misses == 0 && r.phone.clean());
  // The compositor lets go: the boot framebuffer, automatic again.
  CHECK(r.show(nullptr) == kSm8750DpuFlipShown && !r.f.link.demand && r.phone.autorefresh() && r.phone.starts == 121);
  r.ms(20);
  CHECK(r.phone.shows(kSplash) && r.sentIn(1000) >= 59 && r.phone.clean());
}

// The vsync interrupt goes off once nothing flips and no frame is on its way.
static void testIdleInterrupts()
{
  Rig r;
  r.show(&r.a);
  r.ms(500);
  const uint32_t quiet = r.hw.gen;
  r.ms(1000);
  CHECK(r.hw.gen == quiet && !r.f.vblank.enabled && !r.phone.reg(cmd::kTearIntrEn));
}

// A frame whose end never shows: one line, automatic, the picture stays and changes; the next display-on tries again.
static void testLostDone()
{
  for (const bool nextFlip : {true, false}) {
    Rig r;
    r.show(&r.a);
    r.ms(20);
    r.phone.loseDone = 1;
    CHECK(r.show(&r.b) == kSm8750DpuFlipShown);
    if (nextFlip) {
      CHECK(r.show(&r.a) == kSm8750DpuFlipShown);
    } else {   // nothing comes after it: the vsync interrupt sees it and the watch looks
      r.ms(120);
      CHECK(r.hw.kicks > 0 && r.f.link.demand);
      r.f.watch();
    }
    CHECK(!r.f.link.demand && r.phone.autorefresh() && r.f.link.st.lost == 1 && r.hw.said("was not over in") == 1);
    const unsigned starts = r.phone.starts;
    for (FakeSurface *s : {&r.a, &r.b, &r.a, &r.b}) {
      CHECK(r.show(s) == kSm8750DpuFlipShown);
      r.ms(20);
      CHECK(r.phone.shows(s->pages[0]));
    }
    CHECK(r.phone.starts == starts && r.f.link.st.lost == 1 && r.hw.said("was not over in") == 1 && r.phone.clean());
    r.panel.off();
    r.panel.on();
    CHECK(r.show(&r.a) == kSm8750DpuFlipShown && r.f.link.demand && r.phone.clean());
  }
}

// The frame ended and only its interrupt was lost: the status says so, and nothing changes.
static void testLostInterrupt()
{
  Rig r;
  r.show(&r.a);
  r.hw.deliver = false;
  r.ms(20);
  CHECK(r.show(&r.b) == kSm8750DpuFlipShown && r.f.link.demand && r.f.link.st.lost == 0 && r.hw.misses > 0);
  r.ms(20);
  CHECK(r.phone.shows(r.b.pages[0]) && r.phone.clean());
}

// The line never comes at all: everything polled.
static void testPolled()
{
  Rig r(4, [](Rig &q) { q.hw.irq = false; });
  for (unsigned i = 0; i < 20; ++i) CHECK(r.show(i % 2 ? &r.a : &r.b) == kSm8750DpuFlipShown);
  r.ms(20);
  CHECK(r.phone.shows(r.a.pages[0]) && r.f.link.demand && r.f.link.st.lost == 0 && r.phone.clean());
}

// A START that does nothing, and a frame that never ends: the CTL reset, the picture on its way automatically.
static void testStuckFrame()
{
  Rig r;
  r.show(&r.a);
  r.ms(20);
  r.phone.ignoreStarts = 1;
  CHECK(r.show(&r.b) == kSm8750DpuFlipShown && !r.f.link.demand && r.f.link.st.lost == 1);
  r.ms(20);
  CHECK(r.phone.shows(r.b.pages[0]) && r.phone.clean());

  Rig h;
  h.show(&h.a);
  h.ms(20);
  h.phone.hang = true;
  CHECK(h.show(&h.b) == kSm8750DpuFlipShown && h.show(&h.a) == kSm8750DpuFlipShown && !h.f.link.demand && h.f.link.st.lost == 1);
  h.ms(20);
  CHECK(h.phone.shows(h.a.pages[0]) && h.phone.clean());
}

// Autorefresh whose last frame does not end: it goes on, and is not turned off again for the next picture.
static void testAutomaticStays()
{
  Rig r;
  while (!r.phone.sending) r.phone.advance(100);
  r.phone.hang = true;
  Phone &p = r.phone;
  r.f.beforeFlush(Target{sm::kSurfaces.iova(0), kSplashStride, true});
  CHECK(!r.f.link.demand && p.autorefresh() && p.teConnected() && r.hw.said("on again") == 1);
  p.hang = false;
  CHECK(r.show(&r.a) == kSm8750DpuFlipShown && !r.f.link.demand && !p.starts);
  r.ms(40);
  CHECK(p.shows(r.a.pages[0]) && p.clean());
}

static std::vector<uint32_t> switchWords(uint32_t divider, uint32_t bank)   // the packet EriDeLee/hackios-oneplus-13 sends
{
  return {0x40390004, 0x00a55aff, 0x00150060, 0x40390004, 0x2da55aff, 0x40390003, 0xff000000 | divider << 8 | bank,
          0x001500f2 | divider << 8, 0x40390004, 0x02a55aff, 0x40390004, 0x008001b0, 0xc0390004, 0x00a55aff};
}
// Which panel, its refresh rate and brightness, over an automatic picture and between two flips.
static void testCommands()
{
  for (const bool flipping : {false, true}) {
    Rig r;
    if (flipping) r.show(&r.a);
    CHECK(!r.panel.identify() && r.panel.known && r.phone.dcs.empty());
    CHECK(r.phone.packets[0] == std::vector<uint32_t>{0x80370001} && r.phone.packets[1] == std::vector<uint32_t>{0xa006000a});
    CHECK(!r.panel.setMode(0) && r.phone.hz == 120 && r.phone.packets.back() == switchWords(0, 0x83));
    CHECK(r.phone.reg(cmd::kTearVsync) == 0x180032 && r.phone.autorefresh() == !flipping);
    CHECK(r.sentIn(1000) == (flipping ? 0u : 120u));
    CHECK(!r.panel.setMode(1) && r.phone.hz == 60 && r.phone.packets.back() == switchWords(1, 0x83));
    CHECK(r.phone.reg(cmd::kTearVsync) == 0x180064);
    for (unsigned i = 0; i < 40; ++i) {
      if (flipping) CHECK(r.show(i % 2 ? &r.a : &r.b) == kSm8750DpuFlipShown);
      CHECK(!r.panel.setBrightness(100 * i) && r.phone.level == 100 * i);
      r.phone.advance(i * 700);
    }
    CHECK(std::none_of(r.phone.dcs.begin(), r.phone.dcs.end(), [](const Dcs &d) { return d.lowPower; }));
    CHECK(r.f.link.demand == flipping && !r.f.link.st.lost && !r.io.refused && r.phone.clean());
  }
  // The transfer's end never comes: told, the picture goes on.
  Rig d;
  CHECK(!d.panel.identify());
  d.phone.dropDma = 1;
  CHECK(d.panel.setBrightness(1) != nullptr && d.phone.autorefresh() && d.sentIn(100) >= 5);
}

// Another panel answers: no refresh rate commands; the brightness is DCS's own, and the picture as usual.
static void testOtherPanel()
{
  Rig r;
  r.phone.identity[2] = 0x77;
  CHECK(!r.panel.identify() && !r.panel.known && r.panel.identity[2] == 0x77);
  CHECK(r.panel.setMode(0) && r.phone.dcs.empty() && r.phone.hz == 60 && !r.panel.setBrightness(5) && r.phone.level == 5);
  CHECK(r.show(&r.a) == kSm8750DpuFlipShown && r.f.link.demand && r.phone.clean());
}

// Off and on, from either state: nothing on the link while the display is off, a whole picture before the panel shows it.
static void testOffOn()
{
  for (const bool flipping : {false, true}) {
    Rig r;
    if (flipping) r.show(&r.a);
    for (unsigned k = 0; k < 3; ++k) {
      CHECK(!r.panel.off() && r.panel.isOff && r.phone.off && r.phone.asleep);
      CHECK(r.sentIn(1000) == 0 && !r.phone.autorefresh());
      CHECK(!r.panel.on() && !r.panel.isOff && !r.phone.off && r.phone.shows(flipping ? r.a.pages[0] : kSplash));
      CHECK(r.f.link.demand == flipping && r.phone.autorefresh() == !flipping);
      CHECK(r.show(flipping ? &r.a : nullptr) == kSm8750DpuFlipShown);
    }
    CHECK(r.phone.commands(0x28) == 3 && r.phone.commands(0x10) == 3 && r.phone.commands(0x11) == 3 && r.phone.commands(0x29) == 3);
    for (const Dcs &d : r.phone.dcs) CHECK(d.lowPower == (d.bytes[0] == 0x11 || d.bytes[0] == 0x29));   // the board's command states
    CHECK(r.phone.clean() && !r.f.link.st.lost);
  }
  // A brightness, a colour change or a crash meanwhile sends no picture either.
  Rig r;
  r.panel.identify();
  r.show(&r.a);
  r.panel.off();
  const unsigned starts = r.phone.starts;
  CHECK(!r.panel.setBrightness(7) && r.phone.level == 7);
  r.io.beforeFlush();
  r.io.wr(kCtl0Flush, kFlushDspp);
  r.io.afterFlush();
  CHECK(!r.f.crashToBoot() && r.sentIn(200) == 0 && r.phone.starts == starts && r.phone.clean());
  // The frame that turns the display on is lost: it is sent automatically, and the panel lit.
  r.phone.loseDone = 1;
  CHECK(!r.panel.on() && r.phone.autorefresh() && r.phone.shows(r.a.pages[0]) && r.phone.commands(0x29) == 1 && r.phone.clean());
}

// The colour's flush rides on the next frame: one START of its own on demand, none otherwise.
static void testColour()
{
  for (const bool flipping : {false, true}) {
    Rig r;
    if (flipping) r.show(&r.a);
    const unsigned starts = r.phone.starts;
    const LivePath p = readPath(r.io);
    CHECK(p.ok && p.ctl == 0 && p.lms == 3 && p.dspps == 3);
    const pcc::Apply a = pcc::apply(r.io, p, pcc::diagonal(pcc::kOne, pcc::kOne, pcc::kOne / 2), false);
    CHECK(a.ok && !a.refused && (r.phone.active[pccReg(0, 0)] & 1) && (r.phone.active[pccReg(1, 0)] & 1));
    CHECK(r.phone.starts == starts + flipping);
    CHECK(r.show(&r.b) == kSm8750DpuFlipShown && r.phone.clean());
  }
}

// A crash at any moment of a flip: the boot framebuffer, going out by itself.
static void testCrash()
{
  for (unsigned at = 0; at < 30; ++at) {
    Rig r;
    if (at) r.show(&r.a);
    if (at > 1) {   // the CPU stopped in the middle of the next flip's stores
      r.phone.advance(at * 500);
      r.phone.wr(kMdp + kPipes[0].base + kSrc0Addr, sm::kSurfaces.iova(1));
    }
    r.hw.deliver = false;   // its interrupts are off
    CHECK(r.f.crashToBoot() && r.phone.autorefresh());
    r.ms(50);
    CHECK(r.phone.shows(kSplash) && r.sentIn(1000) >= 59 && r.phone.clean());
  }
}

// The ladder's step 3 shows its pattern on demand, and hands the bank back as found under an automatic picture.
static void testPattern()
{
  Rig r(3);
  CHECK(r.phone.starts == 1 && !r.f.shared.smmuOn && r.hw.said("step 3 passed") && r.phone.autorefresh() && r.sentIn(1000) >= 59);
  CHECK(r.phone.shows(kSplash) && r.phone.clean());
}

// Not this link: refused before a store.
static void testRefusals()
{
  const auto refused = [](uint64_t pa, uint32_t v, const char *why) {
    Rig r;
    r.phone.regs[pa] = v;
    Survey s;
    survey(s, [&](uint64_t a) { return r.phone.rd(a); });
    CHECK(!r.f.setup(s) && r.hw.said(why));
  };
  refused(kCtl0 + kCtlTop, 0xf0000000, "the CTL is in video mode");
  refused(cmd::kTearCheckEn, 0, "INTF1's tear check is off");
  refused(cmd::kIntf + kIntfMux, 0xf, "INTF1 is not fed by PINGPONG0..3");
  CHECK(!storeAllowed(intfReg(1, kIntfEn), 1) && !storeAllowed(intfReg(1, kIntfConfig), 0) && !storeAllowed(dsiReg(1, kDsiTrigDma), 1));
  CHECK(!storeAllowed(kCtl0Start, 1) && !storeAllowed(cmd::kTearAutorefresh, 0) && storeAllowed(dsiReg(0, kDsiReadCtrl), 1));
}

static void testLuminance()
{
  using namespace sm8750dpu::panel;
  const uint32_t least = kLuminance[0].nits, most = kLuminance[kLuminanceCount - 1].nits;
  CHECK(levelOf(0) == kLuminance[0].level && levelOf(1) == kLuminance[0].level && levelOf(least) == kLuminance[0].level);
  CHECK(levelOf(most) == 3515 && levelOf(UINT32_MAX) == 3515 && nitsOf(0) == 0 && nitsOf(3515) == most && nitsOf(4094) == most);
  bool round = true, rising = true;
  for (uint32_t l = 1; l <= 3515; ++l) {
    round &= levelOf(nitsOf(l)) == l;
    rising &= nitsOf(l) > nitsOf(l - 1);
  }
  CHECK(round && rising);
}

int main()
{
  testAutomatic();
  testDemand();
  testIdleInterrupts();
  testLostDone();
  testLostInterrupt();
  testPolled();
  testStuckFrame();
  testAutomaticStays();
  testCommands();
  testOtherPanel();
  testOffOn();
  testColour();
  testCrash();
  testPattern();
  testRefusals();
  testLuminance();
  std::printf("Sm8750Dpu command-mode host tests: %s\n", failures ? "FAILED" : "all passed");
  return failures != 0;
}
