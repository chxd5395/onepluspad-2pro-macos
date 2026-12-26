// SPDX-License-Identifier: BSD-2-Clause-Patent
// Origin: https://github.com/lenzhang/UniXNU-xiaomipad8pro commit 3365412ecd7bfe63fd7a7c83e309a25c8bec6119
// Copyright (c) 2026 Leo Zhang.
// HEVC: hvcC records, access units and where decoding may begin.
#pragma once
#include "Sm8750VideoCaps.h"
#include "Sm8750VideoNal.h"
namespace sm8750video { namespace hevc {
constexpr uint32_t Vps = 32, SpsType = 33, Pps = 34, Cra = 21, BlaWithLeading = 16;
inline uint32_t type(const uint8_t *unit) { return unit[0] >> 1 & 63; }
// A further layer, such as the second eye of a spatial video. H.265 8.1.1: a decoder of the base layer leaves it out.
inline bool base(const uint8_t *unit, uint32_t n) { return n > 2 && !(unit[0] & 1) && !(unit[1] >> 3); }
// general_level_idc as V4L2_MPEG_VIDEO_HEVC_LEVEL_* counts it.
inline uint32_t level(uint32_t value) {
  switch (value) {
    case 30: return 0; case 60: return 1; case 63: return 2; case 90: return 3; case 93: return 4;
    case 120: return 5; case 123: return 6; case 150: return 7; case 153: return 8; case 156: return 9;
    case 180: return 10; case 183: return 11; default: return 12;
  }
}
struct Sps : nal::Picture { uint32_t profile = 0, tier = 0, level = 0, depth = 0, held = 0, color = nal::Unspecified; };
// The VUI lies behind the coding tools, which only have to be passed.
inline void colour(nal::Bits &b, uint32_t pocBits, Sps &s) {
  for (unsigned i = 0; i < 6; ++i) b.ue(); // block and transform sizes
  if (b.read(1) && b.read(1))
    for (unsigned size = 0; size < 4; ++size) for (unsigned matrix = 0; matrix < 6; matrix += size == 3 ? 3 : 1) {
      if (!b.read(1)) { b.ue(); continue; }
      if (size > 1) b.se();
      for (unsigned i = 0; b.good && i < (size ? 64u : 16u); ++i) b.se();
    }
  b.skip(2);
  if (b.read(1)) { b.skip(8); b.ue(); b.ue(); b.skip(1); } // PCM
  const uint32_t sets = b.ue();
  uint32_t pictures = 0; // of the reference picture set before
  for (uint32_t i = 0; b.good && i < sets && i < 64; ++i) {
    uint32_t kept = 0;
    if (i && b.read(1)) {
      b.skip(1); b.ue();
      for (uint32_t j = 0; b.good && j <= pictures; ++j) if (b.read(1) || b.read(1)) ++kept;
    } else {
      const uint32_t before = b.ue(), after = b.ue();
      if (before > 16 || after > 16) return;
      kept = before + after;
      for (uint32_t j = 0; j < kept; ++j) { b.ue(); b.skip(1); }
    }
    pictures = kept;
  }
  if (b.read(1)) { const uint32_t count = b.ue(); for (uint32_t i = 0; b.good && i < count; ++i) b.skip(pocBits + 1); }
  b.skip(2);
  if (!b.read(1)) return; // no VUI
  if (b.read(1) && b.read(8) == 255) b.skip(32); // aspect ratio
  if (b.read(1)) b.skip(1); // overscan
  if (b.read(1)) s.color = nal::signal(b);
}
inline bool sps(const uint8_t *p, uint32_t n, Sps &s) {
  if (!base(p, n) || type(p) != SpsType) return false;
  nal::Bits b{p + 2, n - 2}; s = Sps{};
  b.skip(4); const uint32_t layers = b.read(3); b.skip(3);
  s.tier = b.read(1); s.profile = b.read(5);
  const uint32_t compatible = b.read(32); b.skip(48); s.level = b.read(8);
  for (uint32_t profile = 1; profile <= 3 && (!s.profile || s.profile > 3); ++profile) if (compatible >> (31 - profile) & 1) s.profile = profile;
  if (!s.profile || s.profile > 3) return false; // Main, Main 10 or Main Still Picture
  const uint32_t present = layers ? b.read(16) : 0;
  for (uint32_t i = 0; i < layers; ++i) { if (present >> (15 - 2 * i) & 1) b.skip(88); if (present >> (14 - 2 * i) & 1) b.skip(8); }
  b.ue(); if (b.ue() != 1) return false; // 4:2:0
  s.codedWidth = b.ue(); s.codedHeight = b.ue();
  uint32_t c[4] = {};
  if (b.read(1)) for (uint32_t &side : c) side = b.ue();
  if (!caps::codedDimensionsSupported(s.codedWidth, s.codedHeight) || !s.crop(c[0], c[1], c[2], c[3]) || !caps::dimensionsSupported(s.width, s.height)) return false;
  s.depth = b.ue() + 8; if ((s.depth != 8 && s.depth != 10) || b.ue() + 8 != s.depth) return false;
  const uint32_t pocBits = b.ue() + 4;
  for (uint32_t i = b.read(1) ? 0 : layers; i <= layers; ++i) { s.held = b.ue() + 1; b.ue(); b.ue(); }
  if (s.held > 16) s.held = 16;
  if (!b.good) return false;
  colour(b, pocBits, s);
  return true;
}
struct Config {
  nal::Sets sets; // every VPS, SPS, then PPS
  uint32_t maxDpb = 0;
  Sps s; // the first: they share one picture
  bool valid() const { return sets.bytes != 0; }
  bool same(const Config &c) const { return sets.same(c.sets); }
  uint32_t parameterBytes() const { return sets.bytes; }
  uint32_t hfiProfile() const { return s.profile == 2 ? 2 : s.profile == 3 ? 1 : 0; }
  uint32_t hfiLevel() const { return level(s.level); }
  uint32_t hfiTier() const { return s.tier; }
};
// ISO/IEC 14496-15 8.3.3.1.
inline bool config(const uint8_t *p, uint32_t n, Config &c) {
  // In place: assigning a new one would put another on the kernel's 16 KiB stack.
  memset(&c, 0, sizeof(c)); c.s.color = nal::Unspecified;
  if (!p || n < 23 || p[0] != 1 || (p[21] & 3) != 3) return false; // lengths of four bytes
  uint32_t count[3] = {};
  const auto parse = [&](uint32_t kind) {
    uint32_t at = 23;
    for (uint32_t i = 0; i < p[22]; ++i) {
      if (n - at < 3) return false;
      const uint32_t array = p[at] & 63, units = nal::be16(p + at + 1); at += 3;
      for (uint32_t j = 0; j < units; ++j) {
        if (n - at < 2 || nal::be16(p + at) > n - at - 2) return false;
        const uint8_t *unit = p + at + 2; const uint32_t bytes = nal::be16(p + at); at += 2 + bytes;
        if (array != kind || !base(unit, bytes)) continue;
        if (kind == SpsType) {
          Sps s;
          if (!sps(unit, bytes, s) || (count[1] && (!s.same(c.s) || s.depth != c.s.depth))) return false;
          if (!count[1]) c.s = s;
          if (s.held > c.maxDpb) c.maxDpb = s.held;
        }
        ++count[kind - Vps];
        if (!c.sets.add(unit, bytes)) return false;
      }
    }
    return count[kind - Vps] != 0;
  };
  if (parse(Vps) && parse(SpsType) && parse(Pps)) return true;
  c.sets.bytes = 0;
  return false;
}
constexpr uint32_t NoPicture = ~0u;
// The type of an access unit's picture, by its first slice; NoPicture if it has none.
inline uint32_t accessUnit(const uint8_t *p, uint32_t n) {
  uint32_t picture = NoPicture;
  const bool whole = nal::each(p, n, [&](const uint8_t *unit, uint32_t bytes) {
    if (picture == NoPicture && base(unit, bytes) && (type(unit) <= 9 || (type(unit) >= 16 && type(unit) <= 21))) picture = type(unit);
  });
  return whole ? picture : NoPicture;
}
// restart (H.265 8.1.3, HandleCraAsBlaFlag): the CRA picture begins a new sequence.
inline uint32_t normalize(const uint8_t *p, uint32_t n, uint8_t *out, uint32_t cap, const Config &c, bool prepend, bool restart = false) {
  const uint32_t bytes = nal::normalize(p, n, out, cap, prepend ? &c.sets : nullptr, base);
  if (!restart) return bytes;
  uint32_t at = prepend ? c.sets.bytes : 0;
  (void)nal::each(p, n, [&](const uint8_t *unit, uint32_t length) {
    if (!base(unit, length)) return;
    if (type(unit) == Cra) out[at + 4] = uint8_t((unit[0] & 0x81) | BlaWithLeading << 1);
    at += 4 + length;
  });
  return bytes;
}
// Where a stream may be entered: at a random access picture. RASL pictures behind it (H.265 8.1.3) refer to pictures from before it.
enum class Admission { Refuse, Decode, Skip };
struct Entry {
  bool open = false, begins = false;
  Admission admit(uint32_t picture) {
    if (picture >= 16) { begins = !open || picture != Cra; open = true; }
    if (!open) return Admission::Refuse;
    return begins && (picture == 8 || picture == 9) ? Admission::Skip : Admission::Decode;
  }
};
} }
