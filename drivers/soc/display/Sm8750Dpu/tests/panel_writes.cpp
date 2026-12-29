// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test: every store the panel's path takes, in order, with its value and its time, over a fixed walk of the flip engine. The digests
// are those of the engine that drove the panel alone; a change that adds an output leaves them as they are.
// With a file name, the stores themselves go there, to compare two engines line by line.
#include "flip_rig.h"

static std::FILE *listing;

struct PanelWalk {
  Rig r;
  std::vector<Store> stores;
  FakeSurface a{0x8d0000000ull, 2400ull * 13568}, b{0x8d4000000ull, 2400ull * 13568}, tiles{0x900000000ull, 33128448},
      big{0x908000000ull, 3200ull * 4544 * 4};
  FakeSurface arrow{0x8e0000000ull, 64ull * 256}, beam{0x8e0100000ull, 64ull * 256};
  explicit PanelWalk(int variant, uint32_t level = 4, uint32_t sctlr = 0xe0) : r(variant, sctlr)
  {
    r.hw.stores = &stores;
    r.hw.onVsyncIrq = [this] { return r.f.vblank.onVsyncIrq(); };
    r.f.cfg.level = level;
    r.f.ladder(r.s, r.m, false);
  }
  void flip(FakeSurface *surface, FakeSurface *cursor = nullptr, int32_t x = 0, int32_t y = 0, void (*more)(Sm8750DpuFlipRequest &) = nullptr)
  {
    Sm8750DpuFlipRequest q = req(surface);
    if (cursor) q.cursor = curReq(cursor, x, y);
    if (more) more(q);
    r.f.request(q);
    r.hw.advance(3000);
  }
  void move(FakeSurface *cursor, int32_t x, int32_t y)
  {
    Sm8750DpuFlipRequest q{};
    q.size = sizeof q;
    q.version = kSm8750DpuFlipVersion;
    q.keepBase = 1;
    q.cursor = curReq(cursor, x, y);
    r.f.request(q);
  }
  void serve()
  {
    const auto scaled = [](Sm8750DpuFlipRequest &q) {
      q.rowBytes = 4544 * 4;
      q.width = q.sourceWidth = 4544;
      q.height = q.sourceHeight = 3200;
    };
    const auto compressed = [](Sm8750DpuFlipRequest &q) {
      q.flagsBytes = 0x26000;
      q.flagsRowBytes = 256;
    };
    flip(&a);
    flip(&b);
    flip(&a, &arrow, 200, 300);
    move(&arrow, 1660, 400);
    move(&beam, 2600, 1200);
    move(&beam, -20, -10);
    flip(&tiles, &arrow, 100, 100, compressed);
    flip(&big, nullptr, 0, 0, scaled);
    flip(&b, &arrow, 1690, 700);
    move(nullptr, 0, 0);
    r.f.vblankKeepFrames = 4;
    flip(&a);
    r.hw.advance(8 * 8333);
    r.f.vblankKeepFrames = 0;
    r.dpu.underrunNext = true;
    flip(&b);
    r.smmu.badPage = sm::kSurfaces.base >> 12;
    flip(&a);
    flip(&b);
    r.f.watch();
    r.smmu.badPage = 0;
    r.dpu.latchNever = true;
    flip(&a);
    r.dpu.latchNever = false;
    r.hw.advance(20000);
    flip(&b);
    r.hw.irqDead = true;
    flip(&a);
    r.hw.irqDead = false;
    r.f.invalidateCleanEpochs();
    flip(&b, &arrow, 300, 300);
    flip(nullptr);
    flip(&a);
    r.letGo();
  }
};

static uint64_t digest(const std::vector<Store> &stores)
{
  uint64_t h = 0xcbf29ce484222325ull;   // FNV-1a
  const auto add = [&](uint64_t v) {
    for (unsigned i = 0; i < 8; ++i) h = (h ^ (v >> 8 * i & 0xff)) * 0x100000001b3ull;
  };
  for (const Store &s : stores) {
    add(s.us);
    add(s.pa);
    add(s.value);
  }
  return h;
}

int main(int argc, char **argv)
{
  if (argc > 1) listing = std::fopen(argv[1], "w");
  struct Case {
    const char *name;
    int variant;
    uint32_t level;
    size_t count;
    uint64_t digest;
  };
  static const Case cases[] = {
      {"four mixers", 3, 4, 1317, 0xb505ad7e45674280ull},
      {"two pipes by a crop", 0, 4, 319, 0xcc1836814681debaull},
      {"two pipes by address", 1, 4, 239, 0x18386b682b56dffaull},
      {"one pipe, two rectangles", 2, 4, 227, 0x4a0dfdfa274b1d6dull},
      {"reflush", 3, 1, 71, 0x6f661542a122233bull},
      {"shift", 3, 2, 71, 0x9f9687504ec4720full},
      {"test pattern", 0, 3, 73, 0xf250a42273b4a39ull},
  };
  int failures = 0;
  for (const Case &c : cases) {
    PanelWalk w(c.variant, c.level);
    if (c.level == 4) w.serve();
    const uint64_t d = digest(w.stores);
    const Stats &st = w.r.f.st;
    if (c.variant == 3 && c.level == 4 && !(st.flips > 9 && st.cursorOnlyFlips > 3 && st.compressedFlips && w.r.f.smmuFaults() && st.underruns &&
                                            st.latchTimeouts && st.toBoot && st.evictions)) {
      ++failures;
      std::printf("FAIL %s: the walk misses a path\n", c.name);
    }
    if (listing)
      for (const Store &s : w.stores)
        std::fprintf(listing, "%s %llu %llx %08x\n", c.name, (unsigned long long)s.us, (unsigned long long)s.pa, s.value);
    if (w.stores.size() == c.count && d == c.digest) continue;
    ++failures;
    std::printf("FAIL %s: %zu stores, digest %#llx\n", c.name, w.stores.size(), (unsigned long long)d);
  }
  if (listing) std::fclose(listing);
  std::printf("panel writes: %zu walks, %d failures\n", sizeof cases / sizeof cases[0], failures);
  return failures != 0;
}
