// SPDX-License-Identifier: BSD-2-Clause-Patent
// Origin: https://github.com/lenzhang/UniXNU-xiaomipad8pro commit 3365412ecd7bfe63fd7a7c83e309a25c8bec6119
// Copyright (c) 2026 Leo Zhang.
// What H.264 and HEVC share. The firmware parses the stream and judges it. The host reads only what a session needs before the
// first picture: its size, crop, depth and colour, and how many pictures it holds. It refuses what the video core cannot decode.
#pragma once
#include <stdint.h>
#include <string.h>
namespace sm8750video { namespace nal {
constexpr uint32_t MaxAu = 8u << 20, MaxSets = 4096, Unspecified = 0x14000003; // no signal description, limited range
inline uint32_t be16(const uint8_t *p) { return uint32_t(p[0]) << 8 | p[1]; }
inline uint32_t be32(const uint8_t *p) { return be16(p) << 16 | be16(p + 2); }
// The bits of a NAL unit behind its header, without the emulation prevention bytes.
struct Bits {
  const uint8_t *p; uint32_t n, byte = 0, bit = 0, zeros = 0; bool good = true;
  uint32_t read(unsigned count) {
    if (count > 32) good = false;
    uint32_t value = 0;
    for (unsigned i = 0; good && i < count; ++i) {
      if (!bit && byte < n && zeros >= 2 && p[byte] == 3) { ++byte; zeros = 0; }
      if (byte >= n) { good = false; break; }
      value = value << 1 | (p[byte] >> (7 - bit) & 1);
      if (++bit == 8) { zeros = p[byte] ? 0 : zeros + 1; ++byte; bit = 0; }
    }
    return good ? value : 0;
  }
  void skip(unsigned count) { for (; good && count > 32; count -= 32) read(32); read(count); }
  uint32_t ue() {
    unsigned count = 0;
    while (good && !read(1)) if (++count > 31) good = false;
    return good ? (1u << count) - 1 + read(count) : 0;
  }
  int32_t se() { const uint32_t code = ue(); return code & 1 ? int32_t(code / 2) + 1 : -int32_t(code / 2); }
};
// video_signal_type of both VUIs, as HFI_PROP_SIGNAL_COLOR_INFO has it.
inline uint32_t signal(Bits &b) {
  const uint32_t format = b.read(3), full = b.read(1), described = b.read(1), colour = described ? b.read(24) : 3;
  if (!b.good) return Unspecified;
  return colour | described << 24 | full << 25 | format << 26 | 1u << 29;
}
struct Picture {
  uint32_t codedWidth = 0, codedHeight = 0, width = 0, height = 0, left = 0, top = 0, right = 0, bottom = 0;
  bool crop(uint64_t l, uint64_t r, uint64_t t, uint64_t b) { // in units of two samples, 4:2:0
    if ((l + r) * 2 >= codedWidth || (t + b) * 2 >= codedHeight) return false;
    left = uint32_t(l * 2); right = uint32_t(r * 2); top = uint32_t(t * 2); bottom = uint32_t(b * 2);
    width = codedWidth - left - right; height = codedHeight - top - bottom;
    return true;
  }
  bool same(const Picture &p) const {
    return codedWidth == p.codedWidth && codedHeight == p.codedHeight && left == p.left && top == p.top && right == p.right && bottom == p.bottom;
  }
};
// A record's parameter sets, each behind a start code: the firmware takes all of them with the first picture.
struct Sets {
  uint8_t data[MaxSets] = {}; uint32_t bytes = 0;
  bool add(const uint8_t *p, uint32_t n) {
    if (n > MaxSets - bytes || MaxSets - bytes - n < 4) return false;
    const uint8_t start[4] = {0, 0, 0, 1};
    memcpy(data + bytes, start, 4); memcpy(data + bytes + 4, p, n); bytes += 4 + n;
    return true;
  }
  bool same(const Sets &s) const { return bytes && bytes == s.bytes && !memcmp(data, s.data, bytes); }
};
// Calls unit(p, n) for each NAL unit of an access unit, where each lies behind its length. False if a length leads out of it.
template <class Unit> inline bool each(const uint8_t *p, uint32_t n, Unit unit) {
  if (!p || n > MaxAu) return false;
  for (uint32_t at = 0; at != n;) {
    if (n - at < 4 || be32(p + at) > n - at - 4) return false;
    const uint32_t bytes = be32(p + at);
    if (bytes) unit(p + at + 4, bytes);
    at += 4 + bytes;
  }
  return true;
}
// The access unit with start codes instead of lengths, behind the parameter sets if there are any. 0 if it does not fit.
template <class Keep> inline uint32_t normalize(const uint8_t *p, uint32_t n, uint8_t *out, uint32_t cap, const Sets *sets, Keep keep) {
  uint32_t at = sets ? sets->bytes : 0;
  if (!out || at > cap || n > cap - at || at + n > MaxAu) return 0;
  if (sets) memcpy(out, sets->data, at);
  const bool whole = each(p, n, [&](const uint8_t *unit, uint32_t bytes) {
    if (!keep(unit, bytes)) return;
    const uint8_t start[4] = {0, 0, 0, 1};
    memcpy(out + at, start, 4); memcpy(out + at + 4, unit, bytes); at += 4 + bytes;
  });
  return whole ? at : 0;
}
} }
