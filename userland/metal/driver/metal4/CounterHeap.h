// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#import "../Buffer.h"

NS_ASSUME_NONNULL_BEGIN

// Timestamps, each as the GPU's counter had it.
@interface AdrenoCounterHeap : NSObject <MTL4CounterHeap> {
@public
    AdrenoBuffer *_entries;
}
- (nullable instancetype)initWithDevice:(AdrenoDevice *)device descriptor:(MTL4CounterHeapDescriptor *)descriptor;
- (uint64_t)addressOf:(NSUInteger)index;
@end

NS_ASSUME_NONNULL_END
