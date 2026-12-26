// SPDX-License-Identifier: BSD-2-Clause-Patent
// Origin: https://github.com/lenzhang/UniXNU-xiaomipad8pro commit 3365412ecd7bfe63fd7a7c83e309a25c8bec6119
// Copyright (c) 2026 Leo Zhang.
// Host admission only: synthetic syntax is not a firmware decode fixture.
#include "../vt/Sm8750VideoCodec.h"
#include <assert.h>
#include <iostream>
#include <vector>
#include "HEVCFixture.h"
using namespace hevcfixture;
namespace h = sm8750video::hevc;
namespace c = sm8750video::codec;
static bool parse(const Bytes &hvcc, c::Config &cfg) { return c::parseHevc(hvcc.data(), uint32_t(hvcc.size()), cfg); }
static uint32_t normalize(const Bytes &au, Bytes &out, const c::Config &cfg, bool prepend, bool restart = false) {
  return c::normalize(au.data(), uint32_t(au.size()), out.data(), uint32_t(out.size()), cfg, prepend, restart);
}
static bool picture(const Bytes &au, const c::Config &cfg, c::Picture &p) { return c::accessUnit(au.data(), uint32_t(au.size()), cfg, p); }
static Bytes vpsWith(unsigned id) {
  Writer v; v.put(id, 4); v.put(3, 2); v.put(0, 6); v.put(0, 3); v.put(1, 1); v.put(0xffff, 16); ptl(v, 8);
  ordering(v); v.put(0, 6); v.ue(0); v.put(0, 1); v.put(0, 1); v.end(); return v.nal(32);
}
static void rext(Writer &w) { w.put(0, 2); w.put(0, 1); w.put(4, 5); w.put(0x08000000, 32); w.put(0x9000, 16); w.put(0, 32); w.put(120, 8); }
static Bytes spsWith(unsigned id, unsigned vps, unsigned width = 1920, unsigned height = 1080, unsigned pocMinus4 = 4,
                     unsigned depth = 8, unsigned chroma = 1, bool rangeProfile = false) {
  Writer s; s.put(vps, 4); s.put(0, 3); s.put(1, 1); if (rangeProfile) rext(s); else ptl(s, depth);
  s.ue(id); s.ue(chroma); if (chroma == 3) s.put(0, 1);
  s.ue(width); s.ue(height); s.put(0, 1);
  s.ue(depth - 8); s.ue(depth - 8); s.ue(pocMinus4); ordering(s); s.ue(0); s.ue(3); s.ue(0); s.ue(3); s.ue(0); s.ue(0);
  s.put(0, 1); s.put(1, 1); s.put(0, 1); s.put(0, 1); s.ue(1); s.ue(1); s.ue(0); s.ue(0); s.put(1, 1);
  s.put(0, 1); s.put(0, 1); s.put(1, 1); s.put(0, 1); s.put(0, 1); s.end(); return s.nal(33);
}
static Bytes ppsWith(unsigned id, unsigned sps, unsigned extraBits = 0, bool outputFlag = false) {
  Writer p; p.ue(id); p.ue(sps); p.put(0, 1); p.put(outputFlag, 1); p.put(extraBits, 3); p.put(0, 1); p.put(0, 1); p.ue(0); p.ue(0); p.se(0);
  p.put(0, 1); p.put(0, 1); p.put(0, 1); p.se(0); p.se(0); p.put(0, 1); p.put(0, 1); p.put(0, 1); p.put(0, 1);
  p.put(0, 1); p.put(1, 1); p.put(0, 1); p.put(0, 1); p.put(0, 1); p.put(0, 1); p.ue(0); p.put(0, 1); p.put(0, 1); p.end(); return p.nal(34);
}
static Bytes record(const std::vector<std::pair<unsigned, std::vector<Bytes>>> &arrays, unsigned depth = 8, unsigned chroma = 1, uint8_t profile = 1) {
  Bytes out = {1, profile, uint8_t(profile == 4 ? 0x08 : 0x40), 0, 0, 0, 0x90, 0, 0, 0, 0, 0, 120, 0xf0, 0, 0xfc,
               uint8_t(0xfc | chroma), uint8_t(0xf8 + depth - 8), uint8_t(0xf8 + depth - 8), 0, 0, 0x0f, uint8_t(arrays.size())};
  for (const auto &array : arrays) {
    out.push_back(0x80 | array.first); out.push_back(uint8_t(array.second.size() >> 8)); out.push_back(uint8_t(array.second.size()));
    for (const auto &n : array.second) { out.push_back(uint8_t(n.size() >> 8)); out.push_back(uint8_t(n.size())); out.insert(out.end(), n.begin(), n.end()); }
  }
  return out;
}
// What a session takes from a record, whatever else its sets say.
static void formatTests() {
  for (unsigned depth : {8u, 10u}) for (bool wave : {false, true}) {
    Fixture f(depth, wave); c::Config cfg, same; assert(parse(f.hvcc, cfg) && parse(f.hvcc, same) && cfg.same(same));
    assert(cfg.valid() && cfg.isHevc() && cfg.depth == depth && cfg.s.width == 1920 && cfg.s.height == 1080 && cfg.dpbFrames() == 6);
    assert(cfg.hfiProfile() == (depth == 10 ? 2u : 0u) && cfg.hfiLevel() == 5 && !cfg.hfiTier());
    assert(cfg.pixelFormat() == (depth == 10 ? 0x78343230u : 0x34323076u) && cfg.format() == 0x68766331u);
    for (unsigned size = 0; size < f.hvcc.size(); ++size) { c::Config bad; assert(!c::parseHevc(f.hvcc.data(), size, bad) && !bad.valid()); }
  }
  for (auto size : {std::pair<unsigned, unsigned>{3848, 2160}, {3840, 2184}, {2560, 1440}, {7680, 4320}}) {
    Fixture f(10, true, size.first, size.second); c::Config cfg; assert(parse(f.hvcc, cfg));
  }
  for (auto size : {std::pair<unsigned, unsigned>{8192, 4608}, {1920, 1081}, {80, 96}}) {
    Fixture f(10, true, size.first, size.second); c::Config cfg; assert(!parse(f.hvcc, cfg));
  }
  const Bytes vps = vpsWith(0), pps = ppsWith(0, 0);
  // Range Extensions, 4:2:2 and 4:4:4, also where the profile does not say so.
  for (unsigned chroma : {1u, 2u, 3u}) for (bool range : {false, true}) {
    c::Config cfg; const bool decodes = chroma == 1 && !range;
    assert(parse(record({{32, {vps}}, {33, {spsWith(0, 0, 1920, 1080, 4, 8, chroma, range)}}, {34, {pps}}}, 8, chroma, range ? 4 : 1), cfg) == decodes);
  }
  // The video core judges what the host does not use: a VPS of another profile, bits behind the VUI, a longer record, a further array.
  Bytes odd = spsWith(0, 0); odd.push_back(0x55);
  Bytes other = vps; other[6] ^= 1;
  Bytes loose = record({{39, {Bytes{78, 1, 5, 1, 0, 0x80}}}, {34, {pps}}, {33, {odd}}, {32, {other}}}); loose.push_back(1);
  c::Config cfg; assert(parse(loose, cfg) && cfg.parameterBytes() == 12 + other.size() + odd.size() + pps.size());
  // Every bit turned over: whatever is taken fits the core.
  Fixture f;
  for (size_t bit = 0; bit < f.hvcc.size() * 8; ++bit) {
    Bytes bytes = f.hvcc; bytes[bit / 8] ^= 1u << (bit & 7); c::Config out;
    if (!parse(bytes, out)) { assert(!out.valid()); continue; }
    assert(out.valid() && c::nativeAdmitted(out) && (out.depth == 8 || out.depth == 10) && out.dpbFrames() <= 16 &&
           out.s.left + out.s.width + out.s.right == out.s.codedWidth && out.s.top + out.s.height + out.s.bottom == out.s.codedHeight);
  }
}
// The colour stands at the end of the SPS, behind all that depends on the coding tools.
static void colourTests() {
  for (unsigned variant = 0; variant < 4; ++variant) {
    Writer s; s.put(0, 4); s.put(1, 3); s.put(0, 1); ptl(s, 10); s.put(3, 2); for (int k = 0; k < 7; ++k) s.put(0, 2);
    for (int k = 0; k < 11; ++k) s.put(0x5a, 8); s.put(120, 8); // the profile and level of a sub-layer
    s.ue(0); s.ue(1); s.ue(1920); s.ue(1088); s.put(1, 1); s.ue(0); s.ue(0); s.ue(0); s.ue(4);
    s.ue(2); s.ue(2); s.ue(4); s.put(1, 1); s.ue(3); s.ue(2); s.ue(0); s.ue(5); s.ue(2); s.ue(0); s.ue(0); s.ue(3); s.ue(0); s.ue(3); s.ue(0); s.ue(0);
    s.put(variant & 1, 1);
    if (variant & 1) {
      s.put(1, 1);
      for (unsigned size = 0; size < 4; ++size) for (unsigned matrix = 0; matrix < 6; matrix += size == 3 ? 3 : 1) {
        s.put(matrix & 1, 1); if (!(matrix & 1)) { s.ue(0); continue; }
        if (size > 1) s.se(-3);
        for (unsigned i = 0; i < (size ? 64u : 16u); ++i) s.se(int(i % 5) - 2);
      }
    }
    s.put(3, 2); s.put(variant >> 1, 1); if (variant >> 1) { s.put(0x99, 8); s.ue(0); s.ue(1); s.put(0, 1); }
    s.ue(3); s.ue(2); s.ue(1); for (int k = 0; k < 3; ++k) { s.ue(0); s.put(1, 1); }
    s.put(1, 1); s.put(0, 1); s.ue(1); for (int k = 0; k < 4; ++k) { s.put(k != 2, 1); if (k == 2) s.put(0, 1); } // from the one before, without one of its three
    s.put(0, 1); s.ue(1); s.ue(0); s.ue(0); s.put(1, 1);
    s.put(1, 1); s.ue(2); s.put(77, 8); s.put(1, 1); s.put(99, 8); s.put(0, 1); s.put(3, 2);
    s.put(1, 1); s.put(1, 1); s.put(255, 8); s.put(4, 16); s.put(3, 16); s.put(0, 1);
    s.put(1, 1); s.put(5, 3); s.put(1, 1); s.put(1, 1); s.put(9, 8); s.put(16, 8); s.put(9, 8); s.end();
    c::Config cfg; const Bytes sps = s.nal(33);
    assert(parse(record({{32, {vpsWith(0)}}, {33, {sps}}, {34, {ppsWith(0, 0)}}}, 10, 1, 2), cfg));
    assert(cfg.s.color == (9u | 16u << 8 | 9u << 16 | 1u << 24 | 1u << 25 | 5u << 26 | 1u << 29) && cfg.pixelFormat() == 0x78663230u);
    assert(cfg.s.height == 1080 && cfg.dpbFrames() == 6);
    Bytes cut(sps.begin(), sps.end() - 6); // no colour to be had: the format stands
    assert(parse(record({{32, {vpsWith(0)}}, {33, {cut}}, {34, {ppsWith(0, 0)}}}, 10, 1, 2), cfg) && cfg.s.color == sm8750video::nal::Unspecified);
  }
}
// Several sets of a kind all go to the firmware, but only for one picture format.
static void setTests() {
  const Bytes vps0 = vpsWith(0), vps1 = vpsWith(1), sps0 = spsWith(0, 0), sps1 = spsWith(1, 1, 1920, 1080, 6);
  const Bytes pps0 = ppsWith(0, 0), pps1 = ppsWith(1, 1, 2, true);
  const Bytes rec = record({{32, {vps0, vps1}}, {33, {sps0, sps1}}, {34, {pps0, pps1}}, {39, {Bytes{78, 1, 5, 1, 0, 0x80}}}});
  c::Config cfg, again, single; Fixture f; assert(parse(rec, cfg) && parse(rec, again) && cfg.same(again) && parse(f.hvcc, single) && !cfg.same(single));
  Bytes sets;
  for (const auto *n : {&vps0, &vps1, &sps0, &sps1, &pps0, &pps1}) { sets.insert(sets.end(), {0, 0, 0, 1}); sets.insert(sets.end(), n->begin(), n->end()); }
  assert(cfg.parameterBytes() == sets.size() && !memcmp(cfg.hevc.sets.data, sets.data(), sets.size()));
  Bytes large = sps0; large.resize(sm8750video::nal::MaxSets, 1);
  for (const auto &bad : {record({{32, {vps0}}, {33, {sps0, spsWith(1, 0, 1280, 720)}}, {34, {pps0}}}), record({{32, {vps0}}, {33, {sps0, spsWith(1, 0, 1920, 1080, 4, 10)}}, {34, {pps0}}}),
                          record({{32, {vps0}}, {33, {sps0}}}), record({{32, {vps0}}, {34, {pps0}}}), record({{33, {sps0}}, {34, {pps0}}}),
                          record({{32, {vps0}}, {33, {large}}, {34, {pps0}}})}) {
    c::Config out; assert(!parse(bad, out) && !out.valid());
  }
}
static void accessUnitTests() {
  Fixture f; c::Config cfg; assert(parse(f.hvcc, cfg)); c::Picture p;
  const Bytes sei{78, 1, 5, 1, 0, 0x80}, second{0x03, 0x09, 0x55, 0x55}; // of layer 33
  Bytes au; append(au, sei); append(au, second); append(au, f.sps); append(au, f.slice(21, 2)); append(au, f.slice(21, 2));
  assert(picture(au, cfg, p) && p.nalType == h::Cra && !p.idr && p.showFrame);
  Bytes idr; append(idr, f.slice(19)); assert(picture(idr, cfg, p) && p.idr);
  Bytes expected(cfg.hevc.sets.data, cfg.hevc.sets.data + cfg.parameterBytes());
  for (const auto &n : {sei, f.sps, f.slice(21, 2), f.slice(21, 2)}) { expected.insert(expected.end(), {0, 0, 0, 1}); expected.insert(expected.end(), n.begin(), n.end()); }
  Bytes out(au.size() + cfg.parameterBytes());
  assert(normalize(au, out, cfg, true) == expected.size() && !memcmp(out.data(), expected.data(), expected.size()));
  assert(normalize(au, out, cfg, true, true) == expected.size()); // the CRA picture as a BLA picture, in all its slices
  unsigned changed = 0;
  for (size_t i = 0; i < expected.size(); ++i) if (out[i] != expected[i]) { ++changed; assert(expected[i] == 21 << 1 && out[i] == 16 << 1); }
  assert(changed == 2);
  Bytes small(out.size() - 1); assert(!normalize(au, small, cfg, true));
  Bytes none; append(none, f.vps); append(none, f.sps); append(none, sei); assert(!picture(none, cfg, p));
  for (size_t size = 0; size < idr.size(); ++size) assert(!c::accessUnit(idr.data(), uint32_t(size), cfg, p));
  Bytes excessive(sm8750video::nal::MaxAu + 1); assert(!picture(excessive, cfg, p));
  for (size_t bit = 0; bit < au.size() * 8; ++bit) {
    Bytes bytes = au; bytes[bit / 8] ^= 1u << (bit & 7); Bytes room(bytes.size() + cfg.parameterBytes() + 16, 0xa5);
    const uint32_t cap = uint32_t(room.size()) - 16, n = c::normalize(bytes.data(), uint32_t(bytes.size()), room.data(), cap, cfg, true, true);
    assert(n <= cap); for (size_t i = cap; i < room.size(); ++i) assert(room[i] == 0xa5);
  }
}
// H.265 8.1.3: RASL pictures (8, 9) of the first random access picture, of a BLA (16 to 18) or an IDR (19, 20) have no references.
static void entryTests() {
  using h::Admission;
  h::Entry e; assert(e.admit(1) == Admission::Refuse && e.admit(8) == Admission::Refuse);
  const std::pair<uint32_t, Admission> order[] = {{21, Admission::Decode}, {8, Admission::Skip}, {6, Admission::Decode}, {9, Admission::Skip}, {1, Admission::Decode},
    {21, Admission::Decode}, {8, Admission::Decode}, {0, Admission::Decode}, {16, Admission::Decode}, {9, Admission::Skip}, {19, Admission::Decode}, {1, Admission::Decode}};
  for (const auto &step : order) assert(e.admit(step.first) == step.second);
}
int main() {
  formatTests(); colourTests(); setTests(); accessUnitTests(); entryTests();
  std::cout << "HEVC_PASS config_bytes=" << sizeof(c::Config) << "\n";
}
