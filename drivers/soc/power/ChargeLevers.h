// SPDX-License-Identifier: BSD-2-Clause-Patent
// The charger firmware settings the AP drives, and the only place that
// decides which one is written next. A write succeeds when the firmware
// answers it with result 0 (qcom_battmgr.c set_property at
// yzddmr6/linux-sm8750@923afcd8b90b); readback is telemetry only, except
// that a CHG_EN or FCC readback that disagrees makes the value unknown.
#pragma once
#include <stdint.h>

namespace erhaipower {
// New levers go after the published ones: the shell tags a write with its lever.
enum Lever : uint8_t {
    ChgEn, Fv, Fcc, FullPara, SetFull, Icl, Pdo, Aicl,
    PpsEn, PpsMv, PpsMa, FastAllow, CpInit, Mos, Qc, QcDetect,
    LeverCount
};

// Battery manager opcodes 0x31 (battery) and 0x33 (USB) and property numbers
// of the OPLUS charger firmware (oplus_hal_adsp.h).
struct LeverAddress { uint8_t opcode, property; };
constexpr LeverAddress leverAddress[LeverCount] = {
    {0x31, 24},  // BATT_CHG_EN, 0 or 1
    {0x31, 8},   // BATT_VOLT_MAX, float voltage, mV
    {0x31, 10},  // BATT_CHG_CTRL_LIM, battery charge current, uA
    {0x31, 48},  // BATT_FULL_PARA, gauge hint: temperature region and FFC stage
    {0x31, 64},  // BATT_SET_FULL, gauge hint: the AP's full decision, 0 or 1
    {0x33, 5},   // USB_INPUT_CURR_LIMIT, uA
    {0x31, 25},  // BATT_SET_PDO, fixed PDO voltage, mV
    {0x33, 67},  // USB_SET_RERUN_AICL, value 0
    {0x33, 49},  // USB_PPS_VOOCPHY_ENABLE, 0 or 1
    {0x33, 34},  // USB_SET_PPS_VOLT, mV
    {0x33, 35},  // USB_SET_PPS_CURR, mA
    {0x31, 46},  // BATT_AP_FASTCHG_ALLOW, 0 or 1
    {0x33, 40},  // USB_PPS_CP_MODE_INIT, 1
    {0x33, 39},  // USB_PPS_MOS_CTRL, the PPS bypass switch, 0 or 1
    {0x31, 26},  // BATT_SET_QC, QC voltage, mV
    {0x31, 26},  // BATT_SET_QC, value 0: the firmware detects HVDCP
};

struct Write { bool valid = false; Lever lever = ChgEn; uint32_t value = 0; };

struct Want { bool on = false; uint32_t value = 0; };

// What one decision wants. The cell group applies in the order of
// qcom_battmgr_buck_apply: the output off first when it must be, FV, FCC,
// the gauge hints, the final enable. The input group: ICL, PDO or QC, AICL,
// HVDCP detection.
struct Plan {
    bool disableFirst = false;
    Want fv, fcc, fullPara, setFull, enable;
    Want icl, pdo, qc;
    bool aicl = false, qcDetect = false;
};

// A write sequence whose order the firmware depends on: its steps go out in
// order, each once the one before was answered, whatever the cache holds and
// without the retry gate, and nothing else is written until it ends. An
// answered step is cached as any write is.
struct Script {
    static constexpr unsigned maxSteps = 9;
    Write steps[maxSteps];
    uint8_t count = 0, at = 0;
    bool haltOnRefusal = true;        // a refused step ends the script; otherwise the rest still goes out
    bool refused = false;             // a step was refused or its answer lost
    uint8_t failed = 0;               // the first such step

    bool active() const { return at < count; }
    void add(Lever l, uint32_t v) { if (count < maxSteps) steps[count++] = {true, l, v}; }
    void answered(bool ok) {
        if (!ok && !refused) { refused = true; failed = at; }
        at = !ok && haltOnRefusal ? count : at + 1;
    }
};

struct Levers {
    // A refused or lost write is tried again after one cell period; until
    // then the levers after it go first. (A refusal triggers a refresh at
    // once, so without this it would be a tight loop.)
    static constexpr uint64_t retryMs = 4000;

    struct Applied { bool known = false; uint32_t value = 0; } applied[LeverCount];
    uint64_t retryAt[LeverCount] = {};
    bool inFlight = false;
    Write pending;
    Script script;
    bool scripted = false;            // the write in flight is the script's

    bool same(Lever l, uint32_t v) const { return applied[l].known && applied[l].value == v; }
    void forget() { for (Applied &a : applied) a = {}; inFlight = false; }

    // The final enable only once FV and FCC hold what this plan wants.
    bool enable(const Plan &p) const {
        return p.enable.value && (!p.fv.on || same(Fv, p.fv.value)) && (!p.fcc.on || same(Fcc, p.fcc.value));
    }
    // The actuators hold the plan (the gauge hints are not waited for).
    bool cellDone(const Plan &p) const {
        return (!p.fv.on || same(Fv, p.fv.value)) && (!p.fcc.on || same(Fcc, p.fcc.value)) &&
            (!p.enable.on || same(ChgEn, enable(p)));
    }

    Write next(const Plan &p, uint64_t now) const {
        if (script.active()) return script.steps[script.at];
        auto ready = [&](Lever l) { return now >= retryAt[l]; };
        auto due = [&](Lever l, const Want &w) { return w.on && !same(l, w.value) && ready(l); };
        // Cell group. Nothing in it moves before the output is off when it must be.
        if (!p.disableFirst || same(ChgEn, 0)) {
            const struct { Lever lever; const Want &want; } order[] = {
                {Fv, p.fv}, {Fcc, p.fcc}, {FullPara, p.fullPara}, {SetFull, p.setFull},
            };
            for (const auto &o : order)
                if (due(o.lever, o.want)) return {true, o.lever, o.want.value};
            if (p.enable.on && !same(ChgEn, enable(p)) && ready(ChgEn)) return {true, ChgEn, enable(p)};
        } else if (ready(ChgEn)) {
            return {true, ChgEn, 0};
        }
        // Input group. A raised voltage only after its input limit is in place.
        if (due(Icl, p.icl)) return {true, Icl, p.icl.value};
        const auto raise = [&](const Want &w) { return w.value <= 5000 || !p.icl.on || same(Icl, p.icl.value); };
        if (due(Pdo, p.pdo) && raise(p.pdo)) return {true, Pdo, p.pdo.value};
        if (due(Qc, p.qc) && raise(p.qc)) return {true, Qc, p.qc.value};
        // Rerunning AICL and HVDCP detection are actions, not levels: they are never cached.
        if (p.aicl && ready(Aicl)) return {true, Aicl, 0};
        if (p.qcDetect && ready(QcDetect)) return {true, QcDetect, 0};
        return {};
    }
};
}
