// SPDX-License-Identifier: GPL-2.0-only
// Origin: acidanthera/VoodooInput d897813718c2ef9ad143b6a86240fe52dcb1693e (GPL-2.0-only).
// Copyright 2018 Alexandre Daoud and Kishor Prins (emulated contact fields).
// USB MT2 layout: Linux v6.17 drivers/hid/hid-magicmouse.c, GPL-2.0-or-later,
// e5f0a698b34ed76002dc5cff3804a61c80233a7a.
#pragma once
#include "PogoContacts.h"
#include "KeyboardBoard.h"

namespace erhaimt {
struct Surface {
    int maxX, maxY;
    unsigned width, height; // hundredths of a millimetre
    static constexpr unsigned hundredthsOfMillimetre(unsigned counts, unsigned countsPerMM) {
        return (100 * counts + countsPerMM / 2) / countsPerMM;
    }
    constexpr int left() const { return -2 * (maxX / 2); }
    constexpr int right() const { return 2 * (maxX - maxX / 2); }
    // HSTFrameParser::unpackFrame31Contact maps signed Y to 2*Y + 5000.
    constexpr int bottom() const { return 5000 - 2 * (maxY - maxY / 2); }
    constexpr int top() const { return 5000 + 2 * (maxY / 2); }
    static int centered(unsigned raw, int maximum) {
        return int(raw > unsigned(maximum) ? unsigned(maximum) : raw) - maximum / 2;
    }
};

static_assert(erhaiboard::touchpad_counts_per_mm > 0, "Missing touchpad resolution");
constexpr Surface surface = {
    erhaiboard::touchpad_x_max, erhaiboard::touchpad_y_max,
    Surface::hundredthsOfMillimetre(erhaiboard::touchpad_x_max, erhaiboard::touchpad_counts_per_mm),
    Surface::hundredthsOfMillimetre(erhaiboard::touchpad_y_max, erhaiboard::touchpad_counts_per_mm)
};
// Frame 31 centres X, and centres and reverses Y, before packing signed 13-bit coordinates.
static_assert(surface.maxX > 0 && surface.maxX / 2 <= 4096 && surface.maxX - surface.maxX / 2 <= 4095,
              "X exceeds frame 31");
static_assert(surface.maxY > 0 && surface.maxY / 2 <= 4095 && surface.maxY - surface.maxY / 2 <= 4096,
              "Y exceeds frame 31");
static_assert(surface.left() >= -32768 && surface.bottom() >= -32768 &&
              surface.right() <= 32767 && surface.top() <= 32767, "D9 bounds exceed int16_t");

// VoodooInputTransducer.h defines thumb=1 through little=5. The cover only has
// slots; assign index first and keep the assigned identity for the whole path.
constexpr uint8_t fingerIdentity[erhaiwire::Contacts::slotCount] = {2, 3, 4, 5, 1};

struct InputReport {
    uint8_t bytes[12 + 9 * erhaiwire::Contacts::slotCount];
    unsigned length;

    void encode(const erhaiwire::Contacts &last, const erhaiwire::Contacts &now,
                Surface surface, uint64_t elapsed) {
        bytes[0] = 2;
        bytes[1] = bool(now.buttons & 3);
        for (unsigned i = 2; i < 7; ++i) bytes[i] = 0;
        bytes[7] = now.occupied() ? 3 : 2;
        bytes[8] = 0x31;
        // The 31 header carries the mechanical switch. Bit 2 would request
        // host click synthesis from force, which the cover does not measure.
        bytes[9] = uint8_t(elapsed << 3) | bytes[1];
        bytes[10] = uint8_t(elapsed >> 5);
        bytes[11] = uint8_t(elapsed >> 13);
        length = 12;
        for (unsigned i = 0; i < erhaiwire::Contacts::slotCount; ++i) {
            const auto &s = now.slots[i];
            bool down = s.down(), wasDown = last.slots[i].down();
            if (!down && !wasDown) continue;
            unsigned x = Surface::centered(s.x, surface.maxX) & 0x1fff;
            unsigned y = -Surface::centered(s.y, surface.maxY) & 0x1fff;
            unsigned phase = down ? (wasDown ? 4 : 3) : 7;
            uint8_t *record = bytes + length;
            record[0] = uint8_t(x);
            record[1] = uint8_t((x >> 8) | (y << 5));
            record[2] = uint8_t(y >> 3);
            record[3] = uint8_t((y >> 11) | (fingerIdentity[i] << 2) | (phase << 5));
            // VoodooInputSimulatorDevice::constructReportGated's no-pressure sample
            // supplies major/minor, size and pressure when UART only reports XY.
            record[4] = record[5] = down ? 20 : 0;
            record[6] = down ? 10 : 0;
            record[7] = down ? 5 : 0;
            record[8] = 0x80 | (i + 1);
            length += 9;
        }
    }
};

// When the pad took a frame: macOS takes a finger's speed from these times. Strictly rising, as
// Contacts::update can split one packet into two frames.
struct FrameClock {
    bool started = false;
    uint64_t lastMs = 0, readMs = 0;
    int64_t ahead = 0;   // of the time of reading, in 100 us

    void reset() { *this = {}; }

    // Bluetooth hands over several frames at once, each with the pad's own scan time, in 100 us.
    // `passed` is that time since the touch's last frame, 0 for its first. Linux
    // hid-multitouch.c mt_compute_timestamp adds it up the same way, and starts anew after 1 s.
    void sampled(uint64_t nowMs, uint16_t passed) {
        const uint64_t gap = nowMs - readMs;
        if (passed && gap < 1000) ahead += passed - int64_t(10 * gap);
        else ahead = lastMs > nowMs ? int64_t(10 * (lastMs - nowMs)) : 0;
        readMs = nowMs;
    }

    uint64_t next(uint64_t nowMs) {
        const uint64_t ms = uint64_t(int64_t(10 * nowMs) + ahead) / 10;
        lastMs = started && ms <= lastMs ? lastMs + 1 : ms;
        started = true;
        return lastMs;
    }
};

// Linux drivers/input/keyboard/oneplus-pogo-keyboard.c (pogo_kb_rx_sync):
// release stuck contacts on a 1 s heartbeat only after a malformed UART frame (tp_rx_err)
// once touchpad packets have stopped arriving for at least 250 ms.
constexpr uint64_t kHeartbeatReleaseIdleMs = 250;

inline bool shouldReleaseOnHeartbeat(const erhaiwire::Contacts &delivered,
                                     bool tpRxErr, uint64_t lastTouchMs, uint64_t nowMs) {
    if (!delivered.occupied() || !tpRxErr) return false;
    return nowMs >= lastTouchMs && nowMs - lastTouchMs >= kHeartbeatReleaseIdleMs;
}
}
