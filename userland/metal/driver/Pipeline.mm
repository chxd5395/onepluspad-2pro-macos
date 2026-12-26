// SPDX-License-Identifier: BSD-2-Clause-Patent
#import "Pipeline.h"
#include "PipelineVariants.h"
#import "Recording.h"
#include "Hazards.h"

#include <algorithm>
#include <bit>
#include <math.h>

namespace {

// ---- stages

// The machine code of one function on the GPU.
class LoadedStage {
public:
    LoadedStage() = default;
    LoadedStage(const LoadedStage &) = delete;

    bool load(adreno::Device *gpu, NSData *output) {
        _gpu = gpu;
        const auto *compiled = static_cast<const shader::CompiledStage *>(output.bytes);
        const auto *code = reinterpret_cast<const uint8_t *>(compiled + 1);
        size_t left = output.length - sizeof *compiled;
        for (uint32_t bytes : compiled->codeBytes) {
            if (!bytes) break;
            if (bytes > left) return false;
            adreno::ShaderCode *one = adreno::loadShader(gpu, {code, bytes});
            if (!one) return false;
            _code.push_back(one);
            code += bytes;
            left -= bytes;
        }
        for (uint32_t slots = compiled->arguments.samplers >> 16; slots; slots &= slots - 1) {
            const int i = std::countr_zero(slots);
            const uint32_t slot = adreno::reserveSampler(gpu, compiled->constantSampler[i]);
            if (!slot) return false;
            _samplers.push_back(slot);
            _interface.constantSamplers[i] = slot;
        }
        _interface.arguments = compiled->arguments;
        return !_code.empty();
    }
    ~LoadedStage() {
        for (adreno::ShaderCode *one : _code) adreno::freeShader(_gpu, one);
        for (uint32_t slot : _samplers) adreno::releaseSlot(_gpu, slot);
    }

    const StageInterface &interface() const { return _interface; }
    size_t parts() const { return _code.size(); }
    adreno::ShaderLink link(size_t part) const { return adreno::link(_code[part]); }

private:
    adreno::Device *_gpu = nullptr;
    std::vector<adreno::ShaderCode *> _code;
    std::vector<uint32_t> _samplers;
    StageInterface _interface = {};
};

VkPipelineShaderStageCreateInfo stageInfo(const adreno::ShaderLink &link, VkShaderStageFlagBits stage) {
    return {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .pNext = &link, .stage = stage, .pName = "main"};
}

// ---- fixed function state

VkBlendFactor blendFactor(MTLBlendFactor factor) {
    static constexpr VkBlendFactor all[] = {
        VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE,
        VK_BLEND_FACTOR_SRC_COLOR, VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR, VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
        VK_BLEND_FACTOR_DST_COLOR, VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR, VK_BLEND_FACTOR_DST_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA,
        VK_BLEND_FACTOR_SRC_ALPHA_SATURATE,
        VK_BLEND_FACTOR_CONSTANT_COLOR, VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR,
        VK_BLEND_FACTOR_CONSTANT_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA,
        VK_BLEND_FACTOR_SRC1_COLOR, VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR, VK_BLEND_FACTOR_SRC1_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA,
    };
    return all[factor];
}

VkPipelineColorBlendAttachmentState blendState(MTLRenderPipelineColorAttachmentDescriptor *attachment) {
    const MTLColorWriteMask mask = attachment.writeMask;
    return {
        .blendEnable = attachment.blendingEnabled && format::info(attachment.pixelFormat).values == format::Values::Float,
        .srcColorBlendFactor = blendFactor(attachment.sourceRGBBlendFactor),
        .dstColorBlendFactor = blendFactor(attachment.destinationRGBBlendFactor),
        .colorBlendOp = VkBlendOp(attachment.rgbBlendOperation),      // the two have the same values
        .srcAlphaBlendFactor = blendFactor(attachment.sourceAlphaBlendFactor),
        .dstAlphaBlendFactor = blendFactor(attachment.destinationAlphaBlendFactor),
        .alphaBlendOp = VkBlendOp(attachment.alphaBlendOperation),
        .colorWriteMask = (mask & MTLColorWriteMaskRed ? VK_COLOR_COMPONENT_R_BIT : 0u) |
                          (mask & MTLColorWriteMaskGreen ? VK_COLOR_COMPONENT_G_BIT : 0u) |
                          (mask & MTLColorWriteMaskBlue ? VK_COLOR_COMPONENT_B_BIT : 0u) |
                          (mask & MTLColorWriteMaskAlpha ? VK_COLOR_COMPONENT_A_BIT : 0u),
    };
}
static_assert(int(MTLBlendOperationAdd) == VK_BLEND_OP_ADD && int(MTLBlendOperationReverseSubtract) == VK_BLEND_OP_REVERSE_SUBTRACT &&
              int(MTLBlendOperationMin) == VK_BLEND_OP_MIN && int(MTLBlendOperationMax) == VK_BLEND_OP_MAX);

VkLogicOp logicOp(MTLLogicOperation operation) {
    static constexpr VkLogicOp all[] = {
        VK_LOGIC_OP_CLEAR, VK_LOGIC_OP_SET, VK_LOGIC_OP_COPY, VK_LOGIC_OP_COPY_INVERTED, VK_LOGIC_OP_NO_OP, VK_LOGIC_OP_INVERT,
        VK_LOGIC_OP_AND, VK_LOGIC_OP_NAND, VK_LOGIC_OP_OR, VK_LOGIC_OP_NOR, VK_LOGIC_OP_XOR, VK_LOGIC_OP_EQUIVALENT,
        VK_LOGIC_OP_AND_REVERSE, VK_LOGIC_OP_AND_INVERTED, VK_LOGIC_OP_OR_REVERSE, VK_LOGIC_OP_OR_INVERTED,
    };
    return all[operation];
}

// GL_SAMPLE_COVERAGE and GL_SAMPLE_MASK.
VkSampleMask sampleMask(MTLRenderPipelineDescriptor *descriptor) {
    if (descriptor.sampleCoverage >= 1) return VkSampleMask(descriptor.sampleMask);       // also OpenGL without GL_SAMPLE_COVERAGE, whatever the inversion
    const uint32_t covered = (1u << lroundf(descriptor.sampleCoverage * float(descriptor.rasterSampleCount))) - 1;
    return VkSampleMask(descriptor.sampleMask) & (descriptor.sampleCoverageInvert ? ~covered : covered);
}

struct VertexInput {
    std::vector<VkVertexInputAttributeDescription> attributes;
    std::vector<VkVertexInputBindingDescription> bindings;
    std::vector<VkVertexInputBindingDivisorDescription> divisors;
};

VkFormat attributeFormat(MTLVertexDescriptor *descriptor, const shader::CompiledStage &vertex, unsigned location) {
    return format::vertex(descriptor.attributes[location].format, vertex.floatAttributes >> location & 1);
}

// The attributes that the function fetches. A buffer keeps its Metal index as its binding.
VertexInput vertexInput(MTLVertexDescriptor *descriptor, const shader::CompiledStage &vertex, VertexBuffers &buffers) {
    VertexInput input;
    buffers = {};
    forEachBit(vertex.vertexAttributes, [&](unsigned location) {
        MTLVertexAttributeDescriptor *attribute = descriptor.attributes[location];
        const uint32_t binding = uint32_t(attribute.bufferIndex);
        input.attributes.push_back({location, binding, attributeFormat(descriptor, vertex, location), uint32_t(attribute.offset)});
        buffers.used |= 1u << binding;
    });
    for (uint32_t used = buffers.used; used; used &= used - 1) {
        const uint32_t binding = std::countr_zero(used);
        MTLVertexBufferLayoutDescriptor *layout = descriptor.layouts[binding];
        const bool perVertex = layout.stepFunction == MTLVertexStepFunctionPerVertex;
        // Instances a stride of zero apart all fetch the first element. A divisor of zero would fetch that of the base instance.
        const bool constant = layout.stepFunction == MTLVertexStepFunctionConstant;
        const bool dynamic = layout.stride == MTLBufferLayoutStrideDynamic && !constant;
        const uint32_t stride = dynamic || constant ? 0 : uint32_t(layout.stride);
        input.bindings.push_back({binding, stride, perVertex ? VK_VERTEX_INPUT_RATE_VERTEX : VK_VERTEX_INPUT_RATE_INSTANCE});
        buffers.strides[binding] = stride;
        if (dynamic) buffers.dynamicStrides |= 1u << binding;
        if (!perVertex) input.divisors.push_back({binding, constant ? 1 : uint32_t(layout.stepRate)});
    }
    return input;
}

// Whatever Metal sets on an encoder.
constexpr VkDynamicState dynamicStates[] = {
    VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT, VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT, VK_DYNAMIC_STATE_CULL_MODE, VK_DYNAMIC_STATE_FRONT_FACE,
    VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY, VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE, VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE,
    VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE, VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE, VK_DYNAMIC_STATE_DEPTH_COMPARE_OP,
    VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE, VK_DYNAMIC_STATE_STENCIL_OP, VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK,
    VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_STENCIL_REFERENCE,
    VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE, VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_DEPTH_CLAMP_ENABLE_EXT,
    VK_DYNAMIC_STATE_DEPTH_CLIP_ENABLE_EXT, VK_DYNAMIC_STATE_DEPTH_BOUNDS_TEST_ENABLE, VK_DYNAMIC_STATE_DEPTH_BOUNDS,
    VK_DYNAMIC_STATE_POLYGON_MODE_EXT, VK_DYNAMIC_STATE_LINE_WIDTH, VK_DYNAMIC_STATE_BLEND_CONSTANTS,
};

NSString *stageProblem(NSData *output, const shader::CompileKey &key) {
    if (output.length < sizeof(shader::CompiledStage)) return @"the compiler returned no code";
    shader::CompiledStage compiled;
    [output getBytes:&compiled length:sizeof compiled];
    return compiled.key == key ? nil : @"the compiler returned code for another pipeline";
}

// Functions to call through a table; see supportsFunctionPointers. Private ones have become part of the function.
NSString *_Nullable linkProblem(MTLLinkedFunctions *_Nullable linked) {
    return linked.functions.count || linked.binaryFunctions.count ? @"visible functions are not supported" : nil;
}

// All that can keep compiled code from becoming a pipeline. Metal's error has this text, and the same code as one of the compiler's.
NSString *const noMemory = @"out of memory for the pipeline";

NSString *const uncoded = @"a texture of video or an extended range that the function cannot be compiled for";
NSString *const tooWide = @"a threadgroup of no threads, or of more than the pipeline allows";

// The variant for what is WANTED of the pipeline that MAKE compiles again for coded TEXTURES; without one RECORDING fails, for the reason
// REFUSAL.
template <typename Pipeline, typename Make>
Pipeline *_Nullable findVariant(PipelineVariants<Pipeline *> &variants, uint64_t wanted, uint64_t textures, NSString *refusal,
                                Recording &recording, Make make) {
    const std::optional<Pipeline *> found = variants.find(wanted, [&]() -> std::optional<Pipeline *> {
        __block NSError *error = nil;
        Pipeline *made = makeForCodedTextures(textures, ^id { return make(&error); });
        if (!made && [error.localizedDescription isEqualToString:noMemory]) return std::nullopt;
        return made;
    });
    if (!found) recording.failWithoutMemoryFor(@"a pipeline");
    else if (!*found) recording.fail(refusal);
    return found.value_or(nil);
}

}  // namespace

// ---- render pipelines

@implementation AdrenoRenderPipeline {
    AdrenoDevice *__unsafe_unretained _device;
    LoadedStage _vertexStage, _fragmentStage;
    MTLRenderPipelineDescriptor *_descriptor;
    PipelineVariants<AdrenoRenderPipeline *> _coded;
}

- (instancetype)initWithDevice:(AdrenoDevice *)device
                    descriptor:(MTLRenderPipelineDescriptor *)descriptor
                        vertex:(AdrenoFunctionVariant *)vertex
                      fragment:(AdrenoFunctionVariant *)fragment
                         error:(NSString **)error {
    if (!(self = [super initWithDevice:device pipelineStateDescriptor:descriptor])) return nil;
    _device = device;
    _descriptor = [descriptor copy];
    NSString *problem = linkProblem(descriptor.vertexLinkedFunctions) ?: linkProblem(descriptor.fragmentLinkedFunctions);
    if (!problem) problem = stageProblem(vertex->_output, vertexKey(descriptor, fragment));
    if (!problem && fragment) {
        // The coded textures were asked for on another thread than this, if Metal chose to.
        shader::CompileKey key = fragmentKey(descriptor);
        key.codedTextures = fragment->_compiled.key.codedTextures;
        problem = stageProblem(fragment->_output, key);
    }
    for (unsigned i = 0; i < 8 && !problem; i++)
        if (!colorCode(descriptor.colorAttachments[i])) problem = @"BGR10_XR cannot be blended with these factors";
    forEachBit(vertex->_compiled.vertexAttributes, [&](unsigned location) {
        if (!problem && !attributeFormat(descriptor.vertexDescriptor, vertex->_compiled, location))
            problem = [NSString stringWithFormat:@"attribute %u cannot be fetched from vertex format %lu", location,
                                                 descriptor.vertexDescriptor.attributes[location].format];
    });
    if (!problem && descriptor.maxVertexAmplificationCount > 1) problem = @"vertex amplification is not supported";
    if (!problem && (!_vertexStage.load(device->_gpu, vertex->_output) || (fragment && !_fragmentStage.load(device->_gpu, fragment->_output)) ||
                     ![self makePipelineWithVertex:vertex->_compiled fragment:fragment ? &fragment->_compiled : nullptr]))
        problem = noMemory;
    if (problem) {
        if (error) *error = problem;
        return nil;
    }
    _vertex = _vertexStage.interface();
    _fragment = _fragmentStage.interface();
    for (unsigned i = 0; i < 8 && fragment; i++) {
        const shader::CompiledStage &compiled = fragment->_compiled;
        const bool writes = compiled.writesAttachments >> i & 1 && descriptor.colorAttachments[i].writeMask != MTLColorWriteMaskNone;
        if (writes || compiled.readsAttachments >> i & 1) _usedColors |= 1 << i;
    }
    _takesCommands = vertex->_compiled.key.takesCommands;
    _factorStep = descriptor.tessellationFactorStepFunction;
    _scalesFactors = descriptor.tessellationFactorScaleEnabled;
    _mostFactor = float(descriptor.maxTessellationFactor);
    return self;
}

- (bool)makePipelineWithVertex:(const shader::CompiledStage &)vertex fragment:(const shader::CompiledStage *)fragment {
    MTLRenderPipelineDescriptor *descriptor = _descriptor;
    _tessellation = vertex.key.tessellation;

    static constexpr VkShaderStageFlagBits vertexParts[] = {
        VK_SHADER_STAGE_VERTEX_BIT, VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT, VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT,
    };
    adreno::ShaderLink links[4];
    VkPipelineShaderStageCreateInfo stages[4];
    uint32_t stageCount = 0;
    for (size_t part = 0; part < _vertexStage.parts(); part++, stageCount++) {
        links[stageCount] = _vertexStage.link(part);
        stages[stageCount] = stageInfo(links[stageCount], vertexParts[part]);
    }
    if (fragment) {
        links[stageCount] = _fragmentStage.link(0);
        stages[stageCount] = stageInfo(links[stageCount], VK_SHADER_STAGE_FRAGMENT_BIT);
        stageCount++;
    }

    const VertexInput input = vertexInput(descriptor.vertexDescriptor, vertex, _vertexBuffers);
    const VkPipelineVertexInputDivisorStateCreateInfo divisorState = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_DIVISOR_STATE_CREATE_INFO,
        .vertexBindingDivisorCount = uint32_t(input.divisors.size()),
        .pVertexBindingDivisors = input.divisors.data(),
    };
    const VkPipelineVertexInputStateCreateInfo inputState = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
        .pNext = input.divisors.empty() ? nullptr : &divisorState,
        .vertexBindingDescriptionCount = uint32_t(input.bindings.size()),
        .pVertexBindingDescriptions = input.bindings.data(),
        .vertexAttributeDescriptionCount = uint32_t(input.attributes.size()),
        .pVertexAttributeDescriptions = input.attributes.data(),
    };
    const VkPipelineInputAssemblyStateCreateInfo assembly = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = _tessellation.vertices ? VK_PRIMITIVE_TOPOLOGY_PATCH_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
    };
    const VkPipelineTessellationStateCreateInfo tessellation = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_STATE_CREATE_INFO,
        .patchControlPoints = 1,                       // the patch's index, see shader::TessellationFactors
    };
    const VkPipelineViewportStateCreateInfo viewport = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    const VkPipelineRasterizationStateCreateInfo rasterization = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .rasterizerDiscardEnable = !descriptor.rasterizationEnabled,
    };
    const VkSampleMask samples = sampleMask(descriptor);
    const VkPipelineMultisampleStateCreateInfo multisample = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = VkSampleCountFlagBits(descriptor.rasterSampleCount),
        .pSampleMask = &samples,
        .alphaToCoverageEnable = descriptor.alphaToCoverageEnabled,
        .alphaToOneEnable = descriptor.alphaToOneEnabled,
    };
    const VkPipelineDepthStencilStateCreateInfo depthStencil = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};

    VkPipelineColorBlendAttachmentState blend[8];
    VkFormat formats[8];
    uint32_t colors = 0;
    for (uint32_t i = 0; i < 8; i++) {
        MTLRenderPipelineColorAttachmentDescriptor *attachment = descriptor.colorAttachments[i];
        formats[i] = format::info(attachment.pixelFormat).format;
        blend[i] = blendState(attachment);
        if (formats[i] != VK_FORMAT_UNDEFINED) colors = i + 1;
    }
    const VkPipelineColorBlendStateCreateInfo blendInfo = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        // Overlapping fragments take turns, which costs a flush each, so only where one reads what the last one wrote.
        .flags = fragment && fragment->readsAttachments
                     ? VkPipelineColorBlendStateCreateFlags(VK_PIPELINE_COLOR_BLEND_STATE_CREATE_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_BIT_EXT)
                     : 0,
        .logicOpEnable = descriptor.logicOperationEnabled,
        .logicOp = logicOp(descriptor.logicOperation),
        .attachmentCount = colors,
        .pAttachments = blend,
    };
    const VkPipelineDynamicStateCreateInfo dynamic = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
        .dynamicStateCount = std::size(dynamicStates),
        .pDynamicStates = dynamicStates,
    };
    const format::Info &depth = format::info(descriptor.depthAttachmentPixelFormat), &stencil = format::info(descriptor.stencilAttachmentPixelFormat);
    const VkPipelineRenderingCreateInfo rendering = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
        .colorAttachmentCount = colors,
        .pColorAttachmentFormats = formats,
        .depthAttachmentFormat = depth.aspects & VK_IMAGE_ASPECT_DEPTH_BIT ? depth.format : VK_FORMAT_UNDEFINED,
        .stencilAttachmentFormat = stencil.aspects & VK_IMAGE_ASPECT_STENCIL_BIT ? stencil.format : VK_FORMAT_UNDEFINED,
    };
    const VkGraphicsPipelineCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .pNext = &rendering,
        .flags = VK_PIPELINE_CREATE_DESCRIPTOR_BUFFER_BIT_EXT,
        .stageCount = stageCount,
        .pStages = stages,
        .pVertexInputState = &inputState,
        .pInputAssemblyState = &assembly,
        .pTessellationState = &tessellation,
        .pViewportState = &viewport,
        .pRasterizationState = &rasterization,
        .pMultisampleState = &multisample,
        .pDepthStencilState = &depthStencil,
        .pColorBlendState = &blendInfo,
        .pDynamicState = &dynamic,
        .layout = _device->_gpu->layout,
    };
    return vkCreateGraphicsPipelines(_device->_gpu->handle, VK_NULL_HANDLE, 1, &info, nullptr, &_pipeline) == VK_SUCCESS;
}

- (void)dealloc {
    if (_pipeline) vkDestroyPipeline(_device->_gpu->handle, _pipeline, nullptr);
}

- (AdrenoRenderPipeline *)pipelineForCodedTextures:(uint64_t)codedTextures in:(Recording &)recording {
    if (codedTextures == _fragment.arguments.codedTextures) return self;
    return findVariant(_coded, codedTextures, codedTextures, uncoded, recording, [&](NSError **error) {
        AdrenoRenderPipeline *made = (id)[self->_device newRenderPipelineStateWithDescriptor:self->_descriptor options:MTLPipelineOptionNone reflection:nil error:error];
        return made && made->_fragment.arguments.codedTextures == codedTextures ? made : nil;
    });
}

- (MTLRenderPipelineReflection *)reflection { return _reflection; }
- (MTL4PipelineDescriptor *)newRenderPipelineDescriptorForSpecialization { return [_unspecialized copy]; }

// Function pointers, and what a debugger asks for.
REFUSED_OBJECT(functionHandleWithName:(NSString *)name stage:(MTLRenderStages)stage)
REFUSED_OBJECT(functionHandleWithBinaryFunction:(id)function stage:(MTLRenderStages)stage)
REFUSED_OBJECT(functionReflectionWithFunctionDescriptor:(MTLFunctionDescriptor *)descriptor stage:(MTLRenderStages)stage)
REFUSED_OBJECT(reflectionForFunctionDescriptor:(MTLFunctionDescriptor *)descriptor)
REFUSED_OBJECT(newRenderPipelineStateWithBinaryFunctions:(MTLRenderPipelineFunctionsDescriptor *)functions error:(NSError **)error)
REFUSED_OBJECT(newVertexShaderDebugInfo)
REFUSED_OBJECT(newFragmentShaderDebugInfo)

@end

// ---- compute pipelines

@implementation AdrenoComputePipeline {
    AdrenoDevice *__unsafe_unretained _device;
    LoadedStage _stage;
    MTLComputePipelineDescriptor *_descriptor;
    NSUInteger _executionWidth;
    NSUInteger _fitting;                               // the threads this code has registers for
    PipelineVariants<AdrenoComputePipeline *> _coded, _wide;
}

- (instancetype)initWithDevice:(AdrenoDevice *)device
                    descriptor:(MTLComputePipelineDescriptor *)descriptor
                        kernel:(AdrenoFunctionVariant *)kernel
                         error:(NSString **)error {
    if (!(self = [super initWithDevice:device pipelineStateDescriptor:descriptor])) return nil;
    _device = device;
    _descriptor = [descriptor copy];
    const shader::CompiledStage &compiled = kernel->_compiled;
    shader::CompileKey key = compileKey(descriptor);
    key.codedTextures = compiled.key.codedTextures;
    NSString *problem = linkProblem(descriptor.linkedFunctions) ?: stageProblem(kernel->_output, key);
    if (!problem && !_stage.load(device->_gpu, kernel->_output)) problem = noMemory;
    if (!problem) {
        const adreno::ShaderLink link = _stage.link(0);
        const VkComputePipelineCreateInfo info = {
            .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
            .flags = VK_PIPELINE_CREATE_DESCRIPTOR_BUFFER_BIT_EXT,
            .stage = stageInfo(link, VK_SHADER_STAGE_COMPUTE_BIT),
            .layout = device->_gpu->layout,
        };
        if (vkCreateComputePipelines(device->_gpu->handle, VK_NULL_HANDLE, 1, &info, nullptr, &_pipeline) != VK_SUCCESS)
            problem = noMemory;
    }
    if (problem) {
        if (error) *error = problem;
        return nil;
    }
    _kernel = _stage.interface();
    _requiredThreads = MTLSizeMake(compiled.threads[0], compiled.threads[1], compiled.threads[2]);
    _threadgroupBytes = compiled.threadgroupBytes;
    _executionWidth = compiled.threadExecutionWidth;
    _fitting = compiled.maxTotalThreads;
    return self;
}

- (void)dealloc {
    if (_pipeline) vkDestroyPipeline(_device->_gpu->handle, _pipeline, nullptr);
}

- (NSUInteger)maxTotalThreadsPerThreadgroup { return _descriptor.maxTotalThreadsPerThreadgroup ?: _fitting; }
- (NSUInteger)threadExecutionWidth { return _executionWidth; }
- (NSUInteger)staticThreadgroupMemoryLength { return _threadgroupBytes; }
- (MTLComputePipelineReflection *)reflection { return _reflection; }
- (MTLSize)requiredThreadsPerThreadgroup { return _requiredThreads; }
- (NSInteger)forwardProgressUsage { return 0; }

- (AdrenoComputePipeline *)pipelineForCodedTextures:(uint64_t)codedTextures in:(Recording &)recording {
    if (codedTextures == _kernel.arguments.codedTextures) return self;
    return findVariant(_coded, codedTextures, codedTextures, uncoded, recording, [&](NSError **error) {
        AdrenoComputePipeline *made = (id)[self->_device newComputePipelineStateWithDescriptor:self->_descriptor
                                                                                       options:MTLPipelineOptionNone
                                                                                    reflection:nil
                                                                                         error:error];
        return made && made->_kernel.arguments.codedTextures == codedTextures ? made : nil;
    });
}

// A program that does not ask for the maximum may dispatch more threads than the code has registers for. Then the same function is compiled
// for just that size, slower but whole. What does not fit on a core even so would wait at its first barrier for ever.
- (AdrenoComputePipeline *)pipelineForThreadgroup:(MTLSize)size in:(Recording &)recording {
    const NSUInteger threads = size.width * size.height * size.depth;
    if (threads && threads <= _fitting) return self;
    if (!threads || threads > shader::mostThreads) {
        recording.fail(tooWide);
        return nil;
    }
    const uint64_t packed = size.width | size.height << 16 | size.depth << 32;
    return findVariant(_wide, packed, _kernel.arguments.codedTextures, tooWide, recording, [&](NSError **error) {
        MTLComputePipelineDescriptor *exact = [self->_descriptor copy];
        exact.requiredThreadsPerThreadgroup = size;
        AdrenoComputePipeline *made = (id)[self->_device newComputePipelineStateWithDescriptor:exact
                                                                                       options:MTLPipelineOptionNone
                                                                                    reflection:nil
                                                                                         error:error];
        return made && threads <= made->_fitting ? made : nil;
    });
}

REFUSED_OBJECT(functionHandleWithName:(NSString *)name)
REFUSED_OBJECT(functionHandleWithBinaryFunction:(id)function)
REFUSED_OBJECT(functionReflectionWithFunctionDescriptor:(MTLFunctionDescriptor *)descriptor)
REFUSED_OBJECT(newComputePipelineStateWithBinaryFunctions:(NSArray<id<MTLFunction>> *)functions error:(NSError **)error)

@end
