// SPDX-License-Identifier: BSD-2-Clause-Patent
#import "../Gpu.h"

namespace {

NSString *const tiles = @R"metal(
struct Out {
    float4 position [[position]];
    float4 color [[flat]];
};
vertex Out v(uint id [[vertex_id]], uint instance [[instance_id]], constant uint &tile [[buffer(0)]], constant float *values [[buffer(1)]]) {
    float2 corner = float2(tile % 8, tile / 8) + float2(id == 1 || id == 3, id >= 2);
    return {place(corner, 8), float4(values[0], instance, tile, 1)};
}
fragment float4 f(Out in [[stage_in]]) { return in.color; }
)metal";

id<MTLRenderPipelineState> tilePipeline() {
    return pipeline(tiles, ^(MTLRenderPipelineDescriptor *descriptor) { descriptor.supportIndirectCommandBuffers = YES; });
}

id<MTLIndirectCommandBuffer> commandBuffer(MTLIndirectCommandType types, NSUInteger count, bool inherits, MTLStorageMode storage,
                                           bool inheritsBuffers = false) {
    MTLIndirectCommandBufferDescriptor *descriptor = [MTLIndirectCommandBufferDescriptor new];
    descriptor.commandTypes = types;
    descriptor.inheritPipelineState = inherits;
    descriptor.inheritBuffers = inheritsBuffers;
    descriptor.maxVertexBufferBindCount = 2;
    descriptor.maxFragmentBufferBindCount = 1;
    descriptor.maxKernelBufferBindCount = 3;
    id<MTLIndirectCommandBuffer> made = [device newIndirectCommandBufferWithDescriptor:descriptor maxCommandCount:count
                                                                               options:MTLResourceOptions(storage << MTLResourceStorageModeShift)];
    require(made, @"no indirect command buffer");
    expect(made.size == count, @"it holds %lu commands, not %lu", made.size, count);
    return made;
}

// Tile numbers and one value for each, as the commands' buffers.
id<MTLBuffer> tileNumbers() {
    std::vector<uint32_t> numbers(64);
    for (uint32_t i = 0; i < 64; i++) numbers[i] = i;
    return buffer(numbers);
}
id<MTLBuffer> tileValues() {
    std::vector<float> values(64);
    for (size_t i = 0; i < 64; i++) values[i] = float(i * 3);
    return buffer(values);
}

}  // namespace

CASE("indirect-commands.draws-from-the-cpu") {
    id<MTLRenderPipelineState> state = tilePipeline();
    id<MTLIndirectCommandBuffer> commands = commandBuffer(MTLIndirectCommandTypeDraw | MTLIndirectCommandTypeDrawIndexed, 64, false,
                                                          MTLStorageModeShared);
    id<MTLBuffer> numbers = tileNumbers(), values = tileValues(), indices = buffer(std::vector<uint16_t>{9, 9, 0, 1, 2, 3});
    for (NSUInteger i = 0; i < 64; i++) {
        id<MTLIndirectRenderCommand> command = [commands indirectRenderCommandAtIndex:i];
        [command setRenderPipelineState:state];
        [command setVertexBuffer:numbers offset:i * 4 atIndex:0];
        [command setVertexBuffer:values offset:i * 4 atIndex:1];
        if (i % 2) [command drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4 instanceCount:1 baseInstance:i];
        else
            [command drawIndexedPrimitives:MTLPrimitiveTypeTriangleStrip indexCount:4 indexType:MTLIndexTypeUInt16 indexBuffer:indices
                         indexBufferOffset:4 instanceCount:1 baseVertex:0 baseInstance:i];
    }
    [[commands indirectRenderCommandAtIndex:20] reset];
    [commands resetWithRange:NSMakeRange(40, 3)];
    id<MTLTexture> image = target(64, 64);
    render(passTo(image, MTLClearColorMake(-1, -1, -1, -1)), ^(id<MTLRenderCommandEncoder> encoder) {
        id<MTLResource> used[] = {numbers, values, indices};
        [encoder useResources:used count:3 usage:MTLResourceUsageRead stages:MTLRenderStageVertex];
        [encoder executeCommandsInBuffer:commands withRange:NSMakeRange(0, 10)];
        [encoder executeCommandsInBuffer:commands withRange:NSMakeRange(12, 50)];
    });
    expectPixels(image, @"tiles", ^Color(int x, int y) {
        int tile = y / 8 * 8 + x / 8;
        bool missing = tile == 20 || (tile >= 40 && tile < 43) || tile == 10 || tile == 11 || tile >= 62;
        if (missing) return {-1, -1, -1, -1};
        return {float(tile * 3), float(tile), float(tile), 1};
    });
}

CASE("indirect-commands.draws-from-the-gpu") {
    // A kernel writes the last of as many commands as there may be, optimizing them comes after, and the range to run is in a buffer too.
    id<MTLLibrary> functions = library(@R"metal(
struct Commands { command_buffer list; };
kernel void run(device Commands &commands [[buffer(0)]], device uint *numbers [[buffer(1)]], device float *values [[buffer(2)]],
                device uint *range [[buffer(3)]], uint at [[thread_position_in_grid]]) {
    render_command command(commands.list, 16320 + at);
    command.reset();
    if (at % 5 == 0) return;
    command.set_vertex_buffer(numbers + at, 0);
    command.set_vertex_buffer(values + at, 1);
    command.draw_primitives(primitive_type::triangle_strip, 0, 4, 1, at * 2);
    if (at == 1) { range[2] = 16323; range[3] = 50; }
}
)metal");
    NSError *error;
    id<MTLComputePipelineState> encoding = [device newComputePipelineStateWithFunction:function(functions, @"run") error:&error];
    require(encoding, @"no compute pipeline: %@", error.localizedDescription);
    id<MTLRenderPipelineState> state = tilePipeline();
    id<MTLIndirectCommandBuffer> commands = commandBuffer(MTLIndirectCommandTypeDraw, 16384, true, MTLStorageModePrivate);
    id<MTLArgumentEncoder> arguments = [function(functions, @"run") newArgumentEncoderWithBufferIndex:0];
    id<MTLBuffer> table = buffer(arguments.encodedLength), numbers = tileNumbers(), values = tileValues();
    id<MTLBuffer> range = buffer(16, MTLResourceStorageModePrivate);
    [arguments setArgumentBuffer:table offset:0];
    [arguments setIndirectCommandBuffer:commands atIndex:0];
    id<MTLTexture> image = target(64, 64);
    submit(^(id<MTLCommandBuffer> work) {
        id<MTLComputeCommandEncoder> encoder = [work computeCommandEncoder];
        [encoder setComputePipelineState:encoding];
        [encoder setBuffer:table offset:0 atIndex:0];
        [encoder setBuffer:numbers offset:0 atIndex:1];
        [encoder setBuffer:values offset:0 atIndex:2];
        [encoder setBuffer:range offset:0 atIndex:3];
        [encoder useResource:commands usage:MTLResourceUsageWrite];
        [encoder dispatchThreads:MTLSizeMake(64, 1, 1) threadsPerThreadgroup:MTLSizeMake(32, 1, 1)];
        [encoder endEncoding];
        id<MTLBlitCommandEncoder> optimizing = [work blitCommandEncoder];
        [optimizing optimizeIndirectCommandBuffer:commands withRange:NSMakeRange(16320, 64)];
        [optimizing endEncoding];
        id<MTLRenderCommandEncoder> drawing = [work renderCommandEncoderWithDescriptor:passTo(image, MTLClearColorMake(-1, -1, -1, -1))];
        [drawing setRenderPipelineState:state];
        [drawing useResource:numbers usage:MTLResourceUsageRead stages:MTLRenderStageVertex];
        [drawing useResource:values usage:MTLResourceUsageRead stages:MTLRenderStageVertex];
        [drawing executeCommandsInBuffer:commands indirectBuffer:range indirectBufferOffset:8];
        [drawing endEncoding];
    });
    expectPixels(image, @"tiles", ^Color(int x, int y) {
        int tile = y / 8 * 8 + x / 8;
        if (tile % 5 == 0 || tile < 3 || tile >= 53) return {-1, -1, -1, -1};
        return {float(tile * 3), float(tile * 2), float(tile), 1};
    });
}

CASE("indirect-commands.draws-from-the-pass") {
    // As WebKit draws a render bundle: the CPU has set the pipelines and buffers, and a vertex function of the same pass writes the draws.
    id<MTLLibrary> functions = library(@R"metal(
struct Commands { command_buffer list; };
vertex void encode(uint at [[vertex_id]], device Commands &commands [[buffer(0)]], const device ushort *narrow [[buffer(1)]],
                   const device uint *wide [[buffer(2)]]) {
    render_command command(commands.list, at);
    if (at % 5 == 0) command.reset();
    else if (at % 2) command.draw_indexed_primitives(primitive_type::triangle_strip, 4, narrow + 2, 1, 4, at);
    else command.draw_indexed_primitives(primitive_type::triangle_strip, 4, wide + 2, 1, 4, at);
}
struct Out {
    float4 position [[position]];
    float4 color [[flat]];
};
vertex Out v(uint id [[vertex_id]], uint instance [[instance_id]], constant uint &tile [[buffer(0)]]) {
    float2 corner = float2(tile % 8, tile / 8) + float2(id == 5 || id == 7, id == 6 || id == 7);
    return {place(corner, 8), float4(0, instance, tile, id >= 4)};
}
fragment float4 f(Out in [[stage_in]], constant float &value [[buffer(0)]]) { return in.color + float4(value, 0, 0, 0); }
fragment float4 g(Out in [[stage_in]], constant float &value [[buffer(0)]]) { return in.color - float4(value, 0, 0, 0); }
)metal");
    MTLRenderPipelineDescriptor *encodes = renderDescriptor(functions);
    encodes.vertexFunction = function(functions, @"encode");
    encodes.fragmentFunction = nil;
    encodes.rasterizationEnabled = NO;
    id<MTLRenderPipelineState> encoding = pipeline(encodes), states[2];
    for (int i = 0; i < 2; i++) {
        MTLRenderPipelineDescriptor *draws = renderDescriptor(functions);
        draws.fragmentFunction = function(functions, i ? @"g" : @"f");
        draws.supportIndirectCommandBuffers = YES;
        states[i] = pipeline(draws);
    }
    id<MTLIndirectCommandBuffer> commands = commandBuffer(MTLIndirectCommandTypeDrawIndexed, 64, false, MTLStorageModeShared);
    id<MTLArgumentEncoder> arguments = [encodes.vertexFunction newArgumentEncoderWithBufferIndex:0];
    id<MTLBuffer> table = buffer(arguments.encodedLength), numbers = tileNumbers(), values = tileValues();
    id<MTLBuffer> narrow = buffer(std::vector<uint16_t>{9, 9, 0, 1, 2, 3}), wide = buffer(std::vector<uint32_t>{9, 9, 0, 1, 2, 3});
    [arguments setArgumentBuffer:table offset:0];
    [arguments setIndirectCommandBuffer:commands atIndex:0];
    for (NSUInteger i = 0; i < 64; i++) {
        id<MTLIndirectRenderCommand> command = [commands indirectRenderCommandAtIndex:i];
        [command setRenderPipelineState:states[i / 3 % 2]];
        [command setVertexBuffer:numbers offset:i * 4 atIndex:0];
        [command setFragmentBuffer:values offset:i * 4 atIndex:0];
    }
    id<MTLTexture> image = target(64, 64);
    render(passTo(image, MTLClearColorMake(-1, -1, -1, -1)), ^(id<MTLRenderCommandEncoder> encoder) {
        [encoder setRenderPipelineState:encoding];
        [encoder setVertexBuffer:table offset:0 atIndex:0];
        [encoder setVertexBuffer:narrow offset:0 atIndex:1];
        [encoder setVertexBuffer:wide offset:0 atIndex:2];
        [encoder useResource:commands usage:MTLResourceUsageRead | MTLResourceUsageWrite stages:MTLRenderStageVertex];
        id<MTLResource> used[] = {numbers, values, narrow, wide};
        [encoder useResources:used count:4 usage:MTLResourceUsageRead stages:MTLRenderStageVertex | MTLRenderStageFragment];
        [encoder drawPrimitives:MTLPrimitiveTypePoint vertexStart:0 vertexCount:64];
        [encoder memoryBarrierWithScope:MTLBarrierScopeBuffers afterStages:MTLRenderStageVertex beforeStages:MTLRenderStageVertex];
        [encoder executeCommandsInBuffer:commands withRange:NSMakeRange(0, 64)];
    });
    expectPixels(image, @"tiles", ^Color(int x, int y) {
        int tile = y / 8 * 8 + x / 8;
        if (tile % 5 == 0) return {-1, -1, -1, -1};
        return {float(tile / 3 % 2 ? -tile * 3 : tile * 3), float(tile), float(tile), 1};
    });
}

CASE("indirect-commands.copies-and-resets") {
    // Commands with everything of their own, then ones that take the encoder's; and a draw of the encoder's own after them.
    id<MTLRenderPipelineState> state = pipeline(@R"metal(
struct Out {
    float4 position [[position]];
    float4 color [[flat]];
};
vertex Out v(uint id [[vertex_id]], uint instance [[instance_id]], constant uint *tiles [[buffer(0)]]) {
    uint tile = tiles[instance];
    float2 corner = float2(tile % 8, tile / 8) + float2(id == 1 || id == 3, id >= 2);
    return {place(corner, 8), float4(0, instance, tile, 1)};
}
fragment float4 f(Out in [[stage_in]], constant float &value [[buffer(0)]]) { return in.color + float4(value, 0, 0, 0); }
)metal", ^(MTLRenderPipelineDescriptor *descriptor) { descriptor.supportIndirectCommandBuffers = YES; });
    id<MTLBuffer> numbers = tileNumbers(), values = tileValues();
    for (bool inherits : {false, true}) {
        const auto make = [&](NSUInteger count, MTLStorageMode storage) {
            return commandBuffer(MTLIndirectCommandTypeDraw, count, inherits, storage, inherits);
        };
        id<MTLIndirectCommandBuffer> written = make(64, MTLStorageModeShared), copied = make(70, MTLStorageModePrivate);
        for (NSUInteger i = 0; i < 64; i++) {
            id<MTLIndirectRenderCommand> command = [written indirectRenderCommandAtIndex:i];
            const NSUInteger skipped = inherits ? 0 : i / 2;
            if (!inherits) {
                [command setRenderPipelineState:state];
                [command setVertexBuffer:numbers offset:skipped * 4 atIndex:0];
                [command setFragmentBuffer:values offset:i * 4 atIndex:0];
            }
            [command drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4 instanceCount:1 baseInstance:i - skipped];
        }
        id<MTLTexture> image = target(64, 64);
        submit(^(id<MTLCommandBuffer> work) {
            id<MTLBlitCommandEncoder> copying = [work blitCommandEncoder];
            [copying resetCommandsInBuffer:copied withRange:NSMakeRange(0, 70)];
            [copying resetCommandsInBuffer:written withRange:NSMakeRange(20, 3)];
            [copying copyIndirectCommandBuffer:written sourceRange:NSMakeRange(8, 56) destination:copied destinationIndex:3];
            [copying resetCommandsInBuffer:copied withRange:NSMakeRange(33, 2)];
            [copying endEncoding];
            id<MTLRenderCommandEncoder> encoder = [work renderCommandEncoderWithDescriptor:passTo(image, MTLClearColorMake(-1, -1, -1, -1))];
            [encoder setRenderPipelineState:state];
            [encoder setVertexBuffer:numbers offset:0 atIndex:0];
            [encoder setFragmentBuffer:values offset:8 atIndex:0];
            id<MTLResource> used[] = {numbers, values};
            [encoder useResources:used count:2 usage:MTLResourceUsageRead stages:MTLRenderStageVertex | MTLRenderStageFragment];
            [encoder executeCommandsInBuffer:copied withRange:NSMakeRange(0, 70)];
            [encoder drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
            [encoder endEncoding];
        });
        expectPixels(image, inherits ? @"tiles with the encoder's state" : @"tiles", ^Color(int x, int y) {
            int tile = y / 8 * 8 + x / 8;
            if (tile == 0) return {6, 0, 0, 1};
            if (tile < 8 || (tile >= 20 && tile < 23) || tile == 38 || tile == 39) return {-1, -1, -1, -1};
            return {float(inherits ? 6 : tile * 3), float(inherits ? tile : tile - tile / 2), float(tile), 1};
        });
    }
}

CASE("indirect-commands.dispatches") {
    // A chain of dispatches in which each needs the one before it, kept in order by barriers in the commands.
    MTLComputePipelineDescriptor *descriptor = [MTLComputePipelineDescriptor new];
    descriptor.computeFunction = function(library(@R"metal(
kernel void run(device uint *words [[buffer(0)]], constant uint &factor [[buffer(1)]], uint at [[thread_position_in_grid]]) {
    words[at] = words[at] * factor + 1;
}
)metal"), @"run");
    descriptor.supportIndirectCommandBuffers = YES;
    NSError *error;
    id<MTLComputePipelineState> state = [device newComputePipelineStateWithDescriptor:descriptor options:MTLPipelineOptionNone reflection:nil
                                                                                error:&error];
    require(state, @"no pipeline: %@", error.localizedDescription);
    id<MTLIndirectCommandBuffer> commands = commandBuffer(MTLIndirectCommandTypeConcurrentDispatch | MTLIndirectCommandTypeConcurrentDispatchThreads,
                                                          6, false, MTLStorageModeShared);
    id<MTLBuffer> words = buffer(1000 * 4), factors = buffer(std::vector<uint32_t>{2, 3, 4, 5, 6, 7});
    for (NSUInteger i = 0; i < 6; i++) {
        id<MTLIndirectComputeCommand> command = [commands indirectComputeCommandAtIndex:i];
        [command setComputePipelineState:state];
        [command setKernelBuffer:words offset:0 atIndex:0];
        [command setKernelBuffer:factors offset:i * 4 atIndex:1];
        [command setBarrier];
        if (i % 2) [command concurrentDispatchThreads:MTLSizeMake(1000, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
        else [command concurrentDispatchThreadgroups:MTLSizeMake(20, 1, 1) threadsPerThreadgroup:MTLSizeMake(50, 1, 1)];
    }
    compute(^(id<MTLComputeCommandEncoder> encoder) {
        [encoder useResource:words usage:MTLResourceUsageRead | MTLResourceUsageWrite];
        [encoder useResource:factors usage:MTLResourceUsageRead];
        [encoder executeCommandsInBuffer:commands withRange:NSMakeRange(0, 6)];
    });
    uint32_t want = 0;
    for (uint32_t factor = 2; factor < 8; factor++) want = want * factor + 1;
    for (int i = 0; i < 1000; i++) require(contents<uint32_t>(words)[i] == want, @"word %d is %u, not %u", i, contents<uint32_t>(words)[i], want);
}
