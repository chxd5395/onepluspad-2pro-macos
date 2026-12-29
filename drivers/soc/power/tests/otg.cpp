// SPDX-License-Identifier: BSD-2-Clause-Patent
// The firmware's VBUS commands (OtgSource.h) against its answers.
#include "OtgSource.h"
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <initializer_list>
#include <vector>
using namespace erhaipower;

struct Port {
    OtgSource o;
    uint64_t now = 1000;
    bool pumpsOff = true;
    struct Sent { uint32_t property, value; };
    std::vector<Sent> log;

    Port() { o.boostMa = 1250; }
    void send() {
        const OtgSource::Step s = o.due(pumpsOff, now);
        if (!s) return;
        log.push_back({OtgSource::property(s), o.value(s)});
        o.sent(s, now);
    }
    // Every write owed goes out and is answered.
    void settle(int32_t result = 0) {
        for (send(); o.inFlight; send()) o.answered(result, now += 2);
    }
    bool is(std::initializer_list<Sent> want) {
        bool same = log.size() == want.size();
        size_t i = 0;
        for (const Sent &w : want) { same = same && log[i].property == w.property && log[i].value == w.value; ++i; }
        log.clear();
        return same;
    }
    const OtgSource::Record &last() const { return o.log[(o.logged - 1) % OtgSource::kRecords]; }
};
constexpr uint32_t kOn = PBM_NOTIFY_OTG_ENABLE, kOff = PBM_NOTIFY_OTG_DISABLE;

int main()
{
    Port p;
    p.settle();
    assert(p.is({{17, 1}, {18, 1}}));             // the firmware may detect a sink
    p.settle();
    assert(p.is({}));

    p.o.notified(kOn, p.now); p.settle();
    assert(p.is({{64, 1250}, {24, 1}}));
    p.o.notified(kOn, p.now); p.settle();         // each command is written out
    assert(p.is({{64, 1250}, {24, 1}}));
    p.o.notified(kOff, p.now); p.settle();
    assert(p.is({{24, 0}}));
    p.o.notified(kOff, p.now); p.o.notified(kOn, p.now); p.settle();   // both came before a write went out: on last
    assert(p.is({{24, 0}, {64, 1250}, {24, 1}}));
    p.o.notified(kOn, p.now); p.o.notified(kOff, p.now); p.settle();
    assert(p.is({{24, 0}}));
    p.o.notified(kOn, p.now); p.send(); p.o.notified(kOff, p.now); p.o.answered(0, p.now); p.settle();   // off during an on
    assert(p.is({{64, 1250}, {24, 0}}));
    p.o.notified(0x40, p.now); p.settle();
    assert(p.is({}));

    // The boost waits for the charge pumps, off does not.
    p.pumpsOff = false;
    p.o.notified(kOn, p.now); p.settle();
    assert(p.is({{64, 1250}}));
    p.pumpsOff = true; p.settle();
    assert(p.is({{24, 1}}));
    p.pumpsOff = false;
    p.o.notified(kOff, p.now); p.settle();
    assert(p.is({{24, 0}}));
    p.pumpsOff = true;

    // A refused limit does not hold the boost; a refused switch goes out again, unless a command came since.
    p.o.notified(kOn, p.now); p.settle(7);
    assert(p.is({{64, 1250}, {24, 1}}));
    p.now += Levers::retryMs; p.settle();
    assert(p.is({{24, 1}}));
    p.o.notified(kOff, p.now); p.settle(-60);
    assert(p.is({{24, 0}}));
    p.o.notified(kOn, p.now); p.settle();         // the off still owed first
    assert(p.is({{24, 0}, {64, 1250}, {24, 1}}));
    p.o.notified(kOff, p.now); p.send(); p.o.notified(kOn, p.now); p.o.answered(7, p.now); p.settle();
    assert(p.is({{24, 0}, {64, 1250}, {24, 1}}));

    // VBUS is what is read: up, and lost under the boost.
    p.o.notified(kOn, p.now); p.settle();
    const uint64_t at = p.last().at;
    p.now += 20; assert(p.o.vbus(3900, p.now) && !p.o.powered);
    p.now += 20; assert(!p.o.vbus(5100, p.now) && p.o.powered);
    assert(p.last().vbusMv == 5100 && p.last().vbusMs == p.now - at && p.last().command == kOn);
    p.now += 6000; assert(!p.o.vbus(2400, p.now) && !p.o.powered && p.o.requested());
    assert(!p.last().property && p.last().vbusMv == 2400 && p.last().at == p.now);
    p.now += 5000; const unsigned logged = p.o.logged;
    assert(!p.o.vbus(2300, p.now) && p.o.logged == logged);
    p.o.notified(kOff, p.now); p.settle();
    assert(p.o.vbus(2300, p.now) && !p.o.vbus(300, p.now + 1) && p.last().vbusMv == 300);
    p.o.notified(kOn, p.now); p.settle();         // never up: read no longer than the firmware waits
    p.now += OtgSource::kWindowMs; assert(!p.o.vbus(600, p.now) && !p.o.powered);
    p.log.clear();

    // A lost answer is asked for again; a restarted service starts with the boost off and detection disabled.
    p.o.notified(kOff, p.now); p.send(); p.o.reset(false); p.settle();
    assert(p.is({{24, 0}, {24, 0}}));
    p.o.notified(kOn, p.now); p.send(); p.o.reset(true); p.settle();
    assert(p.is({{64, 1250}, {17, 1}, {18, 1}}) && !p.o.requested());

    Port none; none.o.boostMa = 0;                // a board whose port is no source
    none.settle(); none.o.notified(kOn, none.now); none.settle();
    assert(none.is({}));
    puts("otg: commands written out at once and in order, pumps, refusals, VBUS as read, resets");
}
