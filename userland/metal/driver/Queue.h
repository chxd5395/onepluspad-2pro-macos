// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#import "Device.h"

NS_ASSUME_NONNULL_BEGIN

@class AdrenoCommandBuffer;

@interface AdrenoQueue : _MTLCommandQueue <MTLCommandQueueSPI>
- (nullable instancetype)initWithDevice:(AdrenoDevice *)device descriptor:(MTLCommandQueueDescriptor *)descriptor;
- (void)waitForValue:(uint64_t)value;                  // and finishes the command buffers up to it, unless another thread does
- (void)tellScheduled:(AdrenoCommandBuffer *)commandBuffer since:(uint64_t)start error:(nullable NSError *)error;
@end

NS_ASSUME_NONNULL_END
