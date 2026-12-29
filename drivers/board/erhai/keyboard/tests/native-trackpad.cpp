// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../TrackpadFeatures.h"
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>

using erhaiwire::Contacts;
using namespace erhaimt;
constexpr auto &cover = erhaimt::surface;
constexpr int midX = cover.maxX / 2, midY = cover.maxY / 2;

// Read the little-endian bit stream independently of the byte-oriented encoder.
static unsigned bits(const uint8_t *p, unsigned first, unsigned width) {
    unsigned value = 0;
    for (unsigned i = 0; i < width; ++i) {
        unsigned bit = first + i;
        value |= ((p[bit / 8] >> (bit % 8)) & 1u) << i;
    }
    return value;
}
static int signed13(unsigned v) { return (int(v) ^ 4096) - 4096; }
struct Finger { int x, y; unsigned state, id; };
static std::vector<Finger> decode(const InputReport &r, unsigned count, unsigned ms, bool click) {
    assert(r.length == 12 + 9 * count && r.bytes[0] == 2 && r.bytes[1] == click);
    for (unsigned i = 2; i < 7; ++i) assert(!r.bytes[i]);
    assert(r.bytes[8] == 0x31 && bits(r.bytes + 9, 0, 3) == unsigned(click));
    assert(bits(r.bytes + 9, 3, 21) == (ms & 0x1fffff));
    std::vector<Finger> fingers;
    bool active = click;
    for (unsigned n = 12; n < r.length; n += 9) {
        const uint8_t *p = r.bytes + n;
        Finger f = {signed13(bits(p, 0, 13)), signed13(bits(p, 13, 13)),
                    bits(p, 29, 3), bits(p, 64, 4)};
        assert(f.id >= 1 && f.id <= 5);
        assert(bits(p, 26, 3) == fingerIdentity[f.id - 1] && bits(p, 68, 4) == 8);
        assert(f.state == 3 || f.state == 4 || f.state == 7);
        bool down = f.state != 7;
        active |= down;
        assert(p[4] == (down ? 20 : 0) && p[5] == p[4]);
        assert(p[6] == (down ? 10 : 0) && p[7] == (down ? 5 : 0));
        fingers.push_back(f);
    }
    assert(r.bytes[7] == (active ? 3 : 2));
    return fingers;
}

static void input() {
    Contacts raw{}, last{};
    unsigned ms = 0x1ffffe;
    std::vector<InputReport> frames;
    auto feed = [&](std::vector<uint8_t> p) {
        frames.clear();
        return raw.update(p.data(), p.size(), [&](const Contacts &now) {
            InputReport r{};
            r.encode(last, now, cover, ms);
            frames.push_back(r);
            last = now;
        });
    };
    assert(feed({0,2}));
    decode(frames.at(0), 0, ms, true);
    for (unsigned i = 0; i < 5; ++i) {
        ++ms;
        assert(feed({uint8_t(16*i+3),uint8_t(i),0,uint8_t(i*2),0,0xab,0xcd,1,0}));
        assert(frames.size() == 1 && raw.slots[i].flags == 3);
        auto fingers = decode(frames[0], i+1, ms, false);
        for (unsigned j = 0; j <= i; ++j) {
            assert(fingers[j].id == j+1 && fingers[j].state == (i == j ? 3u : 4u));
            assert(fingers[j].x == int(j)-midX && fingers[j].y == midY-int(2*j));
        }
    }
    // Release, reuse and move slot 1 in one packet (other slots stay down).
    assert(feed({0x10,0xff,0xff,0xff,0xff, 0x12,10,0,9,0, 0x12,15,0,12,0,3,2}));
    assert(frames.size() == 2);
    auto old = decode(frames[0], 5, ms, true)[1];
    auto fresh = decode(frames[1], 5, ms, true)[1];
    assert(old.state == 7 && old.id == 2 && old.x == 1-midX && old.y == midY-2);
    assert(fresh.state == 3 && fresh.id == 2 && fresh.x == 15-midX && fresh.y == midY-12);
    // A final move preceding an up in the same packet supplies its stop position.
    assert(feed({0x12,60,0,70,0, 0x10,0,0,0,0,2,0}));
    auto finalPoint = decode(frames.at(0),5,ms,false)[1];
    assert(finalPoint.state == 7 && finalPoint.x == 60-midX && finalPoint.y == midY-70);
    assert(feed({0x12,15,0,12,0,1,0}));
    const int xs[] = {0, cover.maxX, 65535};
    const int ys[] = {0, cover.maxY, 65535};
    for (int x : xs) for (int y : ys) {
        assert(feed({2,uint8_t(x),uint8_t(x >> 8),uint8_t(y),uint8_t(y >> 8),1,0}));
        auto f = decode(frames[0],5,ms,false)[0];
        assert(f.x == std::min(x, cover.maxX) - midX && f.y == midY - std::min(y, cover.maxY));
    }
    assert(!feed({}) && !feed({1}) && !feed({2,0,0,0,1,0}));
    assert(!feed(std::vector<uint8_t>(32,6)) && frames.empty());
    InputReport released{};
    released.encode(last, last.released(), cover, ++ms);
    auto stopped = decode(released,5,ms,false);
    for (const auto &f : stopped) assert(f.state == 7);
    assert(stopped.front().x == cover.maxX-midX && stopped.front().y == midY-cover.maxY);
}

static void features() {
    Features state = {0,true};
    FeatureReport r{}, db{};
    auto get = [&](unsigned id, unsigned cap) { return state.get(id,cover,cap,r); };
    auto set = [&](unsigned id, std::initializer_list<uint8_t> bytes) {
        return state.set(id,bytes.begin(),bytes.size(),cover);
    };
    using R = GetResult;
    assert(get(1,5) == R::unknown);
    assert(get(0,2) == R::success && r.bytes[0] == 0 && r.bytes[1] == 1);
    assert(get(0,1) == R::shortBuffer);
    assert(get(0xdb,74) == R::success && r.length == 74 && r.bytes[1] == 1);
    db = r;
    unsigned offset = 2;
    const unsigned ids[] = {0xd1,0xd3,0xd0,0xa1,0xd9,0x7f,0xc8,2,0xdb};
    const unsigned sizes[] = {2,13,16,7,17,5,2,2,74};
    for (unsigned i = 0; i < 9; ++i) {
        uint8_t id = ids[i];
        assert(set(0xb001,{1,id}));
        assert(get(1,4) == R::shortBuffer && get(0xa001,5) == R::success);
        assert(r.length == 5 && r.bytes[0] == 1 && r.bytes[1] == id && !r.bytes[2]);
        assert(bits(r.bytes+3,0,16)+1 == sizes[i]);
        assert(get(id,sizes[i]-1) == R::shortBuffer);
        assert(get(id,100) == R::success && r.length == sizes[i] && r.bytes[0] == id);
        if (i < 6) {
            assert(bits(db.bytes + offset,0,16) == r.length);
            offset += 2;
            assert(offset + r.length <= db.length && !memcmp(db.bytes+offset,r.bytes,r.length));
            offset += r.length;
        }
        if (id == 0xd1) assert(r.bytes[1] == 0x81);
        if (id == 0xd9) {
            assert(bits(r.bytes + 1,0,32)==cover.width && bits(r.bytes + 5,0,32)==cover.height);
            const int bounds[] = {-2*midX,5000+2*(midY-cover.maxY),2*(cover.maxX-midX),5000+2*midY};
            for (int j=0;j<4;++j) assert(int16_t(bits(r.bytes+9+2*j,0,16))==bounds[j]);
        }
    }
    assert(offset == db.length);
    for (unsigned id=0;id<256;++id) {
        if (id<2 || std::find(std::begin(ids),std::end(ids),id)!=std::end(ids)) continue;
        assert(get(id,100) == R::unknown && !set(1,{1,uint8_t(id)}));
    }
    assert(!set(1,{}) && !set(1,{0xd9}) && !set(1,{2,0xd9}));
    assert(!set(1,{1,0xd9,0}) && !set(1,{1,1}) && !set(0xd9,{0xd9,0}));
    assert(get(1,5)==R::success && r.bytes[1]==0xdb);
    assert(!set(2,{2,2}) && !set(2,{1,0}) && !set(2,{0}));
    assert(set(2,{2,0}) && get(2,2)==R::success && !r.bytes[1]);
    assert(!set(0,{0}) && !set(0,{1}) && !set(0,{0,2}));
    assert(get(0,2)==R::success && !r.bytes[1]);
    assert(set(0,{0,1}) && get(2,2)==R::success && r.bytes[1]);
    assert(set(0,{0,0}) && get(0,2)==R::success && !r.bytes[1]);

    // A D9 dimension larger than 64 Ki units must survive all four bytes.
    Surface wide = cover;
    wide.width = 0x123456;
    wide.height = 0xabcdef;
    assert(state.get(0xd9, wide, 17, r) == R::success);
    assert(bits(r.bytes + 1,0,32)==wide.width && bits(r.bytes + 5,0,32)==wide.height);
}

// Exercise the report 31 decoder and the negotiated D9 rectangle together.
// HSTFrameParser doubles signed report coordinates and biases Y by 5000.
static void surfaceCorners() {
    Features features{};
    FeatureReport descriptor{};
    assert(features.get(0xd9, cover, 17, descriptor) == GetResult::success);
    auto bound = [&](unsigned index) {
        return int16_t(bits(descriptor.bytes + 9 + 2 * index, 0, 16));
    };
    for (int x : {0, cover.maxX}) for (int y : {0, cover.maxY}) {
        Contacts previous{}, current{};
        current.slots[0] = {uint16_t(x), uint16_t(y), 2};
        InputReport report{};
        report.encode(previous, current, cover, 0);
        auto finger = decode(report, 1, 0, false).at(0);
        assert(2 * finger.x == bound(x ? 2 : 0));
        assert(2 * finger.y + 5000 == bound(y ? 1 : 3));
    }
}

static void descriptor() {
    unsigned depth=0, page=0, usage=0, size=0, count=0, id=0;
    unsigned app=0, inputBits[256]={}, featureBits[256]={};
    const unsigned usages[] = {0x10002,0xd0005,0xff00000c};
    const auto &d = kTrackpadDescriptor;
    for (unsigned i=0; i<sizeof(d);) {
        unsigned tag=d[i++], n=tag&3, value=0;
        if (n==3) n=4;
        assert(i+n <= sizeof(d));
        for(unsigned j=0;j<n;++j) value |= unsigned(d[i++]) << (8*j);
        switch (tag & ~3u) {
        case 0x04: page=value; break;
        case 0x08: usage=value; break;
        case 0xa0:
            if (!depth) {assert(app<3 && value==1 && usages[app++]==(page<<16 | usage));}
            ++depth; break;
        case 0xc0: assert(depth); --depth; break;
        case 0x74: size=value; break;
        case 0x94: count=value; break;
        case 0x84: id=value; break;
        case 0x80: inputBits[id]+=size*count; break;
        case 0xb0: featureBits[id]+=size*count; break;
        }
    }
    Features state{0,true};
    FeatureReport report{};
    const uint8_t select[] = {1,0xdb};
    assert(state.set(1,select,sizeof(select),cover));
    for (unsigned page=1; page<256; ++page) {
        if (!featureBits[page]) {
            assert(state.get(page,cover,sizeof(report.bytes),report) == GetResult::unknown);
            continue;
        }
        assert(state.get(page,cover,sizeof(report.bytes),report) == GetResult::success);
        assert((report.length-1)*8 == featureBits[page] && report.bytes[0] == page);
    }
    assert(!depth && app==3 && inputBits[2]==7*8 && inputBits[0x3f]==16*8);
    assert(1+inputBits[0x44]/8 >= 57 && 1+featureBits[0xdb]/8 == 74);
}
static void lifecycle() {
    Trackpad input{};
    auto &host = input.features;
    const uint8_t select[] = {1,0xdb}, disable[] = {2,0};
    unsigned calls = 0;
    bool success = false;
    auto send = [&](const Contacts &, const Contacts &) { ++calls; return success; };
    Contacts contact{};
    contact.slots[0] = {20,40,3};
    contact.buttons = 1;
    input.publish(contact,send);  // Initial down failed. No path needs a stop.
    assert(calls == 1 && input.resync && !input.delivered.occupied());
    success = true;
    input.publish(contact,send);
    assert(calls == 2 && !input.resync && input.delivered.occupied());

    assert(host.set(1,select,sizeof(select),cover) && host.set(2,disable,sizeof(disable),cover));
    input.raw = contact;
    success = false;
    input.release(send);  // Sleep or MCU restart with the HID child still attached.
    assert(calls == 3 && !input.raw.occupied() && input.delivered.occupied() && input.resync);
    input.publish(contact,send);  // Failed release blocks the following contact.
    assert(calls == 4 && input.resync);
    FeatureReport r{};
    assert(host.get(1,cover,5,r) == GetResult::success && r.bytes[1] == 0xdb);
    assert(host.get(2,cover,2,r) == GetResult::success && r.bytes[1] == 0);
    success = true;
    input.release(send);
    input.release(send);
    assert(calls == 5 && !input.resync && !input.delivered.occupied());
    assert(host.get(0,cover,2,r) == GetResult::success && r.bytes[1] == 0);

    const uint8_t enable[] = {2,1};
    assert(host.set(2,enable,sizeof(enable),cover));
    input.publish(contact,send);
    success = false;
    input.publish(contact.released(),send);
    std::vector<bool> recovery;
    input.publish(contact,[&](const Contacts &last, const Contacts &now) {
        assert(last.occupied() != now.occupied());
        recovery.push_back(now.occupied());
        return true;
    });
    assert((recovery == std::vector<bool>{false,true}));
    assert(input.delivered.occupied() && !input.resync);
}

static void clockAndHeartbeat() {
    // FrameClock guarantees strictly increasing timestamps across split frames in the same millisecond
    // and never moves backward, while catching up cleanly once real elapsed time advances.
    FrameClock clk{};
    assert(clk.next(0) == 0);
    assert(clk.next(0) == 1);      // same-ms split frame gets +1 ms
    assert(clk.next(0) == 2);
    assert(clk.next(10) == 10);    // real clock catches up without drift
    assert(clk.next(9) == 11);     // non-monotonic source never steps backward
    clk.reset();
    assert(clk.next(5) == 5);

    // Ten frames read together after a pause keep a scan interval between them; the lead is gone within half a second.
    clk.reset();
    clk.paced(1000);
    uint64_t time = clk.next(1000);
    for (unsigned i = 0; i < 10; ++i) {
        clk.paced(1075);
        const uint64_t at = clk.next(1075);
        assert(at == (i ? time + 7 : 1075));
        time = at;
    }
    for (unsigned i = 1; i <= 63; ++i) {
        clk.paced(1075 + 8 * i);
        const uint64_t at = clk.next(1075 + 8 * i);
        assert(at - time >= 7 && at - time <= 8);
        time = at;
    }
    assert(time == 1075 + 8 * 63);

    // Split packet from Contacts::update through FrameClock produces strictly increasing MT2 timestamps.
    Contacts raw{}, last{};
    raw.slots[0] = {100, 100, 2};
    last = raw;
    clk.reset();
    std::vector<unsigned> timestamps;
    const std::vector<uint8_t> split = {0x00,0,0,0,0, 0x02,120,0,130,0, 2,0};
    assert(raw.update(split.data(), split.size(), [&](const Contacts &now) {
        InputReport r{};
        const uint64_t ts = clk.next(42);
        r.encode(last, now, cover, ts);
        timestamps.push_back(bits(r.bytes + 9, 3, 21));
        last = now;
    }));
    assert(timestamps.size() == 2 && timestamps[0] == 42 && timestamps[1] == 43);

    // Linux oneplus-pogo-keyboard.c heartbeat rule: never release routine pauses without tp_rx_err;
    // after a UART error, release stuck contacts once touchpad packets stop for >= 250 ms.
    Trackpad pad{};
    assert(!pad.shouldReleaseOnHeartbeat(true, 1000, 5000));  // nothing occupied
    auto &active = pad.delivered;
    active.slots[0] = {500, 500, 3};
    active.slots[1] = {700, 500, 3};
    active.slots[2] = {900, 500, 3};
    assert(!pad.shouldReleaseOnHeartbeat(false, 1000, 5000));  // clean UART: keep long drag alive
    assert(!pad.shouldReleaseOnHeartbeat(true, 1000, 1000));   // 0 ms since last touch
    assert(!pad.shouldReleaseOnHeartbeat(true, 1000, 1249));   // 249 ms since last touch
    assert(pad.shouldReleaseOnHeartbeat(true, 1000, 1250));    // 250 ms + tp_rx_err: release
    assert(!pad.shouldReleaseOnHeartbeat(true, 2000, 1500));   // clock behind lastTouchMs: no release
    active = {};
    active.buttons = 1;
    assert(!pad.shouldReleaseOnHeartbeat(false, 1000, 5000));  // clean click held: keep alive
    assert(pad.shouldReleaseOnHeartbeat(true, 1000, 1250));    // stuck click after error: release
}

static void palmRejection() {
    // 1. Resting palm on an empty pad emits no HID report.
    {
        Trackpad pad{};
        unsigned sends = 0;
        auto send = [&](const Contacts &, const Contacts &) { ++sends; return true; };
        Contacts palmOnly{};
        palmOnly.slots[0] = {500, 500, 2};
        pad.publish(palmOnly, send);
        pad.publish(palmOnly.released(), send);
        assert(sends == 0 && !pad.delivered.occupied() && !pad.palmBlocked);
    }
    // 2. Resting palm beside a dragging finger is stripped without cancelling the finger.
    {
        Trackpad pad{};
        std::vector<Contacts> sent;
        auto send = [&](const Contacts &, const Contacts &now) { sent.push_back(now); return true; };
        Contacts f{};
        f.slots[0] = {300, 400, 3};
        f.slots[1] = {900, 700, 2};  // resting palm (down=1, finger=0)
        pad.publish(f, send);
        assert(sent.size() == 1 && sent.back().slots[0].down() && !sent.back().slots[1].down());
        assert(!pad.palmBlocked);
        f.slots[0] = {350, 420, 3};
        pad.publish(f, send);
        assert(sent.size() == 2 && sent.back().slots[0].x == 350 && !sent.back().slots[1].down());
        pad.publish(f.released(), send);
        assert(sent.size() == 3 && !pad.delivered.occupied());
    }
    // 3. A followed finger turning into a palm cancels every active touch and blocks until all lift.
    {
        Trackpad pad{};
        std::vector<Contacts> sent;
        auto send = [&](const Contacts &, const Contacts &now) { sent.push_back(now); return true; };
        Contacts two{};
        two.slots[0] = {300, 400, 3};
        two.slots[1] = {600, 400, 3};
        pad.publish(two, send);
        assert(sent.size() == 1 && pad.delivered.slots[0].down() && pad.delivered.slots[1].down());
        // Slot 1 turns palm: cancels both slot 0 and slot 1 and blocks further frames.
        two.slots[1].flags = 2;
        pad.publish(two, send);
        assert(sent.size() == 2 && !sent.back().occupied() && !pad.delivered.occupied() && pad.palmBlocked);
        // Moving while still touching stays blocked.
        two.slots[0].x = 320;
        pad.publish(two, send);
        two.slots[1].flags = 0;  // slot 1 lifted, slot 0 still down -> still blocked
        pad.publish(two, send);
        assert(sent.size() == 2 && pad.palmBlocked);
        // Once all contacts lift, block clears and a fresh finger tracks normally.
        pad.publish(Contacts{}, send);
        assert(sent.size() == 2 && !pad.palmBlocked);
        Contacts fresh{};
        fresh.slots[0] = {500, 500, 3};
        pad.publish(fresh, send);
        assert(sent.size() == 3 && pad.delivered.slots[0].down());
    }
    // 4. A lost lift after palm cancellation must not block a fresh finger in another slot.
    {
        Trackpad pad{};
        auto send = [](const Contacts &, const Contacts &) { return true; };
        auto &c = pad.raw;
        c.slots[0] = {400, 400, 3};
        pad.publish(c, send);
        c.slots[0].flags = 2;
        pad.publish(c, send);
        assert(pad.palmBlocked && !pad.delivered.occupied());
        assert(!pad.shouldReleaseOnHeartbeat(false, 1000, 1500));
        assert(pad.shouldReleaseOnHeartbeat(true, 1000, 1250));
        pad.release(send);
        assert(!pad.palmBlocked && !pad.delivered.occupied() && !c.occupied());
        c.slots[1] = {500, 500, 3};
        pad.publish(c, send);
        assert(pad.delivered.slots[1].down());
    }
}

int main() {
    static_assert(Surface::hundredthsOfMillimetre(1,3) == 33);
    static_assert(Surface::hundredthsOfMillimetre(2,3) == 67);
    lifecycle();
    input();
    features();
    surfaceCorners();
    descriptor();
    clockAndHeartbeat();
    palmRejection();
    puts("MT2 five-slot input, USB descriptor, feature handshake and bounds PASS");
}
