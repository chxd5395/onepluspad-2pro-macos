// SPDX-License-Identifier: GPL-2.0-only
// Origin: acidanthera/VoodooInput d897813718c2ef9ad143b6a86240fe52dcb1693e (GPL-2.0-only),
// VoodooInputSimulatorDevice.cpp, Copyright 2018 Alexandre Daoud and Kishor Prins.
// Report 01 is the five-byte report-info header consumed by 26C91.
#pragma once
#include "TrackpadMT.h"

namespace erhaimt {
// Trackpad collection layout adapted from report_descriptor in
// VoodooInputSimulatorDevice.cpp.
// The single switch, feature items and five-slot capacity describe this endpoint.
// USB report 02 has the mouse prefix and a variable-length vendor tail.
// The 3f digitizer and 44 vendor collections identify the MT interface.
constexpr uint8_t kTrackpadDescriptor[] = {
  0x05,1, 0x09,2, 0xa1,1, 0x09,1, 0xa1,0, 0x85,2,
  0x05,9, 0x09,1, 0x15,0, 0x25,1, 0x75,1, 0x95,1, 0x81,2,
  0x75,7, 0x81,1,
  0x05,1, 0x09,0x30, 0x09,0x31, 0x15,0x81, 0x25,0x7f,
  0x75,8, 0x95,2, 0x81,6, 0x95,4, 0x81,1, 0xc0,
  // Feature requests use the mouse interface. The largest is the DB aggregate.
  0x06,0,0xff, 0x15,0, 0x26,0xff,0,
  0x85,1, 0x09,1, 0x95,4, 0xb1,2,
  0x85,2, 0x09,2, 0x95,1, 0xb1,2,
  0x85,0xd1, 0x09,0xd1, 0xb1,2,
  0x85,0xd3, 0x09,0xd3, 0x95,12, 0xb1,2,
  0x85,0xd0, 0x09,0xd0, 0x95,15, 0xb1,2,
  0x85,0xa1, 0x09,0xa1, 0x95,6, 0xb1,2,
  0x85,0xd9, 0x09,0xd9, 0x95,16, 0xb1,2,
  0x85,0xdb, 0x09,0xdb, 0x95,73, 0xb1,2,
  0x85,0x7f, 0x09,0x7f, 0x95,4, 0xb1,2,
  0x85,0xc8, 0x09,0xc8, 0x95,1, 0xb1,2, 0xc0,
  0x05,0x0d, 0x09,5, 0xa1,1, 0x06,0,0xff, 0x09,0x0c, 0x85,0x3f,
  0x15,0, 0x26,0xff,0, 0x95,16, 0x81,0x22, 0xc0,
  0x06,0,0xff, 0x09,0x0c, 0xa1,1, 0x09,0x0c, 0x85,0x44,
  0x95,56, 0x81,0, 0xc0
};

struct Block { const uint8_t *data; unsigned size; };

// The emulated MT2 profile: family 0x81, D3 sensor grid (22 rows, 30 columns),
// D0 region description, A1 region parameters and the opaque 7F page.
// The physical cover contributes its own D9 geometry below.
constexpr uint8_t family[] = {0xd1, 0x81};
constexpr uint8_t sensor[] = {0xd3, 1, 22, 30, 3, 149, 0, 20, 30, 98, 5, 0, 0};
constexpr uint8_t region[] = {0xd0, 2, 1, 0, 20, 1, 0, 30, 0, 2, 20, 2, 1, 14, 2, 0};
constexpr uint8_t params[] = {0xa1, 0, 0, 5, 0, 252, 1};
constexpr uint8_t calibration[] = {0x7f, 0, 0, 0, 0};

struct FeatureReport {
    // DB format version followed by six LE16-size-prefixed reports.
    uint8_t bytes[2 + 6*2 + sizeof(family) + sizeof(sensor) + sizeof(region) +
                  sizeof(params) + 17 + sizeof(calibration)];
    unsigned length;
};

enum class GetResult { success, unknown, shortBuffer };

struct Features {
    uint8_t selector;
    bool enabled;

    static void le16(uint8_t *out, uint16_t value) {
        out[0] = uint8_t(value);
        out[1] = uint8_t(value >> 8);
    }

    static void le32(uint8_t *out, uint32_t value) {
        le16(out, uint16_t(value));
        le16(out + 2, uint16_t(value >> 16));
    }

    // Build direct GET and compound GET from the same blocks. D9 boundaries
    // are left, bottom, right, top. HSTFrameParser converts frame 31's
    // coordinates to (2*x, 2*y+5000) before subtracting the D9 origin.
    unsigned data(uint8_t id, Surface s, FeatureReport &r) const {
        uint8_t geometry[17] = {0xd9};
        le32(geometry + 1, s.width);
        le32(geometry + 5, s.height);
        le16(geometry + 9, s.left());
        le16(geometry + 11, s.bottom());
        le16(geometry + 13, s.right());
        le16(geometry + 15, s.top());
        const Block parts[] = {{family,sizeof(family)}, {sensor,sizeof(sensor)},
                               {region,sizeof(region)}, {params,sizeof(params)},
                               {geometry,sizeof(geometry)}, {calibration,sizeof(calibration)}};
        r.bytes[0] = id;
        unsigned n = 1;
        // 26C91 HIDEventDriverV2::start reads ID 00; getMultitouchReport
        // requests payload length + 1 and copies from offset 1 even for ID 00.
        // C8 is the one-byte profile page in VoodooInputSimulatorDevice::getReport.
        if (id == 0 || id == 2 || id == 0xc8) {
            r.bytes[n++] = id == 0xc8 ? 8 : uint8_t(enabled);
            return n;
        }
        if (id == 0xdb) r.bytes[n++] = 1;
        for (const auto &p : parts) {
            if (id == 0xdb) {
                le16(r.bytes + n, p.size);
                n += 2;
            } else if (id == p.data[0]) {
                n = 0;
            } else continue;
            for (unsigned i = 0; i < p.size; ++i) r.bytes[n++] = p.data[i];
            if (id != 0xdb) return n;
        }
        return id == 0xdb ? n : 0;
    }

    GetResult get(unsigned options, Surface surface, uint64_t capacity, FeatureReport &r) const {
        uint8_t id = uint8_t(options);
        if (id == 1) {
            if (!selector) return GetResult::unknown;
            unsigned payload = data(selector, surface, r) - 1;
            r.bytes[0] = 1;
            r.bytes[1] = selector;
            r.bytes[2] = 0;
            le16(r.bytes + 3, payload);
            r.length = 5;
        } else {
            r.length = data(id, surface, r);
            if (!r.length) return GetResult::unknown;
        }
        return capacity < r.length ? GetResult::shortBuffer : GetResult::success;
    }

    bool set(unsigned options, const uint8_t *p, unsigned n, Surface surface) {
        uint8_t id = uint8_t(options);
        // setMultitouchReport prefixes the ID even for unleashDeviceGated's
        // ID 00 enable. setMTDeviceLeashedState uses ID 02 and one mode byte.
        if (n != 2 || p[0] != id) return false;
        if ((id == 0 || id == 2) && p[1] <= 1) {
            enabled = p[1];
            return true;
        }
        FeatureReport info;
        if (id != 1 || !p[1] || !data(p[1], surface, info)) return false;
        selector = p[1];
        return true;
    }
};

// This object's lifetime follows the HID child. The feature lock protects
// host negotiation; only the UART worker accesses the contact snapshots.
struct Trackpad {
    Features features{0, true};
    erhaiwire::Contacts raw, delivered;
    bool resync;
    bool palmBlocked;

    // A palm can outlive its HID contacts, and a failed lift can leave only the HID contacts down.
    bool occupied() const { return raw.occupied() || delivered.occupied(); }

    // Linux oneplus-pogo-keyboard.c, pogo_kb_rx_sync: only after a malformed frame and a quiet touchpad.
    bool shouldReleaseOnHeartbeat(bool tpRxErr, uint64_t lastTouchMs, uint64_t nowMs) const {
        constexpr uint64_t kHeartbeatReleaseIdleMs = 250;
        return tpRxErr && occupied() && nowMs >= lastTouchMs && nowMs - lastTouchMs >= kHeartbeatReleaseIdleMs;
    }

    template<class Send>
    bool deliver(const erhaiwire::Contacts &next, Send send) {
        resync = !send(delivered, next);
        if (!resync) delivered = next;
        return !resync;
    }

    template<class Send>
    void release(Send send) {
        raw = {};
        palmBlocked = false;
        if (delivered.occupied()) deliver(delivered.released(), send);
        else resync = false;
    }

    template<class Send>
    void publish(const erhaiwire::Contacts &next, Send send) {
        if (resync && delivered.occupied() && !deliver(delivered.released(), send)) return;
        if (palmBlocked) {
            if (!next.occupied()) palmBlocked = false;
            return;
        }
        // Mirror TouchNative.h: a followed finger that turns palm cancels every active touch
        // until all contacts lift; a resting palm that was never followed is ignored.
        for (unsigned i = 0; i < erhaiwire::Contacts::slotCount; ++i) {
            if (next.slots[i].palm() && delivered.slots[i].down()) {
                deliver(delivered.released(), send);
                palmBlocked = next.occupied();
                return;
            }
        }
        erhaiwire::Contacts filtered = next;
        for (auto &s : filtered.slots)
            if (s.palm()) s.flags = 0;
        if (!filtered.occupied() && !delivered.occupied()) return;
        deliver(filtered, send);
    }
};
}
