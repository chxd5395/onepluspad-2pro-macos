// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
namespace erhaiwire {
// Combines live pogo attach state with an optional development-only override (-1 hardware, 0 detached, 1 attached).
struct AttachState {
    bool hardware = false;
    int overrideState = -1;
    bool publishedKnown = false;
    bool published = false;

    bool effective() const { return overrideState >= 0 ? (overrideState != 0) : hardware; }

    bool setHardware(bool attached) {
        hardware = attached;
        return consumeChange();
    }

    bool setOverride(int sim) {
        if (sim < -1 || sim > 1) return false;
        overrideState = sim;
        return true;
    }

    bool consumeChange() {
        const bool now = effective();
        if (publishedKnown && now == published) return false;
        publishedKnown = true;
        published = now;
        return true;
    }
};

// When a powered cover that says nothing counts as gone: POGO_KB_GRACE_MS after the supply came on and POGO_KB_SILENCE_MS after its
// last byte (oneplus-pogo-keyboard.c, after the vendor's pogo_keyboard).
constexpr uint64_t silentAt(uint64_t poweredMs, uint64_t lastRxMs) {
    const uint64_t grace = poweredMs + 2000, silence = lastRxMs + 500;
    return grace > silence ? grace : silence;
}

// A cover sends keys nobody pressed while it starts. Its keys count from its first heartbeat, which follows the host's
// "awake" (oneplus-pogo-keyboard.c pogo_kb_rx_sync), or from the end of the handshake, in case that answer was lost. Without
// either, as when the charger domain never lets the host send, they count after the grace time of silentAt.
struct KeyGate {
    uint64_t fromMs = 0;

    void starting(uint64_t nowMs) { fromMs = nowMs + 2000; }
    void ready() { fromMs = 0; }
    bool open(uint64_t nowMs) const { return nowMs >= fromMs; }
};

// Supply-off attach sensing on the line the cover pulls low, with the states, sample counts and periods of the Linux
// driver (oneplus-pogo-keyboard.c POGO_KB_IDLE/DETECT/RECHECK, POGO_KB_DETECT_*, POGO_KB_RECHECK_*).
// A connection that failed on our side waits in idle for new evidence: a new falling edge, detach, or a hall change.
struct AttachSense {
    enum class Phase { idle, detect, recheck };
    enum Event { none, attach, detach };
    Phase phase = Phase::idle;
    bool blocked = false;
    unsigned lows = 0, highs = 0;

    bool isIdle() const { return phase == Phase::idle; }
    unsigned periodMs() const { return phase == Phase::recheck ? 50 : 20; }

    // Called after arming the detect falling-edge IRQ in idle (oneplus-pogo-keyboard.c pogo_kb_enter_idle):
    // returns true to mask the IRQ and enter 20 ms DETECT debounce.
    bool idleCheck(bool low) {
        if (!low) {
            blocked = false;
            return false;
        }
        if (blocked) return false;
        phase = Phase::detect;
        lows = highs = 0;
        return true;
    }

    // Falling-edge IRQ observed while idle (oneplus-pogo-keyboard.c pogo_kb_detect_irq).
    void edge() {
        blocked = false;
        phase = Phase::detect;
        lows = highs = 0;
    }

    Event sample(bool low) {
        if (phase == Phase::idle) return none;
        const bool recheck = phase == Phase::recheck;
        if (low) {
            highs = 0;
            if (lows < 12) ++lows;
            if (lows >= (recheck ? 12u : 6u)) {
                if (!blocked) return attach;
                // Attached cover stays in idle until a new physical edge (oneplus-pogo-keyboard.c pogo_kb_sample).
                phase = Phase::idle;
                lows = highs = 0;
            }
        } else {
            lows = 0;
            if (highs < 20) ++highs;
            if (highs >= (recheck ? 20u : 3u)) {
                phase = Phase::idle;
                blocked = false;
                lows = highs = 0;
                return detach;
            }
        }
        return none;
    }

    void reset(bool keepDetect = false) {
        phase = keepDetect ? Phase::detect : Phase::idle;
        blocked = false;
        lows = highs = 0;
    }
    void poweredOff() { phase = Phase::recheck; lows = highs = 0; }
    void failed() { poweredOff(); blocked = true; }
    void evidence() { blocked = false; }
};

// Remembers an explicit user touchpad toggle-off (0x3b/0x0c) across cover sleep/wake cycles;
// cleared on physical disconnect so a newly attached cover defaults to enabled.
struct TouchpadPolicy {
    bool userDisabled = false;

    void onDisconnect() { userDisabled = false; }

    // 0x3b/0x0c reports come from the cover's physical touchpad toggle key (1 = disabled, 0 = enabled).
    void onUserToggle(int disabledState) {
        if (disabledState == 0 || disabledState == 1)
            userDisabled = (disabledState == 1);
    }

    bool shouldAutoEnable(bool knownAwake, bool alreadySent) const {
        return knownAwake && !alreadySent && !userDisabled;
    }
};
}
