// SPDX-License-Identifier: BSD-2-Clause-Patent
// The power key and the volume key beside it, pressed together. ErhaiButtons messages one property change for each time.
#pragma once
#import <Foundation/Foundation.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/IOMessage.h>

static void screenshotKeysMessage(void *block, io_service_t service, natural_t type, void *argument) {
    (void)service, (void)argument;
    if (type == kIOMessageServicePropertyChange) ((__bridge void (^)(void))block)();
}

// Calls BLOCK on the main queue, for as long as the process lives.
static inline void watchScreenshotKeys(void (^block)(void)) {
    const io_service_t buttons = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("ErhaiButtons"));
    if (!buttons) return;
    IONotificationPortRef port = IONotificationPortCreate(kIOMainPortDefault);
    IONotificationPortSetDispatchQueue(port, dispatch_get_main_queue());
    io_object_t interest = 0;
    IOServiceAddInterestNotification(port, buttons, kIOGeneralInterest, screenshotKeysMessage, (void *)CFBridgingRetain([block copy]),
                                     &interest);
    IOObjectRelease(buttons);
}
