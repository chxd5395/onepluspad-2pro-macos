// SPDX-License-Identifier: BSD-2-Clause-Patent
// Metal 4: argument tables, order that only the program gives, passes in parts, and the queue that says what became of a commit.
#import "../Gpu.h"
#import <QuartzCore/CAMetalLayer.h>
#include <mutex>

namespace {

// What a program has one of.
struct Metal4 {
    id<MTL4CommandQueue> queue;
    id<MTL4CommandAllocator> allocator = [device newCommandAllocator];
    id<MTL4Compiler> compiler;
    id<MTLResidencySet> resident;
    id<MTLSharedEvent> done = [device newSharedEvent];
    uint64_t commits = 0;

    Metal4() {
        if (![device supportsFamily:MTLGPUFamilyMetal4]) refused(@"it is not of the family Metal4");
        NSError *error;
        queue = [device newMTL4CommandQueue];
        compiler = [device newCompilerWithDescriptor:[MTL4CompilerDescriptor new] error:&error];
        resident = [device newResidencySetWithDescriptor:[MTLResidencySetDescriptor new] error:&error];
        require(queue && allocator && compiler && resident && done, @"no queue, allocator, compiler, residency set or event: %@", error);
        [queue addResidencySet:resident];
    }
};
Metal4 &metal4() {
    static Metal4 all;
    return all;
}

// The GPU may use it from now on.
template <class T> T used(T resource) {
    [metal4().resident addAllocation:resource];
    [metal4().resident commit];
    return resource;
}
template <class T> id<MTLBuffer> usedBuffer(const std::vector<T> &values) { return used(buffer(values)); }

id<MTL4CommandBuffer> recorded(void (^record)(id<MTL4CommandBuffer>), id<MTL4CommandAllocator> allocator = metal4().allocator) {
    id<MTL4CommandBuffer> commands = [device newCommandBuffer];
    require(commands, @"no command buffer");
    [commands beginCommandBufferWithAllocator:allocator];
    record(commands);
    [commands endCommandBuffer];
    return commands;
}

// Commits them together, waits, and requires success.
void commit(const std::vector<id<MTL4CommandBuffer>> &all) {
    Metal4 &the = metal4();
    __block NSError *error;
    MTL4CommitOptions *options = [MTL4CommitOptions new];
    dispatch_semaphore_t told = dispatch_semaphore_create(0);
    [options addFeedbackHandler:^(id<MTL4CommitFeedback> feedback) {
        error = feedback.error;
        dispatch_semaphore_signal(told);
    }];
    [the.queue commit:all.data() count:all.size() options:options];
    [the.queue signalEvent:the.done value:++the.commits];
    require([the.done waitUntilSignaledValue:the.commits timeoutMS:10000], @"a commit never ends");
    require(!dispatch_semaphore_wait(told, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC)), @"a commit has no feedback");
    require(!error, @"a commit fails: %@", error);
}
void run(void (^record)(id<MTL4CommandBuffer>)) {
    @autoreleasepool { commit({recorded(record)}); }
}

id<MTL4ArgumentTable> table(NSUInteger buffers, NSUInteger textures = 0, NSUInteger samplers = 0, bool strides = false) {
    MTL4ArgumentTableDescriptor *descriptor = [MTL4ArgumentTableDescriptor new];
    descriptor.maxBufferBindCount = buffers;
    descriptor.maxTextureBindCount = textures;
    descriptor.maxSamplerStateBindCount = samplers;
    descriptor.supportAttributeStrides = strides;
    NSError *error;
    id<MTL4ArgumentTable> made = [device newArgumentTableWithDescriptor:descriptor error:&error];
    require(made, @"no argument table: %@", error);
    return made;
}

MTL4LibraryFunctionDescriptor *named(id<MTLLibrary> library, NSString *name) {
    MTL4LibraryFunctionDescriptor *descriptor = [MTL4LibraryFunctionDescriptor new];
    descriptor.library = library;
    descriptor.name = name;
    return descriptor;
}
MTL4RenderPipelineDescriptor *render4(id<MTLLibrary> functions, MTLPixelFormat format = MTLPixelFormatRGBA32Float) {
    MTL4RenderPipelineDescriptor *descriptor = [MTL4RenderPipelineDescriptor new];
    descriptor.vertexFunctionDescriptor = named(functions, @"v");
    descriptor.fragmentFunctionDescriptor = named(functions, @"f");
    descriptor.colorAttachments[0].pixelFormat = format;
    return descriptor;
}
id<MTLRenderPipelineState> made(MTL4RenderPipelineDescriptor *descriptor) {
    NSError *error;
    id<MTLRenderPipelineState> state = [metal4().compiler newRenderPipelineStateWithDescriptor:descriptor compilerTaskOptions:nil error:&error];
    require(state, @"no render pipeline: %@", error);
    return state;
}
id<MTLComputePipelineState> made(MTL4FunctionDescriptor *function, void (^configure)(MTL4ComputePipelineDescriptor *) = nil) {
    MTL4ComputePipelineDescriptor *descriptor = [MTL4ComputePipelineDescriptor new];
    descriptor.computeFunctionDescriptor = function;
    if (configure) configure(descriptor);
    NSError *error;
    id<MTLComputePipelineState> state = [metal4().compiler newComputePipelineStateWithDescriptor:descriptor compilerTaskOptions:nil error:&error];
    require(state, @"no compute pipeline: %@", error);
    return state;
}

MTL4RenderPassDescriptor *onto(id<MTLTexture> image, MTLClearColor clear = MTLClearColorMake(-1, -1, -1, -1)) {
    MTL4RenderPassDescriptor *pass = [MTL4RenderPassDescriptor new];
    pass.colorAttachments[0].texture = image;
    pass.colorAttachments[0].loadAction = MTLLoadActionClear;
    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
    pass.colorAttachments[0].clearColor = clear;
    return pass;
}

// A dispatch that makes the word word * 10 + digit, late enough for whoever does not wait to see it as it was.
void append(id<MTL4ComputeCommandEncoder> encoder, id<MTLBuffer> word, uint32_t digit) {
    static id<MTLComputePipelineState> state = made(named(library(@R"metal(
kernel void run(device uint *word [[buffer(0)]], constant uint &digit [[buffer(1)]]) {
    uint spun = digit;
    for (uint i = 0; i < 20000; i++) spun = spun * 1664525 + 1013904223;
    if (spun != 1) *word = *word * 10 + digit;
}
)metal"), @"run"));
    static id<MTLBuffer> digits = usedBuffer(std::vector<uint32_t>{0, 1, 2, 3, 4, 5, 6, 7, 8, 9});
    static id<MTL4ArgumentTable> arguments = table(2);
    [arguments setAddress:word.gpuAddress atIndex:0];
    [arguments setAddress:digits.gpuAddress + digit * 4 atIndex:1];
    [encoder setComputePipelineState:state];
    [encoder setArgumentTable:arguments];
    [encoder dispatchThreadgroups:MTLSizeMake(1, 1, 1) threadsPerThreadgroup:MTLSizeMake(1, 1, 1)];
}
// The same, ordered after all that came before it.
void appendNext(id<MTL4CommandBuffer> commands, id<MTLBuffer> word, uint32_t digit) {
    id<MTL4ComputeCommandEncoder> encoder = [commands computeCommandEncoder];
    [encoder barrierAfterQueueStages:MTLStageDispatch beforeStages:MTLStageDispatch visibilityOptions:MTL4VisibilityOptionDevice];
    append(encoder, word, digit);
    [encoder endEncoding];
}

// Tile number i of 8 x 8 on an image of 64 x 64, in the colour values[i].
NSString *const tiles = @R"metal(
struct Out { float4 position [[position]]; float4 color [[flat]]; };
vertex Out v(uint id [[vertex_id]], uint tile [[instance_id]], const device float4 *values [[buffer(0)]]) {
    float2 corner = float2(tile % 8, tile / 8) + float2(id == 1 || id == 3, id >= 2);
    return {place(corner, 8, 0.5), values[tile]};
}
fragment float4 f(Out in [[stage_in]]) { return in.color; }
)metal";
std::vector<Color> tileColors() {
    std::vector<Color> colors(64);
    for (int i = 0; i < 64; i++) colors[size_t(i)] = {float(i), float(i * 3), 1, 1};
    return colors;
}
Color tileColor(int x, int y) {
    const float tile = float(y / 8 * 8 + x / 8);
    return {tile, tile * 3, 1, 1};
}

}  // namespace

CASE("metal4.tables-as-they-are-at-each-draw") {
    // One table serves both stages and changes after every draw; each draw has what was in it then.
    id<MTLRenderPipelineState> state = made(render4(library(@R"metal(
struct Out { float4 position [[position]]; };
vertex Out v(uint id [[vertex_id]], constant uint &tile [[buffer(0)]]) {
    return {place(float2(tile % 8, tile / 8) + float2(id == 1 || id == 3, id >= 2), 8)};
}
fragment float4 f(texture2d<float> image [[texture(3)]], sampler outside [[sampler(1)]], constant float4 &added [[buffer(2)]]) {
    return image.sample(outside, float2(1.5)) + added;
}
)metal")));
    std::vector<id<MTLTexture>> images;
    for (int i = 0; i < 8; i++) {
        images.push_back(used(target(1, 1)));
        const Color color = {float(i + 1), 0, 0, 0};
        fill(images.back(), &color, 16);
    }
    std::vector<id<MTLSamplerState>> samplers;
    for (auto mode : {MTLSamplerAddressModeRepeat, MTLSamplerAddressModeClampToZero}) {
        MTLSamplerDescriptor *descriptor = [MTLSamplerDescriptor new];
        descriptor.sAddressMode = descriptor.tAddressMode = mode;
        descriptor.supportArgumentBuffers = YES;
        samplers.push_back([device newSamplerStateWithDescriptor:descriptor]);
    }
    std::vector<uint32_t> numbers(64);
    for (uint32_t i = 0; i < 64; i++) numbers[i] = i;
    id<MTLBuffer> tile = usedBuffer(numbers), added = usedBuffer(tileColors());
    id<MTLTexture> image = used(target(64, 64));
    run(^(id<MTL4CommandBuffer> commands) {
        id<MTL4RenderCommandEncoder> encoder = [commands renderCommandEncoderWithDescriptor:onto(image)];
        id<MTL4ArgumentTable> arguments = table(3, 4, 2);
        [encoder setRenderPipelineState:state];
        [encoder setArgumentTable:arguments atStages:MTLRenderStageVertex | MTLRenderStageFragment];
        for (NSUInteger i = 0; i < 64; i++) {
            [arguments setAddress:tile.gpuAddress + i * 4 atIndex:0];
            [arguments setAddress:added.gpuAddress + i * 16 atIndex:2];
            [arguments setTexture:images[i % 8].gpuResourceID atIndex:3];
            [arguments setSamplerState:samplers[i / 8 % 2].gpuResourceID atIndex:1];
            [encoder drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
        }
        [encoder endEncoding];
    });
    expectPixels(image, @"tiles", ^Color(int x, int y) {
        Color color = tileColor(x, y);
        if (y / 8 % 2 == 0) color[0] += float(x / 8 + 1);
        return color;
    });
}

CASE("metal4.order") {
    // Nothing waits unless it is told to, by each of the ways there are: within an encoder, before and after one, by a fence, between
    // commits, and between copies and dispatches.
    for (int round = 0; round < 20; round++) {
        id<MTLBuffer> word = used(buffer(4)), copy = used(buffer(4));
        id<MTLFence> fence = [device newFence];
        run(^(id<MTL4CommandBuffer> commands) {
            id<MTL4ComputeCommandEncoder> encoder = [commands computeCommandEncoder];
            append(encoder, word, 1);
            [encoder barrierAfterEncoderStages:MTLStageDispatch beforeEncoderStages:MTLStageDispatch visibilityOptions:MTL4VisibilityOptionDevice];
            append(encoder, word, 2);
            [encoder barrierAfterStages:MTLStageDispatch beforeQueueStages:MTLStageDispatch visibilityOptions:MTL4VisibilityOptionDevice];
            [encoder endEncoding];
            encoder = [commands computeCommandEncoder];
            append(encoder, word, 3);
            [encoder updateFence:fence afterEncoderStages:MTLStageDispatch];
            [encoder endEncoding];
            encoder = [commands computeCommandEncoder];
            [encoder waitForFence:fence beforeEncoderStages:MTLStageDispatch];
            append(encoder, word, 4);
            [encoder endEncoding];
            appendNext(commands, word, 5);
        });
        run(^(id<MTL4CommandBuffer> commands) {
            appendNext(commands, word, 6);
            id<MTL4ComputeCommandEncoder> encoder = [commands computeCommandEncoder];
            [encoder barrierAfterQueueStages:MTLStageDispatch beforeStages:MTLStageBlit visibilityOptions:MTL4VisibilityOptionDevice];
            [encoder copyFromBuffer:word sourceOffset:0 toBuffer:copy destinationOffset:0 size:4];
            [encoder barrierAfterEncoderStages:MTLStageBlit beforeEncoderStages:MTLStageDispatch visibilityOptions:MTL4VisibilityOptionDevice];
            append(encoder, copy, 7);
            [encoder endEncoding];
        });
        require(*contents<uint32_t>(word) == 123456 && *contents<uint32_t>(copy) == 1234567, @"round %d: they ran as %u and %u", round,
                *contents<uint32_t>(word), *contents<uint32_t>(copy));
    }
}

CASE("metal4.order-of-passes") {
    // A slow picture, read by the vertices of the next pass, whose picture is copied out.
    id<MTLRenderPipelineState> paint = made(render4(library(@R"metal(
vertex float4 v(uint id [[vertex_id]]) { return cover(id); }
fragment float4 f(float4 position [[position]], constant float &value [[buffer(0)]]) {
    float spun = position.x;
    for (uint i = 0; i < 300; i++) spun = fract(spun * 1.37 + 0.1);
    return float4(value, spun < 2, 0, 1);
}
)metal")));
    id<MTLRenderPipelineState> show = made(render4(library(@R"metal(
struct Out { float4 position [[position]]; float4 color [[flat]]; };
vertex Out v(uint id [[vertex_id]], texture2d<float> image [[texture(0)]]) { return {cover(id), image.read(uint2(255, 255))}; }
fragment float4 f(Out in [[stage_in]]) { return in.color; }
)metal")));
    id<MTLTexture> slow = used(target(256, 256)), next = used(target(64, 64));
    id<MTLBuffer> value = used(buffer(4)), out = used(buffer(64 * 64 * 16));
    for (int round = 0; round < 20; round++) {
        *contents<float>(value) = float(round + 1);
        run(^(id<MTL4CommandBuffer> commands) {
            id<MTL4ArgumentTable> arguments = table(1, 1);
            [arguments setAddress:value.gpuAddress atIndex:0];
            [arguments setTexture:slow.gpuResourceID atIndex:0];
            id<MTL4RenderCommandEncoder> encoder = [commands renderCommandEncoderWithDescriptor:onto(slow)];
            [encoder setRenderPipelineState:paint];
            [encoder setArgumentTable:arguments atStages:MTLRenderStageFragment];
            [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
            [encoder barrierAfterStages:MTLStageFragment beforeQueueStages:MTLStageVertex visibilityOptions:MTL4VisibilityOptionDevice];
            [encoder endEncoding];
            encoder = [commands renderCommandEncoderWithDescriptor:onto(next)];
            [encoder setRenderPipelineState:show];
            [encoder setArgumentTable:arguments atStages:MTLRenderStageVertex];
            [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
            [encoder endEncoding];
            id<MTL4ComputeCommandEncoder> copying = [commands computeCommandEncoder];
            [copying barrierAfterQueueStages:MTLStageFragment beforeStages:MTLStageBlit visibilityOptions:MTL4VisibilityOptionDevice];
            [copying copyFromTexture:next sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(64, 64, 1)
                            toBuffer:out destinationOffset:0 destinationBytesPerRow:1024 destinationBytesPerImage:65536];
            [copying endEncoding];
        });
        const Color last = contents<Color>(out)[4095];
        require(last == (Color{float(round + 1), 1, 0, 1}), @"round %d: the copy has %@", round, text(last));
    }
}

CASE("metal4.events") {
    // Queues of both kinds take turns on one word, told by an event alone, which the CPU holds back at first.
    id<MTL4CommandQueue> other = [device newMTL4CommandQueue];
    [other addResidencySet:metal4().resident];
    id<MTLSharedEvent> turn = [device newSharedEvent];
    id<MTLBuffer> word = used(buffer(4));
    id<MTL4CommandQueue> queues[] = {metal4().queue, other};
    for (uint64_t i = 0; i < 8; i++) {
        if (i % 3 == 2) {
            id<MTLCommandBuffer> commands = [queue commandBuffer];
            [commands encodeWaitForEvent:turn value:i + 1];
            multiplyAdd(commands, word, 10, uint32_t(i + 1));
            [commands encodeSignalEvent:turn value:i + 2];
            [commands commit];
            continue;
        }
        id<MTL4CommandQueue> its = queues[i % 2];
        id<MTL4CommandBuffer> commands = recorded(^(id<MTL4CommandBuffer> into) { appendNext(into, word, uint32_t(i + 1)); });
        [its waitForEvent:turn value:i + 1];
        [its commit:&commands count:1];
        [its signalEvent:turn value:i + 2];
    }
    usleep(20000);
    expect(!*contents<uint32_t>(word), @"work ran before the event it waits for");
    turn.signaledValue = 1;
    require([turn waitUntilSignaledValue:9 timeoutMS:10000], @"the last turn never comes; the word is %u", *contents<uint32_t>(word));
    expect(*contents<uint32_t>(word) == 12345678, @"they took turns as %u", *contents<uint32_t>(word));
}

CASE("metal4.frames-in-flight") {
    // One command buffer for all frames, and three allocators, each reset once the GPU has done the frame before the last two.
    id<MTL4CommandAllocator> allocators[] = {[device newCommandAllocator], [device newCommandAllocator], [device newCommandAllocator]};
    id<MTL4CommandBuffer> commands = [device newCommandBuffer];
    id<MTLSharedEvent> frames = [device newSharedEvent];
    id<MTLComputePipelineState> state = made(named(library(@"kernel void run(device uint *word [[buffer(0)]]) { *word += 1; }"), @"run"));
    id<MTLBuffer> word = used(buffer(4));
    id<MTL4ArgumentTable> arguments = table(1);
    [arguments setAddress:word.gpuAddress atIndex:0];
    for (uint64_t frame = 1; frame <= 600; frame++) {
        if (frame > 3) require([frames waitUntilSignaledValue:frame - 3 timeoutMS:5000], @"frame %llu never ends", frame - 3);
        [allocators[frame % 3] reset];
        [commands beginCommandBufferWithAllocator:allocators[frame % 3]];
        id<MTL4ComputeCommandEncoder> encoder = [commands computeCommandEncoder];
        [encoder barrierAfterQueueStages:MTLStageDispatch beforeStages:MTLStageDispatch visibilityOptions:MTL4VisibilityOptionDevice];
        [encoder setComputePipelineState:state];
        [encoder setArgumentTable:arguments];
        [encoder dispatchThreads:MTLSizeMake(1, 1, 1) threadsPerThreadgroup:MTLSizeMake(1, 1, 1)];
        [encoder endEncoding];
        [commands endCommandBuffer];
        [metal4().queue commit:&commands count:1];
        [metal4().queue signalEvent:frames value:frame];
    }
    require([frames waitUntilSignaledValue:600 timeoutMS:5000], @"the last frame never ends");
    expect(*contents<uint32_t>(word) == 600, @"%u of 600 frames took effect", *contents<uint32_t>(word));
}

CASE("metal4.feedback") {
    // For a commit of several command buffers once to each handler, on the queue the program names, in the order of the commits.
    static char key;
    MTL4CommandQueueDescriptor *descriptor = [MTL4CommandQueueDescriptor new];
    descriptor.label = @"with feedback";
    dispatch_queue_t mine = dispatch_queue_create("feedback", DISPATCH_QUEUE_SERIAL);
    dispatch_queue_set_specific(mine, &key, &key, nullptr);
    descriptor.feedbackQueue = mine;
    CFBridgingRetain(mine);                            // the descriptor releases it, but never retained it (27.3.1)
    NSError *error;
    id<MTL4CommandQueue> asked = [device newMTL4CommandQueueWithDescriptor:descriptor error:&error];
    require(asked, @"no queue: %@", error);
    expect([asked.label isEqualToString:@"with feedback"], @"the queue is called %@", asked.label);
    [asked addResidencySet:metal4().resident];
    id<MTLBuffer> word = used(buffer(4));
    dispatch_group_t group = dispatch_group_create();
    __block int calls = 0;
    __block double latest = 0;
    for (int i = 0; i < 50; i++) {
        std::vector<id<MTL4CommandBuffer>> three;
        for (uint32_t digit = 1; digit <= 3; digit++) three.push_back(recorded(^(id<MTL4CommandBuffer> commands) { appendNext(commands, word, digit); }));
        MTL4CommitOptions *options = [MTL4CommitOptions new];
        for (int handler = 0; handler < 2; handler++) {
            dispatch_group_enter(group);
            [options addFeedbackHandler:^(id<MTL4CommitFeedback> feedback) {
                if (dispatch_get_specific(&key) != &key) mismatch(@"a handler is not on the program's queue");
                if (feedback.error) mismatch(@"the commit fails: %@", feedback.error);
                if (calls++ / 2 != i) mismatch(@"commit %d is told out of order", i);
                if (feedback.GPUStartTime < latest - 1e-3 * !handler || feedback.GPUEndTime <= feedback.GPUStartTime)
                    mismatch(@"commit %d ran from %f to %f, the one before until %f", i, feedback.GPUStartTime, feedback.GPUEndTime, latest);
                if (handler) latest = feedback.GPUEndTime - 1;
                dispatch_group_leave(group);
            }];
        }
        [asked commit:three.data() count:3 options:options];
    }
    require(!dispatch_group_wait(group, dispatch_time(DISPATCH_TIME_NOW, 20 * NSEC_PER_SEC)), @"only %d of 100 calls came", calls);
}

CASE("metal4.pass-in-parts") {
    // One pass of several encoders, in one command buffer and across three of a commit: cleared once, its samples never in memory, and
    // resolved at the end.
    id<MTLLibrary> functions = library(tiles);
    MTL4RenderPipelineDescriptor *descriptor = render4(functions);
    descriptor.rasterSampleCount = 4;
    id<MTLRenderPipelineState> state = made(descriptor);
    descriptor.vertexFunctionDescriptor = named(library(@"vertex float4 v(uint id [[vertex_id]]) { return cover(id, 0.7); }"), @"v");
    descriptor.fragmentFunctionDescriptor = named(library(@"fragment float4 f() { return float4(7, 8, 9, 10); }"), @"f");
    id<MTLRenderPipelineState> rest = made(descriptor);
    id<MTLComputePipelineState> produce = made(named(library(@R"metal(
kernel void run(device float4 *values [[buffer(0)]], uint at [[thread_position_in_grid]]) { values[at] = float4(at, at * 3, 1, 1); }
)metal"), @"run"));
    MTLTextureDescriptor *samples = textureDescriptor(MTLPixelFormatRGBA32Float, 64, 64, MTLTextureUsageRenderTarget);
    samples.textureType = MTLTextureType2DMultisample;
    samples.sampleCount = 4;
    samples.storageMode = MTLStorageModeMemoryless;
    id<MTLTexture> colors = texture(samples);
    samples.pixelFormat = MTLPixelFormatDepth32Float;
    id<MTLTexture> depth = texture(samples);
    id<MTLDepthStencilState> nearer = depthTest(MTLCompareFunctionLess, true);
    for (bool across : {false, true}) {
        id<MTLTexture> image = used(target(64, 64));
        id<MTLBuffer> values = used(buffer(64 * 16)), out = used(buffer(64 * 64 * 16));
        MTL4RenderPassDescriptor *pass = onto(colors);
        pass.colorAttachments[0].resolveTexture = image;
        pass.colorAttachments[0].storeAction = MTLStoreActionMultisampleResolve;
        pass.depthAttachment.texture = depth;
        pass.depthAttachment.loadAction = MTLLoadActionClear;
        pass.depthAttachment.storeAction = MTLStoreActionDontCare;
        id<MTL4ArgumentTable> arguments = table(1);
        [arguments setAddress:values.gpuAddress atIndex:0];
        void (^before)(id<MTL4CommandBuffer>) = ^(id<MTL4CommandBuffer> commands) {
            id<MTL4ComputeCommandEncoder> encoder = [commands computeCommandEncoder];
            [encoder setComputePipelineState:produce];
            [encoder setArgumentTable:arguments];
            [encoder dispatchThreads:MTLSizeMake(64, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
            [encoder endEncoding];
        };
        void (^part)(id<MTL4CommandBuffer>, int) = ^(id<MTL4CommandBuffer> commands, int which) {
            const MTL4RenderEncoderOptions options = (which ? MTL4RenderEncoderOptionResuming : 0) | (which < 2 ? MTL4RenderEncoderOptionSuspending : 0);
            id<MTL4RenderCommandEncoder> encoder = [commands renderCommandEncoderWithDescriptor:pass options:options];
            if (!which) [encoder barrierAfterQueueStages:MTLStageDispatch beforeStages:MTLStageVertex visibilityOptions:MTL4VisibilityOptionDevice];
            [encoder setDepthStencilState:nearer];
            [encoder setArgumentTable:arguments atStages:MTLRenderStageVertex];
            [encoder setRenderPipelineState:which < 2 ? state : rest];
            if (which < 2) [encoder drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4 instanceCount:16 baseInstance:NSUInteger(which * 32)];
            else [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
            [encoder endEncoding];
        };
        void (^after)(id<MTL4CommandBuffer>) = ^(id<MTL4CommandBuffer> commands) {
            id<MTL4ComputeCommandEncoder> encoder = [commands computeCommandEncoder];
            [encoder barrierAfterQueueStages:MTLStageFragment beforeStages:MTLStageBlit visibilityOptions:MTL4VisibilityOptionDevice];
            [encoder copyFromTexture:image sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(64, 64, 1)
                            toBuffer:out destinationOffset:0 destinationBytesPerRow:1024 destinationBytesPerImage:65536];
            [encoder endEncoding];
        };
        if (across)
            commit({recorded(^(id<MTL4CommandBuffer> commands) { before(commands); part(commands, 0); }),
                    recorded(^(id<MTL4CommandBuffer> commands) { part(commands, 1); }),
                    recorded(^(id<MTL4CommandBuffer> commands) { part(commands, 2); after(commands); })});
        else
            run(^(id<MTL4CommandBuffer> commands) {
                before(commands);
                for (int which = 0; which < 3; which++) part(commands, which);
                after(commands);
            });
        const Color *first = contents<Color>(out);
        expectPixels({first, first + 4096}, 64, across ? @"across command buffers" : @"in one command buffer", ^Color(int x, int y) {
            return y / 8 % 4 < 2 ? tileColor(x, y) : Color{7, 8, 9, 10};
        });
    }
}

CASE("metal4.timestamps") {
    MTL4CounterHeapDescriptor *descriptor = [MTL4CounterHeapDescriptor new];
    descriptor.type = MTL4CounterHeapTypeTimestamp;
    descriptor.count = 8;
    metal4();
    NSError *error;
    id<MTL4CounterHeap> heap = [device newCounterHeapWithDescriptor:descriptor error:&error];
    require(heap && heap.count == 8, @"no heap of eight: %@", error);
    expect([device sizeOfCounterHeapEntry:MTL4CounterHeapTypeTimestamp] == 8, @"an entry has %lu bytes",
           [device sizeOfCounterHeapEntry:MTL4CounterHeapTypeTimestamp]);
    const double frequency = double([device queryTimestampFrequency]);
    id<MTLBuffer> word = used(buffer(4)), out = used(buffer(64));
    id<MTLRenderPipelineState> state = made(render4(library(tiles)));
    id<MTLTexture> image = used(target(64, 64));
    id<MTLBuffer> values = usedBuffer(tileColors());
    id<MTL4ArgumentTable> arguments = table(1);
    [arguments setAddress:values.gpuAddress atIndex:0];
    [heap invalidateCounterRange:NSMakeRange(0, 8)];
    MTLTimestamp cpuBefore, gpuBefore, cpuAfter, gpuAfter;
    [device sampleTimestamps:&cpuBefore gpuTimestamp:&gpuBefore];
    run(^(id<MTL4CommandBuffer> commands) {
        [commands writeTimestampIntoHeap:heap atIndex:0];
        id<MTL4ComputeCommandEncoder> encoder = [commands computeCommandEncoder];
        append(encoder, word, 1);
        [encoder writeTimestampWithGranularity:MTL4TimestampGranularityPrecise intoHeap:heap atIndex:1];
        [encoder endEncoding];
        id<MTL4RenderCommandEncoder> drawing = [commands renderCommandEncoderWithDescriptor:onto(image)];
        [drawing barrierAfterQueueStages:MTLStageDispatch beforeStages:MTLStageVertex visibilityOptions:MTL4VisibilityOptionNone];
        [drawing setRenderPipelineState:state];
        [drawing setArgumentTable:arguments atStages:MTLRenderStageVertex];
        [drawing drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4 instanceCount:64];
        [drawing writeTimestampWithGranularity:MTL4TimestampGranularityPrecise afterStage:MTLRenderStageFragment intoHeap:heap atIndex:2];
        [drawing endEncoding];
        [commands writeTimestampIntoHeap:heap atIndex:3];
        [commands resolveCounterHeap:heap withRange:NSMakeRange(1, 4) intoBuffer:MTL4BufferRangeMake(out.gpuAddress + 8, 32) waitFence:nil
                         updateFence:nil];
    });
    [device sampleTimestamps:&cpuAfter gpuTimestamp:&gpuAfter];
    NSData *all = [heap resolveCounterRange:NSMakeRange(0, 8)];
    require(all.length == 64, @"the CPU gets %lu bytes", all.length);
    const uint64_t *times = static_cast<const uint64_t *>(all.bytes), *resolved = contents<uint64_t>(out);
    expect(gpuBefore <= times[0] && times[0] < times[1] && times[1] <= times[2] && times[2] <= times[3] && times[3] <= gpuAfter,
           @"between %llu and %llu came %llu, %llu, %llu, %llu", gpuBefore, gpuAfter, times[0], times[1], times[2], times[3]);
    expect(!times[4] && !times[7], @"entries nobody wrote are %llu and %llu", times[4], times[7]);
    expect(!resolved[0] && !memcmp(resolved + 1, times + 1, 32), @"the GPU copies %llu, %llu, %llu, %llu", resolved[1], resolved[2], resolved[3],
           resolved[4]);
    const double gpu = double(gpuAfter - gpuBefore) / frequency, cpu = double(cpuAfter - cpuBefore) / 1e9;
    expect(fabs(gpu - cpu) < 0.05 * cpu + 1e-4, @"%g s of the CPU are %g s of the GPU, at %g Hz", cpu, gpu, frequency);
}

CASE("metal4.arguments-from-the-gpu") {
    // Draws and dispatches whose counts a kernel has written, and commands kept in a buffer.
    id<MTLLibrary> functions = library(@R"metal(
kernel void run(device uint *out [[buffer(0)]]) {
    const uint draw[] = {4, 16, 0, 0}, indexed[] = {4, 16, 2, 0, 16}, groups[] = {2, 3, 1};
    for (uint i = 0; i < 4; i++) out[i] = draw[i];
    for (uint i = 0; i < 5; i++) out[4 + i] = indexed[i];
    for (uint i = 0; i < 3; i++) out[9 + i] = groups[i];
}
kernel void count(device atomic_uint *sum [[buffer(0)]]) { atomic_fetch_add_explicit(sum, 1, memory_order_relaxed); }
)metal");
    id<MTLComputePipelineState> write = made(named(functions, @"run")), count = made(named(functions, @"count"));
    MTL4RenderPipelineDescriptor *descriptor = render4(library(tiles));
    descriptor.supportIndirectCommandBuffers = MTL4IndirectCommandBufferSupportStateEnabled;
    id<MTLRenderPipelineState> state = made(descriptor);
    id<MTLBuffer> counts = used(buffer(48)), sum = used(buffer(4)), values = usedBuffer(tileColors());
    id<MTLBuffer> indices = usedBuffer(std::vector<uint16_t>{9, 9, 0, 1, 2, 3, 0, 0});
    MTLIndirectCommandBufferDescriptor *kept = [MTLIndirectCommandBufferDescriptor new];
    kept.commandTypes = MTLIndirectCommandTypeDraw;
    kept.maxVertexBufferBindCount = 1;
    id<MTLIndirectCommandBuffer> commandsKept = used([device newIndirectCommandBufferWithDescriptor:kept maxCommandCount:4 options:0]);
    for (NSUInteger i = 0; i < 4; i++) {
        id<MTLIndirectRenderCommand> command = [commandsKept indirectRenderCommandAtIndex:i];
        [command setRenderPipelineState:state];
        [command setVertexBuffer:values offset:0 atIndex:0];
        [command drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4 instanceCount:8 baseInstance:32 + i * 8];
    }
    id<MTLBuffer> range = usedBuffer(std::vector<uint32_t>{2, 2});
    id<MTLTexture> image = used(target(64, 64));
    run(^(id<MTL4CommandBuffer> commands) {
        id<MTL4ArgumentTable> arguments = table(1);
        [arguments setAddress:counts.gpuAddress atIndex:0];
        id<MTL4ComputeCommandEncoder> encoder = [commands computeCommandEncoder];
        [encoder setArgumentTable:arguments];
        [encoder setComputePipelineState:write];
        [encoder dispatchThreadgroups:MTLSizeMake(1, 1, 1) threadsPerThreadgroup:MTLSizeMake(1, 1, 1)];
        [encoder barrierAfterEncoderStages:MTLStageDispatch beforeEncoderStages:MTLStageDispatch visibilityOptions:MTL4VisibilityOptionDevice];
        [arguments setAddress:sum.gpuAddress atIndex:0];
        [encoder setComputePipelineState:count];
        [encoder dispatchThreadgroupsWithIndirectBuffer:counts.gpuAddress + 36 threadsPerThreadgroup:MTLSizeMake(4, 2, 1)];
        [encoder endEncoding];
        id<MTL4RenderCommandEncoder> drawing = [commands renderCommandEncoderWithDescriptor:onto(image)];
        [drawing barrierAfterQueueStages:MTLStageDispatch beforeStages:MTLStageVertex visibilityOptions:MTL4VisibilityOptionDevice];
        [arguments setAddress:values.gpuAddress atIndex:0];
        [drawing setArgumentTable:arguments atStages:MTLRenderStageVertex];
        [drawing setRenderPipelineState:state];
        [drawing drawPrimitives:MTLPrimitiveTypeTriangleStrip indirectBuffer:counts.gpuAddress];
        [drawing drawIndexedPrimitives:MTLPrimitiveTypeTriangleStrip indexType:MTLIndexTypeUInt16 indexBuffer:indices.gpuAddress
                     indexBufferLength:indices.length indirectBuffer:counts.gpuAddress + 16];
        [drawing executeCommandsInBuffer:commandsKept withRange:NSMakeRange(0, 2)];
        [drawing executeCommandsInBuffer:commandsKept indirectBuffer:range.gpuAddress];
        [drawing endEncoding];
    });
    expect(*contents<uint32_t>(sum) == 48, @"%u threads ran, not 48", *contents<uint32_t>(sum));
    expectPixels(image, @"tiles", ^Color(int x, int y) { return tileColor(x, y); });
}

CASE("metal4.copies") {
    // Between buffers and textures, with levels made on the way, all in one encoder that also dispatches.
    constexpr NSUInteger row = 64 * 4;
    std::vector<uint32_t> pixels(64 * 64);
    for (size_t i = 0; i < pixels.size(); i++) pixels[i] = 0xff000000 | uint32_t(i / 64 / 2 * 16 + i % 64 / 2);     // the same in blocks of 2 x 2
    MTLTextureDescriptor *descriptor = textureDescriptor(MTLPixelFormatRGBA8Unorm, 64, 64, anyUse);
    descriptor.mipmapLevelCount = 3;
    id<MTLTexture> leveled = used(texture(descriptor)), small = used(target(32, 32, MTLPixelFormatRGBA8Unorm));
    id<MTLBuffer> source = usedBuffer(pixels), middle = used(buffer(row * 32)), out = used(buffer(row * 32));
    id<MTLComputePipelineState> invert = made(named(library(@R"metal(
kernel void run(const device uint *from [[buffer(0)]], device uint *to [[buffer(1)]], uint at [[thread_position_in_grid]]) { to[at] = ~from[at]; }
)metal"), @"run"));
    id<MTL4ArgumentTable> arguments = table(2);
    [arguments setAddress:middle.gpuAddress atIndex:0];
    [arguments setAddress:out.gpuAddress atIndex:1];
    run(^(id<MTL4CommandBuffer> commands) {
        id<MTL4ComputeCommandEncoder> encoder = [commands computeCommandEncoder];
        void (^then)(MTLStages) = ^(MTLStages next) {
            [encoder barrierAfterEncoderStages:MTLStageBlit beforeEncoderStages:next visibilityOptions:MTL4VisibilityOptionDevice];
        };
        [encoder fillBuffer:middle range:NSMakeRange(0, middle.length) value:0x5a];
        [encoder copyFromBuffer:source sourceOffset:0 sourceBytesPerRow:row sourceBytesPerImage:row * 64 sourceSize:MTLSizeMake(64, 64, 1)
                      toTexture:leveled destinationSlice:0 destinationLevel:0 destinationOrigin:MTLOriginMake(0, 0, 0)];
        then(MTLStageBlit);
        [encoder generateMipmapsForTexture:leveled];
        then(MTLStageBlit);
        [encoder copyFromTexture:leveled sourceSlice:0 sourceLevel:1 toTexture:small destinationSlice:0 destinationLevel:0 sliceCount:1 levelCount:1];
        then(MTLStageBlit);
        [encoder copyFromTexture:small sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(32, 32, 1)
                        toBuffer:middle destinationOffset:0 destinationBytesPerRow:128 destinationBytesPerImage:128 * 32];
        then(MTLStageDispatch);
        [encoder setComputePipelineState:invert];
        [encoder setArgumentTable:arguments];
        [encoder dispatchThreads:MTLSizeMake(2048, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
        [encoder endEncoding];
    });
    for (uint32_t i = 0; i < 2048; i++) {
        const uint32_t want = i < 1024 ? ~(0xff000000 | (i / 32 * 16 + i % 32)) : ~0x5a5a5a5au, got = contents<uint32_t>(out)[i];
        require(got == want, @"word %u is %#x, not %#x", i, got, want);
    }
}

CASE("metal4.compiler") {
    // Functions named, specialized, stitched and linked; pipelines that say what they take; and the same made while the program goes on.
    id<MTL4Compiler> compiler = metal4().compiler;
    NSError *error;
    MTL4LibraryDescriptor *source = [MTL4LibraryDescriptor new];
    source.source = @R"metal(
#include <metal_stdlib>
using namespace metal;
constant uint factor [[function_constant(0)]];
[[visible]] uint shared(uint a, uint b);
[[stitchable]] uint plus(uint a, uint b) { return a + b; }
[[stitchable]] uint times(uint a, uint b) { return a * b; }
kernel void run(device uint *out [[buffer(1)]]) { *out = shared(2, 3) * factor; }
)metal";
    source.name = @"mine";
    id<MTLLibrary> functions = [compiler newLibraryWithDescriptor:source error:&error];
    require(functions, @"no library: %@", error);
    MTL4SpecializedFunctionDescriptor *special = [MTL4SpecializedFunctionDescriptor new];
    special.functionDescriptor = named(functions, @"run");
    special.constantValues = [MTLFunctionConstantValues new];
    const uint32_t factor = 100;
    [special.constantValues setConstantValue:&factor type:MTLDataTypeUInt atIndex:0];
    MTLFunctionStitchingInputNode *x = [[MTLFunctionStitchingInputNode alloc] initWithArgumentIndex:0];
    MTLFunctionStitchingInputNode *y = [[MTLFunctionStitchingInputNode alloc] initWithArgumentIndex:1];
    MTLFunctionStitchingFunctionNode *sum = [[MTLFunctionStitchingFunctionNode alloc] initWithName:@"plus" arguments:@[x, y] controlDependencies:@[]];
    MTLFunctionStitchingFunctionNode *product = [[MTLFunctionStitchingFunctionNode alloc] initWithName:@"times" arguments:@[sum, y]
                                                                                   controlDependencies:@[]];
    MTL4StitchedFunctionDescriptor *stitched = [MTL4StitchedFunctionDescriptor new];
    stitched.functionGraph = [[MTLFunctionStitchingGraph alloc] initWithFunctionName:@"shared" nodes:@[sum] outputNode:product attributes:@[]];
    stitched.functionDescriptors = @[named(functions, @"plus"), named(functions, @"times")];
    MTL4ComputePipelineDescriptor *descriptor = [MTL4ComputePipelineDescriptor new];
    descriptor.computeFunctionDescriptor = special;
    descriptor.staticLinkingDescriptor.privateFunctionDescriptors = @[stitched];
    if (!descriptor.staticLinkingDescriptor.privateFunctionDescriptors) {
        MTL4StaticLinkingDescriptor *links = [MTL4StaticLinkingDescriptor new];
        links.privateFunctionDescriptors = @[stitched];
        descriptor.staticLinkingDescriptor = links;
    }
    descriptor.options = [MTL4PipelineOptions new];
    descriptor.options.shaderReflection = MTL4ShaderReflectionBindingInfo;
    __block id<MTLComputePipelineState> later;
    __block NSError *why;
    id<MTL4CompilerTask> task = [compiler newComputePipelineStateWithDescriptor:descriptor compilerTaskOptions:nil
                                                              completionHandler:^(id<MTLComputePipelineState> state, NSError *problem) {
        later = state;
        why = problem;
    }];
    require(task && task.compiler == compiler, @"no task of the compiler");
    [task waitUntilCompleted];
    require(later, @"the task ends without a pipeline: %@", why);
    expect(task.status == MTL4CompilerTaskStatusFinished, @"a finished task has the status %ld", task.status);
    id<MTLComputePipelineState> now = [compiler newComputePipelineStateWithDescriptor:descriptor compilerTaskOptions:nil error:&error];
    require(now, @"no pipeline: %@", error);
    expect(now.reflection.bindings.count == 1 && now.reflection.bindings[0].index == 1 && [now.reflection.bindings[0].name isEqualToString:@"out"],
           @"it says it takes %@", now.reflection.bindings);
    id<MTLBuffer> out = used(buffer(8));
    run(^(id<MTL4CommandBuffer> commands) {
        id<MTL4ComputeCommandEncoder> encoder = [commands computeCommandEncoder];
        id<MTL4ArgumentTable> arguments = table(2);
        [encoder setArgumentTable:arguments];
        for (id<MTLComputePipelineState> state in @[now, later]) {
            [arguments setAddress:out.gpuAddress + (state == later) * 4 atIndex:1];
            [encoder setComputePipelineState:state];
            [encoder dispatchThreadgroups:MTLSizeMake(1, 1, 1) threadsPerThreadgroup:MTLSizeMake(1, 1, 1)];
        }
        [encoder endEncoding];
    });
    expect(contents<uint32_t>(out)[0] == 1500 && contents<uint32_t>(out)[1] == 1500, @"they give %u and %u", contents<uint32_t>(out)[0],
           contents<uint32_t>(out)[1]);
    descriptor.computeFunctionDescriptor = named(functions, @"missing");
    expect(![compiler newComputePipelineStateWithDescriptor:descriptor compilerTaskOptions:nil error:&error] && error.localizedDescription.length,
           @"a pipeline of a function that is not there");
}

CASE("metal4.pipelines-finished-later") {
    // One pipeline without its attachment, and from it two with one: different formats, blending and masks.
    MTL4RenderPipelineDescriptor *descriptor = render4(library(@R"metal(
vertex float4 v(uint id [[vertex_id]]) { return cover(id); }
fragment float4 f() { return float4(0.5, 0.25, 1, 0.5); }
)metal"), MTLPixelFormatUnspecialized);
    descriptor.colorAttachments[0].blendingState = MTL4BlendStateUnspecialized;
    descriptor.colorAttachments[0].writeMask = MTLColorWriteMaskUnspecialized;
    id<MTLRenderPipelineState> open = made(descriptor);
    MTL4RenderPipelineDescriptor *rest = (MTL4RenderPipelineDescriptor *)[open newRenderPipelineDescriptorForSpecialization];
    require(rest, @"the pipeline has no descriptor to specialize it with");
    auto draw = [&](MTLPixelFormat format, NSString *what, Color want, void (^configure)(MTL4RenderPipelineColorAttachmentDescriptor *)) {
        rest.colorAttachments[0].pixelFormat = format;
        configure(rest.colorAttachments[0]);
        NSError *error;
        id<MTLRenderPipelineState> state = [metal4().compiler newRenderPipelineStateBySpecializationWithDescriptor:rest pipeline:open error:&error];
        require(state, @"%@: no pipeline: %@", what, error);
        id<MTLTexture> image = used(target(16, 16, format));
        run(^(id<MTL4CommandBuffer> commands) {
            id<MTL4RenderCommandEncoder> encoder = [commands renderCommandEncoderWithDescriptor:onto(image, MTLClearColorMake(1, 1, 0, 1))];
            [encoder setRenderPipelineState:state];
            [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
            [encoder endEncoding];
        });
        expectPixels(image, what, ^Color(int, int) { return want; }, 0.003f);
    };
    draw(MTLPixelFormatRGBA32Float, @"blended", {0.75f, 0.625f, 0.5f, 0.75f}, ^(MTL4RenderPipelineColorAttachmentDescriptor *one) {
        one.blendingState = MTL4BlendStateEnabled;
        one.sourceRGBBlendFactor = one.sourceAlphaBlendFactor = MTLBlendFactorSourceAlpha;
        one.destinationRGBBlendFactor = one.destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
        one.writeMask = MTLColorWriteMaskAll;
    });
    draw(MTLPixelFormatRGBA8Unorm, @"masked", {0.5f, 1, 0, 1}, ^(MTL4RenderPipelineColorAttachmentDescriptor *one) {
        one.blendingState = MTL4BlendStateDisabled;
        one.writeMask = MTLColorWriteMaskRed;
    });
    // Only the blending is open; what is said of the rest does not count, and what nobody says has its default.
    descriptor.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
    descriptor.colorAttachments[0].writeMask = MTLColorWriteMaskRed;
    descriptor.colorAttachments[0].sourceRGBBlendFactor = MTLBlendFactorSourceAlpha;
    descriptor.colorAttachments[0].destinationRGBBlendFactor = MTLBlendFactorUnspecialized;
    open = made(descriptor);
    rest = [MTL4RenderPipelineDescriptor new];
    draw(MTLPixelFormatRGBA8Unorm, @"blended alone", {0.25f, 1, 0, 1}, ^(MTL4RenderPipelineColorAttachmentDescriptor *one) {
        one.blendingState = MTL4BlendStateEnabled;
        one.destinationRGBBlendFactor = MTLBlendFactorUnspecialized;
        one.writeMask = MTLColorWriteMaskAll;
    });
}

CASE("metal4.depth-alone") {
    // A pass without colours whose fragments decide what stays, and which counts the samples that pass.
    id<MTLLibrary> functions = library(@R"metal(
vertex float4 v(uint id [[vertex_id]]) { return cover(id, 0.25); }
fragment void f(float4 position [[position]]) { if (uint(position.x) % 4 == 0) discard_fragment(); }
)metal");
    id<MTLRenderPipelineState> state = made(render4(functions, MTLPixelFormatInvalid));
    id<MTLTexture> depth = used(target(64, 64, MTLPixelFormatDepth32Float));
    id<MTLBuffer> counted = used(buffer(16));
    MTL4RenderPassDescriptor *pass = [MTL4RenderPassDescriptor new];
    pass.depthAttachment.texture = depth;
    pass.depthAttachment.loadAction = MTLLoadActionClear;
    pass.depthAttachment.storeAction = MTLStoreActionStore;
    pass.visibilityResultBuffer = counted;
    id<MTLDepthStencilState> nearer = depthTest(MTLCompareFunctionLess, true);
    run(^(id<MTL4CommandBuffer> commands) {
        id<MTL4RenderCommandEncoder> encoder = [commands renderCommandEncoderWithDescriptor:pass];
        [encoder setRenderPipelineState:state];
        [encoder setDepthStencilState:nearer];
        [encoder setVisibilityResultMode:MTLVisibilityResultModeCounting offset:8];
        [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [encoder endEncoding];
    });
    expect(contents<uint64_t>(counted)[1] == 64 * 48, @"%llu samples passed, not %d", contents<uint64_t>(counted)[1], 64 * 48);
    const std::vector<float> values = depths(depth);
    for (size_t i = 0; i < values.size(); i++)
        require(values[i] == (i % 4 ? 0.25f : 1.f), @"the depth at (%zu, %zu) is %g", i % 64, i / 64, values[i]);
}

CASE("metal4.vertices-by-address") {
    // Fetched by the vertex descriptor from the last bytes of a buffer, with a stride given at the draw.
    MTL4RenderPipelineDescriptor *descriptor = render4(library(@R"metal(
struct In { float2 corner [[attribute(0)]]; float3 color [[attribute(1)]]; };
struct Out { float4 position [[position]]; float3 color; };
vertex Out v(In in [[stage_in]]) { return {float4(in.corner, 0, 1), in.color}; }
fragment float4 f(Out in [[stage_in]]) { return float4(in.color, 1); }
)metal"));
    MTLVertexDescriptor *vertices = [MTLVertexDescriptor vertexDescriptor];
    vertices.attributes[0].format = MTLVertexFormatFloat2;
    vertices.attributes[0].bufferIndex = 5;
    vertices.attributes[1].format = MTLVertexFormatFloat3;
    vertices.attributes[1].offset = 8;
    vertices.attributes[1].bufferIndex = 5;
    vertices.layouts[5].stride = MTLBufferLayoutStrideDynamic;
    descriptor.vertexDescriptor = vertices;
    id<MTLRenderPipelineState> state = made(descriptor);
    for (NSUInteger stride : {20, 32}) {
        id<MTLBuffer> bytes = used(buffer(16384));
        const NSUInteger start = 16384 - 3 * stride - 20;              // the last vertex ends the buffer
        for (NSUInteger i = 0; i < 4; i++) {
            const float vertex[] = {i & 1 ? 1.f : -1.f, i & 2 ? 1.f : -1.f, 4, 5, 6};
            memcpy(contents<char>(bytes) + start + i * stride, vertex, sizeof vertex);
        }
        id<MTLTexture> image = used(target(16, 16));
        id<MTL4ArgumentTable> arguments = table(6, 0, 0, true);
        [arguments setAddress:bytes.gpuAddress + start attributeStride:stride atIndex:5];
        run(^(id<MTL4CommandBuffer> commands) {
            id<MTL4RenderCommandEncoder> encoder = [commands renderCommandEncoderWithDescriptor:onto(image)];
            [encoder setRenderPipelineState:state];
            [encoder setArgumentTable:arguments atStages:MTLRenderStageVertex];
            [encoder drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
            [encoder endEncoding];
        });
        expectPixels(image, [NSString stringWithFormat:@"a stride of %lu", stride], ^Color(int, int) { return {4, 5, 6, 1}; });
    }
}

CASE("metal4.pictures-in-a-table") {
    // Surfaces the GPU cannot simply read, by nothing but their resource IDs: rows it cannot reach where they are, and codes of an
    // extended range.
    metal4();
    constexpr NSUInteger width = 33, height = 40;
    id<MTLRenderPipelineState> state = made(render4(library(@R"metal(
vertex float4 v(uint id [[vertex_id]]) { return cover(id); }
fragment float4 f(float4 position [[position]], texture2d<float> image [[texture(0)]]) { return image.read(uint2(position.xy)); }
)metal")));
    const auto show = [&](uint32_t code, NSUInteger bytesPerPixel, MTLPixelFormat format, void (^write)(void *pixel, int x, int y), Expected want) {
        const NSUInteger row = (width * bytesPerPixel + 15) / 16 * 16;
        IOSurfaceRef surface = IOSurfaceCreate((__bridge CFDictionaryRef)@{
            (id)kIOSurfaceWidth: @(width), (id)kIOSurfaceHeight: @(height), (id)kIOSurfacePixelFormat: @(code),
            (id)kIOSurfaceBytesPerElement: @(bytesPerPixel), (id)kIOSurfaceBytesPerRow: @(row),
        });
        require(surface, @"no surface of the format %#x", code);
        IOSurfaceLock(surface, 0, nullptr);
        char *base = static_cast<char *>(IOSurfaceGetBaseAddress(surface));
        for (NSUInteger y = 0; y < height; y++)
            for (NSUInteger x = 0; x < width; x++) write(base + y * row + x * bytesPerPixel, int(x), int(y));
        IOSurfaceUnlock(surface, 0, nullptr);
        MTLTextureDescriptor *descriptor = textureDescriptor(format, width, height, MTLTextureUsageShaderRead);
        descriptor.storageMode = MTLStorageModeShared;
        id<MTLTexture> picture = [device newTextureWithDescriptor:descriptor iosurface:surface plane:0], image = used(target(width, height));
        require(picture, @"no texture of the format %lu", format);
        id<MTL4ArgumentTable> arguments = table(0, 1);
        [arguments setTexture:picture.gpuResourceID atIndex:0];
        run(^(id<MTL4CommandBuffer> commands) {
            id<MTL4RenderCommandEncoder> encoder = [commands renderCommandEncoderWithDescriptor:onto(image)];
            [encoder setRenderPipelineState:state];
            [encoder setArgumentTable:arguments atStages:MTLRenderStageFragment];
            [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
            [encoder endEncoding];
        });
        expectPixels(image, [NSString stringWithFormat:@"the format %lu", format], want, 0.002f);
        CFRelease(surface);
    };
    show('BGRA', 4, MTLPixelFormatBGRA8Unorm, ^(void *pixel, int x, int y) {
        *static_cast<uint32_t *>(pixel) = 0xff000000 | uint32_t(x * 7) << 16 | uint32_t(y * 6) << 8;
    }, ^Color(int x, int y) { return {float(x * 7) / 255, float(y * 6) / 255, 0, 1}; });
    show('w40a', 8, MTLPixelFormatBGRA10_XR, ^(void *pixel, int x, int y) {
        const uint16_t codes[] = {uint16_t(384 << 6), uint16_t((384 + y * 10) << 6), uint16_t(x * 27 << 6), uint16_t(894 << 6)};
        memcpy(pixel, codes, sizeof codes);
    }, ^Color(int x, int y) { return {float(x * 27 - 384) / 510, float(y * 10) / 510, 0, 1}; });
}

CASE("metal4.drawables") {
    // The frames of a layer, from the queue that waits for each and hands it back.
    CAMetalLayer *layer = [CAMetalLayer layer];
    layer.device = device;
    layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
    layer.framebufferOnly = NO;
    layer.drawableSize = CGSizeMake(64, 64);
    [metal4().queue addResidencySet:layer.residencySet];
    id<MTLRenderPipelineState> state = made(render4(library(tiles), MTLPixelFormatBGRA8Unorm));
    std::vector<Color> colors = tileColors();
    for (Color &one : colors) one = {one[0] / 255, one[1] / 255, 1, 1};
    id<MTLBuffer> values = usedBuffer(colors), out = used(buffer(64 * 64 * 4));
    id<MTL4ArgumentTable> arguments = table(1);
    [arguments setAddress:values.gpuAddress atIndex:0];
    for (int frame = 0; frame < 30; frame++) {
        @autoreleasepool {
            id<CAMetalDrawable> drawable = [layer nextDrawable];
            require(drawable, @"no drawable for frame %d", frame);
            memset(out.contents, 0, out.length);
            [metal4().queue waitForDrawable:drawable];
            run(^(id<MTL4CommandBuffer> commands) {
                id<MTL4RenderCommandEncoder> encoder = [commands renderCommandEncoderWithDescriptor:onto(drawable.texture)];
                [encoder setRenderPipelineState:state];
                [encoder setArgumentTable:arguments atStages:MTLRenderStageVertex];
                [encoder drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4 instanceCount:64];
                [encoder endEncoding];
                id<MTL4ComputeCommandEncoder> copying = [commands computeCommandEncoder];
                [copying barrierAfterQueueStages:MTLStageFragment beforeStages:MTLStageBlit visibilityOptions:MTL4VisibilityOptionDevice];
                [copying copyFromTexture:drawable.texture sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0)
                              sourceSize:MTLSizeMake(64, 64, 1) toBuffer:out destinationOffset:0 destinationBytesPerRow:256
                    destinationBytesPerImage:256 * 64];
                [copying endEncoding];
            });
            [metal4().queue signalDrawable:drawable];
            [drawable present];
            const uint32_t *pixels = contents<uint32_t>(out);
            require(pixels[0] == 0xff0000ff && pixels[4095] == 0xff3fbdff, @"frame %d has %#x and %#x", frame, pixels[0], pixels[4095]);
        }
    }
}

CASE("fault.metal4-feedback", 60) {
    // A kernel that never ends fails its commit and no other, and says so.
    id<MTLComputePipelineState> endless = made(named(library(@R"metal(
kernel void run(device atomic_uint *words [[buffer(0)]]) {
    while (atomic_load_explicit(&words[0], memory_order_relaxed) == 0) atomic_fetch_add_explicit(&words[1], 1, memory_order_relaxed);
}
)metal"), @"run"));
    id<MTLBuffer> words = used(buffer(8)), word = used(buffer(4));
    id<MTL4ArgumentTable> arguments = table(1);
    [arguments setAddress:words.gpuAddress atIndex:0];
    id<MTL4CommandBuffer> hung = recorded(^(id<MTL4CommandBuffer> commands) {
        id<MTL4ComputeCommandEncoder> encoder = [commands computeCommandEncoder];
        [encoder setComputePipelineState:endless];
        [encoder setArgumentTable:arguments];
        [encoder dispatchThreadgroups:MTLSizeMake(1, 1, 1) threadsPerThreadgroup:MTLSizeMake(1, 1, 1)];
        [encoder endEncoding];
    });
    __block NSError *error;
    dispatch_semaphore_t told = dispatch_semaphore_create(0);
    MTL4CommitOptions *options = [MTL4CommitOptions new];
    [options addFeedbackHandler:^(id<MTL4CommitFeedback> feedback) {
        error = feedback.error;
        dispatch_semaphore_signal(told);
    }];
    [metal4().queue commit:&hung count:1 options:options];
    require(!dispatch_semaphore_wait(told, dispatch_time(DISPATCH_TIME_NOW, 30 * NSEC_PER_SEC)), @"an endless kernel has no feedback");
    require(error, @"an endless kernel succeeds");
    expect([error.domain isEqualToString:MTL4CommandQueueErrorDomain] && error.code == MTL4CommandQueueErrorTimeout, @"the error is %@", error);
    run(^(id<MTL4CommandBuffer> commands) { appendNext(commands, word, 7); });
    expect(*contents<uint32_t>(word) == 7, @"the next commit gives %u", *contents<uint32_t>(word));
}
