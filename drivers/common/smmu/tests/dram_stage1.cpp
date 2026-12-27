// SPDX-License-Identifier: BSD-2-Clause-Patent
// DramStage1.h: the runs from the kernel's memory callbacks and the tables built from them, walked as the SMMU walks them.
// The memory is this board's DarwinBoot map (granted minus reserved: the ramoops region is reserved).
#include "DramStage1.h"
#include <cassert>
#include <algorithm>
#include <cstdio>
#include <vector>
using namespace smmudram;

struct Range { uint64_t base, end; };
static const std::vector<Range> granted = {
  {0x81960000, 0x81a00000}, {0x81a40000, 0x81c00000}, {0x81cf4000, 0x81d00000}, {0x82460000, 0x824a0000},
  {0x84800000, 0x84a00000}, {0x89d80000, 0x8ba00000}, {0x9b09c000, 0x9b0a0000}, {0x9eb80000, 0x9ec00000},
  {0xa3e80000, 0xb8000000}, {0xb81c0000, 0xbd930000}, {0xbe360000, 0xd4e23000}, {0xd5100000, 0xd8000000},
  {0xe3720000, 0xf3800000}, {0xfc800000, 0xff800000}, {0x880000000, 0x8af6fd000}, {0x8b0000000, 0x8b5500000},
  {0x8c0000000, 0xc00000000}};
static const std::vector<Range> reserved = {{0xfc800000, 0xff300000}, {0x9fff00000, 0xa00000000}};

static uint64_t walk(const std::vector<uint64_t> &pages, uint64_t pa0, uint64_t iova)
{
  auto entry = [&](uint64_t table, uint64_t index) { return pages[(table - pa0) / 8 + index]; };
  uint64_t d = entry(pa0, iova >> 30);
  if ((d & 3) == 1) return (d & ~0xfffull) | (iova & (kL1Block - 1));
  if ((d & 3) != 3) return ~0ull;
  d = entry(d & ~0xfffull, (iova >> 21) & 511);
  if ((d & 3) == 1) return (d & ~0xfffull) | (iova & (kL2Block - 1));
  if ((d & 3) != 3) return ~0ull;
  d = entry(d & ~0xfffull, (iova >> 12) & 511);
  return (d & 3) == 3 ? (d & ~0xfffull) | (iova & (kPage - 1)) : ~0ull;
}

int main()
{
  // The window from the first to the last granted byte, the gaps and the reserved ranges excluded, sorted as XNU keeps them; the
  // low 2-4 GiB part comes in as a run outside the window whose pages are valid where granted.
  const uint64_t base = 0x880000000, end = 0xc00000000;
  std::vector<Range> holes;
  for (size_t i = 15; i < granted.size(); ++i) holes.push_back({granted[i - 1].end, granted[i].base});
  holes.push_back(reserved[1]);
  std::sort(holes.begin(), holes.end(), [](Range a, Range b) { return a.base < b.base; });
  auto excluded = [&](uint64_t pa, uint64_t *b, uint64_t *e) {
    for (const Range &h : holes) if (pa < h.end) { *b = h.base; *e = h.end; return true; }
    return false;
  };
  auto outside = [](unsigned i, uint64_t *b, uint64_t *e) { *b = 0x81000000; *e = 0x100000000; return i == 0; };
  auto valid = [](uint64_t pa) {
    for (const Range &r : reserved) if (pa >= r.base && pa < r.end) return false;
    for (const Range &r : granted) if (pa >= r.base && pa < r.end) return true;
    return false;
  };
  Map m;
  collect(m, base, end - base, excluded, outside, valid);
  assert(!m.overflow);
  uint64_t want = 0;
  for (const Range &r : granted) want += r.end - r.base;
  for (const Range &r : reserved) want -= r.end - r.base;
  assert(m.bytes() == want);

  const unsigned n = buildTables(m, nullptr, 0, ~0u);
  const uint64_t pa0 = 0x8d0000000;
  std::vector<uint64_t> pages(512 * n, ~0ull);
  assert(n && buildTables(m, pages.data(), pa0, n) == n && buildTables(m, pages.data(), pa0, n - 1) == 0);
  for (const Range &r : granted)
    for (uint64_t pa = r.base; pa < r.end; pa += kPage) assert(walk(pages, pa0, pa) == (valid(pa) ? pa : ~0ull));
  for (uint64_t pa : {0x0ull, 0x0a600000ull, 0x80000000ull, 0x81a00000ull, 0x9fffa0000ull, 0x8af700000ull, 0xbffffffffull + 1,
                      0xfffffffffull})
    assert(walk(pages, pa0, pa) == ~0ull);
  assert(pages[0x8c0000000 >> 30] == (0x8c0000000 | kBlockDesc));   // a whole GiB: one block
  // A run split in the middle, a hole over a whole run and an overflow of the run table.
  Map s;
  s.add(0x80000000, 0x80400000);
  s.subtract(0x80100800, 0x80200000);
  assert(s.count == 2 && s.covers(0x80000000, 0x100000) && !s.covers(0x80100000, kPage) && s.covers(0x80200000, 0x200000));
  s.subtract(0x80000000, 0x80100000);
  assert(s.count == 1 && s.runs[0].base == 0x80200000);
  Map o;
  for (unsigned i = 0; i <= Map::kMaxRuns; ++i) o.add(uint64_t(i) * 2 * kPage, uint64_t(i) * 2 * kPage + kPage);
  assert(o.overflow && !o.covers(0, kPage) && buildTables(o, nullptr, 0, ~0u) == 0);
  std::printf("PASS: %llu MiB of XNU memory in %u table pages; carveouts, ramoops and MMIO unmapped\n",
              (unsigned long long)(m.bytes() >> 20), n);
}
