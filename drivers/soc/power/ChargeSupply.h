// SPDX-License-Identifier: BSD-2-Clause-Patent
// The input side: which source path to use and what it wants from the
// input-current limit, the fixed PDO or QC voltage and AICL. The paths and
// their order by power are in one table (Supply::byPower); a path that fails
// drops to the next one. The values follow the fixed-PDO, QC, PPS and serial
// (SUPERVOOC) paths of qcom_battmgr.c (pd_update, pd_stop, serial_buck,
// serial_icl, retry_routes) and erhai_pps.c (pps_revert) at
// yzddmr6/linux-sm8750@923afcd8b90b.
#pragma once
#include "ChargeFacts.h"
#include "ChargeLevers.h"

namespace erhaipower {
// qcom_battmgr_retry_slot: a route's retries from stable raised power, in
// slots after the input became stable (30, 120, 480 s); without a quota for
// a route that delivered during this attachment.
struct RetrySlots {
    static constexpr uint64_t firstMs = 30000;
    bool delivered = false;
    bool restore = false;             // a recharge brings this route back: its next slot is now
    unsigned attempts = 0, recovery = 0;
    uint64_t next = 0;

    void deliveredNow(uint64_t now) { delivered = true; recovery = 0; next = now + firstMs; }
    bool take(uint64_t now, uint64_t stableSince) {
        static const uint64_t slots[] = {30000, 120000, 480000};
        if (delivered) {
            if (!restore && now < next) return false;
            next = now + slots[recovery];
            if (recovery + 1 < 3) recovery++;
            return true;
        }
        if (attempts >= 3) return false;
        const uint64_t due = attempts ? next : stableSince + slots[0];
        if (now < due) return false;
        const unsigned at = attempts++;
        if (attempts < 3) next = now + slots[at + 1] - slots[at];
        return true;
    }
};

// The charge pump path's state for one attachment. A session is SUPERVOOC
// or PPS (two profiles of the same session); open, closing and the result
// belong to the one session there is at a time.
struct PumpRoute {
    static constexpr uint64_t retryMs = 30000;        // first retry after a failed session, doubled up to 480 s
    static constexpr unsigned retryMaxShift = 4;
    static constexpr uint64_t reserveMs = 15000;      // a retry from raised power waits this long for 5 V
    static constexpr uint32_t idleMinUV = 4000000, idleMaxUV = 5500000;
    // OnePlus Linux c4a700495bb7 (qcom_battmgr.c SERIAL_RESET_MS / vooc_online_keep):
    // a SUPERVOOC VBUS dip (0.2-0.6 V for 1.15-1.56 s) is not a removal within 3 s.
    static constexpr uint64_t voocOnlineKeepMs = 3000;
    static constexpr uint64_t resetMs = voocOnlineKeepMs;
    // A withdrawn session that has not reported closed within this is taken
    // as closed: the pumps' own watchdog has stopped them by then (1 s for
    // SUPERVOOC; 5 s for PPS, whose stop fence ends after 5001 ms).
    static constexpr uint64_t closeMs(PumpWant::Kind kind) { return kind == PumpWant::Pps ? 7000 : 3000; }
    // An opened session that has not answered within this counts as failed.
    static constexpr uint64_t openMs = 3000;
    // The firmware reports an unknown type until BC1.2 detection on D+/D- is
    // over: its data contact timeout is 900 ms at most, then primary and
    // secondary detection. 2 s leaves margin, so the pump never takes D+/D-
    // from a port still being detected.
    static constexpr uint64_t guessMs = 2000;

    PumpWant::Kind kind = PumpWant::Svooc;   // of the session open or closing, else of the last one
    bool open = false;                // a session is open
    bool closing = false;             // withdrawn, not reported closed yet: the pump still owns the input
    uint64_t openedAt = 0, closingAt = 0;
    uint32_t openSeq = 0;             // PumpWant::sequence of this session's open
    bool acked = false;               // a report made with this session open was seen
    bool resulted = false;            // this session's result was taken
    bool evidence = false;            // the source answered SVOOC, in this attachment or before its own reset
    bool answered = false;            // ... in this attachment
    bool blocked = false;             // a protection ended the pump path, both profiles, until removal
    bool backoff = false;
    unsigned failures = 0;
    uint64_t retryAt = 0;
    // SUPERVOOC retries from working raised power when there is reason to.
    bool missing = false, once = false;
    RetrySlots svooc;
    bool stableSeen = false;
    uint64_t stableSince = 0;
    bool reserved = false;            // a retry tears the raised contract or a PPS session down
    uint64_t reserveUntil = 0;
    // The buck tail after a normal end, until a recharge or a removal.
    bool tail = false, tailServed = false;
    bool tailWarm = false;            // the cell was warm at the end, by the session's own hysteresis (44, back at 43 C)
    static constexpr int warmTemp = 430, cooledTemp = 400;
    bool tailOff = false;             // the buck output off was acknowledged after it
    PumpWant::Kind tailKind = PumpWant::Svooc;
    uint32_t detected = ~0u;          // the adapter type a failure count belongs to
    uint64_t detectedAt = 0;
    bool guessTried = false;          // the one try at a guessed source was made
    bool brickIdTried = false;        // a BrickID probe owns one try until there is a PHY answer
    // PPS (erhai_pps.c). No hold-off at 5 V: a session that fails hands the
    // input to the fixed contract, and PPS comes back from it in its retry
    // slots; without a fixed contract it is tried again at once.
    struct {
        RetrySlots slots;
        bool reserved = false;        // a retry tears the fixed contract down
        uint64_t reserveUntil = 0;
        bool fellBack = false;        // the last session ended without a normal end: the fixed contract goes first
        bool waiting = false;         // may open once the cell side holds its plan (the source stays at 5 V meanwhile)
        uint64_t waitSince = 0;
        bool started = false;         // the open session's entry sequence went out
        bool entered = false;         // ... and was acknowledged in full
        bool refused = false;         // the session's last request was refused
        uint16_t refusedMv = 0, refusedMa = 0;
        uint64_t refusedAt = 0;
    } pps;

    void fail(uint64_t now) {
        const unsigned shift = failures < retryMaxShift ? failures : retryMaxShift;
        backoff = true;
        failures = shift + 1;
        retryAt = now + (retryMs << shift);
    }
};

struct Supply {
    // Telemetry values. They are published: a new path is appended.
    enum Path : uint8_t { Base, Fixed9, Pump, Pps, Qc9 };
    // The paths from the highest power down.
    static constexpr Path byPower[] = {Pump, Pps, Fixed9, Qc9, Base};
    static unsigned rank(Path p) {
        unsigned i = 0;
        while (byPower[i] != p && byPower[i] != Base) ++i;
        return unsigned(sizeof byPower / sizeof byPower[0]) - i;
    }
    static bool better(Path a, Path b) { return rank(a) > rank(b); }
    // Why the best path is not in use, for telemetry.
    enum Reason : uint8_t { InUse, Offline, NotPd, NoSourceList, NoFixedObject, BackingOff, CellGate, NoInputLimit,
                            PumpDeclined, PumpBackoff, PumpBlocked, PumpFaulted, PumpDone, NoApdo, PpsExhausted };
    static constexpr uint32_t standbyUA = 500000;     // USB PD pSnkStdby, 2.5 W at 5 V
    static constexpr uint32_t maxUV = 11000000;
    static constexpr uint32_t defaultMv = 5000;
    static constexpr uint64_t backoffMaxMs = 480000;
    // The raised contracts. A fixed PDO counts as risen at 7.5 V and gets
    // oplus_wired_pd_config_work's 15 s; QC at 8.0 V within 350 ms
    // (oplus_chg_8350_set_qc_config: write 9 V, sleep 350 ms, check).
    struct Contract { Lever lever; uint32_t risenUV; uint64_t riseMs; };
    static constexpr Contract fixed9 = {Pdo, 7500000, 15000}, qc9 = {Qc, 8000000, 350};
    static constexpr uint64_t configMs = 15000;       // the first backoff after a failed contract, doubled up to 480 s
    // USB PD: a source has VBUS back this long after a hard reset at most, Linux include/linux/usb/pd.h PD_T_SAFE_0V +
    // PD_T_SRC_RECOVER_MAX + PD_T_SRC_TURN_ON.
    static constexpr uint64_t sourceResetMs = 650 + 1000 + 275;
    static constexpr uint32_t qcMv = 9000;
    // QC's input limit is USB_CURR_MAX, the PMIC's maximum for the detected
    // source; while it is unknown, the 2 A of the vendor's QC input table.
    static constexpr uint32_t qcDefaultUA = 2000000;
    static constexpr uint64_t qcProbeMs = 30000;      // HVDCP detection is asked again after this (CHARGE_CTRL_POLL_MS)
    // The firmware maps a suspended buck input to ICL 0 and its release to
    // all ones; after a 0 an ordinary limit is ignored until the release.
    static constexpr uint32_t suspendUA = 0, releaseUA = 0xffffffffu;
    // PPS: the revert first lowers the requested current to this.
    static constexpr uint32_t ppsRevertMa = 2000;
    // pps_revert is complete with VBUS back at 5 V; a revert that left it
    // higher is run again after one PD poll (PD_POLL_MS).
    static constexpr uint32_t ppsIdleUV = 5500000;
    static constexpr uint64_t ppsRecheckMs = 1000;
    static constexpr unsigned ppsRevertRuns = 3;    // refused reverts before VBUS and presence decide alone

    Path path = Base;
    Reason reason = Offline;
    uint32_t lockedUA = 0;            // the raised contract's input current taken at entry, board-capped
    uint32_t iclSaved = 0;            // the input limit found before the first write
    bool iclTouched = false, pdoTouched = false, qcTouched = false, aiclDone = false;
    uint64_t takenAt = 0;             // when the raised request was known applied, 0 not yet
    bool rose = false;                // ... and its voltage was there
    uint64_t lostAt = 0;              // when the source went
    uint64_t backoffUntil = 0, backoffMs = 0;
    bool capsKnown = false;
    uint32_t caps = 0, adapter = ~0u;
    bool qcProbed = false;            // HVDCP detection was asked during this attachment
    uint64_t qcProbedAt = 0;
    // Input votes at 5 V. They outlive a removal like the other ICL votes
    // and are released once while offline.
    bool suspended = false;           // the buck input may be suspended (ICL 0)
    enum Vote : uint8_t { NoVote, PumpVote, PortVote } vote = NoVote; // for a known pump source, for a computer port
    // The PPS revert (pps_revert) is owed from the first entry write until
    // it ran in full with VBUS back at 5 V, or offline. It outlives the
    // attachment and a charger service restart.
    bool ppsDirty = false;
    bool ppsReverted = false;         // the last revert ran in full, or ran ppsRevertRuns times
    unsigned ppsRevertTries = 0;
    uint64_t ppsRevertAt = 0;         // the next revert may start then
    uint16_t ppsMa = 0;               // the PPS current the firmware acknowledged last
    PumpRoute pump;

    bool raisedPath() const { return path == Fixed9 || path == Qc9; }
    const Contract &contract() const { return path == Qc9 ? qc9 : fixed9; }
    uint32_t raisedMv(uint32_t fixedMv) const { return path == Qc9 ? qcMv : fixedMv; }
    bool risen(const Facts &f) const { return f.usb.vbusUV >= contract().risenUV && f.usb.vbusUV < maxUV; }
    uint32_t standby() const { return lockedUA && lockedUA < standbyUA ? lockedUA : standbyUA; }
    // A QC source: HVDCP after detection, not PD, not a SUPERVOOC adapter
    // (whose firmware answers HVDCP too but takes no QC voltage request).
    bool qcSource(const Source &s) const { return s.hvdcp && s.portKnown && !s.pd && !pump.evidence; }

    void leave() { path = Base; takenAt = 0; rose = aiclDone = false; }
    void fail(uint64_t now) {
        leave();
        backoffMs = backoffMs ? (backoffMs * 2 < backoffMaxMs ? backoffMs * 2 : backoffMaxMs) : configMs;
        backoffUntil = now + backoffMs;
    }
    // Removal ends the attachment. The ICL vote is restored once more while
    // offline before it is forgotten: the firmware keeps it across a removal.
    // A source that goes before the raised voltage came may have reset itself on the request: a failed contract.
    void unplug(uint64_t now) {
        if (raisedPath() && !rose) fail(now);
        leave();
        lostAt = now;
        lockedUA = 0;
        capsKnown = false; adapter = ~0u;
        qcProbed = false;
        pump = {};
    }

    // A source back within the time of its own reset is the same one: its backoff goes on.
    void plug(uint64_t now) {
        if (now - lostAt > sourceResetMs) backoffMs = backoffUntil = 0;
    }

    // allowed: the cell supervisor and the driver permit a raised input;
    // hold: the pump path keeps the input at 5 V for now.
    void update(const Facts &f, const Source &s, bool allowed, uint32_t boardMaxUA, uint64_t now, bool hold = false) {
        if (s.listed) {
            uint32_t sig = 2166136261u;
            for (unsigned i = 0; i < f.port.pdos; ++i) sig = (sig ^ f.port.pdo[i]) * 16777619u;
            if (capsKnown && sig != caps) backoffMs = backoffUntil = 0;
            caps = sig; capsKnown = true;
        }
        if (f.usb.adapterType != adapter) { adapter = f.usb.adapterType; aiclDone = false; }
        if (path == Pump || path == Pps) { reason = InUse; return; }
        if (raisedPath()) {
            // A stale or incomplete port snapshot is not evidence against PD;
            // only a fresh one that says so, or a list without this object, is.
            const bool gone = path == Fixed9 ? s.portKnown && (!s.pd || (s.listed && !s.fixedUA)) :
                !s.hvdcp || (s.portKnown && s.pd) || pump.evidence;
            if (!allowed || gone) leave();
            else if (f.usb.vbusUV >= maxUV || (takenAt && !risen(f) && now >= takenAt + contract().riseMs)) fail(now);
            else if (risen(f)) { rose = true; backoffMs = backoffUntil = 0; }
        } else if (allowed && !hold && !suspended && now >= backoffUntil && f.usb.iclUA && (s.fixedUA || qcSource(s))) {
            if (s.fixedUA) {
                path = Fixed9;
                lockedUA = s.fixedUA < boardMaxUA ? s.fixedUA : boardMaxUA;
                pdoTouched = true;
            } else {
                path = Qc9;
                const uint32_t ua = f.usb.maxKnown && f.usb.maxUA ? f.usb.maxUA : qcDefaultUA;
                lockedUA = ua < boardMaxUA ? ua : boardMaxUA;
                qcTouched = true;
                aiclDone = false;             // AICL runs once VBUS is at 9 V
            }
            takenAt = 0;
            // The 5 V pump-source vote is released, not restored, on the way back.
            if (!iclTouched) { iclSaved = vote ? releaseUA : f.usb.iclUA; iclTouched = true; }
            vote = NoVote;
        }
        reason = !s.online ? Offline : raisedPath() ? InUse : !allowed ? CellGate :
            !s.portKnown ? NoSourceList : !s.pd && !qcSource(s) ? NotPd : s.pd && !s.fixedUA ? NoFixedObject :
            now < backoffUntil ? BackingOff : NoInputLimit;
    }

    // A known pump source at 5 V gets the board's 10 W vote and an AICL
    // rerun: back from the pump it may be classified as a computer port. After
    // its own reset not before it answered again: it may be one.
    bool serialVote(const Facts &f) const {
        return path == Base && !iclTouched && !suspended && pump.answered &&
            f.usb.vbusUV >= PumpRoute::idleMinUV && f.usb.vbusUV <= PumpRoute::idleMaxUV;
    }
    // On a computer port (SDP) the firmware takes 500 mA, less than the
    // tablet draws in use. The port gives what it offers over USB-C, or else
    // the 900 mA the firmware names as its maximum.
    static uint32_t portUA(const Facts &f) {
        return f.usb.offerUA ? f.usb.offerUA : f.usb.maxKnown ? f.usb.maxUA : 0;
    }
    bool portVote(const Facts &f) const {
        return path == Base && !iclTouched && !suspended && !pump.evidence && f.usb.adapterType == 1 &&
            portUA(f) > standbyUA;
    }
    bool voteEnded(const Facts &f) const {
        return vote == PortVote ? pump.evidence || f.usb.adapterType != 1 : vote && !pump.evidence;
    }

    // The input levers this path wants. Lowering to 5 V reverses raising:
    // ICL to standby, 5 V, and the saved ICL once VBUS is below 7.5 V.
    // buckOff: the buck input is suspended for the pump session, or stays so
    // while the session closes; pumpSourceUA: the board's input limit for a
    // pump source at 5 V.
    void plan(const Facts &f, const Source &s, uint32_t fixedMv, Plan &p, bool buckOff = false,
              uint32_t pumpSourceUA = 0) const {
        if (buckOff) { p.icl = {true, suspendUA}; return; }
        if (!s.online) {
            if (pdoTouched) p.pdo = {true, defaultMv};
            if (qcTouched) p.qc = {true, defaultMv};
            if (iclTouched) p.icl = {true, iclSaved};
            else if (suspended || vote) p.icl = {true, releaseUA};
            return;
        }
        // Nothing else moves on the input while the pump holds it or until
        // a suspended buck input is released.
        if (suspended) { p.icl = {true, releaseUA}; return; }
        if (path == Pump || path == Pps) return;
        if (raisedPath()) {
            p.icl = {true, risen(f) ? lockedUA : standby()};
            const Want raise = {true, raisedMv(fixedMv)};
            if (path == Fixed9) p.pdo = raise;
            else p.qc = raise;
            // QC: let the PMIC find what the source carries at 9 V, once.
            p.aicl = path == Qc9 && !aiclDone && risen(f);
            return;
        }
        if (pdoTouched) p.pdo = {true, defaultMv};
        if (qcTouched) p.qc = {true, defaultMv};
        if (iclTouched) p.icl = {true, pdoTouched || qcTouched ? standby() : iclSaved};
        else if (serialVote(f)) p.icl = {true, pumpSourceUA};
        else if (portVote(f)) p.icl = {true, portUA(f)};
        else if (voteEnded(f)) p.icl = {true, releaseUA};    // left from an earlier attachment or adapter type
        // Let the PMIC find what a weak non-PD port can carry, once per
        // attachment and adapter type, after APSD has named the type.
        p.aicl = !aiclDone && (serialVote(f) || (f.usb.adapterType && (s.computerPort || (s.portKnown && !s.pd))));
    }

    // After the levers moved: a finished return to 5 V releases the votes.
    void settle(const Facts &f, const Source &s, const Levers &l, uint32_t fixedMv, uint64_t now) {
        if (!s.online) return;
        if (suspended && l.same(Icl, releaseUA)) { suspended = false; vote = NoVote; aiclDone = false; }
        if (voteEnded(f) && l.same(Icl, releaseUA)) vote = NoVote;
        if (serialVote(f)) vote = PumpVote;
        else if (portVote(f)) {
            if (vote != PortVote) aiclDone = false;
            vote = PortVote;
        }
        if (raisedPath()) {
            if (!takenAt && l.same(contract().lever, raisedMv(fixedMv))) takenAt = now;
            return;
        }
        if (pdoTouched && l.same(Pdo, defaultMv) && f.usb.vbusUV < fixed9.risenUV) pdoTouched = false;
        if (qcTouched && l.same(Qc, defaultMv) && f.usb.vbusUV < fixed9.risenUV) qcTouched = false;
        if (iclTouched && !pdoTouched && !qcTouched && l.same(Icl, iclSaved)) iclTouched = false;
    }
};
}
