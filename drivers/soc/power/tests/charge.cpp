// SPDX-License-Identifier: BSD-2-Clause-Patent
// Charge model scenarios against a scripted charger firmware. Build:
// c++ -std=c++17 -fsanitize=address,undefined -I.. -I../protocol charge.cpp
#include "ChargeModel.h"
#include "UsbcPan.h"
#include "BatteryText.h"
#include <assert.h>
#include <stdio.h>
#include <initializer_list>
#include <vector>
using namespace erhaipower;

static uint32_t fixed(uint32_t mv, uint32_t ma) { return (mv / 50) << 10 | ma / 10; }
static uint32_t apdo(uint32_t minMv, uint32_t maxMv, uint32_t ma) {
    return 0xc0000000u | (maxMv / 100) << 17 | (minMv / 100) << 8 | ma / 50;
}

struct Sim {
    ChargeModel m;
    Facts f;
    uint64_t now = 1000;
    std::vector<Write> log;
    std::vector<int> results;     // firmware answers for the next writes, 0 when empty
    int reject = -1;              // a lever the firmware always refuses
    bool stuck = false;           // the pump session does not step
    bool stuckOnOpen = false;     // ... from the first open on
    bool wanted = false;          // the session as the pump last saw it
    uint32_t attachment = 0;
    uint16_t ppsCell = 6100;      // the cell row a PPS session reports
    bool ppsOpen = false;

    Sim() {
        f.battery.known = true; f.battery.mv = 4000; f.battery.ma = 1000; f.battery.temp = 250;
        f.battery.capacity = 5000; f.battery.cycles = 10; f.battery.qualified = true;
        f.battery.fccKnown = f.battery.fccMaxKnown = f.battery.enableKnown = true;
        f.battery.fccUA = 4000000; f.battery.fccMaxUA = 6000000; f.battery.enable = 1;
        f.usb.known = f.usb.online = f.usb.ibusKnown = true; f.usb.vbusUV = 5000000; f.usb.adapterType = 17; f.usb.iclUA = 1500000;
        f.port.known = f.port.connected = f.port.sink = f.port.pd = true;
        f.port.pdos = 2; f.port.pdo[0] = fixed(5000, 3000); f.port.pdo[1] = fixed(9000, 5000);
    }
    void dcp() { f.usb.adapterType = 2; f.port.pd = false; f.port.pdos = 0; }
    // A PD charger with a PPS APDO for the pumps, and the primary pump.
    void pps(uint32_t ma) { f.port.pdos = 3; f.port.pdo[2] = apdo(3300, 11000, ma); f.pump.ppsReady = true; }
    // A charger without PD whose D+/D- the pump may take, and a pump that is there.
    void brick() { dcp(); f.pump.ready = true; }
    bool step() {
        const Write w = m.decide(f, now);
        if (stuckOnOpen && m.pumpWant.session) stuck = true;
        if (stuck) goto written;
        // The pump session steps with what the model wants before the next
        // decision: it detaches on a new attachment, opens on the rising edge
        // and closes on the falling one, keeping the result of a session that
        // ended by itself.
        if (m.pumpWant.attachment != attachment) {
            attachment = m.pumpWant.attachment;
            f.pump.end = PumpStatus::Idle;
            f.pump.responded = f.pump.faulted = false;
        }
        if (m.pumpWant.session && !wanted) f.pump.end = PumpStatus::Running;
        if (!m.pumpWant.session && wanted) {
            if (f.pump.end == PumpStatus::Running) f.pump.end = PumpStatus::Idle;
            f.pump.delivering = f.pump.needsBuckOff = f.pump.buckReady = false;
        }
        wanted = m.pumpWant.session;
        f.pump.seen = m.pumpWant.sequence;
        // A PPS session reports its first request and its targets once open, and asks for the buck suspended.
        if (m.pumpWant.session && m.pumpWant.kind == PumpWant::Pps && !ppsOpen) {
            ppsOpen = true;
            f.pump.needsBuckOff = true;
            unsigned target = m.pumpWant.ppsLimitMa < ppsCell ? m.pumpWant.ppsLimitMa : ppsCell;
            if (target > 4000) target = 4000;
            f.pump.ppsTargetMa = uint16_t(target); f.pump.ppsCellMa = ppsCell;
            f.pump.ppsWantMv = 8400; f.pump.ppsWantMa = uint16_t(target < 1000 ? target : 1000);
        }
        if (!m.pumpWant.session && ppsOpen) {
            ppsOpen = false;
            f.pump.ppsWantMv = f.pump.ppsWantMa = f.pump.ppsTargetMa = f.pump.ppsCellMa = 0;
        }
    written:
        if (!w.valid) return false;
        log.push_back(w);
        int r = w.lever == reject ? 7 : 0;
        if (!results.empty()) { r = results.front(); results.erase(results.begin()); }
        m.ack(r, now);
        if (!r && w.lever == Icl) f.usb.iclUA = w.value;
        if (!r && w.lever == Fcc) f.battery.fccUA = w.value;
        if (!r && w.lever == ChgEn) f.battery.enable = w.value;
        now += 50;
        return true;
    }
    // Decisions until nothing is left to write, then the refresh (4 s, 1 s
    // while the input is changing).
    void tick(uint64_t period = 4000) { while (step()) {} now += period; }
    void run(uint64_t ms, uint64_t period = 4000) { const uint64_t end = now + ms; while (now < end) tick(period); }
    // A pump session from insertion to its normal end, and the close.
    void tail() {
        tick(1000);
        const size_t at = mark();
        f.pump.responded = f.pump.delivering = f.pump.needsBuckOff = true; f.usb.ibusUA = 0; tick(1000);
        f.pump.buckReady = true; tick(1000);
        f.pump.end = PumpStatus::Tail; f.pump.delivering = false; tick(1000);
        assert(m.supply.pump.closing && m.supply.suspended && mark() == at + 1);   // nothing moves until closed
        tick(1000);
    }
    size_t mark() const { return log.size(); }
    int find(Lever l, uint32_t v, size_t from = 0) const {
        for (size_t i = from; i < log.size(); ++i) if (log[i].lever == l && log[i].value == v) return int(i);
        return -1;
    }
    unsigned count(Lever l, size_t from = 0) const {
        unsigned n = 0;
        for (size_t i = from; i < log.size(); ++i) n += log[i].lever == l;
        return n;
    }
    int lastEnable() const {
        for (size_t i = log.size(); i--;) if (log[i].lever == ChgEn) return int(log[i].value);
        return -1;
    }
    // The writes from a position on, in order.
    bool seq(size_t from, std::initializer_list<Write> want) const {
        size_t i = from;
        for (const Write &w : want) {
            if (i >= log.size() || log[i].lever != w.lever || log[i].value != w.value) return false;
            ++i;
        }
        return true;
    }
    void raise() {
        tick();
        assert(find(Icl, 500000) >= 0 && find(Pdo, 9000) > find(Icl, 500000));
        f.usb.vbusUV = 9000000; tick();
    }
};

int main() {
    { // Fixed PD, then PPS. The computer plugged in to read the result must not replace it until unplugged.
        Sim s; s.pps(3000); s.f.pump.exhausted = true;
        const uint64_t start = s.now;
        s.f.usb.ibusUA = 1500000; s.raise();
        assert(s.m.supply.path == Supply::Fixed9 && s.m.supply.reason == Supply::PpsExhausted);
        s.f.pump.exhausted = false; s.run(32000);
        assert(s.m.supply.reason == Supply::PumpBackoff);
        s.f.usb.vbusUV = 5000000; s.run(3000, 1000);
        assert(s.m.supply.path == Supply::Pps && s.m.pumpWant.ppsEntered);
        s.f.pump.delivering = s.f.pump.buckReady = true;
        s.f.usb.ibusUA = 0; s.f.pump.ppsWantMv = 8800; s.f.pump.ppsWantMa = 2000;
        s.f.pumpInput = {s.f.pump.seen, 8800, 2000}; s.tick(1000);
        // A previous session's measurement and a half-accepted request cannot supersede the good samples.
        s.f.pumpInput = {s.f.pump.seen - 1, 11000, 4000};
        s.f.pump.ppsWantMv = 9000; s.f.pump.ppsWantMa = 2500; s.results = {0, 7}; s.tick(1000);
        assert(s.m.pumpWant.ppsRefused);
        s.f.usb.online = false; s.f.usb.vbusUV = 0; s.f.port = {}; s.tick(1000);
        assert(s.m.online && s.m.lastCharge.durationMs == 0);
        const uint64_t end = s.now;
        s.tick(1000);
        const auto &last = s.m.lastCharge;
        auto checkPd = [&] {
            assert(last.durationMs == end - start && last.path == Supply::Pps && last.reason == Supply::PumpBackoff);
            assert(last.pdos == 3 && last.pdo[0] == fixed(5000, 3000) && last.pdo[1] == fixed(9000, 5000));
            assert(last.pdo[2] == apdo(3300, 11000, 3000) && last.peakMw == 17600);
            assert(last.ppsMinMv == 3300 && last.ppsMaxMv == 11000 && last.ppsLimitMa == 3000);
            assert(last.ppsMv == 8800 && last.ppsMa == 2000);
        };
        checkPd();
        s.f = Facts(); s.f.usb.known = s.f.usb.online = s.f.usb.ibusKnown = true;
        s.f.usb.adapterType = 1; s.f.usb.vbusUV = 5000000; s.f.usb.ibusUA = 500000;
        s.f.port.known = s.f.port.connected = s.f.port.sink = true;
        const uint64_t pc = s.now;
        s.tick(); checkPd();
        s.m.wake(60000);
        s.f.usb.ibusUA = -1; s.tick();
        s.f.usb.vbusUV = uint32_t(-1); s.f.usb.ibusUA = 1000000; s.tick();
        s.f.usb.vbusUV = 5000000; s.f.usb.ibusKnown = false; s.tick(); checkPd();
        const uint64_t duration = s.now - pc + 60000;
        s.f.usb.online = s.f.port.connected = false; s.tick(); s.tick();
        assert(last.durationMs == duration && last.path == Supply::Base && last.peakMw == 2500);
        assert(!last.pdos && !last.ppsLimitMa && !last.ppsMv && !last.ppsMa);
    }
    { // A transport reset forgets applied writes between the two acknowledgements, but the request survives.
        Sim s; s.pps(3000); s.run(2000, 1000);
        assert(s.m.pumpWant.ppsEntered);
        s.f.pump.buckReady = true;
        s.f.pump.ppsWantMv = 8800; s.f.pump.ppsWantMa = 2000;
        assert(s.step() && s.log.back().lever == PpsMv);
        s.m.transportReset();
        assert(s.step() && s.log.back().lever == PpsMa);
        s.f.usb.online = s.f.port.connected = false; s.run(3000, 1000);
        assert(!s.m.online && s.m.lastCharge.ppsMv == 8800 && s.m.lastCharge.ppsMa == 2000);
    }
    { // A firmware restart after the last acknowledgement must not erase the accepted PPS request.
        Sim s; s.pps(3000); s.run(2000, 1000);
        assert(s.m.pumpWant.ppsEntered);
        s.f.pump.buckReady = true;
        s.f.pump.ppsWantMv = 8800; s.f.pump.ppsWantMa = 2000;
        assert(s.step() && s.log.back().lever == PpsMv);
        assert(s.step() && s.log.back().lever == PpsMa);
        assert(!s.m.levers.script.active());
        s.m.firmwareReset();
        s.f.usb.online = s.f.port.connected = false; s.run(3000, 1000);
        assert(!s.m.online && s.m.lastCharge.ppsMv == 8800 && s.m.lastCharge.ppsMa == 2000);
    }
    { // The requested 9 V must actually arrive. Keep the measured buck peak across a missing USB reading.
        Sim s; s.f.usb.ibusUA = 1250000; s.tick();
        assert(s.m.supply.path == Supply::Fixed9);
        s.f.usb.known = false; s.f.usb.online = false; s.tick();
        assert(s.m.online && !s.m.lastCharge.durationMs);
        s.f.usb.known = true; s.tick();
        assert(s.m.lastCharge.path == Supply::Base && s.m.lastCharge.peakMw == 6250);
        Sim t; t.f.usb.ibusUA = 2100000; t.raise();
        t.f.port = {}; t.f.usb.online = false; t.tick();
        assert(t.m.lastCharge.path == Supply::Fixed9 && t.m.lastCharge.peakMw == 18900);
    }
    { // Property 6 may report SDP; property 7 says PD_SDP and UCSI has a fixed 9 V object.
        Sim s; s.tick();
        const int fv = s.find(Fv, 4490), limit = s.find(Icl, 500000), pdo = s.find(Pdo, 9000);
        assert(s.find(ChgEn, 0) == 0 && fv > 0 && s.find(ChgEn, 1) > fv);   // off, FV, on
        assert(limit > 0 && pdo > limit && s.count(Aicl) == 0 && s.count(Fcc) == 0);
        size_t at = s.mark();
        s.f.usb.vbusUV = 9000000; s.tick();
        assert(s.find(Icl, 3000000, at) >= 0);                        // min(5 A PDO, 3 A board)
        assert(s.find(Fcc, 6000000, at) >= 0);                        // min(property 11, 2 x 6.1 A curve)
        assert(s.m.raised(s.f));
        at = s.mark(); s.run(60000); assert(s.mark() == at);           // steady: nothing more
    }
    { // UCSI goes stale or loses its source list during the raise: no rollback.
        Sim s; s.tick(); size_t at = s.mark();
        s.f.port.known = false; s.run(8000);
        s.f.usb.vbusUV = 9000000; s.tick();
        assert(s.find(Icl, 3000000, at) >= 0);
        s.f.port.known = true; s.f.port.pdos = 0; s.run(8000);
        s.f.port.pdos = 2; s.run(8000);
        assert(s.find(Pdo, 5000) < 0 && s.count(Icl, at) == 1 && s.m.raised(s.f));
    }
    { // VBUS does not rise within 15 s: back to 5 V, back off, try again.
        Sim s; s.tick(); size_t at = s.mark();
        s.run(12000); assert(s.mark() == at);
        s.run(8000);
        const int five = s.find(Pdo, 5000, at), restore = s.find(Icl, 1500000, at);
        assert(five >= 0 && restore > five);
        at = s.mark(); s.run(4000); assert(s.mark() == at);            // 15 s backoff
        s.run(8000); assert(s.find(Icl, 500000, at) >= 0 && s.find(Pdo, 9000, at) >= 0);
        at = s.mark(); s.run(16000); assert(s.find(Pdo, 5000, at) >= 0);
        at = s.mark(); s.run(24000); assert(s.find(Pdo, 9000, at) < 0); // second failure: 30 s
        s.run(12000); assert(s.find(Pdo, 9000, at) >= 0);
        // A success clears the backoff: the next failure waits 15 s again.
        s.f.usb.vbusUV = 9000000; s.tick(); s.f.usb.vbusUV = 5000000; s.tick();
        at = s.mark(); s.run(12000); assert(s.find(Pdo, 9000, at) < 0);
        s.run(8000); assert(s.find(Pdo, 9000, at) >= 0);
    }
    { // A monitor at 99.5 % that cuts VBUS 0.75 s after every 9 V request and is back 1.1 s later (issue #785): it is
      // asked again after 15 s, then 30 s, not at once. A plug that was out for longer starts over.
        Sim s; s.f.battery.capacity = 9950; s.f.battery.mv = 4450;
        s.f.port.pdos = 5; s.f.port.pdo[1] = fixed(9000, 3000); s.f.port.pdo[2] = fixed(12000, 3000);
        s.f.port.pdo[3] = fixed(15000, 3000); s.f.port.pdo[4] = fixed(20000, 3000);
        auto away = [&](uint64_t ms) {
            s.f.usb.online = false; s.f.usb.vbusUV = 45000; s.run(ms, 100);
            s.f.usb.online = true; s.f.usb.vbusUV = 5000000;
        };
        auto asked = [&](uint64_t within) {
            const size_t at = s.mark();
            const uint64_t from = s.now;
            while (s.now < from + within && s.find(Pdo, 9000, at) < 0) s.tick(100);
            return s.find(Pdo, 9000, at) < 0 ? ~0ull : s.now - from;
        };
        assert(asked(1000) < 1000);
        for (uint64_t backoff : {15000, 30000}) {
            s.run(750, 100); away(1100);
            assert(asked(backoff - 2000) == ~0ull && s.m.online && s.m.supply.path == Supply::Base);
            assert(asked(2000) < 2000);
        }
        s.run(750, 100); away(3000); assert(asked(1000) < 1000);
        // 9 V came: the cut after it is a removal, and the next request does not wait.
        s.f.usb.vbusUV = 9000000; s.run(1000, 100); away(1100); assert(asked(1000) < 1000);
    }
    { // VBUS at or above 11 V: standby current, 5 V, then the saved limit.
        Sim s; s.raise(); const size_t at = s.mark();
        s.f.usb.vbusUV = 11500000; s.tick();
        const int standby = s.find(Icl, 500000, at), five = s.find(Pdo, 5000, at);
        assert(standby >= 0 && five > standby && s.find(Icl, 1500000, at) < 0);
        s.f.usb.vbusUV = 5000000; s.tick();
        assert(s.find(Icl, 1500000, at) > five && s.find(Fcc, 4000000, at) >= 0);
    }
    { // Computer port: one AICL rerun, never PDO; not before APSD named it. No ICL without the firmware's maximum.
        Sim s; s.f.usb.adapterType = 0; s.f.port.pd = false; s.f.port.pdos = 0;
        s.run(12000); assert(s.count(Aicl) == 0);
        s.f.usb.adapterType = 1; s.run(60000);
        assert(s.count(Aicl) == 1 && s.count(Icl) == 0 && s.count(Pdo) == 0);
        Sim c; c.f.usb.adapterType = 3; c.f.port.known = false; c.run(20000);
        assert(c.count(Aicl) == 1 && c.count(Icl) == 0 && c.count(Pdo) == 0);
        Sim h; h.f.port.sink = false; h.run(20000);                    // the tablet is the host
        assert(h.mark() == 0);
        // The firmware's maximum for the port, asked once and before AICL. It is gone with the attachment.
        const auto port = [](Sim &p) {
            p.dcp(); p.f.usb.adapterType = 1; p.f.usb.maxKnown = true; p.f.usb.maxUA = 900000; p.run(60000);
            assert(p.count(Icl) == 1 && p.find(Icl, 900000) >= 0 && p.find(Icl, 900000) < p.find(Aicl, 0) && p.m.computerPort(p.f));
        };
        Sim p; port(p);
        size_t at = p.mark(); p.f.usb.online = false; p.f.usb.vbusUV = 0; p.run(5000);
        assert(p.find(Icl, Supply::releaseUA, at) >= 0 && !p.m.supply.vote);
        at = p.mark(); p.dcp(); p.f.usb.online = true; p.f.usb.vbusUV = 5000000; p.run(60000);
        assert(p.find(Icl, 900000, at) < 0);
        // Named a charger later, or found to be a pump source that does not answer: the port's limit is released.
        Sim n; port(n); at = n.mark(); n.f.usb.adapterType = 2; n.run(5000);
        assert(n.find(Icl, Supply::releaseUA, at) >= 0 && !n.m.supply.vote);
        Sim e; port(e); at = e.mark(); e.m.supply.pump.evidence = true; e.run(2000);
        assert(e.find(Icl, Supply::releaseUA, at) >= 0 && !e.m.supply.vote);
        // A sample without the maximum changes nothing. One that comes late has AICL run again, after the limit.
        Sim l; port(l); at = l.mark(); l.f.usb.maxKnown = false; l.run(5000); l.f.usb.maxKnown = true; l.run(5000);
        assert(l.find(Icl, 900000, at) < 0 && l.find(Icl, Supply::releaseUA, at) < 0);
        Sim t; t.dcp(); t.f.usb.adapterType = 1; t.run(60000); assert(t.count(Aicl) == 1);
        at = t.mark(); t.f.usb.maxKnown = true; t.f.usb.maxUA = 900000; t.run(5000);
        assert(t.find(Icl, 900000, at) >= 0 && t.find(Aicl, 0, at) > t.find(Icl, 900000, at));
        // A USB-C port that offers 3 A.
        Sim u; port(u); at = u.mark(); u.f.usb.offerUA = 3000000; u.run(5000);
        assert(u.find(Icl, 3000000, at) >= 0 && u.find(Icl, 900000, at) < 0);
    }
    { // Full above the cut-off at low current, recharge below the recharge voltage.
        Sim s; s.dcp(); s.tick();
        size_t at = s.mark();
        s.f.battery.mv = 4450; s.f.battery.ma = 500; s.f.battery.capacity = 10000;
        s.run(20000); assert(s.find(ChgEn, 0, at) < 0);
        s.run(8000); assert(s.m.full() && s.find(ChgEn, 0, at) >= 0 && s.find(SetFull, 1, at) >= 0);
        at = s.mark(); s.f.battery.ma = 0; s.f.battery.mv = 4380;
        s.run(20000); assert(s.find(ChgEn, 1, at) < 0);
        s.run(8000); assert(!s.m.full() && s.find(ChgEn, 1, at) >= 0 && s.find(SetFull, 0, at) >= 0);
    }
    { // A full in the warm region below 100 % is the warm float voltage reached: charging off, but not charged;
      // at 100 % it is. Cooler, the next region's recharge threshold restarts the charge.
        Sim s; s.dcp(); s.f.battery.temp = 460; s.f.battery.capacity = 8100; s.tick();
        assert(s.find(Fv, 4130) >= 0);
        s.f.battery.mv = 4090; s.f.battery.ma = 500; s.run(28000);
        assert(s.m.cell.phase == Cell::Full && !s.m.full() && s.lastEnable() == 0 && s.find(SetFull, 1) < 0);
        s.f.battery.capacity = 10000; s.tick(); assert(s.m.full());
        s.f.battery.capacity = 8100; s.tick(); assert(!s.m.full());
        const size_t at = s.mark(); s.f.battery.temp = 300; s.f.battery.ma = 0; s.run(28000);
        assert(s.m.cell.phase == Cell::Normal && !s.m.full() && s.find(ChgEn, 1, at) >= 0 && s.lastEnable() == 1);
    }
    { // Leaving the warm region raises FV: off, FV, on.
        Sim s; s.f.battery.temp = 460; s.tick();
        assert(s.find(Fv, 4130) >= 0);
        const size_t at = s.mark(); s.f.battery.temp = 300; s.tick();
        const int off = s.find(ChgEn, 0, at), fv = s.find(Fv, 4490, at), on = s.find(ChgEn, 1, at);
        assert(off >= 0 && fv > off && on > fv);
        // A warm cell above the new FV: FV stays, charging stays off.
        Sim w; w.tick(); const size_t from = w.mark();
        w.f.battery.temp = 460; w.f.battery.mv = 4300; w.tick();
        assert(w.find(ChgEn, 0, from) >= 0 && w.find(Fv, 4130, from) < 0 && w.find(ChgEn, 1, from) < 0);
    }
    { // Cell over-voltage stops charging and the raised input until 4.4 V.
        Sim s; s.raise(); size_t at = s.mark();
        s.f.battery.mv = 4610; s.tick(); assert(s.find(ChgEn, 0, at) >= 0 && s.find(Pdo, 5000, at) >= 0);
        at = s.mark(); s.f.usb.vbusUV = 5000000; s.f.battery.mv = 4450; s.run(8000); assert(s.find(ChgEn, 1, at) < 0);
        s.f.battery.mv = 4390; s.tick(); assert(s.find(ChgEn, 1, at) >= 0 && s.find(Pdo, 9000, at) >= 0);
    }
    { // A firmware timer stopped charging: off until the next sample, on, back off.
        Sim s; s.dcp(); s.tick(); s.f.battery.ma = 0; size_t at = s.mark();
        s.run(56000); assert(s.find(ChgEn, 0, at) < 0);
        s.run(12000); const int off = s.find(ChgEn, 0, at);
        assert(off >= 0 && s.find(ChgEn, 1, size_t(off)) > off && s.m.cell.rearms == 1);
        at = s.mark(); s.run(100000); assert(s.find(ChgEn, 0, at) < 0); // 120 s on the second
        s.run(30000); assert(s.find(ChgEn, 0, at) >= 0 && s.m.cell.rearms == 2);
        at = s.mark(); s.f.battery.ma = 800; s.run(300000); assert(s.find(ChgEn, 0, at) < 0);
    }
    { // 80 % stop, 75 % resume, and the input stays at 9 V meanwhile.
        Sim s; s.raise(); s.f.limit = 80; size_t at = s.mark();
        s.f.battery.capacity = 8000; s.tick(); assert(s.find(ChgEn, 0, at) >= 0);
        s.f.battery.capacity = 7600; s.run(20000); assert(s.find(ChgEn, 1, at) < 0);
        s.f.battery.capacity = 7499; s.tick(); assert(s.find(ChgEn, 1, at) >= 0);
        assert(s.find(Pdo, 5000) < 0 && s.count(Pdo) == 1 && s.m.raised(s.f));
    }
    { // Linux qcom_battmgr end-threshold range 55..100 % (0 and 100 = unlimited).
        assert(ChargeModel::validLimit(0));
        assert(!ChargeModel::validLimit(1) && !ChargeModel::validLimit(50) && !ChargeModel::validLimit(54));
        assert(ChargeModel::validLimit(55) && ChargeModel::validLimit(80) && ChargeModel::validLimit(99));
        assert(ChargeModel::validLimit(100) && !ChargeModel::validLimit(101));
        Sim lo; lo.dcp(); lo.f.limit = 55;
        lo.f.battery.capacity = 5500; lo.tick(); assert(lo.m.held && lo.lastEnable() == 0);
        lo.f.battery.capacity = 5000; lo.tick(); assert(lo.m.held && lo.lastEnable() == 0);
        lo.f.battery.capacity = 4999; lo.tick(); assert(!lo.m.held && lo.lastEnable() == 1);
        Sim hi; hi.dcp(); hi.f.limit = 100;
        hi.f.battery.capacity = 10000; hi.tick(); assert(!hi.m.held && hi.lastEnable() == 1);
    }
    { // The 48 h charge time stops while held and starts over on resume.
        Sim s; s.dcp(); s.f.battery.ma = 800; s.run(47 * 3600000ull);
        assert(s.lastEnable() == 1);
        s.run(2 * 3600000ull); assert(s.lastEnable() == 0);             // vendor limit without a hold
        Sim h; h.dcp(); h.f.battery.ma = 800; h.f.limit = 80; h.f.battery.capacity = 8000;
        h.run(50 * 3600000ull); assert(h.lastEnable() == 0);
        h.f.battery.capacity = 7400; h.run(3600000); assert(h.lastEnable() == 1);
    }
    { // A refused input write never holds back charging; it is retried every 4 s.
        Sim s; s.reject = Icl; s.run(20000);
        assert(s.lastEnable() == 1 && s.count(Icl) >= 4 && s.count(Icl) <= 6 && s.count(Pdo) == 0);
        Sim l; l.results = {0, 0, 0, 0, -60}; l.tick();                 // the final enable timed out
        assert(l.log[4].lever == ChgEn && l.find(Pdo, 9000) > 4 && l.count(ChgEn) == 2);
        l.tick(); assert(l.lastEnable() == 1 && l.count(ChgEn) == 4);   // unknown: off, then on
    }
    { // A charger the firmware turned back on against a stop is stopped again, once per cell period.
        Sim s; s.dcp(); s.f.limit = 80; s.f.battery.capacity = 8500; s.tick();
        assert(s.lastEnable() == 0); size_t at = s.mark();
        s.f.battery.enable = 1; s.step(); assert(s.mark() == at + 1 && s.log[at].lever == ChgEn && !s.log[at].value);
        s.f.battery.enable = 1; assert(!s.step());                      // an overriding firmware: no write loop
        s.now += 4000; assert(s.step() && s.lastEnable() == 0);
    }
    { // A firmware that stops by itself is not fought through the readback; an unwritten FCC is never touched.
        Sim s; s.dcp(); s.tick(); size_t at = s.mark();
        s.f.battery.enable = 0; s.tick(); assert(s.mark() == at);
        s.f.battery.fccUA = 3000000; s.tick(); assert(s.mark() == at);
    }
    { // No usable cell sample: charging off at the normal FV until there is one.
        Sim s; s.dcp(); s.tick(); size_t at = s.mark();
        s.f.battery.known = false; s.tick(); assert(s.lastEnable() == 0 && s.find(Fv, 4490, at) < 0);
        s.f.battery.known = true; s.tick(); assert(s.lastEnable() == 1);
    }
    { // A new transport loses every acknowledgement: everything again.
        Sim s; s.raise(); s.m.transportReset(); const size_t at = s.mark(); s.tick();
        const int off = s.find(ChgEn, 0, at), on = s.find(ChgEn, 1, at);
        assert(off == int(at) && s.find(Fv, 4490, at) > off && on > s.find(Fv, 4490, at) &&
               s.find(Icl, 3000000, at) > on && s.find(Pdo, 9000, at) > on);
    }
    { // Removal: withdraw the cell decisions, restore the input votes, start over.
        Sim s; s.raise(); size_t at = s.mark();
        s.f.usb.online = false; s.f.usb.vbusUV = 0; s.f.port.connected = false; s.tick();
        assert(s.find(Fv, 4490, at) >= 0 && s.find(Fcc, 4000000, at) >= 0 && s.find(ChgEn, 1, at) > s.find(Fv, 4490, at) &&
               s.find(Icl, 1500000, at) >= 0 && s.find(Pdo, 5000, at) >= 0);
        at = s.mark(); s.run(20000); assert(s.mark() == at);
        s.f.usb.online = true; s.f.usb.vbusUV = 5000000; s.f.usb.adapterType = 1;
        s.f.port.connected = true; s.f.port.pd = false; s.f.port.pdos = 0; s.run(20000);
        assert(s.find(ChgEn, 0, at) == int(at) && s.find(Fv, 4490, at) > int(at) && s.lastEnable() == 1);
        assert(s.count(Aicl, at) == 1 && s.count(Icl, at) == 0 && s.count(Pdo, at) == 0);
    }
    // The charge pump path (qcom_battmgr.c pd_update's serial line at 923afcd8b90b).
    { // An SVOOC brick: the cell plan, then a session at 5 V once the pump measured its connector;
      // ICL 0 only after the curve; the buck sample after its answer.
        Sim s; s.brick(); s.tick(1000);
        assert(s.m.pumpWant.session && s.m.supply.path == Supply::Pump && s.m.rising(s.f) && s.lastEnable() == 1);
        s.f.pump.responded = s.f.pump.delivering = true; const size_t at = s.mark(); s.run(3000, 1000);
        assert(s.mark() == at);                                        // the session owns input and cell
        s.f.pump.needsBuckOff = true; s.f.usb.ibusUA = 2000;
        assert(s.step() && s.log[at].lever == Icl && s.log[at].value == 0 && !s.m.pumpWant.buckSampled);
        assert(!s.step() && s.m.pumpWant.buckSampled && s.m.pumpWant.buckUA == 2000);
        s.f.pump.buckReady = true;
        assert(!s.step() && !s.m.pumpWant.buckSampled && s.m.supply.reason == Supply::InUse);
        assert(s.m.computerPort(s.f) == false);
    }
    { // Declined: a PD charger takes 9 V once the session reports closed and the pump is not tried
      // again; a DCP brick stays at 5 V and is tried again after 30 s, then 60 s.
        Sim s; s.f.pump.ready = true; s.tick(1000);                     // an original adapter with PD: no 9 V first
        assert(s.m.pumpWant.session && s.m.supply.path == Supply::Pump && s.count(Pdo) == 0 && s.count(Icl) == 0);
        s.f.pump.end = PumpStatus::Declined; s.f.pump.seen = s.m.pumpWant.sequence;
        assert(!s.step() && !s.m.pumpWant.session && s.m.supply.path == Supply::Pump && s.m.supply.pump.closing);
        s.tick(1000);
        assert(!s.m.supply.pump.closing && s.find(Icl, 500000) > s.find(ChgEn, 1) && s.find(Pdo, 9000) > s.find(Icl, 500000));
        s.f.usb.vbusUV = 9000000; s.run(600000);
        assert(!s.m.pumpWant.session && s.m.raised(s.f) && s.m.supply.reason == Supply::PumpDeclined);
        Sim d; d.brick(); d.tick(1000); d.f.pump.end = PumpStatus::Declined; d.tick(1000); d.tick(1000);
        assert(!d.m.pumpWant.session && d.lastEnable() == 1 && d.count(Aicl) == 1 && d.count(Icl) == 0);
        d.run(24000); assert(!d.m.pumpWant.session);
        d.run(12000); assert(d.m.pumpWant.session);
        d.f.pump.end = PumpStatus::Declined; d.tick(1000);
        d.run(52000); assert(!d.m.pumpWant.session);
        d.run(12000); assert(d.m.pumpWant.session);
    }
    { // Failed after delivering on a PD charger: 9 V, then 30 s after the last delivery back to 5 V and a new session.
        Sim s; s.f.pump.ready = true; s.tick(1000);
        s.f.pump.responded = s.f.pump.delivering = true; s.tick(1000);
        s.f.pump.delivering = false; s.f.pump.end = PumpStatus::Failed; s.tick(1000);
        assert(!s.m.pumpWant.session && s.find(Pdo, 9000) < 0);           // 9 V only once closed
        s.tick(1000); assert(s.find(Pdo, 9000) >= 0);
        s.f.usb.vbusUV = 9000000; s.run(20000); size_t at = s.mark();
        assert(s.m.raised(s.f) && s.m.supply.reason == Supply::PumpBackoff);
        s.run(12000); assert(s.find(Icl, 500000, at) >= 0 && s.find(Pdo, 5000, at) > s.find(Icl, 500000, at));
        assert(!s.m.pumpWant.session);                                  // VBUS still 9 V
        s.f.usb.vbusUV = 5000000; s.run(3000, 1000);
        assert(s.find(Icl, 1500000, at) > s.find(Pdo, 5000, at) && s.m.pumpWant.session);
    }
    { // A hot connector or a protection exit keeps the pump off, never the buck.
        Sim s; s.brick(); s.f.pump.blocked = true; s.run(20000);
        assert(!s.m.pumpWant.session && s.lastEnable() == 1 && s.count(Aicl) == 1 && s.m.supply.reason == Supply::PumpBlocked);
        s.f.pump.blocked = false; s.tick(1000); assert(s.m.pumpWant.session);
        s.f.pump.responded = s.f.pump.delivering = true; s.tick(1000);
        s.f.pump.faulted = true; s.f.pump.delivering = false; s.f.pump.end = PumpStatus::Failed; s.tick(1000);
        assert(!s.m.pumpWant.session); s.run(600000);
        assert(!s.m.pumpWant.session && s.lastEnable() == 1 && s.m.supply.reason == Supply::PumpFaulted);
        const int vote = s.find(Icl, 2000000);                         // the known brick's 10 W at 5 V, then AICL
        assert(vote >= 0 && s.find(Aicl, 0, size_t(vote)) > vote && s.count(Aicl) == 2);
    }
    { // A normal end: output off and the buck input released, 15 s wait, FFC at 4.63 V with 1.5 A
      // then 1 A, 48 s idle with the output off, then the normal FV and the saved FCC.
        Sim s; s.brick(); s.f.battery.mv = 4400; s.f.battery.capacity = 9000; s.tail();
        const size_t suspend = size_t(s.find(Icl, 0));
        const int off = s.find(ChgEn, 0, suspend), release = s.find(Icl, 0xffffffffu);
        assert(off > int(suspend) && release > off && s.find(FullPara, 6 << 3 | 1 << 1) > off && s.count(ChgEn, suspend) == 1);
        assert(s.find(Icl, 2000000) > release && s.m.cell.phase == Cell::FfcWait && s.m.supply.reason == Supply::PumpDone);
        size_t at = s.mark(); s.run(12000); assert(s.mark() == at);
        s.f.battery.ma = 1400; s.run(8000);
        const int fv = s.find(Fv, 4630, at), fcc = s.find(Fcc, 1500000, at), on = s.find(ChgEn, 1, at);
        assert(fv >= 0 && fcc > fv && s.find(FullPara, 6 << 3 | 2 << 1, at) > fcc && on > fcc && s.m.cell.phase == Cell::FfcFast);
        at = s.mark(); s.f.battery.mv = 4545; s.run(12000); assert(s.find(Fcc, 1000000, at) < 0);
        s.run(4000); assert(s.find(Fcc, 1000000, at) >= 0);             // four voltage hits
        at = s.mark(); s.f.battery.mv = 4450; s.f.battery.ma = 800; s.run(8000);  // two current hits
        assert(s.m.cell.phase == Cell::FfcIdle && s.find(ChgEn, 0, at) == int(at) && s.find(Fv, 4490, at) > int(at) &&
               s.find(Fcc, 4000000, at) > int(at) && s.find(FullPara, 6 << 3 | 3 << 1, at) >= 0 && s.lastEnable() == 0);
        at = s.mark(); s.run(44000); assert(s.mark() == at);
        s.run(4000);                                                    // the twelfth idle sample
        assert(s.m.cell.phase == Cell::Normal && s.find(FullPara, 6 << 3, at) >= 0 && s.lastEnable() == 1);
        assert(s.count(Fcc) == 3 && !s.m.pumpWant.session);              // no envelope, no pump while the tail is owned
    }
    { // Full after the tail; a recharge ends the tail and the pump gets its next session at once.
        Sim s; s.brick(); s.tail(); s.f.battery.capacity = 10000; s.f.battery.mv = 4490; s.run(20000);
        assert(s.m.full() && s.find(SetFull, 1) >= 0 && s.lastEnable() == 0 && !s.m.pumpWant.session);
        s.f.battery.mv = 4380; s.f.battery.ma = 0; s.run(20000); assert(s.m.full());
        const size_t at = s.mark(); s.run(4000);                       // the sixth sample at or below 4390 mV
        // The cell side first (SET_FULL 0, CHG_EN 1), then the session; nothing written after it opened.
        assert(!s.m.full() && s.find(SetFull, 0, at) >= 0 && s.find(ChgEn, 1, at) > s.find(SetFull, 0, at) &&
               s.lastEnable() == 1 && s.log.back().lever == ChgEn && s.m.pumpWant.session);
    }
    { // A session that ended at the warm cell's voltage: the pumps come back below 40 C, not at 43 C. A cell above the
      // recharge voltage, or one that ended at its normal temperature, keeps its tail.
        for (int temp : {445, 435, 425}) for (int mv : {4120, 4395}) {
            Sim s; s.brick(); s.f.battery.temp = temp; s.f.battery.mv = mv; s.f.battery.capacity = 7000; s.tail();
            assert(!s.m.pumpWant.session && s.m.supply.pump.tail);
            s.f.battery.ma = 1500; s.f.battery.temp = 420; s.run(20000);
            s.f.battery.temp = 400; s.run(20000); assert(!s.m.pumpWant.session && s.m.supply.pump.tail);
            s.f.battery.temp = 390; s.run(8000);
            assert(s.m.pumpWant.session == (temp >= 430 && mv < 4390) && s.m.supply.pump.tail != s.m.pumpWant.session);
        }
    }
    { // The adapter's reset after a session: 1.2 s without VBUS is no removal; with the plug detected the tail and the
      // attachment stay. Without the plug both end at once.
        Sim s; s.brick(); s.tail(); s.tick(); size_t at = s.mark();
        const uint32_t attachment = s.m.pumpWant.attachment;
        s.f.usb.cidKnown = true; s.f.usb.cid = 1;
        s.f.usb.online = false; s.f.usb.vbusUV = 200000; s.run(1200, 400);
        assert(s.mark() == at && s.m.online && s.m.rising(s.f) && s.m.pumpWant.online);
        s.f.usb.online = true; s.f.usb.vbusUV = 5000000; s.tick(1000);
        assert(s.find(ChgEn, 0, at) == int(at) && s.find(Icl, 2000000, at) > int(at) && s.count(Aicl, at) == 1);
        assert(s.m.cell.phase == Cell::FfcWait && s.m.supply.pump.tail && s.m.supply.pump.evidence);
        assert(s.m.pumpWant.attachment == attachment);
        assert(!s.m.lastCharge.durationMs);
        at = s.mark(); s.f.usb.cid = 0; s.f.usb.online = false; s.f.usb.vbusUV = 200000; s.run(400, 400);
        assert(s.m.lastCharge.path == Supply::Pump && s.m.lastCharge.durationMs > 0);
        assert(!s.m.online && s.find(Fv, 4490, at) >= 0 && s.find(Icl, 0xffffffffu, at) >= 0 && !s.m.supply.pump.evidence);
        assert(s.m.pumpWant.attachment == attachment + 1 && !s.m.pumpWant.online);
        Sim c; c.brick(); c.tail(); c.f.usb.online = false; c.f.usb.vbusUV = 0; c.f.usb.cidKnown = true; c.f.usb.cid = 1;
        c.run(2000, 1000); assert(c.m.online && c.m.supply.pump.tail);
        // Still without power after 3 s, the plug in: a removal. What comes back later starts over.
        c.run(2000, 1000); assert(!c.m.online && !c.m.supply.pump.tail && !c.m.supply.pump.evidence && !c.m.rising(c.f));
        c.f.usb.online = true; c.f.usb.vbusUV = 5000000; c.run(4000, 1000); assert(c.m.pumpWant.session);
    }
    { // Removal during a delivery: the hold runs out, the suspended input is released (retried until
      // taken), everything learnt about the attachment goes, the next one starts clean.
        Sim s; s.brick(); s.tick(1000);
        s.f.pump.responded = s.f.pump.delivering = s.f.pump.needsBuckOff = true; s.tick(1000);
        assert(s.m.supply.suspended && s.m.levers.same(Icl, 0));
        size_t at = s.mark(); s.reject = Icl;
        s.f.usb.online = false; s.f.usb.vbusUV = 0; s.run(2000, 1000);
        assert(s.m.online && s.mark() == at);                           // the 3 s hold while cable stays attached
        s.run(10000, 1000);
        assert(!s.m.online && !s.m.pumpWant.session && !s.m.supply.pump.evidence && s.m.supply.path == Supply::Base);
        assert(s.m.supply.suspended && s.count(Icl, at) >= 2 && s.find(Icl, 0xffffffffu, at) >= 0);
        s.reject = -1; s.run(8000);                                     // next try after the 4 s lever retry
        assert(!s.m.supply.suspended && !s.m.supply.vote);
        s.f.port.connected = false; s.tick(1000);
        at = s.mark(); s.f.pump = {}; s.f.pump.ready = true; s.f.pump.seen = s.m.pumpWant.sequence;
        s.f.usb.online = true; s.f.usb.vbusUV = 5000000; s.f.port.connected = true; s.tick(1000);
        assert(s.m.pumpWant.session && s.count(Icl, at) == 0 && s.lastEnable() == 1);   // no suspension carried over
    }
    { // Issue #105: 3 s vooc_online_keep across SUPERVOOC handshake/tail VBUS dips (0.2-0.6 V for
      // 1.15-1.56 s) preserves SUPERVOOC evidence across SDP reclassification (adapterType 1).
        Sim h; h.brick(); h.tick(1000);
        assert(h.m.pumpWant.session && h.m.pumpWant.kind == PumpWant::Svooc);
        // Handshake completes right as the adapter drops VBUS to 0.4 V for 1.56 s.
        h.f.pump.responded = true; h.f.pump.end = PumpStatus::Failed; h.f.pump.sourceLost = true;
        h.f.usb.online = false; h.f.usb.vbusUV = 400000;
        h.run(1560, 390);
        assert(h.m.online && h.m.supply.pump.failures == 0 && !h.m.supply.pump.backoff);
        assert(h.m.supply.pump.evidence);
        // VBUS returns at 5 V reclassified by ADSP battmgr as SDP (adapterType 1, 4 W): SUPERVOOC reopens.
        h.f.usb.online = true; h.f.usb.vbusUV = 5000000; h.f.usb.adapterType = 1;
        h.tick(1000);
        assert(h.m.online && h.m.supply.pump.evidence && !h.m.computerPort(h.f));
        assert(h.m.pumpWant.session && h.m.pumpWant.kind == PumpWant::Svooc);

        // Fast-charge -> buck tail VBUS dip (1.56 s) returning as SDP keeps the 2 A (10 W) buck tail vote.
        Sim bt; bt.brick(); bt.tail(); bt.tick(500);
        const size_t tailAt = bt.mark();
        bt.f.usb.cidKnown = true; bt.f.usb.cid = 1;
        bt.f.usb.online = false; bt.f.usb.vbusUV = 300000;
        bt.run(1560, 390);
        assert(bt.m.online && bt.m.supply.pump.tail && bt.m.supply.pump.evidence);
        bt.f.usb.online = true; bt.f.usb.vbusUV = 5000000; bt.f.usb.adapterType = 1;
        bt.tick(1000);
        assert(bt.find(Icl, 2000000, tailAt) >= 0 && !bt.m.computerPort(bt.f));

        // A USB-A brick's cable pulls CC up from VBUS, so its reset empties the port too: with the plug detected that
        // is no removal within 3 s. Without the plug it is one as soon as the pumps are off.
        for (bool out : {false, true}) {
            Sim u; u.brick(); u.f.usb.cidKnown = true; u.f.usb.cid = 1; u.tick(1000);
            u.f.pump.responded = u.f.pump.delivering = u.f.pump.needsBuckOff = true; u.tick(1000);
            const size_t at = u.mark();
            u.f.usb.online = false; u.f.usb.vbusUV = 0; u.f.port.connected = false; u.f.usb.cid = !out;
            u.run(400, 200);
            assert(u.m.online != out && u.m.supply.pump.evidence != out && (u.find(Icl, 0xffffffffu, at) >= 0) == out);
            u.run(2400, 200); assert(u.m.online != out);
            u.run(600, 200); assert(!u.m.online && !u.m.supply.pump.evidence && u.find(Icl, 0xffffffffu, at) >= 0);

            Sim t; t.brick(); t.f.usb.cidKnown = true; t.f.usb.cid = 1; t.tail(); t.tick(500);
            t.f.usb.online = false; t.f.usb.vbusUV = 400000; t.f.port.connected = false; t.f.usb.cid = !out;
            t.tick(100);
            assert(t.m.online != out && t.m.supply.pump.tail != out && t.m.supply.pump.evidence != out);
        }
        // A USB device in place of the brick, the plug detected again: OTG ends the hold.
        Sim o; o.m.otgBoostMa = 1250; o.brick(); o.f.usb.cidKnown = true; o.f.usb.cid = 1; o.tick(1000);
        o.f.pump.responded = o.f.pump.delivering = o.f.pump.needsBuckOff = true; o.tick(1000);
        o.f.usb.online = false; o.f.usb.vbusUV = 0; o.run(400, 200);
        assert(o.m.online && o.m.supply.pump.evidence);
        o.m.otgRequest = true; o.run(200, 200);
        assert(!o.m.online && !o.m.supply.pump.evidence);
        // The cable's far end moved to a computer within the hold: one silent session, then its evidence is gone.
        Sim f; f.brick(); f.f.usb.cidKnown = true; f.f.usb.cid = 1; f.tick(1000);
        f.f.pump.responded = true; f.f.pump.end = PumpStatus::Failed; f.f.pump.sourceLost = true;
        f.f.usb.online = false; f.f.usb.vbusUV = 0; f.run(1600, 400);
        f.f.usb.online = true; f.f.usb.vbusUV = 5000000; f.f.usb.adapterType = 1; f.f.pump.sourceLost = false; f.tick(1000);
        assert(f.m.pumpWant.session && f.m.supply.pump.evidence && !f.m.levers.same(Icl, 2000000));
        f.f.pump.end = PumpStatus::Declined; f.run(4000, 1000);
        assert(!f.m.supply.pump.evidence && f.m.computerPort(f.f) && !f.m.pumpWant.session);
        f.run(600000); assert(!f.m.pumpWant.session && f.m.supply.path == Supply::Base);
    }
    { // Unknown or Type-C current without PD: one try once BC1.2 detection is over, none after no answer.
      // A computer port named after a moment of unknown type is never tried.
        Sim s; s.dcp(); s.f.usb.adapterType = 0; s.f.pump.ready = true; s.tick(1000);
        assert(!s.m.pumpWant.session);
        s.run(2000, 1000); assert(s.m.pumpWant.session);
        s.f.pump.end = PumpStatus::Declined; s.tick(1000); s.tick(1000);
        s.run(600000); assert(!s.m.pumpWant.session && s.m.supply.path == Supply::Base);
        Sim c; c.dcp(); c.f.usb.adapterType = 0; c.f.pump.ready = true; c.tick(1000);
        c.f.usb.adapterType = 1; c.run(600000); assert(!c.m.pumpWant.session && c.m.supply.pump.openSeq == 0);
        Sim t; t.dcp(); t.f.usb.adapterType = 5; t.f.pump.ready = true; t.run(3000, 1000);
        t.f.pump.responded = true; t.f.pump.end = PumpStatus::Failed; t.tick(1000); t.tick(1000);
        t.run(28000); assert(!t.m.pumpWant.session);
        t.run(8000); assert(t.m.pumpWant.session);                      // answered: the normal retries
    }
    { // A pump that never reports the withdrawal: the input stays suspended for 3 s, then it counts as
      // closed. A report the pump made before it saw the current want is never taken as a result.
        Sim s; s.brick(); s.tick(1000);
        s.f.pump.responded = s.f.pump.delivering = s.f.pump.needsBuckOff = true; s.tick(1000);
        assert(s.m.levers.same(Icl, 0));
        const size_t at = s.mark();
        s.stuck = true; s.f.stop = true; s.tick(1000);
        assert(!s.m.pumpWant.session && s.m.supply.pump.closing && s.mark() == at);
        s.run(2000, 1000); assert(s.m.supply.pump.closing && s.mark() == at && s.m.pumpCloseTimeouts == 0);
        s.tick(1000);
        assert(!s.m.supply.pump.closing && s.m.pumpCloseTimeouts == 1 && s.find(Icl, 0xffffffffu) > 0);
        Sim d; d.brick(); d.tick(1000); d.f.pump.end = PumpStatus::Declined; d.tick(1000); d.tick(1000);
        assert(d.m.supply.pump.failures == 1);
        d.stuck = true;
        while (!d.m.pumpWant.session) d.tick(1000);                    // the retry opens; the pump still shows Declined
        d.tick(1000); assert(d.m.pumpWant.session && d.m.supply.pump.failures == 1 && !d.m.pumpOpenTimeouts);
        d.stuck = false; d.tick(1000); assert(d.m.pumpWant.session && d.f.pump.end == PumpStatus::Running);
    }
    { // A pump thread that never answers an open: after 3 s a failure, and 9 V at once; the next try
      // waits for its backoff. A report that answers does not count.
        Sim s; s.f.pump.ready = true; s.stuckOnOpen = true; s.tick(1000);
        assert(s.m.pumpWant.session && s.count(Pdo) == 0);
        s.run(2000, 1000); assert(s.m.pumpWant.session && !s.m.pumpOpenTimeouts);
        s.tick(1000);
        assert(!s.m.pumpWant.session && s.m.pumpOpenTimeouts == 1 && s.m.supply.pump.failures == 1 &&
               s.find(Pdo, 9000) > s.find(Icl, 500000) && s.m.supply.path == Supply::Fixed9);
        s.f.usb.vbusUV = 9000000; s.run(20000); assert(!s.m.pumpWant.session && s.m.pumpOpenTimeouts == 1);
        // A pump that never reports its connector: 5 V for 3 s, then the 9 V path as before.
        Sim d; d.f.pump.ready = true; d.stuck = true; d.run(2000, 1000);
        assert(!d.m.pumpWant.session && d.count(Pdo) == 0 && d.m.rising(d.f));
        d.run(2000, 1000); assert(!d.m.pumpWant.session && d.find(Pdo, 9000) >= 0 && !d.m.pumpOpenTimeouts);
    }
    { // A hot connector at insertion is a measurement: 9 V at once, the pump later.
        Sim s; s.f.pump.ready = s.f.pump.blocked = true; s.tick(1000);
        assert(!s.m.pumpWant.session && s.find(Pdo, 9000) > s.find(Icl, 500000) && s.m.supply.pump.missing);
    }
    // QC 9 V (qcom_battmgr_pd_update's QC line) and PPS through the pumps (erhai_pps.c).
    { // QC: HVDCP detection on a DCP every 30 s; once the firmware names HVDCP: 500 mA, 9 V, then
      // USB_CURR_MAX capped at 3 A and one AICL at 9 V.
        Sim s; s.dcp(); s.tick();
        assert(s.find(QcDetect, 0) > s.find(ChgEn, 1) && s.count(QcDetect) == 1 && s.count(Qc) == 0);
        size_t at = s.mark(); s.run(24000); assert(s.count(QcDetect, at) == 0);
        s.run(8000); assert(s.count(QcDetect, at) == 1 && s.m.supply.reason == Supply::NotPd);
        at = s.mark(); s.f.usb.adapterType = 0x80; s.f.usb.maxKnown = true; s.f.usb.maxUA = 3500000; s.tick(1000);
        assert(s.seq(at, {{true, Icl, 500000}, {true, Qc, 9000}}) && s.m.supply.path == Supply::Qc9 && s.m.rising(s.f));
        at = s.mark(); s.f.usb.vbusUV = 8900000; s.tick();
        assert(s.find(Icl, 3000000, at) >= 0 && s.find(Aicl, 0, at) > s.find(Icl, 3000000, at) && s.m.raised(s.f));
        assert(s.find(Fcc, 6000000, at) >= 0 && s.m.supply.reason == Supply::InUse);   // the raised envelope
        at = s.mark(); s.run(120000); assert(s.mark() == at);           // steady: no AICL, QC or detection again
        // Unknown USB_CURR_MAX: 2 A. A PD source, a computer port or an SVOOC brick: no detection.
        Sim u; u.dcp(); u.f.usb.realKnown = true; u.f.usb.realType = 0x82; u.tick(1000); u.f.usb.vbusUV = 9000000; u.tick();
        assert(u.find(Icl, 2000000) > u.find(Qc, 9000) && u.count(QcDetect) == 0);
        Sim p; p.run(60000); assert(p.count(QcDetect) == 0 && p.count(Qc) == 0);
        Sim c; c.dcp(); c.f.usb.adapterType = 1; c.run(60000); assert(c.count(QcDetect) == 0);
        Sim b; b.brick(); b.tick(1000); b.f.pump.responded = true; b.f.pump.end = PumpStatus::Failed; b.run(120000);
        assert(b.count(QcDetect) == 0 && b.count(Qc) == 0);
        // BrickID in REAL_TYPE alone is no serial response. A DCP can still be tested for QC.
        Sim n; n.dcp(); n.f.usb.realKnown = true; n.f.usb.realType = 9; n.run(60000);
        assert(n.count(QcDetect) && n.count(Qc) == 0 && !n.m.supply.pump.evidence && n.find(Icl, 2000000) < 0);
        // A dock that charges the tablet: nothing takes its D+/D-, whatever the adapter type; a PPS source keeps its pumps.
        for (const unsigned type : {0u, 2u, 5u, 9u, 0x81u}) {
            Sim d; d.brick(); d.f.usb.adapterType = type; d.f.port.peripheral = true; d.run(60000);
            assert(!d.m.pumpWant.session && d.count(QcDetect) == 0 && d.count(Qc) == 0);
        }
        {
            Facts f; f.usb.known = f.usb.online = true; f.usb.adapterType = 17;
            f.port.known = f.port.connected = f.port.sink = f.port.pd = true; f.port.pdos = 2;
            f.port.pdo[0] = 100u << 10 | 300; f.port.pdo[1] = 0xcu << 28 | 110u << 17 | 33u << 8 | 100;
            assert(classify(f, 9000).dedicated && classify(f, 9000).apdo);
            f.port.peripheral = true;
            assert(!classify(f, 9000).dedicated && classify(f, 9000).listed && classify(f, 9000).apdo);
        }
        // An unconfirmed BrickID probe stays stopped on 9, while reclassification to DCP retains dedicated/QC routing.
        Sim r; r.brick(); r.f.usb.adapterType = 9; r.tick(1000);
        r.f.pump.end = PumpStatus::Failed; r.tick(1000);
        assert(r.m.supply.pump.brickIdTried && !r.m.supply.pump.evidence && !r.m.pumpWant.session);
        r.run(60000); assert(!r.m.pumpWant.session);
        r.f.usb.adapterType = 2; r.tick(1000);
        assert(r.m.pumpWant.session);
        r.f.pump.end = PumpStatus::Failed; r.run(10000);
        assert(!r.m.pumpWant.session && r.count(QcDetect) >= 1);
        Sim m; m.dcp(); m.f.usb.adapterType = 9; m.tick(1000);
        assert(m.m.supply.pump.missing);
        m.f.usb.adapterType = 2; m.f.pump.ready = true; m.tick(1000);
        assert(m.m.pumpWant.session);
    }
    { // QC that has not risen 350 ms after the request: 5 V, the saved limit, 15 s back off; at 11 V too.
        Sim s; s.dcp(); s.f.usb.adapterType = 0x81; s.tick(1000);
        size_t at = s.mark(); s.tick(1000);
        const int five = s.find(Qc, 5000, at);
        assert(five >= 0 && s.find(Icl, 1500000, at) > five && s.m.supply.path == Supply::Base);
        at = s.mark(); s.run(12000, 1000); assert(s.find(Qc, 9000, at) < 0 && s.m.supply.reason == Supply::BackingOff);
        for (int i = 0; i < 4 && s.find(Qc, 9000, at) < 0; ++i) s.tick(1000);
        assert(s.find(Qc, 9000, at) >= 0);
        at = s.mark(); s.f.usb.vbusUV = 11200000; s.tick(1000);
        assert(s.seq(at, {{true, Qc, 5000}}) && s.m.supply.path == Supply::Base);
        s.f.usb.vbusUV = 5000000; at = s.mark(); s.run(28000, 1000); assert(s.find(Qc, 9000, at) < 0);   // 30 s
        s.run(4000, 1000); assert(s.find(Qc, 9000, at) >= 0);
    }
    { // PPS, 3 A source: at 5 V at once, the entry in its order with the buck suspended before the first
      // request, the request the firmware took for the session; its requests in order; the buck released on
      // the session's word.
        Sim s; s.pps(3000); s.tick(1000);
        assert(s.m.pumpWant.session && s.m.pumpWant.kind == PumpWant::Pps && s.m.supply.path == Supply::Pps);
        assert(s.m.pumpWant.ppsMinMv == 3300 && s.m.pumpWant.ppsMaxMv == 11000 && s.m.pumpWant.ppsLimitMa == 3000);
        assert(s.count(Pdo) == 0 && s.count(Icl) == 0);
        size_t at = s.mark(); s.tick(1000);
        assert(s.seq(at, {{true, PpsEn, 1}, {true, Icl, 0}, {true, PpsMv, 8400}, {true, PpsMa, 1000},
                          {true, FastAllow, 1}, {true, ChgEn, 1}, {true, Fcc, 6000000}, {true, CpInit, 1}, {true, Mos, 1}}));
        assert(s.m.pumpWant.ppsEntered && s.m.pumpWant.ppsMv == 8400 && s.m.pumpWant.ppsMa == 1000 && !s.m.pumpWant.ppsRefused);
        assert(s.m.supply.suspended && s.count(Icl) == 1);
        s.f.pump.buckReady = true;
        at = s.mark(); s.f.pump.ppsWantMv = 8800; s.f.pump.ppsWantMa = 2000; s.tick(1000);
        assert(s.seq(at, {{true, PpsMv, 8800}, {true, PpsMa, 2000}}) && s.mark() == at + 2 && s.m.pumpWant.ppsMa == 2000);
        at = s.mark(); s.f.pump.needsBuckOff = s.f.pump.buckReady = false; s.tick(1000);
        assert(s.seq(at, {{true, Icl, 0xffffffffu}}) && !s.m.supply.suspended && s.m.pumpWant.session);
        // Outside the APDO or above the source's limit: never written, refused.
        at = s.mark(); s.f.pump.ppsWantMv = 11200; s.tick(1000);
        assert(s.mark() == at && s.m.pumpWant.ppsRefused && s.m.pumpWant.ppsMv == 8800);
        // A refused request: refused, not sent again for 4 s; another one at once.
        s.f.pump.ppsWantMv = 9000; s.f.pump.ppsWantMa = 2500; s.results = {7}; at = s.mark(); s.tick(1000);
        assert(s.seq(at, {{true, PpsMv, 9000}}) && s.mark() == at + 1 && s.m.pumpWant.ppsRefused);
        s.tick(1000); s.tick(1000); assert(s.mark() == at + 1);
        s.run(2000, 1000); assert(s.seq(at + 1, {{true, PpsMv, 9000}, {true, PpsMa, 2500}}) && !s.m.pumpWant.ppsRefused);
        assert(s.m.supply.reason == Supply::InUse && s.m.rising(s.f));
    }
    { // PPS, 5 A source: the limit is the APDO's 5 A, then the grant once read.
        Sim s; s.pps(5000); s.tick(1000); s.tick(1000);
        assert(s.m.pumpWant.ppsLimitMa == 5000 && s.find(Icl, 0) >= 0 && s.find(PpsMa, 1000) >= 0);
        assert(s.f.pump.ppsTargetMa == 4000);
        s.f.usb.ppsMaxKnown = true; s.f.usb.ppsMaxMa = 4500; s.tick(1000);
        assert(s.m.pumpWant.ppsLimitMa == 4500);
        s.f.usb.ppsMaxKnown = false; s.f.port.known = false; s.tick(1000);
        assert(s.m.pumpWant.ppsLimitMa == 4500 && s.m.pumpWant.ppsMaxMv == 11000);   // a lost read is no change
        Sim n; n.f.port.pdos = 3; n.f.port.pdo[2] = apdo(3300, 5900, 3000); n.f.pump.ppsReady = true; n.tick(1000);
        assert(!n.m.pumpWant.session && n.m.supply.path == Supply::Fixed9 && n.m.pumpWant.ppsLimitMa == 0);
        n.f.usb.vbusUV = 9000000; n.tick(); assert(n.m.supply.reason == Supply::NoApdo);
    }
    { // A PPS session that fails: the pumps off first, then the revert in its order, and the fixed
      // contract in the same tick once VBUS is back at 5 V; PPS again from 9 V in its retry slot.
        Sim s; s.pps(3000); s.tick(1000); s.tick(1000);
        s.f.usb.vbusUV = 8400000; s.f.pump.delivering = true; s.tick(1000);
        s.f.pump.delivering = false; s.f.pump.end = PumpStatus::Failed; size_t at = s.mark(); s.tick(1000);
        assert(s.mark() == at && !s.m.pumpWant.session && s.m.supply.path == Supply::Pps);   // closing: nothing written
        s.tick(1000);
        assert(s.seq(at, {{true, PpsMa, 1000}, {true, PpsMv, 5000}, {true, Mos, 0}, {true, FastAllow, 0}, {true, ChgEn, 1},
                          {true, PpsEn, 0}, {true, Pdo, 5000}, {true, Fcc, 4000000}, {true, Icl, 0xffffffffu}}));
        assert(s.mark() == at + 9 && s.m.supply.path == Supply::Pps && s.m.supply.ppsDirty);  // VBUS still 8.4 V
        at = s.mark(); s.tick(1000); assert(s.find(PpsEn, 0, at) >= 0);   // still high after one PD poll: again
        at = s.mark(); s.f.usb.vbusUV = 5000000; s.tick(1000);
        assert(s.seq(at, {{true, Icl, 500000}, {true, Pdo, 9000}}) && s.m.supply.path == Supply::Fixed9 && !s.m.supply.ppsDirty);
        s.f.usb.vbusUV = 9000000; s.tick(); at = s.mark();
        assert(s.m.supply.reason == Supply::PumpBackoff && !s.m.pumpWant.session);
        s.run(20000); assert(s.find(Pdo, 5000, at) < 0);
        s.run(8000);                                                    // 30 s after it delivered
        assert(s.find(Icl, 500000, at) >= 0 && s.find(Pdo, 5000, at) > s.find(Icl, 500000, at) &&
               !s.m.pumpWant.session && s.m.rising(s.f));
        s.f.usb.vbusUV = 5000000; s.run(2000, 1000);                   // the limit found before 9 V: released
        assert(s.find(Icl, 0xffffffffu, at) > s.find(Pdo, 5000, at) && s.m.pumpWant.session &&
               s.m.pumpWant.kind == PumpWant::Pps && !s.m.pumpWant.ppsRefused);
    }
    { // A refused entry write ends the session (a refused request is the session's to end), the
      // revert follows; exhausted keeps PPS off until the session clears it; a withdrawn PPS session
      // that never reports closed holds the input for 7 s.
        Sim s; s.pps(3000); s.tick(1000); s.reject = FastAllow; size_t at = s.mark(); s.tick(1000);
        assert(s.seq(at, {{true, PpsEn, 1}, {true, Icl, 0}, {true, PpsMv, 8400}, {true, PpsMa, 1000}, {true, FastAllow, 1}}));
        assert(!s.m.pumpWant.session && s.find(PpsEn, 0, at) > 0 && s.m.supply.ppsDirty);   // FastAllow 0 refused too
        const size_t revert = s.mark(); s.reject = -1; s.run(3000, 1000); assert(s.mark() == revert);
        s.tick(1000);                                                   // the revert again after the lever retry
        assert(s.find(PpsEn, 0, revert) >= 0 && s.find(Pdo, 9000, revert) > s.find(Icl, 0xffffffffu, revert));
        Sim r; r.pps(3000); r.tick(1000); r.results = {0, 0, 7}; r.tick(1000);
        assert(r.m.pumpWant.session && r.m.pumpWant.ppsRefused && !r.m.pumpWant.ppsEntered);
        Sim e; e.pps(3000); e.f.pump.exhausted = true; e.tick(1000);
        assert(!e.m.pumpWant.session && e.m.supply.path == Supply::Fixed9);
        e.f.usb.vbusUV = 9000000; e.tick(); assert(e.m.supply.reason == Supply::PpsExhausted);
        e.run(60000); assert(!e.m.pumpWant.session);
        e.f.pump.exhausted = false; at = e.mark(); e.run(4000); e.run(30000);    // cleared: PPS in the next slot
        assert(e.find(Pdo, 5000, at) >= 0);
        Sim t; t.pps(3000); t.tick(1000); t.tick(1000); t.stuck = true; t.f.stop = true; at = t.mark(); t.tick(1000);
        assert(!t.m.pumpWant.session && t.m.supply.pump.closing);
        t.run(5000, 1000); assert(t.m.supply.pump.closing && t.mark() == at);
        t.run(2000, 1000); assert(!t.m.supply.pump.closing && t.m.pumpCloseTimeouts == 1 && t.find(PpsEn, 0, at) >= 0);
    }
    { // SUPERVOOC first on a charger it may be; declined, PPS at 5 V without 9 V in between. A removal
      // during a PPS session holds until it closed; the revert then runs offline.
        Sim s; s.pps(3000); s.f.pump.ready = true; s.tick(1000);
        assert(s.m.pumpWant.session && s.m.pumpWant.kind == PumpWant::Svooc);
        s.f.pump.end = PumpStatus::Declined; s.tick(1000); s.tick(1000);
        assert(s.m.pumpWant.session && s.m.pumpWant.kind == PumpWant::Pps && s.count(Pdo) == 0);
        s.tick(1000); assert(s.m.pumpWant.ppsEntered);
        size_t at = s.mark(); s.stuck = true;
        s.f.usb.online = false; s.f.usb.vbusUV = 0; s.f.port.connected = false; s.run(5000, 1000);
        assert(s.m.online && s.mark() == at && s.m.supply.pump.closing);    // pumps not yet off
        s.stuck = false; s.run(3000, 1000);
        assert(!s.m.online && s.find(PpsEn, 0, at) >= 0 && s.find(Pdo, 5000, at) >= 0 && !s.m.supply.ppsDirty);
        at = s.mark(); s.run(20000); assert(s.mark() == at);
    }
    { // The port as a USB source (qcom_battmgr_otg_init/otg_worker): source detection once, the boost only on the
      // firmware's request and after charging stood down, the current limit first, off at once when the sink leaves.
        Sim s; s.m.otgBoostMa = 1250; s.tick();
        const int ap = s.find(OtgAp, 1), sw = s.find(OtgSwitch, 1);
        assert(ap > s.find(ChgEn, 1) && sw > ap && s.m.otgReady && s.count(OtgVbus) == 0);
        size_t at = s.mark(); s.run(20000); assert(s.count(OtgAp, at) == 0 && s.count(OtgVbus, at) == 0);
        // A sink is attached: the charger input goes away, the firmware asks for VBUS.
        s.f.usb.online = true; s.f.port.sink = false; s.f.port.pd = false; s.f.port.pdos = 0; s.f.usb.adapterType = 0;
        s.m.otgRequest = true; at = s.mark(); s.run(8000);
        const int ma = s.find(OtgMa, 1250, at), on = s.find(OtgVbus, 1, at);
        assert(ma >= 0 && on > ma && s.m.otgVbus && !s.m.online);
        assert(s.count(Pdo, unsigned(on)) == 0 && s.count(Icl, unsigned(on)) == 0);   // no charging writes on our own bus
        at = s.mark(); s.run(20000); assert(s.mark() == at);
        // The sink leaves: off first, nothing else before it.
        s.m.otgRequest = false; s.f.usb.online = false; at = s.mark(); s.tick();
        assert(s.seq(at, {{true, OtgVbus, 0}}) && !s.m.otgVbus);
        // A refused boost is retried after the retry period, a refused current limit is not.
        Sim r; r.m.otgBoostMa = 900; r.tick(); r.f.usb.online = false; r.run(8000);
        r.m.otgRequest = true; r.results = {7, 0, 7}; at = r.mark(); r.tick();
        assert(r.seq(at, {{true, OtgMa, 900}, {true, OtgVbus, 1}}) && r.m.otgVbus);
        r.m.otgRequest = false; r.tick(); assert(r.count(OtgVbus) == 2 && r.m.otgVbus);   // off refused: still on
        r.run(8000); assert(r.count(OtgVbus) == 3 && !r.m.otgVbus);
        // A restarted firmware starts with the boost off: detection is enabled again.
        r.m.firmwareReset(); at = r.mark(); r.tick();
        assert(r.find(OtgAp, 1, at) >= 0 && r.find(OtgSwitch, 1, at) >= 0 && !r.m.otgVbus);
        // Without a positive board limit (otgBoostMa == 0) nothing of this is written.
        Sim n; n.m.otgRequest = true; n.run(20000);
        assert(n.count(OtgAp) == 0 && n.count(OtgVbus) == 0 && n.count(OtgMa) == 0);
    }
    { // Runtime input suspend hold (erhai-input-suspend): suspends buck input with Icl=0,
      // keeps suspension even if firmware reports offline or after wake, and releases on 0.
        Sim s; s.raise();
        size_t at = s.mark();
        s.f.inputSuspend = true; s.tick();
        assert(s.find(Icl, Supply::suspendUA, at) >= 0 && s.m.supply.suspended);
        // If firmware drops USB_ONLINE while suspended, suspension stays held (no releaseUA).
        at = s.mark();
        s.f.usb.online = false; s.tick();
        assert(s.m.supply.suspended && s.find(Icl, Supply::releaseUA, at) < 0);
        // After a system sleep (wake() forgets acks), Icl=0 is reasserted while held.
        s.m.wake(1000); at = s.mark(); s.tick();
        assert(s.find(Icl, Supply::suspendUA, at) >= 0 && s.m.supply.suspended);
        // Clearing inputSuspend restores normal charging/raising decisions via releaseUA.
        s.f.inputSuspend = false; s.f.usb.online = true;
        at = s.mark(); s.tick();
        assert(s.find(Icl, Supply::releaseUA, at) >= 0 && !s.m.supply.suspended);
        assert(s.find(Pdo, 9000, at) > s.find(Icl, Supply::releaseUA, at));
    }
    { // SUPERVOOC at the charge limit: the session goes on in bypass, pauses at limit + 1 % until limit - 1 % and for a
      // warm cell until it is below 40 C, and stops for a sleep without a backoff; PD and QC keep their 9 V.
        Sim s; s.brick(); s.f.limit = 80; s.f.battery.capacity = 7900; s.f.battery.mv = 4200;
        s.tick(1000);
        assert(s.m.pumpWant.session && s.m.pumpWant.kind == PumpWant::Svooc && !s.m.pumpWant.bypass);
        s.f.pump.responded = s.f.pump.delivering = s.f.pump.needsBuckOff = true; s.f.usb.ibusUA = 0; s.tick(1000);
        s.f.pump.buckReady = true; s.tick(1000);
        const uint32_t openSeq = s.m.supply.pump.openSeq;
        // At 80 % the open session goes over to the bypass, as a new want.
        const uint32_t prevSeq = s.m.pumpWant.sequence;
        s.f.battery.capacity = 8000; s.tick(1000);
        assert(s.m.held && !s.m.bypassActive && s.m.pumpWant.session && s.m.pumpWant.bypass &&
               s.m.pumpWant.sequence > prevSeq && s.m.supply.pump.openSeq == openSeq);
        // Active once the session answered that want.
        s.tick(1000);
        assert(s.m.bypassActive);
        // 81 % pauses it and releases the buck input; it stays paused at 80.5 and 80 % and goes on at 79 %.
        size_t at = s.mark();
        s.f.battery.capacity = 8100; s.tick(1000); s.tick(1000);
        assert(s.m.bypassCapped && !s.m.pumpWant.session && !s.m.bypassActive && !s.m.supply.suspended &&
               s.find(Icl, Supply::releaseUA, at) >= 0 && s.lastEnable() == 0);
        s.f.battery.capacity = 8050; s.tick(1000);
        assert(s.m.bypassCapped && !s.m.pumpWant.session);
        s.f.battery.capacity = 8000; s.tick(1000);
        assert(s.m.bypassCapped && !s.m.pumpWant.session);
        s.f.battery.capacity = 7900; s.tick(1000);
        assert(!s.m.bypassCapped && !s.m.bypassActive && s.m.pumpWant.session && s.m.pumpWant.bypass);
        s.f.pump.delivering = s.f.pump.needsBuckOff = true; s.f.usb.ibusUA = 0; s.tick(1000);
        s.f.pump.buckReady = true; s.tick(1000);
        assert(s.m.bypassActive);
        // A system sleep: the pump thread is parked and answers no further want. The session closes at once, with no
        // timeout and no backoff; the buck input is released and charging stays off.
        at = s.mark();
        const unsigned closeTimeoutsBefore = s.m.pumpCloseTimeouts;
        const uint32_t frozenSeen = s.f.pump.seen;
        s.stuck = true;
        s.f.pump.suspended = true; s.f.pump.end = PumpStatus::Idle;
        s.f.pump.delivering = s.f.pump.needsBuckOff = s.f.pump.buckReady = false;
        s.tick(1000); s.tick(1000);
        assert(s.f.pump.seen == frozenSeen &&
               !s.m.pumpWant.session && !s.m.supply.pump.open && !s.m.supply.pump.closing &&
               s.m.pumpCloseTimeouts == closeTimeoutsBefore &&
               !s.m.supply.pump.backoff && s.m.supply.pump.failures == 0 &&
               !s.m.supply.pump.missing && !s.m.supply.suspended &&
               s.find(Icl, Supply::releaseUA, at) >= 0 && s.lastEnable() == 0);
        s.run(10000); assert(!s.m.pumpWant.session);
        // The wake brings the bypass back.
        s.stuck = false; s.f.pump.suspended = false; s.m.wake(60000); s.tick(1000);
        assert(s.m.pumpWant.session && s.m.pumpWant.bypass && !s.m.supply.pump.backoff);
        // A stop that failed before the sleep is a failure like any other.
        s.f.pump.delivering = s.f.pump.needsBuckOff = true; s.f.usb.ibusUA = 0; s.tick(1000);
        s.f.pump.buckReady = true; s.tick(1000);
        s.stuck = true; s.f.pump.suspended = true; s.f.pump.end = PumpStatus::Failed;
        s.f.pump.delivering = s.f.pump.needsBuckOff = s.f.pump.buckReady = false;
        s.tick(1000); s.tick(1000);
        assert(s.m.supply.pump.failures > 0 && s.m.supply.pump.backoff);
        // A warm cell beyond its curve pauses the bypass until it is below 40 C.
        Sim tw; tw.brick(); tw.f.limit = 80; tw.f.battery.capacity = 8000; tw.f.battery.mv = 4200;
        tw.tick(1000);
        tw.f.pump.responded = tw.f.pump.delivering = tw.f.pump.needsBuckOff = true; tw.f.usb.ibusUA = 0; tw.tick(1000);
        tw.f.pump.buckReady = true; tw.tick(1000);
        assert(tw.m.bypassActive);
        tw.f.battery.temp = 445; tw.f.battery.mv = 4130; tw.tick(1000); tw.tick(1000);
        assert(tw.m.bypassWarm && !tw.m.pumpWant.session && tw.m.supply.reason == Supply::CellGate);
        tw.f.battery.temp = 435; tw.f.battery.mv = 4100; tw.run(3000, 1000);
        assert(tw.m.bypassWarm && !tw.m.pumpWant.session);
        tw.f.battery.temp = PumpRoute::cooledTemp; tw.run(3000, 1000);
        assert(tw.m.bypassWarm && !tw.m.pumpWant.session);
        tw.f.battery.temp = PumpRoute::cooledTemp - 1; tw.run(5000, 1000);
        assert(!tw.m.bypassWarm && tw.m.pumpWant.session && tw.m.pumpWant.bypass);
        // The same where the pump session ends itself at 44.5 C.
        Sim twp; twp.brick(); twp.f.limit = 80; twp.f.battery.capacity = 8000; twp.f.battery.mv = 4120;
        twp.tick(1000);
        twp.f.pump.responded = twp.f.pump.delivering = twp.f.pump.needsBuckOff = true; twp.f.usb.ibusUA = 0; twp.tick(1000);
        twp.f.pump.buckReady = true; twp.tick(1000);
        twp.f.battery.temp = 445; twp.f.pump.end = PumpStatus::Failed;
        twp.f.pump.delivering = twp.f.pump.needsBuckOff = twp.f.pump.buckReady = false;
        twp.tick(1000); twp.tick(1000);
        assert(twp.m.bypassWarm && !twp.m.pumpWant.session);
        twp.f.battery.temp = PumpRoute::cooledTemp; twp.run(35000, 1000);
        assert(twp.m.bypassWarm && !twp.m.pumpWant.session);
        twp.f.battery.temp = PumpRoute::cooledTemp - 1; twp.run(5000, 1000);
        assert(!twp.m.bypassWarm && twp.m.pumpWant.session && twp.m.pumpWant.bypass);
        // PPS ends at the charge limit. Stopped for a sleep, it is no failure, and no 9 V contract follows it.
        Sim p; p.pps(3000); p.f.limit = 80; p.f.battery.capacity = 8000; p.f.battery.mv = 4200;
        p.run(10000, 1000);
        assert(p.m.held && !p.m.pumpWant.session && !p.m.bypassActive);
        Sim ps; ps.pps(3000); ps.f.battery.capacity = 5000; ps.f.battery.mv = 4000;
        ps.run(10000, 1000);
        assert(ps.m.supply.pump.open && ps.m.supply.pump.kind == PumpWant::Pps);
        ps.stuck = true; ps.f.pump.suspended = true; ps.f.pump.end = PumpStatus::Idle;
        ps.f.pump.delivering = ps.f.pump.needsBuckOff = ps.f.pump.buckReady = false;
        ps.tick(1000); ps.tick(1000);
        assert(!ps.m.supply.pump.pps.fellBack && !ps.m.supply.pump.open && !ps.m.supply.pump.closing);
        ps.f.usb.vbusUV = 5000000; ps.run(10000, 1000);
        assert(!ps.m.supply.ppsDirty && ps.m.supply.path == Supply::Base);
        // A PD or QC contract at 9 V stays through a sleep.
        Sim fx; fx.run(2000, 1000); fx.f.usb.vbusUV = 9000000; fx.tick(1000);
        assert(fx.m.supply.path == Supply::Fixed9);
        fx.f.pump.suspended = true; fx.run(5000, 1000);
        assert(fx.m.supply.path == Supply::Fixed9);
        Sim qc; qc.dcp(); qc.f.usb.adapterType = 0x80; qc.f.usb.maxKnown = true; qc.f.usb.maxUA = 3500000;
        qc.tick(1000); qc.f.usb.vbusUV = 8900000; qc.tick(1000);
        assert(qc.m.supply.path == Supply::Qc9);
        qc.f.pump.suspended = true; qc.run(5000, 1000);
        assert(qc.m.supply.path == Supply::Qc9);
        // A session that ends in the bypass closes and releases the buck input as before it ...
        Sim ab; ab.brick(); ab.f.limit = 80; ab.f.battery.capacity = 7900; ab.f.battery.mv = 4200;
        ab.tick(1000);
        ab.f.pump.responded = ab.f.pump.delivering = ab.f.pump.needsBuckOff = true; ab.f.usb.ibusUA = 0; ab.tick(1000);
        ab.f.pump.buckReady = true; ab.tick(1000);
        const uint32_t abOpenSeq = ab.m.supply.pump.openSeq;
        ab.f.battery.capacity = 8000; ab.tick(1000); ab.tick(1000);
        assert(ab.m.pumpWant.bypass && ab.m.pumpWant.sequence > abOpenSeq && ab.f.pump.seen == ab.m.pumpWant.sequence);
        ab.f.pump.end = PumpStatus::Failed; ab.f.pump.faulted = false;
        ab.f.pump.delivering = ab.f.pump.needsBuckOff = ab.f.pump.buckReady = false;
        ab.tick(1000); ab.tick(1000); ab.tick(1000);
        assert(!ab.m.supply.pump.open && !ab.m.supply.pump.closing && !ab.m.supply.suspended && ab.m.supply.pump.failures > 0);
        // ... and one whose first answer comes in the bypass has answered its open.
        Sim ea; ea.brick(); ea.f.limit = 80; ea.f.battery.capacity = 7900; ea.f.battery.mv = 4200;
        ea.stuckOnOpen = true; ea.tick(1000);
        assert(ea.m.supply.pump.open && !ea.m.supply.pump.acked && !ea.m.pumpWant.bypass);
        const uint32_t eaOpenSeq = ea.m.supply.pump.openSeq;
        ea.f.battery.capacity = 8000; ea.tick(500);
        assert(ea.m.pumpWant.bypass && ea.m.pumpWant.sequence > eaOpenSeq);
        ea.stuck = ea.stuckOnOpen = false; ea.f.pump.end = PumpStatus::Running; ea.f.pump.responded = ea.f.pump.delivering = true;
        ea.f.pump.seen = ea.m.pumpWant.sequence;
        ea.run(5000, 1000);
        assert(ea.m.supply.pump.open && ea.m.supply.pump.acked && ea.m.pumpOpenTimeouts == 0);
    }
    {   // The port's notifications: enabled, and every one acknowledged, also one that comes while a request is out or its answer is lost.
        UsbcPan pan; uint8_t out[UsbcPan::kRequestBytes], note[32] = {}, answer[16] = {};
        for (uint8_t *m : {note, answer}) pbat_put32(m, USBC_PAN_OWNER);
        pbat_put32(note + 4, 2); pbat_put32(note + 8, 0xff01u << 16 | 0x16); pbat_put32(answer + 4, 1); pbat_put32(answer + 8, 0x15);
        assert(!pan.next(0, out));
        pan.enable = true;
        assert(pan.next(10, out) && out[12] == 0x10 && !pan.next(1009, out));
        assert(pan.next(1010, out) && out[12] == 0x10);
        assert(pan.receive(note, 32)); pan.acknowledge(0);
        assert(!pan.next(1020, out) && !pan.receive(answer, 16));
        assert(pan.next(1030, out) && out[12] == 0x11 && !out[16]);
        assert(pan.receive(note, 32)); pan.acknowledge(0);          // the first acknowledgement's answer is still out
        assert(!pan.receive(answer, 16) && pan.next(1040, out) && out[12] == 0x11);
        pan.unsent();                                               // the channel's queue was full
        assert(pan.next(1050, out) && out[12] == 0x11 && pan.next(2050, out) && out[12] == 0x11);
        assert(!pan.receive(answer, 16) && !pan.next(9000, out));
        assert(!pan.receive(note, 12) && !pan.receive(note, 11));
        note[0] ^= 1; assert(!pan.receive(note, 32));
    }
    puts("PASS: source paths, 9 V fallback and backoff, cell supervision, warm full, hold, refused and lost writes, readback, transport and removal, "
         "pump sessions, retries, protections, buck tail, source reset, guessed sources, close and open timeouts, stale reports, "
         "QC detection, rise and failure, PPS entry, requests, buck, 3 A and 5 A sources, revert and hand-over, retry slot, "
         "refusals, exhausted, close timeout, SUPERVOOC first, removal");
}
