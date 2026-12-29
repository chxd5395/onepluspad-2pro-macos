// SPDX-License-Identifier: BSD-2-Clause-Patent
// The Mic's second type of user client, beside the HAL's: it starts the engine and reads the ring, and can change nothing.
#pragma once
#include <stdint.h>

enum : uint32_t { SM8750_AUDIO_CLIENT_HAL = 0, SM8750_AUDIO_CLIENT_INPUT_TAP = 1 };

// The connections that started the engine. Only the HAL's make the device "is running".
struct Sm8750AudioClients {
    uint32_t hal = 0, taps = 0;
    void add(bool tap) { ++(tap ? taps : hal); }
    void remove(bool tap) { --(tap ? taps : hal); }
    bool any() const { return hal || taps; }
};

inline bool sm8750_audio_client_type_allowed(uint32_t type, bool isInput) {
    return type == SM8750_AUDIO_CLIENT_HAL || (type == SM8750_AUDIO_CLIENT_INPUT_TAP && isInput);
}

// StartIO and StopIO, without and with flags.
inline bool sm8750_audio_tap_selector_allowed(uint32_t selector) {
    return selector == 0 || selector == 1 || selector == 10 || selector == 11;
}
