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

enum ErhaiOskState { ERHAI_OSK_LEAVE, ERHAI_OSK_ON, ERHAI_OSK_OFF };

// What raises ErhaiTouchKeyboard: its menu bar icon alone, a finger in a text too, or nothing has to, where there is no focus to
// follow. Two bits.
enum ErhaiOskMode { ERHAI_OSK_MANUAL, ERHAI_OSK_AUTO, ERHAI_OSK_ALWAYS };
enum { ERHAI_OSK_MODE_BITS = 3 };

// The two notifications between erhai-osk and ErhaiTouchKeyboard, of one login session. The state of the first is the mode in the
// low bits of the time it was set at. ErhaiTouchKeyboard makes the same number the state of the second once its window shows in
// that mode.
#define ERHAI_OSK_MODE_FORMAT "user.uid.%u.org.erhai.osk.mode"
#define ERHAI_OSK_SEEN_FORMAT "user.uid.%u.org.erhai.osk.seen"

typedef struct {
    bool switchControl;  // it draws a keyboard of its own
    bool keyboard;       // the cover's or an external one
    bool coverUnknown;   // ErhaiKeyboard has not said yet whether the cover is there
    bool loginOrLocked;  // no input method runs there
    bool touchDevice;    // ErhaiTouchKeyboard's HID device is there
    bool touchSeen;      // it answered the present mode
    bool waiting;        // it still has time to
    bool systemAsked;    // the screenshot keys were pressed where there is nothing to take a picture of, at the login or lock screen
} ErhaiOskFacts;

typedef struct {
    enum ErhaiOskMode touch;    // ErhaiTouchKeyboard
    enum ErhaiOskState system;  // the Accessibility Keyboard
} ErhaiOskTarget;

static inline ErhaiOskTarget erhai_osk_target(ErhaiOskFacts now) {
    ErhaiOskTarget target = {ERHAI_OSK_MANUAL, ERHAI_OSK_LEAVE};
    if (now.switchControl) return target;
    if (now.systemAsked && now.loginOrLocked) {
        target.system = ERHAI_OSK_ON;
        return target;
    }
    if (now.keyboard) {
        target.system = ERHAI_OSK_OFF;
    } else if (!now.coverUnknown) {
        target.touch = now.loginOrLocked ? ERHAI_OSK_ALWAYS : ERHAI_OSK_AUTO;
        // Without a keyboard a locked tablet stays locked: there only a window that shows will do.
        const bool works = now.touchDevice && (now.touchSeen || !now.loginOrLocked);
        target.system = works || now.waiting ? ERHAI_OSK_OFF : ERHAI_OSK_ON;
    }
    return target;
}

// When ErhaiTouchKeyboard is up: a finger raises it, the focus only says where the text goes.
typedef struct {
    enum ErhaiOskMode mode;
    bool up;
    bool text;     // the focus is where text can go
    bool pointer;  // the last press was a mouse's, not a finger's or the pen's
} ErhaiOskRise;

static inline void erhai_osk_set_mode(ErhaiOskRise *k, enum ErhaiOskMode mode) {
    if (mode != k->mode) k->up = mode == ERHAI_OSK_ALWAYS || (mode == ERHAI_OSK_AUTO && k->text);
    k->mode = mode;
}

static inline void erhai_osk_pressed(ErhaiOskRise *k, bool pointer) {
    k->pointer = pointer;
    if (!pointer && k->mode == ERHAI_OSK_ALWAYS) k->up = true;
}

static inline void erhai_osk_focused(ErhaiOskRise *k, bool text) {
    k->text = text;
    if (k->mode == ERHAI_OSK_AUTO) k->up = text && (k->up || !k->pointer);
}

// The focus is where it was before a finger came down: a tap in the text puts the caret somewhere or finds an empty field, a
// scroll does neither, and a selection is made to be copied.
static inline void erhai_osk_looked(ErhaiOskRise *k, bool selection, bool moved, bool blank) {
    if (k->mode == ERHAI_OSK_AUTO && k->text && !selection && (moved || blank)) k->up = true;
}

// Whether the system's keyboard has to be switched. ENABLED is the setting, RUNNING its process: one can be there without the
// other. Where it is the only way to type it comes back whenever it is closed; otherwise it is closed once and is then the
// user's to open. LAST is what was wanted before.
static inline bool erhai_osk_switches(enum ErhaiOskState *last, enum ErhaiOskState wanted, bool enabled, bool running) {
    const bool changed = wanted != *last;
    *last = wanted;
    return wanted == ERHAI_OSK_ON ? !(enabled && running) : wanted == ERHAI_OSK_OFF && (enabled || running) && changed;
}

#ifdef __cplusplus
}
#endif
