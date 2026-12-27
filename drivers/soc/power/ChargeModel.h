// SPDX-License-Identifier: BSD-2-Clause-Patent
// Charging as one model: the charger firmware executes, the AP decides.
// Each decision takes one snapshot, computes the lever values it wants from
// the snapshot and a small explicit state (input path, cell supervisor,
// saved firmware values), compares them with the values the firmware has
// acknowledged and writes the first one that differs. The cell supervision
// follows qcom_battmgr_buck_tick/buck_apply/buck_pause/buck_release and the
// raised-input battery limit qcom_battmgr_pd_fcc of qcom_battmgr.c at
// yzddmr6/linux-sm8750@923afcd8b90b. The charge pump path follows the
// serial (SUPERVOOC) and PPS lines of qcom_battmgr_pd_update and the buck
// tail after them: the model opens and closes the pump session, suspends
// the buck input for it, writes the PPS entry, requests and revert of
// erhai_pps.c in the order the firmware needs, and runs the FFC stages when
// a session ends normally.
#pragma once
#include "ChargeCell.h"
#include "ChargeSupply.h"
#include "BatteryLimit.h"             // the board's: with charge pumps or without

namespace erhaipower {
struct ChargeSummary {
    Supply::Path path = Supply::Base;
    Supply::Reason reason = Supply::InUse;
    unsigned pdos = 0;
    decltype(Facts::port.pdo) pdo = {};
    uint16_t ppsMinMv = 0, ppsMaxMv = 0, ppsLimitMa = 0, ppsMv = 0, ppsMa = 0;
    uint64_t peakMw = 0, durationMs = 0;
};

struct ChargeModel {
    ChargeSummary charging, lastCharge;
    uint64_t chargeStarted = 0;
    uint32_t fixedMv = 9000, maxInputUA = 3000000, pumpSourceUA = 2000000, otgBoostMa = 0; // board values (otgBoostMa == 0: no OTG source)
    Cell cell;
    Supply supply;
    Levers levers;
    CellSample sample = {};           // the last good one
    bool online = false, portConnected = false, held = false, stallOff = false;
    // At the charge limit a SUPERVOOC session stays open and carries the tablet (PumpWant::bypass), except while the
    // level crept up to limit + 1 %, until limit - 1 %, or the cell got too warm, until it is below cooledTemp.
    bool bypassCapped = false, bypassWarm = false;
    bool bypassActive = false;        // it delivers (telemetry)
    bool releasing = false, releaseEnable = false;
    bool fccTouched = false, pendingOffline = false;
    Plan planned;                     // the last decision's plan
    uint32_t fccSaved = 0;
    uint64_t correctAt[2] = {};       // CHG_EN, FCC readback corrections
    uint64_t holdSince = 0;           // a pump source's VBUS reset, 0 none
    uint64_t voocOnlineKeepUntil = 0; // 3 s vooc_online_keep deadline across SUPERVOOC VBUS dips, 0 none
    bool detaching = false;           // the source went away: the attachment ends once the session closed
    bool attachmentEnded = false;     // the attachment counter moved during this offline period
    unsigned pumpCloseTimeouts = 0;   // withdrawn sessions taken as closed without a report (telemetry)
    unsigned ppsRevertRefusals = 0;   // PPS reverts with a refused step (telemetry)
    unsigned pumpOpenTimeouts = 0;    // opened sessions that never answered, counted failed (telemetry)
    // The pump's connector gate is measured once it stepped with the source
    // online: until then (3 s at most) a closed gate is no reason for 9 V.
    uint32_t gateSeq = 0;             // PumpWant::sequence when online rose or the attachment changed
    uint64_t gateAt = 0;
    bool pumpFirst = false;           // this decision keeps 5 V for the pump
    PumpWant pumpWant;                // for the pump session, after each decision
    Write last;                       // the last finished write
    int lastResult = 0;
    // The source's PPS capabilities as last read during this attachment: a
    // stale port snapshot or a failed grant read is no change of the source.
    uint32_t ppsApdo = 0;
    uint16_t ppsMinMv = 0, ppsMaxMv = 0, ppsLimitMa = 0, ppsGrantMa = 0;
    uint32_t ppsFccUA = 0;            // the PPS session's battery limit, last known
    // The PPS write sequence the levers run, taken once it ended.
    enum class PpsScript : uint8_t { None, Entry, Request, Revert } ppsScript = PpsScript::None;
    bool ppsRestart = false;          // the charger service restarted: an open PPS session lost its entry
    // The port as a USB source (qcom_battmgr_otg_init and qcom_battmgr_otg_worker at
    // erhai-v0.12.2): when otgBoostMa > 0, the firmware detects a sink after the AP
    // enabled source detection, then asks for VBUS with a notification; the AP switches
    // the boost with otgBoostMa (board.toml [power].otg_boost_ma).
    bool otgRequest = false;          // the firmware's last OTG notification: a sink wants VBUS
    bool otgReady = false;            // source detection enabled since the service came up
    bool otgVbus = false;             // the boost as last acknowledged
    bool otgMaTried = false;          // the current limit was written (a refusal is not retried, as in Linux)
    BatteryLimit limit;

    // Linux drivers/power/supply/qcom_battmgr.c (CHARGE_CTRL_END_THR_MIN..MAX,
    // CHARGE_CTRL_DELTA_SOC, qcom_battmgr_charge_limited): 55..100 % end threshold
    // with 5 % hysteresis; 0 or 100 means unlimited (charge to full).
    static constexpr unsigned kLimitMin = 55, kLimitMax = 100, kLimitDelta = 5;
    // Ours: 1 %, the step of a gauge that reports whole percent. An idle tablet takes less than SUPERVOOC's least 1 A.
    static constexpr unsigned kBypassDelta = 100;
    static bool validLimit(unsigned n) { return n == 0 || (n >= kLimitMin && n <= kLimitMax); }
    bool full() const { return online && cell.charged(sample.soc); }
    bool raised(const Facts &f) const { return online && supply.raisedPath() && supply.risen(f); }
    // The input is changing: a 9 V request taken while VBUS is not there
    // yet, a pump session open or closing, a retry waiting for 5 V, a PPS
    // revert or a source reset.
    bool rising(const Facts &f) const {
        const PumpRoute &r = supply.pump;
        return (online && supply.raisedPath() && levers.same(supply.contract().lever, supply.raisedMv(fixedMv)) &&
                !supply.risen(f)) ||
            holdSince != 0 || supply.ppsDirty ||
            (online && (r.open || r.closing || r.reserved || r.pps.reserved || pumpFirst));
    }
    // The connector's own plug detection decides, as in the stock driver (oplus_wired_get_hw_detect). The port cannot: a
    // USB-A brick's cable pulls CC up from VBUS, so it reads empty whenever the brick cuts VBUS. OTG ends a source too.
    bool unplugged(const Facts &f) const {
        return (f.usb.cidKnown && !f.usb.cid) || (otgBoostMa != 0 && otgRequest);
    }
    bool voocKeepActive(const Facts &f, uint64_t now) const {
        return voocOnlineKeepUntil != 0 && now < voocOnlineKeepUntil && !unplugged(f);
    }
    // A computer port needs no wake lock; a pump source that came back from
    // its reset as one, or a pump tail, does.
    bool computerPort(const Facts &f) const {
        return classify(f, fixedMv).computerPort && !supply.pump.evidence && !cell.ffc();
    }

    // The channel was rebuilt: the firmware kept its state, the replies were
    // lost. A write sequence goes on with the step whose answer was lost.
    void transportReset() { levers.forget(); }
    // The charger service restarted: its input votes are gone too, and a
    // write sequence in progress lost its earlier steps. What the pump path
    // learnt about this attachment stays, and so does a PPS revert owed.
    void firmwareReset() {
        const PumpRoute pump = supply.pump;
        const bool dirty = supply.ppsDirty;
        const uint16_t ppsMa = supply.ppsMa;
        levers.forget(); levers.script = {}; ppsScript = PpsScript::None;
        supply = {}; supply.pump = pump; fccTouched = false;
        supply.ppsDirty = dirty; supply.ppsMa = ppsMa;
        ppsRestart = pump.open && pump.kind == PumpWant::Pps;
        // A restarted firmware starts with the boost off and source detection disabled.
        otgRequest = otgReady = otgVbus = otgMaTried = false;
    }
    // After a system sleep the firmware may have changed anything.
    void wake(uint64_t slept) {
        levers.forget();
        // The policy clock excludes sleep, but a connected source spans it.
        if (online) charging.durationMs += slept;
    }

    void ack(int result, uint64_t now) {
        if (!levers.inFlight) return;
        const Write w = levers.pending;
        levers.inFlight = false;
        last = w; lastResult = result;
        if (!result) {
            levers.applied[w.lever] = {true, w.value};
            if (w.lever == Aicl) supply.aiclDone = true;
            // HVDCP detection leaves the QC voltage to the firmware.
            if (w.lever == QcDetect) levers.applied[Qc] = {};
            if (w.lever == PpsMa) supply.ppsMa = uint16_t(w.value);
            if (w.lever == OtgSwitch) otgReady = true;
            if (w.lever == OtgVbus) { otgVbus = w.value != 0; if (!otgVbus) otgMaTried = false; }
        } else {
            levers.applied[w.lever] = {};
            levers.retryAt[w.lever] = now + Levers::retryMs;
        }
        // Detection is asked once per 30 s, answered or not.
        if (w.lever == QcDetect) { supply.qcProbed = true; supply.qcProbedAt = now; }
        if (w.lever == OtgMa) otgMaTried = true;
        if (levers.scripted) {
            levers.script.answered(!result);
            if (!levers.script.active()) recordPpsPair();
        }
        // Offline, the input votes are restored once and then forgotten; the
        // pump path's votes only once released (a suspension that outlived
        // the removal would stop the next charge).
        if (pendingOffline && w.lever == Icl) supply.iclTouched = false;
        if (pendingOffline && w.lever == Icl && !result && w.value != Supply::suspendUA) {
            supply.suspended = false; supply.vote = Supply::NoVote;
        }
        if (pendingOffline && w.lever == Pdo) supply.pdoTouched = false;
        if (pendingOffline && w.lever == Qc) supply.qcTouched = false;
    }

    Write decide(const Facts &in, uint64_t now) {
        // A buck sample belongs to the decision that read it.
        if (levers.inFlight) { pumpWant.buckSampled = false; pumpWant.buckUA = 0; return {}; }
        // While the port sources VBUS the bus is ours, not a supply: charging
        // sees no input (Linux: buck_online = online && !otg_request).
        Facts f = in;
        if (otgBoostMa && otgRequest) f.usb.online = false;
        const Source s = classify(f, fixedMv);
        scriptEnded(now);
        noteSvoocEvidence(f);
        pumpResult(f, now);
        // A pump source resetting its output is no removal: only the pump
        // session closes, nothing is written.
        const bool hold = edges(f, s, now);
        if (detaching && f.usb.known && !supply.pump.open && !supply.pump.closing) {
            if (!keepTail()) endAttachment(f, now);
            else if (!holdSince) detaching = false;    // back, with its tail
        }
        ppsCaps(f, s);
        if (hold) { bypassActive = false; publish(now); return {}; }
        if (f.battery.known)
            held = validLimit(f.limit) && f.limit && f.limit < kLimitMax &&
                (f.battery.capacity >= f.limit * 100 || (held && f.battery.capacity >= (f.limit - kLimitDelta) * 100));
        if (!online || !held) {
            bypassCapped = bypassWarm = false;
        } else if (f.battery.known) {
            if (f.battery.capacity >= f.limit * 100 + kBypassDelta) bypassCapped = true;
            else if (f.battery.capacity <= f.limit * 100 - kBypassDelta) bypassCapped = false;
            if (f.battery.temp < PumpRoute::cooledTemp) bypassWarm = false;
            else if (f.battery.temp >= PumpRoute::warmTemp && !pumpCell(f)) bypassWarm = true;
        }
        // The pump path decides on the cell state before this sample, and
        // the cell supervisor stands aside while a pump session runs or
        // closes (pd_update, then buck_tick; serial_stop keeps serial_probe
        // until the session is stopped).
        PumpRoute &r = supply.pump;
        pumpFirst = false;
        if (online && f.usb.known) {
            observeInput(f, s);
            pumpRoute(f, s, now);
        }
        else if (!online && ppsRevert(f, now)) supply.leave();   // offline the revert needs no VBUS
        const bool session = online && (r.open || r.closing);
        if (online && !session) supervise(f, now);

        Plan p;
        if (session) {}
        else if (online && !f.battery.known) pausePlan(p);
        else if (online && cell.normalFvMv) cellPlan(cell, held || stallOff, p);
        else if (releasing) releasePlan(p);
        fccPlan(f, p);
        // Without the USB fields the input side keeps what it has.
        if (f.usb.known) {
            const bool allowed = raiseAllowed(f);
            if (r.tail && levers.same(ChgEn, 0)) r.tailOff = true;
            // The buck input is suspended when the session asks. A SUPERVOOC
            // session keeps it so until it is closed and, after a normal end,
            // the buck output is off: only qcom_battmgr_serial_stop releases
            // it. A PPS session asks from its open, before its first request
            // (stock oplus_chg_pps.c:2129-2133), until its pumps are off; its
            // revert releases it.
            const bool svooc = r.kind == PumpWant::Svooc;
            const bool buckOff = f.inputSuspend ||
                (online && (r.open || (r.closing && !svooc)) && f.pump.needsBuckOff) ||
                (supply.suspended && ((svooc && (r.open || r.closing)) ||
                                      (r.tail && !r.tailOff && r.tailKind == PumpWant::Svooc)));
            supply.update(f, s, allowed, maxInputUA, now,
                          r.reserved || r.pps.reserved || pumpFirst || f.pump.suspended);
            supply.settle(f, s, levers, fixedMv, now);
            // Suspended from the moment it is asked: a lost answer may have taken it.
            if (buckOff) supply.suspended = true;
            supply.plan(f, s, fixedMv, p, buckOff, pumpSourceUA);
            p.qcDetect = qcDetect(f, s, allowed, now);
            pumpReason(f, s);
            ppsReason(f, s);
            if (online && supply.reason != Supply::InUse && supply.reason != Supply::Offline)
                charging.reason = supply.reason;
        }
        if (releasing && levers.cellDone(p)) { cell = {}; releasing = false; }
        ppsWrites(f, p, now);
        publish(now);
        bypassActive = pumpWant.bypass && f.pump.delivering && f.pump.seen == pumpWant.sequence;
        // The pump session takes a buck sample once the firmware acknowledged
        // the suspension; this snapshot was read after that answer.
        pumpWant.buckSampled = pumpWant.session && f.pump.needsBuckOff && !f.pump.buckReady &&
            levers.same(Icl, Supply::suspendUA) && f.usb.known && f.usb.ibusKnown;
        pumpWant.buckUA = pumpWant.buckSampled ? f.usb.ibusUA : 0;

        Write w = otgWrite(true, now);
        bool fromLevers = false;
        if (!w.valid) { w = levers.next(p, now); fromLevers = w.valid; }
        if (!w.valid) w = otgWrite(false, now);
        if (w.valid) {
            levers.inFlight = true; levers.pending = w; levers.scripted = fromLevers && levers.script.active();
            pendingOffline = !online;
        }
        planned = p;
        return w;
    }

private:
    void recordPpsPair() {
        if (ppsScript != PpsScript::Entry && ppsScript != PpsScript::Request) return;
        const PumpRoute &r = supply.pump;
        const Script &sc = levers.script;
        if (!online || !r.open || r.kind != PumpWant::Pps || sc.refused) return;
        for (unsigned i = 0; i < sc.count; ++i) {
            const Write &w = sc.steps[i];
            if (w.lever == PpsMv) charging.ppsMv = uint16_t(w.value);
            if (w.lever == PpsMa) charging.ppsMa = uint16_t(w.value);
        }
    }

    // qcom_battmgr_otg_init and qcom_battmgr_otg_worker. First (before any
    // charging write): the boost off as soon as the sink is gone. Last: source
    // detection enabled once per service generation; the boost on only after
    // the charging side has nothing left to write and no pump session runs
    // (Linux stops PPS and PD first), its current limit before it.
    Write otgWrite(bool first, uint64_t now) const {
        if (!otgBoostMa || levers.script.active()) return {};
        auto ready = [&](Lever l) { return now >= levers.retryAt[l]; };
        if (first) return !otgRequest && otgVbus && ready(OtgVbus) ? Write{true, OtgVbus, 0} : Write{};
        if (!otgReady) {
            if (!levers.same(OtgAp, 1)) return ready(OtgAp) ? Write{true, OtgAp, 1} : Write{};
            return ready(OtgSwitch) ? Write{true, OtgSwitch, 1} : Write{};
        }
        if (!otgRequest || otgVbus || supply.pump.open || supply.pump.closing) return {};
        if (!otgMaTried) return Write{true, OtgMa, otgBoostMa};
        return ready(OtgVbus) ? Write{true, OtgVbus, 1} : Write{};
    }

    // What the pump session gets from this decision. Each change of the
    // session, its kind, the bypass, online or the attachment is a new want; a
    // report answers it once the session stepped with it (PumpStatus::seen). The
    // source's PPS capabilities go with every want; the entry and request
    // state only with an open PPS session.
    void publish(uint64_t now) {
        PumpRoute &r = supply.pump;
        const bool want = online && r.open;
        const PumpWant::Kind kind = want ? r.kind : pumpWant.kind;
        const bool bypass = want && kind == PumpWant::Svooc && held;
        if (want != pumpWant.session || online != pumpWant.online || kind != pumpWant.kind ||
            bypass != pumpWant.bypass) pumpWant.sequence++;
        if (want && (!pumpWant.session || kind != pumpWant.kind)) r.openSeq = pumpWant.sequence;
        if (online && !pumpWant.online) { gateSeq = pumpWant.sequence; gateAt = now; }
        pumpWant.session = want;
        pumpWant.online = online;
        pumpWant.kind = kind;
        pumpWant.ppsMinMv = ppsMinMv; pumpWant.ppsMaxMv = ppsMaxMv; pumpWant.ppsLimitMa = ppsLimitMa;
        const bool pps = want && kind == PumpWant::Pps;
        const Levers::Applied &mv = levers.applied[PpsMv], &ma = levers.applied[PpsMa];
        pumpWant.ppsEntered = pps && r.pps.entered;
        pumpWant.ppsMv = pumpWant.ppsEntered && mv.known ? uint16_t(mv.value) : 0;
        pumpWant.ppsMa = pumpWant.ppsEntered && ma.known ? uint16_t(ma.value) : 0;
        pumpWant.ppsRefused = pps && r.pps.refused;
        pumpWant.bypass = bypass;
        pumpWant.buckSampled = false;
        pumpWant.buckUA = 0;
    }
    // The readings belong to the path before this decision can withdraw it.
    void observeInput(const Facts &f, const Source &s) {
        if (s.listed) {
            charging.pdos = f.port.pdos;
            for (unsigned i = 0; i < f.port.pdos; ++i) charging.pdo[i] = f.port.pdo[i];
        }
        if (ppsApdo) {
            charging.ppsMinMv = ppsMinMv; charging.ppsMaxMv = ppsMaxMv; charging.ppsLimitMa = ppsLimitMa;
        }
        const bool pump = supply.path == Supply::Pump || supply.path == Supply::Pps;
        const bool delivering = f.pump.seen == pumpWant.sequence && f.pump.delivering;
        if ((pump ? delivering : raised(f)) && Supply::better(supply.path, charging.path))
            charging.path = supply.path;

        // Measured input, never the adapter rating. Round mV x mA or uV x uA to mW.
        uint64_t mw = 0;
        if (pump) {
            if (delivering && f.pumpInput.seen == f.pump.seen)
                mw = (uint64_t(f.pumpInput.mv) * f.pumpInput.ma + 500) / 1000;
        } else if (f.usb.ibusKnown && f.usb.ibusUA > 0 && int32_t(f.usb.vbusUV) > 0)
            mw = (uint64_t(f.usb.vbusUV) * f.usb.ibusUA + 500000000) / 1000000000;
        if (mw > charging.peakMw) charging.peakMw = mw;
    }
    // The model ends an attachment for the pump session: it detaches.
    void nextAttachment(uint64_t now) {
        pumpWant.attachment++;
        pumpWant.sequence++;
        // A new attachment starts the connector gate again.
        if (online) { gateSeq = pumpWant.sequence; gateAt = now; }
    }
    // erhai_pps_available's source limit: the APDO, its current capped at
    // 5 A and by the grant (USB property 36) once read.
    void ppsCaps(const Facts &f, const Source &s) {
        if (!online) { ppsApdo = 0; ppsMinMv = ppsMaxMv = ppsLimitMa = ppsGrantMa = 0; return; }
        if (f.usb.ppsMaxKnown && f.usb.ppsMaxMa) ppsGrantMa = uint16_t(f.usb.ppsMaxMa);
        if (!s.portKnown) return;
        ppsApdo = s.apdo; ppsMinMv = s.ppsMinMv; ppsMaxMv = s.ppsMaxMv;
        ppsLimitMa = s.apdo && ppsGrantMa && ppsGrantMa < s.ppsMa ? ppsGrantMa : s.apdo ? s.ppsMa : 0;
    }

    // The session's own outcome, taken once, and the end of a withdrawal.
    // Only a report made with this session open counts, or one made after
    // its withdrawal by a session that had seen it open: any other may still
    // show the previous session's kept result.
    void pumpResult(const Facts &f, uint64_t now) {
        PumpRoute &r = supply.pump;
        if (!online || !(r.open || r.closing)) return;
        const PumpStatus &st = f.pump;
        const bool svooc = r.kind == PumpWant::Svooc;
        // The bypass changes the want of an open session: its reports answer any want since the open.
        const bool inOpen = r.open && int32_t(st.seen - r.openSeq) >= 0 && int32_t(pumpWant.sequence - st.seen) >= 0;
        if (inOpen) r.acked = true;
        const bool mine = inOpen || (r.acked && st.seen == pumpWant.sequence);
        if (mine && (st.ready || st.ppsReady) && st.faulted) r.blocked = true;
        if (mine && !r.resulted && st.end != PumpStatus::Running && (r.open || st.end != PumpStatus::Idle)) {
            r.resulted = true;
            // Idle on an open session: it is not running and never said why.
            // A failure that the source's own reset caused is no failure of
            // the pump path; one the session had before is kept through it.
            // PPS has no backoff: the fixed contract takes over.
            const bool cleanSuspend = st.suspended && st.end != PumpStatus::Failed;
            if (st.end == PumpStatus::Tail) startTail(f, now);
            else if (!svooc && !cleanSuspend) r.pps.fellBack = true;
            else if (svooc && !st.sourceLost && !cleanSuspend) {
                r.fail(now);
                if (pumpWant.bypass && f.battery.known && f.battery.temp >= PumpRoute::warmTemp)
                    bypassWarm = true;
            }
            // The far end of the cable can move to another port within the hold: one that stays silent is not the brick.
            if (svooc && st.end == PumpStatus::Declined && !st.responded) r.evidence = false;
        }
        if (r.open) {
            if (inOpen && st.end != PumpStatus::Running) withdraw(now);
            // A session that never answered its open counts as failed; the
            // next path takes over at once.
            else if (!r.acked && now >= r.openedAt + PumpRoute::openMs) {
                pumpOpenTimeouts++;
                r.resulted = true;
                if (svooc) r.fail(now);
                else r.pps.fellBack = true;
                r.open = false;
                closed();
            }
            return;
        }
        if ((st.seen == pumpWant.sequence || (st.suspended && !st.needsBuckOff)) && st.end != PumpStatus::Running) closed();
        else if (now >= r.closingAt + PumpRoute::closeMs(r.kind)) { pumpCloseTimeouts++; closed(); }
    }
    // A normal pump end hands the cell to the buck tail (qcom_battmgr_tail_owned).
    void startTail(const Facts &f, uint64_t now) {
        PumpRoute &r = supply.pump;
        r.tailWarm = f.battery.temp >= PumpRoute::warmTemp;
        r.tail = r.tailServed = true;
        r.tailOff = false;
        r.tailKind = r.kind;
        if (cell.phase == Cell::Off) cell.start(now);
        cell.pumpDone(now);
    }
    // Withdrawn, the session keeps the pump path and the suspended buck
    // input until it reports closed (serial_stop: nothing is released
    // before the session stopped).
    void withdraw(uint64_t now) {
        PumpRoute &r = supply.pump;
        if (!r.open) return;
        r.open = false;
        r.closing = true;
        r.closingAt = now;
    }
    void closed() {
        PumpRoute &r = supply.pump;
        r.closing = false;
        // A SUPERVOOC session used its retry; a PPS session withdrawn for one keeps it.
        if (r.kind == PumpWant::Svooc) r.reserved = false;
        if (supply.path == Supply::Pump || supply.path == Supply::Pps) supply.leave();
        supply.aiclDone = false;
    }
    // qcom_battmgr_keep_serial_tail: the reset after a normal SUPERVOOC end
    // is no removal. One that outlasts the hold is, also with the plug in: a
    // source without power may come back as another one, hours later.
    bool keepTail() const { return supply.pump.tail && supply.pump.tailKind == PumpWant::Svooc; }
    void noteSvoocEvidence(const Facts &f) {
        if (!online) return;
        PumpRoute &r = supply.pump;
        const PumpStatus &st = f.pump;
        const bool fresh = st.seen == pumpWant.sequence || (r.open && st.seen == r.openSeq);
        // Only the PHY can confirm a SUPERVOOC source for this attachment.
        if (st.ready && fresh && (st.responded || (r.kind == PumpWant::Svooc && st.delivering)))
            r.evidence = r.answered = true;
    }
    // Linux's offline pass, here once the session is closed: what was learnt
    // about this attachment goes, so evidence never reaches the next source.
    // Kept until removal: a protection lock, failures with their backoff, and
    // SUPERVOOC evidence across a 3 s vooc_online_keep VBUS dip while the
    // plug stays in (c4a700495bb7).
    void endAttachment(const Facts &f, uint64_t now) {
        const PumpRoute old = supply.pump;
        PumpRoute &r = supply.pump;
        r = {};
        r.blocked = old.blocked;
        r.backoff = old.backoff; r.failures = old.failures; r.retryAt = old.retryAt;
        r.detected = old.detected; r.detectedAt = old.detectedAt;
        r.evidence = old.evidence && voocKeepActive(f, now);
        // ... and its retry, also from 9 V where only a reason brings the pump back.
        r.once = old.backoff;
        nextAttachment(now);
        attachmentEnded = holdSince != 0;
        detaching = false;
    }

    // The cell side lets the pump start or keep running (can_probe).
    bool pumpCellOk(const Facts &f) const {
        return cell.phase != Cell::Full && !cell.disable && !cell.timeLimited && !held && !f.stop && !f.inputSuspend;
    }
    // The cell has a row in the charge envelope.
    static bool pumpCell(const Facts &f) {
        return BatteryLimit::ppsCell(int(f.battery.capacity / 100), f.battery.temp, f.battery.mv);
    }
    // At the charge limit the 5 V buck alone gives less than the tablet takes, so a SUPERVOOC session goes on without
    // charging the cell (the stock PLC_CHG_MODE_CP, oplus_chg_plc.c).
    bool bypassCellOk(const Facts &f) const {
        return held && !bypassCapped && !bypassWarm && cell.phase != Cell::Full && !cell.disable && !cell.timeLimited &&
            !cell.overVoltage && !f.stop && !f.inputSuspend && f.battery.known && pumpCell(f);
    }
    // The driver and the cell supervisor permit a raised input.
    bool raiseAllowed(const Facts &f) const {
        return online && !f.stop && !f.inputSuspend && !cell.timeLimited && !cell.overVoltage &&
            cell.tempRegion != 0 && cell.tempRegion != 8;
    }
    // A PPS session may start: a qualified cell below the curve's CV, its
    // battery limits known (pps_deployable, pps_save_buck_fcc).
    bool ppsCellOk(const Facts &f) const {
        return f.battery.known && f.battery.qualified && f.battery.fccKnown && f.battery.fccMaxKnown && pumpCell(f);
    }
    // qcom_battmgr_charge_enable, which the PPS sequences write: off for a
    // user hold, a stop, the cell supervisor's own stop and a pump tail.
    bool chargeEnable(const Facts &f) const {
        return !cell.disable && !cell.timeLimited && !held && !f.stop && !supply.pump.tail;
    }
    // pps_buck_fcc: the buck carries part of the charge on the same cell row.
    uint32_t ppsFcc(const Facts &f) const {
        const uint32_t row = uint32_t(f.pump.ppsCellMa) * 2000;
        return row < f.battery.fccMaxUA ? row : f.battery.fccMaxUA;
    }

    // The serial and PPS lines of qcom_battmgr_pd_update: when to open the
    // pump session and of which kind, when to withdraw it, when to try
    // again. Runs online with the USB fields known.
    void pumpRoute(const Facts &f, const Source &s, uint64_t now) {
        PumpRoute &r = supply.pump;
        const PumpStatus &st = f.pump;
        const bool svooc = r.kind == PumpWant::Svooc;
        // A report from before the session saw the current want may still
        // describe the previous attachment.
        const bool fresh = st.seen == pumpWant.sequence;
        // One protection latch in the session ends both profiles.
        if (fresh && (st.ready || st.ppsReady) && st.faulted) r.blocked = true;
        // Another adapter type is another chance, unless it is a known pump
        // source that the firmware merely reclassified.
        if (f.usb.adapterType != r.detected) {
            if (!r.evidence) { r.failures = 0; r.backoff = false; }
            r.detected = f.usb.adapterType;
            r.detectedAt = now;
        }
        // A source that may be a charger gets one try per attachment, once
        // BC1.2 detection is over; no SVOOC answer, no second one.
        const bool guess = s.guess && !r.guessTried && now >= r.detectedAt + PumpRoute::guessMs;
        // Once APSD names BrickID, try immediately. Keep the open probe
        // eligible until it reports its result, even though it used its try.
        const bool canClaimDpdm = !r.brickIdTried || (r.open && svooc);
        const bool dedicated = r.evidence || s.dedicated || (canClaimDpdm && s.brickId) || guess;
        // Not measured is not hot: until a report saw the source online (3 s
        // at most) the connector gate says nothing.
        const bool reported = pumpWant.online && int32_t(st.seen - gateSeq) >= 0;
        const bool unmeasured = (st.ready || st.ppsReady) && !reported &&
            (!pumpWant.online || now < gateAt + PumpRoute::openMs);
        const bool canProbe = dedicated && (pumpCellOk(f) || bypassCellOk(f)) && !st.blocked && !st.suspended;
        if (fresh && st.delivering) {
            if (svooc) { r.svooc.deliveredNow(now); r.failures = 0; r.backoff = false; r.svooc.restore = false; }
            else { r.pps.slots.deliveredNow(now); r.pps.slots.restore = false; }
        }
        // A pump that was not ready (or a hot connector) at a charger earns one retry.
        if (dedicated && !st.suspended && ((st.blocked && !unmeasured) || !st.ready)) r.missing = true;
        if (!st.blocked && !st.suspended && st.ready && r.missing) { r.missing = false; r.once = true; }
        // From working raised power, retry the pump in its slots when there
        // is reason to (qcom_battmgr_retry_routes); PPS from a working fixed
        // contract, where a live APDO is the reason.
        const bool stable = (supply.raisedPath() && supply.risen(f)) || (fresh && st.delivering);
        if (stable && !r.stableSeen) { r.stableSeen = true; r.stableSince = now; }
        const bool ppsOk = ppsApdo && st.ppsReady && !st.blocked && !st.suspended && !r.blocked && !st.exhausted && !r.tail &&
            pumpCellOk(f) && raiseAllowed(f) && ppsCellOk(f);
        if (!canProbe || r.tail) r.reserved = false;
        else if (stable && !r.reserved && !r.closing && !(r.open && svooc) && st.ready && !r.blocked &&
                 (r.once || r.evidence || r.svooc.delivered) && r.svooc.take(now, r.stableSince)) {
            r.once = false;
            r.reserved = true;
            r.reserveUntil = now + PumpRoute::reserveMs;
        }
        if (!ppsOk || r.reserved) r.pps.reserved = false;
        else if (stable && !r.pps.reserved && !r.open && !r.closing && !supply.ppsDirty &&
                 r.pps.slots.take(now, r.stableSince)) {
            r.pps.reserved = true;
            r.pps.reserveUntil = now + PumpRoute::reserveMs;
        }
        // A retry tears down what runs below it: a raised contract at once,
        // a PPS session through its close and revert.
        const Supply::Path retry = r.reserved ? Supply::Pump : r.pps.reserved ? Supply::Pps : Supply::Base;
        if (Supply::better(retry, supply.path)) {
            if (r.open && !svooc) withdraw(now);
            else if (supply.raisedPath()) supply.leave();
        }
        // An open session that may no longer run is withdrawn; until it
        // reports closed it keeps the pump path (a charger service restart
        // may have reset it, and a PPS session then lost its entry).
        if (r.open && (svooc ? !st.ready || !canProbe || r.tail || r.blocked || (fresh && st.faulted)
                             : !st.ppsReady || !pumpCellOk(f) || st.blocked || st.suspended || r.tail || r.blocked ||
                               (fresh && st.faulted) || r.reserved || !ppsApdo || ppsRestart))
            withdraw(now);
        ppsRestart = false;
        if (r.open || r.closing) {
            if (r.open && svooc) r.once = r.svooc.restore = false;
            supply.path = svooc ? Supply::Pump : Supply::Pps;
            return;
        }
        // The pumps are off: the PPS revert. Once it is complete the next
        // path takes over in this decision (erhai_pps_update's caller reads
        // the fixed PDO in the same poll), before any session opens again.
        if (ppsRevert(f, now)) { supply.leave(); return; }
        if (supply.ppsDirty) { supply.path = Supply::Pps; return; }
        // A session starts only at 5 V with the raised contract fully undone,
        // the last suspension released, and once the cell side holds what it
        // last planned (one Linux pass completes buck_apply and serial_stop;
        // here each lever takes a decision). It is opened on a report that
        // answers the current want: after a new attachment the connector gate
        // starts closed.
        const bool quiet = !r.tail && fresh && !unmeasured && f.battery.known && levers.cellDone(planned) &&
            supply.path == Supply::Base && !supply.suspended &&
            !supply.pdoTouched && !supply.qcTouched && !supply.iclTouched &&
            f.usb.vbusUV >= PumpRoute::idleMinUV && f.usb.vbusUV <= PumpRoute::idleMaxUV;
        const bool idle = canProbe && quiet;
        const bool allowed = st.ready && !r.blocked && (r.reserved || !r.backoff || now >= r.retryAt);
        // PPS in its retry slot, or where SUPERVOOC will not run, at once at
        // 5 V; after a PPS session that failed, the fixed contract first
        // where it can take over (pps_cp_rearm_ms is 0: no other hold-off).
        const bool fixedFirst = r.pps.fellBack && s.fixedUA && now >= supply.backoffUntil && f.usb.iclUA &&
            raiseAllowed(f);
        const bool ppsMay = ppsOk && !r.reserved && (r.pps.reserved || (!(allowed && canProbe) && !fixedFirst));
        const bool ppsIdle = ppsMay && quiet;
        // Within the same 3 s, a pump that may start once the cell side holds
        // its plan keeps the source at 5 V: 9 V would only delay it.
        if (!ppsMay || ppsIdle || supply.path != Supply::Base) r.pps.waiting = false;
        else if (!r.pps.waiting) { r.pps.waiting = true; r.pps.waitSince = now; }
        pumpFirst = unmeasured || (allowed && !r.tail && canProbe && now < gateAt + PumpRoute::openMs &&
            supply.path == Supply::Base && !idle) || (r.pps.waiting && now < r.pps.waitSince + PumpRoute::openMs);
        if (r.reserved && !idle && now < r.reserveUntil) return;
        if (idle && allowed && !r.pps.reserved) { openSession(PumpWant::Svooc, s, now); return; }
        r.reserved = false;
        if (r.pps.reserved && !ppsIdle && now < r.pps.reserveUntil) return;
        if (ppsIdle) { openSession(PumpWant::Pps, s, now); return; }
        r.pps.reserved = false;
    }
    void openSession(PumpWant::Kind kind, const Source &s, uint64_t now) {
        PumpRoute &r = supply.pump;
        r.kind = kind;
        r.open = true;
        r.openedAt = now;
        r.acked = r.resulted = false;
        if (kind == PumpWant::Svooc) {
            r.once = r.svooc.restore = false;
            if (s.brickId) r.brickIdTried = true;
            if (!s.dedicated && !r.evidence) r.guessTried = true;
            supply.path = Supply::Pump;
            return;
        }
        r.pps.reserved = r.pps.waiting = r.pps.slots.restore = r.pps.fellBack = false;
        r.pps.started = r.pps.entered = r.pps.refused = false;
        supply.path = Supply::Pps;
    }

    // The PPS writes of an open session (erhai_pps.c NEGOTIATE, pps_pdo_set),
    // once it answered its open: the entry sequence, then each request the
    // session wants. Never a request outside the chosen APDO or above the
    // source's limit. The entry suspends the buck input before its first
    // request, as the stock start does (oplus_chg_pps.c:2129-2133): with the
    // buck drawing, the source would carry more than the requested current.
    void ppsWrites(const Facts &f, const Plan &p, uint64_t now) {
        PumpRoute &r = supply.pump;
        const PumpStatus &st = f.pump;
        if (!online || !r.open || r.kind != PumpWant::Pps || levers.script.active()) return;
        if (st.seen != r.openSeq || st.end != PumpStatus::Running || !st.ppsWantMv || !st.ppsWantMa) return;
        const uint16_t mv = st.ppsWantMv, ma = st.ppsWantMa;
        if (r.pps.started && !r.pps.entered) return;
        if (r.pps.entered && levers.same(PpsMv, mv) && levers.same(PpsMa, ma)) return;
        if (mv < ppsMinMv || mv > ppsMaxMv || ma > ppsLimitMa) { r.pps.refused = true; return; }
        Script &sc = levers.script;
        if (!r.pps.started) {
            // The session's targets and the battery limits to save first.
            if (!st.ppsTargetMa || !st.ppsCellMa || !f.battery.fccMaxKnown) return;
            if (!fccTouched) {
                if (!f.battery.fccKnown) return;
                fccSaved = f.battery.fccUA; fccTouched = true;
            }
            ppsFccUA = ppsFcc(f);
            sc = {};
            sc.add(PpsEn, 1); sc.add(Icl, Supply::suspendUA); sc.add(PpsMv, mv); sc.add(PpsMa, ma);
            sc.add(FastAllow, 1); sc.add(ChgEn, chargeEnable(f)); sc.add(Fcc, ppsFccUA);
            sc.add(CpInit, 1); sc.add(Mos, 1);
            ppsScript = PpsScript::Entry;
            r.pps.started = true;
            supply.ppsDirty = true; supply.ppsReverted = false; supply.ppsRevertAt = 0; supply.ppsRevertTries = 0;
            return;
        }
        if (r.pps.refused && mv == r.pps.refusedMv && ma == r.pps.refusedMa && now < r.pps.refusedAt + Levers::retryMs)
            return;
        if (p.icl.on && !levers.same(Icl, p.icl.value)) return;
        sc = {};
        sc.add(PpsMv, mv); sc.add(PpsMa, ma);
        ppsScript = PpsScript::Request;
    }
    // pps_revert, once the session is closed (its pumps are off) or offline:
    // the request lowered, 5 V, the bypass switch, the profile gate and the
    // PPS PHY off, the fixed 5 V PDO, the saved battery limit, the buck input
    // released. Every step goes out even after a refusal; a revert with a
    // refusal runs again after the lever retry, one that left VBUS above
    // 5.5 V after one PD poll. A firmware that keeps refusing a step (one
    // without a PD contract to act on, say) cannot hold every other path
    // off: after ppsRevertRuns runs the revert counts as done once VBUS is
    // back at 5 V or the source is gone. Returns true when it completed
    // just now.
    bool ppsRevert(const Facts &f, uint64_t now) {
        const PumpRoute &r = supply.pump;
        if (!supply.ppsDirty || (online && (r.open || r.closing)) || levers.script.active()) return false;
        if (supply.ppsReverted && (!online || (f.usb.known && f.usb.vbusUV <= Supply::ppsIdleUV))) {
            supply.ppsDirty = supply.ppsReverted = false;
            supply.ppsRevertTries = 0;
            // The revert released the buck input: nothing waits for it.
            if (levers.same(Icl, Supply::releaseUA)) { supply.suspended = false; supply.vote = Supply::NoVote; }
            return true;
        }
        if (now < supply.ppsRevertAt) return false;
        Script &sc = levers.script;
        sc = {};
        sc.haltOnRefusal = false;
        const uint32_t ma = supply.ppsMa && supply.ppsMa < Supply::ppsRevertMa ? supply.ppsMa : Supply::ppsRevertMa;
        sc.add(PpsMa, ma); sc.add(PpsMv, Supply::defaultMv); sc.add(Mos, 0); sc.add(FastAllow, 0);
        sc.add(ChgEn, chargeEnable(f)); sc.add(PpsEn, 0); sc.add(Pdo, Supply::defaultMv);
        if (fccTouched) sc.add(Fcc, fccSaved);
        sc.add(Icl, Supply::releaseUA);
        ppsScript = PpsScript::Revert;
        supply.ppsReverted = false;
        return false;
    }
    // A write sequence ended since the last decision: what it means.
    void scriptEnded(uint64_t now) {
        if (ppsScript == PpsScript::None || levers.script.active()) return;
        PumpRoute &r = supply.pump;
        const Script &sc = levers.script;
        const bool mine = online && r.open && r.kind == PumpWant::Pps;
        switch (ppsScript) {
        case PpsScript::Entry:
            if (!mine) break;
            if (!sc.refused) { r.pps.entered = true; break; }
            // A refused request is the session's to end (ppsRefused); any
            // other refusal ends it here. Either way the fixed contract next.
            r.pps.fellBack = true;
            if (sc.steps[sc.failed].lever == PpsMv || sc.steps[sc.failed].lever == PpsMa) {
                r.pps.refused = true;
                r.pps.refusedMv = uint16_t(sc.steps[2].value); r.pps.refusedMa = uint16_t(sc.steps[3].value);
                r.pps.refusedAt = now;
            } else {
                withdraw(now);
            }
            break;
        case PpsScript::Request:
            if (!mine) break;
            r.pps.refused = sc.refused;
            r.pps.refusedMv = uint16_t(sc.steps[0].value); r.pps.refusedMa = uint16_t(sc.steps[1].value);
            r.pps.refusedAt = now;
            break;
        case PpsScript::Revert:
            if (sc.refused) ppsRevertRefusals++;
            supply.ppsReverted = !sc.refused || ++supply.ppsRevertTries >= Supply::ppsRevertRuns;
            supply.ppsRevertAt = now + (supply.ppsReverted ? Supply::ppsRecheckMs : Levers::retryMs);
            break;
        case PpsScript::None:
            break;
        }
        ppsScript = PpsScript::None;
        levers.script = {};
    }

    // HVDCP detection (BATT_SET_QC 0) on a DCP the pump path does not use,
    // with nothing raised or owed, every 30 s until the firmware names HVDCP.
    bool qcDetect(const Facts &f, const Source &s, bool allowed, uint64_t now) const {
        const PumpRoute &r = supply.pump;
        return allowed && s.dcp && s.portKnown && !s.pd && !r.evidence && pumpCellOk(f) &&
            supply.path == Supply::Base && !r.open && !r.closing && !r.reserved && !pumpFirst && !supply.ppsDirty &&
            !supply.suspended && !supply.pdoTouched && !supply.qcTouched && !supply.iclTouched &&
            (!supply.qcProbed || now >= supply.qcProbedAt + Supply::qcProbeMs);
    }

    // Why the pump is not in use, where it could be.
    void pumpReason(const Facts &f, const Source &s) {
        const PumpRoute &r = supply.pump;
        if (!online || !f.pump.ready || !(s.dedicated || s.brickId || r.evidence)) return;
        Supply::Reason &why = supply.reason;
        if (supply.path == Supply::Pump) why = Supply::InUse;
        else if (r.tail) why = Supply::PumpDone;
        else if (r.blocked) why = Supply::PumpFaulted;
        else if (f.pump.blocked) why = Supply::PumpBlocked;
        else if (!pumpCellOk(f) && !bypassCellOk(f)) why = Supply::CellGate;
        else if (r.backoff && !r.evidence) why = Supply::PumpDeclined;
        else if (r.backoff || r.reserved) why = Supply::PumpBackoff;
    }
    // Why PPS is not in use on a PD source the pumps could take. The
    // SUPERVOOC reasons above stand: that path is the better one.
    void ppsReason(const Facts &f, const Source &s) {
        const PumpRoute &r = supply.pump;
        if (!online || !f.pump.ppsReady || !s.pd || !s.listed) return;
        Supply::Reason &why = supply.reason;
        if (supply.path == Supply::Pump || why == Supply::PumpDone || why == Supply::PumpFaulted ||
            why == Supply::PumpBlocked || why == Supply::CellGate || why == Supply::PumpBackoff) return;
        if (supply.path == Supply::Pps) why = Supply::InUse;
        else if (r.tail) why = Supply::PumpDone;
        else if (r.blocked) why = Supply::PumpFaulted;
        else if (f.pump.blocked) why = Supply::PumpBlocked;
        else if (!ppsApdo) why = Supply::NoApdo;
        else if (f.pump.exhausted) why = Supply::PpsExhausted;
        else if (!pumpCellOk(f) || !ppsCellOk(f)) why = Supply::CellGate;
        else why = Supply::PumpBackoff;
    }

    // The firmware turns charging back on by itself around an attachment:
    // every acknowledged value is unknown on either edge and on a new port
    // partner (qcom_battmgr.c:2305-2309, 2358). Returns true while a pump
    // source's reset holds the attachment; an open session is withdrawn
    // when it starts.
    bool edges(const Facts &f, const Source &s, uint64_t now) {
        if (f.port.known) {
            if (f.port.connected && !portConnected) levers.forget();
            portConnected = f.port.connected;
        }
        // CHG_EN and FCC are read every cycle. A charger the firmware turned
        // back on against a stop, or a battery limit it changed, is written
        // again. The other CHG_EN direction is left alone: a firmware that
        // stops by itself is either protecting the cell or stalled, and the
        // stall has its own cycle. At most one correction per cell period, so
        // a firmware that rounds or overrides cannot turn this into a loop.
        Levers::Applied &en = levers.applied[ChgEn], &fcc = levers.applied[Fcc];
        if (f.battery.enableKnown && en.known && !en.value && f.battery.enable && now >= correctAt[0]) {
            en = {}; correctAt[0] = now + Levers::retryMs;
        }
        if (f.battery.fccKnown && fcc.known && fcc.value != f.battery.fccUA && now >= correctAt[1]) {
            fcc = {}; correctAt[1] = now + Levers::retryMs;
        }
        const bool out = unplugged(f);
        if (out) voocOnlineKeepUntil = 0;
        if (!f.usb.known) return holdSince != 0;
        if (s.online == online) {
            // VBUS is back after a pump source's reset; the firmware saw a removal.
            if (holdSince) {
                holdSince = 0;
                voocOnlineKeepUntil = 0;
                levers.forget();
                supply.aiclDone = false;
                attachmentEnded = false;
            }
            return false;
        }
        // A SUPERVOOC adapter cuts VBUS to 0.2-0.6 V for 1.15-1.56 s during
        // handshake -> fast-charge, re-handshake or fast-charge -> buck tail
        // transitions (OnePlus Linux c4a700495bb7). Keep online for the 3 s
        // vooc_online_keep window unless the plug came out; while a
        // session is closing, hold only until its pumps turn off.
        const PumpRoute &r = supply.pump;
        const bool svoocHold = !out &&
            (r.evidence || ((r.open || r.closing) && r.kind == PumpWant::Svooc) ||
             (r.tail && r.tailKind == PumpWant::Svooc));
        if (online && !holdSince && (svoocHold || r.open || r.closing)) {
            holdSince = now;
            if (svoocHold) voocOnlineKeepUntil = now + PumpRoute::voocOnlineKeepMs;
            levers.forget();
            detaching = true;
            withdraw(now);
        }
        if (online && holdSince && (voocKeepActive(f, now) || r.closing)) return true;
        holdSince = 0;
        voocOnlineKeepUntil = 0;
        levers.forget();
        stallOff = false;
        online = s.online;
        detaching = false;
        if (online) {
            supply.plug(now);
            charging = {};
            chargeStarted = now;
            attachmentEnded = false;
            if (releasing) { cell = {}; releasing = false; }
            return false;
        }
        // Removal (qcom_battmgr_pd_update): withdraw the cell decisions
        // (buck_release) and restore the input votes.
        lastCharge = charging;
        lastCharge.durationMs += now - chargeStarted;
        if (!attachmentEnded) nextAttachment(now);
        attachmentEnded = true;
        supply.unplug(now);
        if (cell.phase == Cell::Off) return false;
        releasing = true;
        releaseEnable = cell.phase != Cell::Full && !cell.overVoltage &&
            cell.tempRegion > 0 && cell.tempRegion < 8 && !held;
        return false;
    }

    void supervise(const Facts &f, uint64_t now) {
        if (cell.phase == Cell::Off) cell.start(now);
        if (!f.battery.known) { cell.breakCounts(); return; }
        sample = {f.battery.mv, f.battery.ma, f.battery.temp, int(f.battery.capacity / 100),
                  f.battery.cycles, f.battery.qualified};
        if (now < cell.nextSample) return;
        stallOff = false;
        if (!held) {
            // A pump session at a warm cell ends at 4.13 V, short of full: the pumps come back once it has cooled
            // (WARM_FULL_VOTER). Not at the stock 43 C, as full current alone lifts the reading by 4 C.
            if (supply.pump.tail && supply.pump.tailWarm && cell.phase != Cell::FfcWait && cell.phase != Cell::Full &&
                sample.temp < PumpRoute::cooledTemp && sample.mv <= cell.rechargeMv)
                cell.recharge(now);
            cell.update(sample, now);
            cell.chargeTime(now);
        } else {
            // qcom_battmgr_buck_tick under a user hold: regions and limits only.
            cell.temperature(sample.temp);
            cell.normalLimits(sample);
            if (cell.phase != Cell::Normal && cell.phase != Cell::FfcFast) cell.disable = true;
            cell.nextSample = now + cellGateMs;
            // The charge time stops while held and starts over on resume,
            // as for a recharge from full.
            cell.chargeSince = now;
            cell.timeLimited = false;
        }
        // A recharge ends the tail and gives the pump its next chance: at
        // once where it delivered before, else one retry.
        if (cell.recharged) {
            PumpRoute &r = supply.pump;
            r.tail = false;
            RetrySlots &slots = r.tailKind == PumpWant::Pps ? r.pps.slots : r.svooc;
            if (r.tailServed) { slots.deliveredNow(now); slots.restore = true; }
            else r.once = true;
            r.backoff = false;
            r.failures = 0;
            r.pps.fellBack = false;
        }
        cell.recharged = false;
        // The firmware's own charge timers can end a charge the AP wants:
        // the enable is off until the next sample, then on again.
        if (cell.stalled(sample, !cell.disable && !cell.timeLimited && !held, now)) stallOff = true;
    }

    // BATT_VOLT_MAX is the float voltage of the cells in series (oplus_hal_adsp.c oplus_chg_8350_set_fv).
    static uint32_t floatMv(int cellMv) { return uint32_t(cellMv * kCell.series); }

    // qcom_battmgr_buck_apply.
    void cellPlan(const Cell &c, bool off, Plan &p) const {
        bool enable = !c.disable && !c.timeLimited && !off;
        if (c.tempRegion >= 7 && sample.mv > c.fvMv - cellWarmFvMarginMv && !levers.same(Fv, floatMv(c.fvMv)))
            enable = false;
        const Levers::Applied &fv = levers.applied[Fv];
        p.disableFirst = !enable || !levers.applied[ChgEn].known || !fv.known || fv.value < floatMv(c.fvMv);
        // oplus_comm_check_allow_set_fv keeps the power path above a warm cell.
        if (c.tempRegion < 7 || sample.mv <= c.fvMv - cellWarmFvMarginMv) p.fv = {true, floatMv(c.fvMv)};
        // HAL set_full_para_qbg: the newer enum has an extra region after 1;
        // the FFC stage field counts wait, fast and idle from 1.
        const int region = c.tempRegion >= 2 ? c.tempRegion + 1 : c.tempRegion;
        const int ffc = c.ffc() ? c.phase - Cell::FfcWait + 1 : 0;
        p.fullPara = {true, uint32_t(region << 3 | ffc << 1)};
        p.setFull = {true, c.phase == Cell::Full && c.tempRegion <= 6};
        p.enable = {true, enable};
    }

    // qcom_battmgr_buck_pause: no usable sample, so no charging, normal FV.
    void pausePlan(Plan &p) const {
        p.disableFirst = true;
        if (cell.normalFvMv && cell.tempRegion < 7) p.fv = {true, floatMv(cell.normalFvMv)};
        p.enable = {true, 0};
    }

    // qcom_battmgr_buck_release: the normal float voltage, the firmware's
    // charge current and the enable the next attachment should start from.
    void releasePlan(Plan &p) const {
        if (!cell.normalFvMv) { p.enable = {true, !held}; return; }
        Cell c = cell;
        c.phase = Cell::Normal; c.disable = true; c.fvMv = c.normalFvMv; c.fccMa = 0;
        cellPlan(c, true, p);
        p.disableFirst = !levers.applied[ChgEn].known || !levers.same(Fv, floatMv(c.normalFvMv));
        p.enable = {true, releaseEnable && levers.same(Fv, floatMv(c.normalFvMv))};
    }

    // Battery-side limit: during a PPS session the session's cell row
    // (pps_buck_fcc), else the board's BatteryLimit, else the firmware's own
    // value, read and saved before the first write and written back after.
    void fccPlan(const Facts &f, Plan &p) {
        const PumpRoute &r = supply.pump;
        uint32_t want = 0;
        if (online && r.kind == PumpWant::Pps && (r.open || r.closing) && r.pps.started) {
            if (f.pump.ppsCellMa && f.battery.fccMaxKnown) ppsFccUA = ppsFcc(f);
            want = ppsFccUA;
        } else if (online && f.battery.known) {
            want = limit.ua(*this, f);
        }
        if (want && !fccTouched) {
            if (!f.battery.fccKnown) return;
            fccSaved = BatteryLimit::firmwareUA(f); fccTouched = true;
        }
        if (want) { p.fcc = {true, want}; return; }
        if (!fccTouched) return;
        if (levers.same(Fcc, fccSaved)) { fccTouched = false; return; }
        p.fcc = {true, fccSaved};
    }
};
}
