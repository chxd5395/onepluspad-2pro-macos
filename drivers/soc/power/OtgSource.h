// SPDX-License-Identifier: BSD-2-Clause-Patent
// The port as a USB source. The charger firmware detects the sink and says when: notification 0x50 asks for VBUS and allows 180 ms to
// 4.75 V, 0x51 takes it back and allows 650 ms to 0.8 V; USB property 24 alone moves the boost. So each command is written out at
// once, whatever was written before, as the stock driver does (oplus_mms_wired.c, oplus_wired_otg_enable_handler_work). No I/O.
#pragma once
#include "BatteryBattmgr.h"
#include "ChargeLevers.h"

namespace erhaipower {
struct OtgSource {
    // In the order they go out. ApEnable and Switch let the firmware detect a sink, once per start of its service.
    enum Step : uint8_t { None = 0, Off = 1, Current = 2, On = 4, ApEnable = 8, Switch = 16 };
    struct Record {                   // one write, or with property 0 VBUS lost under the boost
        uint64_t at = 0;              // ms: the command, or the write that none asked for
        uint32_t command = 0, property = 0, value = 0;
        int32_t result = 0;
        uint32_t answerMs = 0, vbusMs = 0, vbusMv = 0;   // after `at`
        bool answered = false, settled = false;
    };
    static constexpr unsigned kRecords = 8;
    static constexpr uint32_t kOnMv = 4750, kOffMv = 800, kWindowMs = 650;   // the ADSP firmware's (stock image, 0x601a4d90)

    uint32_t boostMa = 0;             // board.toml [power].otg_boost_ma; 0: the port is no source
    uint8_t owed = ApEnable | Switch;
    Step inFlight = None;
    uint32_t command = 0;             // the last one
    uint64_t commandAt = 0, retryAt = 0;
    bool powered = false;             // VBUS as read is up on the firmware's request
    Record log[kRecords];
    unsigned logged = 0;
    bool changed = false;             // the log, since the owner last looked

    bool requested() const { return command == PBM_NOTIFY_OTG_ENABLE; }
    static uint32_t property(Step s) {
        return s == Current ? PbmPropOplusOtgCurrent : s == ApEnable ? PbmPropOplusOtgApEnable :
            s == Switch ? PbmPropOplusOtgSwitch : PbmPropOplusOtgVbus;
    }
    uint32_t value(Step s) const { return s == Current ? boostMa : s != Off; }

    // An Off still owed goes out before a new On.
    void notified(uint32_t what, uint64_t now) {
        if (what != PBM_NOTIFY_OTG_ENABLE && what != PBM_NOTIFY_OTG_DISABLE) return;
        command = what; commandAt = now; retryAt = 0;
        if (requested()) owed |= Current | On;
        else owed = uint8_t((owed & (ApEnable | Switch)) | Off);
    }
    // The next write. The boost waits for the charge pumps, which connect VBUS to the battery.
    Step due(bool pumpsOff, uint64_t now) const {
        if (!boostMa || inFlight || now < retryAt) return None;
        for (uint8_t s = Off; s <= Switch; s = uint8_t(s << 1))
            if ((owed & s) && (s != On || pumpsOff)) return Step(s);
        return None;
    }
    void sent(Step s, uint64_t now) {
        owed = uint8_t(owed & ~s);
        inFlight = s;
        Record &r = add();
        const bool asked = s == Off || s == Current || s == On;
        r.at = asked ? commandAt : now;
        r.command = !asked ? 0 : s == Off ? PBM_NOTIFY_OTG_DISABLE : PBM_NOTIFY_OTG_ENABLE;
        r.property = property(s); r.value = value(s);
    }
    // A refused or lost step goes out again unless a command came since; the current limit does not hold up the boost.
    void answered(int32_t result, uint64_t now) {
        Record &r = last();
        r.result = result; r.answerMs = uint32_t(now - r.at); r.answered = changed = true;
        if (result && inFlight != Current && wanted(inFlight)) {
            owed |= inFlight;
            retryAt = now + Levers::retryMs;
        }
        inFlight = None;
    }
    // Each reading of VBUS. True: it is still on its way, read it again at once.
    bool vbus(uint32_t mv, uint64_t now) {
        Record &r = last();
        bool again = false;
        if (r.property == PbmPropOplusOtgVbus && r.answered && !r.settled) {
            r.vbusMv = mv; r.vbusMs = uint32_t(now - r.at);
            again = r.vbusMs < kWindowMs && (r.value ? mv < kOnMv : mv >= kOffMv);
            r.settled = !again;
            changed = true;
        } else if (powered && mv < kOnMv && requested() && !inFlight && !(owed & (Off | On))) {
            Record &lost = add();
            lost.at = now; lost.vbusMv = mv;
        }
        powered = requested() && mv >= kOnMv;
        return again;
    }
    // The channel to the firmware is new. Its service restarted: the boost is off and detection disabled; else only the answer in
    // flight is lost.
    void reset(bool restarted) {
        if (restarted) { owed = ApEnable | Switch; command = 0; powered = false; }
        else if (inFlight && wanted(inFlight)) owed |= inFlight;
        inFlight = None;
        retryAt = 0;
    }

private:
    bool wanted(Step s) const { return s == Off ? !requested() : s == On || s == Current ? requested() : true; }
    Record &last() { return log[(logged + kRecords - 1) % kRecords]; }
    Record &add() {
        ++logged;
        changed = true;
        return last() = {};
    }
};
}
