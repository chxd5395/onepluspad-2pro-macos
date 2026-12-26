// SPDX-License-Identifier: BSD-2-Clause-Patent
// The draws of one encoder, of either Metal: the state they are drawn with, and what they read and write for the pass they are part of.
#pragma once
#import "Arguments.h"
#import "RenderPass.h"

NS_ASSUME_NONNULL_BEGIN

@class AdrenoDepthStencil, AdrenoIndirectCommands;

class Draws {
public:
    // UPKEEP is the recording's own, or the part's.
    Draws(Recording &recording, RenderPass &pass, PassPart &part, Upkeep &upkeep);
    Draws(const Draws &) = delete;
    void end();

    // ---- state
    void setPipeline(AdrenoRenderPipeline *_Nullable pipeline);
    void setDepthStencil(AdrenoDepthStencil *_Nullable state);
    void setViewports(const MTLViewport *viewports, NSUInteger count);
    void setScissors(const MTLScissorRect *rects, NSUInteger count);
    void setCullMode(MTLCullMode mode);
    void setFrontFacing(MTLWinding winding);
    void setFillMode(MTLTriangleFillMode mode);
    void setDepthClipMode(MTLDepthClipMode mode);
    void setDepthBias(float bias, float slope, float clamp);
    void setDepthBounds(float min, float max);
    void setBlendColor(float red, float green, float blue, float alpha);
    void setStencilReferences(uint32_t front, uint32_t back);
    void setLineWidth(float width);
    void setTessellationFactors(uint64_t address, AdrenoMemory *_Nullable memory, NSUInteger instanceStride);
    void setTessellationFactorScale(float scale);
    void setControlPointIndices(uint64_t address);
    void setVisibilityResult(MTLVisibilityResultMode mode, NSUInteger offset);

    // The tables that Metal 3 sets one by one, until others are set.
    StageArguments vertex, fragment;
    void setTable(const StageArguments &table, MTLRenderStages stages);

    // ---- draws
    void draw(MTLPrimitiveType type, NSUInteger start, NSUInteger count, NSUInteger instances, NSUInteger baseInstance);
    void drawIndexed(MTLPrimitiveType type, const adreno::Memory &indices, MTLIndexType indexType, NSUInteger count, NSUInteger instances,
                     NSInteger baseVertex, NSUInteger baseInstance);
    void drawIndirect(MTLPrimitiveType type, uint64_t arguments);
    void drawIndexedIndirect(MTLPrimitiveType type, const adreno::Memory &indices, MTLIndexType indexType, uint64_t arguments);
    void drawPatches(NSUInteger start, NSUInteger count, const adreno::Memory &indices, NSUInteger instances, NSUInteger baseInstance);
    // False for commands that cannot be executed. The second takes their range from memory.
    bool execute(AdrenoIndirectCommands *commands, NSRange range);
    bool execute(AdrenoIndirectCommands *commands, uint64_t range);

    // ---- what draws reach without being given it, and in which order
    void use(AdrenoMemory *__unsafe_unretained memory, Units units, bool written);
    void barrier(MTLRenderStages after, MTLRenderStages before, bool attachments);

    Upkeep &upkeep;

private:
    struct Topology {
        VkPrimitiveTopology vulkan;
        bool restarts;                                 // at an index of all ones
    };
    static const Topology topologies[], patches;

    void applyScissors();
    void endQuery();
    void bindVertexBuffers();
    void writeArguments(BoundArguments &bound, const StageInterface &function, shader::Stage stage, const shader::TessellationFactors *_Nullable factors);
    bool prepare(const Topology &topology);
    bool prepareToExecute(AdrenoIndirectCommands *commands, AdrenoRenderPipeline *_Nullable pipeline);

    Recording &_recording;
    RenderPass &_pass;
    PassPart &_part;
    VkCommandBuffer _commands;

    AdrenoRenderPipeline *__unsafe_unretained _Nullable _pipeline = nil;
    bool _pipelineChanged = false;
    VkPipeline _bound = VK_NULL_HANDLE;
    VkPrimitiveTopology _topology = VK_PRIMITIVE_TOPOLOGY_MAX_ENUM;
    BoundArguments _vertex{vertex}, _fragment{fragment};
    uint32_t _viewports = 0, _scissorsSet = 0;
    VkRect2D _scissors[16] = {}, _scissor = {};        // and all of them together
    shader::TessellationFactors _factors = {.scale = 1};
    AdrenoMemory *__unsafe_unretained _Nullable _factorMemory = nil;

    VkQueryPool _queries = VK_NULL_HANDLE;
    uint32_t _queriesUsed = 0;
    bool _counting = false;
};

NS_ASSUME_NONNULL_END
