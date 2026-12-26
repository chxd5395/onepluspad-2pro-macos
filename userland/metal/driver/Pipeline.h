// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#import "Compiler.h"

#include <vector>

NS_ASSUME_NONNULL_BEGIN

class Recording;

// What an encoder needs of a pipeline's stage: its arguments, and the samplers the function brings itself.
struct StageInterface {
    shader::Arguments arguments;
    uint32_t constantSamplers[16];                     // heap slots
};

struct VertexBuffers {
    uint32_t used;                                     // the buffers the hardware fetches attributes from
    uint32_t dynamicStrides;                           // those whose stride comes with the buffer
    uint32_t strides[31];
};

// A texture that holds codes changes the code of the functions that read it, and which textures do is known only when they are bound.
// So a pipeline makes itself again for each set of coded textures it meets in a draw or dispatch, and fails their RECORDING if it cannot.
@interface AdrenoRenderPipeline : _MTLRenderPipelineState {
@public
    VkPipeline _pipeline;
    StageInterface _vertex, _fragment;
    VertexBuffers _vertexBuffers;
    shader::Tessellation _tessellation;
    MTLTessellationFactorStepFunction _factorStep;
    bool _scalesFactors;
    float _mostFactor;
    uint8_t _usedColors;                               // the colour attachments its fragments read or may write
    bool _takesCommands;                               // from indirect command buffers
    MTL4RenderPipelineDescriptor *_Nullable _unspecialized;             // that leaves something of the attachments open
    MTLRenderPipelineReflection *_Nullable _reflection;                 // when Metal 4 was asked for it
}
- (nullable instancetype)initWithDevice:(AdrenoDevice *)device
                             descriptor:(MTLRenderPipelineDescriptor *)descriptor
                                 vertex:(AdrenoFunctionVariant *)vertex
                               fragment:(nullable AdrenoFunctionVariant *)fragment
                                  error:(NSString *_Nullable *_Nullable)error;
- (nullable AdrenoRenderPipeline *)pipelineForCodedTextures:(uint64_t)codedTextures in:(Recording &)recording;
@end

@interface AdrenoComputePipeline : _MTLComputePipelineState {
@public
    VkPipeline _pipeline;
    StageInterface _kernel;
    MTLSize _requiredThreads;                          // zero: whatever a dispatch asks for
    uint32_t _threadgroupBytes;                        // that the function declares itself
    MTLComputePipelineReflection *_Nullable _reflection;                // when Metal 4 was asked for it
}
- (nullable instancetype)initWithDevice:(AdrenoDevice *)device
                             descriptor:(MTLComputePipelineDescriptor *)descriptor
                                 kernel:(AdrenoFunctionVariant *)kernel
                                  error:(NSString *_Nullable *_Nullable)error;
- (nullable AdrenoComputePipeline *)pipelineForCodedTextures:(uint64_t)codedTextures in:(Recording &)recording;
- (nullable AdrenoComputePipeline *)pipelineForThreadgroup:(MTLSize)size in:(Recording &)recording;
@end

NS_ASSUME_NONNULL_END
