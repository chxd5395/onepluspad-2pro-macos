// SPDX-License-Identifier: BSD-2-Clause-Patent
// The link between ErhaiPower (the charge model and the battery manager) and ErhaiPump (the charge pump session).
// ErhaiPower exports these calls and ErhaiPump links against it; ErhaiPower does not depend on the pump driver.
#pragma once
#include <stdint.h>
#include "ChargePump.h"

namespace erhaipower {
// What the pump thread gets back on each sync.
struct PumpFeed {
    PumpWant want;              // the model's last decision
    bool gaugeKnown;            // the four gauge values are valid
    int32_t soc;                // %, the battery manager's hundredths truncated
    int32_t temp;               // 0.1 C
    int32_t mv, ma;             // cell voltage; current, charging positive
    uint32_t gaugeAgeMs;        // how long ago the oldest of the four was read
    bool inputAt5V;             // nothing of a pump session is left: the buck input is released and VBUS back at 5 V; after
                                // erhai_power_stop nothing of a raised contract either
};
// What the pump delivers, for the adapter details while it holds the input (zero otherwise).
struct PumpPower {
    uint32_t vbusMv;            // the primary pump's input voltage
    uint32_t ibusMa;            // both pumps' input current
    uint32_t ratedW;            // the adapter's rating, 0 when not known: the adapter power is then VBUS x IBUS
};
}

extern "C" {
// The pump thread's wake-up: ErhaiPower calls wake(ctx) when the model's want changes and once when it starts, never
// under its own lock. It may attach before ErhaiPower starts. False when wake is null or another pump is attached.
bool erhai_power_pump_attach(void (*wake)(void *ctx), void *ctx);
// Withdraws it; on return no wake call runs or follows.
void erhai_power_pump_detach(void);
// Hands over the session's report (recheck: the model should run now) and returns the model's want and battery facts.
void erhai_power_pump_sync(const erhaipower::PumpStatus *status, bool recheck, erhaipower::PumpFeed *out);
// The charge model ends for good: no pump session, the input back to 5 V.
void erhai_power_stop(void);
// The pump's input power while it delivers; zeroes when it does not.
void erhai_power_pump_power(const erhaipower::PumpPower *power);
}
