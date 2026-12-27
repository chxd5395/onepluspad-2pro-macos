// SPDX-License-Identifier: GPL-2.0-only
#include "BleContacts.h"
#include "TrackpadFeatures.h"
#include <cassert>
#include <cstdio>

using erhaible::Decoder;
using erhaiwire::Contacts;

namespace {
struct Frame {
    uint8_t bytes[30] = {3};

    void point(unsigned index, unsigned id, unsigned x, unsigned y, unsigned flags = 3) {
        assert(index < 5 && id < 16);
        auto *p = bytes + 1 + 5 * index;
        p[0] = uint8_t((id << 4) | flags);
        p[1] = uint8_t(x);
        p[2] = uint8_t(x >> 8);
        p[3] = uint8_t(y);
        p[4] = uint8_t(y >> 8);
        ++bytes[28];
    }
};

void same(const Decoder &a, const Decoder &b) {
    assert(a.state.buttons == b.state.buttons);
    for (unsigned i = 0; i < 5; ++i) {
        const auto &x = a.state.slots[i];
        const auto &y = b.state.slots[i];
        assert(a.ids[i] == b.ids[i] && x.flags == y.flags && x.x == y.x && x.y == y.y);
    }
}

void malformed() {
    Frame valid;
    valid.point(0, 15, 2764, 1630);
    valid.bytes[29] = 1;
    Decoder d{};
    assert(d.update(valid.bytes, 30));
    const auto initial = d;
    assert(!d.update(nullptr, 30));
    for (unsigned i = 0; i <= 64; ++i) {
        if (i != 30) assert(!d.update(valid.bytes, i));
    }
    for (unsigned i = 0; i < 256; ++i) {
        Frame f = valid;
        f.bytes[0] = uint8_t(i);
        if (i != 3) assert(!d.update(f.bytes, 30));
    }
    Frame dup;
    dup.point(0, 9, 500, 400);
    dup.point(2, 9, 600, 490);
    assert(!d.update(dup.bytes, 30));
    Frame f;
    f.point(0, 1, 0, 0);
    f.point(1, 2, 2765, 1630);
    assert(!d.update(f.bytes, 30));
    f.point(1, 2, 2764, 1631);
    assert(!d.update(f.bytes, 30));
    f.point(1, 2, 2764, 1630);
    f.bytes[28] = 6;
    assert(!d.update(f.bytes, 30));
    f.bytes[28] = 1;
    assert(!d.update(f.bytes, 30));
    same(d, initial);
}

void liftsAndButtons() {
    Frame f;
    f.point(3, 0, 512, 999);
    f.point(4, 15, 2764, 1630);
    f.bytes[26] = f.bytes[27] = 0xff; // Scan time can wrap between reports.
    Decoder d{};
    assert(d.update(f.bytes, 30));
    Frame lifted;
    lifted.point(0, 15, 113, 305);
    lifted.point(1, 0, 0xffff, 0xffff, 1); // Ignore coordinates on tip-up.
    lifted.bytes[29] = 0xfe; // Padding must never become extra buttons.
    assert(d.update(lifted.bytes, 30));
    assert(!d.state.slots[0].down() && d.state.slots[0].x == 512);
    assert(d.state.slots[1].down() && d.state.slots[1].x == 113 && d.state.slots[1].y == 305);
    assert(d.state.buttons == 2);
    Frame buttons;
    buttons.bytes[29] = 3;
    assert(d.update(buttons.bytes, 30));
    assert(!d.state.slots[1].down() && d.state.buttons == 3);
    Frame empty;
    assert(d.update(empty.bytes, 30) && !d.state.occupied());
}

void replacement() {
    Frame f, g;
    for (unsigned i = 0; i < 5; ++i) {
        f.point(i, i, 100 + i, 200);
        g.point(i, i == 0 ? 9 : 5 - i, 300 + i, 400);
    }
    f.bytes[29] = 1;
    Decoder old{};
    assert(old.update(f.bytes, 30));
    auto next = old;
    assert(next.update(g.bytes, 30));
    Contacts mid;
    assert(next.releaseReplaced(old, mid));
    assert(!mid.slots[0].down() && mid.slots[0].x == 100 && mid.buttons == 1);
    assert(next.ids[0] == 9 && next.state.slots[0].x == 300);
    for (unsigned i = 1; i < 5; ++i) {
        assert(next.ids[i] == i && mid.slots[i].down() && next.state.slots[i].x == 305 - i);
    }
    erhaimt::InputReport r;
    r.encode(old.state, mid, erhaimt::surface, 12);
    assert(r.length == 57 && r.bytes[8] == 0x31 && r.bytes[1] == 1);
    assert((r.bytes[15] >> 5) == 7 && (r.bytes[24] >> 5) == 4);
    r.encode(mid, next.state, erhaimt::surface, 13);
    assert(r.length == 57 && r.bytes[1] == 0);
    assert((r.bytes[15] >> 5) == 3 && (r.bytes[24] >> 5) == 4);
}

void palmsAndDisconnect() {
    Decoder d{};
    erhaimt::Trackpad pad{};
    unsigned sent = 0;
    auto send = [&](const Contacts &, const Contacts &) { ++sent; return true; };
    Frame finger, palm, empty;
    finger.point(0, 14, 100, 100);
    palm.point(1, 14, 100, 100, 2);
    auto feed = [&](const Frame &f) {
        assert(d.update(f.bytes, 30));
        pad.publish(d.state, send);
    };
    feed(finger);
    assert(pad.delivered.occupied() && sent == 1);
    feed(palm);
    assert(d.state.slots[0].palm() && pad.palmBlocked && !pad.delivered.occupied() && sent == 2);
    feed(finger);
    assert(!pad.delivered.occupied() && sent == 2);
    feed(empty);
    feed(finger);
    assert(!pad.palmBlocked && pad.delivered.occupied() && sent == 3);
    pad.release(send);
    d = {};
    assert(sent == 4 && !pad.delivered.occupied() && !d.state.occupied());
}

// Exercise every possible 4-bit ID subset with up to five contacts, alternating
// wire order and unrelated predecessors to force full and partial slot reuse.
void subsets() {
    Decoder d{};
    unsigned total = 0;
    for (unsigned m = 0; m < 65536; ++m) {
        const unsigned mask = (m * 40503u) & 0xffffu;
        if (__builtin_popcount(mask) > 5) continue;
        ++total;
        Frame f;
        for (unsigned k = 0; k < 16; ++k) {
            unsigned id = (m & 1) ? k : 15 - k;
            if (mask & (1u << id)) f.point(f.bytes[28], id, 100 + id, 1000 + id);
        }
        auto next = d;
        assert(next.update(f.bytes, 30));
        Contacts mid;
        bool split = next.releaseReplaced(d, mid);
        unsigned actual = 0, oldMask = 0;
        for (unsigned i = 0; i < 5; ++i) {
            const auto &now = next.state.slots[i];
            if (d.state.slots[i].down()) {
                oldMask |= 1u << d.ids[i];
                if (mask & (1u << d.ids[i])) assert(now.down() && d.ids[i] == next.ids[i]);
                if (now.down() && d.ids[i] != next.ids[i]) assert(split && !mid.slots[i].down());
            }
            if (!now.down()) continue;
            unsigned id = next.ids[i];
            assert(id < 16 && !(actual & (1u << id)));
            assert(now.x == 100 + id && now.y == 1000 + id);
            actual |= 1u << id;
        }
        assert(actual == mask);
        assert(split == (__builtin_popcount(oldMask | mask) > 5));
        d = next;
    }
    assert(total == 6885);
}

// The pad samples every 8 ms; its frames are read as they come over the radio.
void frameTimes() {
    Decoder d{};
    erhaimt::FrameClock clock{};
    uint16_t scan = 65000;   // wraps within the touch
    auto read = [&](uint64_t now, unsigned passed, bool down = true) {
        Frame f;
        if (down) f.point(0, 1, 100, 100);
        scan = uint16_t(scan + passed);
        f.bytes[26] = uint8_t(scan);
        f.bytes[27] = uint8_t(scan >> 8);
        auto next = d;
        assert(next.update(f.bytes, 30));
        clock.sampled(now, next.scanSince(d));
        d = next;
        return clock.next(now);
    };
    uint64_t last = read(500, 0);
    assert(last == 500);
    for (unsigned i = 1; i <= 30; ++i) {   // three at a time
        const uint64_t at = read(500 + 24 * ((i + 2) / 3), 80);
        assert(at == last + 8);
        last = at;
    }
    assert(clock.next(740) == 741);        // a frame split in two
    assert(read(748, 80, false) == 748);   // the lift
    // The next touch, sooner than its clock says, and one after a pause within the touch.
    assert(read(800, 50000) == 800 && read(801, 80) == 808 && read(3000, 21920) == 3000);
    // A clock that stands still leaves the times of reading.
    assert(read(3008, 0) == 3008 && read(3016, 0) == 3016 && read(3016, 0) == 3017);
    // Never back in time.
    assert(read(3016, 80) == 3024 && read(3017, 0, false) == 3025 && read(3018, 80) == 3026);
}
}

int main() {
    frameTimes();
    malformed();
    liftsAndButtons();
    replacement();
    palmsAndDisconnect();
    subsets();
    std::puts("BLE contacts passed (6885 ID sets, slot reuse, MT2, lifts, switches, palms, invalid frames)");
}
