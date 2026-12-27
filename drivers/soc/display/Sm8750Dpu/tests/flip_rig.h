// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests only: a panel's scanout path under DpuFlip.h's engine: the DPU, the boot loader's state, the hardware object and one whole
// rig of them (dpu_flip_host.cpp describes the models).
#pragma once
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <functional>
#include <set>
#include <string>
#include "flip_model.h"

// --------------------------------------------------------------------------------------------------------------- the DPU
struct DpuModel {
  std::map<uint64_t, uint32_t> regs, active;
  std::vector<std::pair<uint64_t, uint32_t>> writes;
  uint32_t pendingFlush = 0, status = 0, en = 0, frameCount = 1000, mdssOther = 0;
  bool latchNever = false, rawLatch = true, underrunNext = false;
  unsigned flushWrites = 0;
  unsigned refusedStores = 0;
  SmmuModel *smmu = nullptr;
  std::vector<uint64_t> lastFetch;          // the PAs of the last frame's fetches (first and last pixel of every rect)
  std::vector<uint32_t> fetchIova;
  static constexpr uint64_t kFlush = kMdp + kCtlBase + kCtlFlush;
  virtual ~DpuModel() = default;
  virtual uint32_t rd(uint64_t pa)
  {
    if (pa == kFlush) return pendingFlush;
    if (pa == kMdp + kTopIntrStatus) return status;
    if (pa == kMdp + kTopIntrEn) return en;
    if (pa == kMdss + kMdssIntrStatus) return ((status & en) ? kMdssIntrMdp : 0) | mdssOther;
    if (pa == kMdp + kIntfBase + kIntfStride + kIntfFrameCount) return frameCount;
    auto it = regs.find(pa);
    return it == regs.end() ? 0 : it->second;
  }
  virtual void wr(uint64_t pa, uint32_t v)
  {
    if ((pa & 3u) || ((pa < kMdp || pa > kMdp + kMdpBytes - 4) && !ubwc::isMdssWord(pa))) {   // as KernelHw
      ++refusedStores;
      return;
    }
    writes.push_back({pa, v});
    if (pa == kFlush) {
      pendingFlush |= v;
      ++flushWrites;
      return;
    }
    if (pa == kMdp + kTopIntrClear) {
      status &= ~v;
      return;
    }
    if (pa == kMdp + kTopIntrEn) {
      en = v;
      return;
    }
    regs[pa] = v;
  }
  void latchPipe(unsigned i)
  {
    const uint64_t b = kMdp + kPipes[i].base;
    for (uint32_t off : {kSrc0Addr, kSrc1Addr, kYStride0, kSrcFormat, kSrcFormatRec1, kSrcXy, kSrcXyRec1, kSrcSize, kSrcSizeRec1,
                         kOutSize, kOutXy, kMultirect})
      active[b + off] = rd(b + off);
  }
  uint32_t act(unsigned pipe, uint32_t off) { return active[kMdp + kPipes[pipe].base + off]; }
  void fetch()
  {
    lastFetch.clear();
    fetchIova.clear();
    const uint32_t pipeAct = rd(kMdp + kCtlBase + kCtlPipeActive);
    for (unsigned i = 0; i < kPipeCount; ++i) {
      if (!((pipeAct >> kPipes[i].activeBit) & 1u)) continue;
      if (!act(i, kSrcSize) || !act(i, kSrc0Addr)) continue;
      const bool two = act(i, kMultirect) & 1u;
      for (unsigned r = 0; r < (two ? 2u : 1u); ++r) {
        const uint32_t addr = act(i, r ? kSrc1Addr : kSrc0Addr), xy = act(i, r ? kSrcXyRec1 : kSrcXy),
                       size = act(i, r ? kSrcSizeRec1 : kSrcSize);
        const uint32_t stride = r ? act(i, kYStride0) >> 16 : act(i, kYStride0) & 0xffffu;
        const uint32_t x = xy & 0xffffu, y = xy >> 16, w = size & 0xffffu, h = size >> 16;
        const uint32_t first = addr + y * stride + x * 4, last = addr + (y + h - 1) * stride + (x + w) * 4 - 1;
        for (uint32_t iova : {first, last}) {
          uint64_t pa = 0;
          fetchIova.push_back(iova);
          if (!smmu || smmu->translate(iova, &pa)) lastFetch.push_back(pa);
          else status |= 1u << 26;   // a fetch error: an underrun
        }
      }
    }
  }
  void frame()
  {
    ++frameCount;
    if (pendingFlush && !latchNever) {
      for (unsigned i = 0; i < kPipeCount; ++i)
        if ((pendingFlush >> kPipes[i].flushBit) & 1u) latchPipe(i);
      pendingFlush = 0;
    }
    if (rawLatch || (en & (1u << 27))) status |= 1u << 27;
    if (rawLatch || (en & (1u << 29))) status |= 1u << 29;
    fetch();
    if (underrunNext) {
      status |= 1u << 26;
      underrunNext = false;
    }
  }
  std::set<uint64_t> written() const
  {
    std::set<uint64_t> s;
    for (auto &w : writes) s.insert(w.first);
    return s;
  }
};

// The modelled boot-loader state (dpu_host.cpp's): VIG0 left half, VIG1 right half by SRC_XY, 'BGRA' with alpha, CTL0 video on
// INTF1+INTF2, LM0/LM1, DSC, 120 Hz; the clocks on. variant 1: VIG1 by its address (+6784) instead of SRC_XY; 2: one DMA0 pipe,
// multirect, rect 1 at +6784.
static void bootState(DpuModel &d, int variant = 0)
{
  auto set = [&](uint64_t pa, uint32_t v) { d.regs[pa] = v; };
  set(kGcc + kGccDispAhb, 1);
  set(kDispCc + kCcMdssGdsc, 0x80000000);
  set(kDispCc + kCcAhb, 1);
  set(kDispCc + kCcMdp, 1);
  const uint64_t c = kMdp + kCtlBase;
  set(c + kCtlTop, 0xf0000000);
  set(c + kCtlIntfActive, 0x6);
  set(c + kCtlIntfMaster, 0x2);
  set(c + kCtlLayerActive, 0x3);
  set(c + kCtlDscActive, 0x3);
  for (unsigned l = 0; l < kLmCount; ++l)
    for (unsigned st = 0; st < kLmStages; ++st) set(kMdp + kLmBase + kLmStride * l + lmStage(st) + kLmFgSrcSel, 0xc0c0);
  if (variant == 2) {
    const uint64_t b = kMdp + kPipes[4].base;   // DMA0
    set(b + kSrcSize, 2400u << 16 | 1696);
    set(b + kSrcSizeRec1, 2400u << 16 | 1696);
    set(b + kOutSize, 2400u << 16 | 1696);
    set(b + kSrc0Addr, uint32_t(kSplash));
    set(b + kSrc1Addr, uint32_t(kSplash) + 6784);
    set(b + kYStride0, kSplashStride << 16 | kSplashStride);
    set(b + kSrcFormat, 0x000236ff);
    set(b + kSrcFormatRec1, 0x000236ff);
    set(b + kUnpack, 0x03020001);
    set(b + kUnpackRec1, 0x03020001);
    set(b + kMultirect, 1);
    set(c + kCtlPipeActive, 1u << 0);
    set(c + kCtlFetchActive, 1u << 0);
    set(kMdp + kLmBase + lmStage(0) + kLmFgSrcSel, 0xc000);                 // DMA0 rect 0
    set(kMdp + kLmBase + kLmStride + lmStage(0) + kLmFgSrcSel, 0xc010);     // DMA0 rect 1
  } else if (variant == 3) {
    set(c + kCtlLayerActive, 0xf);
    for (unsigned v = 0; v < 4; ++v) {
      const uint64_t b = kMdp + kPipes[v].base;
      set(b + 0xa00, scale::kQseed4Version);
      set(b + kSrcSize, kPanelHeight << 16 | (kPanelWidth / 4));
      set(b + kOutSize, kPanelHeight << 16 | (kPanelWidth / 4));
      set(b + kSrcXy, v * (kPanelWidth / 4));
      set(b + kSrc0Addr, uint32_t(kSplash));
      set(b + kYStride0, kSplashStride);
      set(b + kSrcFormat, 0x000237ff);
      set(b + kUnpack, 0x03020001);
      set(b + kUbwcStatic, 0xc0000101u);
      set(b + kFetchConfig, 0x00000087u);
      set(b + kQosCtrl, 0x00000001u);
      set(kMdp + kLmBase + kLmStride * v + lmStage(0) + kLmFgSrcSel, 0xc040u | v);
      set(kMdp + kLmBase + kLmStride * v + kLmOutSize, kPanelHeight << 16 | (kPanelWidth / 4));
      set(kMdp + kLmBase + kLmStride * v + kLmOpMode, (v & 1) ? 0x80000000u : 0u);
    }
    set(c + kCtlPipeActive, 0xfu << 16);
    set(c + kCtlFetchActive, 0xfu << 16);
  } else {
    for (unsigned v = 0; v < 2; ++v) {
      const uint64_t b = kMdp + kPipes[v].base;
      set(b + kSrcSize, 2400u << 16 | 1696);
      set(b + kOutSize, 2400u << 16 | 1696);
      set(b + kSrcXy, v && variant == 0 ? 1696 : 0);
      set(b + kSrc0Addr, uint32_t(kSplash) + (v && variant == 1 ? 6784 : 0));
      set(b + kYStride0, kSplashStride);
      set(b + kSrcFormat, 0x000237ff);
      set(b + kUnpack, 0x03020001);
    }
    set(c + kCtlPipeActive, 1u << 16 | 1u << 17);
    set(c + kCtlFetchActive, 1u << 16 | 1u << 17);
    set(kMdp + kLmBase + lmStage(0) + kLmFgSrcSel, 0xc040);
    set(kMdp + kLmBase + kLmStride + lmStage(0) + kLmFgSrcSel, 0xc041);
  }
  if (variant != 3) {
    set(kMdp + kLmBase + kLmOutSize, 2400u << 16 | 1696);
    set(kMdp + kLmBase + kLmStride + kLmOutSize, 2400u << 16 | 1696);
    set(kMdp + kLmBase + kLmStride + kLmOpMode, 0x80000000);
  }
  for (unsigned i = 1; i <= 2; ++i) {
    const uint64_t b = kMdp + kIntfBase + kIntfStride * i;
    const unsigned htotal = 576, vtotal = 2310;
    set(b + kIntfEn, 1);
    set(b + kIntfHsyncCtl, htotal << 16 | 16);
    set(b + kIntfVsyncPeriod, vtotal * htotal);
    set(b + kIntfVsyncWidth, 2 * htotal);
    set(b + kIntfDispVStart, 106 * htotal);
    set(b + kIntfDispVEnd, (vtotal - 68) * htotal - 1);
    set(b + kIntfDispHctl, (htotal - 117 - 1) << 16 | 32);
    set(b + kIntfConfig2, 0x1011);
    set(b + kIntfCountEn, 3);
  }
  for (unsigned i = 0; i < kPipeCount; ++i) d.latchPipe(i);
}

// ---------------------------------------------------------------------------------------------------------- the Hw model
struct Store {
  uint64_t us, pa;   // pa 0: a barrier
  uint32_t value;
  bool operator==(const Store &) const = default;
};
struct HostHw {
  DpuModel &dpu;
  SmmuModel &smmu;
  Ram &ram;
  uint64_t now = 0, nextFrame = 8333, frameUs = 8333;
  bool irq = true, deliver = true, irqDead = false;
  unsigned misses = 0, handled = 0, strays = 0;
  uint32_t gen = 0, armed = 0, sticky = 0;
  uint64_t vsyncAbs = 0, vsyncSeq = 0;
  std::function<bool()> onVsyncIrq;
  std::vector<std::string> notes;
  bool verbose = false, allocFails = false;
  FakeSurface testBuf{0x900000000ull, 2400ull * 13568};
  int liveCookies = 0;
  unsigned readOnlyPrepares = 0;
  uint64_t nonWcPage = 0, failCleanBytes = 0;
  std::vector<std::string> cleanEvents;
  bool traceClean = false;
  std::vector<Store> *stores = nullptr;   // every store of the engine and the interrupt handler, in order
  HostHw(DpuModel &d, SmmuModel &s, Ram &r) : dpu(d), smmu(s), ram(r) {}

  uint32_t rd(uint64_t pa) { return dpu.rd(pa); }
  void wr(uint64_t pa, uint32_t v)
  {
    if (traceClean && v && pa == DpuModel::kFlush) cleanEvents.emplace_back("flush");
    if (stores) stores->push_back({now, pa, v});
    dpu.wr(pa, v);
  }
  void barrier()
  {
    if (traceClean) cleanEvents.emplace_back("barrier");
    if (stores) stores->push_back({now, 0, 0});
  }
  uint32_t smmuRd(uint32_t off) { return smmu.rd(off); }
  void smmuWr(uint32_t off, uint32_t v)
  {
    if (stores) stores->push_back({now, kSmmu + off, v});
    smmu.wr(off, v);
  }
  uint64_t lastVsyncAbs() const { return vsyncAbs; }
  uint64_t lastVsyncSeq() const { return vsyncSeq; }
  template <class Fn>
  void withIntrLock(Fn &&fn) { fn(); }
  template <class Fn>
  void withTlbLock(Fn &&fn) { fn(); }
  uint64_t nowUs() { return now; }
  void tick()   // one frame start: the DPU, then the interrupt when live
  {
    now = nextFrame;
    nextFrame += frameUs;
    dpu.frame();
    if (irqLive() && deliver && (dpu.rd(kMdss + kMdssIntrStatus) & kMdssIntrMdp)) {
      const uint32_t bits = serviceIrq([&](uint64_t pa) { return dpu.rd(pa); }, [&](uint64_t pa, uint32_t v) { wr(pa, v); });
      if (bits) {
        sticky |= bits;
        ++handled;
        ++gen;
        if (bits & kVsyncIntf1) {
          ++vsyncSeq;
          vsyncAbs = now * 24;   // 24 MHz mach absolute ticks in host model
          if (onVsyncIrq && onVsyncIrq()) {
            wr(kMdp + kTopIntrEn, dpu.rd(kMdp + kTopIntrEn) & ~kVsyncIntf1);
          }
        }
      } else {
        ++strays;
      }
    }
  }
  void advance(uint64_t us)
  {
    const uint64_t target = now + us;
    while (nextFrame <= target) tick();
    now = target;
  }
  void delayUs(uint32_t us) { advance(us); }
  void sleepMs(uint32_t ms) { advance(uint64_t(ms) * 1000); }
  void vsyncArm() { armed = gen; }
  bool waitVsync(uint32_t us)
  {
    if (!irqLive()) {
      advance(us < 1000 ? us : 1000);
      return false;
    }
    const uint64_t target = now + us;
    while (nextFrame <= target) {
      tick();
      if (gen != armed) {
        armed = gen;
        return true;
      }
    }
    now = target;
    return false;
  }
  bool attached = false;
  void attachIrq() { attached = irq; }
  bool irqLive() const { return attached && !irqDead; }
  void irqMiss()
  {
    if (++misses >= 3) irqDead = true;
  }
  void irqDelivered() { misses = 0; }
  uint64_t irqCount() const { return handled + strays; }
  uint32_t takeIrqBits()
  {
    const uint32_t b = sticky;
    sticky = 0;
    return b;
  }
  void clean(const void *p, size_t n) { ram.clean(p, n); }
  bool allocTables(uint64_t **cpu, uint64_t *pa)
  {
    if (allocFails) return false;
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
  bool surfaceMap(const Sm8750DpuFlipRequest &r, uint64_t *pages, unsigned max, unsigned *count, void **cookie, const char **why)
  {
    FakeSurface *f = static_cast<FakeSurface *>(r.surface);
    if (f->mapFails || f->pages.size() > max) {
      *why = "the model refuses";
      return false;
    }
    const Sm8750Prepared how = f->md.prepareShared();   // as DpuFlip.cpp's KernelHw::surfaceMap
    if (how == sm8750PrepareNone) {
      *why = "prepare failed";
      return false;
    }
    if (how == sm8750PrepareReadOnly) ++readOnlyPrepares;
    for (size_t i = 0; i < f->pages.size(); ++i) pages[i] = f->pages[i];
    *count = unsigned(f->pages.size());
    *cookie = new Cookie{f, true};
    ++f->refs;
    ++liveCookies;
    return true;
  }
  uint32_t surfaceCacheMode(void *cookie) { return static_cast<Cookie *>(cookie)->s->cacheMode; }
  CleanPages surfaceAttributes(const uint64_t *pages, unsigned count)
  {
    if (traceClean) cleanEvents.emplace_back("check");
    advance(10);
    return cachePages(count, [&](unsigned i) { return pages[i] & sm::kOutMask; },
                      [&](uint64_t pa, unsigned &attr) { attr = pa == nonWcPage ? 0 : 1; return true; }, 1, 1);
  }
  bool surfaceCleanPhysical(const uint64_t *, uint64_t, uint64_t bytes)
  {
    if (traceClean) cleanEvents.emplace_back("clean");
    advance(100);
    barrier();
    return failCleanBytes != bytes && failCleanBytes != UINT64_MAX;
  }
  void surfaceRelease(void *cookie)
  {
    Cookie *c = static_cast<Cookie *>(cookie);
    if (c->prepared) c->s->md.complete();
    --c->s->refs;
    --liveCookies;
    delete c;
  }
  bool testBuffer(uint64_t *pages, unsigned max, unsigned *count, void **cookie)
  {
    if (testBuf.pages.size() > max) return false;
    for (size_t i = 0; i < testBuf.pages.size(); ++i) pages[i] = testBuf.pages[i];
    *count = unsigned(testBuf.pages.size());
    *cookie = new Cookie{&testBuf, false};
    ++testBuf.refs;
    ++liveCookies;
    return true;
  }
  void note(const char *fmt, ...) __attribute__((format(printf, 2, 3)))
  {
    char line[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    notes.push_back(line);
    if (verbose) std::printf("Sm8750Dpu: %s\n", line);
  }
  size_t count(const char *needle) const
  {
    return size_t(std::count_if(notes.begin(), notes.end(), [&](const std::string &n) { return n.find(needle) != std::string::npos; }));
  }
  bool said(const char *needle) const { return count(needle) != 0; }
};

// One whole rig: models, the survey of them, the engine.
struct Rig {
  Ram ram;
  SmmuModel smmu;
  DpuModel dpu;
  HostHw hw{dpu, smmu, ram};
  Survey s;
  SmmuSurvey m;
  flip::Shared shared;
  Flipper<HostHw> f{hw, shared};
  std::vector<uint64_t> pageList = std::vector<uint64_t>(sm::kSurfaces.slotPages());
  explicit Rig(int variant = 0, uint32_t sctlr = 0xe0) : smmu(sctlr)
  {
    f.pages = pageList.data();
    smmu.ram = &ram;
    dpu.smmu = &smmu;
    bootState(dpu, variant);
    survey(s, [&](uint64_t pa) { return dpu.rd(pa); });
    m = surveySmmu(2, [&](uint32_t off) { return smmu.rd(off); });
    smmu.writes.clear();
    dpu.writes.clear();
    f.cfg.holdMs = 100;
    f.cfg.minuteMs = 1000;
  }
  bool ready(bool identity = false)
  {
    f.cfg.level = 4;
    return f.ladder(s, m, identity) && f.state == State::ready;
  }
  void letGo()
  {
    for (unsigned i = 0; i < sm::kSlots; ++i)
      if (f.slots.slot[i].key) f.evict(i);
    for (unsigned i = 0; i < sm::kCursorSlots; ++i)
      if (f.cursorSlots.slot[i].key) f.evictCursor(i);
  }
};

static Sm8750DpuFlipRequest req(FakeSurface *surface, uint64_t row = 13568, uint32_t format = kFourccBgra)
{
  Sm8750DpuFlipRequest r{};
  r.size = sizeof r;
  r.version = kSm8750DpuFlipVersion;
  r.surface = surface;
  r.memory = surface ? &surface->length : nullptr;   // any stable pointer per surface
  r.rowBytes = row;
  r.width = 3392;
  r.height = 2400;
  r.format = format;
  r.copyUs = 39000;
  return r;
}

static Sm8750DpuCursorRequest curReq(FakeSurface *s, int32_t px, int32_t py, uint32_t w = 64, uint32_t h = 64)
{
  Sm8750DpuCursorRequest c{};
  if (!s) {
    c.op = kSm8750DpuCursorHide;
    return c;
  }
  c.op = kSm8750DpuCursorShow;
  c.surface = s;
  c.memory = s;
  c.rowBytes = w * 4;
  c.width = w;
  c.height = h;
  c.format = kFourccBgra;
  c.panelX = px;
  c.panelY = py;
  c.glyphX = 0;
  c.glyphY = 0;
  c.glyphW = int32_t(w);
  c.glyphH = int32_t(h);
  return c;
}
