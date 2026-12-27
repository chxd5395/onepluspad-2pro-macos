// SPDX-License-Identifier: BSD-2-Clause-Patent
// erhai-osk decides which on-screen keyboard there is, by the rules of OskPolicy.h: none beside the magnetic cover or an external
// keyboard, else ErhaiTouchKeyboard, and the system's Accessibility Keyboard at the login window, on the lock screen and when
// ErhaiTouchKeyboard does not start or dies. The system starts an input method when a text first has the focus, so the daemon starts it.
//
// Runs in both LoginWindow and Aqua sessions via org.erhai.osk.plist. Event-driven, with zero polling:
//   - ErhaiKeyboard's "erhai-keyboard-in-use" property (kIOMessageServicePropertyChange)
//   - IOHIDDevice arrival/termination: external keyboards (PrimaryUsage 0x01/0x06) and ErhaiTouchKeyboard's
//   - Universal Access's Assistive Control settings change, also posted when the user closes the keyboard
//   - The screen locking and unlocking
//
// Diagnostics:
//   erhai-osk --probe | --once | --stderr
#import <AppKit/AppKit.h>
#import <Carbon/Carbon.h>
#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/IOMessage.h>
#include <IOKit/hid/IOHIDKeys.h>
#include <IOKit/hid/IOHIDUsageTables.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <os/log.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "OskPolicy.h"
#include "Sm8750BoardServices.h"

_Static_assert(ERHAI_OSK_HID_PAGE_GENERIC_DESKTOP == kHIDPage_GenericDesktop &&
                   ERHAI_OSK_HID_USAGE_GD_KEYBOARD == kHIDUsage_GD_Keyboard,
               "OskPolicy.h HID keyboard usage constants must match IOHIDUsageTables.h");

#define APP_ID "org.erhai.osk"
#define COVER_SERVICE SM8750_KEYBOARD_SERVICE
#define COVER_IN_USE_KEY "erhai-keyboard-in-use"
// Posted to the distributed center by UAVirtualKeyboardSetEnabled (UniversalAccessCore) after it writes the setting,
// with the poster's pid in userInfo (libUAPreferences UAPreferencesSendNotification).
#define UA_DOMAIN CFSTR("com.apple.universalaccess")
#define UA_CHANGED CFSTR("UniversalAccessDomainAssistiveControlSettingsDidChangeNotification")

// Exported by HIToolbox. TISEnableInputSource asks the user for an input method that is not the system's; option 2 enables it
// directly (macOS 27.3, TSMEnableInputSourceWithOptions).
extern OSStatus TISEnableInputSourceWithOptions(TISInputSourceRef source, uint32_t options);

typedef Boolean (*UABoolGetFn)(void);
typedef void (*UAVirtualKeyboardSetFn)(Boolean enabled,
                                       Boolean dwell,
                                       Boolean startStopAssistiveControl,
                                       Boolean startStopDwell);

typedef struct {
    bool ready;
    const char *library;
    UABoolGetFn isEnabled;
    UAVirtualKeyboardSetFn setEnabled;
    UABoolGetFn switchControlEnabled;
    char error[160];
} UaBackend;

typedef struct {
    uint64_t regId;
    uint32_t vendorId;
    uint32_t productId;
    uint32_t primaryUsagePage;
    uint32_t primaryUsage;
    char ioClass[128];
    char transport[64];
    char product[128];
    char serial[16];
} ExternalKeyboard;

static os_log_t gLog;
static bool gStderr = false;
static bool gRunning = false;
static UaBackend gUa;
static enum ErhaiOskState gSystemWanted = ERHAI_OSK_LEAVE;

static IONotificationPortRef gPort = NULL;
static io_iterator_t gCoverMatchIter = 0;
static io_service_t gCoverService = 0;
static io_object_t gCoverInterest = 0;
static bool gCoverInUse = false, gCoverKnown = false;

static io_iterator_t gHidMatchIter = 0;
static io_iterator_t gHidTermIter = 0;
enum { kMaxExternalKeyboards = 32 };
static ExternalKeyboard gExternals[kMaxExternalKeyboards];
static unsigned gExternalCount = 0;
static enum ErhaiTouchKeyboard gTouchKeyboard = ERHAI_TOUCH_ABSENT;
static uint64_t gTouchDevice = 0;  // registry ID of its HID device
static bool gLocked = false;

static void note(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void note(const char *fmt, ...) {
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (gLog) os_log(gLog, "%{public}s", line);
    if (gStderr) fprintf(stderr, "erhai-osk: %s\n", line);
}

static bool loadUaBackend(void) {
    static const char *const kLibs[] = {
        "/System/Library/PrivateFrameworks/UniversalAccess.framework/Frameworks/UniversalAccessCore.framework/UniversalAccessCore",
        "/System/Library/PrivateFrameworks/UniversalAccess.framework/UniversalAccess",
        "/usr/lib/libUniversalAccess.dylib",
    };
    memset(&gUa, 0, sizeof(gUa));
    for (size_t i = 0; i < sizeof(kLibs) / sizeof(kLibs[0]); ++i) {
        void *handle = dlopen(kLibs[i], RTLD_LAZY | RTLD_LOCAL);
        if (!handle) continue;
        UABoolGetFn isEn = (UABoolGetFn)dlsym(handle, "UAVirtualKeyboardIsEnabled");
        UAVirtualKeyboardSetFn setEn = (UAVirtualKeyboardSetFn)dlsym(handle, "UAVirtualKeyboardSetEnabled");
        if (!isEn || !setEn) continue;
        gUa.ready = true;
        gUa.library = kLibs[i];
        gUa.isEnabled = isEn;
        gUa.setEnabled = setEn;
        gUa.switchControlEnabled = (UABoolGetFn)dlsym(handle, "UASwitchControlIsEnabled");
        return true;
    }
    snprintf(gUa.error, sizeof(gUa.error),
             "UniversalAccessCore symbols UAVirtualKeyboardIsEnabled/SetEnabled unavailable");
    return false;
}

// launchd runs an agent of the login window as root and one of a desktop as its user.
static bool atLoginWindow(void) { return geteuid() == 0; }

static bool readBoolProperty(io_service_t service, CFStringRef key, bool *out) {
    if (!service) return false;
    CFTypeRef v = IORegistryEntryCreateCFProperty(service, key, kCFAllocatorDefault, 0);
    bool ok = false;
    if (v) {
        if (CFGetTypeID(v) == CFBooleanGetTypeID()) {
            *out = CFBooleanGetValue((CFBooleanRef)v) != false;
            ok = true;
        } else if (CFGetTypeID(v) == CFNumberGetTypeID()) {
            long n = 0;
            if (CFNumberGetValue((CFNumberRef)v, kCFNumberLongType, &n)) {
                *out = (n != 0);
                ok = true;
            }
        }
        CFRelease(v);
    }
    return ok;
}

static bool readUint32Property(io_service_t service, CFStringRef key, uint32_t *out) {
    if (!service) return false;
    CFTypeRef v = IORegistryEntryCreateCFProperty(service, key, kCFAllocatorDefault, 0);
    bool ok = false;
    if (v) {
        if (CFGetTypeID(v) == CFNumberGetTypeID()) {
            long long n = 0;
            if (CFNumberGetValue((CFNumberRef)v, kCFNumberLongLongType, &n) && n >= 0) {
                *out = (uint32_t)n;
                ok = true;
            }
        }
        CFRelease(v);
    }
    return ok;
}

static void readStringProperty(io_service_t service, CFStringRef key, bool searchParents, char *out, size_t cap) {
    if (!cap) return;
    out[0] = '\0';
    if (!service) return;
    CFTypeRef v = searchParents
        ? IORegistryEntrySearchCFProperty(service, kIOServicePlane, key, kCFAllocatorDefault,
                                          kIORegistryIterateRecursively | kIORegistryIterateParents)
        : IORegistryEntryCreateCFProperty(service, key, kCFAllocatorDefault, 0);
    if (v) {
        if (CFGetTypeID(v) == CFStringGetTypeID()) {
            CFStringGetCString((CFStringRef)v, out, (CFIndex)cap, kCFStringEncodingUTF8);
        }
        CFRelease(v);
    }
}

static void hidInspectUsages(io_service_t service,
                             uint32_t *primaryPage,
                             uint32_t *primaryUsage,
                             bool *hasKeyboard) {
    *primaryPage = 0;
    *primaryUsage = 0;
    readUint32Property(service, CFSTR(kIOHIDPrimaryUsagePageKey), primaryPage);
    readUint32Property(service, CFSTR(kIOHIDPrimaryUsageKey), primaryUsage);
    if (!hasKeyboard) return;
    *hasKeyboard = (*primaryPage == kHIDPage_GenericDesktop && *primaryUsage == kHIDUsage_GD_Keyboard);
    if (*hasKeyboard) return;

    CFTypeRef pairs = IORegistryEntryCreateCFProperty(service, CFSTR(kIOHIDDeviceUsagePairsKey), kCFAllocatorDefault, 0);
    if (!pairs) return;
    if (CFGetTypeID(pairs) == CFArrayGetTypeID()) {
        CFArrayRef arr = (CFArrayRef)pairs;
        CFIndex count = CFArrayGetCount(arr);
        for (CFIndex i = 0; i < count; ++i) {
            CFTypeRef item = CFArrayGetValueAtIndex(arr, i);
            if (!item || CFGetTypeID(item) != CFDictionaryGetTypeID()) continue;
            CFDictionaryRef dict = (CFDictionaryRef)item;
            CFTypeRef p = CFDictionaryGetValue(dict, CFSTR(kIOHIDDeviceUsagePageKey));
            CFTypeRef u = CFDictionaryGetValue(dict, CFSTR(kIOHIDDeviceUsageKey));
            long pv = -1, uv = -1;
            if (p && u &&
                CFGetTypeID(p) == CFNumberGetTypeID() &&
                CFGetTypeID(u) == CFNumberGetTypeID() &&
                CFNumberGetValue((CFNumberRef)p, kCFNumberLongType, &pv) &&
                CFNumberGetValue((CFNumberRef)u, kCFNumberLongType, &uv) &&
                pv == kHIDPage_GenericDesktop && uv == kHIDUsage_GD_Keyboard) {
                *hasKeyboard = true;
                break;
            }
        }
    }
    CFRelease(pairs);
}

static void inspectHidDevice(io_service_t service, ExternalKeyboard *info, bool *hasUsage, bool *isExternal) {
    memset(info, 0, sizeof(*info));
    IORegistryEntryGetRegistryEntryID(service, &info->regId);
    io_name_t cls = {};
    if (IOObjectGetClass(service, cls) == KERN_SUCCESS) {
        strlcpy(info->ioClass, cls, sizeof(info->ioClass));
    }
    readUint32Property(service, CFSTR(kIOHIDVendorIDKey), &info->vendorId);
    readUint32Property(service, CFSTR(kIOHIDProductIDKey), &info->productId);
    readStringProperty(service, CFSTR(kIOHIDTransportKey), true, info->transport, sizeof(info->transport));
    readStringProperty(service, CFSTR(kIOHIDProductKey), false, info->product, sizeof(info->product));
    readStringProperty(service, CFSTR(kIOHIDSerialNumberKey), false, info->serial, sizeof(info->serial));
    hidInspectUsages(service, &info->primaryUsagePage, &info->primaryUsage, hasUsage);
    bool builtIn = false;
    readBoolProperty(service, CFSTR(kIOHIDBuiltInKey), &builtIn);
    CFTypeRef descriptor = IORegistryEntryCreateCFProperty(service, CFSTR(kIOHIDReportDescriptorKey), kCFAllocatorDefault, 0);
    const bool typesLetters = descriptor && CFGetTypeID(descriptor) == CFDataGetTypeID() &&
        erhai_osk_types_letters(CFDataGetBytePtr(descriptor), (size_t)CFDataGetLength(descriptor));
    if (descriptor) CFRelease(descriptor);
    *isExternal = erhai_osk_is_external_keyboard(builtIn,
                                                 info->vendorId,
                                                 info->productId,
                                                 info->transport,
                                                 info->primaryUsagePage,
                                                 info->primaryUsage,
                                                 typesLetters);
}

// The one of this login session.
static bool isTouchKeyboard(const ExternalKeyboard *info) {
    char user[16];
    snprintf(user, sizeof(user), "%u", getuid());
    return strcmp(info->product, TOUCH_KEYBOARD_PRODUCT) == 0 && strcmp(info->serial, user) == 0;
}

static bool addExternalKeyboard(const ExternalKeyboard *info) {
    for (unsigned i = 0; i < gExternalCount; ++i) {
        if (gExternals[i].regId == info->regId) return false;
    }
    if (gExternalCount >= kMaxExternalKeyboards) {
        note("external keyboard table full (%u), ignoring %#llx", gExternalCount, (unsigned long long)info->regId);
        return false;
    }
    gExternals[gExternalCount++] = *info;
    return true;
}

static bool removeExternalKeyboard(uint64_t regId, ExternalKeyboard *removed) {
    for (unsigned i = 0; i < gExternalCount; ++i) {
        if (gExternals[i].regId == regId) {
            if (removed) *removed = gExternals[i];
            gExternals[i] = gExternals[--gExternalCount];
            return true;
        }
    }
    return false;
}

static void refreshCoverInUse(void) {
    gCoverInUse = false;
    if (readBoolProperty(gCoverService, CFSTR(COVER_IN_USE_KEY), &gCoverInUse)) gCoverKnown = true;
}

static ErhaiOskFacts facts(void) {
    return (ErhaiOskFacts){
        .switchControl = gUa.switchControlEnabled && gUa.switchControlEnabled(),
        .keyboard = gCoverInUse || gExternalCount > 0,
        .coverUnknown = !gCoverKnown,
        .loginOrLocked = gLocked || atLoginWindow(),
        .touchKeyboard = gTouchKeyboard,
    };
}

static const char *stateName(enum ErhaiOskState state) {
    return state == ERHAI_OSK_ON ? "on" : state == ERHAI_OSK_OFF ? "off" : "leave";
}

static void reconcile(const char *trigger);

static void touchKeyboardFailed(const char *trigger) {
    gTouchKeyboard = ERHAI_TOUCH_FAILED;
    reconcile(trigger);
}

static void startTouchKeyboard(void) {
    NSWorkspaceOpenConfiguration *how = [NSWorkspaceOpenConfiguration configuration];
    how.activates = how.addsToRecentItems = NO;
    [NSWorkspace.sharedWorkspace openApplicationAtURL:[NSURL fileURLWithPath:@TOUCH_KEYBOARD_APP] configuration:how
        completionHandler:^(NSRunningApplication *app, NSError *error) {
            if (error) note("starting %s: %s", TOUCH_KEYBOARD_APP, error.description.UTF8String);
            dispatch_async(dispatch_get_main_queue(), ^{
                if (error) return touchKeyboardFailed("not-started");
                static dispatch_source_t exits;
                exits = dispatch_source_create(DISPATCH_SOURCE_TYPE_PROC, app.processIdentifier, DISPATCH_PROC_EXIT, dispatch_get_main_queue());
                dispatch_source_set_event_handler(exits, ^{
                    dispatch_source_cancel(exits);
                    if (gTouchKeyboard == ERHAI_TOUCH_STARTING) touchKeyboardFailed("exited");
                });
                dispatch_activate(exits);
            });
        }];
}

static void setTouchKeyboard(bool on) {
    NSDictionary *ours = @{(__bridge id)kTISPropertyBundleID: @TOUCH_KEYBOARD_ID};
    NSArray *sources = CFBridgingRelease(TISCreateInputSourceList((__bridge CFDictionaryRef)ours, true));
    if (!sources.count && on) {
        const OSStatus error = TISRegisterInputSource((__bridge CFURLRef)[NSURL fileURLWithPath:@TOUCH_KEYBOARD_APP]);
        if (error) note("registering %s: %d", TOUCH_KEYBOARD_APP, (int)error);
        sources = CFBridgingRelease(TISCreateInputSourceList((__bridge CFDictionaryRef)ours, true));
    }
    TISInputSourceRef source = (__bridge TISInputSourceRef)sources.firstObject;
    if (!source && on) gTouchKeyboard = ERHAI_TOUCH_FAILED;
    if (!source || CFBooleanGetValue(TISGetInputSourceProperty(source, kTISPropertyInputSourceIsSelected)) == on) return;
    OSStatus error = on ? TISEnableInputSourceWithOptions(source, 2) : TISDeselectInputSource(source);
    if (on && !error) error = TISSelectInputSource(source);
    note("touch keyboard %s: %d", on ? "on" : "off", (int)error);
    if (on && error) gTouchKeyboard = ERHAI_TOUCH_FAILED;
}

static void reconcile(const char *trigger) {
    if (!gUa.ready) return;
    const ErhaiOskFacts before = facts();
    const enum ErhaiOskState touch = erhai_osk_target(before).touch;
    if (touch != ERHAI_OSK_LEAVE) setTouchKeyboard(touch == ERHAI_OSK_ON);
    if (erhai_osk_starts_touch(&gTouchKeyboard, erhai_osk_wants_touch_app(before))) startTouchKeyboard();

    const ErhaiOskFacts now = facts();
    const ErhaiOskTarget target = erhai_osk_target(now);
    const bool enabled = gUa.isEnabled();
    if (!erhai_osk_switches(&gSystemWanted, target.system, enabled)) return;
    gUa.setEnabled(!enabled, false, true, true);
    note("trigger=%s keyboard=%d login-or-locked=%d touch-keyboard=%d -> system keyboard %s, enabled=%d->%d", trigger, now.keyboard,
         now.loginOrLocked, now.touchKeyboard == ERHAI_TOUCH_THERE, stateName(target.system), enabled, gUa.isEnabled());
}

static void coverInterestCallback(void *ctx, io_service_t service, natural_t messageType, void *argument) {
    (void)ctx;
    (void)service;
    (void)argument;
    if (messageType == kIOMessageServiceIsTerminated) {
        note("%s terminated", COVER_SERVICE);
        if (gCoverInterest) IOObjectRelease(gCoverInterest);
        if (gCoverService) IOObjectRelease(gCoverService);
        gCoverInterest = 0;
        gCoverService = 0;
        gCoverInUse = false;
        gCoverKnown = true;
        if (gRunning) reconcile("cover-terminated");
        return;
    }
    if (messageType == kIOMessageServicePropertyChange) {
        const bool prev = gCoverInUse;
        refreshCoverInUse();
        if (prev != gCoverInUse) {
            note("%s %s=%d", COVER_SERVICE, COVER_IN_USE_KEY, gCoverInUse ? 1 : 0);
        }
        if (gRunning) reconcile("cover-property");
    }
}

static void uaChangedCallback(CFNotificationCenterRef center, void *observer, CFNotificationName name,
                              const void *object, CFDictionaryRef userInfo) {
    (void)center;
    (void)observer;
    (void)name;
    (void)object;
    // Our own SHOW or HIDE is not a change by the user.
    CFNumberRef pid = userInfo ? CFDictionaryGetValue(userInfo, CFSTR("pid")) : NULL;
    int poster = 0;
    if (pid && CFGetTypeID(pid) == CFNumberGetTypeID() && CFNumberGetValue(pid, kCFNumberIntType, &poster) &&
        poster == getpid()) {
        return;
    }
    CFPreferencesAppSynchronize(UA_DOMAIN);
    if (gRunning) reconcile("ua-changed");
}

#define SCREEN_LOCKED CFSTR("com.apple.screenIsLocked")
#define SCREEN_UNLOCKED CFSTR("com.apple.screenIsUnlocked")

static void lockCallback(CFNotificationCenterRef center, void *observer, CFNotificationName name, const void *object,
                         CFDictionaryRef userInfo) {
    (void)center;
    (void)observer;
    (void)object;
    (void)userInfo;
    gLocked = CFEqual(name, SCREEN_LOCKED);
    reconcile(gLocked ? "locked" : "unlocked");
}

static void readLocked(void) {
    NSDictionary *session = CFBridgingRelease(CGSessionCopyCurrentDictionary());
    gLocked = [session[@"CGSSessionScreenIsLocked"] boolValue];
}

static void drainCoverIterator(io_iterator_t iterator, bool notifyReconcile) {
    bool foundNew = false;
    for (io_service_t s; (s = IOIteratorNext(iterator));) {
        if (gCoverService) {
            IOObjectRelease(s);
            continue;
        }
        gCoverService = s;
        IOServiceAddInterestNotification(gPort, s, kIOGeneralInterest, coverInterestCallback, NULL, &gCoverInterest);
        refreshCoverInUse();
        note("watching %s (%s=%d)", COVER_SERVICE, COVER_IN_USE_KEY, gCoverInUse ? 1 : 0);
        foundNew = true;
    }
    if (foundNew && notifyReconcile && gRunning) reconcile("cover-matched");
}

static void coverMatchedCallback(void *ctx, io_iterator_t iterator) {
    (void)ctx;
    drainCoverIterator(iterator, true);
}

static void drainHidMatched(io_iterator_t iterator, bool notifyReconcile) {
    bool changed = false;
    for (io_service_t s; (s = IOIteratorNext(iterator));) {
        ExternalKeyboard info;
        bool isExternal = false;
        inspectHidDevice(s, &info, NULL, &isExternal);
        IOObjectRelease(s);
        if (isTouchKeyboard(&info)) {
            gTouchDevice = info.regId;
            gTouchKeyboard = ERHAI_TOUCH_THERE;
            changed = true;
        }
        if (isExternal && addExternalKeyboard(&info)) {
            note("external keyboard added: reg=%#llx class=%s vid=%#06x pid=%#06x primary=%u/%u transport=%s product=%s (total=%u)",
                 (unsigned long long)info.regId, info.ioClass, info.vendorId, info.productId,
                 info.primaryUsagePage, info.primaryUsage,
                 info.transport[0] ? info.transport : "-", info.product[0] ? info.product : "-", gExternalCount);
            changed = true;
        }
    }
    if (changed && notifyReconcile && gRunning) reconcile("hid-added");
}

static void drainHidTerminated(io_iterator_t iterator, bool notifyReconcile) {
    bool changed = false;
    for (io_service_t s; (s = IOIteratorNext(iterator));) {
        uint64_t regId = 0;
        IORegistryEntryGetRegistryEntryID(s, &regId);
        IOObjectRelease(s);
        if (regId == gTouchDevice) {
            gTouchDevice = 0;
            gTouchKeyboard = ERHAI_TOUCH_FAILED;
            changed = true;
        }
        ExternalKeyboard removed;
        if (removeExternalKeyboard(regId, &removed)) {
            note("external keyboard removed: reg=%#llx class=%s vid=%#06x pid=%#06x (total=%u)",
                 (unsigned long long)removed.regId, removed.ioClass, removed.vendorId, removed.productId, gExternalCount);
            changed = true;
        }
    }
    if (changed && notifyReconcile && gRunning) reconcile("hid-removed");
}

static void hidMatchedCallback(void *ctx, io_iterator_t iterator) {
    (void)ctx;
    drainHidMatched(iterator, true);
}

static void hidTerminatedCallback(void *ctx, io_iterator_t iterator) {
    (void)ctx;
    drainHidTerminated(iterator, true);
}

static void scanSnapshot(bool verboseProbe) {
    gCoverInUse = false;
    gCoverKnown = true;
    gExternalCount = 0;
    gTouchKeyboard = ERHAI_TOUCH_FAILED;
    readLocked();

    io_service_t cover = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceNameMatching(COVER_SERVICE));
    bool coverFound = false;
    if (cover) {
        coverFound = true;
        readBoolProperty(cover, CFSTR(COVER_IN_USE_KEY), &gCoverInUse);
        IOObjectRelease(cover);
    }

    if (verboseProbe) {
        printf("erhai-osk --probe\n");
        printf("  session: %s\n", atLoginWindow() ? "loginwindow" : "aqua");
        printf("  backend: %s\n", gUa.ready ? gUa.library : gUa.error);
        if (gUa.ready) {
            printf("  osk: enabled=%d switch-control=%d\n",
                   gUa.isEnabled() ? 1 : 0,
                   (gUa.switchControlEnabled && gUa.switchControlEnabled()) ? 1 : 0);
        }
        printf("  cover: %s %s=%d\n", coverFound ? "found" : "absent", COVER_IN_USE_KEY, gCoverInUse ? 1 : 0);
        printf("  keyboard HID devices:\n");
    }

    io_iterator_t it = 0;
    if (IOServiceGetMatchingServices(kIOMainPortDefault, IOServiceMatching("IOHIDDevice"), &it) == KERN_SUCCESS) {
        for (io_service_t s; (s = IOIteratorNext(it));) {
            ExternalKeyboard info;
            bool hasUsage = false, isExternal = false;
            inspectHidDevice(s, &info, verboseProbe ? &hasUsage : NULL, &isExternal);
            IOObjectRelease(s);
            if (isExternal) addExternalKeyboard(&info);
            if (isTouchKeyboard(&info)) gTouchKeyboard = ERHAI_TOUCH_THERE;
            if (verboseProbe && hasUsage) {
                printf("    reg=%#llx class=%s vid=%#06x pid=%#06x primary=%u/%u transport=%s product=\"%s\" external=%s\n",
                       (unsigned long long)info.regId, info.ioClass, info.vendorId, info.productId,
                       info.primaryUsagePage, info.primaryUsage,
                       info.transport[0] ? info.transport : "-", info.product[0] ? info.product : "-",
                       isExternal ? "yes" : "no");
            }
        }
        IOObjectRelease(it);
    }

    if (verboseProbe) {
        const ErhaiOskFacts now = facts();
        const ErhaiOskTarget target = erhai_osk_target(now);
        printf("  external-keyboards: %u\n", gExternalCount);
        printf("  login-or-locked=%d touch-keyboard=%d\n", now.loginOrLocked, now.touchKeyboard == ERHAI_TOUCH_THERE);
        printf("  target: touch=%s system=%s\n", stateName(target.touch), stateName(target.system));
    }
}

int main(int argc, char **argv) {
    @autoreleasepool {
        bool doProbe = false, doOnce = false;
        for (int i = 1; i < argc; ++i) {
            if (strcmp(argv[i], "--probe") == 0) doProbe = true;
            else if (strcmp(argv[i], "--once") == 0) doOnce = true;
            else if (strcmp(argv[i], "--stderr") == 0) gStderr = true;
            else {
                fprintf(stderr, "usage: erhai-osk [--probe | --once] [--stderr]\n");
                return 2;
            }
        }

        gLog = os_log_create(APP_ID, "daemon");
        loadUaBackend();

        if (doProbe) {
            scanSnapshot(true);
            return gUa.ready ? 0 : 1;
        }

        if (!gUa.ready) {
            note("%s; exiting cleanly", gUa.error);
            return doOnce ? 1 : 0;
        }

        if (doOnce) {
            scanSnapshot(false);
            reconcile("startup");
            return 0;
        }

        gPort = IONotificationPortCreate(kIOMainPortDefault);
        if (!gPort) {
            note("IONotificationPortCreate failed");
            return 1;
        }
        IONotificationPortSetDispatchQueue(gPort, dispatch_get_main_queue());

        // Arm IOKit matching/termination watchers and drain initial iterators before reconciling.
        // Arm termination before first-match so a device removed during startup cannot be missed.
        if (IOServiceAddMatchingNotification(gPort, kIOTerminatedNotification,
                                             IOServiceMatching("IOHIDDevice"),
                                             hidTerminatedCallback, NULL, &gHidTermIter) == KERN_SUCCESS) {
            for (io_service_t s; (s = IOIteratorNext(gHidTermIter));) IOObjectRelease(s);
        }
        if (IOServiceAddMatchingNotification(gPort, kIOFirstMatchNotification,
                                             IOServiceNameMatching(COVER_SERVICE),
                                             coverMatchedCallback, NULL, &gCoverMatchIter) == KERN_SUCCESS) {
            drainCoverIterator(gCoverMatchIter, false);
        }
        if (IOServiceAddMatchingNotification(gPort, kIOFirstMatchNotification,
                                             IOServiceMatching("IOHIDDevice"),
                                             hidMatchedCallback, NULL, &gHidMatchIter) == KERN_SUCCESS) {
            drainHidMatched(gHidMatchIter, false);
        }

        CFNotificationCenterAddObserver(CFNotificationCenterGetDistributedCenter(), NULL, uaChangedCallback, UA_CHANGED,
                                        NULL, CFNotificationSuspensionBehaviorDeliverImmediately);
        // The state after the observers, so that no change falls between the two.
        CFNotificationCenterAddObserver(CFNotificationCenterGetDistributedCenter(), NULL, lockCallback, SCREEN_LOCKED,
                                        NULL, CFNotificationSuspensionBehaviorDeliverImmediately);
        CFNotificationCenterAddObserver(CFNotificationCenterGetDistributedCenter(), NULL, lockCallback, SCREEN_UNLOCKED,
                                        NULL, CFNotificationSuspensionBehaviorDeliverImmediately);
        readLocked();

        gRunning = true;
        note("started (session=%s cover=%s ext=%u touch-keyboard=%d locked=%d system-keyboard=%d)",
             atLoginWindow() ? "loginwindow" : "aqua", !gCoverKnown ? "unknown" : gCoverInUse ? "in-use" : "away", gExternalCount, gTouchKeyboard == ERHAI_TOUCH_THERE, gLocked, gUa.isEnabled());
        reconcile("startup");
        // ErhaiKeyboard takes at most 2.5 s to tell a silent cover from none (silentAt in CoverAttach.h). Without that driver there
        // still has to be a way to type.
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC), dispatch_get_main_queue(), ^{
            if (gCoverKnown) return;
            gCoverKnown = true;
            reconcile("no-answer-about-the-cover");
        });
        // The distributed center delivers on the main run loop, which also drains the main queue.
        CFRunLoopRun();
    }
    return 0;
}
