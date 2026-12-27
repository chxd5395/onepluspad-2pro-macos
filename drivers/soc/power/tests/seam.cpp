// SPDX-License-Identifier: BSD-2-Clause-Patent
// The pump session and the charge model run together through ChargePump.h, against a millisecond model of the two
// pumps, the adapter (a SUPERVOOC brick, a PD charger with a PPS APDO and a cable, an HVDCP charger), the charger
// firmware and the shell between them. The shell does what the drivers must: it passes the model's want to step(),
// wakes the pump when the want changes and refreshes the model soon after the status changes (both compared whole).
// Build:
// c++ -std=c++17 -fsanitize=address,undefined -I.. -I../pump -I../protocol seam.cpp
// Run one scenario by naming it; without an argument all run. Each prints what it expects and what happened.
#include "PumpSession.h"
#include "ChargeModel.h"
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <tuple>
#include <vector>
using namespace erhaipump;
namespace ep = erhaipower;
using ep::PumpStatus;
using ep::PumpWant;

static uint8_t svooc(uint8_t mesg) { return uint8_t(0x04 << 5 | mesg << 1); }
static unsigned logical(uint16_t word) {
    const unsigned field = unsigned(word & 3) << 8 | word >> 8;
    unsigned v = 0;
    for (unsigned k = 0; k < 10; k++) v |= ((field >> (9 - k)) & 1) << k;
    return v;
}
static unsigned data(uint16_t w) { return logical(w) >> 3; }
static bool bit(uint16_t w, unsigned n) { return (data(w) >> n) & 1; }
static unsigned msbFirst(uint16_t w) {
    unsigned v = 0;
    for (unsigned k = 0; k < 7; k++) v |= ((data(w) >> k) & 1) << (6 - k);
    return v;
}
static uint16_t challengeCode(unsigned id, unsigned tmp) {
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

struct Chip {
    uint8_t r[256] = {};
    uint64_t lastAccess = 0;
    int ibusMa = 0;
    Chip() { r[0x36] = 0x67; }
    bool on() const { return r[0x07] & 0x80; }
};

struct World {
    uint64_t now = 1000;
    // pumps
    Chip chip[2];
    bool routed = false;
    unsigned routedToPump = 0;             // routeDpdm(true) calls
    int failChip = -2; uint8_t failReg = 0; uint64_t failUntil = 0;
    int temps[2] = {30000, 30000};
    // source
    int vbusMv = 5000;
    bool plugged = true;
    bool pd = false;
    int adapterType = 2;                   // DCP; PD sources report 17
    int realType = -1;
    unsigned usbMaxUA = 0;
    uint64_t cutUntil = 0;
    // cell
    int cellMv = 3900, soc = 50, tempDdc = 250, cpExtraMv = 0, buckMa = 2000, loadMa = 0;
    // The gauge's thermistor reads whole degrees and rises with the current: on the tablet 1 C from 3 A, 2 C from
    // 6 A and 4 C from 10 A, gone with the current.
    bool tempFollowsLoad = false;
    int gaugeTemp() const {
        const int ma = tempFollowsLoad ? batteryMa() : 0;
        return tempDdc + (ma >= 10000 ? 40 : ma >= 6000 ? 20 : ma >= 3000 ? 10 : 0);
    }
    // charger firmware
    uint32_t icl = 1500000; bool chgEn = true; uint32_t fcc = 4000000;
    bool fwInFlight = false; uint64_t ackAt = 0; ep::Write pending;
    // the two halves and the shell
    Session *s = nullptr;
    ep::ChargeModel m;
    PumpStatus st;
    PumpWant lastWant;
    uint64_t nextPump = 1000, nextModel = 1000;
    unsigned modelPeriodRising = 1000;
    uint64_t readyAfter = 0;
    unsigned limit = 0;
    bool pumpSuspended = false;
    // adapter
    enum AState { AIdle, AHand, AAsk, AVbus, ACur, ARun } as = AIdle;
    size_t si = 0;
    unsigned armSeen = 0, armGen = 0;
    uint64_t nextFrame = 0;
    unsigned id = 0, tmp = 0; uint16_t code = 0;
    unsigned curCode = 0;
    bool needCur = false;
    bool adapterSvooc = true;
    bool ccFromVbus = false;               // a USB-A brick: the cable pulls CC up from VBUS, so a cut reads as unplugged
    uint64_t quitMs = 0, runAt = 0;        // the adapter goes silent this long into a session, 0 never
    unsigned cuts = 0;
    bool asksOnce = false;                 // the adapter never asks for the current again
    bool keepsFirst = false;               // ... or asks, and stays at a session's first request
    bool cutAtTail = false;                // the adapter cuts VBUS the moment the pump reports its tail
    // PD list: 5 V, 9 V when fixed9, an APDO when apdoMa (3.3-11 V by default). USB property 36 is ppsGrantMa (0:
    // unknown). The firmware's PPS contract is USB properties 49, 34 and 35: the source holds the requested voltage
    // up to the requested current, ppsCeilMv caps what it really gives (0: none), the cable drops lineMohm.
    bool fixed9 = true;
    unsigned apdoMa = 0, ppsGrantMa = 0;
    int apdoMinMv = 3300, apdoMaxMv = 11000, lineMohm = 120, ppsCeilMv = 0;
    bool ppsEn = false, refusePps = false; int ppsReqMv = 0; unsigned ppsReqMa = 0;
    unsigned ppsBusMa = 0;                 // into the pumps
    unsigned pumpAcceptMa = 0;             // the most the switching pumps draw, 0 no limit
    // A PPS source that switches its output off, instead of limiting its current, once its load passes the
    // requested current; the buck's input is its charge current times the cell over VBUS, within ICL.
    bool ppsTrip = false;
    // A DCP that is HVDCP too: the firmware detects it when asked (BATT_SET_QC 0) and then reports 0x81; a 9 V request
    // raises VBUS unless qcStuck.
    bool hvdcp = false, qcStuck = false;
    // observations
    uint64_t overlapMs = 0;
    unsigned pdoWhilePump = 0, tailsTaken = 0, opens = 0, icl2aAfter = 0;
    unsigned frames = 0, responseReports = 0;
    unsigned ppsRefusals = 0, qcProbes = 0, outsideApdo = 0, ppsOpens = 0, aicls = 0, ppsTrips = 0;
    uint64_t buckOnPpsMs = 0;              // the buck input drew from a raised PPS contract
    uint64_t revertedAt = 0; ep::Write revertWrite;   // the decision that completed a PPS revert, and its write
    uint64_t curveAt = 0, readyAt = 0, deliverAt = 0;
    std::vector<std::string> events;
    bool logModel = false;

    void ev(const char *fmt, ...) __attribute__((format(printf, 2, 3))) {
        char b[256]; va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
        char t[300]; snprintf(t, sizeof t, "%7llu %s", (unsigned long long)now, b);
        events.push_back(t);
    }
    bool online() const { return plugged && vbusMv > 0 && now >= cutUntil; }
    bool pumpOn() const { return chip[0].on() || chip[1].on(); }
    int pumpBusMa(int c) const { return chip[c].on() ? chip[c].ibusMa : 0; }
    bool buckActive() const { return online() && icl != 0 && chgEn; }
    int batteryMa() const { return 2 * (pumpBusMa(0) + pumpBusMa(1)) + (buckActive() ? buckMa : 0) - loadMa; }
    unsigned buckInMa() const {
        if (!buckActive() || vbusMv <= 0) return 0;
        const unsigned ma = unsigned(buckMa * cellMv / vbusMv), cap = icl / 1000;
        return ma < cap ? ma : cap;
    }
    // At the pumps' input: in 2:1 the bus sits 100 mV + 0.2 mV/mA above twice the cell, below the source by the
    // cable's drop; the source in current limit sags to it.
    int busMv() const {
        const int pumped = 2 * cellMv + 100 + int(ppsBusMa) / 5;
        return ppsBusMa && pumped < vbusMv ? pumped : vbusMv;
    }
    // What a PPS source drives into switching pumps.
    void ppsLoad() {
        if (!ppsEn) return;
        int ma = online() && pumpOn() ? (vbusMv - 2 * cellMv - 100) * 1000 / (200 + lineMohm) : 0;
        if (ma < 0) ma = 0;
        if (ma > int(ppsReqMa)) ma = int(ppsReqMa);
        if (pumpAcceptMa && ma > int(pumpAcceptMa)) ma = int(pumpAcceptMa);
        ppsBusMa = unsigned(ma);
        const bool s1 = chip[1].on();
        chip[0].ibusMa = s1 ? ma / 2 : ma;
        chip[1].ibusMa = s1 ? ma - ma / 2 : 0;
    }
    uint8_t read(unsigned c, uint8_t reg) {
        Chip &x = chip[c];
        x.lastAccess = now;
        auto code = [&](uint8_t rg) -> unsigned {
            switch (rg) {
            case 0x13: return unsigned(pumpBusMa(c) * 1000 / 1875);
            case 0x15: return unsigned((online() ? busMv() : 0) * 100 / 375);
            case 0x19: case 0x1b:
                return unsigned((cellMv + cpExtraMv + (x.on() ? (ppsEn ? int(ppsBusMa) / 20 : 150) : 0)) * 100 / 125);
            }
            return 0;
        };
        if (reg == 0x13 || reg == 0x15 || reg == 0x19 || reg == 0x1b) return uint8_t(code(reg) >> 8);
        if (reg == 0x14 || reg == 0x16 || reg == 0x1a || reg == 0x1c) return uint8_t(code(uint8_t(reg - 1)) & 0xff);
        if (reg == 0x06) return x.on() ? 0x04 : 0;
        const uint8_t v = x.r[reg];
        if (reg == 0x0f) x.r[reg] = 0;
        return v;
    }
    int write(unsigned c, uint8_t reg, uint8_t v) {
        Chip &x = chip[c];
        x.lastAccess = now;   // a NACKed transfer may still have reached the chip
        if (int(c) == failChip && reg == failReg && now < failUntil) return -5;
        if (reg == 0x07 && (v & 0x40)) { Chip f; memcpy(x.r, f.r, sizeof x.r); return 0; }
        if (c == 0 && reg == 0x2b && v == 0x81) armGen++;
        x.r[reg] = v;
        return 0;
    }
    static World *of(void *c) { return static_cast<World *>(c); }
    Hardware hw() {
        return {this,
            [](void *c, unsigned chip, uint8_t reg, uint8_t *v) { *v = of(c)->read(chip, reg); return 0; },
            [](void *c, unsigned chip, uint8_t reg, uint8_t v) { return of(c)->write(chip, reg, v); },
            [](void *c, unsigned chip, uint8_t reg, uint16_t *v) {
                World *w = of(c);
                *v = uint16_t(w->read(chip, reg) | w->read(chip, uint8_t(reg + 1)) << 8);
                return 0;
            },
            [](void *c, unsigned chip, uint8_t reg, uint16_t v) {
                World *w = of(c);
                const int a = w->write(chip, reg, uint8_t(v));
                const int b = w->write(chip, uint8_t(reg + 1), uint8_t(v >> 8));
                return a ? a : b;
            },
            [](void *c, bool pump) {
                World *w = of(c);
                w->routed = pump; w->routedToPump += pump;
                w->ev("route %s", pump ? "pump" : "soc");
                return 0;
            },
            [](void *c, unsigned which, int *mc) { *mc = of(c)->temps[which]; return 0; },
            [](void *c) { return of(c)->now; },
            [](void *) { return uint16_t(0x2a55); }};
    }
    World() {
        m.fixedMv = 9000; m.maxInputUA = 3000000; m.pumpSourceUA = 2000000;
        s = new Session(hw(), {4850000, 4500000});
        assert(s->probe(true, true));
    }
    ~World() { delete s; }

    ep::Facts facts() {
        ep::Facts f;
        f.battery.known = true; f.battery.mv = cellMv; f.battery.ma = batteryMa(); f.battery.temp = gaugeTemp();
        f.battery.capacity = unsigned(soc * 100); f.battery.cycles = 10; f.battery.qualified = true;
        f.battery.fccKnown = f.battery.fccMaxKnown = f.battery.enableKnown = true;
        f.battery.fccUA = fcc; f.battery.fccMaxUA = 6000000; f.battery.enable = chgEn;
        f.usb.known = true; f.usb.online = online(); f.usb.vbusUV = online() ? uint32_t(vbusMv) * 1000 : 0;
        f.usb.adapterType = online() ? uint32_t(adapterType) : 0; f.usb.iclUA = icl;
        f.usb.realKnown = realType >= 0; f.usb.realType = f.usb.realKnown ? uint32_t(realType) : 0;
        f.usb.maxKnown = usbMaxUA != 0; f.usb.maxUA = usbMaxUA;
        f.usb.ibusKnown = true; f.usb.ibusUA = buckActive() ? 1200000 : 1000;
        f.usb.cidKnown = true; f.usb.cid = plugged;
        f.port.known = true; f.port.connected = f.port.sink = plugged && (!ccFromVbus || online());
        if (pd && online()) {
            f.port.pd = true;
            f.port.pdo[f.port.pdos++] = (5000 / 50) << 10 | 300;
            if (fixed9) f.port.pdo[f.port.pdos++] = (9000 / 50) << 10 | 200;
            if (apdoMa)
                f.port.pdo[f.port.pdos++] = 0xcu << 28 | uint32_t(apdoMaxMv / 100) << 17 | uint32_t(apdoMinMv / 100) << 8 |
                    apdoMa / 50;
            f.usb.ppsMaxKnown = true; f.usb.ppsMaxMa = ppsGrantMa;
        }
        f.pump = st;
        f.limit = limit;
        if (now < readyAfter) f.pump.ready = false;
        return f;
    }
    // The charger firmware answers a write in 30 ms; a refresh cycle follows it.
    void modelCycle() {
        if (fwInFlight) {
            if (now < ackAt) { nextModel = ackAt; return; }
            fwInFlight = false;
            const ep::Write w = pending;
            if (w.lever == ep::Icl) { icl = w.value; ev("fw ICL=%u", w.value); }
            if (w.lever == ep::ChgEn) { chgEn = w.value; ev("fw CHG_EN=%u", w.value); }
            if (w.lever == ep::Fcc) fcc = w.value;
            if (w.lever == ep::Pdo) {
                if (pumpOn()) { pdoWhilePump++; ev("PDO %u requested while a pump switches", w.value); }
                ev("fw PDO=%u", w.value);
                if (pd && w.value == 9000 && online()) vbusMv = 9000;
                if (w.value == 5000 && online()) vbusMv = 5000;
            }
            // PPS requests: inside the APDO, with PPS on.
            int result = 0;
            if (w.lever == ep::PpsEn) ppsEn = w.value;
            if (w.lever == ep::PpsMv || w.lever == ep::PpsMa) {
                const bool inside = w.lever == ep::PpsMv ? int(w.value) >= apdoMinMv && int(w.value) <= apdoMaxMv
                                                          : w.value && w.value <= apdoMa;
                if (!inside && pd && apdoMa) outsideApdo++;
                if (!online() || !pd || !apdoMa || !ppsEn || !inside || refusePps) {
                    result = -22; ppsRefusals++;
                    ev("fw PPS %s=%u refused", w.lever == ep::PpsMv ? "mV" : "mA", w.value);
                } else if (w.lever == ep::PpsMv) {
                    ppsReqMv = int(w.value);
                    vbusMv = ppsCeilMv && ppsReqMv > ppsCeilMv ? ppsCeilMv : ppsReqMv;
                    if (logModel) ev("fw PPS %d mV, VBUS %d mV", ppsReqMv, vbusMv);
                } else {
                    ppsReqMa = w.value;
                    if (logModel) ev("fw PPS %u mA", ppsReqMa);
                }
            }
            if (w.lever == ep::QcDetect) {
                qcProbes++;
                if (hvdcp && !pd && online()) { adapterType = 0x81; ev("fw HVDCP detected"); }
            }
            if (w.lever == ep::Qc) {
                ev("fw QC=%u", w.value);
                if (w.value == 9000 && adapterType == 0x81 && online() && !qcStuck) vbusMv = 9000;
                if (w.value == 5000 && online()) vbusMv = 5000;
            }
            if (w.lever == ep::Aicl) aicls++;
            m.ack(result, now);
            nextModel = now + 150;
            return;
        }
        const ep::Facts f = facts();
        const bool tail = m.supply.pump.tail, dirty = m.supply.ppsDirty;
        const ep::Write w = m.decide(f, now);
        const PumpWant &want = m.pumpWant;
        if (m.supply.pump.tail && !tail) { tailsTaken++; ev("model takes the tail"); }
        if (want.session != lastWant.session) {
            opens += want.session; ppsOpens += want.session && want.kind == PumpWant::Pps;
            ev("model want.session=%d (path %d)", want.session, m.supply.path);
        }
        if (dirty && !m.supply.ppsDirty) {
            revertedAt = now; revertWrite = w;
            ev("model PPS reverted, path %d, write lever %d = %u", m.supply.path, w.valid ? w.lever : -1, w.value);
        }
        if (want.attachment != lastWant.attachment) ev("model attachment %u", want.attachment);
        if (want.online != lastWant.online) ev("model online=%d", want.online);
        // The shell wakes the pump when the want changes.
        if (!(want == lastWant) || want.buckSampled) nextPump = now;
        lastWant = want;
        if (w.valid) {
            if (logModel) ev("model write lever %d = %u", w.lever, w.value);
            if (w.lever == ep::Icl && w.value == 2000000) icl2aAfter++;
            fwInFlight = true; pending = w; ackAt = now + 30;
            nextModel = ackAt;
        } else {
            nextModel = now + (m.rising(f) ? modelPeriodRising : 4000);
        }
    }
    void pumpStep() {
        if (pumpSuspended) { nextPump = ~0ULL; return; }
        Input in;
        in.want = m.pumpWant;
        in.gauge = {true, soc, gaugeTemp(), cellMv, batteryMa(), 0};
        const PumpStatus old = st;
        const Output out = s->step(in);
        st = out.status;
        responseReports += st.responded;
        if (st.end != old.end) {
            ev("pump end %d -> %d (%s)", old.end, st.end, s->lastExit ? s->lastExit : "-");
            if (st.end == PumpStatus::Tail && cutAtTail) cutVbus();
        }
        if (st.needsBuckOff != old.needsBuckOff) { ev("pump needsBuckOff=%d", st.needsBuckOff); if (st.needsBuckOff) curveAt = now; }
        if (st.buckReady != old.buckReady) { ev("pump buckReady=%d", st.buckReady); if (st.buckReady) readyAt = now; }
        if (st.delivering != old.delivering) { ev("pump delivering=%d", st.delivering); if (st.delivering) deliverAt = now; }
        nextPump = now + (out.nextMs == Session::kIdle ? 250 : out.nextMs == 0 ? 1 : out.nextMs < 50 ? out.nextMs : 50);
        // A changed status or a recheck refreshes the model after one battery manager round trip.
        const bool changed = !(st == old);
        if ((out.recheck || changed) && nextModel > now + 150) nextModel = now + 150;
    }
    void cutVbus() {
        ev("adapter: link lost, VBUS cut 1150 ms");
        cutUntil = now + 1150; vbusMv = 5000; cuts++;
        chip[0].ibusMa = chip[1].ibusMa = 0;
    }
    uint16_t frame(uint8_t rx) {
        frames++;
        chip[0].r[0x2e] = rx; chip[0].r[0x2f] = 0x02;
        if (s->irq(now)) pumpStep();
        return uint16_t(chip[0].r[0x2c] | chip[0].r[0x2d] << 8);
    }
    void adapter() {
        if (now < nextFrame) return;
        const bool armed = routed && chip[0].r[0x2b] == 0x81 && online();
        if (!adapterSvooc) { nextFrame = now + 50; return; }
        if (!armed) {
            if (as == ARun || as == ACur || as == AVbus) cutVbus();
            as = AIdle; nextFrame = now + 20; return;
        }
        if (armGen != armSeen) {
            armSeen = armGen;
            if (as == ARun || as == ACur || as == AVbus) { cutVbus(); as = AIdle; return; }   // it resets from a raised VBUS
            as = AHand; si = 0; nextFrame = now + 100;
            vbusMv = 5000;
            chip[0].ibusMa = chip[1].ibusMa = 0;
            return;
        }
        switch (as) {
        case AIdle: nextFrame = now + 20; return;
        case AHand:
            switch (si) {
            case 0: frame(0xa8); break;
            case 1: id = data(frame(svooc(Ident))); break;
            case 2: tmp = data(frame(svooc(0))); code = challengeCode(id, tmp); break;
            case 3: case 4: case 5: case 6: frame(svooc(uint8_t((code >> (12 - 4 * (si - 3))) & 0xf))); break;
            case 7: frame(svooc(TellModel)); break;
            case 8: frame(svooc(0x6)); break;
            case 9: frame(svooc(0xc)); break;
            case 10: frame(svooc(AskBatModel)); break;
            default:
                frame(svooc(0));
                if (si == 16) as = AAsk;
            }
            si++; nextFrame = now + 20; return;
        case AAsk:
            if (bit(frame(svooc(AskFastchg)), 0)) { as = AVbus; ev("adapter: allowed"); }
            else frame(svooc(GetBattVol));
            nextFrame = now + 50; return;
        case AVbus: {
            const uint16_t r = frame(svooc(IsVbusOk));
            if (bit(r, 1) && bit(r, 2)) { as = ACur; ev("adapter: vbus normal"); }
            else if (bit(r, 2)) vbusMv = 2 * cellMv + 150;
            else vbusMv -= 50;
            nextFrame = now + 50; return;
        }
        case ACur:
        case ARun: {
            if (as == ACur) runAt = now;
            if (quitMs && now >= runAt + quitMs) { nextFrame = now + 50; return; }
            if (as == ACur || needCur) {
                const unsigned asked = msbFirst(frame(svooc(AskCurrent)));
                if (as == ACur || !keepsFirst) curCode = asked;
                needCur = false;
                if (as == ACur) ev("adapter: current code %u", curCode);
                as = ARun;
            } else {
                const uint16_t r = frame(svooc(GetBattVol));
                if ((data(r) & 0x7f) == 0x7f) needCur = !asksOnce;
            }
            const int total = int(curCode) * 100;
            const bool s1 = chip[1].on();
            chip[0].ibusMa = s1 ? total / 2 : total;
            chip[1].ibusMa = s1 ? total / 2 : 0;
            nextFrame = now + 50; return;
        }
        }
    }
    void watchdog() {
        for (int c = 0; c < 2; c++) {
            Chip &x = chip[c];
            if (x.on() && (x.r[0x09] & 7) && now >= x.lastAccess + 1000) {
                x.r[0x07] &= ~0x80; ev("chip%d watchdog expired: CHG_EN off", c);
            }
        }
    }
    void tick() {
        watchdog();
        if (cutUntil && now >= cutUntil) { cutUntil = 0; ev("VBUS back at 5 V"); }
        adapter();
        ppsLoad();
        if (ppsEn && ppsReqMv > 5000 && ppsReqMa && online() && buckActive()) {
            buckOnPpsMs++;
            if (ppsTrip && ppsBusMa + buckInMa() > ppsReqMa) {
                ppsTrips++;
                ev("source: %u mA over a %u mA request, output off", ppsBusMa + buckInMa(), ppsReqMa);
                ppsEn = false; ppsReqMv = 0; ppsReqMa = 0;
                cutVbus();
            }
        }
        if (now >= nextPump) pumpStep();
        if (now >= nextModel) modelCycle();
        if (pumpOn() && buckActive()) {
            if (!overlapMs) ev("OVERLAP: a pump switches while the buck draws (ICL %u)", icl);
            overlapMs++;
        }
    }
    void run(uint64_t ms) { for (uint64_t e = now + ms; now < e; now++) tick(); }
    template <class F> bool until(F f, uint64_t ms) {
        for (uint64_t e = now + ms; now < e; now++) { tick(); if (f()) return true; }
        return false;
    }
    bool delivering() { return until([&] { return chip[0].on() && as == ARun; }, 20000); }
    void dump(size_t from = 0) { for (size_t i = from; i < events.size(); i++) puts(events[i].c_str()); }
};

static bool verbose = false;
static unsigned failed = 0;
// One line per scenario: what it expects, what happened.
static void report(const char *name, bool ok, const char *expect, const char *fmt, ...) __attribute__((format(printf, 4, 5)));
static void report(const char *name, bool ok, const char *expect, const char *fmt, ...) {
    char b[512]; va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
    printf("%-9s %s | expect: %s | got: %s\n", name, ok ? "PASS" : "FAIL", expect, b);
    failed += !ok;
}

int main(int argc, char **argv) {
    const char *only = nullptr;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "-v")) verbose = true;
        else only = argv[i];
    }
    auto want = [&](const char *n) { return !only || !strcmp(only, n); };

    if (want("normal")) {   // SVOOC brick: delivery, then the pump's own full (cp-voltage-full) and the buck tail.
        World w;
        const bool ok = w.delivering();
        const uint64_t ready = w.readyAt - w.curveAt;
        w.run(5000);
        const uint32_t attachment = w.m.pumpWant.attachment;
        const size_t mark = w.events.size();
        w.cellMv = 4420;   // cp Vbat 4570 > 4550
        w.until([&] { return w.m.supply.pump.tail; }, 10000);
        w.run(20000);
        if (verbose) w.dump(mark);
        report("normal", ok && ready < 4000 && !w.overlapMs && w.tailsTaken == 1 && w.m.cell.ffc() &&
               w.m.pumpWant.attachment == attachment && !w.m.pumpWant.session && w.opens == 1,
               "delivers, curve->buck ready < 4 s, no overlap, one tail, FFC stage, attachment kept, no reopen",
               "delivered %d, curve->ready %llu ms, overlap %llu ms, tails %u, cell phase %d, attachment +%u, session %d, opens %u",
               ok, (unsigned long long)ready, (unsigned long long)w.overlapMs, w.tailsTaken, w.m.cell.phase,
               w.m.pumpWant.attachment - attachment, w.m.pumpWant.session, w.opens);
    }
    // A protection exit whose CHG_EN-off write is NACKed: the pump is fenced for its 1 s watchdog.
    for (int variant = 0; variant < 3; variant++) {
        const char *name = variant == 2 ? "nackpd" : variant ? "nack2" : "nack";
        if (!want(name)) continue;
        World w; w.logModel = true;
        if (variant == 1) w.readyAfter = 9000;   // the cell plan is applied before the session opens
        if (variant == 2) { w.pd = true; w.adapterType = 17; }
        const bool delivered = w.delivering();
        w.run(3000);
        const size_t mark = w.events.size();
        w.failChip = 0; w.failReg = 0x07; w.failUntil = w.now + 5000;
        w.cpExtraMv = 800;                   // cp Vbat >= 4800 twice: adc-limit
        w.until([&] { return !w.m.pumpWant.session; }, 3000);
        w.cpExtraMv = 0;
        const uint64_t failedAt = w.now;
        const unsigned opens = w.opens;
        uint64_t iclBack = 0, pumpOff = 0;
        w.until([&] {
            if (!pumpOff && !w.pumpOn()) pumpOff = w.now;
            if (!iclBack && w.icl) iclBack = w.now;
            return pumpOff && iclBack;
        }, 6000);
        w.run(6000);
        const bool nineOk = variant != 2 || w.vbusMv == 9000;
        // The failure came before the adapter's reset: it keeps its 30 s backoff through it. From 9 V the retry is
        // the first slot, 30 s after 9 V is stable again.
        w.until([&] { return w.opens > opens; }, 50000);
        const uint64_t reopen = w.opens > opens ? w.now - failedAt : 0;
        if (verbose) w.dump(mark);
        report(name, delivered && !w.overlapMs && !w.pdoWhilePump && pumpOff && iclBack >= pumpOff && !w.m.pumpCloseTimeouts &&
               nineOk && reopen >= 29000 && reopen <= (variant == 2 ? 45000u : 32000u),
               variant == 2 ? "PD brick: no overlap, ICL and 9 V only after the pump stopped, closed by report, 9 V, retry 30-45 s"
                            : "no overlap, ICL released only after the pump stopped, closed by report, retry 30-32 s",
               "delivered %d, overlap %llu ms, PDO while switching %u, pump off at %llu, ICL back at %llu, close timeouts %u, "
               "VBUS %d mV, reopened %llu ms after the failure", delivered, (unsigned long long)w.overlapMs, w.pdoWhilePump,
               (unsigned long long)pumpOff, (unsigned long long)iclBack, w.m.pumpCloseTimeouts, w.vbusMv,
               (unsigned long long)reopen);
    }
    // An original adapter with PD at insertion: the pump measures its connector first; cool, the pump without 9 V
    // first; hot, 9 V at once.
    for (int hot = 0; hot < 2; hot++) {
        const char *name = hot ? "pdhot" : "pdbrick";
        if (!want(name)) continue;
        World w; w.pd = true; w.adapterType = 17;
        if (hot) w.temps[1] = 85000;
        unsigned pdoBefore = 0;
        const bool delivered = w.until([&] {
            if (!w.m.pumpWant.session && w.vbusMv == 9000) pdoBefore++;
            return w.chip[0].on() && w.as == World::ARun;
        }, hot ? 10000 : 20000);
        const uint64_t at = w.now - 1000;
        if (verbose) w.dump();
        if (!hot)
            report(name, delivered && !pdoBefore && w.opens == 1 && at < 5000,
                   "the first session at 5 V, no 9 V before it, delivering within 5 s",
                   "delivering %d at %llu ms, ms at 9 V before %u, opens %u", delivered, (unsigned long long)at, pdoBefore, w.opens);
        else
            report(name, !delivered && !w.opens && w.vbusMv == 9000 && w.m.supply.pump.missing,
                   "no session, 9 V at once, a pump retry owed",
                   "delivering %d, opens %u, VBUS %d mV, retry owed %d", delivered, w.opens, w.vbusMv, w.m.supply.pump.missing);
    }
    if (want("held")) {   // At the user's 80 % limit a SUPERVOOC session enters bypass; a 1 % drift pauses it cleanly.
        World w;
        w.delivering();
        w.run(3000);
        const size_t mark = w.events.size();
        w.logModel = true;
        w.limit = 80; w.soc = 80;
        const bool bypassed = w.until([&] { return w.m.bypassActive && w.pumpOn(); }, 6000);
        w.soc = 81;
        uint64_t pumpOff = 0, iclBack = 0;
        w.until([&] {
            if (!pumpOff && !w.pumpOn()) pumpOff = w.now;
            if (!iclBack && w.icl) iclBack = w.now;
            return pumpOff && iclBack;
        }, 6000);
        w.run(6000);
        if (verbose) w.dump(mark);
        report("held", bypassed && !w.overlapMs && pumpOff && iclBack >= pumpOff && !w.chgEn && !w.m.pumpWant.session,
               "bypass at 80 %, then at 81 % no overlap, ICL released after the pump stopped, buck output off, no session",
               "bypassed %d, overlap %llu ms, pump off at %llu, ICL back at %llu, CHG_EN %d, session %d", bypassed,
               (unsigned long long)w.overlapMs, (unsigned long long)pumpOff, (unsigned long long)iclBack, w.chgEn,
               w.m.pumpWant.session);
    }
    if (want("reset")) {   // A USB-A brick drops its link mid-CC (VBUS cut 1.15 s): no backoff, the pump starts again.
        World w; w.ccFromVbus = true;
        w.delivering();
        w.run(2000);
        const uint32_t attachment = w.m.pumpWant.attachment;
        const size_t mark = w.events.size();
        const uint64_t cut = w.now;
        w.cutVbus(); w.as = World::AIdle; w.armSeen = w.armGen;
        w.until([&] { return w.now > cut + 1150 && w.chip[0].on() && w.as == World::ARun; }, 40000);
        const uint64_t back = w.now - cut;
        if (verbose) w.dump(mark);
        report("reset", back < 10000 && !w.m.supply.pump.backoff && w.m.supply.pump.failures == 0 &&
               w.m.pumpWant.attachment == attachment + 1 && w.m.online && !w.overlapMs,
               "delivering again within 10 s of the cut, no backoff, one attachment end, model online throughout",
               "delivering again %llu ms after the cut, backoff %d, failures %u, attachment +%u, online %d, overlap %llu ms",
               (unsigned long long)back, w.m.supply.pump.backoff, w.m.supply.pump.failures,
               w.m.pumpWant.attachment - attachment, w.m.online, (unsigned long long)w.overlapMs);
    }
    // A USB-A brick that goes silent 1 s into every session: its resets do not renew the retries, the pump path backs off.
    if (want("collapse")) {
        World w; w.ccFromVbus = true; w.quitMs = 1000;
        w.delivering();
        const uint64_t at = w.now;
        const bool off = w.until([&] { return w.m.supply.pump.backoff; }, 60000);
        const uint64_t took = w.now - at;
        w.quitMs = 0;
        const bool again = w.until([&] { return w.chip[0].on() && w.as == World::ARun && !w.m.supply.pump.backoff; }, 40000);
        report("collapse", off && w.cuts <= 6 && again, "the backoff after at most 6 resets, then charging again",
               "backoff %d after %llu ms and %u resets, charging again %d", off, (unsigned long long)took, w.cuts, again);
    }
    if (want("reset_sdp")) {   // Issue #105: VBUS cut 1.56 s returning reclassified as SDP (adapterType 1) re-enters SUPERVOOC.
        World w;
        w.delivering();
        w.run(2000);
        const uint32_t attachment = w.m.pumpWant.attachment;
        const uint64_t cut = w.now;
        w.cutUntil = w.now + 1560; w.vbusMv = 5000;
        w.chip[0].ibusMa = w.chip[1].ibusMa = 0;
        w.as = World::AIdle; w.armSeen = w.armGen;
        w.adapterType = 1;   // ADSP battmgr reclassifies returning 5 V as SDP (4 W)
        w.until([&] { return w.now > cut + 1560 && w.chip[0].on() && w.as == World::ARun; }, 40000);
        const uint64_t back = w.now - cut;
        report("reset_sdp", back < 10000 && w.m.supply.pump.evidence && !w.m.supply.pump.backoff &&
               w.m.pumpWant.attachment == attachment + 1 && w.m.online && !w.overlapMs,
               "delivering again within 10 s even after SDP reclassification, evidence kept across 1.56 s VBUS dip",
               "delivering again %llu ms after the cut, evidence %d, backoff %d, attachment +%u, online %d, overlap %llu ms",
               (unsigned long long)back, w.m.supply.pump.evidence, w.m.supply.pump.backoff,
               w.m.pumpWant.attachment - attachment, w.m.online, (unsigned long long)w.overlapMs);
    }
    if (want("slowfw")) {   // The model's refresh while rising at 1, 2 and 3 s against the pump's 4 s allow deadline.
        char got[256] = ""; size_t n = 0; bool ok = true;
        for (unsigned period : {1000u, 2000u, 3000u}) {
            World w; w.modelPeriodRising = period;
            const bool d = w.until([&] { return w.chip[0].on() && w.as == World::ARun; }, 40000);
            const uint64_t ready = w.readyAt - w.curveAt;
            ok = ok && d && ready < 4000 && !w.s->rehandshakes;
            n += snprintf(got + n, sizeof got - n, "%s%u ms: curve->ready %llu ms, rehandshakes %u", n ? "; " : "",
                          period, (unsigned long long)ready, w.s->rehandshakes);
        }
        report("slowfw", ok, "delivers at every refresh period, curve->ready < 4 s, no re-handshake", "%s", got);
    }
    if (want("unplug")) {   // Unplugged while delivering, a computer port plugged in within 2 s.
        World w;
        w.delivering();
        w.run(1000);
        const size_t mark = w.events.size();
        w.plugged = false; w.vbusMv = 0; w.chip[0].ibusMa = w.chip[1].ibusMa = 0; w.as = World::AIdle;
        w.run(2000);
        const unsigned routes = w.routedToPump, votes = w.icl2aAfter;
        w.plugged = true; w.vbusMv = 5000; w.adapterSvooc = false; w.adapterType = 1;
        w.run(30000);
        if (verbose) w.dump(mark);
        report("unplug", w.routedToPump == routes && !w.routed && !w.st.responded && !w.m.supply.pump.evidence &&
               w.icl2aAfter == votes && !w.m.pumpWant.session,
               "D+/D- never taken from the computer port, no evidence or answer carried over, no 2 A vote",
               "D+/D- to the pump %u times after the replug, routed %d, responded %d, evidence %d, 2 A votes %u, session %d",
               w.routedToPump - routes, w.routed, w.st.responded, w.m.supply.pump.evidence, w.icl2aAfter - votes,
               w.m.pumpWant.session);
    }
    if (want("brickid-replug")) {
        // Both peers can report BrickID with BC operation mode and the
        // UCSI partner data bit set. Those UCSI fields and USB property 26
        // (zero here) are not source-policy inputs. BC makes port.pd false.
        World w;
        w.adapterType = w.realType = 9; w.usbMaxUA = 2000000;
        const bool first = w.until([&] { return w.chip[0].on() && w.chip[1].on() && w.st.delivering; }, 10000);
        report("brickid-first", first && w.frames && w.st.responded && w.routedToPump == 1 && !w.overlapMs,
               "one probe on a fresh 9/9 Oppo attachment, real frames, both pumps delivering",
               "route claims %u, frames %u, responded %d, dual delivery %d",
               w.routedToPump, w.frames, w.st.responded, first);

        const uint32_t attachment = w.m.pumpWant.attachment;
        w.plugged = false; w.vbusMv = 0; w.chip[0].ibusMa = w.chip[1].ibusMa = 0; w.as = World::AIdle;
        w.run(4618);  // on-battery to external-power interval in the replug report
        const bool detached = !w.routed && !w.pumpOn() && w.m.pumpWant.attachment != attachment;
        const uint32_t macAttachment = w.m.pumpWant.attachment;
        const unsigned routes = w.routedToPump, votes = w.icl2aAfter, frames = w.frames, replies = w.responseReports;
        w.plugged = true; w.vbusMv = 4865; w.adapterSvooc = false;
        const bool claimed = w.until([&] { return w.routed; }, 10000);
        const uint64_t armAt = w.now;
        // The 4 s identify window, with one 250 ms monitor interval.
        const bool released = claimed && w.until([&] { return !w.routed; }, 4251);
        const uint64_t held = w.now - armAt;
        w.run(120000);
        if (verbose) w.dump();
        report("brickid-mac", detached && released && held >= 4000 && w.routedToPump == routes + 1 &&
               w.frames == frames && w.responseReports == replies && !w.m.supply.pump.evidence &&
               w.icl2aAfter == votes && !w.routed && !w.pumpOn() && !w.m.pumpWant.session &&
               w.m.pumpWant.attachment == macAttachment && w.m.supply.path == ep::Supply::Base,
               "one bounded silent probe, SoC route returned, 120 s with no reclaims, fake responses or 2 A votes",
               "detached %d, released %d after %llu ms, route claims %u, frames %u, response reports %u, 2 A votes %u, path %u",
               detached, released, (unsigned long long)held, w.routedToPump - routes, w.frames - frames,
               w.responseReports - replies, w.icl2aAfter - votes, unsigned(w.m.supply.path));

        w.plugged = false; w.vbusMv = 0;
        w.run(4618);
        const unsigned before = w.routedToPump;
        w.plugged = true; w.vbusMv = 5000; w.adapterSvooc = true;
        const bool again = w.until([&] { return w.chip[0].on() && w.chip[1].on() && w.st.delivering; }, 10000);
        report("brickid-return", again && w.m.pumpWant.attachment != macAttachment && w.routedToPump == before + 1,
               "a new attachment gets its own first probe and delivers",
               "route claims %u, dual delivery %d", w.routedToPump - before, again);
    }
    if (want("sdp")) {
        World w;
        w.adapterSvooc = false; w.adapterType = w.realType = 1;
        w.run(120000);
        report("sdp", !w.routed && !w.routedToPump && !w.opens && !w.icl2aAfter && !w.responseReports &&
               w.m.supply.path == ep::Supply::Base,
               "a 1/1 computer port keeps the SoC route without a probe or 2 A vote",
               "route claims %u, opens %u, 2 A votes %u, path %u",
               w.routedToPump, w.opens, w.icl2aAfter, unsigned(w.m.supply.path));
    }
    if (want("rawdetach")) {   // The shell detaches only on want.attachment: the tail survives the adapter's reset.
        World w;
        w.delivering();
        w.run(3000);
        const uint32_t attachment = w.m.pumpWant.attachment;
        const size_t mark = w.events.size();
        w.cellMv = 4420;
        w.run(60000);
        if (verbose) w.dump(mark);
        report("rawdetach", w.m.pumpWant.attachment == attachment && w.tailsTaken == 1 && w.m.supply.pump.tail &&
               w.opens == 1 && !w.pumpOn() && !w.routed,
               "attachment kept through the reset, the tail taken once and kept, no new session, pumps off, D+/D- at the SoC",
               "attachment +%u, tails %u, tail %d, cell phase %d, opens %u, pump on %d, routed %d",
               w.m.pumpWant.attachment - attachment, w.tailsTaken, w.m.supply.pump.tail, w.m.cell.phase, w.opens,
               w.pumpOn(), w.routed);
    }
    if (want("tailcut")) {   // The adapter cuts VBUS the moment the pump reports its tail, before the model sees it.
        World w; w.cutAtTail = true;
        w.delivering();
        w.run(3000);
        const uint32_t attachment = w.m.pumpWant.attachment;
        const size_t mark = w.events.size();
        w.cellMv = 4420;
        w.run(30000);
        if (verbose) w.dump(mark);
        report("tailcut", w.tailsTaken == 1 && w.m.supply.pump.tail && w.m.cell.ffc() &&
               w.m.pumpWant.attachment == attachment && w.opens == 1 && !w.overlapMs,
               "the tail taken from the closing session, FFC stage, attachment kept, no new session, no overlap",
               "tails %u, tail %d, cell phase %d, attachment +%u, opens %u, overlap %llu ms", w.tailsTaken,
               w.m.supply.pump.tail, w.m.cell.phase, w.m.pumpWant.attachment - attachment, w.opens,
               (unsigned long long)w.overlapMs);
    }
    if (want("recharge")) {   // Full after the tail, then a recharge: the session opens again; the old result stays old.
        World w;
        w.delivering();
        w.run(3000);
        w.cellMv = 4490; w.soc = 100; w.buckMa = 100;
        w.until([&] { return w.m.full(); }, 120000);
        const bool full = w.m.full();
        const size_t mark = w.events.size();
        w.cellMv = 4380;
        const bool reopened = w.until([&] { return w.m.pumpWant.session; }, 60000);
        w.run(3000);
        if (verbose) w.dump(mark);
        report("recharge", full && reopened && w.opens == 2 && w.tailsTaken == 1 && !w.m.cell.ffc() && w.st.end != PumpStatus::Tail,
               "full after the tail, the session opens again on recharge, the kept tail result not taken twice",
               "full %d, reopened %d, opens %u, tails %u, cell phase %d, pump end %d", full, reopened, w.opens,
               w.tailsTaken, w.m.cell.phase, w.st.end);
    }
    // A third-party PD charger with a PPS APDO: no SUPERVOOC answer, then PPS through the pumps. Without what
    // SUPERVOOC needs besides the primary pump (the secondary, the interrupt, the D+/D- switch), PPS at once.
    for (int variant = 0; variant < 3; variant++) {
        const char *name = variant == 2 ? "ppsonly" : variant ? "pps5a" : "pps3a";
        const unsigned ma = variant == 1 ? 5000 : 3000;
        if (!want(name)) continue;
        World w; w.logModel = true;
        w.pd = true; w.adapterType = 17; w.adapterSvooc = false; w.apdoMa = ma;
        if (variant == 2) w.readyAfter = ~0ull;
        unsigned peak = 0, maxMv = 0;
        const bool delivering = w.until([&] { return w.st.delivering && w.m.supply.path == ep::Supply::Pps; }, 60000);
        const uint64_t at = w.now;
        w.until([&] {
            if (w.ppsBusMa > peak) peak = w.ppsBusMa;
            if (w.ppsReqMv > int(maxMv)) maxMv = unsigned(w.ppsReqMv);
            return false;
        }, 30000);
        if (verbose) w.dump();
        report(name, delivering && w.ppsBusMa + 200 >= ma && !w.overlapMs && !w.ppsRefusals && !w.outsideApdo &&
               w.opens == (variant == 2 ? 1u : 2u),
               variant == 2 ? "no SUPERVOOC session, PPS delivering at once, the pumps draw 3 A, no overlap, none refused"
                            : "SUPERVOOC declined, PPS delivering, the pumps draw the APDO's current, no overlap, none refused",
               "delivering %d at %llu ms, IBUS %u mA (peak %u), request %d mV/%u mA (highest %u mV), overlap %llu ms, "
               "refused %u, outside the APDO %u, opens %u", delivering, (unsigned long long)at, w.ppsBusMa, peak,
               w.ppsReqMv, w.ppsReqMa, maxMv, (unsigned long long)w.overlapMs, w.ppsRefusals, w.outsideApdo, w.opens);
    }
    // A source whose output stops below the pumps' entry window: the walk's requests reach the ceiling and the APDO
    // is exhausted, the fixed contract takes over and PPS stays away with the same capabilities; another APDO clears
    // it and PPS returns from 9 V in a retry slot.
    if (want("ppsexh") || want("ppscaps")) {
        World w; w.logModel = true;
        w.pd = true; w.adapterType = 17; w.adapterSvooc = false; w.apdoMa = 3000; w.ppsCeilMv = 7900;
        w.until([&] { return w.st.exhausted && !w.m.supply.ppsDirty && w.vbusMv == 9000; }, 90000);
        const bool exhausted = w.st.exhausted;
        const unsigned ppsOpens = w.ppsOpens;
        w.run(60000);
        if (want("ppsexh")) {
            if (verbose) w.dump();
            report("ppsexh", exhausted && w.st.exhausted && w.ppsOpens == ppsOpens && ppsOpens == 1 &&
                   w.vbusMv == 9000 && w.m.supply.path == ep::Supply::Fixed9 && !w.overlapMs,
                   "exhausted after the walk, 9 V takes over, no PPS session again in 60 s with the same APDO",
                   "exhausted %d, PPS sessions %u (+%u in 60 s), VBUS %d mV, path %d, overlap %llu ms", exhausted, ppsOpens,
                   w.ppsOpens - ppsOpens, w.vbusMv, w.m.supply.path, (unsigned long long)w.overlapMs);
        }
        if (want("ppscaps")) {
            const size_t mark = w.events.size();
            const uint64_t at = w.now;
            w.apdoMa = 2500; w.ppsCeilMv = 0;
            const bool back = w.until([&] { return w.ppsOpens > ppsOpens; }, 40000);
            const uint64_t reopen = w.now - at;
            const bool pumping = w.until([&] { return w.ppsBusMa >= 2000; }, 40000);
            if (verbose) w.dump(mark);
            report("ppscaps", exhausted && back && pumping && !w.st.exhausted && reopen <= 36000 && !w.overlapMs && !w.pdoWhilePump,
                   "another APDO clears the exhaustion, PPS again from 9 V within the next slot (and one 4 s decision), the pumps draw",
                   "exhausted before %d, PPS again %d after %llu ms, pumping %d (IBUS %u mA), exhausted now %d, overlap %llu ms, "
                   "PDO while switching %u", exhausted, back, (unsigned long long)reopen, pumping, w.ppsBusMa, w.st.exhausted,
                   (unsigned long long)w.overlapMs, w.pdoWhilePump);
        }
    }
    // The first PPS session finds VBUS stuck at 5 V: the fixed 9 V contract takes over, and PPS is tried again in
    // the first retry slot, 30 s after 9 V is stable.
    if (want("ppsslot")) {
        World w; w.logModel = true;
        w.pd = true; w.adapterType = 17; w.adapterSvooc = false; w.apdoMa = 3000; w.ppsCeilMv = 5000;
        w.until([&] { return w.ppsOpens && w.vbusMv == 9000 && w.m.supply.risen(w.facts()); }, 60000);
        const uint64_t nine = w.now;
        const unsigned ppsOpens = w.ppsOpens;
        w.ppsCeilMv = 0;
        const size_t mark = w.events.size();
        const bool back = w.until([&] { return w.ppsOpens > ppsOpens; }, 60000);
        const uint64_t slot = w.now - nine;
        const bool pumping = w.until([&] { return w.ppsBusMa >= 2800; }, 40000);
        if (verbose) w.dump(mark);
        report("ppsslot", ppsOpens == 1 && back && slot >= 30000 && slot <= 36000 && pumping && !w.overlapMs && !w.pdoWhilePump,
               "after a failed PPS session 9 V first, PPS again in the slot 30 s after 9 V (one 4 s decision, the way down), "
               "the pumps draw 3 A",
               "PPS sessions before 9 V %u, again %d after %llu ms at 9 V, pumping %d (IBUS %u mA), overlap %llu ms, "
               "PDO while switching %u", ppsOpens, back, (unsigned long long)slot, pumping, w.ppsBusMa,
               (unsigned long long)w.overlapMs, w.pdoWhilePump);
    }
    // Pumps that engage on a PPS source but never carry (under 300 mA): every session ends pump-low-ibus. Such a
    // session never delivered, so PPS comes back from 9 V in the three slots of a route that did not deliver
    // (30, 120, 480 s after 9 V is stable), and 9 V charges in between.
    if (want("ppsidle")) {
        World w; w.logModel = true;
        w.pd = true; w.adapterType = 17; w.adapterSvooc = false; w.apdoMa = 5000; w.pumpAcceptMa = 200;
        uint64_t idleMs = 0, nineMs = 0;   // online with neither the buck nor the pumps carrying; at 9 V
        bool delivered = false;
        w.until([&] {
            if (w.online() && !w.buckActive() && w.ppsBusMa < 300) idleMs++;
            if (w.online() && w.vbusMv == 9000 && w.buckActive()) nineMs++;
            delivered |= w.st.delivering;
            return false;
        }, 900000);
        if (verbose) w.dump();
        report("ppsidle", !delivered && w.ppsOpens == 4 && w.s->lastExit && !strcmp(w.s->lastExit, "pump-low-ibus") &&
               nineMs >= 800000 && !w.overlapMs,
               "no delivery reported, four PPS sessions in 15 min (the first, then three slots), 9 V the rest",
               "delivered %d, PPS sessions %u, last exit %s, without input %llu ms, at 9 V %llu ms, overlap %llu ms",
               delivered, w.ppsOpens, w.s->lastExit ? w.s->lastExit : "-", (unsigned long long)idleMs,
               (unsigned long long)nineMs, (unsigned long long)w.overlapMs);
    }
    // The buck input is suspended before the first PPS request (stock oplus_chg_pps.c:2129-2133) and stays so: a
    // source that switches its output off when its load passes the requested current never does, though the buck
    // would take more than the 1 A start request at 8.4 V (6 A at the cell, the FCC the entry allows).
    if (want("ppstrip")) {
        World w; w.logModel = true;
        w.pd = true; w.adapterType = 17; w.adapterSvooc = false; w.apdoMa = 5000; w.buckMa = 6000; w.ppsTrip = true;
        const bool delivering = w.until([&] { return w.st.delivering && w.m.supply.path == ep::Supply::Pps; }, 60000);
        w.run(30000);
        if (verbose) w.dump();
        report("ppstrip", delivering && w.st.delivering && !w.ppsTrips && !w.buckOnPpsMs && w.ppsOpens == 1 &&
               w.ppsBusMa + 200 >= 4000 && !w.overlapMs && !w.ppsRefusals,
               "the buck never draws from the PPS contract, the source never trips, PPS delivers 4 A and more",
               "delivering %d (still %d), source trips %u, buck on PPS %llu ms, PPS sessions %u, IBUS %u mA, "
               "overlap %llu ms, refused %u", delivering, w.st.delivering, w.ppsTrips,
               (unsigned long long)w.buckOnPpsMs, w.ppsOpens, w.ppsBusMa, (unsigned long long)w.overlapMs,
               w.ppsRefusals);
    }
    // The source lowers its PPS grant mid-session (USB property 36): the same APDO, so the session goes on at the
    // new current, with no revert and no new session.
    if (want("ppsgrant")) {
        World w; w.logModel = true;
        w.pd = true; w.adapterType = 17; w.adapterSvooc = false; w.apdoMa = 3000;
        const bool pumping = w.until([&] { return w.ppsBusMa >= 2800; }, 60000);
        const size_t mark = w.events.size();
        const unsigned opens = w.ppsOpens;
        w.ppsGrantMa = 2000;
        w.run(10000);
        if (verbose) w.dump(mark);
        report("ppsgrant", pumping && w.ppsOpens == opens && w.m.supply.path == ep::Supply::Pps && w.st.delivering &&
               w.ppsReqMa <= 2000 && w.ppsBusMa + 200 >= 2000 && !w.revertedAt && !w.ppsRefusals,
               "the session follows the lower grant: request at 2000 mA, the pumps draw it, no revert or new session",
               "pumping %d, PPS sessions +%u, path %d, delivering %d, request %u mA, IBUS %u mA, reverted %d, refused %u",
               pumping, w.ppsOpens - opens, w.m.supply.path, w.st.delivering, w.ppsReqMa, w.ppsBusMa,
               w.revertedAt != 0, w.ppsRefusals);
    }
    // Another APDO mid-session (new source capabilities): the session ends, the model reverts PPS and the fixed
    // contract starts in the decision that completes the revert.
    if (want("ppsexit")) {
        World w; w.logModel = true;
        w.pd = true; w.adapterType = 17; w.adapterSvooc = false; w.apdoMa = 3000;
        const bool pumping = w.until([&] { return w.ppsBusMa >= 2800; }, 60000);
        const size_t mark = w.events.size();
        const uint64_t at = w.now;
        w.apdoMinMv = 5000;
        const bool nine = w.until([&] { return w.vbusMv == 9000 && !w.m.supply.ppsDirty; }, 20000);
        const ep::Write first = w.revertWrite;
        const bool handed = first.valid && (first.lever == ep::Icl || first.lever == ep::Pdo);
        if (verbose) w.dump(mark);
        report("ppsexit", pumping && nine && handed && w.revertedAt && !w.ppsEn && w.icl && !w.overlapMs && !w.pdoWhilePump,
               "PPS ends on the new APDO, reverted, the 9 V contract's first write in the decision that completes it",
               "pumping %d, 9 V %d after %llu ms, revert done at +%llu ms with write lever %d = %u, PPS on %d, ICL %u, "
               "overlap %llu ms, PDO while switching %u", pumping, nine, (unsigned long long)(w.now - at),
               (unsigned long long)(w.revertedAt - at), first.valid ? first.lever : -1, first.value, w.ppsEn, w.icl,
               (unsigned long long)w.overlapMs, w.pdoWhilePump);
    }
    // A firmware that refuses every PPS request from mid-session on: the session ends on the refusal, the revert's
    // PPS steps are refused too, and after three runs VBUS at 5 V completes it; the fixed contract follows.
    if (want("ppsrevert")) {
        World w; w.logModel = true;
        w.pd = true; w.adapterType = 17; w.adapterSvooc = false; w.apdoMa = 3000;
        const bool pumping = w.until([&] { return w.ppsBusMa >= 2800; }, 60000);
        const size_t mark = w.events.size();
        const uint64_t at = w.now;
        w.refusePps = true;
        const bool nine = w.until([&] { return w.vbusMv == 9000 && !w.m.supply.ppsDirty; }, 30000);
        if (verbose) w.dump(mark);
        report("ppsrevert", pumping && nine && w.revertedAt && w.m.ppsRevertRefusals == ep::Supply::ppsRevertRuns &&
               !w.ppsEn && !w.overlapMs && !w.pdoWhilePump,
               "three refused reverts, then VBUS at 5 V completes it and 9 V follows",
               "pumping %d, 9 V %d after %llu ms, revert done at +%llu ms, refused reverts %u, PPS on %d, overlap %llu ms, "
               "PDO while switching %u", pumping, nine, (unsigned long long)(w.now - at),
               (unsigned long long)(w.revertedAt - at), w.m.ppsRevertRefusals, w.ppsEn, (unsigned long long)w.overlapMs,
               w.pdoWhilePump);
    }
    // A USB-A QC charger: no SUPERVOOC answer, HVDCP detection on request, then 9 V with its input limit and one
    // AICL rerun; one whose VBUS stays at 5 V is undone within the rise deadline and backs off.
    for (int stuck = 0; stuck < 2; stuck++) {
        const char *name = stuck ? "qcfail" : "qc";
        if (!want(name)) continue;
        World w; w.logModel = true;
        w.adapterSvooc = false; w.hvdcp = true; w.qcStuck = stuck;
        const bool risen = w.until([&] { return w.vbusMv == 9000 || (stuck && w.m.supply.backoffUntil); }, 60000);
        const uint64_t at = w.now;
        const unsigned aicls = w.aicls;    // the base path's rerun at 5 V came before
        w.run(10000);
        if (verbose) w.dump();
        if (!stuck)
            report(name, risen && w.vbusMv == 9000 && w.m.supply.path == ep::Supply::Qc9 && w.icl == 2000000 &&
                   w.aicls == aicls + 1 && w.qcProbes == 1 && !w.overlapMs,
                   "SUPERVOOC declined, one HVDCP probe, 9 V at 2 A (no USB property 4), one AICL rerun at 9 V",
                   "9 V %d at %llu ms, VBUS %d mV, path %d, ICL %u, AICL at 9 V %u, probes %u, SUPERVOOC sessions %u, "
                   "overlap %llu ms", risen, (unsigned long long)at, w.vbusMv, w.m.supply.path, w.icl, w.aicls - aicls,
                   w.qcProbes, w.opens, (unsigned long long)w.overlapMs);
        else
            report(name, risen && w.vbusMv == 5000 && w.m.supply.path == ep::Supply::Base && w.m.supply.backoffUntil > at &&
                   w.m.levers.same(ep::Qc, 5000),
                   "VBUS stays at 5 V: the request undone (QC 5000) within the 350 ms rise deadline, base path, backoff",
                   "failed %d at %llu ms, VBUS %d mV, path %d, QC lever %u, backoff %llu ms from the failure", risen,
                   (unsigned long long)at, w.vbusMv, w.m.supply.path, w.m.levers.applied[ep::Qc].value,
                   (unsigned long long)(w.m.supply.backoffUntil - at));
    }
    // A USB-A brick at a 20 C cell: the load moves the reading over the 21 C boundary, and the brick's own reset
    // takes CC down with VBUS. Neither may renegotiate over and over, nor look like an unplug.
    if (want("cold")) {
        World w; w.ccFromVbus = w.tempFollowsLoad = true; w.tempDdc = 200; w.soc = 33; w.cellMv = 3900;
        const bool on = w.delivering();
        unsigned offline = 0, delivered = 0;
        bool was = true;
        for (unsigned i = 0; i < 60000; i++) {
            w.run(1);
            offline += was && !w.m.pumpWant.online; was = w.m.pumpWant.online;
            delivered += w.chip[0].on();
        }
        if (verbose) w.dump();
        report("cold", on && !offline && !w.cuts && delivered == 60000, "one session, the source online throughout",
               "delivering %d, then in 60 s: offline %u times, %u ms of pump charge, %u resets, last retry %s", on, offline,
               delivered, w.cuts, w.s->lastRetry ? w.s->lastRetry : "none");
    }
    // A brick that keeps a session's first current, at 2 C and at 45 C: over the table's most once in 10 min, for 20 s.
    for (bool asks : {false, true}) for (const auto &[name, temp, most] : {std::tuple{"keeps2", 20, 38}, std::tuple{"keeps45", 450, 32}}) {
        if (!want(name)) continue;
        World w; w.asksOnce = !asks; w.keepsFirst = asks; w.tempDdc = temp; w.soc = 10; w.cellMv = 3700;
        const bool on = w.delivering();
        unsigned over = 0, delivered = 0;
        for (unsigned i = 0; i < 600000; i++) {
            w.run(1);
            over += w.pumpOn() && int(w.curCode) > most;
            delivered += w.chip[0].on();
        }
        if (verbose) w.dump();
        report(name, on && over <= 20000 && delivered > 590000, "at most 20 s over the table, then charging within it",
               "asks again %d: delivering %d, then in 10 min: %u ms over %d, %u ms of pump charge, %u resets, code %u", asks,
               on, over, most, delivered, w.cuts, w.curCode);
    }
    // The brick loses power for 10 min after the tail, the plug in: nothing of that charge is left when it returns, and a
    // computer in its place gets no 2 A.
    for (bool computer : {false, true}) {
        if (!want("outage")) continue;
        World w; w.ccFromVbus = true;
        w.delivering();
        w.cellMv = 4420;
        const bool tail = w.until([&] { return w.m.supply.pump.tail; }, 10000);
        w.run(5000);
        w.cutVbus(); w.cutUntil = w.now + 600000; w.as = World::AIdle; w.armSeen = w.armGen;
        w.run(5000);
        const bool gone = !w.m.online && !w.m.supply.pump.tail;
        w.soc = 40; w.cellMv = 3800;
        if (computer) { w.adapterSvooc = false; w.adapterType = 1; }
        w.run(600000);
        const bool right = computer ? w.icl != 2000000 && !w.routed && w.m.computerPort(w.facts()) : w.chip[0].on();
        if (verbose) w.dump();
        report("outage", tail && gone && right, "offline after 3 s, then the pumps again; a computer keeps its own limit",
               "computer %d: tail %d, offline %d, pump %d, ICL %u, routed %d", computer, tail, gone, w.chip[0].on(), w.icl, w.routed);
    }
    // At the 80 % limit the session goes on and follows the load, with a pause from 81 to 79 % and one for a sleep.
    if (want("bypass")) {
        World w; w.logModel = true; w.limit = 80; w.soc = 79; w.cellMv = 4200; w.loadMa = 2200;
        const bool chg = w.delivering();
        const unsigned opens1 = w.opens;
        w.soc = 80;
        const bool inBypass = w.until([&] { return w.m.bypassActive && w.st.delivering && w.pumpOn(); }, 10000);
        const bool seamless = w.opens == opens1;
        // 2200 mA of load are 1100 mA of bus, code 11.
        const bool lightReg = w.until([&] { return w.batteryMa() >= -100 && w.batteryMa() <= 100; }, 10000);
        const unsigned lightCode = w.curCode;
        // 4400 mA of load are code 22.
        w.loadMa = 4400;
        const bool heavyReg = w.until([&] { return w.batteryMa() >= -100 && w.batteryMa() <= 100; }, 10000);
        const unsigned heavyCode = w.curCode;
        w.soc = 81;
        const bool paused = w.until([&] { return !w.pumpOn() && w.icl != 0 && !w.chgEn && !w.m.supply.suspended; }, 10000);
        w.soc = 80; w.run(3000);
        const bool heldAtLimit = !w.pumpOn() && w.m.bypassCapped;
        w.soc = 79;
        const bool resumed = w.until([&] { return w.m.bypassActive && w.st.delivering && w.pumpOn(); }, 15000);
        // What ErhaiPump does for a sleep.
        w.s->suspend();
        w.st = w.s->currentStatus();
        w.st.suspended = true;
        w.pumpSuspended = true;
        w.nextModel = w.now;
        const bool slept = w.until([&] { return !w.pumpOn() && w.icl != 0 && !w.chgEn && !w.m.supply.suspended; }, 10000);
        w.run(5000);
        const bool stayedOff = !w.pumpOn() && !w.m.pumpWant.session;
        w.pumpSuspended = false; w.st.suspended = false; w.nextPump = w.now; w.nextModel = w.now; w.m.wake(60000);
        const bool woke = w.until([&] { return w.m.bypassActive && w.st.delivering && w.pumpOn(); }, 15000);
        if (verbose) w.dump();
        report("bypass", chg && inBypass && seamless && lightReg && heavyReg &&
               lightCode >= 10 && lightCode <= 12 && heavyCode >= 20 && heavyCode <= 24 &&
               paused && heldAtLimit && resumed && slept && stayedOff && woke && !w.overlapMs,
               "seamless bypass at 80%, IBAT ~ 0 under light/heavy load, paused at 81% and resumed at 79%, exited before sleep and woke, zero overlap",
               "chg %d, bypass %d (seamless %d), light %d (code %u), heavy %d (code %u), paused %d (held80 %d), resumed %d, slept %d (off %d), woke %d, overlap %llu ms",
               chg, inBypass, seamless, lightReg, lightCode, heavyReg, heavyCode, paused, heldAtLimit, resumed, slept, stayedOff, woke,
               (unsigned long long)w.overlapMs);
    }
    if (failed) { printf("FAIL: %u scenario(s)\n", failed); return 1; }
    puts("PASS: pump session and charge model through the seam");
    return 0;
}
