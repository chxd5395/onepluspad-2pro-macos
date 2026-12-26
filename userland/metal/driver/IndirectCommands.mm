// SPDX-License-Identifier: BSD-2-Clause-Patent
#import "IndirectCommands.h"
#import "Dispatches.h"

#include <algorithm>

namespace {

// What a dispatch can set, in the order it is set.
enum Setting : uint32_t { SetPipeline, SetRegion, SetKernelBuffer = 0x100, SetThreadgroupMemory = 0x200 };

}  // namespace

@interface AdrenoIndirectRenderCommand : _MTLIndirectRenderCommand
- (instancetype)initWithCommands:(AdrenoIndirectCommands *)commands index:(NSUInteger)index;
@end
@interface AdrenoIndirectComputeCommand : _MTLIndirectComputeCommand
- (instancetype)initWithCommands:(AdrenoIndirectCommands *)commands index:(NSUInteger)index;
@end

@implementation AdrenoIndirectCommands {
@package
    std::vector<AdrenoRenderPipeline *> _pipelines;    // of each draw, unless they inherit the encoder's
    std::vector<IndirectDispatch> _dispatches;
}

- (instancetype)initWithDevice:(AdrenoDevice *)device
                    descriptor:(MTLIndirectCommandBufferDescriptor *)descriptor
                         count:(NSUInteger)count
                       options:(MTLResourceOptions)options {
    constexpr MTLIndirectCommandType dispatches = MTLIndirectCommandTypeConcurrentDispatch | MTLIndirectCommandTypeConcurrentDispatchThreads;
    const bool draws = !(descriptor.commandTypes & dispatches);
    const auto layout = shader::DrawCommands::make(draws ? uint32_t(count) : 0, descriptor.inheritBuffers,
                                                   uint32_t(descriptor.maxVertexBufferBindCount), uint32_t(descriptor.maxFragmentBufferBindCount));
    // Private ones are the client's CPU's no more, but still this driver's.
    const MTLResourceOptions onlyWritten = MTLResourceStorageModeShared | MTLResourceCPUCacheModeWriteCombined;
    AdrenoBuffer *buffer = [[AdrenoBuffer alloc] initWithDevice:device
                                                         length:sizeof layout + NSUInteger(layout.count) * layout.stride
                                                        options:onlyWritten | (options & MTLResourceHazardTrackingModeMask)];
    if (!buffer || !(self = [super initWithDevice:device memory:buffer->_memory options:options])) return nil;
    _layout = layout;
    _buffer = buffer;
    adreno::clear(_layout, _buffer.contents, _buffer->_address);
    if (!draws) _dispatches.resize(count);
    else if (!descriptor.inheritPipelineState) _pipelines.resize(count);
    return self;
}

- (NSUInteger)size { return std::max<NSUInteger>(_layout.count, _dispatches.size()); }
- (void *)commandAtIndex:(NSUInteger)index __attribute__((objc_direct)) {
    return static_cast<char *>(_buffer.contents) + sizeof _layout + index * _layout.stride;
}

- (uint64_t)addressOfCommand:(NSUInteger)index { return _buffer->_address + sizeof _layout + index * _layout.stride; }

- (id<MTLIndirectRenderCommand>)indirectRenderCommandAtIndex:(NSUInteger)index {
    return index < _layout.count ? [[AdrenoIndirectRenderCommand alloc] initWithCommands:self index:index] : nil;
}
- (id<MTLIndirectComputeCommand>)indirectComputeCommandAtIndex:(NSUInteger)index {
    return index < _dispatches.size() ? [[AdrenoIndirectComputeCommand alloc] initWithCommands:self index:index] : nil;
}

- (void)resetWithRange:(NSRange)range {
    [self forget:range];
    for (NSUInteger i = range.location; i < std::min<NSUInteger>(NSMaxRange(range), _layout.count); i++)
        adreno::setDraw(_layout, [self commandAtIndex:i], nullptr);
}

- (void)forget:(NSRange)range {
    for (NSUInteger i = range.location; i < NSMaxRange(range); i++) {
        if (i < _pipelines.size()) _pipelines[i] = nil;
        if (i < _dispatches.size()) _dispatches[i] = {};
    }
}
- (void)recall:(NSRange)range of:(AdrenoIndirectCommands *)other at:(NSUInteger)index {
    const auto copy = [&](const auto &from, auto &to) {
        if (NSMaxRange(range) <= from.size() && index + range.length <= to.size())
            std::copy_n(from.begin() + range.location, range.length, to.begin() + index);
    };
    copy(other->_pipelines, _pipelines);
    copy(other->_dispatches, _dispatches);
    _refused = _refused ?: other->_refused;
}

- (bool)forEachPartOf:(NSRange)range draw:(NS_NOESCAPE void (^)(AdrenoRenderPipeline *, NSRange))draw {
    if (_refused || NSMaxRange(range) > _layout.count) return false;
    if (_pipelines.empty()) {
        if (range.length) draw(nil, range);
        return true;
    }
    // One without a pipeline does nothing, so it can be in any part.
    AdrenoRenderPipeline *__unsafe_unretained current = nil;
    NSUInteger start = range.location;
    for (NSUInteger i = range.location; i < NSMaxRange(range); i++) {
        AdrenoRenderPipeline *__unsafe_unretained next = _pipelines[i];
        if (!next || next == current) continue;
        if (current) draw(current, NSMakeRange(start, i - start));
        current = next;
        start = i;
    }
    if (current) draw(current, NSMakeRange(start, NSMaxRange(range) - start));
    return true;
}

- (bool)executeRange:(NSRange)range with:(Dispatches &)dispatches {
    if (_refused || NSMaxRange(range) > _dispatches.size()) return false;
    for (NSUInteger i = range.location; i < NSMaxRange(range); i++) {
        const IndirectDispatch &command = _dispatches[i];
        if (command.barrier) dispatches.wait(bit(UnitCompute), bit(UnitCompute));
        if (!command.run) continue;
        for (const auto &[setting, call] : command.state) call(dispatches);
        command.run(dispatches);
    }
    return true;
}

- (MTLResourceID)gpuResourceID { return {_buffer->_address}; }
- (uint64_t)gpuHandle { return self.gpuResourceID._impl; }
- (uint64_t)uniqueIdentifier { return self.gpuResourceID._impl; }
- (void)getHeader:(void **)header headerSize:(NSUInteger *)size {
    *header = nullptr;
    *size = 0;
}

@end

// ---- render commands

@implementation AdrenoIndirectRenderCommand {
    AdrenoIndirectCommands *_commands;
    NSUInteger _index;
    void *_packets;
}

- (instancetype)initWithCommands:(AdrenoIndirectCommands *)commands index:(NSUInteger)index {
    if ((self = [super init])) {
        _commands = commands;
        _index = index;
        _packets = [commands commandAtIndex:index];
    }
    return self;
}

- (void)refuse:(SEL)method {
    _commands->_refused = NSStringFromSelector(method);
    logRefusal([@"indirect command buffer: " stringByAppendingString:_commands->_refused]);
}

- (void)reset { [_commands resetWithRange:NSMakeRange(_index, 1)]; }
// Draws keep their order without them; they are for mesh draws.
- (void)setBarrier {}
- (void)clearBarrier {}

- (void)setRenderPipelineState:(id<MTLRenderPipelineState>)pipeline {
    if (_index >= _commands->_pipelines.size()) return [self refuse:_cmd];
    _commands->_pipelines[_index] = (AdrenoRenderPipeline *)pipeline;
}
- (void)setVertexBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)index {
    if (index >= _commands->_layout.vertexBuffers) return [self refuse:_cmd];
    adreno::setVertexBuffer(_packets, uint32_t(index), buffer ? buffer.gpuAddress + offset : 0);
}
- (void)setFragmentBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)index {
    if (index >= _commands->_layout.fragmentBuffers) return [self refuse:_cmd];
    adreno::setFragmentBuffer(_commands->_layout, _packets, uint32_t(index), buffer ? buffer.gpuAddress + offset : 0);
}

- (void)drawPrimitives:(MTLPrimitiveType)type
           vertexStart:(NSUInteger)start
           vertexCount:(NSUInteger)count
         instanceCount:(NSUInteger)instances
          baseInstance:(NSUInteger)base {
    const adreno::CommandDraw draw = {
        .type = uint32_t(type),
        .count = uint32_t(count),
        .instances = uint32_t(instances),
        .baseVertex = uint32_t(start),
        .baseInstance = uint32_t(base),
    };
    adreno::setDraw(_commands->_layout, _packets, &draw);
}
- (void)drawIndexedPrimitives:(MTLPrimitiveType)type
                   indexCount:(NSUInteger)count
                    indexType:(MTLIndexType)indices
                  indexBuffer:(id<MTLBuffer>)buffer
            indexBufferOffset:(NSUInteger)offset
                instanceCount:(NSUInteger)instances
                   baseVertex:(NSInteger)baseVertex
                 baseInstance:(NSUInteger)baseInstance {
    const adreno::CommandDraw draw = {
        .type = uint32_t(type),
        .count = uint32_t(count),
        .instances = uint32_t(instances),
        .baseVertex = uint32_t(baseVertex),
        .baseInstance = uint32_t(baseInstance),
        .indexBytes = indices == MTLIndexTypeUInt16 ? 2u : 4u,
        .indices = buffer.gpuAddress + offset,
    };
    adreno::setDraw(_commands->_layout, _packets, &draw);
}

// Its stride is the pipeline's or the encoder's.
REFUSED(setVertexBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset attributeStride:(NSUInteger)stride atIndex:(NSUInteger)index)
REFUSED(drawPatches:(NSUInteger)controlPoints patchStart:(NSUInteger)start patchCount:(NSUInteger)count
        patchIndexBuffer:(id<MTLBuffer>)indices patchIndexBufferOffset:(NSUInteger)indexOffset
           instanceCount:(NSUInteger)instances baseInstance:(NSUInteger)base
  tessellationFactorBuffer:(id<MTLBuffer>)factors tessellationFactorBufferOffset:(NSUInteger)factorOffset
  tessellationFactorBufferInstanceStride:(NSUInteger)stride)

// The state supportsExtendedIndirectRenderCommand is about; commands have the encoder's.
REFUSED(setDepthStencilState:(id<MTLDepthStencilState>)state)
REFUSED(setDepthBias:(float)bias slopeScale:(float)slope clamp:(float)clamp)
REFUSED(setDepthClipMode:(MTLDepthClipMode)mode)
REFUSED(setCullMode:(MTLCullMode)mode)
REFUSED(setFrontFacingWinding:(MTLWinding)winding)
REFUSED(setTriangleFillMode:(MTLTriangleFillMode)mode)

REFUSED(drawIndexedPatches:(NSUInteger)controlPoints patchStart:(NSUInteger)start patchCount:(NSUInteger)count
          patchIndexBuffer:(id<MTLBuffer>)patches patchIndexBufferOffset:(NSUInteger)patchOffset
   controlPointIndexBuffer:(id<MTLBuffer>)indices controlPointIndexBufferOffset:(NSUInteger)indexOffset
             instanceCount:(NSUInteger)instances baseInstance:(NSUInteger)base
  tessellationFactorBuffer:(id<MTLBuffer>)factors tessellationFactorBufferOffset:(NSUInteger)factorOffset
  tessellationFactorBufferInstanceStride:(NSUInteger)stride)
REFUSED(drawMeshThreadgroups:(MTLSize)groups threadsPerObjectThreadgroup:(MTLSize)object threadsPerMeshThreadgroup:(MTLSize)mesh)
REFUSED(drawMeshThreads:(MTLSize)threads threadsPerObjectThreadgroup:(MTLSize)object threadsPerMeshThreadgroup:(MTLSize)mesh)
REFUSED(setObjectThreadgroupMemoryLength:(NSUInteger)length atIndex:(NSUInteger)index)
REFUSED(setObjectBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)index)
REFUSED(setMeshBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)index)

@end

// ---- compute commands

@implementation AdrenoIndirectComputeCommand {
    AdrenoIndirectCommands *_commands;
    NSUInteger _index;
}

- (instancetype)initWithCommands:(AdrenoIndirectCommands *)commands index:(NSUInteger)index {
    if ((self = [super init])) {
        _commands = commands;
        _index = index;
    }
    return self;
}

- (void)set:(uint32_t)setting to:(IndirectDispatch::Call)call __attribute__((objc_direct)) { _commands->_dispatches[_index].state[setting] = std::move(call); }
- (void)run:(IndirectDispatch::Call)call __attribute__((objc_direct)) { _commands->_dispatches[_index].run = std::move(call); }
- (void)refuse:(SEL)method {
    _commands->_refused = NSStringFromSelector(method);
    logRefusal([@"indirect command buffer: " stringByAppendingString:_commands->_refused]);
}

- (void)reset { _commands->_dispatches[_index] = {}; }
- (void)setBarrier { _commands->_dispatches[_index].barrier = true; }
- (void)clearBarrier { _commands->_dispatches[_index].barrier = false; }

- (void)setComputePipelineState:(id<MTLComputePipelineState>)pipeline {
    [self set:SetPipeline to:[=](Dispatches &dispatches) { dispatches.setPipeline((AdrenoComputePipeline *)pipeline); }];
}
- (void)setKernelBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)index {
    [self set:SetKernelBuffer + index to:[=](Dispatches &dispatches) { dispatches.setBuffer((AdrenoBuffer *)buffer, offset, index); }];
}
- (void)setThreadgroupMemoryLength:(NSUInteger)length atIndex:(NSUInteger)index {
    [self set:SetThreadgroupMemory + index to:[=](Dispatches &dispatches) { dispatches.setThreadgroupMemory(length, index); }];
}
- (void)setStageInRegion:(MTLRegion)region {
    [self set:SetRegion to:[=](Dispatches &dispatches) { dispatches.setStageInRegion(region); }];
}
- (void)concurrentDispatchThreadgroups:(MTLSize)threadgroups threadsPerThreadgroup:(MTLSize)threads {
    [self run:[=](Dispatches &dispatches) { dispatches.dispatchThreadgroups(threadgroups, threads); }];
}
- (void)concurrentDispatchThreads:(MTLSize)grid threadsPerThreadgroup:(MTLSize)threads {
    [self run:[=](Dispatches &dispatches) { dispatches.dispatchThreads(grid, threads); }];
}

REFUSED(setImageblockWidth:(NSUInteger)width height:(NSUInteger)height)
REFUSED(setKernelBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset attributeStride:(NSUInteger)stride atIndex:(NSUInteger)index)

@end
