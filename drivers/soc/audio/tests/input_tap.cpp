// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "Sm8750Audio/AudioInputTap.h"
#include <initializer_list>
#include <stdio.h>
#include <stdlib.h>

static int failures;
static void expect(const char *what, bool ok) {
    if (ok) return;
    printf("FAIL %s\n", what);
    failures++;
}

int main() {
    constexpr uint32_t Hal = SM8750_AUDIO_CLIENT_HAL, Tap = SM8750_AUDIO_CLIENT_INPUT_TAP;
    expect("the HAL opens the Mic", sm8750_audio_client_type_allowed(Hal, true));
    expect("the HAL opens an output", sm8750_audio_client_type_allowed(Hal, false));
    expect("a tap opens the Mic", sm8750_audio_client_type_allowed(Tap, true));
    expect("a tap of an output is refused", !sm8750_audio_client_type_allowed(Tap, false));
    expect("another type is refused", !sm8750_audio_client_type_allowed(2, true));

    // The selectors are listed at the top of Sm8750AudioDevice.cpp.
    for (uint32_t selector : {0, 1, 10, 11}) expect("a tap starts and stops", sm8750_audio_tap_selector_allowed(selector));
    for (uint32_t selector : {2, 3, 4, 5, 6, 7, 12}) expect("a tap changes nothing", !sm8750_audio_tap_selector_allowed(selector));

    Sm8750AudioClients clients;
    clients.add(true);
    expect("a tap alone needs the engine and is not the HAL's", clients.any() && !clients.hal);
    clients.add(false);
    clients.remove(true);
    expect("recording goes on when the tap closes", clients.any() && clients.hal);
    clients.add(true);
    clients.remove(false);
    expect("the tap goes on when recording stops", clients.any() && !clients.hal);
    clients.remove(true);
    expect("the last one stops the engine", !clients.any());

    if (failures) return EXIT_FAILURE;
    printf("audio input tap: ok\n");
    return 0;
}
