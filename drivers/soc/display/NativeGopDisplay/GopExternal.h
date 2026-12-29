// SPDX-License-Identifier: BSD-2-Clause-Patent
// The display on the USB-C port (Sm8750DpClient.h) as IOMobileFramebuffer wants it told.
#pragma once
#include <Sm8750DpClient.h>
#include "../Sm8750Dpu/Sm8750DpuFlipClient.h"

namespace gopexternal {

// Published while nothing is plugged in.
inline Sm8750DpDisplay nothing(uint32_t firstTimingId)
{
    Sm8750DpDisplay d;
    d.count = 1;
    d.modes[0] = {{1920, 88, 44, 148, 1080, 4, 5, 36, 148500, false, false}, firstTimingId, 60u << 16};   // CTA-861's 1080p60
    return d;
}

inline const Sm8750DpDisplay::Mode *findMode(const Sm8750DpDisplay &d, uint32_t id)
{
    for (uint32_t i = 0; i < d.count; ++i)
        if (d.modes[i].id == id) return &d.modes[i];
    return nullptr;
}

constexpr uint32_t hertz(const Sm8750DpDisplay::Mode &m) { return (m.refresh + 0x8000) >> 16; }

// EDID's word for the vendor's three letters.
constexpr uint32_t vendorNumber(const char (&v)[4]) { return (v[0] & 31u) << 10 | (v[1] & 31u) << 5 | (v[2] & 31u); }

// The largest picture of any mode: what a frame's source may measure.
struct Size {
    uint32_t width = 0, height = 0;
};
inline Size largest(const Sm8750DpDisplay &d)
{
    Size s;
    for (uint32_t i = 0; i < d.count; ++i) {
        if (d.modes[i].timing.width > s.width) s.width = d.modes[i].timing.width;
        if (d.modes[i].timing.height > s.height) s.height = d.modes[i].timing.height;
    }
    return s;
}

// WindowServer keeps a display's arrangement and mode under its UUID; Apple's drivers too make it of the EDID's identity.
inline void uuid(const Sm8750DpDisplay &d, char (&out)[37])
{
    const uint32_t vendor = vendorNumber(d.vendor), size = uint32_t(d.widthMm) << 16 | d.heightMm;
    const uint32_t words[4] = {vendor << 16 | d.product, d.serial, uint32_t(d.week) << 24 | uint32_t(d.year) << 8, size};
    char *c = out;
    for (unsigned i = 0; i < 32; ++i) {
        if (i == 8 || i == 12 || i == 16 || i == 20) *c++ = '-';
        *c++ = "0123456789ABCDEF"[words[i / 8] >> (28 - 4 * (i % 8)) & 15];
    }
    *c = 0;
}

}  // namespace gopexternal
