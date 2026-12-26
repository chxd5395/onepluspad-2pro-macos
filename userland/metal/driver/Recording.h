// SPDX-License-Identifier: BSD-2-Clause-Patent
// What is encoded for one command buffer, of Metal 3 or of Metal 4: the commands, what they need and wait for, and why they cannot run.
#pragma once
#import "Barriers.h"
#import "Upkeep.h"

#include <os/lock.h>

NS_ASSUME_NONNULL_BEGIN

@class AdrenoEvent, AdrenoFence, AdrenoResidencySet;

// The commands between two events: a submission waits before it starts and signals once it is done.
struct Segment {
    VkCommandBuffer _Nullable commands;
    std::vector<adreno::EventPoint> waits, signals;
};

class Recording {
public:
    explicit Recording(AdrenoDevice *device);

    VkCommandBuffer commands();                        // to record in, outside any render pass
    void recordBarrier() { record(commands(), hazards.take()); }        // in front of the current scope

    // These may be called on any thread. The first thing that could not be encoded is the failure, and none of the work runs.
    void fail(NSString *reason);
    void failWithoutMemoryFor(NSString *what);
    void failWith(NSError *error);
    void refuse(SEL method) { fail(NSStringFromSelector(method)); }
    NSError *_Nullable failure() const { return _failure; }
    void use(AdrenoResidencySet *set);

    void waitForEvent(AdrenoEvent *event, uint64_t value);
    void waitBeforeAll(AdrenoEvent *event, uint64_t value);
    void signalEvent(AdrenoEvent *event, uint64_t value);
    void updateFence(AdrenoFence *fence, Units after);
    void waitForFence(AdrenoFence *fence, Units before);

    void close();                                      // before it is submitted
    const std::vector<Segment> &segments() const { return _segments; }
    const std::vector<AdrenoResidencySet *> &residencySets() const { return _residencySets; }

    struct Times { uint64_t start, end; };             // as mach_absolute_time
    Times finish(bool ran);                            // once the GPU is done with it, and it with what it used

    AdrenoDevice *__unsafe_unretained const device;
    Hazards hazards;
    Upkeep upkeep;
    uint32_t conversions = 0;                          // each of which left another compute pipeline and other push constants behind

private:
    std::vector<Segment> _segments;
    std::vector<std::pair<AdrenoFence *, Units>> _updatedFences;        // and the units that did
    std::vector<AdrenoResidencySet *> _residencySets;
    NSError *_Nullable _failure = nil;
    Slice _times = {};                                 // the GPU's, when it starts and when it is done
    os_unfair_lock _lock = OS_UNFAIR_LOCK_INIT;
};

NSError *commandBufferError(MTLCommandBufferError code, NSString *text);

NS_ASSUME_NONNULL_END
