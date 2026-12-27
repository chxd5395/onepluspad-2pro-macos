// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

static inline bool erhai_osk_streq(const char *a, const char *b) {
    return a && b && strcmp(a, b) == 0;
}

// USB HID Usage Tables 1.4: Generic Desktop Page (0x01), Keyboard (0x06); Keyboard Page (0x07), "a" (0x04).
#define ERHAI_OSK_HID_PAGE_GENERIC_DESKTOP 0x01u
#define ERHAI_OSK_HID_USAGE_GD_MOUSE 0x02u
#define ERHAI_OSK_HID_USAGE_GD_KEYBOARD 0x06u
#define ERHAI_OSK_HID_PAGE_KEYBOARD 0x07u
#define ERHAI_OSK_HID_PAGE_LED 0x08u
#define ERHAI_OSK_HID_USAGE_A 0x04u

// Whether a report descriptor (HID 1.11, 6.2.2) is that of a keyboard one types on: it has an input for the letter "a". A pen's
// button is sent as a key of a keyboard that has no other. A mouse whose buttons can send any key (Logitech's M585) has a whole
// keyboard beside its pointer, but not the lock lights of a real one.
static inline bool erhai_osk_types_letters(const uint8_t *d, size_t length) {
    uint32_t page = 0, first = 0, usage = 0;
    bool letter = false, letters = false, lights = false, mouse = false;
    for (size_t i = 0; i < length;) {
        const uint8_t item = d[i++];
        const size_t size = (item & 3u) == 3u ? 4u : item & 3u;
        if (size > length - i) return false;
        uint32_t value = 0;
        for (size_t k = 0; k < size; ++k) value |= (uint32_t)d[i + k] << 8 * k;
        i += size;
        switch (item & 0xfcu) {
            case 0x04: page = value; continue;
            case 0x08: usage = value; letter |= value == ERHAI_OSK_HID_USAGE_A; continue;
            case 0x18: first = value; continue;
            case 0x28: letter |= first <= ERHAI_OSK_HID_USAGE_A && value >= ERHAI_OSK_HID_USAGE_A; continue;
            case 0x80: letters |= letter && page == ERHAI_OSK_HID_PAGE_KEYBOARD; break;
            case 0x90: lights |= page == ERHAI_OSK_HID_PAGE_LED; break;
            case 0xa0: mouse |= page == ERHAI_OSK_HID_PAGE_GENERIC_DESKTOP && usage == ERHAI_OSK_HID_USAGE_GD_MOUSE; break;
            case 0xb0: case 0xc0: break;
            default: continue;
        }
        letter = false;   // a main item ends the local ones
        first = usage = 0;
    }
    return letters && (lights || !mouse);
}

// Classify an IOHIDDevice as an external physical keyboard. The tablet's own HID services publish Built-In, software
// keyboards must not hide the on-screen keyboard, and composite non-keyboard HID devices (such as BLE
// styluses, mice, gamepads, or consumer remotes whose PrimaryUsage is not Generic Desktop / Keyboard) must
// not suppress OSK merely because they expose a secondary keyboard shortcut collection in DeviceUsagePairs.
static inline bool erhai_osk_is_external_keyboard(bool builtIn,
                                                  uint32_t vendorId,
                                                  uint32_t productId,
                                                  const char *transport,
                                                  uint32_t primaryUsagePage,
                                                  uint32_t primaryUsage,
                                                  bool typesLetters) {
    if (builtIn || !typesLetters) return false;
    if (primaryUsagePage != ERHAI_OSK_HID_PAGE_GENERIC_DESKTOP ||
        primaryUsage != ERHAI_OSK_HID_USAGE_GD_KEYBOARD) {
        return false;
    }
    // ErhaiKeyboard says whether the cover is in use, attached or over Bluetooth.
    if (vendorId == 0x22d9u && productId == 0x3869u) return false;
    return !erhai_osk_streq(transport, "Virtual");
}

// ErhaiTouchKeyboard's application, as far as it has been heard of.
enum ErhaiTouchKeyboard {
    ERHAI_TOUCH_ABSENT,    // the system starts it only when a text first has the focus, so the daemon does
    ERHAI_TOUCH_STARTING,
    ERHAI_TOUCH_THERE,     // its HID device is
    ERHAI_TOUCH_FAILED,    // until its device is there after all
};

static inline bool erhai_osk_starts_touch(enum ErhaiTouchKeyboard *touch, bool wanted) {
    if (!wanted || *touch != ERHAI_TOUCH_ABSENT) return false;
    *touch = ERHAI_TOUCH_STARTING;
    return true;
}

typedef struct {
    bool switchControl;  // it draws a keyboard of its own
    bool keyboard;       // the cover's or an external one
    bool coverUnknown;   // ErhaiKeyboard has not said yet whether the cover is there
    bool loginOrLocked;  // no input method runs there, the system's keyboard does
    enum ErhaiTouchKeyboard touchKeyboard;
} ErhaiOskFacts;

// The menu bar icon still raises or hides ErhaiTouchKeyboard while a physical keyboard is present.
static inline bool erhai_osk_wants_touch_app(ErhaiOskFacts now) {
    return !now.switchControl && !now.loginOrLocked;
}

enum ErhaiOskState { ERHAI_OSK_LEAVE, ERHAI_OSK_ON, ERHAI_OSK_OFF };

typedef struct {
    enum ErhaiOskState touch;   // ErhaiTouchKeyboard
    enum ErhaiOskState system;  // the Accessibility Keyboard
} ErhaiOskTarget;

static inline ErhaiOskTarget erhai_osk_target(ErhaiOskFacts now) {
    ErhaiOskTarget target = {ERHAI_OSK_LEAVE, ERHAI_OSK_LEAVE};
    if (now.switchControl || (now.coverUnknown && !now.keyboard)) return target;
    if (now.keyboard) {
        target.touch = target.system = ERHAI_OSK_OFF;
    } else {
        if (!now.loginOrLocked) target.touch = ERHAI_OSK_ON;
        // Not while ours is starting: the system's would stand on the desktop after every login.
        target.system = now.loginOrLocked || now.touchKeyboard == ERHAI_TOUCH_FAILED ? ERHAI_OSK_ON : ERHAI_OSK_OFF;
    }
    return target;
}

// Whether the system's keyboard has to be switched. Where it is the only way to type it comes back whenever it is closed;
// otherwise it is closed once and is then the user's to open. LAST is what was wanted before.
static inline bool erhai_osk_switches(enum ErhaiOskState *last, enum ErhaiOskState wanted, bool enabled) {
    const bool changed = wanted != *last;
    *last = wanted;
    return wanted == ERHAI_OSK_ON ? !enabled : wanted == ERHAI_OSK_OFF && enabled && changed;
}

#ifdef __cplusplus
}
#endif
