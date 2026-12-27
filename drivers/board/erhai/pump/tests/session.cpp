// SPDX-License-Identifier: BSD-2-Clause-Patent
// The SUPERVOOC session against a register model of the two SC8547A and a scripted adapter, and the PPS session
// against the same pumps behind a PPS source. Build:
// c++ -std=c++17 -fsanitize=address,undefined -I.. -I../.. session.cpp
// Expected values come from drivers/power/supply/sc8547a.c at yzddmr6/linux-sm8750@923afcd8b90b; "L1234" is a
// line there. "V1234" is a line of vendor/oplus/kernel/charger/v2/oplus_chg_pps.c at OnePlusOSS
// android_kernel_modules_and_devicetree_oneplus_sm8750@cc463675855a. The adapter encodes its frames and decodes the
// replies from the protocol definition, not from the session's code.
#include "PumpSession.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <functional>
#include <vector>
using namespace erhaipump;
using erhaipower::PumpStatus;

namespace {
struct Access { uint64_t t; int chip; bool write; uint8_t reg; uint16_t value; };
constexpr int kRoute = -1;   // a D+/D- switch in the log, value 1 for the pump

struct Pump {
    uint8_t r[256] = {};
    int vbusMv = 5000, vbatMv = 3900, ibusMa = 0;
    bool stalled = false;   // enabled but not switching: REG06 bit 2 clear, no current
    Pump() { r[0x36] = 0x67; }
    bool on() const { return r[0x07] & 0x80; }
    bool switching() const { return on() && !stalled; }
    // ADC results, high byte first (L195-201: 3.75 mV, 1.875 mA, 1.25 mV a step).
    unsigned code(uint8_t reg) const {
        switch (reg) {
        case 0x13: return unsigned((switching() ? ibusMa : 0) * 1000 / 1875);
        case 0x15: return unsigned(vbusMv * 100 / 375);
        case 0x19: case 0x1b: return unsigned(vbatMv * 100 / 125);
        }
        return 0;
    }
    uint8_t read(uint8_t reg) {
        if (reg == 0x13 || reg == 0x15 || reg == 0x19 || reg == 0x1b) return uint8_t(code(reg) >> 8);
        if (reg == 0x14 || reg == 0x16 || reg == 0x1a || reg == 0x1c) return uint8_t(code(uint8_t(reg - 1)) & 0xff);
        if (reg == 0x06) return switching() ? 0x04 : 0;
        const uint8_t v = r[reg];
        if (reg == 0x0f) r[reg] = 0;               // read to clear
        return v;
    }
    void write(uint8_t reg, uint8_t v) {
        if (reg == 0x07 && (v & 0x40)) {           // REG_RESET
            Pump fresh;
            memcpy(r, fresh.r, sizeof r);
            return;
        }
        r[reg] = v;
    }
};

// The adapter side of the frame protocol. A frame is head (bits 7:5) and a 4-bit message (bits 4:1); the 0xA8 sync
// frame carries a VOOC2 head (L258, L1612-1624). A reply word is the 10-bit field written to TX (REG_2C low, REG_2D
// high) whose bit 9 - k is logical bit k: bits 2:0 the head, bits 9:3 seven data bits (L1570-1587, L2101-2106).
uint8_t svooc(uint8_t mesg) { return uint8_t(0x04 << 5 | mesg << 1); }
unsigned logical(uint16_t word) {
    const unsigned field = unsigned(word & 3) << 8 | word >> 8;
    unsigned v = 0;
    for (unsigned k = 0; k < 10; k++) v |= ((field >> (9 - k)) & 1) << k;
    return v;
}
unsigned head(uint16_t word) { return logical(word) & 7; }
unsigned data(uint16_t word) { return logical(word) >> 3; }
bool bit(uint16_t word, unsigned n) { return (data(word) >> n) & 1; }
// Seven-bit numbers go most significant bit first (L1957-1968, L2026-2030).
unsigned msbFirst(uint16_t word) {
    unsigned v = 0;
    for (unsigned k = 0; k < 7; k++) v |= ((data(word) >> k) & 1) << (6 - k);
    return v;
}
// The identification challenge: which bit of the 7-bit randoms L and H each data bit of the two replies carries
// (L1685-1691, L1696-1702), and the code the adapter must echo, H << 9 | L << 1 (L1683).
uint16_t challengeCode(unsigned id, unsigned tmp) {
    static const int idL[7] = {6, 4, -1, 0, -1, -1, 2}, idH[7] = {-1, -1, 6, -1, 0, 4, -1};
    static const int tmpL[7] = {3, -1, 5, -1, -1, 1, -1}, tmpH[7] = {-1, 5, -1, 1, 2, -1, 3};
    unsigned l = 0, h = 0;
    for (unsigned k = 0; k < 7; k++) {
        if (idL[k] >= 0) l |= ((id >> k) & 1) << idL[k];
        if (idH[k] >= 0) h |= ((id >> k) & 1) << idH[k];
        if (tmpL[k] >= 0) l |= ((tmp >> k) & 1) << tmpL[k];
        if (tmpH[k] >= 0) h |= ((tmp >> k) & 1) << tmpH[k];
    }
    return uint16_t(h << 9 | l << 1);
}

enum : uint8_t { GetBattVol = 1, IsVbusOk = 2, AskCurrent = 3, AskFastchg = 4, TellModel = 5, Ident = 0x0c, AskBatModel = 0x0d };

struct Sim {
    Pump pump[2];
    std::vector<Access> log;
    bool routed = false;
    int temps[2] = {30000, 30000};
    uint64_t now = 1000, nextStep = 1000;
    uint16_t rnd = 0x2a55;
    int failChip = -2;          // NACK writes of this chip and register while set
    uint8_t failReg = 0;
    uint64_t ioMs = 0;          // time each register transfer takes
    Session s;
    Input in;
    Output out;
    int32_t buckUA = 0;

    static Sim *of(void *ctx) { return static_cast<Sim *>(ctx); }
    static Hardware hardware(Sim *sim) {
        return {sim,
            [](void *c, unsigned chip, uint8_t reg, uint8_t *v) {
                Sim *x = of(c);
                *v = x->pump[chip].read(reg);
                x->log.push_back({x->now, int(chip), false, reg, *v});
                x->now += x->ioMs;
                return 0;
            },
            [](void *c, unsigned chip, uint8_t reg, uint8_t v) {
                Sim *x = of(c);
                x->log.push_back({x->now, int(chip), true, reg, v});
                x->now += x->ioMs;
                if (int(chip) == x->failChip && reg == x->failReg) return -5;
                x->pump[chip].write(reg, v);
                return 0;
            },
            [](void *c, unsigned chip, uint8_t reg, uint16_t *v) {
                Sim *x = of(c);
                *v = uint16_t(x->pump[chip].read(reg) | x->pump[chip].read(uint8_t(reg + 1)) << 8);
                x->log.push_back({x->now, int(chip), false, reg, *v});
                x->now += x->ioMs;
                return 0;
            },
            [](void *c, unsigned chip, uint8_t reg, uint16_t v) {
                Sim *x = of(c);
                x->log.push_back({x->now, int(chip), true, reg, v});
                x->now += x->ioMs;
                x->pump[chip].write(reg, uint8_t(v));
                x->pump[chip].write(uint8_t(reg + 1), uint8_t(v >> 8));
                return 0;
            },
            [](void *c, bool pump) {
                Sim *x = of(c);
                x->routed = pump;
                x->log.push_back({x->now, kRoute, true, 0, pump});
                return 0;
            },
            [](void *c, unsigned which, int *mc) { *mc = of(c)->temps[which]; return 0; },
            [](void *c) { return of(c)->now; },
            [](void *c) { return of(c)->rnd; }};
    }

    Sim() : s(hardware(this), {4850000, 4500000}) {
        in.want.online = true;
        in.gauge = {true, 50, 250, 3900, 500, 0};
        assert(s.probe(true, true));
        log.clear();
        stepNow();
    }
    // The charge model's side: a buck sample right after the curve, as battmgr does after the ICL = 0 ack.
    void stepNow() {
        in.want.buckUA = buckUA;   // the latest USB_CURR_NOW
        out = s.step(in);
        in.want.buckSampled = out.status.needsBuckOff && !out.status.buckReady;
        nextStep = now + (out.nextMs == 0 ? 1 : out.nextMs < 100 ? out.nextMs : 100);
    }
    void run(uint64_t ms) {
        const uint64_t end = now + ms;
        while (nextStep <= end) {
            now = nextStep > now ? nextStep : now;
            stepNow();
        }
        if (now < end) now = end;
    }
    uint16_t frame(uint8_t rx, uint8_t flags = 0x02) {
        pump[0].r[0x2e] = rx;
        pump[0].r[0x2f] = flags;
        if (s.irq(now)) stepNow();
        return uint16_t(pump[0].r[0x2c] | pump[0].r[0x2d] << 8);
    }
    uint16_t send(uint8_t rx) {   // a frame, then 20 ms of line time
        const uint16_t reply = frame(rx);
        run(20);
        return reply;
    }
    void open() {
        in.want.session = true;
        stepNow();
        run(300);   // the attach settle, then the PHY is armed
    }
    // ASK_FASTCHG sync, identification, five check frames, the model.
    uint16_t handshake(uint8_t model = 0x6c, bool echo = true) {
        assert(send(0xa8) == 0x3002);
        const unsigned id = data(send(svooc(Ident)));
        const unsigned tmp = data(send(svooc(0)));
        const uint16_t code = uint16_t(challengeCode(id, tmp) ^ (echo ? 0 : 0x0100 << 1));
        for (int shift = 12; shift >= 0; shift -= 4) send(svooc(uint8_t((code >> shift) & 0xf)));
        send(svooc(TellModel));
        send(svooc(model >> 4));
        send(svooc(model & 0xf));
        return code;
    }
    void curve() {
        send(svooc(AskBatModel));
        for (int i = 0; i < 6; i++) send(svooc(0));
    }
    // From plug-in to the primary switching under a confirmed request; the secondary shares from the next tick.
    void deliver(uint8_t model = 0x6c, unsigned code = 61) {
        open();
        negotiate(model, code);
    }
    void negotiate(uint8_t model, unsigned code) {
        handshake(model);
        flow(250);
        assert(out.status.delivering);
        curve();
        buckUA = 2000;
        stepNow();
        assert(bit(send(svooc(AskFastchg)), 0));
        pump[0].vbusMv = 2 * pump[0].vbatMv + 150;
        pump[0].ibusMa = pump[1].ibusMa = 2000;
        send(svooc(IsVbusOk));
        assert(pump[0].on());
        assert(msbFirst(send(svooc(AskCurrent))) == code);
        flow(600);
        assert(pump[1].on());
    }
    // The adapter polls the battery voltage every 50 ms.
    void flow(uint64_t ms) {
        for (uint64_t t = 0; t < ms; t += 50) {
            frame(svooc(GetBattVol));
            run(50);
        }
    }
    void close() {
        in.want.session = false;
        stepNow();
    }
    // The attachment ended, by an unplug or, still online, by the source's own reset.
    void detach(bool online) {
        close();
        in.want.online = online;
        in.want.attachment++;
        run(300);
        in.want.online = true;
        stepNow();
    }
    size_t find(size_t from, int chip, uint8_t reg, const std::function<bool(uint16_t)> &match) const {
        for (size_t i = from; i < log.size(); i++)
            if (log[i].write && log[i].chip == chip && log[i].reg == reg && match(log[i].value)) return i;
        return SIZE_MAX;
    }
    unsigned routes(bool pump) const {
        unsigned n = 0;
        for (const Access &a : log) n += a.chip == kRoute && a.value == pump;
        return n;
    }
};

bool chgOff(uint16_t v) { return !(v & 0x80); }
bool chgOn(uint16_t v) { return v & 0x80; }
bool watchdogOff(uint16_t v) { return !(v & 7); }
bool zero(uint16_t v) { return !v; }

// 1. Frame codec and the challenge.
void frames() {
    Sim sim;
    sim.open();
    // L1617-1621: the SVOOC-framed reply to the 0xA8 sync is 0x3002 (no allow bit, R_L 0x06 of L395).
    uint16_t r = sim.send(0xa8);
    assert(r == 0x3002 && head(r) == 1 && !bit(r, 0));
    // L252, L1904-1911: before the allow bit IS_VBUS_OK answers "high", the SVOOC predata word 0x2002.
    assert(sim.send(svooc(IsVbusOk)) == 0x2002);
    // L1714-1716, L1683-1702: random 0x2a55 gives L 0x55, H 0x2a; the two replies carry 0x4b and 0x4a, the code
    // to echo is 0x54aa.
    sim.send(0xa8);
    const unsigned id = data(sim.send(svooc(Ident))), tmp = data(sim.send(svooc(0)));
    assert(id == 0x4b && tmp == 0x4a && challengeCode(id, tmp) == 0x54aa);
    for (unsigned n : {0x5u, 0x4u, 0xau, 0xau}) sim.send(svooc(uint8_t(n)));
    sim.send(svooc(TellModel));
    sim.send(svooc(6));
    sim.send(svooc(0xc));
    // L2015-2030: GET_BATT_VOL sends (Vbat - 3404) / 10 from the pump's REG1B, at most 125.
    sim.pump[0].vbatMv = 4000;
    assert(msbFirst(sim.frame(svooc(GetBattVol))) == 59);
    sim.pump[0].vbatMv = 4800;
    assert(msbFirst(sim.frame(svooc(GetBattVol))) == 125);
    sim.pump[0].vbatMv = 3900;
    sim.flow(250);
    assert(sim.out.status.delivering);   // the echoed code matched (L1749-1750)

    Sim bad;
    bad.open();
    bad.handshake(0x6c, false);   // L1748-1749: a code differing in a compared bit (mask 0xfefe) fails the check
    bad.flow(250);
    assert(!bad.out.status.delivering && bad.out.status.end == PumpStatus::Running);
}

// 2. Original adapter: the handshake to the pump switching.
void handshake() {
    Sim sim;
    sim.open();
    // L850-888 and L903-913 at arm time: thresholds from the board (VBAT_OVP 4.85 V -> 0x36, IBUS_OCP 4.5 A -> 0x1b,
    // L1962-1972), then the VOOC engine on (L2525) last.
    auto is = [](uint16_t want) { return [want](uint16_t v) { return v == want; }; };
    const size_t route = sim.find(0, kRoute, 0, is(1));
    const size_t reset = sim.find(0, 0, 0x07, [](uint16_t v) { return bool(v & 0x40); });
    size_t at = reset;
    for (auto [reg, v] : std::vector<std::pair<uint8_t, uint16_t>>{
             {0x11, 0x00}, {0x02, 0x01}, {0x04, 0x50}, {0x00, 0x36}, {0x05, 0x1b}, {0x01, 0xbf}, {0x2b, 0x00}}) {
        at = sim.find(at, 0, reg, is(v));
        assert(at != SIZE_MAX);
    }
    const size_t vooc = sim.find(at, 0, 0x2b, is(0x81));
    // L2517-2525: D+/D- to the pump before the PHY is set up.
    assert(route < reset && vooc != SIZE_MAX && sim.routed && sim.routes(true) == 1);
    sim.handshake();
    assert(!sim.out.status.delivering);
    sim.flow(250);
    // L2694-2722: identified, gauge and curve fine: deliver, but the buck stays until the curve went out.
    assert(sim.out.status.delivering && !sim.out.status.needsBuckOff && sim.out.status.responded);
    sim.send(svooc(AskBatModel));
    for (int i = 0; i < 5; i++) sim.send(svooc(0));
    assert(!sim.out.status.needsBuckOff);
    sim.pump[0].r[0x2e] = svooc(0);
    sim.pump[0].r[0x2f] = 0x02;
    assert(sim.s.irq(sim.now));   // L2119-2120: the last row asks for the buck now
    sim.stepNow();
    assert(sim.out.status.needsBuckOff && !sim.out.status.buckReady);
    // L1656, L2121-2125: no allow bit until a buck sample of at most 3 mA (L3359-3362).
    sim.buckUA = 50000;
    sim.stepNow();
    assert(!bit(sim.send(svooc(AskFastchg)), 0) && !sim.out.status.buckReady);
    sim.buckUA = 2000;
    sim.stepNow();
    assert(sim.out.status.buckReady);
    const size_t before = sim.log.size();
    const uint16_t allow = sim.send(svooc(AskFastchg));
    assert(allow == 0x7002 && bit(allow, 0));
    assert(sim.find(before, 0, 0x31, is(0x2002)) != SIZE_MAX);   // L2124
    // L1877-1885: below 2 * Vbat + 100 mV "low" and the pump stays off.
    assert(bit(sim.send(svooc(IsVbusOk)), 2) && !sim.pump[0].on());
    sim.pump[0].vbusMv = 2 * sim.pump[0].vbatMv + 150;
    const size_t normal = sim.log.size();
    const uint16_t ok = sim.send(svooc(IsVbusOk));
    assert(bit(ok, 1) && bit(ok, 2) && !bit(ok, 0));
    // L1933-1938: watchdog 0x13, REG0F drained, CHG_EN, in this order and only now.
    const size_t wd = sim.find(normal, 0, 0x09, is(0x13)), en = sim.find(normal, 0, 0x07, chgOn);
    assert(wd != SIZE_MAX && en != SIZE_MAX && wd < en && sim.find(0, 0, 0x07, chgOn) == en);
    bool drained = false;
    for (size_t i = wd; i < en; i++) drained |= !sim.log[i].write && sim.log[i].chip == 0 && sim.log[i].reg == 0x0f;
    assert(drained);
    // L2228-2277, L45-59 of the envelope: 50 %, 25 C, 3.9 V starts on the 6.1 A row; a 67 W adapter is capped at 61.
    assert(msbFirst(sim.send(svooc(AskCurrent))) == 61);
}

// 3. Not an SVOOC charger: one window, then D+/D- back to the SoC.
void notSvooc() {
    Sim sim;
    const uint64_t opened = sim.now;
    sim.open();
    assert(sim.routed);
    while (sim.out.status.end == PumpStatus::Running) sim.run(10);
    // L2739, L2873, L2644-2658, L2690: armed 300 ms after the open, 4 s window, declined at the first tick after it.
    assert(sim.out.status.end == PumpStatus::Declined && !strcmp(sim.s.lastExit, "no-vooc-response"));
    assert(sim.now - opened >= 4300 && sim.now - opened <= 4310 + 250);
    assert(!sim.routed && sim.routes(true) == 1 && sim.routes(false) == 1);
    sim.close();
    assert(sim.out.status.end == PumpStatus::Declined && !sim.routed);   // kept after the close
}

// A pump that cannot be set up says nothing about the source: failed, not declined.
void armFailure() {
    Sim sim;
    sim.failChip = 0;
    sim.failReg = 0x2b;
    sim.open();
    assert(sim.out.status.end == PumpStatus::Failed && !strcmp(sim.s.lastExit, "phy-arm-failed") && !sim.routed);
}

// 4. A slow adapter that showed a VOOC frame: three more windows (L85-88, L2640-2669).
void slowAdapter() {
    Sim sim;
    const uint64_t opened = sim.now;
    sim.open();
    sim.send(0xa8);
    while (sim.out.status.end == PumpStatus::Running) sim.run(10);
    assert(sim.out.status.end == PumpStatus::Declined && sim.routes(true) == 4);
    assert(sim.now - opened >= 300 + 4 * 4000 && sim.now - opened <= 300 + 4 * 4000 + 260);
    assert(sim.out.status.responded);
}

// 5. In delivery: frame gap, quick failures, leg current, the secondary.
void delivering() {
    {   // L374, L2812-2816, L2990-2994: a gap over 200 ms re-handshakes; L372, L2605-2606: the fifth gives up.
        Sim sim;
        sim.deliver();
        sim.run(100);   // 150 ms since the last frame
        sim.flow(100);
        assert(sim.out.status.delivering && sim.s.rehandshakes == 0);
        sim.run(460);   // the gap is seen by the next 250 ms monitor tick
        assert(sim.s.rehandshakes == 1 && !strcmp(sim.s.lastRetry, "frame-timeout"));
        assert(!sim.out.status.delivering && sim.out.status.end == PumpStatus::Running);
        assert(!sim.pump[0].on() && !sim.pump[1].on() && sim.routed && sim.routes(true) == 2);
        for (unsigned n = 2; n <= 5; n++) {
            sim.handshake();
            sim.flow(250);
            assert(sim.out.status.delivering);
            sim.run(460);
            if (n < 5) assert(sim.s.rehandshakes == n);
        }
        assert(sim.out.status.end == PumpStatus::Failed && !strcmp(sim.s.lastExit, "retry-exhausted"));
        assert(sim.s.rehandshakes == 4 && !sim.routed && !sim.pump[0].on());
        sim.close();   // the model waited: the next session has its own four
        sim.deliver();
        sim.run(460);
        assert(sim.s.rehandshakes == 5 && sim.out.status.end == PumpStatus::Running);
    }
    for (bool online : {true, false}) {   // The source's own reset does not renew the four, an unplug does.
        Sim sim;
        sim.deliver();
        for (unsigned n = 1; n <= 3; n++) {
            sim.run(460);
            assert(sim.s.rehandshakes == n);
            sim.handshake();
            sim.flow(250);
        }
        sim.detach(online);
        sim.deliver();
        for (sim.run(460); sim.out.status.end == PumpStatus::Running; sim.run(460)) {
            sim.handshake();
            sim.flow(250);
        }
        assert(sim.s.rehandshakes == (online ? 1 : 4) && !strcmp(sim.s.lastExit, "retry-exhausted"));
    }
    {   // L2766-2783: three 100 ms samples of one leg over 4.5 A cap the code at 30.
        Sim sim;
        sim.deliver();
        sim.pump[0].ibusMa = 4600;
        sim.flow(100);
        assert(msbFirst(sim.frame(svooc(AskCurrent))) == 61);
        sim.flow(300);
        assert(msbFirst(sim.frame(svooc(AskCurrent))) == 30);
        assert(sim.out.status.delivering);
    }
    {   // L355-356, L3079-3108, L2821-2834: secondary on above 1400 mA, off after four 1 s observations below 1100 mA.
        Sim sim;
        sim.open();
        sim.handshake();
        sim.flow(250);
        sim.curve();
        sim.buckUA = 0;
        sim.stepNow();
        sim.send(svooc(AskFastchg));
        sim.pump[0].vbusMv = 2 * sim.pump[0].vbatMv + 150;
        sim.pump[0].ibusMa = 1300;
        sim.send(svooc(IsVbusOk));
        sim.frame(svooc(AskCurrent));
        sim.flow(1000);
        assert(sim.pump[0].on() && !sim.pump[1].on());
        sim.pump[0].ibusMa = sim.pump[1].ibusMa = 1500;
        sim.flow(300);
        assert(sim.pump[1].on() && sim.pump[1].r[0x09] == 0x13);
        sim.flow(500);
        sim.pump[0].ibusMa = sim.pump[1].ibusMa = 500;
        uint64_t low = sim.now;
        while (sim.pump[1].on()) sim.flow(50);
        assert(sim.now - low >= 3000 && sim.now - low <= 4300);
        assert(sim.pump[1].r[0x07] == 0x01 && sim.pump[0].on() && sim.out.status.delivering);
    }
}

// 6. Full: the three ways out to the buck tail, and the exit order (L2564-2575, L1451-1471, L964-1017).
void full() {
    struct Way { const char *exit; int cpMv, gaugeMv, gaugeMa; uint64_t within; };
    const Way ways[] = {
        {"buck-tail", 4300, 4600, 3000, 300},         // L2946-2952: gauge at the 4600 mV battery OVP
        {"cp-voltage-full", 4560, 4400, 3000, 4000},  // L2963-2971: pump Vbat over 4550 mV six times 500 ms apart
        {"low-current-full", 4500, 4548, 1500, 8500}, // L2967-2971, LCF region 25 C: <= 1950 mA at >= 4545 mV, 7 s
    };
    for (const Way &w : ways) {
        Sim sim;
        sim.deliver();
        sim.pump[0].vbatMv = w.cpMv;
        sim.pump[0].vbusMv = 2 * w.cpMv + 150;
        sim.in.gauge.mv = w.gaugeMv;
        sim.in.gauge.ma = w.gaugeMa;
        const size_t from = sim.log.size();
        const uint64_t t0 = sim.now;
        while (sim.out.status.end == PumpStatus::Running && sim.now - t0 < 10000) sim.flow(50);
        assert(sim.out.status.end == PumpStatus::Tail && !strcmp(sim.s.lastExit, w.exit));
        assert(sim.now - t0 <= w.within);
        const size_t m = sim.find(from, 0, 0x07, chgOff), s = sim.find(from, 1, 0x07, chgOff);
        const size_t wd = sim.find(m, 0, 0x09, watchdogOff), adc = sim.find(m, 0, 0x11, zero);
        const size_t vooc = sim.find(m, 0, 0x2b, zero), route = sim.find(from, kRoute, 0, zero);
        assert(m < s && s < wd && wd < adc && adc < vooc && vooc < route && route != SIZE_MAX);
        assert(!sim.pump[0].on() && !sim.pump[1].on() && !sim.routed && !sim.out.status.delivering);
    }
}

// 7. Protections.
void protections() {
    {   // L420-425, L3214-3228: 80 C at entry trips on the third check 10 ms apart, then a recheck every 10 s;
        // no session while tripped.
        Sim sim;
        sim.temps[1] = 80000;
        sim.in.want.online = false;
        sim.s.detached();
        sim.stepNow();
        sim.in.want.online = true;
        sim.stepNow();
        assert(sim.out.nextMs == 10 && sim.out.status.blocked);
        sim.now += 10;
        sim.stepNow();
        assert(sim.out.nextMs == 10);
        sim.now += 10;
        sim.stepNow();
        assert(sim.out.nextMs == 10000 && sim.out.status.blocked);
        sim.in.want.session = true;
        sim.stepNow();
        assert(sim.out.status.end == PumpStatus::Failed && !sim.routed && sim.routes(true) == 0);
        sim.temps[1] = 30000;
        sim.now += 9990;
        sim.stepNow();
        assert(sim.out.status.blocked);
        sim.now += 10;
        sim.stepNow();
        assert(!sim.out.status.blocked);
    }
    {   // In delivery the tenth hot sample 800 ms apart trips and the pumps stop.
        Sim sim;
        sim.deliver();
        sim.temps[0] = 80000;
        const uint64_t t0 = sim.now;
        while (sim.out.status.end == PumpStatus::Running) sim.flow(50);
        assert(sim.now - t0 >= 9 * 800 && sim.now - t0 <= 10 * 800 + 100);
        assert(sim.out.status.end == PumpStatus::Failed && sim.out.status.blocked &&
               !strcmp(sim.s.lastExit, "connector-hot") && !sim.pump[0].on() && !sim.routed);
    }
    // L338-342, L2938-2945: pump Vbat >= 4800 mV, bus >= 8 A or battery > 16 A (the 80 W
    // voocphy_ibat_over_current) on two ticks in a row.
    for (int which = 0; which < 3; which++) {
        Sim sim;
        sim.deliver();
        if (which == 0) sim.pump[0].vbatMv = 4800;
        if (which == 1) sim.pump[0].ibusMa = sim.pump[1].ibusMa = 4100;
        if (which == 2) sim.in.gauge.ma = 16001;
        sim.flow(250);
        assert(sim.out.status.end == PumpStatus::Running);
        sim.flow(300);
        assert(sim.out.status.end == PumpStatus::Failed && !strcmp(sim.s.lastExit, "adc-limit-or-io"));
        assert(!sim.pump[0].on() && !sim.routed && !sim.out.status.faulted);
    }
    {   // L621-631, L1244-1254, L1451-1471: a stop write without an answer leaves both chips alone for 1 s.
        Sim sim;
        sim.deliver();
        sim.failChip = 0;
        sim.failReg = 0x07;
        sim.pump[0].vbatMv = 4800;
        sim.flow(500);
        assert(sim.out.status.end == PumpStatus::Running && sim.routed);   // ended, the stop not yet confirmed
        uint64_t failed = 0;
        for (const Access &a : sim.log)
            if (a.write && a.chip == 0 && a.reg == 0x07) failed = a.t;
        sim.flow(200);   // frames during the fence
        sim.close();
        assert(sim.out.status.end == PumpStatus::Running && sim.out.nextMs > 0);
        sim.failChip = -2;
        while (sim.out.status.end == PumpStatus::Running) sim.run(1);
        for (const Access &a : sim.log) assert(a.t <= failed || a.t > failed + 1000);
        assert(sim.out.status.end == PumpStatus::Failed && !sim.routed && sim.now >= failed + 1001);
    }
}

// 8. Unplug while delivering (L3330-3349, the serial stop before it).
void unplug() {
    Sim sim;
    sim.deliver();
    assert(sim.out.status.responded);
    sim.in.want.online = false;
    sim.in.want.session = false;
    assert(sim.s.detached() == 0);
    sim.stepNow();
    const PumpStatus &st = sim.out.status;
    assert(!sim.pump[0].on() && !sim.pump[1].on() && !sim.routed && sim.pump[0].r[0x2b] == 0);
    assert(!st.responded && !st.delivering && !st.needsBuckOff && !st.faulted && st.end == PumpStatus::Idle);
    assert(st.blocked && sim.s.rehandshakes == 0);   // a new plug passes the connector checks again
}

// 9. The result of a session stays after the model closes it, until the next open or detached().
void retention() {
    Sim sim;
    sim.open();
    while (sim.out.status.end == PumpStatus::Running) sim.run(10);
    sim.close();
    sim.run(1000);
    assert(sim.out.status.end == PumpStatus::Declined);
    sim.in.want.session = true;
    sim.stepNow();
    assert(sim.out.status.end == PumpStatus::Running);   // the next open clears it
    sim.close();
    assert(sim.out.status.end == PumpStatus::Idle);      // closed by the model before a result

    Sim tail;
    tail.deliver();
    tail.in.gauge.mv = 4600;
    while (tail.out.status.end == PumpStatus::Running) tail.flow(50);
    tail.close();
    tail.run(1000);
    assert(tail.out.status.end == PumpStatus::Tail && !tail.routed);
    assert(tail.s.detached() == 0);
    tail.stepNow();
    assert(tail.out.status.end == PumpStatus::Idle);
}

// 10. A new attachment from the model detaches first (L3330-3349 after the serial stop of battmgr's offline); with
// the stop unanswered it waits out the fence and nothing else runs meanwhile.
void attachment() {
    Sim sim;
    sim.deliver();
    sim.failChip = 0;
    sim.failReg = 0x07;
    sim.in.want.session = false;
    sim.in.want.attachment++;
    sim.stepNow();
    assert(sim.out.status.end == PumpStatus::Running && sim.routed && sim.out.nextMs == 1001);
    assert(!sim.out.status.responded && sim.out.status.blocked);
    sim.failChip = -2;
    sim.run(1000);
    assert(sim.out.status.end == PumpStatus::Running && sim.routed && sim.out.status.blocked);
    sim.run(1);
    assert(sim.out.status.end == PumpStatus::Idle && !sim.routed && !sim.pump[0].on() && !sim.pump[1].on());
    assert(!sim.out.status.blocked && sim.s.rehandshakes == 0);   // the monitor restarted after the detach
    sim.open();
    assert(sim.routed && sim.routes(true) == 2);
}

// 11. A gauge reading older than 1 s is a failed read (L2946-2955): the stale 4600 mV is not a buck-tail exit.
void staleGauge() {
    Sim sim;
    sim.deliver();
    sim.in.gauge.ageMs = 1000;
    sim.flow(500);
    assert(sim.out.status.delivering);
    sim.in.gauge.mv = 4600;
    sim.in.gauge.ageMs = 1001;
    sim.flow(300);
    assert(sim.out.status.end == PumpStatus::Failed && !strcmp(sim.s.lastExit, "cell-envelope-or-adc"));
    assert(!sim.pump[0].on() && !sim.routed);
}

// 12. The device-tree range checks of the probe (L3962-3973): an invalid value, zero included, fails before any
// chip access.
void config() {
    Sim sim;
    const Session::Config bad[] = {{}, {3475000, 4500000}, {5100000, 4500000}, {4860000, 4500000},
                                   {4850000, 900000}, {4850000, 6000000}, {4850000, 4400000}};
    for (const Session::Config &c : bad) {
        Session s(Sim::hardware(&sim), c);
        sim.log.clear();
        assert(!s.probe(true, true) && sim.log.empty());
        Input in;
        assert(!s.step(in).status.ready);
    }
    for (const Session::Config &c : {Session::Config{3500000, 1200000}, Session::Config{5075000, 5700000}}) {
        Session s(Sim::hardware(&sim), c);
        assert(s.probe(true, true));
    }
}

// 13. The fence after an unanswered stop counts from the last transfer (L1244-1254), and a session that ended
// itself completes the stop at the fence end without the model closing it; frames meanwhile touch nothing.
void fence() {
    Sim sim;
    sim.deliver();
    sim.ioMs = 1;
    sim.failChip = 0;
    sim.failReg = 0x07;
    sim.pump[0].vbatMv = 4800;
    const size_t from = sim.log.size();
    while (sim.find(from, 0, 0x07, chgOff) == SIZE_MAX) sim.flow(50);
    const uint64_t offAt = sim.log.back().t + sim.ioMs + 1001;
    assert(sim.out.status.end == PumpStatus::Running && sim.routed && !strcmp(sim.s.lastExit, "adc-limit-or-io"));
    sim.failChip = -2;
    const size_t quiet = sim.log.size();
    while (sim.now + 60 < offAt) sim.flow(50);
    sim.run(offAt - 1 - sim.now);
    assert(sim.log.size() == quiet && sim.nextStep == offAt);
    sim.now = offAt;
    sim.pump[0].r[0x2e] = svooc(GetBattVol);
    sim.pump[0].r[0x2f] = 0x02;
    assert(!sim.s.irq(sim.now) && sim.log.size() == quiet);
    sim.run(0);
    assert(sim.log[quiet].t == offAt && sim.in.want.session);
    assert(sim.out.status.end == PumpStatus::Failed && !sim.routed && !sim.pump[0].on());
}

// ---- PPS ----
// "P1234" is a line of drivers/power/supply/erhai_pps.c at the same commit. The source is a PPS supply with a
// cable and the 2:1 pumps; the charge model writes every request the session publishes and acknowledges it after
// ackDelayMs (at the next run when 0). Its entry sequence suspends the buck before the first request, so the pumps
// are the only load here.
struct Source {
    bool on = false;              // the model's entry sequence moved the source to its PPS output
    int stuckMv = 0;              // the output ignores the request
    int offsetMv = 0;             // the output sits this far above the request
    int cableMohm = 100, pumpMohm = 120;   // the loop: the cable and one pump's input
    int acceptMa = 0;             // the most the cell takes through the pumps, 0 no limit
    int limitMa = 0;              // the source limits its current here, below the request; 0 at the request
};

struct Bench {
    Sim sim;
    Source src;
    std::vector<std::pair<unsigned, unsigned>> requests;   // every request the firmware acknowledged
    std::vector<uint64_t> requestAt;                       // ... and when
    bool holdAck = false;                                  // the model has not answered yet
    uint64_t ackDelayMs = 0;
    std::pair<unsigned, unsigned> asked{0, 0};
    uint64_t askedAt = 0;
    bool buckOffAtOpen = false;   // the open's report already asked for the buck suspended

    explicit Bench(bool secondary = true) {
        if (!secondary) {
            sim.pump[1].r[0x36] = 0;
            assert(!sim.s.probe(true, true));
            sim.log.clear();
        }
    }
    // The bus for the request the firmware holds (5 V before the first): unloaded, the source's output; with the
    // pumps switching, the loop current, limited at the source's current limit (then its voltage folds back).
    void settle() {
        Pump &m = sim.pump[0], &s = sim.pump[1];
        const int legs = m.switching() + s.switching();
        const int vsrc = !src.on || !sim.in.want.ppsMv ? 5000 : src.stuckMv ? src.stuckMv :
            sim.in.want.ppsMv + src.offsetMv;
        int ma = 0, vbus = vsrc;
        if (legs) {
            const int rpump = src.pumpMohm / legs, vbat2 = 2 * m.vbatMv;
            ma = (vsrc - vbat2) * 1000 / (src.cableMohm + rpump);
            if (ma < 0) ma = 0;
            if (src.acceptMa && ma > src.acceptMa) ma = src.acceptMa;
            vbus = vsrc - ma * src.cableMohm / 1000;
            const int limit = src.limitMa && src.limitMa < sim.in.want.ppsMa ? src.limitMa : sim.in.want.ppsMa;
            if (src.on && !src.stuckMv && ma > limit) {
                ma = limit;
                vbus = vbat2 + ma * rpump / 1000;
            }
        }
        m.vbusMv = s.vbusMv = vbus;
        m.ibusMa = legs == 2 ? ma / 2 : ma;
        s.ibusMa = ma / 2;
    }
    void step() {
        settle();
        sim.stepNow();
        const PumpStatus &st = sim.out.status;
        const std::pair<unsigned, unsigned> want{st.ppsWantMv, st.ppsWantMa};
        if (want != asked) {
            asked = want;
            askedAt = sim.now;
        }
        if (!holdAck && st.ppsWantMv && sim.now >= askedAt + ackDelayMs &&
            (st.ppsWantMv != sim.in.want.ppsMv || st.ppsWantMa != sim.in.want.ppsMa)) {
            requests.push_back(want);
            requestAt.push_back(sim.now);
            sim.in.want.ppsMv = st.ppsWantMv;
            sim.in.want.ppsMa = st.ppsWantMa;
        }
    }
    void run(uint64_t ms) {
        const uint64_t end = sim.now + ms;
        while (sim.nextStep <= end) {
            sim.now = sim.nextStep > sim.now ? sim.nextStep : sim.now;
            step();
        }
        if (sim.now < end) sim.now = end;
    }
    // The model opens a PPS session for the chosen APDO, then reports its entry sequence done.
    void open(uint16_t limitMa, uint16_t maxMv = 11000) {
        PumpWant &w = sim.in.want;
        w.kind = PumpWant::Pps;
        w.ppsMinMv = 3300;
        w.ppsMaxMv = maxMv;
        w.ppsLimitMa = limitMa;
        w.session = true;
        step();
        buckOffAtOpen = sim.out.status.needsBuckOff && !sim.out.status.buckReady && sim.out.status.ppsWantMv;
        w.ppsEntered = true;
        src.on = true;
        step();
    }
    void reopen() {
        sim.in.want.session = false;
        step();
        sim.in.want.session = true;
        step();
    }
    int total() const {
        return (sim.pump[0].switching() ? sim.pump[0].ibusMa : 0) + (sim.pump[1].switching() ? sim.pump[1].ibusMa : 0);
    }
    bool chip1() const {
        for (const Access &a : sim.log)
            if (a.chip == 1) return true;
        return false;
    }
    unsigned enables(int chip) const {
        unsigned n = 0;
        for (const Access &a : sim.log) n += a.write && a.chip == chip && a.reg == 0x07 && (a.value & 0x80);
        return n;
    }
    // Run until the session ends or ms pass; false when the buck was given back while it ran.
    bool runSuspended(uint64_t ms) {
        bool suspended = true;
        const uint64_t end = sim.now + ms;
        while (sim.out.status.end == PumpStatus::Running && sim.now < end) {
            run(100);
            suspended &= sim.out.status.end != PumpStatus::Running || sim.out.status.needsBuckOff;
        }
        return suspended;
    }
};

// 14. Entry to the 2:1 delivery as the stock start does it: the buck suspended from the open, before the first
// request (V2129-2133); the first request 8.4 V at the start current 1 A (P1181, P1209-1214, V55), here already
// inside the window floor100(2 * vbat) + 450 mV ... + 200 mV (V2242, V2251-2252) once acknowledged for 500 ms
// (V2398); the primary engaged there with the 11.65 V VBUS_OVP and the 5 s watchdog and checked switching 500 ms
// later (V2256-2298); only then the current ramp, 500 mA a poll with the voltage held (V3767-3771, V4040-4094),
// the secondary at 1.9 A of measured IBUS and the voltage servo. D+/D-, the VOOC PHY and the interrupt are not used.
void ppsEntry() {
    Bench b;
    b.open(5000);
    const PumpStatus &st = b.sim.out.status;
    assert(b.buckOffAtOpen && b.requests.size() == 1 && b.requests[0] == std::make_pair(8400u, 1000u));
    assert(st.ppsReady && st.end == PumpStatus::Running && !st.delivering && st.needsBuckOff && st.buckReady);
    assert(b.sim.find(0, 0, 0x11, [](uint16_t v) { return v == 0x80; }) != SIZE_MAX);   // the ADC hold
    // The model's FCC: the cell row (little_cool_high_soc20, 4050/73); the target the one-pump limit.
    assert(st.ppsTargetMa == 4000 && st.ppsCellMa == 7300 && b.sim.s.adapterWatts() == 55);
    b.run(499);
    assert(!b.sim.pump[0].on());
    b.run(1);
    assert(b.sim.pump[0].on() && b.requests.size() == 1 && !st.delivering);   // engaged at 8.4 V and 1 A
    const size_t ovp = b.sim.find(0, 0, 0x04, [](uint16_t v) { return v == 0x71; });
    const size_t wdt = b.sim.find(ovp, 0, 0x09, [](uint16_t v) { return v == 0x14; });
    const size_t en = b.sim.find(wdt, 0, 0x07, chgOn);
    assert(ovp != SIZE_MAX && wdt != SIZE_MAX && en != SIZE_MAX);
    assert(!b.sim.log[en - 1].write && b.sim.log[en - 1].reg == 0x0f);   // REG0F drained right before CHG_EN
    b.run(500);
    assert(st.delivering && b.total() == 1000);   // switching, the source at its 1 A
    while (b.sim.in.want.ppsMa < 5000) b.run(100);
    for (size_t i = 0; i < b.requests.size(); i++)
        assert(b.requests[i].first == 8400 && b.requests[i].second == 1000 + 500 * i);
    while (!b.sim.pump[1].on()) b.run(100);
    b.holdAck = true;
    b.run(2000);
    assert(abs(int(st.ppsWantMv) - int(b.sim.in.want.ppsMv)) <= 100 && st.ppsWantMa - b.sim.in.want.ppsMa <= 500);
    b.holdAck = false;
    const size_t sovp = b.sim.find(0, 1, 0x04, [](uint16_t v) { return v == 0x71; });
    const size_t swdt = b.sim.find(sovp, 1, 0x09, [](uint16_t v) { return v == 0x14; });
    assert(sovp != SIZE_MAX && swdt != SIZE_MAX);
    assert(b.sim.find(swdt, 1, 0x07, [](uint16_t v) { return v == 0x81; }) != SIZE_MAX);
    assert(b.sim.routes(true) == 0 && b.sim.routes(false) == 0);
    assert(b.sim.find(0, 0, 0x2b, [](uint16_t) { return true; }) == SIZE_MAX);
    assert(b.runSuspended(20000) && st.end == PumpStatus::Running && b.sim.pump[0].on() && b.sim.pump[1].on());
    // Both pumps fed every poll (L1201-1242, L1520-1531): no gap of 5 s in either watchdog.
    for (int chip = 0; chip < 2; chip++) {
        uint64_t last = 0;
        for (const Access &a : b.sim.log)
            if (a.write && a.chip == chip && a.reg == 0x09 && a.value == 0x14) {
                assert(!last || a.t - last <= 500);
                last = a.t;
            }
        assert(b.sim.now - last <= 500);
    }
    assert(b.enables(0) >= 1 && !b.sim.s.lastRetry);
    printf("  entry: buck off at the open, engaged at 8400 mV/1000 mA, ramp to 5000 mA, %d mA\n", b.total());
}

// 15. 3 A and 5 A sources: the target is min(source, cell row, pumps) (P1131-1133, P938-943); the source's current
// limit holds the bus at the target.
void ppsSources() {
    for (uint16_t limit : {uint16_t(3000), uint16_t(5000)}) {
        Bench b;
        b.open(limit);
        b.run(30000);
        const int total = b.total();
        assert(b.sim.out.status.end == PumpStatus::Running && b.sim.pump[1].on());
        assert(total >= limit - 100 && total <= limit);
        printf("  %u mA source: %d mA through both pumps at %u mV\n", limit, total, b.sim.in.want.ppsMv);
    }
}

// 16. Without the secondary (its device id wrong): no SUPERVOOC, PPS on the primary at 4 A (P938-943), and the
// secondary never touched again.
void ppsSingle() {
    Bench b(false);
    b.open(5000);
    assert(!b.sim.out.status.ready && b.sim.out.status.ppsReady);
    b.run(30000);
    const int total = b.total();
    assert(b.sim.out.status.end == PumpStatus::Running && b.sim.pump[0].on() && !b.sim.pump[1].on());
    assert(total >= 3900 && total <= 4000 && !b.chip1());
    printf("  single pump: %d mA, no secondary access\n", total);
}

// 17. A source that stays at 5 V: the walk has no time limit; it raises the request by the stock steps (V2335-2350)
// to the ceiling and fails on the fourth request clamped there (V2354-2361), Declined and not exhausted (the bus
// never rose above 5.5 V, V47). Nothing engaged, the buck suspended until the end, the ADC hold released.
void ppsRise() {
    Bench b;
    b.open(5000);
    b.src.on = false;
    const uint64_t entered = b.sim.now;
    assert(b.runSuspended(60000));
    const PumpStatus &st = b.sim.out.status;
    unsigned highest = 0;
    for (const auto &r : b.requests) highest = r.first > highest ? r.first : highest;
    assert(st.end == PumpStatus::Declined && !strcmp(b.sim.s.lastExit, "vbus-not-rising") && !st.exhausted);
    assert(highest == 10500 && b.sim.now - entered > 2000 && !strcmp(b.sim.s.lastRetry, "walk"));
    assert(!st.faulted && !st.needsBuckOff && b.sim.s.rearmSetMv == 10500);
    assert(b.sim.find(0, 0, 0x07, chgOn) == SIZE_MAX && b.sim.pump[0].r[0x11] == 0);
    printf("  rise: walked to %u mV, Declined at +%llu ms\n", highest, (unsigned long long)(b.sim.now - entered));
}

// 18. A bus above the window the walk cannot bring down: the request walks down by the stock steps until it would
// leave the APDO (V2392-2395), then the source is exhausted and the session Declined (P960-961). The buck is
// suspended once, from the open to the end. Another grant for the same APDO clears it (P1513-1532).
void ppsExhausted() {
    Bench b;
    b.src.stuckMv = 9000;
    b.open(5000);
    unsigned buckOffs = 0;
    bool off = false;
    while (b.sim.out.status.end == PumpStatus::Running) {
        if (b.sim.out.status.needsBuckOff && !off) buckOffs++;
        off = b.sim.out.status.needsBuckOff;
        b.run(100);
    }
    const PumpStatus &st = b.sim.out.status;
    assert(st.end == PumpStatus::Declined && st.exhausted && !st.needsBuckOff && buckOffs == 1);
    assert(!strcmp(b.sim.s.lastExit, "entry-exhausted") && b.sim.find(0, 0, 0x07, chgOn) == SIZE_MAX);
    assert(b.requests.back().first == 5400);
    b.sim.in.want.session = false;
    b.step();
    assert(b.sim.out.status.exhausted);
    b.sim.in.want.ppsLimitMa = 3000;
    b.step();
    assert(!b.sim.out.status.exhausted);
    printf("  exhausted: walked down to %u mV, Declined, cleared by a new grant\n", b.requests.back().first);
}

// 18b. The walk is not timed: with every request acknowledged 2 s after the session asks for it and a source 450 mV
// above its request, the walk takes more than 2 s from its first step and engages; the buck is never given back.
void ppsSlowWalk() {
    Bench b;
    b.ackDelayMs = 2000;
    b.src.offsetMv = 450;
    b.open(5000);
    while (!b.sim.pump[0].on() && b.sim.out.status.end == PumpStatus::Running) b.run(100);
    const PumpStatus &st = b.sim.out.status;
    assert(b.sim.pump[0].on() && st.needsBuckOff && b.requests.size() == 2);
    const uint64_t walked = b.sim.now - b.requestAt[0];
    assert(walked > 2000 && b.requests[1] == std::make_pair(7900u, 1000u));
    assert(b.runSuspended(30000) && st.end == PumpStatus::Running && st.delivering && !b.sim.s.lastRetry);
    assert(b.enables(0) >= 1 && b.total() > 3000);
    printf("  slow walk: engaged %llu ms after the first acknowledgement, %d mA\n", (unsigned long long)walked,
           b.total());
}

// 18c. A primary that is enabled but does not start switching: checked 500 ms after each enable, enabled again from
// the window three times (V2256-2329), then the session ends Failed; the buck stays suspended until then.
void ppsNoSwitch() {
    Bench b;
    b.sim.pump[0].stalled = true;
    b.open(5000);
    const uint64_t entered = b.sim.now;
    assert(b.runSuspended(30000));
    const PumpStatus &st = b.sim.out.status;
    assert(st.end == PumpStatus::Failed && !strcmp(b.sim.s.lastExit, "pump-not-switching") && !st.delivering);
    assert(b.enables(0) == 4 && !b.sim.pump[0].on() && !st.needsBuckOff && !st.exhausted);
    assert(!strcmp(b.sim.s.lastRetry, "pump-not-switching") && b.sim.s.rearmIbusMa == 0);
    printf("  not switching: 4 enables, Failed at +%llu ms\n", (unsigned long long)(b.sim.now - entered));
}

// 18d. Pumps that engage and switch but never carry 300 mA, on a row that is not the last: once the current ramp is
// done, four polls under 300 mA end the session Failed (V3682, V3754, V3820-3828); one engage, the buck suspended
// until then, never reported delivering, so the model does not take it for a delivery.
void ppsIdle() {
    Bench b;
    b.src.acceptMa = 200;
    b.open(5000);
    unsigned engages = 0;
    bool on = false, delivered = false, suspended = true;
    while (b.sim.out.status.end == PumpStatus::Running) {
        b.run(100);
        if (b.sim.pump[0].on() && !on) engages++;
        on = b.sim.pump[0].on();
        delivered |= b.sim.out.status.delivering;
        suspended &= b.sim.out.status.end != PumpStatus::Running || b.sim.out.status.needsBuckOff;
    }
    assert(b.sim.out.status.end == PumpStatus::Failed && !strcmp(b.sim.s.lastExit, "pump-low-ibus"));
    assert(engages == 1 && !delivered && suspended && !b.sim.out.status.exhausted && !b.sim.pump[0].on());
    assert(b.requests.back().second == 4000 && b.sim.s.rearmIbusMa > 190 && b.sim.s.rearmIbusMa <= 200);
    printf("  idle pumps: one engage, ramp to 4000 mA, under 300 mA, Failed, never delivering\n");
}

// 18e. A source whose current stops at 900 mA though 4 A is asked for: the bus folds back to about 110 mV above
// twice the cell. The pumps carry what it gives: the session keeps them, ramps the request and raises the voltage
// to the ceiling (V3783-3790), and does not end; no window check stops the pump (the stock hold has none).
void ppsLimited() {
    Bench b;
    b.src.limitMa = 900;
    b.open(5000);
    assert(b.runSuspended(60000));
    const PumpStatus &st = b.sim.out.status;
    assert(st.end == PumpStatus::Running && st.delivering && b.sim.pump[0].on() && !b.sim.s.lastRetry);
    assert(b.total() == 900 && b.sim.in.want.ppsMv == 10500 && b.sim.in.want.ppsMa == 4000 && b.enables(0) >= 1);
    printf("  limited source: %d mA held for 60 s, request %u mV/%u mA\n", b.total(), b.sim.in.want.ppsMv,
           b.sim.in.want.ppsMa);
}

// 19. The servo at the ceiling: at 4.2 V a 370 mOhm cable needs more than the ceiling for 5 A, so the request stays
// at min(APDO maximum, 10.5 V) and the pumps carry what that gives (P978-981).
void ppsCeiling() {
    for (uint16_t apdo : {uint16_t(11000), uint16_t(9900)}) {
        Bench b;
        b.sim.in.gauge.mv = 4200;
        b.sim.pump[0].vbatMv = b.sim.pump[1].vbatMv = 4200;
        b.src.cableMohm = 370;
        b.src.pumpMohm = 140;
        b.open(5000, apdo);
        b.run(60000);
        const unsigned cap = apdo < 10500 ? apdo : 10500;
        unsigned highest = 0;
        for (const auto &r : b.requests) highest = r.first > highest ? r.first : highest;
        assert(b.sim.out.status.end == PumpStatus::Running && b.sim.in.want.ppsMv == cap && highest == cap);
        printf("  ceiling: APDO %u mV, request %u mV, %d mA\n", apdo, b.sim.in.want.ppsMv, b.total());
    }
}

// 20. A pump-side fault latches (P1085-1089): VBUS_OVP with the primary's stop unanswered waits out the 5 s
// watchdog (L1244-1254) with no access, then the session is Failed and faulted, and refused until detached().
void ppsOvp() {
    Bench b;
    b.open(5000);
    b.run(20000);
    b.sim.failChip = 0;
    b.sim.failReg = 0x07;
    b.sim.pump[0].r[0x0f] = 0x10;
    while (!b.sim.out.status.faulted) b.run(100);
    const uint64_t failed = b.sim.log.back().t;
    assert(b.sim.out.status.end == PumpStatus::Running && !strcmp(b.sim.s.lastExit, "pump-ovp-ocp"));
    b.sim.failChip = -2;
    while (b.sim.out.status.end == PumpStatus::Running) b.run(1);
    for (const Access &a : b.sim.log) assert(a.t <= failed || a.t >= failed + 5001);
    assert(b.sim.out.status.end == PumpStatus::Failed && b.sim.out.status.faulted && b.sim.now == failed + 5001);
    assert(!b.sim.out.status.needsBuckOff && !b.sim.pump[1].on());
    b.reopen();
    assert(b.sim.out.status.end == PumpStatus::Failed && b.sim.out.status.faulted);
    assert(b.sim.s.detached() == 0);
    b.step();
    b.reopen();
    assert(b.sim.out.status.end == PumpStatus::Running && !b.sim.out.status.faulted);
    printf("  pump OVP: latched, fence %llu ms\n", (unsigned long long)(b.sim.now - failed));
}

// 21. VBUS_OVP in the first fault read after a leg was switched off is the load step of that stop: not latched.
// The next one is. The cell row 2 A -> 1.5 A (P570-583) closes the secondary at 1.6 A of demand (L1502-1503).
void ppsOvpOnStop() {
    Bench b;
    b.sim.in.gauge = {true, 95, 250, 4500, 500, 0};
    b.sim.pump[0].vbatMv = b.sim.pump[1].vbatMv = 4500;
    b.open(5000);
    while (!b.sim.pump[1].on()) b.run(100);
    b.sim.in.gauge.mv = 4538;
    while (b.sim.pump[1].on()) b.run(100);
    b.sim.pump[0].r[0x0f] = 0x10;
    b.run(600);
    assert(b.sim.out.status.end == PumpStatus::Running && !b.sim.out.status.faulted && b.sim.pump[0].on());
    b.sim.pump[0].r[0x0f] = 0x10;
    b.run(600);
    assert(b.sim.out.status.end == PumpStatus::Failed && b.sim.out.status.faulted);
    printf("  OVP after the secondary's stop: not latched; the next one latched\n");
}

// 22. The source collapses under load (P1099-1103): Failed, not latched, the pumps off and the buck back.
void ppsCollapse() {
    Bench b;
    b.open(5000);
    b.run(20000);
    b.src.stuckMv = 3500;
    b.run(600);
    const PumpStatus &st = b.sim.out.status;
    assert(st.end == PumpStatus::Failed && !st.faulted && !st.needsBuckOff);
    assert(!strcmp(b.sim.s.lastExit, "vbus-outside-limits") && !b.sim.pump[0].on() && !b.sim.pump[1].on());
    b.src.stuckMv = 0;
    b.reopen();
    assert(b.sim.out.status.end == PumpStatus::Running);
    printf("  collapse: Failed, not latched, reopened\n");
}

// 23. Full above 4540 mV three times in a row at 12-51 C (P497-529), and the taper: under 300 mA for four polls on
// the last row (P951-957): both Tail, the pumps off.
void ppsFull() {
    Bench b;
    b.open(5000);
    b.run(20000);
    b.sim.in.gauge.mv = 4545;
    b.run(1600);
    assert(b.sim.out.status.end == PumpStatus::Tail && !strcmp(b.sim.s.lastExit, "cell-full"));
    assert(!b.sim.pump[0].on() && !b.sim.pump[1].on() && !b.sim.out.status.needsBuckOff);

    Bench t;
    t.sim.in.gauge = {true, 70, 450, 4000, 200, 0};   // warm_soc75: one last row of 1 A
    t.sim.pump[0].vbatMv = t.sim.pump[1].vbatMv = 4000;
    t.src.acceptMa = 200;
    t.open(5000);
    while (!t.sim.pump[0].on()) t.run(100);
    const uint64_t engaged = t.sim.now;
    while (t.sim.out.status.end == PumpStatus::Running) t.run(100);
    assert(t.sim.out.status.end == PumpStatus::Tail && !strcmp(t.sim.s.lastExit, "cell-taper-complete"));
    assert(!t.sim.pump[0].on() && t.sim.now - engaged <= 2100);
    printf("  full: Tail cell-full; taper: Tail after %llu ms under 300 mA\n",
           (unsigned long long)(t.sim.now - engaged));
}

// 24. irq() runs the frame exchange and the pump registers only (L2101-2160 for the frames): an adapter's bad
// connection report stops the pumps in irq() and leaves the PHY reset and D+/D- to the step() it asks for; a feed
// failure during a blocking gauge read leaves the whole re-arm to it. No frame is handled in between. The rated
// watts of the adapter come from its model id.
void irqDefers() {
    Sim sim;
    sim.deliver();
    assert(sim.s.adapterWatts() == 67);
    size_t mark = sim.log.size();
    sim.pump[0].r[0x2e] = svooc(9);   // TELL_USB_BAD
    sim.pump[0].r[0x2f] = 0x02;
    assert(sim.s.irq(sim.now));
    assert(!sim.pump[0].on() && !sim.pump[1].on() && sim.routed && sim.routes(false) == 0);
    assert(sim.find(mark, 0, 0x2b, zero) == SIZE_MAX);
    mark = sim.log.size();
    sim.pump[0].r[0x2e] = svooc(GetBattVol);
    sim.pump[0].r[0x2f] = 0x02;
    assert(sim.s.irq(sim.now) && sim.find(mark, 0, 0x2c, [](uint16_t) { return true; }) == SIZE_MAX);
    sim.stepNow();
    assert(!sim.routed && sim.find(mark, 0, 0x2b, zero) != SIZE_MAX);
    assert(sim.out.status.end == PumpStatus::Failed && !strcmp(sim.s.lastExit, "adapter-reported-bad-connection"));

    // The step thread blocks in a gauge read; frames every 50 ms keep the pumps fed until a feed fails.
    Sim feed;
    feed.deliver();
    feed.s.gaugeBusy(true);
    feed.failChip = 0;
    feed.failReg = 0x09;
    mark = feed.log.size();
    bool asked = false;
    for (int i = 0; i < 10 && !asked; i++) {
        feed.now += 50;
        feed.pump[0].r[0x2e] = svooc(GetBattVol);
        feed.pump[0].r[0x2f] = 0x02;
        asked = feed.s.irq(feed.now);
    }
    assert(asked && feed.routes(true) == 1 && feed.find(mark, 0, 0x2b, zero) == SIZE_MAX);
    feed.failChip = -2;
    feed.s.gaugeBusy(false);
    feed.stepNow();
    assert(feed.routes(true) == 2 && !strcmp(feed.s.lastRetry, "watchdog-feed-io") && feed.s.rehandshakes == 1);
    assert(feed.out.status.end == PumpStatus::Running && !feed.pump[0].on());
    printf("  irq: bad connection and feed failure finished in the next step\n");
}

// 25. The buck suspension is acknowledged after the adapter's post-curve ASK_FASTCHG_ORNOT: the declined ask stops
// the frame watchdog until the adapter's next frame, as the vendor's dummy start stops its commu timer (OnePlusOSS
// sm8750 pad_2_pro cc463675855a, oplus_ap_voocphy.c L2466-2472, L5112-5119, L6424-6427); the adapter re-polls at
// 5 V with the gaps of an original 67 W adapter, 828 and 987 ms, and the third poll is allowed. Once current flows
// a silent adapter re-handshakes after 200 ms (VOOC_COMMU_EVENT_TIME), seen by the next monitor tick. An adapter
// silent after the decline is re-armed at the allow deadline.
void declinedAsk() {
    {
        Sim sim;
        sim.open();
        sim.handshake();
        sim.flow(250);
        assert(sim.out.status.delivering);
        sim.buckUA = 50000;   // the buck still draws: no qualifying sample
        sim.curve();
        const uint64_t curved = sim.now - 20;
        assert(!bit(sim.send(svooc(AskFastchg)), 0));
        for (uint64_t gap : {828, 987}) {
            sim.run(gap - 20);
            assert(!bit(sim.send(svooc(AskFastchg)), 0));
            assert(sim.s.rehandshakes == 0 && sim.out.status.delivering);
        }
        sim.buckUA = 2000;
        sim.run(900 - 20);
        assert(sim.out.status.buckReady && sim.s.rehandshakes == 0);
        assert(bit(sim.send(svooc(AskFastchg)), 0));
        const uint64_t allowed = sim.now - 20 - curved;
        sim.pump[0].vbusMv = 2 * sim.pump[0].vbatMv + 150;
        sim.pump[0].ibusMa = sim.pump[1].ibusMa = 2000;
        sim.send(svooc(IsVbusOk));
        assert(sim.pump[0].on() && msbFirst(sim.send(svooc(AskCurrent))) == 61);
        sim.flow(600);
        assert(sim.pump[1].on() && sim.s.rehandshakes == 0 && sim.out.status.delivering);
        const uint64_t last = sim.now - 50;
        while (!sim.s.rehandshakes && sim.now < last + 2000) sim.run(10);
        assert(sim.s.rehandshakes == 1 && !strcmp(sim.s.lastRetry, "frame-timeout"));
        assert(sim.now - last >= 200 && sim.now - last <= 200 + 250 + 10);
        assert(!sim.pump[0].on() && !sim.pump[1].on() && sim.out.status.end == PumpStatus::Running);
        printf("  declined ask: allowed %llu ms after the curve; silent in delivery, re-handshake after %llu ms\n",
               (unsigned long long)allowed, (unsigned long long)(sim.now - last));
    }
    {
        Sim sim;
        sim.open();
        sim.handshake();
        sim.flow(250);
        sim.buckUA = 50000;
        sim.curve();
        const uint64_t curveAt = sim.now - 20;   // the last row, which sets the allow deadline
        assert(!bit(sim.send(svooc(AskFastchg)), 0));
        sim.buckUA = 2000;
        while (!sim.s.rehandshakes && sim.now < curveAt + 6000) sim.run(10);
        assert(sim.s.rehandshakes == 1 && !strcmp(sim.s.lastRetry, "allow-unasked"));
        assert(sim.now - curveAt >= 4000 && sim.now - curveAt <= 4000 + 260);
    }
}
// 30. Suspend stops an active PPS session and reports non-running, buck-released status immediately
// via currentStatus() so ErhaiPower cannot stay stuck with ICL = 0; a subsequent step reopens cleanly.
void suspendStatus() {
    Bench b;
    b.open(5000);
    assert(b.runSuspended(20000));
    assert(b.sim.out.status.end == PumpStatus::Running && b.sim.out.status.delivering && b.sim.out.status.needsBuckOff);
    const uint32_t seq = b.sim.out.status.seen;
    assert(b.sim.s.suspend() == 0);
    const PumpStatus after = b.sim.s.currentStatus();
    assert(after.end != PumpStatus::Running && !after.delivering && !after.needsBuckOff && !after.buckReady);
    assert(after.seen == seq && !b.sim.pump[0].on() && !b.sim.pump[1].on());
    // After wake, once the connector monitor re-admits the port, a fresh session opens cleanly.
    b.sim.in.want.session = false;
    b.sim.in.want.sequence++;
    b.run(100);
    assert(!b.sim.out.status.blocked);
    b.sim.in.want.session = true;
    b.sim.in.want.sequence++;
    b.run(100);
    assert(b.sim.out.status.end == PumpStatus::Running && b.sim.out.status.needsBuckOff);
    printf("  suspend status: PPS stopped cleanly (end=%u, needsBuckOff=%u, seen=%u) and reopens on wake\n",
           unsigned(after.end), unsigned(after.needsBuckOff), after.seen);
}

// 31. The 80 W limits. The request a model gets on a cell at 3.9 V, 50 %, 25 C: 80 W and faster models the 4050/73
// row, a 67 W model its 61 as before.
unsigned entryCode(uint8_t model, int soc = 50, int temp = 250) {
    Sim sim;
    sim.in.gauge.soc = soc;
    sim.in.gauge.temp = temp;
    sim.open();
    sim.handshake(model);
    sim.flow(250);
    assert(sim.out.status.delivering);
    sim.curve();
    sim.buckUA = 2000;
    sim.stepNow();
    sim.send(svooc(AskFastchg));
    sim.pump[0].vbusMv = 2 * sim.pump[0].vbatMv + 150;
    sim.pump[0].ibusMa = sim.pump[1].ibusMa = 2000;
    sim.send(svooc(IsVbusOk));
    // The first request is the source's ceiling, never below the one for now.
    const unsigned ceiling = msbFirst(sim.send(svooc(AskCurrent)));
    const unsigned code = msbFirst(sim.send(svooc(AskCurrent)));
    assert(ceiling >= code);
    return code;
}
struct Change { int mv; unsigned code; };
// A charge from 3.9 V: the pump's Vbat climbs 10 mV a second and both legs carry half the request; each change of
// the request and the Vbat it came at.
std::vector<Change> ladder(uint8_t model, unsigned entry) {
    Sim sim;
    sim.deliver(model, entry);
    std::vector<Change> trace{{3900, entry}};
    for (int mv = 3900; mv <= 4500; mv += 10) {
        sim.pump[0].vbatMv = mv;
        sim.pump[0].vbusMv = 2 * mv + 150;
        sim.flow(1000);
        const unsigned code = msbFirst(sim.frame(svooc(AskCurrent)));
        sim.pump[0].ibusMa = sim.pump[1].ibusMa = int(code) * 50;
        assert(sim.out.status.delivering);
        if (code != trace.back().code) trace.push_back({mv, code});
    }
    return trace;
}
bool operator==(const Change &a, const Change &b) { return a.mv == b.mv && a.code == b.code; }
void eightyWatts() {
    // 0x6c 67 W, 0x2b 66 W, 0x4b and 0x65 80 W, 0x3b and 0x69 100 W, 0x32 120 W.
    assert(entryCode(0x6c) == 61 && entryCode(0x2b) == 60);
    for (uint8_t model : {uint8_t(0x4b), uint8_t(0x65), uint8_t(0x3b), uint8_t(0x69), uint8_t(0x32)})
        assert(entryCode(model) == 73);
    // The 67 W ladder of the 24924 curve, unchanged; 80 W and 100 W hold 73 to 4050 mV, then the same ladder.
    const std::vector<Change> before = {{3900, 61}, {4250, 50}, {4270, 40}, {4290, 39}, {4400, 35}, {4420, 30},
                                        {4440, 29}};
    assert(ladder(0x6c, 61) == before);
    for (uint8_t model : {uint8_t(0x4b), uint8_t(0x3b)}) {
        std::vector<Change> fast = ladder(model, 73);
        assert(fast.size() == before.size() + 1 && fast[0].code == 73 && fast[1] == (Change{4070, 61}));
        fast.erase(fast.begin());
        fast[0].mv = 3900;
        assert(fast == before);
    }
    // From 21 to 35 C the voltage alone picks the step, below and above it the SOC at plug-in too: either side of each
    // boundary.
    struct Edge { int soc, temp; unsigned eighty, sixtySeven; };
    for (const Edge &e : {Edge{30, 159, 48, 48}, Edge{30, 160, 73, 61}, Edge{50, 209, 40, 40}, Edge{50, 210, 73, 61},
                          Edge{50, 349, 73, 61}, Edge{50, 350, 61, 61}, Edge{56, 250, 73, 61}, Edge{100, 250, 73, 61},
                          Edge{56, 349, 73, 61}, Edge{56, 350, 35, 35}, Edge{56, 200, 30, 30},
                          Edge{35, 200, 73, 61}, Edge{36, 200, 40, 40}}) {
        assert(entryCode(0x4b, e.soc, e.temp) == e.eighty);
        assert(entryCode(0x6c, e.soc, e.temp) == e.sixtySeven);
    }
    {   // Warming past 35 C in delivery: the normal_high curve's 61 at once, no new handshake.
        Sim sim;
        sim.deliver(0x4b, 73);
        sim.in.gauge.temp = 351;
        sim.flow(1000);
        assert(msbFirst(sim.frame(svooc(AskCurrent))) == 61 && sim.s.rehandshakes == 0);
    }
    {   // 7.3 A through both legs and 16 A into the battery for 3 s: no abort.
        Sim sim;
        sim.deliver(0x4b, 73);
        sim.pump[0].ibusMa = sim.pump[1].ibusMa = 3650;
        sim.in.gauge.ma = 16000;
        sim.flow(3000);
        assert(sim.out.status.delivering && sim.out.status.end == PumpStatus::Running);
        assert(msbFirst(sim.frame(svooc(AskCurrent))) == 73);
    }
    {   // PPS (24976 pps_ibat_over_third, 55 W row): over 11.4 A into the battery for 8 s ends the session.
        for (int ma : {11400, 11401}) {
            Bench b;
            b.open(5000);
            b.run(5000);
            b.sim.in.gauge.ma = ma;
            b.run(10000);
            const bool ended = b.sim.out.status.end != PumpStatus::Running;
            assert(ended == (ma > 11400));
            if (ended) assert(!strcmp(b.sim.s.lastExit, "battery-overcurrent"));
        }
    }
    printf("  80 W: 80/100 W models 73 to 4050 mV, then the 67 W ladder; 67 W unchanged\n");
}

// 32. The cell's temperature within one session: its table applies at once and nothing renegotiates.
void temperature() {
    auto code = [](Sim &sim) { return msbFirst(sim.frame(svooc(AskCurrent))); };
    {   // At 20 C the current warms the reading over the boundary, and the reading holds ahead of its hysteresis.
        Sim sim;
        sim.in.gauge.temp = 205;
        sim.deliver(0x4b, 73);
        assert(code(sim) == 40);
        for (int i = 0; i < 20; i++) {
            sim.in.gauge.temp = 212;
            sim.flow(500);
            assert(code(sim) == 73);
            sim.in.gauge.temp = 205;
            sim.flow(500);
            assert(code(sim) == 40);
        }
        assert(sim.s.rehandshakes == 0);
    }
    // Cold and warm take the row of the SOC they are met at (56-75 %).
    struct Tight { int temp; unsigned code; };
    for (const Tight &e : {Tight{119, 15}, Tight{40, 15}, Tight{440, 10}}) {
        Sim sim;
        sim.in.gauge.soc = 30;
        sim.deliver(0x4b, 73);
        sim.in.gauge.soc = 60;
        sim.flow(500);
        assert(code(sim) == 73);
        sim.in.gauge.temp = e.temp;
        sim.flow(500);
        assert(code(sim) == e.code);
        sim.in.gauge.temp = 250;
        sim.flow(1000);
        assert(code(sim) == 73 && sim.s.rehandshakes == 0);
    }
    {   // What a trouble took away stays taken in another table.
        Sim sim;
        sim.deliver(0x4b, 73);
        sim.pump[0].ibusMa = 4600;
        sim.flow(400);
        assert(code(sim) == 30);
        sim.pump[0].ibusMa = 1500;
        sim.in.gauge.temp = 360;
        sim.flow(1000);
        assert(code(sim) == 30);
    }
    // A source that keeps its first current, whether it asks again or not. Over the temperature's table, by its range or
    // by the reading ahead of it, it is stopped after 18 samples and gets no such ceiling again until it is unplugged.
    for (bool asks : {false, true}) {
        auto hold = [&](Sim &sim, int ma, uint64_t ms) {
            sim.in.gauge.ma = ma;
            for (uint64_t t = 0; t < ms && sim.out.status.delivering; t += 500) {
                sim.flow(500);
                if (asks) code(sim);
            }
        };
        Sim sim;
        sim.deliver(0x4b, 73);
        sim.pump[0].vbatMv = 4300;   // a lower row of the same table, never asked for: as before
        sim.pump[0].vbusMv = 2 * 4300 + 150;
        hold(sim, 14600, asks ? 5000 : 30000);
        assert(sim.s.rehandshakes == 0 && sim.out.status.delivering);

        Sim ahead;
        ahead.in.gauge.temp = 205;
        ahead.deliver(0x4b, 73);
        ahead.in.gauge.temp = 212;
        hold(ahead, 14600, 30000);
        assert(ahead.s.rehandshakes == 0);
        ahead.in.gauge.temp = 205;
        hold(ahead, 14600, 20000);
        assert(ahead.s.rehandshakes == 1 && !strcmp(ahead.s.lastRetry, "above-request"));

        Sim cold;
        cold.in.gauge.soc = 10;
        cold.in.gauge.temp = 20;
        cold.deliver(0x4b, 73);
        hold(cold, 14600, 15000);
        assert(cold.s.rehandshakes == 0);
        hold(cold, 14600, 5000);
        assert(cold.s.rehandshakes == 1 && !strcmp(cold.s.lastRetry, "above-request") && !cold.pump[0].on());
        cold.negotiate(0x4b, 38);
        hold(cold, 7600, 30000);
        assert(cold.s.rehandshakes == 1 && cold.out.status.delivering);
        cold.detach(true);
        cold.deliver(0x4b, 38);
        cold.detach(false);
        cold.deliver(0x4b, 73);
    }
    printf("  temperature: one session across 21 C, cold and warm by their own SOC row, a source that ignores requests\n");
}

// 33. SUPERVOOC at the charge limit: the request follows the battery current between codes 10 and 35, and every
// protection of a normal session stays.
void plcBypass() {
    auto code = [](Sim &sim) { return msbFirst(sim.frame(svooc(AskCurrent))); };
    {   // The handshake asks for the ceiling, 35, then for 10; from there one step per reading.
        Sim sim;
        sim.in.gauge.soc = 80;
        sim.in.gauge.mv = 4400;
        sim.in.gauge.ma = 0;
        sim.in.want.bypass = true;
        sim.deliver(0x4b, 35);
        assert(code(sim) == 10);
        // Discharging at 2000 mA: up by the most of one step, 5.
        sim.in.gauge.ma = -2000;
        sim.flow(600);
        const unsigned up = code(sim);
        assert(up == 15 && sim.s.rehandshakes == 0);
        sim.flow(600);
        const unsigned up2 = code(sim);
        assert(up2 == 20 && sim.s.rehandshakes == 0);
        // A reading from before the last step changes nothing.
        sim.in.gauge.ageMs = 600;
        sim.flow(550);
        assert(code(sim) == up2);
        sim.in.gauge.ageMs = 0;
        // Nor does one within 100 mA of zero.
        sim.in.gauge.ma = 95;
        sim.flow(1000);
        assert(code(sim) == up2);
        sim.in.gauge.ma = -95;
        sim.flow(1000);
        assert(code(sim) == up2);
        // Charging: down, to 10 and not below.
        sim.in.gauge.ma = 2000;
        sim.flow(600);
        assert(code(sim) == 15);
        sim.flow(600);
        assert(code(sim) == 10);
        sim.flow(600);
        assert(code(sim) == 10);
        // The undercurrent protection stays armed on both pumps (bit 7 clear).
        sim.pump[0].ibusMa = 1000;
        sim.pump[1].ibusMa = 1000;
        sim.in.gauge.ma = 0;
        sim.flow(600);
        assert(!(sim.pump[0].r[sc8547a::kIbusOcpUcp] & 0x80) && !(sim.pump[1].r[sc8547a::kIbusOcpUcp] & 0x80));
        // A source that gives nothing is still handshaken again.
        sim.pump[0].ibusMa = 150;
        sim.pump[1].ibusMa = 0;
        sim.flow(1500);
        assert(sim.s.rehandshakes == 1 && !strcmp(sim.s.lastRetry, "no-load"));
    }
    {   // From a normal charge into the bypass within the session.
        Sim sim;
        sim.in.gauge.soc = 80;
        sim.in.gauge.mv = 4300;
        sim.in.gauge.ma = 5000;
        sim.deliver(0x4b, 73);
        const unsigned normalCode = code(sim);
        assert(normalCode > 10);
        sim.in.want.bypass = true;
        sim.flow(600);
        assert(sim.s.rehandshakes == 0 && code(sim) < normalCode);
        sim.flow(6000);
        assert(sim.s.rehandshakes == 0 && code(sim) == 10);
    }
    {   // One reading over the limit at code 10 ends the session: there is no lower code.
        Sim sim;
        sim.in.gauge.soc = 80;
        sim.in.gauge.mv = 4300;
        sim.in.gauge.ma = 0;
        sim.in.want.bypass = true;
        sim.deliver(0x4b, 35);
        assert(code(sim) == 10);
        sim.pump[0].ibusMa = 8000;
        sim.flow(300);
        assert(!sim.pump[0].on() && !strcmp(sim.s.lastExit, "adc-limit-or-io"));
    }
    {   // A source that never comes to ask for the lower request.
        Sim sim;
        sim.in.gauge.soc = 80;
        sim.in.gauge.mv = 4300;
        sim.in.gauge.ma = 0;
        sim.in.want.bypass = true;
        sim.deliver(0x4b, 35);
        sim.in.gauge.ma = -3000;
        sim.flow(600);
        assert(code(sim) == 15);
        // Its 1700 mA of bus fit the 15 it was told with the margin of 400 mA, not the 10 it did not ask for. At one
        // frame in 180 ms the prompt after seven samples must not start the count again.
        sim.in.gauge.ma = 3400;
        for (int i = 0; i < 120 && sim.out.status.delivering; i++) {
            sim.frame(svooc(GetBattVol));
            sim.run(180);
        }
        assert(sim.s.rehandshakes == 1 && !strcmp(sim.s.lastRetry, "above-request"));
    }
    {   // Leaving the bypass at 44.5 C: the warm table's 3200 mA are below the ceiling, so the session goes on.
        Sim sim;
        sim.in.gauge.soc = 55;
        sim.in.gauge.mv = 3900;
        sim.in.gauge.ma = 0;
        sim.in.want.bypass = true;
        sim.deliver(0x4b, 35);
        sim.in.gauge.temp = 445;
        sim.in.want.bypass = false;
        sim.flow(600);
        assert(sim.s.rehandshakes == 0 && sim.out.status.delivering && code(sim) == 32);
    }
    {   // A normal charge that had to go below 1000 mA cannot go on in the bypass.
        Sim sim;
        sim.in.gauge.soc = 80;
        sim.in.gauge.mv = 4300;
        sim.in.gauge.ma = 1000;
        sim.deliver(0x4b, 73);
        sim.pump[0].vbatMv = 4500;
        sim.pump[0].vbusMv = 2 * 4500 + 150;
        sim.flow(3000);
        while (sim.out.status.delivering && code(sim) >= 10) {
            sim.pump[0].ibusMa = 8000;
            sim.flow(250);
            sim.pump[0].ibusMa = 1000;
            sim.flow(250);
        }
        assert(sim.out.status.delivering && code(sim) < 10);
        sim.in.want.bypass = true;
        sim.flow(300);
        assert(!sim.pump[0].on() && !strcmp(sim.s.lastExit, "cell-envelope-or-adc"));
    }
    {   // Crossing 44 C, the warm table's row for 4125 mV, 1000 mA, applies at once.
        Sim sim;
        sim.in.gauge.soc = 55;
        sim.in.gauge.mv = 4125;
        sim.in.gauge.ma = 0;
        sim.in.want.bypass = true;
        sim.deliver(0x4b, 35);
        sim.pump[0].vbatMv = 4125;
        sim.pump[0].vbusMv = 2 * 4125 + 150;
        sim.in.gauge.ma = -4000;
        sim.flow(600); code(sim);
        sim.flow(600); code(sim);
        sim.flow(600);
        assert(code(sim) >= 20);
        sim.in.gauge.temp = 445;
        sim.flow(500);
        assert(code(sim) == 10 && sim.s.rehandshakes == 0);
    }
    {   // The low-current full (at 25 C 4505 mV and up to 1550 mA for more than 6 s) does not count in the bypass, and
        // starts anew after it.
        Sim sim;
        sim.in.gauge.soc = 80;
        sim.in.gauge.temp = 250;
        sim.in.gauge.mv = 4400;
        sim.in.gauge.ma = 2000;
        sim.deliver(0x4b, 73);
        sim.pump[0].vbatMv = 4450;
        sim.pump[0].vbusMv = 2 * 4450 + 150;
        sim.in.gauge.mv = 4520;
        sim.in.gauge.ma = 1000;
        sim.flow(4500);
        assert(sim.out.status.delivering && sim.out.status.end == PumpStatus::Running);
        sim.in.want.bypass = true;
        sim.in.gauge.ma = 0;
        sim.flow(8000);
        assert(sim.out.status.delivering && sim.out.status.end == PumpStatus::Running);
        sim.in.want.bypass = false;
        sim.in.gauge.ma = 1000;
        sim.flow(4500);
        assert(sim.out.status.delivering && sim.out.status.end == PumpStatus::Running);
        sim.flow(4000);
        assert(!sim.out.status.delivering && sim.out.status.end == PumpStatus::Tail &&
               !strcmp(sim.s.lastExit, "low-current-full"));
    }
    {   // Leaving the bypass at 4400 mV: the curve's 2900 mA are below the ceiling, so the session goes on.
        Sim sim;
        sim.in.gauge.soc = 80;
        sim.in.gauge.mv = 4400;
        sim.in.gauge.ma = 0;
        sim.in.want.bypass = true;
        sim.deliver(0x4b, 35);
        sim.pump[0].vbatMv = 4400;
        sim.pump[0].vbusMv = 2 * 4400 + 150;
        sim.flow(1000);
        sim.in.want.bypass = false;
        sim.flow(1000);
        assert(sim.s.rehandshakes == 0 && sim.out.status.delivering && code(sim) == 29);
    }
    {   // At 3900 mV the curve allows 7300 mA: a new handshake for them.
        Sim sim;
        sim.in.gauge.soc = 55;
        sim.in.gauge.mv = 3900;
        sim.in.gauge.ma = 0;
        sim.in.want.bypass = true;
        sim.deliver(0x4b, 35);
        sim.flow(1000);
        sim.in.want.bypass = false;
        sim.flow(600);
        assert(sim.s.rehandshakes == 1 && !strcmp(sim.s.lastRetry, "bypass-exit-ceiling"));
    }
    {   // A voltage limit in the bypass is no end of a charge: the pump path stays open for the attachment.
        Sim sim;
        sim.in.gauge.soc = 80;
        sim.in.gauge.temp = 250;
        sim.in.gauge.mv = 4300;
        sim.in.gauge.ma = 0;
        sim.in.want.bypass = true;
        sim.deliver(0x4b, 35);
        sim.pump[0].vbatMv = 4560;
        sim.pump[0].vbusMv = 2 * 4560 + 150;
        sim.flow(4000);
        assert(!sim.out.status.delivering && sim.out.status.end == PumpStatus::Failed &&
               !strcmp(sim.s.lastExit, "cp-voltage-full"));

        Sim bt;
        bt.in.gauge.soc = 80;
        bt.in.gauge.temp = 250;
        bt.in.gauge.mv = 4300;
        bt.in.gauge.ma = 0;
        bt.in.want.bypass = true;
        bt.deliver(0x4b, 35);
        bt.in.gauge.mv = 4600;
        bt.flow(1000);
        assert(!bt.out.status.delivering && bt.out.status.end == PumpStatus::Failed &&
               !strcmp(bt.s.lastExit, "buck-tail"));
    }
    {   // A source that does not lower its current is asked for 1000 mA from the start.
        Sim sim;
        sim.in.gauge.soc = 80;
        sim.in.gauge.mv = 4300;
        sim.in.gauge.ma = 0;
        sim.in.want.bypass = true;
        sim.deliver(0x4b, 35);
        sim.in.gauge.ma = -3000;
        sim.flow(600);
        assert(code(sim) == 15);
        sim.in.gauge.ma = 3400;
        for (int i = 0; i < 20 && sim.out.status.delivering; i++) {
            sim.frame(svooc(GetBattVol));
            sim.flow(1000);
        }
        assert(sim.s.rehandshakes == 1 && !strcmp(sim.s.lastRetry, "above-request"));
        sim.in.gauge.ma = 0;
        sim.flow(500);
        sim.negotiate(0x4b, 10);
        assert(code(sim) == 10);
    }
    {   // A latched OVP or OCP ends the pump path as ever.
        Sim sim;
        sim.in.gauge.soc = 80;
        sim.in.gauge.mv = 4300;
        sim.in.gauge.ma = 0;
        sim.in.want.bypass = true;
        sim.deliver(0x4b, 35);
        sim.pump[0].r[sc8547a::kFlags] = 0x80;
        sim.flow(500);
        assert(sim.out.status.faulted && sim.out.status.end == PumpStatus::Failed &&
               !sim.pump[0].on() && !strcmp(sim.s.lastExit, "hw-ovp-ocp"));
    }
    printf("  charge limit: the request follows the load, ceilings, protections and the way back to a normal charge\n");
}
}  // namespace

int main() {
    frames();
    handshake();
    notSvooc();
    armFailure();
    slowAdapter();
    delivering();
    full();
    protections();
    unplug();
    retention();
    attachment();
    staleGauge();
    config();
    fence();
    ppsEntry();
    ppsSources();
    ppsSingle();
    ppsRise();
    ppsExhausted();
    ppsSlowWalk();
    ppsNoSwitch();
    ppsIdle();
    ppsLimited();
    ppsCeiling();
    ppsOvp();
    ppsOvpOnStop();
    ppsCollapse();
    ppsFull();
    irqDefers();
    declinedAsk();
    suspendStatus();
    eightyWatts();
    temperature();
    plcBypass();
    puts("pump session: 33 scenarios ok");
}
