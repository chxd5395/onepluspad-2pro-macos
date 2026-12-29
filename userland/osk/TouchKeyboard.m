// SPDX-License-Identifier: BSD-2-Clause-Patent
// The on-screen keyboard, one in each login session and one at the login window, started by launchd. It types as a HID keyboard.
// On a desktop it is an input method of the palette kind as well, which works beside the user's own and hears whenever the focus
// enters or leaves a client. Whether there is a real keyboard, or a locked screen, is erhai-osk's business: it sets the mode.
#import <AppKit/AppKit.h>
#import <Carbon/Carbon.h>
#import <InputMethodKit/InputMethodKit.h>
#import <IOKit/hid/IOHIDKeys.h>
#import <IOKit/hidsystem/IOHIDUserDevice.h>
#import <QuartzCore/QuartzCore.h>
#include <fcntl.h>
#include <mach/mach_time.h>
#include <notify.h>
#include "OskPolicy.h"
#import "ScreenshotKeys.h"
#include "TouchKeys.h"

// From one field to the next the focus leaves and enters, up to 0.26 s apart on this tablet: the keyboard waits that long to lower.
static const NSTimeInterval kNextField = 0.3;
// The system ignores a caps lock shorter than 75 ms (IOHIDFamily IOHIDKeyboardFilter.mm, kCapsLockDelayMS).
static const NSTimeInterval kCapsLockHold = 0.1;

@interface NSEvent (ErhaiTouchKeyboard)
// Tells when a finger comes down in another process.
+ (id)addBackgroundTouchMonitorWithHandler:(void (^)(void))handler;
@end

// Exported by HIToolbox. TISEnableInputSource asks the user for an input method that is not the system's; option 2 enables it
// directly (macOS 27.3, TSMEnableInputSourceWithOptions).
extern OSStatus TISEnableInputSourceWithOptions(TISInputSourceRef source, uint32_t options);

// SkyLight's.
extern int SLSMainConnectionID(void);
extern uint64_t SLSSpaceCreate(int connection, int one, int zero);
extern CGError SLSSpaceSetAbsoluteLevel(int connection, uint64_t space, int level);
extern CGError SLSShowSpaces(int connection, CFArrayRef spaces);
extern CGError SLSSpaceAddWindowsAndRemoveFromSpaces(int connection, uint64_t space, CFArrayRef windows, int kinds);

// The lock screen is in a space at absolute level 300 (loginwindow, kSLSSpaceAbsoluteLevelScreenLock), before every window of
// the desktop's, whatever that window's own level.
static void putAboveLockScreen(NSArray<NSWindow *> *windows) {
    const int connection = SLSMainConnectionID();
    const uint64_t space = SLSSpaceCreate(connection, 1, 0);
    SLSSpaceSetAbsoluteLevel(connection, space, 400);
    SLSShowSpaces(connection, (__bridge CFArrayRef)@[@(space)]);
    SLSSpaceAddWindowsAndRemoveFromSpaces(connection, space, (__bridge CFArrayRef)[windows valueForKey:@"windowNumber"], 7);
}

static OSStatus selectAsInputMethod(void) {
    CFDictionaryRef ours = (__bridge CFDictionaryRef)@{(__bridge id)kTISPropertyBundleID: @TOUCH_KEYBOARD_ID};
    NSArray *sources = CFBridgingRelease(TISCreateInputSourceList(ours, true));
    if (!sources.count) {
        TISRegisterInputSource((__bridge CFURLRef)[NSURL fileURLWithPath:@TOUCH_KEYBOARD_APP]);
        sources = CFBridgingRelease(TISCreateInputSourceList(ours, true));
    }
    TISInputSourceRef source = (__bridge TISInputSourceRef)sources.firstObject;
    const OSStatus error = source ? TISEnableInputSourceWithOptions(source, 2) : paramErr;
    return error ? error : TISSelectInputSource(source);
}

// What each key says on the current keyboard layout, with these modifiers of HIToolbox down.
static NSArray<NSString *> *legendsWith(UInt32 modifiers) {
    TISInputSourceRef source = TISCopyCurrentKeyboardLayoutInputSource();
    CFDataRef layout = TISGetInputSourceProperty(source, kTISPropertyUnicodeKeyLayoutData);
    NSMutableArray *legends = [NSMutableArray new];
    for (unsigned key = 0; key < kTouchKeyCount; ++key) {
        UniChar text[4];
        UniCharCount length = 0;
        UInt32 dead = 0;
        if (layout && kTouchKeys[key].mac != kTouchNoCode)
            UCKeyTranslate((const UCKeyboardLayout *)CFDataGetBytePtr(layout), kTouchKeys[key].mac, kUCKeyActionDown, modifiers >> 8,
                           LMGetKbdType(), kUCKeyTranslateNoDeadKeysMask, &dead, 4, &length, text);
        [legends addObject:kTouchKeys[key].name ? @(kTouchKeys[key].name) : [NSString stringWithCharacters:text length:length]];
    }
    CFRelease(source);
    return legends;
}

@interface KeyView : NSView
@property TouchPart part;
- (void)touches:(NSEvent *)event;
- (void)forgetFingers;
@end

@interface KeyTouches : NSGestureRecognizer
@end

@interface Keyboard : NSObject <CAAnimationDelegate>
- (void)press:(unsigned)key at:(NSTimeInterval)time;
- (void)lift:(unsigned)key at:(NSTimeInterval)time;
- (void)enter:(id)controller client:(id<IMKTextInput>)client;
- (void)leave:(id)controller;
- (BOOL)isOn:(unsigned)key;
- (NSString *)legend:(unsigned)key;
@end

static Keyboard *keyboard;

@interface TouchKeyboardController : IMKInputController
@end

@implementation TouchKeyboardController
- (void)activateServer:(id)sender {
    [keyboard enter:self client:sender];
}

- (void)deactivateServer:(id)sender {
    (void)sender;
    [keyboard leave:self];
}
@end

// AppKit gives a finger to gesture recognizers only, and to a view without one the clicks it makes of it.
@implementation KeyTouches
- (void)touchesBeganWithEvent:(NSEvent *)event {
    [(KeyView *)self.view touches:event];
    if (self.state == NSGestureRecognizerStatePossible) self.state = NSGestureRecognizerStateBegan;
}

- (void)touchesEndedWithEvent:(NSEvent *)event {
    [(KeyView *)self.view touches:event];
    if (![event touchesMatchingPhase:NSTouchPhaseTouching inView:self.view].count) self.state = NSGestureRecognizerStateEnded;
}

- (void)touchesCancelledWithEvent:(NSEvent *)event {
    [self touchesEndedWithEvent:event];
}
@end

@implementation KeyView {
    NSMutableDictionary<id<NSCopying>, NSNumber *> *fingers;  // the key under each
    NSEvent *seen;
}

- (instancetype)initWithFrame:(NSRect)frame {
    self = [super initWithFrame:frame];
    fingers = [NSMutableDictionary new];
    self.wantsLayer = YES;
    KeyTouches *touches = [[KeyTouches alloc] initWithTarget:nil action:nil];
    touches.allowedTouchTypes = NSTouchTypeMaskDirect;
    [self addGestureRecognizer:touches];
    self.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    return self;
}

- (BOOL)isFlipped {
    return YES;
}

- (void)forgetFingers {
    [fingers removeAllObjects];
}

- (void)lift:(id<NSCopying>)finger at:(NSTimeInterval)time {
    NSNumber *key = fingers[finger];
    if (!key) return;
    [fingers removeObjectForKey:finger];
    [keyboard lift:key.unsignedIntValue at:time];
}

- (void)press:(id<NSCopying>)finger point:(NSPoint)p at:(NSTimeInterval)time {
    const NSSize size = self.bounds.size;
    const unsigned key = touch_hit((float)p.x, (float)p.y, self.part, (float)size.width, (float)size.height);
    [self lift:finger at:time];
    if (key == kTouchKeyCount) return;
    fingers[finger] = @(key);
    [keyboard press:key at:time];
}

// One event can carry a finger that lifts and one that lands, and then comes twice.
- (void)touches:(NSEvent *)event {
    if (event == seen) return;
    seen = event;
    for (NSTouch *t in [event touchesMatchingPhase:NSTouchPhaseEnded | NSTouchPhaseCancelled inView:self])
        [self lift:(id<NSCopying>)t.identity at:event.timestamp];
    for (NSTouch *t in [event touchesMatchingPhase:NSTouchPhaseBegan inView:self])
        [self press:(id<NSCopying>)t.identity point:[t locationInView:self] at:event.timestamp];
}

- (BOOL)acceptsFirstMouse:(NSEvent *)event {
    (void)event;
    return YES;
}

// A pen comes as a mouse, and a mouse may type as well.
- (void)mouseDown:(NSEvent *)event {
    [self press:@"mouse" point:[self convertPoint:event.locationInWindow fromView:nil] at:event.timestamp];
}

- (void)mouseUp:(NSEvent *)event {
    [self lift:@"mouse" at:event.timestamp];
}

- (void)drawRect:(NSRect)dirty {
    const float width = (float)self.bounds.size.width, height = (float)self.bounds.size.height;
    const CGFloat unit = height / kTouchRows;
    [NSColor.unemphasizedSelectedContentBackgroundColor setFill];
    NSRectFill(dirty);
    for (unsigned key = 0; key < kTouchKeyCount; ++key) {
        const TouchRect r = touch_rect(key, self.part, width, height);
        if (!r.w) continue;
        const NSRect cap = NSInsetRect(NSMakeRect(r.x, r.y, r.w, r.h), unit * 0.05, unit * 0.05);
        if (!NSIntersectsRect(cap, dirty)) continue;
        const BOOL on = [keyboard isOn:key];
        [on ? NSColor.controlAccentColor : NSColor.controlColor setFill];
        [[NSBezierPath bezierPathWithRoundedRect:cap xRadius:unit * 0.12 yRadius:unit * 0.12] fill];
        if (kTouchKeys[key].usage == kTouchSpace) continue;

        NSColor *ink = on ? NSColor.alternateSelectedControlTextColor : NSColor.controlTextColor;
        const CGFloat size = unit * (kTouchKeys[key].name ? 0.24 : 0.4);
        if (touch_is_symbol(key)) {
            NSImageSymbolConfiguration *look = [[NSImageSymbolConfiguration configurationWithPointSize:size weight:NSFontWeightRegular]
                configurationByApplyingConfiguration:[NSImageSymbolConfiguration configurationWithHierarchicalColor:ink]];
            NSImage *image = [[NSImage imageWithSystemSymbolName:[keyboard legend:key] accessibilityDescription:nil]
                imageWithSymbolConfiguration:look];
            const NSSize extent = image.size;
            [image drawInRect:NSMakeRect(NSMidX(cap) - extent.width / 2, NSMidY(cap) - extent.height / 2, extent.width, extent.height)
                     fromRect:NSZeroRect operation:NSCompositingOperationSourceOver fraction:1 respectFlipped:YES hints:nil];
        } else {
            NSDictionary *look = @{NSFontAttributeName: [NSFont systemFontOfSize:size], NSForegroundColorAttributeName: ink};
            const NSSize extent = [[keyboard legend:key] sizeWithAttributes:look];
            [[keyboard legend:key] drawAtPoint:NSMakePoint(NSMidX(cap) - extent.width / 2, NSMidY(cap) - extent.height / 2)
                                withAttributes:look];
        }
    }
}
@end

@implementation Keyboard {
    IMKServer *server;
    IOHIDUserDeviceRef device;
    id fingers, mice;  // the monitors of presses in other applications
    int modeToken, seenToken;
    TouchState state;
    NSTimeInterval since[kTouchKeyCount];
    BOOL capsLock;
    NSArray<NSString *> *legends;

    NSStatusItem *item;
    // The whole keyboard or its left half, and the right half.
    NSArray<NSPanel *> *panels;
    NSArray<KeyView *> *views;
    BOOL split;  // wanted; in portrait it is whole all the same
    BOOL shown, atTop;

    ErhaiOskRise rise;
    __weak id focus;  // the controller of the client that has it
    NSRect caret;     // where, empty when the client does not tell
    unsigned looks;   // still to come after a finger
}

- (instancetype)init {
    self = [super init];
    const BOOL desktop = getuid() != 0;  // launchd runs the login window's as root
    if (desktop) {
        server = [[IMKServer alloc] initWithName:@TOUCH_KEYBOARD_ID "_Connection" bundleIdentifier:@TOUCH_KEYBOARD_ID];
        const OSStatus error = selectAsInputMethod();
        if (error) {
            // Without a device erhai-osk takes the system's keyboard, and launchd tries again.
            NSLog(@"not an input method: %d", (int)error);
            exit(1);
        }
    }
    [self publish];
    panels = @[[self newPanel], [self newPanel]];
    views = @[panels[0].contentView.subviews[0], panels[1].contentView.subviews[0]];
    putAboveLockScreen(panels);
    split = [NSUserDefaults.standardUserDefaults boolForKey:@"split"];

    if (desktop) {
        NSString *name = [NSBundle.mainBundle objectForInfoDictionaryKey:@"CFBundleDisplayName"];
        item = [NSStatusBar.systemStatusBar statusItemWithLength:NSSquareStatusItemLength];
        item.button.image = [NSImage imageWithSystemSymbolName:@"keyboard" accessibilityDescription:name];
        item.button.toolTip = name;
        item.button.target = self;
        item.button.action = @selector(toggle);
    }

    [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(screenChanged)
                                               name:NSApplicationDidChangeScreenParametersNotification object:nil];
    NSNotificationCenter *workspace = NSWorkspace.sharedWorkspace.notificationCenter;
    [workspace addObserver:self selector:@selector(letGo) name:NSWorkspaceWillSleepNotification object:nil];
    [workspace addObserver:self selector:@selector(letGo) name:NSWorkspaceSessionDidResignActiveNotification object:nil];
    [workspace addObserver:self selector:@selector(tellSeen) name:NSWorkspaceScreensDidWakeNotification object:nil];
    // AppKit holds these back from an application that is not active, and this one never is.
    [NSDistributedNotificationCenter.defaultCenter addObserver:self selector:@selector(relabel)
                                                          name:(__bridge NSString *)kTISNotifySelectedKeyboardInputSourceChanged object:nil
                                            suspensionBehavior:NSNotificationSuspensionBehaviorDeliverImmediately];
    [self relabel];
    fingers = [NSEvent addBackgroundTouchMonitorWithHandler:^{ [self touchedElsewhere]; }];
    // A pen comes as a mouse. A press while the focus is being looked at is what an application makes of the finger.
    mice = [NSEvent addGlobalMonitorForEventsMatchingMask:NSEventMaskLeftMouseDown handler:^(NSEvent *event) {
        if (event.subtype == NSEventSubtypeTabletPoint) [self touchedElsewhere];
        else if (!self->looks) erhai_osk_pressed(&self->rise, true);
    }];
    if (desktop) watchScreenshotKeys(^{ [self takeScreenshot]; });
    notify_register_check([NSString stringWithFormat:@ERHAI_OSK_SEEN_FORMAT, getuid()].UTF8String, &seenToken);
    notify_register_dispatch([NSString stringWithFormat:@ERHAI_OSK_MODE_FORMAT, getuid()].UTF8String, &modeToken, dispatch_get_main_queue(), ^(int token) {
        (void)token;
        [self readMode];
    });
    [self readMode];
    return self;
}


- (NSPanel *)newPanel {
    NSPanel *panel = [[NSPanel alloc] initWithContentRect:NSZeroRect styleMask:NSWindowStyleMaskBorderless | NSWindowStyleMaskNonactivatingPanel
                                                  backing:NSBackingStoreBuffered defer:NO];
    panel.level = kCGAssistiveTechHighWindowLevel;
    panel.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorFullScreenAuxiliary |
                               NSWindowCollectionBehaviorStationary | NSWindowCollectionBehaviorIgnoresCycle;
    panel.hidesOnDeactivate = NO;
    panel.canBecomeVisibleWithoutLogin = YES;
    panel.animationBehavior = NSWindowAnimationBehaviorNone;
    panel.opaque = NO;
    panel.backgroundColor = NSColor.clearColor;
    panel.contentView.wantsLayer = YES;
    [panel.contentView addSubview:[[KeyView alloc] initWithFrame:panel.contentView.bounds]];
    return panel;
}

#pragma mark Keys

- (void)publish {
    NSDictionary *properties = @{
        @kIOHIDReportDescriptorKey: [NSData dataWithBytes:kTouchDescriptor length:sizeof(kTouchDescriptor)],
        @kIOHIDProductKey: @TOUCH_KEYBOARD_PRODUCT,
        // Every login session has a keyboard, and all of them see each other's.
        @kIOHIDSerialNumberKey: @(getuid()).stringValue,
        @kIOHIDBuiltInKey: @YES,
        // IOHIDEventDriver::parseKeyboardElement takes the Globe key only from a keyboard with this property.
        @"AppleVendorSupported": @YES,
    };
    device = IOHIDUserDeviceCreateWithProperties(NULL, (__bridge CFDictionaryRef)properties, IOHIDUserDeviceOptionsCreateOnActivate);
    if (!device) {
        NSLog(@"the system refused the HID keyboard");
        exit(1);
    }
    IOHIDUserDeviceRegisterSetReportBlock(device, ^(IOHIDReportType type, uint32_t identifier, const uint8_t *report, CFIndex length) {
        (void)type, (void)identifier;
        const BOOL lit = length > 0 && report[0] & 1;
        dispatch_async(dispatch_get_main_queue(), ^{
            self->capsLock = lit;
            [self relabel];
        });
        return kIOReturnSuccess;
    });
    // Not the main queue: the system waits for the answer to a report, and the main thread may be waiting for an application.
    IOHIDUserDeviceSetDispatchQueue(device, dispatch_queue_create(TOUCH_KEYBOARD_ID, DISPATCH_QUEUE_SERIAL));
    IOHIDUserDeviceActivate(device);
}

- (void)send:(TouchReports)out {
    for (unsigned i = 0; i < out.count; ++i)
        IOHIDUserDeviceHandleReportWithTimeStamp(device, mach_absolute_time(), (const uint8_t *)&out.report[i], sizeof(TouchReport));
}

- (void)press:(unsigned)key at:(NSTimeInterval)time {
    since[key] = time;
    if (kTouchKeys[key].usage == kTouchHide) return;
    const uint8_t before = state.now.modifiers;
    [self send:touch_down(&state, key)];
    [self redraw:key from:before];
}

- (void)lift:(unsigned)key at:(NSTimeInterval)time {
    const NSTimeInterval held = time - since[key];
    // The time after which AppKit's press gesture takes a press for more than a click.
    const BOOL tapped = held < NSEvent.doubleClickInterval;
    if (kTouchKeys[key].usage == kTouchHide) {
        if (tapped) {
            rise.up = false;
        } else {
            split = !split;
            [NSUserDefaults.standardUserDefaults setBool:split forKey:@"split"];
            [self letGo];
        }
        [self settleAfter:0];
        return;
    }
    if (kTouchKeys[key].usage == kTouchCapsLock && held < kCapsLockHold)
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)((kCapsLockHold - held) * NSEC_PER_SEC)), dispatch_get_main_queue(),
                       ^{ [self up:key tapped:tapped]; });
    else
        [self up:key tapped:tapped];
}

- (void)up:(unsigned)key tapped:(BOOL)tapped {
    const uint8_t before = state.now.modifiers;
    [self send:touch_up(&state, key, tapped)];
    [self redraw:key from:before];
}

// As a real keyboard would: what the shortcut does stays the user's to set.
- (void)takeScreenshot {
    NSDictionary *session = CFBridgingRelease(CGSessionCopyCurrentDictionary());
    if (!session || [session[@"CGSSessionScreenIsLocked"] boolValue]) return;  // there they are erhai-osk's
    [self letGo];
    TouchReport reports[4];
    touch_shortcut(0x0a, 0x20, reports);  // left Shift and Command, and 3
    for (unsigned i = 0; i < 4; ++i)
        IOHIDUserDeviceHandleReportWithTimeStamp(device, mach_absolute_time(), (const uint8_t *)&reports[i], sizeof(TouchReport));
}

- (void)letGo {
    for (KeyView *view in views) [view forgetFingers];
    [self send:touch_release(&state)];
    [self relabel];
}

- (void)redraw:(unsigned)key from:(uint8_t)modifiers {
    if (modifiers != state.now.modifiers) {
        [self relabel];
        return;
    }
    for (KeyView *view in views) {
        const TouchRect r = touch_rect(key, view.part, (float)view.bounds.size.width, (float)view.bounds.size.height);
        [view setNeedsDisplayInRect:NSMakeRect(r.x, r.y, r.w, r.h)];
    }
}

- (void)relabel {
    const uint8_t down = state.now.modifiers;
    // Bits 1 and 5, 2 and 6: the left and right shift and option.
    legends = legendsWith((down & 0x22 ? shiftKey : 0) | (down & 0x44 ? optionKey : 0) | (capsLock ? alphaLock : 0));
    for (KeyView *view in views) view.needsDisplay = YES;
}

- (BOOL)isOn:(unsigned)key {
    return state.fingers[key] || state.now.modifiers & touch_modifier(key) || (capsLock && kTouchKeys[key].usage == kTouchCapsLock);
}

- (NSString *)legend:(unsigned)key {
    return legends[key];
}

#pragma mark Coming and going

// AppKit looks for a new text field after an event of the application's queue, and what a finger does never passes through that:
// a web page, one view with many fields, would keep the focus change to itself until the next key. An event without a meaning, the
// one a script launches a running application with, makes AppKit look. A tap ends before the press gesture takes it for more than
// a click, most of them long before that.
- (void)touchedElsewhere {
    erhai_osk_pressed(&rise, false);
    if (rise.up != shown) [self settleAfter:0];
    if (rise.mode != ERHAI_OSK_AUTO) return;
    IMKInputController *controller = focus;
    const BOOL asks = !rise.up && rise.text;
    const NSRange before = asks ? controller.client.selectedRange : NSMakeRange(NSNotFound, 0);
    for (NSNumber *after in @[@0.25, @(NSEvent.doubleClickInterval + 0.1)]) {
        ++looks;
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(after.doubleValue * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
            --self->looks;
            const pid_t front = NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier;
            NSAppleEventDescriptor *nothing = [NSAppleEventDescriptor
                appleEventWithEventClass:kASAppleScriptSuite eventID:kASLaunchEvent
                        targetDescriptor:[NSAppleEventDescriptor descriptorWithProcessIdentifier:front]
                                returnID:kAutoGenerateReturnID transactionID:kAnyTransactionID];
            [nothing sendEventWithOptions:NSAppleEventSendNoReply | NSAppleEventSendNeverInteract timeout:0 error:nil];
            if (!asks || self->rise.up || self->focus != controller) return;
            const NSRange now = controller.client.selectedRange;
            erhai_osk_looked(&self->rise, now.length, !NSEqualRanges(now, before), !controller.client.length);
            if (self->rise.up) [self settleAfter:0];
        });
    }
}

- (void)enter:(id)controller client:(id<IMKTextInput>)client {
    focus = controller;
    // The client is still busy with the focus change it reports.
    dispatch_async(dispatch_get_main_queue(), ^{
        if (self->focus != controller) return;
        self->caret = NSZeroRect;
        [client attributesForCharacterIndex:0 lineHeightRectangle:&self->caret];
        // Without a field in the focus the length is INT_MAX. The Finder's icons take text too, to select a file by its name.
        erhai_osk_focused(&self->rise, client.length != INT_MAX &&
                          ![client.validAttributesForMarkedText containsObject:@"__NSUsesFloatingInputWindow"]);
        [self settleAfter:self->rise.up ? 0 : kNextField];
    });
}

- (void)leave:(id)controller {
    // The next client may enter before this one leaves.
    if (focus != controller) return;
    focus = nil;
    caret = NSZeroRect;
    erhai_osk_focused(&rise, false);
    [self settleAfter:rise.up ? 0 : kNextField];
}

- (void)toggle {
    rise.up = !rise.up;
    [self settleAfter:0];
}

- (void)readMode {
    uint64_t asked = 0;
    notify_get_state(modeToken, &asked);
    erhai_osk_set_mode(&rise, (enum ErhaiOskMode)(asked & ERHAI_OSK_MODE_BITS));
    [self letGo];
    [self settleAfter:0];
    // The slide up, and the lock screen's own coming.
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC), dispatch_get_main_queue(), ^{ [self tellSeen]; });
}

// To erhai-osk, which takes the system's keyboard for one that does not show: the window list is in order from the front.
- (void)tellSeen {
    uint64_t asked = 0;
    notify_get_state(modeToken, &asked);
    if (rise.mode != ERHAI_OSK_ALWAYS || rise.mode != (asked & ERHAI_OSK_MODE_BITS)) return;
    for (NSDictionary *window in CFBridgingRelease(CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly, kCGNullWindowID))) {
        if ([window[(__bridge id)kCGWindowOwnerName] isEqual:@"loginwindow"]) return;
        if ([window[(__bridge id)kCGWindowNumber] integerValue] != panels[0].windowNumber) continue;
        notify_set_state(seenToken, asked);
        notify_post([NSString stringWithFormat:@ERHAI_OSK_SEEN_FORMAT, getuid()].UTF8String);
        return;
    }
}

- (void)screenChanged {
    [self letGo];
    [self settleAfter:0];
}

- (void)settleAfter:(NSTimeInterval)delay {
    NSScreen *screen = nil;
    for (NSScreen *s in NSScreen.screens)
        if (CGDisplayIsBuiltin([s.deviceDescription[@"NSScreenNumber"] unsignedIntValue])) screen = s;
    const BOOL raise = screen && rise.up;
    if (raise) {
        NSRect place = screen.frame;
        const CGFloat across = place.size.width, tall = place.size.height;
        const BOOL halves = split && across > tall;
        place.size.height = touch_height((float)(halves ? tall : across), (float)tall);
        // Not over the password, which is in the lower half. A caret may have no width, and then intersects nothing.
        atTop = rise.mode == ERHAI_OSK_ALWAYS ||
                (!NSEqualRects(caret, NSZeroRect) && NSIntersectsRect(NSInsetRect(caret, -1, -1), place));
        if (atTop) place.origin.y = NSMaxY(screen.visibleFrame) - place.size.height;
        views[0].part = halves ? kTouchLeftHalf : kTouchWhole;
        views[1].part = kTouchRightHalf;
        if (halves) place.size.width = tall * kTouchPartQuarters[kTouchLeftHalf] / kTouchRowQuarters;
        [panels[0] setFrame:place display:YES];
        place.size.width = tall * kTouchPartQuarters[kTouchRightHalf] / kTouchRowQuarters;
        place.origin.x = NSMaxX(screen.frame) - place.size.width;
        [panels[1] setFrame:place display:YES];
        if (shown && !halves) [panels[1] orderOut:nil];
        else if (shown) [panels[1] orderFrontRegardless];
    }
    if (raise == shown) return;
    shown = raise;

    for (KeyView *view in views) {
        CALayer *layer = view.layer;
        const CGFloat height = view.frame.size.height, below = layer.superlayer.contentsAreFlipped ? height : -height;
        const CGFloat away = atTop ? -below : below;
        CABasicAnimation *slide = [CABasicAnimation animationWithKeyPath:@"transform.translation.y"];
        slide.fromValue = [layer animationForKey:@"slide"] ? [layer.presentationLayer valueForKeyPath:slide.keyPath] : @(shown ? away : 0);
        slide.toValue = @(shown ? 0 : away);
        slide.duration = NSAnimationContext.currentContext.duration;
        slide.timingFunction = [CAMediaTimingFunction functionWithName:kCAMediaTimingFunctionEaseInEaseOut];
        slide.beginTime = [layer convertTime:CACurrentMediaTime() fromLayer:nil] + delay;
        slide.fillMode = kCAFillModeBoth;
        slide.removedOnCompletion = shown;
        slide.delegate = self;
        [layer addAnimation:slide forKey:@"slide"];
        // Before the slide is there, the window would show the keyboard already up.
        if (shown && (view == views[0] || views[0].part == kTouchLeftHalf)) [view.window orderFrontRegardless];
    }
}

- (void)animationDidStop:(CAAnimation *)slide finished:(BOOL)finished {
    (void)finished;
    // Only the slide down stays when it is over.
    if (slide.removedOnCompletion || shown) return;
    for (KeyView *view in views) {
        [view.window orderOut:nil];
        [view.layer removeAnimationForKey:@"slide"];
    }
    [self letGo];
}
@end

// Where the running keyboard has its keys, in points from the top left corner of the main display, for a test to touch them. The
// halves are two windows.
static int printLayout(void) {
    CGDirectDisplayID displays[8];
    uint32_t count = 0;
    CGGetActiveDisplayList(8, displays, &count);
    for (uint32_t i = 0; i < count; ++i) {
        const CGRect r = CGDisplayBounds(displays[i]);
        if (!CGDisplayIsBuiltin(displays[i])) continue;
        printf("display %g %g %g %g rotation %g\n", r.origin.x, r.origin.y, r.size.width, r.size.height,
               CGDisplayRotation(displays[i]));
    }
    NSArray *plain = legendsWith(0), *shifted = legendsWith(shiftKey);
    unsigned found = 0;
    CGRect at[2] = {CGRectZero, CGRectZero};
    for (NSDictionary *window in CFBridgingRelease(CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly, kCGNullWindowID))) {
        const pid_t owner = [window[(__bridge id)kCGWindowOwnerPID] intValue];
        if (found < 2 && [window[(__bridge id)kCGWindowLayer] intValue] == kCGAssistiveTechHighWindowLevel &&
            [[NSRunningApplication runningApplicationWithProcessIdentifier:owner].bundleIdentifier isEqual:@TOUCH_KEYBOARD_ID])
            CGRectMakeWithDictionaryRepresentation((__bridge CFDictionaryRef)window[(__bridge id)kCGWindowBounds], &at[found++]);
    }
    for (unsigned i = 0; i < found; ++i) {
        const TouchPart part = found == 1 ? kTouchWhole : at[i].origin.x < at[1 - i].origin.x ? kTouchLeftHalf : kTouchRightHalf;
        printf("keyboard %g %g %g %g\n", at[i].origin.x, at[i].origin.y, at[i].size.width, at[i].size.height);
        for (unsigned key = 0; key < kTouchKeyCount; ++key) {
            const TouchRect r = touch_rect(key, part, (float)at[i].size.width, (float)at[i].size.height);
            if (!r.w) continue;
            printf("key %#x %.1f %.1f %s %s\n", kTouchKeys[key].usage, at[i].origin.x + r.x + r.w / 2, at[i].origin.y + r.y + r.h / 2,
                   [plain[key] UTF8String], [shifted[key] UTF8String]);
        }
    }
    if (found) return 0;
    puts("keyboard hidden");
    return 1;
}

int main(int argc, char **argv) {
    @autoreleasepool {
        if (argc == 2 && !strcmp(argv[1], "--layout")) return printLayout();
        // launchd starts it, and the text input system may have before: the second waits here, to take over when the first ends.
        NSString *lock = [NSTemporaryDirectory() stringByAppendingPathComponent:@TOUCH_KEYBOARD_ID];
        open(lock.fileSystemRepresentation, O_CREAT | O_EXLOCK | O_CLOEXEC, 0600);
        [NSApplication sharedApplication];
        keyboard = [Keyboard new];
        [NSApp run];
    }
}
