// SPDX-License-Identifier: BSD-2-Clause-Patent
#import "RenderEncoder4.h"
#import "../Draws.h"
#import "../Events.h"
#import "ArgumentTable.h"
#import "CounterHeap.h"

@implementation AdrenoRenderEncoder4 {
    AdrenoCommandBuffer4 *_commandBuffer;
    Recording *_recording;
    MTL4RenderEncoderOptions _options;
    std::unique_ptr<RenderPass> _pass;
    std::unique_ptr<PassPart> _part;
    std::unique_ptr<Draws> _draws;
}

- (instancetype)initWithCommandBuffer:(AdrenoCommandBuffer4 *)commandBuffer
                           descriptor:(MTL4RenderPassDescriptor *)descriptor
                              options:(MTL4RenderEncoderOptions)options {
    if (!(self = [super initWithCommandAllocator:commandBuffer.commandAllocator])) return nil;
    [self setCommandBuffer:commandBuffer];
    _commandBuffer = commandBuffer;
    _recording = commandBuffer->_recorded->recording.get();
    _options = options;
    _pass = std::make_unique<RenderPass>();
    _part = std::make_unique<PassPart>();
    NSString *problem = nil;
    // The two kinds of descriptor have the same properties, but for what this GPU has no use for.
    if (!_pass->make((MTLRenderPassDescriptor *)descriptor, &problem))
        _recording->fail([@"renderCommandEncoderWithDescriptor: " stringByAppendingString:problem]);
    // A part of a longer pass may end up in another command buffer's recording.
    _part->upkeep.begin(_recording->device);
    _draws = std::make_unique<Draws>(*_recording, *_pass, *_part, options ? _part->upkeep : _recording->upkeep);
    return self;
}

- (void)endEncoding {
    _draws->end();
    _draws.reset();
    OpenPass encoded = {std::move(_pass)};
    encoded.parts.push_back(std::move(_part));
    _commandBuffer->_recorded->add(std::move(encoded), _options);
    _commandBuffer = nil;
    [super endEncoding];
}

- (void)refuse:(SEL)method { _recording->refuse(method); }

#include "../RenderCommon.inc"

- (void)setArgumentTable:(id<MTL4ArgumentTable>)argumentTable atStages:(MTLRenderStages)stages {
    AdrenoArgumentTable *table = (AdrenoArgumentTable *)argumentTable;
    if (!table) return _draws->setTable(_draws->vertex, stages);        // which is empty
    _draws->upkeep.retain(table, table->_retainer);
    _draws->setTable(table->_arguments, stages);
}

// ---- drawing

- (void)drawIndexedPrimitives:(MTLPrimitiveType)type
                   indexCount:(NSUInteger)count
                    indexType:(MTLIndexType)indexType
                  indexBuffer:(MTLGPUAddress)indices
            indexBufferLength:(NSUInteger)length
                instanceCount:(NSUInteger)instances
                   baseVertex:(NSInteger)baseVertex
                 baseInstance:(NSUInteger)baseInstance {
    _draws->drawIndexed(type, {indices, length}, indexType, count, instances, baseVertex, baseInstance);
}
- (void)drawIndexedPrimitives:(MTLPrimitiveType)type
                   indexCount:(NSUInteger)count
                    indexType:(MTLIndexType)indexType
                  indexBuffer:(MTLGPUAddress)indices
            indexBufferLength:(NSUInteger)length
                instanceCount:(NSUInteger)instances {
    _draws->drawIndexed(type, {indices, length}, indexType, count, instances, 0, 0);
}
- (void)drawIndexedPrimitives:(MTLPrimitiveType)type
                   indexCount:(NSUInteger)count
                    indexType:(MTLIndexType)indexType
                  indexBuffer:(MTLGPUAddress)indices
            indexBufferLength:(NSUInteger)length {
    _draws->drawIndexed(type, {indices, length}, indexType, count, 1, 0, 0);
}
- (void)drawPrimitives:(MTLPrimitiveType)type indirectBuffer:(MTLGPUAddress)arguments { _draws->drawIndirect(type, arguments); }
- (void)drawIndexedPrimitives:(MTLPrimitiveType)type
                    indexType:(MTLIndexType)indexType
                  indexBuffer:(MTLGPUAddress)indices
            indexBufferLength:(NSUInteger)length
               indirectBuffer:(MTLGPUAddress)arguments {
    _draws->drawIndexedIndirect(type, {indices, length}, indexType, arguments);
}
- (void)executeCommandsInBuffer:(id<MTLIndirectCommandBuffer>)commands indirectBuffer:(MTLGPUAddress)range {
    if (!_draws->execute((AdrenoIndirectCommands *)commands, range)) [self refuse:_cmd];
}

- (void)writeTimestampWithGranularity:(MTL4TimestampGranularity)granularity
                           afterStage:(MTLRenderStages)stage
                             intoHeap:(id<MTL4CounterHeap>)counterHeap
                              atIndex:(NSUInteger)index {
    AdrenoCounterHeap *heap = (AdrenoCounterHeap *)counterHeap;
    _draws->upkeep.retain(heap->_entries);
    adreno::writeTimestamp(_part->commands, [heap addressOf:index], true);
    _part->draws = true;                               // for a pass without any to be recorded
}

// ---- order

- (void)barrierAfterQueueStages:(MTLStages)after beforeStages:(MTLStages)before options:(NSUInteger)options {
    _part->before.add(everyUnitOf(after), everyUnitOf(before));
}
- (void)barrierAfterStages:(MTLStages)after beforeQueueStages:(MTLStages)before options:(NSUInteger)options {
    _part->after.add(everyUnitOf(after), everyUnitOf(before));
}
- (void)barrierAfterEncoderStages:(MTLStages)after beforeEncoderStages:(MTLStages)before options:(NSUInteger)options {
    _draws->barrier(after, before, false);
}
- (void)waitForFence:(id<MTLFence>)fence beforeEncoderStages:(MTLStages)stages {
    _part->waits.push_back({(AdrenoFence *)fence, everyUnitOf(stages)});
}
- (void)updateFence:(id<MTLFence>)fence afterEncoderStages:(MTLStages)stages {
    _part->updates.push_back({(AdrenoFence *)fence, everyUnitOf(stages)});
}

#include "EncoderCommon4.inc"

REFUSED(drawMeshThreadgroupsWithIndirectBuffer:(MTLGPUAddress)buffer threadsPerObjectThreadgroup:(MTLSize)object
                     threadsPerMeshThreadgroup:(MTLSize)mesh)

@end
