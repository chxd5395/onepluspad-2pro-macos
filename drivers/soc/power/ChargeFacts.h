// SPDX-License-Identifier: BSD-2-Clause-Patent
// One charge decision's inputs and the source they describe. The source
// rules follow qcom_battmgr.c at yzddmr6/linux-sm8750@923afcd8b90b: the
// adapter type is USB property 7 (USB_ADAP_TYPE), never property 6, and the
// Type-C partner's PD capabilities are the stronger evidence for a fixed PDO
// or a PPS APDO (erhai_pps_apdo_current).
#pragma once
#include <stdint.h>
#include "ChargePump.h"

namespace erhaipower {
struct Facts {
    struct {
        bool known = false;
        int mv = 0, ma = 0;          // cell voltage; current, charging positive
        int temp = 0;                // 0.1 C
        unsigned capacity = 0;       // 0.01 %
        int cycles = 0;
        bool qualified = false;      // OPLUS gauge auth == 1 and hmac == 1
        bool fccKnown = false, fccMaxKnown = false, enableKnown = false;
        uint32_t fccUA = 0, fccMaxUA = 0; // battery properties 10 and 11, uA
        uint32_t enable = 0;              // battery property 24 read back
    } battery;
    struct {
        bool known = false, online = false;
        uint32_t vbusUV = 0, adapterType = 0, iclUA = 0; // USB properties 1, 7, 5
        bool ibusKnown = false, realKnown = false, cidKnown = false;
        int32_t ibusUA = 0;          // USB property 3, USB_CURR_NOW
        uint32_t realType = 0, cid = 0; // USB property 11; OPLUS USB property 21, plug detection
        bool maxKnown = false, ppsMaxKnown = false;
        uint32_t offerUA = 0;        // the source's USB-C current above the USB default: 1.5 A or 3 A
        uint32_t maxUA = 0;          // USB property 4, USB_CURR_MAX: the PMIC's maximum for the detected source
        uint32_t ppsMaxMa = 0;       // USB property 36, USB_GET_PPS_MAX_CURR: the source's PPS grant, mA
    } usb;
    struct {
        bool known = false;          // UCSI connector status is fresh
        bool connected = false, sink = false, pd = false;
        bool provider = false;       // the tablet supplies VBUS, as last read: stands while the status is read again
        bool peripheral = false;     // the partner's data role: a device, a hub or a dock
        unsigned pdos = 0;
        uint32_t pdo[7] = {};
    } port;
    unsigned limit = 0;              // user end threshold in %, 0 or 55..100
    bool stop = false;               // the driver is stopping
    bool inputSuspend = false;       // runtime test hold: keep buck input suspended
    PumpStatus pump;                 // the charge pump session's last report
    struct { uint32_t seen = 0, mv = 0, ma = 0; } pumpInput; // reported less often than status
};

struct Source {
    bool online = false, computerPort = false, portKnown = false, pd = false;
    bool listed = false;             // a source list starting with vSafe5V is known
    bool dedicated = false;          // a charger, not a data port: the AP may take its D+/D-
    bool brickId = false;            // BC1.2 finished, but both a charger and a data port can report BrickID
    bool guess = false;              // unknown or Type-C current without PD: perhaps a charger
    uint32_t fixedUA = 0;            // current of the board's fixed PDO, 0 none
    bool hvdcp = false;              // the firmware detected HVDCP: QC may raise VBUS
    bool dcp = false;                // a DCP without HVDCP so far: the firmware may still detect it
    uint32_t apdo = 0;               // the PPS APDO for the pumps, 0 none
    uint16_t ppsMinMv = 0, ppsMaxMv = 0;   // its voltage range
    uint16_t ppsMa = 0;              // the source's limit: min(APDO current, USB property 36 when known, 5 A)
};

// A PPS APDO must cover the pumps' whole request range: from twice the
// lowest cell voltage plus 100 mV (2 * 3300 + 100) up to 9.9 V, the top of
// the 2:1 walk (erhai_pps.c pps_source_limit, pps_cp_max_volt_mv). Of those,
// the one with the most current; the pumps take 5 A at most.
constexpr uint32_t ppsLowMv = 6700, ppsHighMv = 9900, ppsPumpsMa = 5000;

inline bool fixedPdo(uint32_t pdo, uint32_t mv) {
    return !(pdo >> 30) && ((pdo >> 10) & 1023u) * 50u == mv && (pdo & 1023u);
}

inline Source classify(const Facts &f, uint32_t fixedMv) {
    Source s;
    // The tablet must be the sink: on VBUS of its own it charges nothing.
    s.online = f.usb.known && f.usb.online && !f.port.provider && !(f.port.known && !(f.port.connected && f.port.sink));
    // POWER_SUPPLY_USB_TYPE_SDP (1) and _CDP (3). PD_SDP (17) is a PD source.
    s.computerPort = s.online && (f.usb.adapterType == 1 || f.usb.adapterType == 3);
    s.pd = f.port.connected && f.port.sink && f.port.pd;
    // Without a PD partner: HVDCP (0x80..0x82 in property 7 or 11) or DCP
    // (2). Firmware can report BrickID (9) for both a fresh SUPERVOOC
    // charger and a data port. Unknown and Type-C current (0, 5) take
    // the USB data role in Linux and are only guesses.
    const uint32_t type = f.usb.adapterType, real = f.usb.realKnown ? f.usb.realType : 0;
    // D+/D- of a dock that charges the tablet carry its USB devices.
    const bool charger = s.online && !(f.port.known && f.port.peripheral);
    s.hvdcp = charger && ((type >= 0x80 && type <= 0x82) || (real >= 0x80 && real <= 0x82));
    s.dcp = charger && type == 2 && !s.hvdcp;
    s.dedicated = s.hvdcp || s.dcp;
    // A PD source whose list could not be read (the firmware list publishes
    // as empty) is not known: an empty list is no evidence about 9 V.
    s.portKnown = f.port.known && !(s.pd && !f.port.pdos);
    if (!s.portKnown) s.pd = false;
    s.brickId = charger && !s.pd && type == 9;
    if (!s.portKnown) return s;
    if (s.pd) s.dedicated = false;
    s.guess = charger && !s.pd && (type == 0 || type == 5);
    // The mandatory first object must be vSafe5V. Never infer a fixed
    // voltage from a programmable range.
    if (!s.pd || !f.port.pdos || f.port.pdos > 7 || !fixedPdo(f.port.pdo[0], 5000)) return s;
    s.listed = true;
    // A PD charger whose first object does not claim USB communication.
    s.dedicated = charger && !(f.port.pdo[0] & (1u << 26));
    for (unsigned i = 0; i < f.port.pdos; ++i)
        if (fixedPdo(f.port.pdo[i], fixedMv)) { s.fixedUA = (f.port.pdo[i] & 1023u) * 10000u; break; }
    // PPS APDO: bits 31:28 = 1100b; maximum and minimum voltage in 100 mV
    // (bits 24:17, 15:8), maximum current in 50 mA (bits 6:0).
    uint32_t apdoMa = 0;
    for (unsigned i = 0; i < f.port.pdos; ++i) {
        const uint32_t pdo = f.port.pdo[i], ma = (pdo & 0x7fu) * 50u;
        if (pdo >> 28 != 0xcu || ((pdo >> 8) & 0xffu) * 100u > ppsLowMv || ((pdo >> 17) & 0xffu) * 100u < ppsHighMv ||
            ma <= apdoMa) continue;
        s.apdo = pdo; apdoMa = ma;
    }
    if (s.apdo) {
        s.ppsMinMv = uint16_t(((s.apdo >> 8) & 0xffu) * 100u);
        s.ppsMaxMv = uint16_t(((s.apdo >> 17) & 0xffu) * 100u);
        uint32_t ma = apdoMa < ppsPumpsMa ? apdoMa : ppsPumpsMa;
        if (f.usb.ppsMaxKnown && f.usb.ppsMaxMa && f.usb.ppsMaxMa < ma) ma = f.usb.ppsMaxMa;
        s.ppsMa = uint16_t(ma);
    }
    return s;
}
}
