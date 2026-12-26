// SPDX-License-Identifier: BSD-2-Clause-Patent
// What the driver uses of Metal.framework beyond its public headers: the _MTL* classes it derives from, macOS 27.3. A base class answers
// most of its protocol, not all of it; tests/metal/driver_contract.py lists what is left to a driver.
#pragma once
#import <IOKit/IOKitLib.h>
#import <IOSurface/IOSurfaceRef.h>
#import <Metal/Metal.h>

NS_ASSUME_NONNULL_BEGIN

// In bytes from the start of the surface's memory, also for a surface without a CPU address.
extern "C" size_t IOSurfaceGetOffsetOfPlane(IOSurfaceRef surface, size_t plane);
extern "C" uint32_t IOSurfaceGetCompressionTypeOfPlane(IOSurfaceRef surface, size_t plane);

// Metal's compile-time statistics flag byte, written by __MTLSetCompileTimeStatisticsEnabled.
extern "C" uint8_t _MTLCompilePerformanceStatisticsEnabled(void);

// Clients look these up by name on the objects they are given.
@protocol MTLDeviceSPI <MTLDevice>
@end
@protocol MTLCommandQueueSPI <MTLCommandQueue>
@end
@protocol MTLCommandBufferSPI <MTLCommandBuffer>
@end
@protocol MTLTextureSPI <MTLTexture>
@end
@protocol MTLBufferSPI <MTLBuffer>
@end
@protocol MTLHeapSPI <MTLHeap>
@end
@protocol MTL4CommandQueueSPI <MTL4CommandQueue>
@end
@protocol MTL4CommandBufferSPI <MTL4CommandBuffer>
@end
@protocol MTL4CommandAllocatorSPI <MTL4CommandAllocator>
@end
@protocol MTL4RenderCommandEncoderSPI <MTL4RenderCommandEncoder>
@end
@protocol MTL4ComputeCommandEncoderSPI <MTL4ComputeCommandEncoder>
@end
@protocol MTL4ArgumentTableSPI <MTL4ArgumentTable>
@end
@protocol MTL4CompilerSPI <MTL4Compiler>
@end

@interface _MTLObjectWithLabel : NSObject
@property (nullable, copy, atomic) NSString *label;
@end

// ---- device

// The structure the base class answers its max* and min* queries from, and which some clients read directly.
typedef struct {
    uint32_t maxFramebufferStorageBits, linearTextureArrayAlignmentBytes, linearTextureArrayAlignmentSlice;
    uint32_t maxTileBuffers, maxTileTextures, maxTileSamplers, maxTileInlineDataSize, minTilePixels;
    uint32_t maxColorAttachments, maxVertexAttributes;
    uint32_t maxVertexBuffers, maxVertexTextures, maxVertexSamplers, maxVertexInlineDataSize, maxInterpolants;
    uint32_t maxFragmentBuffers, maxFragmentTextures, maxFragmentSamplers, maxFragmentInlineDataSize;
    uint32_t maxComputeBuffers, maxComputeTextures, maxComputeSamplers, maxComputeInlineDataSize, maxComputeLocalMemorySizes;
    uint32_t maxTotalComputeThreadsPerThreadgroup, maxComputeThreadgroupMemory;
    float maxLineWidth, maxPointSize;
    uint32_t maxVisibilityQueryOffset, padmaxBufferLength;
    uint32_t minConstantBufferAlignmentBytes, minBufferNoCopyAlignmentBytes;
    uint32_t maxTextureWidth1D, maxTextureWidth2D, maxTextureHeight2D, maxTextureWidth3D, maxTextureHeight3D, maxTextureDepth3D;
    uint32_t maxTextureDimensionCube, maxTextureLayers;
    uint32_t linearTextureAlignmentBytes, iosurfaceTextureAlignmentBytes, iosurfaceReadOnlyTextureAlignmentBytes;
    uint32_t deviceLinearTextureAlignmentBytes, deviceLinearReadOnlyTextureAlignmentBytes;
    uint32_t maxFunctionConstantIndices, maxComputeThreadgroupMemoryAlignmentBytes, maxInterpolatedComponents, maxTessellationFactor;
    uint32_t maxIndirectBuffers, maxIndirectTextures, maxIndirectSamplers, maxIndirectSamplersPerDevice;
    uint32_t maxFenceInstances, maxViewportCount, maxCustomSamplePositions;
    uint32_t maxVertexAmplificationFactor, maxVertexAmplificationCount;
    uint32_t maxTextureBufferWidth, maxComputeAttributes, maxIOCommandsInFlight, maxPredicatedNestingDepth;
    uint32_t maxAccelerationStructureLevels, maxConstantBufferArguments;
    uint64_t maxBufferLength;
} MTLDeviceLimits;

typedef struct {
    unsigned short major;
    unsigned char minor;
    unsigned char update;
} MTLTargetDeviceArchVersion;

typedef struct {
    uint32_t major, minor;
} MTLAccelerationStructureVersion;

@interface MTLTargetDeviceArchitecture : NSObject
@property (nonatomic) unsigned int cpuType;
@property (nonatomic) unsigned int subType;
@property (nonatomic) MTLTargetDeviceArchVersion version;
@property (nonatomic) unsigned long long driverVersion;
@end

@interface _MTLDevice : NSObject <MTLDevice>
- (const MTLDeviceLimits *)limits;
- (void)initLimits;
@end

// The class the system instantiates for a graphics accelerator, in IOGPU.framework.
@interface IOGPUMetalDevice : NSObject
@end

// ---- commands

typedef struct {
    __unsafe_unretained id origin, dimensions;
} MTLTensorSlice;

@interface _MTLCommandQueue : _MTLObjectWithLabel <MTLCommandQueue>
- (nullable instancetype)initWithDevice:(id<MTLDevice>)device descriptor:(MTLCommandQueueDescriptor *)descriptor;
- (void)commitCommandBuffer:(id<MTLCommandBuffer>)commandBuffer wake:(BOOL)wake;
- (BOOL)_submitAvailableCommandBuffers;
- (BOOL)submitCommandBuffer:(id<MTLCommandBuffer>)commandBuffer;
- (void)submitCommandBuffers:(const id<MTLCommandBuffer> _Nonnull __unsafe_unretained *_Nonnull)commandBuffers count:(NSUInteger)count;
- (void)commandBufferDidComplete:(id<MTLCommandBuffer>)commandBuffer
                       startTime:(uint64_t)start
                  completionTime:(uint64_t)end
                           error:(nullable NSError *)error;
@end

@interface _MTLCommandBuffer : _MTLObjectWithLabel <MTLCommandBuffer>
- (nullable instancetype)initWithQueue:(id<MTLCommandQueue>)queue retainedReferences:(BOOL)retained;
- (void)didScheduleWithStartTime:(uint64_t)start endTime:(uint64_t)end error:(nullable NSError *)error;
- (void)presentDrawable:(id<MTLDrawable>)drawable options:(nullable NSDictionary *)options;
@end

@interface _MTLCommandEncoder : _MTLObjectWithLabel <MTLCommandEncoder>
- (nullable instancetype)initWithCommandBuffer:(id<MTLCommandBuffer>)commandBuffer;
- (NSUInteger)getType;
@end

@interface _MTLParallelRenderCommandEncoder : _MTLObjectWithLabel <MTLParallelRenderCommandEncoder>
- (nullable instancetype)initWithCommandBuffer:(id<MTLCommandBuffer>)commandBuffer renderPassDescriptor:(MTLRenderPassDescriptor *)descriptor;
@end

// ---- resources

@interface _MTLResource : _MTLObjectWithLabel <MTLResource>
@end

@interface _MTLHeap : _MTLObjectWithLabel <MTLHeap>
- (nullable instancetype)initWithType:(MTLHeapType)type options:(MTLResourceOptions)options;
@end

@interface _MTLSamplerState : NSObject <MTLSamplerState>
- (nullable instancetype)initWithDevice:(id<MTLDevice>)device samplerDescriptor:(MTLSamplerDescriptor *)descriptor;
@end

@interface _MTLDepthStencilState : NSObject <MTLDepthStencilState>
- (nullable instancetype)initWithDevice:(id<MTLDevice>)device depthStencilDescriptor:(MTLDepthStencilDescriptor *)descriptor;
@end

@interface _MTLFence : _MTLObjectWithLabel <MTLFence>
@end

@interface MTLSharedEventHandle (SPI)
- (nullable instancetype)initWithSharedEvent:(id<MTLSharedEvent>)event;
- (mach_port_t)eventPort;
- (uint64_t)labelTraceID;
@end

@interface MTLSharedTextureHandle (SPI)
- (nullable instancetype)initWithIOSurface:(IOSurfaceRef)surface label:(nullable NSString *)label;
@end

// ---- pipelines

@interface MTLFunctionVariant : NSObject
- (nullable instancetype)initWithCompilerOutput:(dispatch_data_t)output;
@end

// What OpenGL's renderer sets and Metal has no public word for. It clips z and picks the vertex of a flat primitive in its shaders.
typedef NS_ENUM(NSUInteger, MTLLogicOperation) {
    MTLLogicOperationClear, MTLLogicOperationSet, MTLLogicOperationCopy, MTLLogicOperationCopyInverted, MTLLogicOperationNoop,
    MTLLogicOperationInvert, MTLLogicOperationAnd, MTLLogicOperationNand, MTLLogicOperationOr, MTLLogicOperationNor, MTLLogicOperationXor,
    MTLLogicOperationEquivalence, MTLLogicOperationAndReverse, MTLLogicOperationAndInverted, MTLLogicOperationOrReverse,
    MTLLogicOperationOrInverted,
};
@interface MTLRenderPipelineDescriptor (SPI)
@property (nonatomic, readonly, getter=isLogicOperationEnabled) BOOL logicOperationEnabled;
@property (nonatomic, readonly) MTLLogicOperation logicOperation;
@property (nonatomic, readonly) NSUInteger sampleMask;
@property (nonatomic, readonly) float sampleCoverage;
@property (nonatomic, readonly) BOOL sampleCoverageInvert;
@property (nonatomic, readonly, getter=isPointCoordLowerLeft) BOOL pointCoordLowerLeft;
@property (nonatomic, readonly) BOOL openGLModeEnabled;
@end

@interface _MTLRenderPipelineState : NSObject <MTLRenderPipelineState>
- (nullable instancetype)initWithDevice:(id<MTLDevice>)device pipelineStateDescriptor:(MTLRenderPipelineDescriptor *)descriptor;
@end

@interface _MTLComputePipelineState : NSObject <MTLComputePipelineState>
- (nullable instancetype)initWithDevice:(id<MTLDevice>)device pipelineStateDescriptor:(MTLComputePipelineDescriptor *)descriptor;
@end

@interface MTLCompiler : NSObject
- (nullable instancetype)initWithTargetData:(dispatch_data_t)targetData
                                  cacheUUID:(const uint8_t *)cacheUUID
                                 pluginPath:(NSString *)pluginPath
                                     device:(id<MTLDevice>)device
                              compilerFlags:(NSUInteger)flags;
- (nullable id<MTLRenderPipelineState>)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)descriptor
                                                                    options:(MTLPipelineOption)options
                                                                 reflection:(MTLAutoreleasedRenderPipelineReflection _Nullable *_Nullable)reflection
                                                                      error:(NSError **)error
                                                          completionHandler:(nullable MTLNewRenderPipelineStateWithReflectionCompletionHandler)handler;
- (nullable id<MTLRenderPipelineState>)newRenderPipelineStateWithDescriptorInternal:(MTLRenderPipelineDescriptor *)descriptor
                                                                             options:(NSUInteger)options
                                                                          reflection:(MTLAutoreleasedRenderPipelineReflection _Nullable *_Nullable)reflection
                                                            destinationBinaryArchive:(nullable id<MTLBinaryArchive>)archive
                                                                               error:(NSError **)error
                                                                        compilerTask:(nullable id)compilerTask
                                                                   completionHandler:(nullable MTLNewRenderPipelineStateWithReflectionCompletionHandler)handler;
@end

// ---- argument buffers

@interface _MTLIndirectArgumentBufferLayout : NSObject
@end

@interface _MTLIndirectArgumentEncoder : _MTLObjectWithLabel <MTLArgumentEncoder>
- (nullable instancetype)initWithLayout:(_MTLIndirectArgumentBufferLayout *)layout device:(id<MTLDevice>)device;
@end

// ---- indirect command buffers

@interface _MTLIndirectRenderCommand : NSObject <MTLIndirectRenderCommand>
@end
@interface _MTLIndirectComputeCommand : NSObject <MTLIndirectComputeCommand>
@end

// ---- Metal 4

// Where a profiler wants its samples; all that is known of it is its size.
typedef union {
    struct { uint32_t first : 8, second : 24, third; uint64_t fourth, fifth; } one, other;
} MTL4SampledProgram;

@interface _MTL4CommitFeedback : NSObject <MTL4CommitFeedback>
- (void)commandBufferComplete:(uint64_t)start completionTime:(uint64_t)end error:(nullable NSError *)error executeHandlers:(BOOL)execute;
@end

@interface _MTL4CommandQueue : _MTLObjectWithLabel <MTL4CommandQueue>
- (nullable instancetype)initWithDescriptor:(MTL4CommandQueueDescriptor *)descriptor device:(id<MTLDevice>)device;
// Null when nobody wants to know how the commit goes.
- (nullable _MTL4CommitFeedback *)preCommit:(const id<MTL4CommandBuffer> _Nonnull __unsafe_unretained *_Nonnull)commandBuffers
                                      count:(NSUInteger)count
                                    options:(nullable MTL4CommitOptions *)options NS_RETURNS_RETAINED;
@end

@interface _MTL4CommandAllocator : _MTLObjectWithLabel <MTL4CommandAllocator>
- (nullable instancetype)initWithDevice:(id<MTLDevice>)device descriptor:(MTL4CommandAllocatorDescriptor *)descriptor;
@end

@interface _MTL4CommandBuffer : _MTLObjectWithLabel <MTL4CommandBuffer>
- (nullable instancetype)initWithDevice:(id<MTLDevice>)device;
- (id<MTL4CommandAllocator>)commandAllocator;
@end

@interface _MTL4CommandEncoder : _MTLObjectWithLabel <MTL4CommandEncoder>
- (nullable instancetype)initWithCommandAllocator:(id<MTL4CommandAllocator>)allocator;
- (void)setCommandBuffer:(id<MTL4CommandBuffer>)commandBuffer;
@end
@interface _MTL4RenderCommandEncoder : _MTL4CommandEncoder
@end
@interface _MTL4ComputeCommandEncoder : _MTL4CommandEncoder
@end

@interface _MTL4ArgumentTable : _MTLObjectWithLabel <MTL4ArgumentTable>
- (nullable instancetype)initWithDescriptor:(MTL4ArgumentTableDescriptor *)descriptor device:(id<MTLDevice>)device;
@end

@interface _MTL4Compiler : _MTLObjectWithLabel <MTL4Compiler>
- (nullable instancetype)initWithDevice:(id<MTLDevice>)device descriptor:(MTL4CompilerDescriptor *)descriptor;
@end

// A client waits for the block, which it neither copies nor retains, and for the word that no handler is left to run.
@interface _MTL4DispatchBlockCompilerTask : NSObject <MTL4CompilerTask>
- (nullable instancetype)initWithCompiler:(id<MTL4Compiler>)compiler;
- (void)setStatus:(MTL4CompilerTaskStatus)status;
- (void)setBlock:(NS_RELEASES_ARGUMENT id)block;
- (void)setHasNoPendingCompletionHandlers;
@end

NS_ASSUME_NONNULL_END
