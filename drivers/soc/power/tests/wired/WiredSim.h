// SPDX-License-Identifier: BSD-2-Clause-Patent
// The charging model of a board without charge pumps against a charger firmware that takes every write at once, but
// refuses a battery limit above its maximum and always reads the same limit back.
#pragma once
#include "ChargeModel.h"
#include <assert.h>

struct WiredSim {
    erhaipower::ChargeModel m;
    erhaipower::Facts f;
    uint64_t now = 1000;
    unsigned refused = 0;

    WiredSim(uint32_t adapterType, int temp, int mv) {
        m.fixedMv = ERHAI_FIXED_PD_MV; m.maxInputUA = ERHAI_PD_INPUT_MAX_UA;
        m.pumpSourceUA = ERHAI_PUMP_SOURCE_5V_UA;
        f.battery.known = f.battery.qualified = true;
        f.battery.mv = mv; f.battery.ma = 1000; f.battery.temp = temp; f.battery.capacity = 5000; f.battery.cycles = 10;
        f.battery.fccKnown = f.battery.fccMaxKnown = f.battery.enableKnown = true;
        f.battery.fccUA = 6500000; f.battery.fccMaxUA = 6000000; f.battery.enable = 1;
        f.usb.known = f.usb.online = true;
        f.usb.adapterType = adapterType; f.usb.vbusUV = 5000000; f.usb.iclUA = 500000;
        f.port.known = f.port.connected = f.port.sink = true;
        settle();
    }
    // A PD source with a 9 V object.
    void pd(uint32_t ma) {
        f.port.pd = true; f.port.pdos = 2;
        f.port.pdo[0] = 5000 / 50 << 10 | 300; f.port.pdo[1] = 9000 / 50 << 10 | ma / 10;
    }
    void settle() {
        using namespace erhaipower;
        for (int i = 0;; ++i) {
            assert(i < 40);
            const Write w = m.decide(f, now);
            if (!w.valid) return;
            const bool no = w.lever == Fcc && w.value > f.battery.fccMaxUA;
            refused += no;
            if (w.lever == Pdo) f.usb.vbusUV = w.value * 1000;
            if (w.lever == ChgEn) f.battery.enable = w.value;
            m.ack(no ? 514 : 0, now);
        }
    }
    void samples(int n) { while (n--) { now += erhaipower::cellPeriodMs; settle(); } }
    void unplug() { f.usb.online = false; f.usb.vbusUV = 0; f.port.connected = f.port.pd = false; samples(1); }
    bool is(erhaipower::Lever l, uint32_t value) const { return m.levers.same(l, value); }
};
