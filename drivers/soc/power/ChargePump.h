// SPDX-License-Identifier: BSD-2-Clause-Patent
// The seam between the charge model and the charge pump session: what the
// session reports each tick and what the model wants from it. It follows the
// four calls between the battery manager and the pump driver of the Linux
// port (serial session, probe status, buck sample, detach).
#pragma once
#include <stdint.h>

namespace erhaipower {
// What the pump session reports each tick (the serial fields of the Linux
// probe status).
struct PumpStatus {
    bool ready = false;            // both pumps, the interrupt and the D+/D- switch are there
    bool responded = false;        // the adapter answered SVOOC during this attachment
    bool delivering = false;       // SUPERVOOC: handshake done, the pump delivers or is about to; PPS: the engaged pumps carry
    bool needsBuckOff = false;     // the buck must be suspended (ICL 0): SUPERVOOC from the curve, PPS from the open
    bool buckReady = false;        // a qualifying buck sample was received
    bool blocked = false;          // the connector is too hot: no pump
    bool faulted = false;          // a protection ended the pump path for this attachment
    bool suspended = false;        // stopped for a system sleep: no failure, and no session until the wake
    enum End : uint8_t { Running, Idle, Declined, Tail, Failed } end = Idle;
    // Running: a session is open or still closing (the stop fence included).
    // Once closed, end keeps the result of that session until the next one
    // opens or the attachment ends; Idle when there is none. So the session
    // is closed exactly when end != Running. end != Running also means the
    // pumps are off: their stop was acknowledged or their watchdog expired.
    // Returning D+/D- to the SoC can still show Running for a while after a
    // session that ended itself is withdrawn; that does not affect the power path.
    // Declined: not an SVOOC adapter. Tail: normal end or hand-over, the buck
    // tail follows. Failed: this session failed; it may be tried again.
    uint32_t seen = 0;             // PumpWant::sequence of the want the last step() ran with
    bool sourceLost = false;       // the session that gave end its result ended after VBUS had gone (the source's reset)
    // PPS through the pumps. ready above is the SUPERVOOC readiness; PPS needs
    // neither the interrupt nor the D+/D- switch.
    bool ppsReady = false;         // the primary pump is there; without the secondary the session keeps IBUS at 4 A
    uint16_t ppsWantMv = 0, ppsWantMa = 0;   // the request the servo wants written, 0 before it has one
    bool exhausted = false;        // with these source capabilities the walk could not reach the pump's window
    uint16_t ppsCellMa = 0;        // the cell row's current; the model limits FCC to twice it
    uint16_t ppsTargetMa = 0;      // the bus current the session aims at
};
// What the model wants from the pump session each tick.
struct PumpWant {
    bool session = false;          // keep a session open (opened on the rising edge, closed on the falling one)
    bool buckSampled = false;      // the firmware acknowledged ICL = 0 and buckUA is valid
    int32_t buckUA = 0;            // USB_CURR_NOW read after that acknowledgement
    bool online = false;           // the model still sees this attachment (reset hold included)
    uint32_t attachment = 0;       // advanced when the model ends an attachment; the session detaches on a change
    uint32_t sequence = 0;         // advanced on each change of session, attachment, online, kind or bypass: a report answers this want once seen matches it
    enum Kind : uint8_t { Svooc, Pps } kind = Svooc;   // the session the model wants
    uint16_t ppsMinMv = 0, ppsMaxMv = 0;   // the chosen PPS APDO's voltage range
    uint16_t ppsLimitMa = 0;       // the source's limit: min(APDO current, USB property 36 when known, 5 A)
    bool ppsEntered = false;       // every write of the entry sequence was acknowledged
    uint16_t ppsMv = 0, ppsMa = 0; // the request the firmware acknowledged last
    bool ppsRefused = false;       // the last request was refused
    bool bypass = false;           // SUPERVOOC at the charge limit: carry the tablet, hold the battery current near zero
};

// Field-wise equality: a change on either side wakes the other side.
inline bool operator==(const PumpStatus &a, const PumpStatus &b) {
    return a.ready == b.ready && a.responded == b.responded && a.delivering == b.delivering &&
        a.needsBuckOff == b.needsBuckOff && a.buckReady == b.buckReady && a.blocked == b.blocked &&
        a.faulted == b.faulted && a.suspended == b.suspended && a.end == b.end && a.seen == b.seen &&
        a.sourceLost == b.sourceLost &&
        a.ppsReady == b.ppsReady && a.ppsWantMv == b.ppsWantMv && a.ppsWantMa == b.ppsWantMa &&
        a.exhausted == b.exhausted && a.ppsCellMa == b.ppsCellMa && a.ppsTargetMa == b.ppsTargetMa;
}
inline bool operator!=(const PumpStatus &a, const PumpStatus &b) { return !(a == b); }
inline bool operator==(const PumpWant &a, const PumpWant &b) {
    return a.session == b.session && a.buckSampled == b.buckSampled && a.buckUA == b.buckUA &&
        a.online == b.online && a.attachment == b.attachment && a.sequence == b.sequence &&
        a.kind == b.kind && a.ppsMinMv == b.ppsMinMv && a.ppsMaxMv == b.ppsMaxMv &&
        a.ppsLimitMa == b.ppsLimitMa && a.ppsEntered == b.ppsEntered && a.ppsMv == b.ppsMv &&
        a.ppsMa == b.ppsMa && a.ppsRefused == b.ppsRefused && a.bypass == b.bypass;
}
inline bool operator!=(const PumpWant &a, const PumpWant &b) { return !(a == b); }
}
