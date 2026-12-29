// SPDX-License-Identifier: BSD-2-Clause-Patent
// The touch keyboard's keys, where they are and what they send: plain C, so the host tests cover it.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

// Usages of the Keyboard/Keypad page (USB HID Usage Tables 1.4, 10) where the code asks for one by name; the last two are not
// on that page.
enum {
    kTouchSpace = 0x2c,
    kTouchCapsLock = 0x39,
    kTouchRight = 0x4f,
    kTouchUp = 0x52,
    kTouchModifiers = 0xe0,
    kTouchGlobe = 0xf0,
    kTouchHide = 0xf1,
};

typedef struct {
    uint8_t usage;
    uint8_t mac;       // kVK_ code (HIToolbox Events.h) of a key whose legend the keyboard layout decides, or kTouchNoCode
    uint8_t row;
    uint8_t quarters;  // width in quarters of a letter key
    const char *name;  // legend of the others; for the arrows and the last two the name of a system symbol
} TouchKey;
enum { kTouchNoCode = 0xff, kTouchRows = 5, kTouchRowQuarters = 64 };

// An ANSI Mac keyboard without its function row: the letters are offset from the digits as on a real one.
static const TouchKey kTouchKeys[] = {
    {0x29, kTouchNoCode, 0, 4, "esc"}, {0x35, 0x32, 0, 4, NULL}, {0x1e, 0x12, 0, 4, NULL}, {0x1f, 0x13, 0, 4, NULL},
    {0x20, 0x14, 0, 4, NULL}, {0x21, 0x15, 0, 4, NULL}, {0x22, 0x17, 0, 4, NULL}, {0x23, 0x16, 0, 4, NULL}, {0x24, 0x1a, 0, 4, NULL},
    {0x25, 0x1c, 0, 4, NULL}, {0x26, 0x19, 0, 4, NULL}, {0x27, 0x1d, 0, 4, NULL}, {0x2d, 0x1b, 0, 4, NULL}, {0x2e, 0x18, 0, 4, NULL},
    {0x2a, kTouchNoCode, 0, 8, "delete"},
    {0x2b, kTouchNoCode, 1, 10, "tab"}, {0x14, 0x0c, 1, 4, NULL}, {0x1a, 0x0d, 1, 4, NULL}, {0x08, 0x0e, 1, 4, NULL},
    {0x15, 0x0f, 1, 4, NULL}, {0x17, 0x11, 1, 4, NULL}, {0x1c, 0x10, 1, 4, NULL}, {0x18, 0x20, 1, 4, NULL}, {0x0c, 0x22, 1, 4, NULL},
    {0x12, 0x1f, 1, 4, NULL}, {0x13, 0x23, 1, 4, NULL}, {0x2f, 0x21, 1, 4, NULL}, {0x30, 0x1e, 1, 4, NULL}, {0x31, 0x2a, 1, 6, NULL},
    {kTouchCapsLock, kTouchNoCode, 2, 11, "caps lock"}, {0x04, 0x00, 2, 4, NULL}, {0x16, 0x01, 2, 4, NULL}, {0x07, 0x02, 2, 4, NULL},
    {0x09, 0x03, 2, 4, NULL}, {0x0a, 0x05, 2, 4, NULL}, {0x0b, 0x04, 2, 4, NULL}, {0x0d, 0x26, 2, 4, NULL}, {0x0e, 0x28, 2, 4, NULL},
    {0x0f, 0x25, 2, 4, NULL}, {0x33, 0x29, 2, 4, NULL}, {0x34, 0x27, 2, 4, NULL}, {0x28, kTouchNoCode, 2, 9, "return"},
    {0xe1, kTouchNoCode, 3, 13, "shift"}, {0x1d, 0x06, 3, 4, NULL}, {0x1b, 0x07, 3, 4, NULL}, {0x06, 0x08, 3, 4, NULL},
    {0x19, 0x09, 3, 4, NULL}, {0x05, 0x0b, 3, 4, NULL}, {0x11, 0x2d, 3, 4, NULL}, {0x10, 0x2e, 3, 4, NULL}, {0x36, 0x2b, 3, 4, NULL},
    {0x37, 0x2f, 3, 4, NULL}, {0x38, 0x2c, 3, 4, NULL}, {0xe5, kTouchNoCode, 3, 11, "shift"},
    {kTouchGlobe, kTouchNoCode, 4, 4, "globe"}, {0xe0, kTouchNoCode, 4, 5, "control"}, {0xe2, kTouchNoCode, 4, 5, "option"},
    {0xe3, kTouchNoCode, 4, 6, "command"}, {kTouchSpace, kTouchNoCode, 4, 19, "space"}, {0xe7, kTouchNoCode, 4, 5, "command"},
    {0x50, kTouchNoCode, 4, 4, "arrow.left"}, {kTouchUp, kTouchNoCode, 4, 4, "arrow.up"}, {0x51, kTouchNoCode, 4, 4, "arrow.down"},
    {kTouchRight, kTouchNoCode, 4, 4, "arrow.right"}, {kTouchHide, kTouchNoCode, 4, 4, "keyboard.chevron.compact.down"},
};
enum { kTouchKeyCount = sizeof(kTouchKeys) / sizeof(kTouchKeys[0]) };

static inline bool touch_is_symbol(unsigned key) {
    const uint8_t usage = kTouchKeys[key].usage;
    return usage >= kTouchGlobe || (usage >= kTouchRight && usage <= kTouchUp);
}

// What one window shows: the whole keyboard, or the half within reach of one thumb.
typedef enum { kTouchWhole, kTouchLeftHalf, kTouchRightHalf } TouchPart;
// The quarters of each row that are the left half's: 6|7, T|Y, G|H, B|N, and within the space bar, which both have.
static const uint8_t kTouchCut[kTouchRows] = {32, 30, 31, 33, 32};
// Where in a row the part begins, and how wide it is with its widest row.
static const uint8_t kTouchPartStart[] = {0, 0, 30}, kTouchPartQuarters[] = {kTouchRowQuarters, 33, 34};

// Letter keys are square, on a screen so wide that the keyboard would take more than two fifths of its height lower.
static inline float touch_height(float width, float screenHeight) {
    const float square = width * (4 * kTouchRows) / kTouchRowQuarters;
    return square < screenHeight * 0.4f ? square : screenHeight * 0.4f;
}

typedef struct {
    float x, y, w, h;
} TouchRect;

// From the top left corner of a part of that size; without width when the key is the other half's. The keys cover their row
// without a gap: a touch between two legends still counts.
static inline TouchRect touch_rect(unsigned key, TouchPart part, float width, float height) {
    const unsigned row = kTouchKeys[key].row, start = kTouchPartStart[part];
    const unsigned low = part == kTouchRightHalf ? kTouchCut[row] : 0u, high = part == kTouchLeftHalf ? kTouchCut[row] : 0u + kTouchRowQuarters;
    unsigned from = 0;
    for (unsigned i = key; i-- > 0 && kTouchKeys[i].row == row;) from += kTouchKeys[i].quarters;
    unsigned to = from + kTouchKeys[key].quarters;
    if (from < low) from = low;
    if (to > high) to = high;
    if (from >= to) from = to = start;
    const float x = width * (from - start) / kTouchPartQuarters[part], end = width * (to - start) / kTouchPartQuarters[part];
    const float y = height * row / kTouchRows, bottom = height * (row + 1) / kTouchRows;
    const TouchRect r = {x, y, end - x, bottom - y};
    return r;
}

// The key at a point, kTouchKeyCount where there is none.
static inline unsigned touch_hit(float x, float y, TouchPart part, float width, float height) {
    for (unsigned key = 0; key < kTouchKeyCount; ++key) {
        const TouchRect r = touch_rect(key, part, width, height);
        if (x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h) return key;
    }
    return kTouchKeyCount;
}

// The input report of kTouchDescriptor. A bit for each key: any number can be down, and none waits for another to lift.
typedef struct {
    uint8_t modifiers;  // from usage 0xe0
    uint8_t fn;         // bit 0
    uint8_t keys[11];   // from usage 0
} TouchReport;

static const uint8_t kTouchDescriptor[] = {
    0x05, 0x01,                    // Usage Page (Generic Desktop)
    0x09, 0x06,                    // Usage (Keyboard)
    0xa1, 0x01,                    // Collection (Application)
    0x15, 0x00, 0x25, 0x01,        //   Logical Minimum (0), Maximum (1)
    0x75, 0x01,                    //   Report Size (1)
    0x05, 0x07,                    //   Usage Page (Keyboard/Keypad)
    0x19, 0xe0, 0x29, 0xe7,        //   Usage Minimum (Left Control), Maximum (Right GUI)
    0x95, 0x08, 0x81, 0x02,        //   Report Count (8), Input (Data, Variable, Absolute)
    0x06, 0xff, 0x00, 0x09, 0x03,  //   Usage Page (Apple Vendor Top Case), Usage (Keyboard Fn): the Globe key
    0x95, 0x01, 0x81, 0x02,        //   Report Count (1), Input (Data, Variable, Absolute)
    0x95, 0x07, 0x81, 0x01,        //   Report Count (7), Input (Constant)
    0x05, 0x07,                    //   Usage Page (Keyboard/Keypad)
    0x19, 0x00, 0x29, 0x57,        //   Usage Minimum (0), Maximum (0x57)
    0x95, 0x58, 0x81, 0x02,        //   Report Count (88), Input (Data, Variable, Absolute)
    0x05, 0x08, 0x09, 0x02,        //   Usage Page (LEDs), Usage (Caps Lock)
    0x95, 0x01, 0x91, 0x02,        //   Report Count (1), Output (Data, Variable, Absolute)
    0x95, 0x07, 0x91, 0x01,        //   Report Count (7), Output (Constant)
    0xc0,                          // End Collection
};

// What the fingers hold. A modifier tapped stays down for the next key: until that key lifts or another one goes down.
typedef struct {
    TouchReport now;
    uint8_t fingers[kTouchKeyCount];
    uint8_t latched;  // modifiers tapped, kept down for the next key
    uint8_t spent;    // modifiers that do not latch when they lift: a key went down with them, or this tap ended a latch
    uint8_t taken;    // 1 + the key the latched modifiers went down with
} TouchState;

// The reports of one touch, in order: a modifier and a key never change in the same one.
typedef struct {
    TouchReport report[3];
    unsigned count;
} TouchReports;

static inline uint8_t touch_modifier(unsigned key) {
    const uint8_t usage = kTouchKeys[key].usage;
    return usage >= kTouchModifiers && usage < kTouchModifiers + 8 ? (uint8_t)(1u << (usage - kTouchModifiers)) : 0;
}

static inline void touch_set(TouchState *s, uint8_t *byte, uint8_t bits, bool on, TouchReports *out) {
    const uint8_t value = on ? *byte | bits : *byte & ~bits;
    if (value == *byte) return;
    *byte = value;
    out->report[out->count++] = s->now;
}

static inline void touch_set_key(TouchState *s, unsigned key, bool on, TouchReports *out) {
    const uint8_t usage = kTouchKeys[key].usage;
    if (usage == kTouchGlobe) touch_set(s, &s->now.fn, 1, on, out);
    else touch_set(s, &s->now.keys[usage / 8], (uint8_t)(1u << usage % 8), on, out);
}

static inline void touch_unlatch(TouchState *s, TouchReports *out) {
    const uint8_t latched = s->latched;
    s->latched = s->taken = 0;
    touch_set(s, &s->now.modifiers, latched, false, out);
}

static inline TouchReports touch_down(TouchState *s, unsigned key) {
    TouchReports out = {{{0, 0, {0}}}, 0};
    const uint8_t modifier = touch_modifier(key), usage = kTouchKeys[key].usage;
    const bool again = s->fingers[key]++ > 0;
    if (s->taken) touch_unlatch(s, &out);
    if (modifier) {
        if (again) return out;
        if (s->latched & modifier) {
            s->spent |= modifier;
            // A second press to the system as well: it counts them (Control twice for Dictation).
            touch_set(s, &s->now.modifiers, modifier, false, &out);
        } else {
            s->spent &= ~modifier;
        }
        s->latched &= ~modifier;
        touch_set(s, &s->now.modifiers, modifier, true, &out);
        return out;
    }
    // A second finger on the key types it again.
    if (again) touch_set_key(s, key, false, &out);
    s->spent |= s->now.modifiers;
    if (s->latched && usage != kTouchGlobe && usage != kTouchCapsLock) s->taken = (uint8_t)(key + 1);
    touch_set_key(s, key, true, &out);
    return out;
}

// TAPPED: the finger was on the key for a tap, not to hold it.
static inline TouchReports touch_up(TouchState *s, unsigned key, bool tapped) {
    TouchReports out = {{{0, 0, {0}}}, 0};
    const uint8_t modifier = touch_modifier(key);
    if (!s->fingers[key] || --s->fingers[key]) return out;
    if (!modifier) {
        touch_set_key(s, key, false, &out);
        if (s->taken == key + 1) touch_unlatch(s, &out);
    } else if (tapped && !(s->spent & modifier)) {
        s->latched |= modifier;
    } else {
        touch_set(s, &s->now.modifiers, modifier, false, &out);
    }
    return out;
}

// A shortcut: the modifiers down, the key down and up, the modifiers up.
static inline void touch_shortcut(uint8_t modifiers, uint8_t usage, TouchReport out[4]) {
    memset(out, 0, 4 * sizeof(out[0]));
    out[0].modifiers = out[1].modifiers = out[2].modifiers = modifiers;
    out[1].keys[usage / 8] = (uint8_t)(1u << usage % 8);
}

// Every key up, whatever still touches them.
static inline TouchReports touch_release(TouchState *s) {
    TouchReports out = {{{0, 0, {0}}}, 0};
    const TouchReport none = {0, 0, {0}};
    out.count = memcmp(&s->now, &none, sizeof(none)) != 0;
    memset(s, 0, sizeof(*s));
    return out;
}

#ifdef __cplusplus
}
#endif
