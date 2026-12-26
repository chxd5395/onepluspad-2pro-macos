// SPDX-License-Identifier: BSD-2-Clause-Patent
#import "../Gpu.h"

using expect::Kind;
using expect::Texel;

namespace {

NSString *shaderType(Kind kind) { return kind == Kind::Uint ? @"uint" : kind == Kind::Sint ? @"int" : @"float"; }

// Random texels, of numbers only.
std::vector<uint8_t> randomTexels(const expect::Format &format, size_t count) {
    std::mt19937 random(5);
    std::vector<uint8_t> bytes(count * format.bytes);
    for (size_t i = 0; i < count; i++) {
        uint8_t *texel = &bytes[i * format.bytes];
        if (format.kind == Kind::Float) {
            Texel value;
            for (double &channel : value) channel = std::ldexp(1 + (random() % 32) / 32., int(random() % 24) - 12);
            encode(format, value, texel);
        } else {
            for (int b = 0; b < format.bytes; b++) texel[b] = uint8_t(random());
        }
    }
    return bytes;
}

// Four 32-bit words as the shader type of the format.
Texel fromWords(Kind kind, const uint32_t *words) {
    Texel value;
    for (size_t i = 0; i < 4; i++) {
        float single;
        memcpy(&single, &words[i], 4);
        value[i] = kind == Kind::Uint ? double(words[i]) : kind == Kind::Sint ? double(int32_t(words[i])) : double(single);
    }
    return value;
}

struct Shape {
    MTLTextureType type;
    const char *name;
    NSString *texture, *coordinates;                       // its MSL type with T for the texel, and where thread `at` reads
    NSUInteger width, height, depth, layers, faces;
};
const Shape shapes[] = {
    {MTLTextureType1D, "1D", @"texture1d<T, A>", @"at.x", 37, 1, 1, 1, 1},
    {MTLTextureType1DArray, "1D array", @"texture1d_array<T, A>", @"at.x, layer", 37, 1, 1, 4, 1},
    {MTLTextureType2D, "2D", @"texture2d<T, A>", @"at.xy", 37, 21, 1, 1, 1},
    {MTLTextureType2DArray, "2D array", @"texture2d_array<T, A>", @"at.xy, layer", 37, 21, 1, 3, 1},
    {MTLTextureType3D, "3D", @"texture3d<T, A>", @"at", 19, 11, 5, 1, 1},
    {MTLTextureTypeCube, "cube", @"texturecube<T, A>", @"at.xy, layer % 6", 16, 16, 1, 1, 6},
    {MTLTextureTypeCubeArray, "cube array", @"texturecube_array<T, A>", @"at.xy, layer % 6, layer / 6", 16, 16, 1, 2, 6},
};

NSString *forShape(NSString *source, const Shape &shape, NSString *access, NSString *extra) {
    NSString *type = [[shape.texture stringByReplacingOccurrencesOfString:@"<T" withString:@"<uint"]
        stringByReplacingOccurrencesOfString:@"A>" withString:[access stringByAppendingString:@">"]];
    return [[[source stringByReplacingOccurrencesOfString:@"IMAGE" withString:type]
        stringByReplacingOccurrencesOfString:@"COORDINATES" withString:shape.coordinates]
        stringByReplacingOccurrencesOfString:@"LEVEL" withString:extra];
}

id<MTLTexture> shaped(const Shape &shape, NSUInteger levels, MTLStorageMode storage) {
    MTLTextureDescriptor *descriptor = textureDescriptor(MTLPixelFormatR32Uint, shape.width, shape.height, anyUse & ~MTLTextureUsageRenderTarget);
    descriptor.textureType = shape.type;
    descriptor.depth = shape.depth;
    descriptor.arrayLength = shape.layers;
    descriptor.mipmapLevelCount = levels;
    descriptor.storageMode = storage;
    return texture(descriptor);
}

uint32_t tag(NSUInteger layer, NSUInteger level, size_t index) { return uint32_t(layer << 24 | level << 16 | (index + 1)); }

MTLSize sizeAt(const Shape &shape, NSUInteger level) {
    return MTLSizeMake(MAX(shape.width >> level, 1), MAX(shape.height >> level, 1), MAX(shape.depth >> level, 1));
}

void forEachImage(const Shape &shape, NSUInteger levels, void (^body)(NSUInteger layer, NSUInteger level, MTLSize size)) {
    for (NSUInteger layer = 0; layer < shape.layers * shape.faces; layer++)
        for (NSUInteger level = 0; level < levels; level++) body(layer, level, sizeAt(shape, level));
}

NSUInteger levelsOf(const Shape &shape) { return shape.height == 1 ? 1 : 3; }     // a 1D texture has no smaller levels

}  // namespace

CASE("texture.dimensions-read") {
    // Every texel of every level and layer, put in by the CPU and read by a shader.
    for (const Shape &shape : shapes) {
        NSUInteger levels = levelsOf(shape);
        id<MTLTexture> image = shaped(shape, levels, MTLStorageModeShared);
        forEachImage(shape, levels, ^(NSUInteger layer, NSUInteger level, MTLSize size) {
            std::vector<uint32_t> texels(size.width * size.height * size.depth);
            for (size_t i = 0; i < texels.size(); i++) texels[i] = tag(layer, level, i);
            [image replaceRegion:MTLRegionMake3D(0, 0, 0, size.width, size.height, size.depth) mipmapLevel:level slice:layer
                       withBytes:texels.data() bytesPerRow:size.width * 4
                   bytesPerImage:shape.depth > 1 ? size.width * size.height * 4 : 0];
        });
        id<MTLComputePipelineState> reader = kernel(forShape(@R"metal(
kernel void run(IMAGE image [[texture(0)]], constant uint2 &which [[buffer(0)]], device uint *out [[buffer(1)]],
                uint3 at [[thread_position_in_grid]], uint3 size [[threads_per_grid]]) {
    uint layer = which.x, level = which.y;
    out[(at.z * size.y + at.y) * size.x + at.x] = image.read(COORDINATESLEVEL).x;
}
)metal", shape, @"access::read", levels > 1 ? @", level" : @""));
        forEachImage(shape, levels, ^(NSUInteger layer, NSUInteger level, MTLSize size) {
            size_t count = size.width * size.height * size.depth;
            id<MTLBuffer> out = buffer(count * 4);
            dispatch(reader, size, ^(id<MTLComputeCommandEncoder> encoder) {
                uint32_t which[] = {uint32_t(layer), uint32_t(level)};
                [encoder setTexture:image atIndex:0];
                [encoder setBytes:which length:8 atIndex:0];
                [encoder setBuffer:out offset:0 atIndex:1];
            });
            for (size_t i = 0; i < count; i++)
                if (contents<uint32_t>(out)[i] != tag(layer, level, i))
                    return mismatch(@"%s, layer %lu, level %lu: texel %zu is %#x, not %#x", shape.name, layer, level, i,
                                    contents<uint32_t>(out)[i], tag(layer, level, i));
        });
    }
}

CASE("texture.dimensions-write") {
    // Every texel of every level and layer, written by a shader and copied out.
    for (const Shape &shape : shapes) {
        NSUInteger levels = levelsOf(shape);
        id<MTLTexture> image = shaped(shape, levels, MTLStorageModePrivate);
        id<MTLComputePipelineState> writer = kernel(forShape(@R"metal(
kernel void run(IMAGE image [[texture(0)]], constant uint2 &which [[buffer(0)]], uint3 at [[thread_position_in_grid]],
                uint3 size [[threads_per_grid]]) {
    uint layer = which.x, level = which.y;
    uint value = layer << 24 | level << 16 | (((at.z * size.y + at.y) * size.x + at.x) + 1);
    image.write(uint4(value), COORDINATESLEVEL);
}
)metal", shape, @"access::write", levels > 1 ? @", level" : @""));
        forEachImage(shape, levels, ^(NSUInteger layer, NSUInteger level, MTLSize size) {
            dispatch(writer, size, ^(id<MTLComputeCommandEncoder> encoder) {
                uint32_t which[] = {uint32_t(layer), uint32_t(level)};
                [encoder setTexture:image atIndex:0];
                [encoder setBytes:which length:8 atIndex:0];
            });
        });
        forEachImage(shape, levels, ^(NSUInteger layer, NSUInteger level, MTLSize) {
            std::vector<uint32_t> texels = read<uint32_t>(image, level, layer);
            for (size_t i = 0; i < texels.size(); i++)
                if (texels[i] != tag(layer, level, i))
                    return mismatch(@"%s, layer %lu, level %lu: texel %zu is %#x, not %#x", shape.name, layer, level, i, texels[i],
                                    tag(layer, level, i));
        });
    }
}

CASE("texture.formats-read", 60) {
    constexpr NSUInteger side = 16;
    NSMutableDictionary<NSString *, id<MTLComputePipelineState>> *readers = [NSMutableDictionary dictionary];
    for (const PixelFormat &tested : pixelFormats()) {
        const expect::Format &format = tested.format;
        NSString *type = shaderType(format.kind);
        if (!readers[type])
            readers[type] = kernel([@R"metal(
kernel void run(texture2d<TYPE> image [[texture(0)]], device TYPE4 *out [[buffer(0)]], uint2 at [[thread_position_in_grid]]) {
    out[at.y * 16 + at.x] = image.read(at);
}
)metal" stringByReplacingOccurrencesOfString:@"TYPE" withString:type]);
        std::vector<uint8_t> bytes = randomTexels(format, side * side);
        id<MTLTexture> image = texture(textureDescriptor(tested.metal, side, side, MTLTextureUsageShaderRead));
        fill(image, bytes.data(), format.bytes);
        id<MTLBuffer> out = buffer(side * side * 16);
        dispatch(readers[type], MTLSizeMake(side, side, 1), ^(id<MTLComputeCommandEncoder> encoder) {
            [encoder setTexture:image atIndex:0];
            [encoder setBuffer:out offset:0 atIndex:0];
        });
        for (size_t i = 0; i < side * side; i++) {
            Texel want = decode(format, &bytes[i * format.bytes]), got = fromWords(format.kind, contents<uint32_t>(out) + i * 4);
            // An sRGB texel may be off by half a step of its eight bits, and two bits of alpha come at half precision.
            bool same = true;
            for (size_t c = 0; c < 4; c++) {
                if (format.kind == Kind::Srgb && c < 3) same &= fabs(expect::srgbFromLinear(got[c]) - expect::srgbFromLinear(want[c])) <= 0.5 / 255;
                else same &= fabs(got[c] - want[c]) <= (format.channel[c].bits == 2 ? 1. / 2048 : 2e-6) * fmax(1, fabs(want[c]));
            }
            if (same) continue;
            mismatch(@"%s: (%g, %g, %g, %g), not (%g, %g, %g, %g)", format.name, got[0], got[1], got[2], got[3], want[0], want[1], want[2],
                     want[3]);
            break;
        }
    }
}

namespace {

// Values a shader gives and the format holds exactly.
std::vector<Color> representable(const expect::Format &format, size_t count) {
    std::vector<uint8_t> bytes = randomTexels(format, count);
    std::vector<Color> values(count);
    for (size_t i = 0; i < count; i++) {
        Texel texel = decode(format, &bytes[i * format.bytes]);
        for (size_t c = 0; c < 4; c++)                     // 24 bits is what a float carries of an integer
            values[i][c] = format.kind == Kind::Uint || format.kind == Kind::Sint ? float(std::fmod(texel[c], 1 << 24)) : float(texel[c]);
    }
    return values;
}

// Compares the bits left in an image with the format's own encoding of the values; a step off is allowed to sRGB, whose curve no
// device computes exactly.
void expectEncoded(id<MTLTexture> image, const expect::Format &format, const std::vector<Color> &values, const char *how) {
    NSData *left = bytesOf(image, format.bytes);
    for (size_t i = 0; i < values.size(); i++) {
        std::array<uint8_t, 16> want{};
        const uint8_t *got = static_cast<const uint8_t *>(left.bytes) + i * format.bytes;
        encode(format, {values[i][0], values[i][1], values[i][2], values[i][3]}, want.data());
        bool same = true;
        for (int c = 0; c < 4; c++) {
            expect::Channel channel = format.channel[c];
            if (!channel.bits) continue;
            int64_t difference = int64_t(bitsAt(got, channel)) - int64_t(bitsAt(want.data(), channel));
            same &= std::llabs(difference) <= (format.kind == Kind::Srgb && c < 3);
        }
        if (same) continue;
        Texel read = decode(format, got);
        return mismatch(@"%s %s: %@ became (%g, %g, %g, %g)", how, format.name, text(values[i]), read[0], read[1], read[2], read[3]);
    }
}

}  // namespace

CASE("texture.formats-render", 60) {
    constexpr NSUInteger side = 16;
    NSMutableDictionary<NSString *, id<MTLLibrary>> *libraries = [NSMutableDictionary dictionary];
    for (const PixelFormat &tested : pixelFormats()) {
        if (!tested.has('R')) continue;
        NSString *type = shaderType(tested.format.kind);
        if (!libraries[type])
            libraries[type] = library([@R"metal(
vertex float4 v(uint id [[vertex_id]]) { return cover(id); }
fragment TYPE4 f(float4 position [[position]], constant float4 *values [[buffer(0)]]) {
    return TYPE4(values[uint(position.y) * 16 + uint(position.x)]);
}
)metal" stringByReplacingOccurrencesOfString:@"TYPE" withString:type]);
        MTLRenderPipelineDescriptor *descriptor = renderDescriptor(libraries[type]);
        descriptor.colorAttachments[0].pixelFormat = tested.metal;
        id<MTLRenderPipelineState> state = pipeline(descriptor);
        std::vector<Color> values = representable(tested.format, side * side);
        id<MTLBuffer> source = buffer(values);
        id<MTLTexture> image = target(side, side, tested.metal);
        render(passTo(image), ^(id<MTLRenderCommandEncoder> encoder) {
            [encoder setRenderPipelineState:state];
            [encoder setFragmentBuffer:source offset:0 atIndex:0];
            [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        });
        expectEncoded(image, tested.format, values, "rendered");
    }
}

CASE("texture.formats-write", 60) {
    constexpr NSUInteger side = 16;
    NSMutableDictionary<NSString *, id<MTLComputePipelineState>> *writers = [NSMutableDictionary dictionary];
    for (const PixelFormat &tested : pixelFormats()) {
        if (!tested.has('W')) continue;
        NSString *type = shaderType(tested.format.kind);
        if (!writers[type])
            writers[type] = kernel([@R"metal(
kernel void run(texture2d<TYPE, access::write> image [[texture(0)]], constant float4 *values [[buffer(0)]],
                uint2 at [[thread_position_in_grid]]) {
    image.write(TYPE4(values[at.y * 16 + at.x]), at);
}
)metal" stringByReplacingOccurrencesOfString:@"TYPE" withString:type]);
        std::vector<Color> values = representable(tested.format, side * side);
        id<MTLBuffer> source = buffer(values);
        id<MTLTexture> image = texture(textureDescriptor(tested.metal, side, side, MTLTextureUsageShaderWrite));
        dispatch(writers[type], MTLSizeMake(side, side, 1), ^(id<MTLComputeCommandEncoder> encoder) {
            [encoder setTexture:image atIndex:0];
            [encoder setBuffer:source offset:0 atIndex:0];
        });
        expectEncoded(image, tested.format, values, "written");
    }
}

CASE("texture.srgb-all-values") {
    std::vector<std::array<uint8_t, 4>> texels(256);
    for (size_t i = 0; i < 256; i++) texels[i] = {uint8_t(i), uint8_t(i), uint8_t(255 - i), uint8_t(i)};
    id<MTLTexture> image = target(256, 1, MTLPixelFormatRGBA8Unorm_sRGB), copy = target(256, 1, MTLPixelFormatRGBA8Unorm_sRGB);
    fill(image, texels.data(), 4);
    id<MTLRenderPipelineState> state = pipeline(@R"metal(
vertex float4 v(uint id [[vertex_id]]) { return cover(id); }
fragment float4 f(float4 position [[position]], texture2d<float> image [[texture(0)]]) { return image.read(uint2(position.xy)); }
)metal", ^(MTLRenderPipelineDescriptor *descriptor) { descriptor.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm_sRGB; });
    render(passTo(copy), ^(id<MTLRenderCommandEncoder> encoder) {
        [encoder setRenderPipelineState:state];
        [encoder setFragmentTexture:image atIndex:0];
        [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    });
    std::vector<std::array<uint8_t, 4>> left = read<std::array<uint8_t, 4>>(copy);
    for (size_t i = 0; i < 256; i++) expect(left[i] == texels[i], @"%zu came back as %u", i, left[i][0]);
}

CASE("texture.cpu-regions") {
    // Parts of levels and slices in and out through the CPU, with rows longer than the region.
    for (bool volume : {false, true}) {
        MTLTextureDescriptor *descriptor = textureDescriptor(MTLPixelFormatRG16Uint, 48, 40);
        descriptor.storageMode = MTLStorageModeShared;
        descriptor.mipmapLevelCount = 2;
        descriptor.textureType = volume ? MTLTextureType3D : MTLTextureType2DArray;
        if (volume) descriptor.depth = 8;
        else descriptor.arrayLength = 3;
        id<MTLTexture> image = texture(descriptor);
        NSUInteger slice = volume ? 0 : 2, depth = volume ? 2 : 1;
        constexpr NSUInteger width = 13, height = 7, row = 80, plane = row * 9;
        std::vector<uint8_t> in(plane * depth), out(plane * depth, 0xee);
        for (size_t i = 0; i < in.size(); i++) in[i] = uint8_t(i * 7);
        MTLRegion region = MTLRegionMake3D(5, 3, volume ? 1 : 0, width, height, depth);
        [image replaceRegion:region mipmapLevel:1 slice:slice withBytes:in.data() bytesPerRow:row bytesPerImage:volume ? plane : 0];
        [image getBytes:out.data() bytesPerRow:row bytesPerImage:volume ? plane : 0 fromRegion:region mipmapLevel:1 slice:slice];
        int wrong = 0;
        for (size_t i = 0; i < out.size(); i++) {
            size_t x = i % plane % row, y = i % plane / row;
            bool covered = x < width * 4 && y < height;
            wrong += out[i] != (covered ? in[i] : 0xee);
        }
        expect(!wrong, @"%s: %d bytes are wrong", volume ? "3D" : "2D array", wrong);
        std::vector<uint32_t> texels = read<uint32_t>(image, 1, slice);
        uint32_t want;
        memcpy(&want, &in[row + 4], 4);                    // the region's second row, second texel
        uint32_t got = texels[(volume ? 24 * 20 : 0) + 4 * 24 + 6];
        expect(got == want, @"%s: the GPU sees %#x, not %#x", volume ? "3D" : "2D array", got, want);
    }
}

CASE("texture.views") {
    MTLTextureDescriptor *descriptor = textureDescriptor(MTLPixelFormatRGBA8Unorm, 16, 16);
    descriptor.textureType = MTLTextureType2DArray;
    descriptor.arrayLength = 14;
    descriptor.mipmapLevelCount = 3;
    descriptor.usage |= MTLTextureUsagePixelFormatView;
    id<MTLTexture> image = texture(descriptor);
    std::vector<uint32_t> texels(256);
    for (NSUInteger layer = 0; layer < 14; layer++)
        for (NSUInteger level = 0; level < 3; level++) {
            std::fill(texels.begin(), texels.end(), 0xff000000 | uint32_t(layer) << 8 | uint32_t(level) << 16 | 0x80);
            fill(image, texels.data(), 4, level, layer);
        }
    id<MTLLibrary> readers = library(@R"metal(
constexpr sampler closest(filter::nearest, mip_filter::nearest);
kernel void flat(texture2d<uint> image [[texture(0)]], device uint4 *out [[buffer(0)]]) { *out = image.read(uint2(1, 1), 1); }
kernel void normal(texture2d<float> image [[texture(0)]], device float4 *out [[buffer(0)]]) { *out = image.read(uint2(1, 1)); }
kernel void cube(texturecube<float> image [[texture(0)]], device float4 *out [[buffer(0)]]) {
    *out = image.sample(closest, float3(0, -1, 0), level(0));
}
kernel void cubes(texturecube_array<float> image [[texture(0)]], device float4 *out [[buffer(0)]]) {
    *out = image.sample(closest, float3(0, 0, 1), 1, level(1));
}
)metal");
    auto see = [&](NSString *name, id<MTLTexture> view) {
        require(view, @"no view for %@", name);
        id<MTLBuffer> out = buffer(16);
        dispatch(kernel(readers, name), MTLSizeMake(1, 1, 1), ^(id<MTLComputeCommandEncoder> encoder) {
            [encoder setTexture:view atIndex:0];
            [encoder setBuffer:out offset:0 atIndex:0];
        });
        return out;
    };
    id<MTLTexture> slice = [image newTextureViewWithPixelFormat:MTLPixelFormatRGBA8Uint textureType:MTLTextureType2D
                                                         levels:NSMakeRange(1, 2) slices:NSMakeRange(3, 1)];
    const uint32_t *integers = contents<uint32_t>(see(@"flat", slice));
    expect(integers[0] == 0x80 && integers[1] == 3 && integers[2] == 2 && integers[3] == 255,
           @"slice 3 from level 1 as integers, level 1 of it: (%u, %u, %u, %u)", integers[0], integers[1], integers[2], integers[3]);
    expect(slice.width == 8 && slice.mipmapLevelCount == 2 && slice.parentTexture == image && slice.parentRelativeLevel == 1 &&
               slice.parentRelativeSlice == 3, @"the view describes itself wrongly");
    Color swapped = *contents<Color>(see(@"normal", [image newTextureViewWithPixelFormat:MTLPixelFormatBGRA8Unorm textureType:MTLTextureType2D
                                                                                 levels:NSMakeRange(2, 1) slices:NSMakeRange(5, 1)]));
    expect(near(swapped, {2 / 255.f, 5 / 255.f, 128 / 255.f, 1}, 1e-6f), @"as BGRA: %@", text(swapped));
    Color linear = *contents<Color>(see(@"normal", [image newTextureViewWithPixelFormat:MTLPixelFormatRGBA8Unorm_sRGB
                                                                            textureType:MTLTextureType2D levels:NSMakeRange(0, 1)
                                                                                 slices:NSMakeRange(0, 1)]));
    expect(fabsf(linear[0] - 0.2158605f) < 0.002f, @"as sRGB 0x80 is %g", linear[0]);
    Color down = *contents<Color>(see(@"cube", [image newTextureViewWithPixelFormat:MTLPixelFormatRGBA8Unorm textureType:MTLTextureTypeCube
                                                                             levels:NSMakeRange(0, 3) slices:NSMakeRange(1, 6)]));
    expect(near(down, {128 / 255.f, 4 / 255.f, 0, 1}, 1e-6f), @"face -y of slices 1 to 6: %@", text(down));
    Color second = *contents<Color>(see(@"cubes", [image newTextureViewWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                           textureType:MTLTextureTypeCubeArray levels:NSMakeRange(0, 3)
                                                                                slices:NSMakeRange(2, 12)]));
    expect(near(second, {128 / 255.f, 12 / 255.f, 1 / 255.f, 1}, 1e-6f), @"face +z of the second cube: %@", text(second));
}

CASE("texture.read-without-the-usage") {
    // A usage is advice, not a permission: Vulkan drivers over Metal sample what they made as a render target only.
    MTLTextureDescriptor *descriptor = textureDescriptor(MTLPixelFormatBGRA8Unorm, 16, 16);
    descriptor.usage = MTLTextureUsageRenderTarget;
    descriptor.storageMode = MTLStorageModePrivate;
    id<MTLTexture> image = texture(descriptor);
    render(passTo(image, MTLClearColorMake(0.2, 0.4, 0.6, 1)), ^(id<MTLRenderCommandEncoder>) {});
    id<MTLTexture> view = [image newTextureViewWithPixelFormat:MTLPixelFormatBGRA8Unorm textureType:MTLTextureType2DArray
                                                        levels:NSMakeRange(0, 1) slices:NSMakeRange(0, 1)];
    expect(image.gpuResourceID._impl && view.gpuResourceID._impl && image.gpuResourceID._impl != view.gpuResourceID._impl,
           @"handles %llx and, of its view, %llx", image.gpuResourceID._impl, view.gpuResourceID._impl);
    id<MTLLibrary> readers = library(@R"metal(
kernel void f(texture2d<float> image [[texture(0)]], texture2d_array<float> view [[texture(1)]], device float4 *out [[buffer(0)]]) {
    constexpr sampler closest(filter::nearest);
    out[0] = image.sample(closest, float2(0.5));
    out[1] = view.sample(closest, float2(0.5), 0);
}
)metal");
    id<MTLBuffer> out = buffer(32);
    dispatch(kernel(readers, @"f"), MTLSizeMake(1, 1, 1), ^(id<MTLComputeCommandEncoder> encoder) {
        [encoder setTexture:image atIndex:0];
        [encoder setTexture:view atIndex:1];
        [encoder setBuffer:out offset:0 atIndex:0];
    });
    const Color *read = contents<Color>(out);
    for (int i = 0; i < 2; i++) expect(near(read[i], {0.2f, 0.4f, 0.6f, 1}, 0.003f), @"%s: %@", i ? "its view" : "itself", text(read[i]));
}

CASE("texture.swizzles") {
    id<MTLTexture> image = texture(textureDescriptor(MTLPixelFormatRGBA32Float, 4, 4, MTLTextureUsageShaderRead | MTLTextureUsagePixelFormatView));
    Color value = {0.1f, 0.2f, 0.3f, 0.4f};
    std::vector<Color> texels(16, value);
    fill(image, texels.data(), 16);
    id<MTLComputePipelineState> reader = kernel(@R"metal(
kernel void run(texture2d<float> image [[texture(0)]], device float4 *out [[buffer(0)]]) { *out = image.read(uint2(2, 3)); }
)metal");
    auto channel = [&](MTLTextureSwizzle swizzle) {
        return swizzle == MTLTextureSwizzleZero ? 0.f : swizzle == MTLTextureSwizzleOne ? 1.f : value[size_t(swizzle - MTLTextureSwizzleRed)];
    };
    auto expectSwizzle = [&](MTLTextureSwizzleChannels swizzle, NSString *what, id<MTLTexture> view) {
        id<MTLBuffer> out = buffer(16);
        dispatch(reader, MTLSizeMake(1, 1, 1), ^(id<MTLComputeCommandEncoder> encoder) {
            [encoder setTexture:view atIndex:0];
            [encoder setBuffer:out offset:0 atIndex:0];
        });
        Color want = {channel(swizzle.red), channel(swizzle.green), channel(swizzle.blue), channel(swizzle.alpha)};
        expect(*contents<Color>(out) == want, @"%@ (%u, %u, %u, %u): %@, not %@", what, swizzle.red, swizzle.green, swizzle.blue,
               swizzle.alpha, text(*contents<Color>(out)), text(want));
    };
    MTLTextureSwizzleChannels swizzles[] = {
        MTLTextureSwizzleChannelsMake(MTLTextureSwizzleAlpha, MTLTextureSwizzleBlue, MTLTextureSwizzleGreen, MTLTextureSwizzleRed),
        MTLTextureSwizzleChannelsMake(MTLTextureSwizzleOne, MTLTextureSwizzleZero, MTLTextureSwizzleRed, MTLTextureSwizzleRed),
        MTLTextureSwizzleChannelsMake(MTLTextureSwizzleZero, MTLTextureSwizzleGreen, MTLTextureSwizzleAlpha, MTLTextureSwizzleOne),
    };
    for (MTLTextureSwizzleChannels swizzle : swizzles)
        expectSwizzle(swizzle, @"view", [image newTextureViewWithPixelFormat:MTLPixelFormatRGBA32Float textureType:MTLTextureType2D
                                                                      levels:NSMakeRange(0, 1) slices:NSMakeRange(0, 1) swizzle:swizzle]);
    MTLTextureDescriptor *descriptor = textureDescriptor(MTLPixelFormatRGBA32Float, 4, 4, MTLTextureUsageShaderRead);
    descriptor.swizzle = swizzles[0];
    id<MTLTexture> own = texture(descriptor);
    fill(own, texels.data(), 16);
    expectSwizzle(swizzles[0], @"descriptor", own);
}

CASE("texture.read-write-access") {
    // Textures a kernel reads and writes, with a fence between its own accesses.
    if (device.readWriteTextureSupport == MTLReadWriteTextureTierNone) refused(@"readWriteTextureSupport is none");
    std::vector<MTLPixelFormat> formats = {MTLPixelFormatR32Uint, MTLPixelFormatR32Float};
    if (device.readWriteTextureSupport == MTLReadWriteTextureTier2)
        formats.insert(formats.end(), {MTLPixelFormatRGBA8Unorm, MTLPixelFormatRGBA16Float, MTLPixelFormatRGBA32Uint});
    for (MTLPixelFormat pixels : formats) {
        const expect::Format &format = formatOf(pixels);
        id<MTLComputePipelineState> state = kernel([@R"metal(
kernel void run(texture2d<TYPE, access::read_write> image [[texture(0)]], device uint &wrong [[buffer(0)]],
                uint2 at [[thread_position_in_grid]]) {
    TYPE4 old = image.read(at);
    image.write(old + 1, at);
    image.fence();
    TYPE4 seen = image.read(at);
    image.write(TYPE4(seen.x / 2), at);
    if (seen.x != old.x + 1) wrong = 1;
}
)metal" stringByReplacingOccurrencesOfString:@"TYPE" withString:shaderType(format.kind)]);
        id<MTLTexture> image = texture(textureDescriptor(pixels, 32, 32, anyUse));
        render(passTo(image, MTLClearColorMake(0, 0, 0, 0)), ^(id<MTLRenderCommandEncoder>) {});
        id<MTLBuffer> wrong = buffer(4);
        dispatch(state, MTLSizeMake(32, 32, 1), ^(id<MTLComputeCommandEncoder> encoder) {
            [encoder setTexture:image atIndex:0];
            [encoder setBuffer:wrong offset:0 atIndex:0];
        });
        expect(!contents<uint32_t>(wrong)[0], @"%s: a thread does not see its own write after a fence", format.name);
        float want = format.kind == Kind::Uint ? 0 : 0.5f;
        for (Color color : colors(image))
            if (fabsf(color[0] - want) > 0.003f) {
                mismatch(@"%s: %g is left, not %g", format.name, color[0], want);
                break;
            }
    }
}

CASE("texture.of-a-buffer") {
    // A linear texture and a texture buffer show the buffer's own bytes.
    NSUInteger alignment = [device minimumLinearTextureAlignmentForPixelFormat:MTLPixelFormatRGBA8Uint];
    NSUInteger row = (33 * 4 + alignment - 1) / alignment * alignment, offset = alignment * 3;
    id<MTLBuffer> storage = buffer(offset + row * 9);
    for (NSUInteger i = 0; i < storage.length; i++) contents<uint8_t>(storage)[i] = uint8_t(i * 13 + i / 256);
    MTLTextureDescriptor *descriptor = textureDescriptor(MTLPixelFormatRGBA8Uint, 33, 9, MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite);
    descriptor.storageMode = MTLStorageModeShared;
    id<MTLTexture> linear = [storage newTextureWithDescriptor:descriptor offset:offset bytesPerRow:row];
    require(linear, @"no linear texture");
    expect(linear.buffer == storage && linear.bufferOffset == offset && linear.bufferBytesPerRow == row, @"the texture forgot its buffer");
    std::vector<uint32_t> seen = read<uint32_t>(linear);
    for (size_t i = 0; i < seen.size(); i++) {
        uint32_t want;
        memcpy(&want, contents<char>(storage) + offset + i / 33 * row + i % 33 * 4, 4);
        require(seen[i] == want, @"texel (%zu, %zu) is %#x, not %#x", i % 33, i / 33, seen[i], want);
    }

    NSUInteger texels = 5120;
    id<MTLBuffer> words = buffer(texels * 4 + 256);
    for (uint32_t i = 0; i < words.length / 4; i++) contents<uint32_t>(words)[i] = i;
    MTLTextureDescriptor *list = [MTLTextureDescriptor textureBufferDescriptorWithPixelFormat:MTLPixelFormatR32Uint width:texels
        resourceOptions:MTLResourceStorageModeShared usage:MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite];
    id<MTLTexture> view = [words newTextureWithDescriptor:list offset:256 bytesPerRow:texels * 4];
    require(view, @"no texture buffer");
    id<MTLComputePipelineState> doubling = kernel(@R"metal(
kernel void run(texture_buffer<uint, access::read_write> words [[texture(0)]], uint at [[thread_position_in_grid]]) {
    words.write(uint4(words.read(at).x * 2 + words.get_width()), at);
}
)metal");
    dispatch(doubling, MTLSizeMake(texels, 1, 1), ^(id<MTLComputeCommandEncoder> encoder) { [encoder setTexture:view atIndex:0]; });
    for (uint32_t i = 0; i < words.length / 4; i++) {
        uint32_t want = i < 64 ? i : i * 2 + 5120;
        require(contents<uint32_t>(words)[i] == want, @"word %u is %u, not %u", i, contents<uint32_t>(words)[i], want);
    }
}
