// SPDX-License-Identifier: BSD-2-Clause-Patent
// Indirect command buffers. Draws are the packets of a shader::DrawCommands, which the CPU and shaders write alike and the GPU runs where
// they lie. Which pipeline a command has is the CPU's to say, so that is kept here. Shaders cannot write dispatches: those are kept as the
// calls to Dispatches that they stand for, and made when an encoder executes them.
#pragma once
#import "Buffer.h"

#include <functional>
#include <map>
#include <vector>

NS_ASSUME_NONNULL_BEGIN

@class AdrenoRenderPipeline;
class Dispatches;

struct IndirectDispatch {
    using Call = std::function<void(Dispatches &)>;
    std::map<uint32_t, Call> state;                    // one call for each thing that can be set
    Call run;
    bool barrier;                                      // it waits for the commands before it
};

@interface AdrenoIndirectCommands : AdrenoResource <MTLIndirectCommandBuffer> {
@public
    shader::DrawCommands _layout;                      // of no commands, when they are dispatches
    AdrenoBuffer *_buffer;                             // it and the commands
    NSString *_Nullable _refused;                      // a method that sets what a command cannot have
}
- (nullable instancetype)initWithDevice:(AdrenoDevice *)device
                             descriptor:(MTLIndirectCommandBufferDescriptor *)descriptor
                                  count:(NSUInteger)count
                                options:(MTLResourceOptions)options;
- (uint64_t)addressOfCommand:(NSUInteger)index;
// Calls DRAW for each part of RANGE whose draws have one PIPELINE, null for the encoder's; false when they cannot be executed.
- (bool)forEachPartOf:(NSRange)range draw:(NS_NOESCAPE void (^)(AdrenoRenderPipeline *_Nullable pipeline, NSRange part))draw;
- (bool)executeRange:(NSRange)range with:(Dispatches &)dispatches;

// What the CPU keeps of a copy or reset that the GPU makes of the rest.
- (void)forget:(NSRange)range;
- (void)recall:(NSRange)range of:(AdrenoIndirectCommands *)other at:(NSUInteger)index;
@end

NS_ASSUME_NONNULL_END
