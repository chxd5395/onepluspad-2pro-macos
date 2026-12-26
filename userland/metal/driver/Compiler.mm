// SPDX-License-Identifier: BSD-2-Clause-Patent
#import "Compiler.h"
#import "Pipeline.h"

#include <CommonCrypto/CommonDigest.h>
#include <algorithm>

namespace {

thread_local uint64_t wantedCodedTextures;             // see makeForCodedTextures

void *copyKey(const shader::CompileKey &key, NSUInteger *size) {
    void *copy = malloc(sizeof key);
    memcpy(copy, &key, sizeof key);
    *size = sizeof key;
    return copy;
}

}  // namespace

// ---- the key

std::optional<shader::ColorCode> colorCode(MTLRenderPipelineColorAttachmentDescriptor *attachment) {
    if (attachment.pixelFormat != MTLPixelFormatBGR10_XR) return shader::ColorCode::Plain;
    if (!attachment.blendingEnabled) return shader::ColorCode::Coded;
    const MTLBlendFactor source = attachment.sourceRGBBlendFactor, destination = attachment.destinationRGBBlendFactor;
    // The code of the blended colour is the source's and the destination's codes blended, if the constant is weighted to add up to one.
    if (attachment.rgbBlendOperation != MTLBlendOperationAdd) return std::nullopt;
    if (source == MTLBlendFactorOne && destination == MTLBlendFactorZero) return shader::ColorCode::Coded;
    if (source == MTLBlendFactorSourceAlpha && destination == MTLBlendFactorOneMinusSourceAlpha) return shader::ColorCode::Coded;
    if (source == MTLBlendFactorOne && destination == MTLBlendFactorOneMinusSourceAlpha) return shader::ColorCode::CodedTimesAlpha;
    if (source == MTLBlendFactorOne && destination == MTLBlendFactorOne) return shader::ColorCode::CodedWithoutConstant;
    return std::nullopt;
}

static shader::CompileKey stageKey(shader::Stage stage, MTLRenderPipelineDescriptor *descriptor) {
    return {
        .stage = stage,
        .amplification = uint8_t(std::max<NSUInteger>(descriptor.maxVertexAmplificationCount, 1)),
        .takesCommands = descriptor.supportIndirectCommandBuffers && descriptor.vertexFunction.patchType == MTLPatchTypeNone,
    };
}

shader::CompileKey fragmentKey(MTLRenderPipelineDescriptor *descriptor) {
    auto key = stageKey(shader::Stage::Fragment, descriptor);
    key.samples = uint8_t(descriptor.rasterSampleCount);
    key.flipsPointCoord = descriptor.pointCoordLowerLeft;
    for (unsigned i = 0; i < 8; i++)
        key.colorCodes |= unsigned(colorCode(descriptor.colorAttachments[i]).value_or(shader::ColorCode::Plain)) << 2 * i;
    key.codedTextures = wantedCodedTextures;
    return key;
}

shader::CompileKey vertexKey(MTLRenderPipelineDescriptor *descriptor, AdrenoFunctionVariant *fragment) {
    auto key = stageKey(shader::Stage::Vertex, descriptor);
    if (fragment) std::ranges::copy(fragment->_compiled.varyings, key.varyings);
    id<MTLFunction> function = descriptor.vertexFunction;
    if (function.patchType == MTLPatchTypeNone) return key;
    key.tessellation = {
        .vertices = function.patchType == MTLPatchTypeTriangle ? uint8_t(3) : uint8_t(4),
        .partition = uint8_t(descriptor.tessellationPartitionMode),
        .clockwise = descriptor.tessellationOutputWindingOrder == MTLWindingClockwise,
        .controlPoints = uint8_t(std::max<NSInteger>(function.patchControlPointCount, 0)),
    };
    return key;
}

shader::CompileKey compileKey(MTLComputePipelineDescriptor *descriptor) {
    const MTLSize threads = descriptor.requiredThreadsPerThreadgroup;
    return {
        .stage = shader::Stage::Compute,
        .threads = {uint16_t(threads.width), uint16_t(threads.height), uint16_t(threads.depth)},
        .codedTextures = wantedCodedTextures,
    };
}

id makeForCodedTextures(uint64_t textures, NS_NOESCAPE id (^make)(void)) {
    wantedCodedTextures = textures;
    id made = make();
    wantedCodedTextures = 0;
    return made;
}

// ---- Metal's calls

// Metal sets this option for compute and tile pipelines when MTL_LOG_COMPILE_STATS is on, but not for render pipelines, whose
// completion then uses a freed dictionary (27.3.1).
@interface AdrenoCompiler : MTLCompiler
@end

@implementation AdrenoCompiler

- (nullable id<MTLRenderPipelineState>)newRenderPipelineStateWithDescriptorInternal:(MTLRenderPipelineDescriptor *)descriptor
                                                                             options:(NSUInteger)options
                                                                          reflection:(MTLAutoreleasedRenderPipelineReflection _Nullable *_Nullable)reflection
                                                            destinationBinaryArchive:(nullable id<MTLBinaryArchive>)archive
                                                                               error:(NSError **)error
                                                                        compilerTask:(nullable id)compilerTask
                                                                   completionHandler:(nullable MTLNewRenderPipelineStateWithReflectionCompletionHandler)handler {
    if (_MTLCompilePerformanceStatisticsEnabled() != 0) options |= 1u << 22;
    return [super newRenderPipelineStateWithDescriptorInternal:descriptor options:options reflection:reflection destinationBinaryArchive:archive
                                                         error:error compilerTask:compilerTask completionHandler:handler];
}

@end

@implementation AdrenoDevice (Compiler)

- (MTLCompiler *)newCompilerWithFlags:(uint64_t)flags {
    NSBundle *bundle = [NSBundle bundleForClass:AdrenoDevice.class];
    NSString *plugin = [bundle pathForResource:@"libAdrenoCompiler" ofType:@"dylib"];
    // Metal's cache key covers the function, the pipeline and the driver's key; this identity covers the compiler. See metal_driver.py.
    NSData *identity = [NSData dataWithContentsOfURL:[bundle URLForResource:@"compiler" withExtension:@"identity"]];
    if (!plugin || identity.length != CC_SHA256_DIGEST_LENGTH) return nil;
    static constexpr uint32_t chip = shader::chipID;
    dispatch_data_t target = dispatch_data_create(&chip, sizeof chip, nil, DISPATCH_DATA_DESTRUCTOR_DEFAULT);
    return [[AdrenoCompiler alloc] initWithTargetData:target
                                            cacheUUID:static_cast<const uint8_t *>(identity.bytes)
                                           pluginPath:plugin
                                               device:self
                                        compilerFlags:flags];
}

- (int)llvmVersion { return shader::bitcodeVersion; }

// The AIR slice of a universal library.
- (MTLTargetDeviceArchitecture *)targetDeviceArchitecture {
    MTLTargetDeviceArchitecture *architecture = [MTLTargetDeviceArchitecture new];
    architecture.cpuType = 0x01000017;
    architecture.subType = 0xd;
    architecture.version = {1, 0, 0};
    architecture.driverVersion = 1;
    return architecture;
}

- (void *)vertexFunctionKeyWithRenderPipelineDescriptor:(MTLRenderPipelineDescriptor *)descriptor
                                                options:(NSUInteger)options
                                       nextStageVariant:(MTLFunctionVariant *)next
                                          vertexKeySize:(NSUInteger *)size {
    return copyKey(vertexKey(descriptor, (AdrenoFunctionVariant *)next), size);
}
- (void)freeVertexFunctionKey:(void *)key vertexKeySize:(NSUInteger)size { free(key); }

- (void *)fragmentFunctionKeyWithRenderPipelineDescriptor:(MTLRenderPipelineDescriptor *)descriptor
                                                  options:(NSUInteger)options
                                     previousStateVariant:(MTLFunctionVariant *)previous
                                          fragmentKeySize:(NSUInteger *)size {
    return copyKey(fragmentKey(descriptor), size);
}
- (void)freeFragmentFunctionKey:(void *)key fragmentKeySize:(NSUInteger)size { free(key); }

- (void *)computeFunctionKeyWithComputePipelineDescriptor:(MTLComputePipelineDescriptor *)descriptor
                                                  options:(NSUInteger)options
                                                  keySize:(NSUInteger *)size {
    return copyKey(compileKey(descriptor), size);
}
- (void)freeComputeFunctionKey:(void *)key keySize:(NSUInteger)size { free(key); }

- (MTLFunctionVariant *)newVertexVariantWithCompilerOutput:(dispatch_data_t)output pipelineStatisticsOutput:(dispatch_data_t)statistics {
    return [[AdrenoFunctionVariant alloc] initWithCompilerOutput:output];
}
- (MTLFunctionVariant *)newFragmentVariantWithCompilerOutput:(dispatch_data_t)output pipelineStatisticsOutput:(dispatch_data_t)statistics {
    return [[AdrenoFunctionVariant alloc] initWithCompilerOutput:output];
}
- (MTLFunctionVariant *)newComputeVariantWithCompilerOutput:(dispatch_data_t)output pipelineStatisticsOutput:(dispatch_data_t)statistics {
    return [[AdrenoFunctionVariant alloc] initWithCompilerOutput:output];
}

- (id<MTLRenderPipelineState>)newRenderPipelineWithDescriptor:(MTLRenderPipelineDescriptor *)descriptor
                                                vertexVariant:(AdrenoFunctionVariant *)vertex
                                              fragmentVariant:(AdrenoFunctionVariant *)fragment
                                                 errorMessage:(NSString *__autoreleasing *)message {
    return [[AdrenoRenderPipeline alloc] initWithDevice:self descriptor:descriptor vertex:vertex fragment:fragment error:message];
}
- (id<MTLComputePipelineState>)newComputePipelineWithDescriptor:(MTLComputePipelineDescriptor *)descriptor
                                                        variant:(AdrenoFunctionVariant *)kernel
                                                   errorMessage:(NSString *__autoreleasing *)message {
    return [[AdrenoComputePipeline alloc] initWithDevice:self descriptor:descriptor kernel:kernel error:message];
}

@end

@implementation AdrenoFunctionVariant

- (instancetype)initWithCompilerOutput:(dispatch_data_t)output {
    if (!(self = [super initWithCompilerOutput:output])) return nil;
    _output = [(NSData *)output copy];
    [_output getBytes:&_compiled length:std::min<NSUInteger>(_output.length, sizeof _compiled)];
    return self;
}

@end
