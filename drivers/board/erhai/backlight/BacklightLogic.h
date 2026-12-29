// SPDX-License-Identifier: BSD-2-Clause-Patent
// Portable KTZ8868 dual-lamp power policy, synchronous I2C apply/retry, and sleep readback formatting.
#pragma once

#include <stddef.h>
#include <stdint.h>
#ifdef KERNEL
#include <libkern/libkern.h>
#else
#include <stdio.h>
#endif

namespace erhaibacklight {

struct LampState {
    unsigned code = 0;
    uint8_t control = 0;
    uint8_t sinks = 0;

    bool on() const { return (control & 1u) != 0u && (sinks & 0x40u) != 0u && (sinks & 0x3fu) != 0u; }
    bool fullyOff() const { return code == 0u && control == 0u && sinks == 0u; }
};

struct PolicyState {
    bool ready = false;
    bool displayPower = false;
    bool systemAwake = true;
    unsigned target = 0;
    uint64_t seq = 0;
    uint64_t appliedSeq = 0;
    bool appliedOk = false;
    uint32_t sleepSeq = 0;

    bool wantOn() const { return ready && systemAwake && displayPower && target != 0u; }
    unsigned wantCode() const { return wantOn() ? target : 0u; }

    // Records a brightness or display-power request and reports whether the lamps need a new I2C sync.
    // Unchanged effective hardware targets are coalesced when already applied cleanly or already in flight,
    // so CoreBrightness 16.16 micro-ramps that round to the same 11-bit KTZ8868 code do not spin bit-banged I2C.
    bool updateRequest(bool powerRequest, unsigned code, bool powerOn, bool forceSync = false) {
        const bool prevOn = wantOn();
        const unsigned prevCode = wantCode();
        if (powerRequest) displayPower = powerOn;
        else target = code;
        const bool nextOn = wantOn();
        const unsigned nextCode = wantCode();
        if (!forceSync && nextOn == prevOn && nextCode == prevCode && (seq != appliedSeq || appliedOk)) {
            return false;
        }
        ++seq;
        return true;
    }
};

template <class Io>
inline bool readLampState(Io &io, unsigned i, LampState &s)
{
    uint8_t lo = 0, hi = 0;
    if (!io.read(i, 0x01u, s.control) || !io.read(i, 0x08u, s.sinks) ||
        !io.read(i, 0x04u, lo) || !io.read(i, 0x05u, hi)) {
        return false;
    }
    s.code = (unsigned(hi) << 3) | (lo & 7u);
    return true;
}

template <class Io, class SleepMs>
inline bool applyLamps(Io &io, SleepMs &&sleepMs, unsigned code, bool on, uint8_t kSinks, LampState out[2])
{
    // The caller's Io can outlive the hardware lock. Restore the shared pins before returning, even on a failed transfer.
    struct Burst {
        Io &io;
        ~Burst() { io.finishBurst(); }
    } burst{io};
    LampState initial[2]{};
    if (!readLampState(io, 0u, initial[0]) || !readLampState(io, 1u, initial[1])) {
        return false;
    }
    bool ok = true;
    bool transition[2];
    for (unsigned i = 0; i < 2; ++i) {
        transition[i] = on ? !initial[i].on() : (initial[i].control & 1u) != 0u;
    }
    auto writeSel = [&](uint8_t reg, uint8_t value, const bool selected[2]) {
        for (unsigned i = 0; i < 2; ++i) {
            if (selected[i] && !io.write(i, reg, value)) {
                ok = false;
            }
        }
    };
    if (on && (transition[0] || transition[1])) {
        const uint8_t setup[][2] = {
            {0x02u, 0xb3u}, {0x03u, 0xebu}, {0x11u, 0x76u}, {0x15u, 0xf8u}, {0x08u, uint8_t(0x40u | kSinks)},
        };
        for (const auto &setting : setup) {
            writeSel(setting[0], setting[1], transition);
            if (!ok) return false;
        }
    }
    if (!on && (transition[0] || transition[1])) {
        writeSel(0x01u, 0u, transition);
        if (!ok) return false;
        sleepMs(9u);
    }
    const unsigned actual = on ? code : 0u;
    bool changed[2];
    for (unsigned i = 0; i < 2; ++i) {
        changed[i] = transition[i] || initial[i].code != actual;
    }
    writeSel(0x04u, uint8_t(actual & 7u), changed);
    if (!ok) return false;
    writeSel(0x05u, uint8_t(actual >> 3), changed);
    if (!ok) return false;
    if (on && (transition[0] || transition[1])) {
        sleepMs(15u);
        writeSel(0x01u, 1u, transition);
    }
    if (!on) {
        const bool enabled[2] = {initial[0].sinks != 0u, initial[1].sinks != 0u};
        writeSel(0x08u, 0u, enabled);
    }
    bool complete = ok;
    for (unsigned i = 0; i < 2; ++i) {
        if (!readLampState(io, i, out[i])) {
            complete = false;
            continue;
        }
        const uint8_t expectedSinks = on ? (transition[i] ? uint8_t(0x40u | kSinks) : initial[i].sinks) : 0u;
        if (out[i].code != actual || bool(out[i].control & 1u) != on ||
            (!on && out[i].control != 0u) || out[i].sinks != expectedSinks) {
            complete = false;
        }
    }
    return complete;
}

template <class Io, class SleepMs, class NextDesired, class OnApplied>
inline bool syncLamps(Io &io, SleepMs &&sleepMs, uint8_t kSinks, NextDesired &&nextDesired,
                      OnApplied &&onApplied, LampState readback[2], unsigned maxRetries = 2u)
{
    bool lastOk = false;
    for (;;) {
        bool ready = false, on = false;
        unsigned code = 0;
        uint64_t seq = 0;
        nextDesired(ready, code, on, seq);
        if (!ready) {
            return false;
        }
        bool done = false;
        for (unsigned attempt = 0u; attempt <= maxRetries; ++attempt) {
            done = applyLamps(io, sleepMs, code, on, kSinks, readback);
            if (done) {
                break;
            }
            bool r2 = false, on2 = false;
            unsigned c2 = 0;
            uint64_t seq2 = 0;
            nextDesired(r2, c2, on2, seq2);
            if (!r2 || seq2 != seq) {
                break;
            }
        }
        onApplied(seq, done, code, on, readback);
        lastOk = done;

        bool rNext = false, onNext = false;
        unsigned cNext = 0;
        uint64_t seqNext = 0;
        nextDesired(rNext, cNext, onNext, seqNext);
        if (!rNext || seqNext == seq) {
            break;
        }
    }
    return lastOk;
}

inline void formatSleepLine(char *buf, size_t cap, uint32_t sleepSeq, bool readOk, const LampState s[2])
{
    if (!buf || !cap) return;
    const bool off = readOk && s[0].fullyOff() && s[1].fullyOff();
    snprintf(buf, cap,
             "ErhaiBacklight: sleep #%u: lamps %s (code %u/%u, control 0x%x/0x%x, sinks 0x%x/0x%x)",
             sleepSeq, off ? "off" : "ON",
             s[0].code, s[1].code,
             unsigned(s[0].control), unsigned(s[1].control),
             unsigned(s[0].sinks), unsigned(s[1].sinks));
}

}  // namespace erhaibacklight
