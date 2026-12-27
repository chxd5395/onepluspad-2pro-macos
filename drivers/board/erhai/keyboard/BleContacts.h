// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "PogoContacts.h"
#include "KeyboardBoard.h"

namespace erhaible {
// OnePlus 22d9:3869, 567-byte BLE report map, touchpad collection at 0x6f.
// Report 3 = ID, five (flags/ID, X LE16, Y LE16) records, scan time LE16,
// contact count and two switches. Each snapshot replaces all former tips.
struct Decoder {
    static constexpr unsigned slots = erhaiwire::Contacts::slotCount;
    static_assert(slots == 5, "KA030 touchpad report requires five slots");
    static constexpr unsigned reportSize = 1 + 5 * slots + 2 + 1 + 1;
    erhaiwire::Contacts state{};
    uint8_t ids[slots]{};
    uint16_t scan = 0;

    // Invalid reports leave the entire decoder unchanged. Read the tip bit
    // independently of count since lifts can also contribute to count.
    bool update(const uint8_t *report, unsigned size) {
        if (!report || size != reportSize || report[0] != 3 || report[28] > slots)
            return false;

        Decoder next{};
        next.state = state.released();
        next.state.buttons = report[29] & 3;
        next.scan = uint16_t(erhaiwire::little16(report + 26));

        // Claim continuing slots before assigning any new fingers. IDs are
        // four-bit values and cannot be used as indices into a five-slot array.
        const uint8_t *pending[slots];
        unsigned seen = 0, live = 0, added = 0;
        for (unsigned i = 0; i < slots; ++i) {
            const uint8_t *p = report + 1 + i * 5;
            if (!(p[0] & 2)) continue;
            const unsigned id = p[0] >> 4;
            if ((seen & (1u << id)) || ++live > report[28] ||
                erhaiwire::little16(p + 1) > erhaiboard::touchpad_x_max ||
                erhaiwire::little16(p + 3) > erhaiboard::touchpad_y_max)
                return false;
            seen |= 1u << id;
            unsigned slot = 0;
            while (slot < slots && !(state.slots[slot].down() && ids[slot] == id))
                ++slot;
            if (slot < slots) next.assign(slot, p);
            else pending[added++] = p;
        }

        // Use previously vacant slots first. Recycle departed fingers' slots
        // only if necessary, so a split into two MT2 reports is uncommon.
        unsigned used = 0;
        for (unsigned pass = 0; pass < 2 && used < added; ++pass) {
            for (unsigned j = 0; j < slots && used < added; ++j) {
                if (next.state.slots[j].down() || (!pass && state.slots[j].down())) continue;
                next.assign(j, pending[used++]);
            }
        }
        *this = next;
        return true;
    }

    // For FrameClock::sampled: between touches the pad may stop or restart its clock.
    uint16_t scanSince(const Decoder &old) const {
        return old.state.occupied() ? uint16_t(scan - old.scan) : 0;
    }

    // An old and a new finger cannot share a physical slot in one MT2
    // report. Publish the intervening lift first, preserving continuing IDs.
    bool releaseReplaced(const Decoder &old, erhaiwire::Contacts &mid) const {
        mid = old.state;
        bool split = false;
        for (unsigned i = 0; i < slots; ++i) {
            if (old.state.slots[i].down() && state.slots[i].down() && old.ids[i] != ids[i]) {
                mid.slots[i].flags = 0;
                split = true;
            }
        }
        return split;
    }

private:
    void assign(unsigned slot, const uint8_t *p) {
        ids[slot] = p[0] >> 4;
        state.slots[slot] = {uint16_t(erhaiwire::little16(p + 1)),
                             uint16_t(erhaiwire::little16(p + 3)), uint8_t(p[0] & 3)};
    }
};
}
