// SPDX-License-Identifier: BSD-2-Clause-Patent
// What the device says about itself, tried out: each YES by a small program, each limit at its edge, each NO by asking anyway.
#import "../Gpu.h"

namespace {

// Ends the case: a feature the device does not claim has to be refused with a reason, not made and not dropped in silence.
[[noreturn]] void expectRefusal(NSString *query, id made, NSError *error) {
    require(!made, @"%@ is NO, yet the object is made", query);
    require(error.localizedDescription.length, @"%@ is NO, and the refusal has no reason", query);
    refused(@"%@", error.localizedDescription);
}

float oneValue(NSString *expression, NSString *arguments, void (^bind)(id<MTLComputeCommandEncoder>)) {
    id<MTLComputePipelineState> state =
        kernel([NSString stringWithFormat:@"kernel void run(device float *out [[buffer(0)]], %@) { *out = %@; }\n", arguments, expression]);
    id<MTLBuffer> out = buffer(4);
    dispatch(state, MTLSizeMake(1, 1, 1), ^(id<MTLComputeCommandEncoder> encoder) {
        [encoder setBuffer:out offset:0 atIndex:0];
        bind(encoder);
    });
    return *contents<float>(out);
}

id<MTLSamplerState> linearSampler() {
    MTLSamplerDescriptor *descriptor = [MTLSamplerDescriptor new];
    descriptor.minFilter = descriptor.magFilter = MTLSamplerMinMagFilterLinear;
    descriptor.mipFilter = MTLSamplerMipFilterLinear;
    return [device newSamplerStateWithDescriptor:descriptor];
}

}  // namespace

CASE("capability.families") {
    // A family brings everything the ones below it have. What has a query of its own is tried by the case that asks it.
    const MTLGPUFamily apple[] = {MTLGPUFamilyApple1, MTLGPUFamilyApple2, MTLGPUFamilyApple3, MTLGPUFamilyApple4, MTLGPUFamilyApple5,
                                  MTLGPUFamilyApple6, MTLGPUFamilyApple7, MTLGPUFamilyApple8, MTLGPUFamilyApple9};
    const MTLGPUFamily common[] = {MTLGPUFamilyCommon1, MTLGPUFamilyCommon2, MTLGPUFamilyCommon3};
    for (size_t i = 1; i < std::size(apple); i++)
        expect(![device supportsFamily:apple[i]] || [device supportsFamily:apple[i - 1]], @"Apple%zu without Apple%zu", i + 1, i);
    for (MTLGPUFamily family : common) expect([device supportsFamily:family], @"not of the family Common%ld", long(family - 3000));
    require([device supportsFamily:MTLGPUFamilyMac2], @"not of the family Mac2, without which WebGPU and ANGLE do not start");
    expect(device.maxThreadsPerThreadgroup.width >= 1024, @"%lu threads in a group; Mac2 has 1024", device.maxThreadsPerThreadgroup.width);
    expect(device.maxBufferLength >= 256 << 20 && device.recommendedMaxWorkingSetSize >= 1ull << 30, @"buffers up to %lu bytes, a working set of %llu",
           device.maxBufferLength, device.recommendedMaxWorkingSetSize);
    expect(device.hasUnifiedMemory && !device.isRemovable && !device.isHeadless, @"the device does not say it is the built-in one");
    expect(device.name.length && device.registryID, @"the device has the name %@ and the registry ID %llu", device.name, device.registryID);
    id<MTLDevice> same = queue.device;
    expect(same.registryID == device.registryID, @"the queue is of another device");
}

CASE("capability.largest-textures") {
    // One texture at each limit of the Mac2 family, its last texel written and read.
    struct {
        MTLTextureType type;
        NSUInteger width, height, depth, layers;
        const char *name;
    } largest[] = {{MTLTextureType2D, 16384, 1, 1, 1, "16384 wide"}, {MTLTextureType2D, 1, 16384, 1, 1, "16384 high"},
                   {MTLTextureType2DArray, 4, 4, 1, 2048, "2048 layers"}, {MTLTextureType3D, 4, 4, 2048, 1, "2048 deep"},
                   {MTLTextureType3D, 2048, 4, 4, 1, "a volume 2048 wide"}, {MTLTextureType2D, 16384, 8192, 1, 1, "16384x8192"}};
    for (auto &one : largest) {
        MTLTextureDescriptor *descriptor = textureDescriptor(MTLPixelFormatR8Uint, one.width, one.height);
        descriptor.textureType = one.type;
        descriptor.depth = one.depth;
        descriptor.arrayLength = one.layers;
        id<MTLTexture> image = texture(descriptor);
        id<MTLBuffer> bytes = buffer(512);
        *contents<uint8_t>(bytes) = 0xc5;
        MTLOrigin last = {one.width - 1, one.height - 1, one.depth - 1};
        NSUInteger layer = one.layers - 1;
        blit(^(id<MTLBlitCommandEncoder> encoder) {
            [encoder copyFromBuffer:bytes sourceOffset:0 sourceBytesPerRow:256 sourceBytesPerImage:256 sourceSize:MTLSizeMake(1, 1, 1) toTexture:image
                   destinationSlice:layer destinationLevel:0 destinationOrigin:last];
            [encoder copyFromTexture:image sourceSlice:layer sourceLevel:0 sourceOrigin:last sourceSize:MTLSizeMake(1, 1, 1) toBuffer:bytes
                   destinationOffset:256 destinationBytesPerRow:256 destinationBytesPerImage:256];
        });
        expect(contents<uint8_t>(bytes)[256] == 0xc5, @"%s: the last texel is %#x", one.name, contents<uint8_t>(bytes)[256]);
    }
}

CASE("capability.large-buffer") {
    // The device promises more; a gigabyte is what a test can take on a machine in use.
    NSUInteger bytes = MIN(device.maxBufferLength, NSUInteger(1) << 30);
    id<MTLBuffer> large = buffer(bytes, MTLResourceStorageModePrivate), out = buffer(16);
    blit(^(id<MTLBlitCommandEncoder> encoder) {
        [encoder fillBuffer:large range:NSMakeRange(bytes - 8, 8) value:0x3d];
        [encoder fillBuffer:large range:NSMakeRange(0, 8) value:0x1c];
        [encoder copyFromBuffer:large sourceOffset:bytes - 8 toBuffer:out destinationOffset:0 size:8];
        [encoder copyFromBuffer:large sourceOffset:0 toBuffer:out destinationOffset:8 size:8];
    });
    expect(contents<uint8_t>(out)[7] == 0x3d && contents<uint8_t>(out)[8] == 0x1c, @"its ends are %#x and %#x", contents<uint8_t>(out)[8],
           contents<uint8_t>(out)[7]);
}

CASE("capability.float-filtering") {
    if (!device.supports32BitFloatFiltering) refused(@"supports32BitFloatFiltering is NO");
    id<MTLTexture> image = target(2, 1, MTLPixelFormatR32Float);
    float ends[] = {100, 300};
    fill(image, ends, 4);
    float got = oneValue(@"image.sample(how, float2(0.375, 0.5), level(0)).x", @"texture2d<float> image [[texture(0)]], sampler how [[sampler(0)]]",
                         ^(id<MTLComputeCommandEncoder> encoder) {
        [encoder setTexture:image atIndex:0];
        [encoder setSamplerState:linearSampler() atIndex:0];
    });
    expect(fabsf(got - 150) < 1, @"a quarter of the way from 100 to 300 is %g", got);
}

CASE("capability.level-queries") {
    if (!device.supportsQueryTextureLOD) refused(@"supportsQueryTextureLOD is NO");
    id<MTLRenderPipelineState> state = pipeline(@R"metal(
vertex float4 v(uint id [[vertex_id]]) { return cover(id); }
fragment float4 f(float4 position [[position]], texture2d<float> image [[texture(0)]], sampler how [[sampler(0)]]) {
    float2 at = position.xy / 64 * 4;
    return float4(image.calculate_clamped_lod(how, at), image.calculate_unclamped_lod(how, at / 1024), image.get_num_mip_levels(), 1);
}
)metal");
    MTLTextureDescriptor *descriptor = textureDescriptor(MTLPixelFormatR8Unorm, 64, 64);
    descriptor.mipmapLevelCount = 7;
    id<MTLTexture> image = texture(descriptor), drawn = target(16, 16);
    render(passTo(drawn), ^(id<MTLRenderCommandEncoder> encoder) {
        [encoder setRenderPipelineState:state];
        [encoder setFragmentTexture:image atIndex:0];
        [encoder setFragmentSamplerState:linearSampler() atIndex:0];
        [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    });
    expectPixels(drawn, @"clamped, unclamped, levels", ^Color(int, int) { return {2, -8, 7, 1}; }, 0.05f);
}

CASE("capability.pull-model-interpolation") {
    if (!device.supportsPullModelInterpolation) refused(@"supportsPullModelInterpolation is NO");
    id<MTLRenderPipelineState> state = pipeline(@R"metal(
struct Out {
    float4 position [[position]];
    float2 place;
};
struct In { interpolant<float2, interpolation::perspective> place; };
vertex Out v(uint id [[vertex_id]]) {
    float4 position = cover(id);
    return {position, (position.xy * float2(1, -1) + 1) * 8};
}
fragment float4 f(In in [[stage_in]]) { return float4(in.place.interpolate_at_center(), in.place.interpolate_at_offset(float2(0.25, 0.75))); }
)metal");
    id<MTLTexture> image = target(16, 16);
    render(passTo(image), ^(id<MTLRenderCommandEncoder> encoder) {
        [encoder setRenderPipelineState:state];
        [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    });
    // An offset is from the pixel's upper left corner.
    expectPixels(image, @"centre and offset", ^Color(int x, int y) { return {x + 0.5f, y + 0.5f, x + 0.25f, y + 0.75f}; }, 0.02f);
}

CASE("capability.counters") {
    // Either the device has timestamps and they run forwards, or it says it has none.
    id<MTLCounterSet> timestamps;
    for (id<MTLCounterSet> set in device.counterSets)
        if ([set.name isEqualToString:MTLCommonCounterSetTimestamp]) timestamps = set;
    bool atStages = [device supportsCounterSampling:MTLCounterSamplingPointAtStageBoundary];
    if (!timestamps || !atStages) {
        require(!atStages || timestamps, @"samples at stages are supported, but there is no timestamp set");
        refused(@"supportsCounterSampling: is NO at stage boundaries");
    }
    MTLCounterSampleBufferDescriptor *descriptor = [MTLCounterSampleBufferDescriptor new];
    descriptor.counterSet = timestamps;
    descriptor.sampleCount = 4;
    descriptor.storageMode = MTLStorageModeShared;
    NSError *error;
    id<MTLCounterSampleBuffer> samples = [device newCounterSampleBufferWithDescriptor:descriptor error:&error];
    require(samples, @"no sample buffer: %@", error.localizedDescription);
    submit(^(id<MTLCommandBuffer> commands) {
        for (NSUInteger i = 0; i < 2; i++) {
            MTLBlitPassDescriptor *pass = [MTLBlitPassDescriptor blitPassDescriptor];
            pass.sampleBufferAttachments[0].sampleBuffer = samples;
            pass.sampleBufferAttachments[0].startOfEncoderSampleIndex = i * 2;
            pass.sampleBufferAttachments[0].endOfEncoderSampleIndex = i * 2 + 1;
            id<MTLBlitCommandEncoder> encoder = [commands blitCommandEncoderWithDescriptor:pass];
            [encoder fillBuffer:buffer(1 << 20) range:NSMakeRange(0, 1 << 20) value:1];
            [encoder endEncoding];
        }
    });
    NSData *resolved = [samples resolveCounterRange:NSMakeRange(0, 4)];
    auto *times = static_cast<const MTLCounterResultTimestamp *>(resolved.bytes);
    for (int i = 1; i < 4; i++)
        expect(times[i].timestamp > times[i - 1].timestamp || (i == 2 && times[i].timestamp == times[1].timestamp),
               @"sample %d is at %llu, before %llu", i, times[i].timestamp, times[i - 1].timestamp);
}

CASE("capability.rate-maps") {
    if (![device supportsRasterizationRateMapWithLayerCount:1]) refused(@"supportsRasterizationRateMapWithLayerCount: is NO");
    // Half the rate everywhere: a picture of half the size, whose coordinates the map takes back to the screen's.
    MTLRasterizationRateLayerDescriptor *layer = [[MTLRasterizationRateLayerDescriptor alloc] initWithSampleCount:MTLSizeMake(2, 2, 0)];
    for (NSUInteger i = 0; i < 2; i++) layer.horizontalSampleStorage[i] = layer.verticalSampleStorage[i] = 0.5;
    id<MTLRasterizationRateMap> map = [device newRasterizationRateMapWithDescriptor:
        [MTLRasterizationRateMapDescriptor rasterizationRateMapDescriptorWithScreenSize:MTLSizeMake(256, 256, 0) layer:layer]];
    require(map, @"no rate map");
    MTLSize physical = [map physicalSizeForLayer:0];
    expect(physical.width >= 128 && physical.width < 256 && physical.height >= 128 && physical.height < 256, @"half of 256 is %lux%lu",
           physical.width, physical.height);
    MTLCoordinate2D there = [map mapScreenToPhysicalCoordinates:MTLCoordinate2DMake(100, 60) forLayer:0];
    MTLCoordinate2D back = [map mapPhysicalToScreenCoordinates:there forLayer:0];
    expect(fabsf(back.x - 100) < 0.5f && fabsf(back.y - 60) < 0.5f, @"(100, 60) comes back as (%g, %g)", back.x, back.y);
    id<MTLTexture> image = target(256, 256);
    MTLRenderPassDescriptor *pass = passTo(image);
    pass.rasterizationRateMap = map;
    id<MTLRenderPipelineState> state = pipeline(@R"metal(
struct Out {
    float4 position [[position]];
    float2 screen;
};
vertex Out v(uint id [[vertex_id]]) {
    float4 position = cover(id);
    return {position, (position.xy * float2(1, -1) + 1) * 128};
}
fragment float4 f(Out in [[stage_in]]) { return float4(in.screen, 0, 1); }
)metal");
    render(pass, ^(id<MTLRenderCommandEncoder> encoder) {
        [encoder setRenderPipelineState:state];
        [encoder setViewport:{0, 0, 256, 256, 0, 1}];
        [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    });
    NSUInteger x = NSUInteger(there.x), y = NSUInteger(there.y);
    Color drawn = colors(image)[y * 256 + x];
    expect(drawn[3] == 1 && fabsf(drawn[0] - 100) < 3 && fabsf(drawn[1] - 60) < 3, @"the pixel for (100, 60) says it is (%g, %g)", drawn[0],
           drawn[1]);
}

CASE("capability.mesh-shaders") {
    id<MTLLibrary> functions = library(@R"metal(
struct Corner { float4 position [[position]]; };
using Quad = mesh<Corner, void, 4, 2, topology::triangle>;
[[mesh]] void m(Quad quad) {
    quad.set_primitive_count(2);
    for (uint i = 0; i < 4; i++) quad.set_vertex(i, Corner{place(float2(i & 1, i >> 1) * 16, 32)});
    for (uint i = 0; i < 6; i++) quad.set_index(i, i < 3 ? i : i - 2);
}
fragment float4 f() { return 1; }
)metal");
    MTLMeshRenderPipelineDescriptor *descriptor = [MTLMeshRenderPipelineDescriptor new];
    descriptor.meshFunction = function(functions, @"m");
    descriptor.fragmentFunction = function(functions, @"f");
    descriptor.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA32Float;
    NSError *error;
    id<MTLRenderPipelineState> state = [device newRenderPipelineStateWithMeshDescriptor:descriptor options:MTLPipelineOptionNone reflection:nil
                                                                                  error:&error];
    if (!state) expectRefusal(@"mesh pipelines", state, error);
    id<MTLTexture> image = target(32, 32);
    render(passTo(image), ^(id<MTLRenderCommandEncoder> encoder) {
        [encoder setRenderPipelineState:state];
        [encoder drawMeshThreadgroups:MTLSizeMake(1, 1, 1) threadsPerObjectThreadgroup:MTLSizeMake(1, 1, 1)
              threadsPerMeshThreadgroup:MTLSizeMake(1, 1, 1)];
    });
    expectPixels(image, @"one quad", ^Color(int x, int y) {
        float drawn = x < 16 && y < 16;
        return {drawn, drawn, drawn, drawn};
    });
}

CASE("capability.tile-pipelines") {
    id<MTLLibrary> functions = library(@R"metal(
struct Pixel { float4 color [[color(0)]]; };
kernel void run(imageblock<Pixel, imageblock_layout_implicit> pixels, ushort2 at [[thread_position_in_threadgroup]]) {
    Pixel pixel = pixels.read(at);
    pixel.color += 1;
    pixels.write(pixel, at);
}
)metal");
    MTLTileRenderPipelineDescriptor *descriptor = [MTLTileRenderPipelineDescriptor new];
    descriptor.tileFunction = function(functions, @"run");
    descriptor.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA16Float;
    descriptor.threadgroupSizeMatchesTileSize = YES;
    NSError *error;
    id<MTLRenderPipelineState> state = [device newRenderPipelineStateWithTileDescriptor:descriptor options:MTLPipelineOptionNone reflection:nil
                                                                                  error:&error];
    if (![device supportsFamily:MTLGPUFamilyApple4]) expectRefusal(@"the family Apple4", state, error);
    require(state, @"no tile pipeline: %@", error.localizedDescription);
    id<MTLTexture> image = target(32, 32, MTLPixelFormatRGBA16Float);
    render(passTo(image, MTLClearColorMake(1, 2, 3, 4)), ^(id<MTLRenderCommandEncoder> encoder) {
        [encoder setRenderPipelineState:state];
        [encoder dispatchThreadsPerTile:MTLSizeMake(encoder.tileWidth, encoder.tileHeight, 1)];
    });
    expectPixels(image, @"one more", ^Color(int, int) { return {2, 3, 4, 5}; });
}

CASE("capability.dynamic-libraries") {
    MTLCompileOptions *options = [MTLCompileOptions new];
    options.libraryType = MTLLibraryTypeDynamic;
    options.installName = @"@executable_path/shared.metallib";
    NSError *error;
    id<MTLLibrary> source = [device newLibraryWithSource:@"int shared(int x) { return x + 1; }" options:options error:&error];
    id<MTLDynamicLibrary> made = source ? [device newDynamicLibrary:source error:&error] : nil;
    if (!device.supportsDynamicLibraries) expectRefusal(@"supportsDynamicLibraries", made, error);
    expect(made, @"no dynamic library: %@", error.localizedDescription);
}

CASE("capability.metal-4") {
    // The cases of the group "metal4" try what the family stands for. What it leaves to a query of its own has to be refused.
    NSError *error;
    id<MTL4CommandQueue> made = [device newMTL4CommandQueueWithDescriptor:[MTL4CommandQueueDescriptor new] error:&error];
    if (![device supportsFamily:MTLGPUFamilyMetal4]) expectRefusal(@"the family Metal4", made, error);
    require(made, @"no Metal 4 queue: %@", error.localizedDescription);
    MTLTensorDescriptor *numbers = [MTLTensorDescriptor new];
    numbers.dimensions = [[MTLTensorExtents alloc] initWithRank:1 values:(const NSInteger[]){16}];
    numbers.dataType = MTLTensorDataTypeFloat32;
    numbers.usage = MTLTensorUsageCompute;
    error = nil;
    id<MTLTensor> tensor = [device newTensorWithDescriptor:numbers error:&error];
    expect(tensor || error.localizedDescription.length, @"no tensor, and no reason");
}
