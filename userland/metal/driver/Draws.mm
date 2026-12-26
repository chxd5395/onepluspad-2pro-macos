// SPDX-License-Identifier: BSD-2-Clause-Patent
#import "Draws.h"
#import "IndirectCommands.h"
#import "States.h"

#include <algorithm>

namespace {

constexpr uint32_t queriesPerPool = 64;

VkIndexType vulkanType(MTLIndexType type) { return type == MTLIndexTypeUInt16 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32; }

}  // namespace

const Draws::Topology Draws::topologies[] = {
    {VK_PRIMITIVE_TOPOLOGY_POINT_LIST, false},
    {VK_PRIMITIVE_TOPOLOGY_LINE_LIST, false},
    {VK_PRIMITIVE_TOPOLOGY_LINE_STRIP, true},
    {VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false},
    {VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, true},
};
static_assert(MTLPrimitiveTypePoint == 0 && MTLPrimitiveTypeTriangleStrip == 4);
const Draws::Topology Draws::patches = {VK_PRIMITIVE_TOPOLOGY_PATCH_LIST, false};

Draws::Draws(Recording &recording, RenderPass &pass, PassPart &part, Upkeep &upkeep)
    : upkeep(upkeep), _recording(recording), _pass(pass), _part(part) {
    _commands = _part.commands = pass.beginPart(recording.device->_gpu);
    upkeep.retain(_commands);
    const MTLViewport whole = {0, 0, double(pass.width()), double(pass.height()), 0, 1};
    setViewports(&whole, 1);
    setCullMode(MTLCullModeNone);
    setFrontFacing(MTLWindingClockwise);
    setFillMode(MTLTriangleFillModeFill);
    setLineWidth(1);
    setDepthClipMode(MTLDepthClipModeClip);
    setDepthBias(0, 0, 0);
    setDepthBounds(0, 1);
    setBlendColor(0, 0, 0, 0);
    setStencilReferences(0, 0);
    setDepthStencil(nil);
}

void Draws::end() {
    endQuery();
    if (vkEndCommandBuffer(_commands) != VK_SUCCESS) _recording.failWithoutMemoryFor(@"commands");
}

// ---- state

void Draws::setPipeline(AdrenoRenderPipeline *pipeline) {
    if (pipeline == _pipeline) return;
    upkeep.retain(pipeline);
    _pipeline = pipeline;
    _pipelineChanged = true;
}

void Draws::setDepthStencil(AdrenoDepthStencil *state) {
    if (state) return [state setIn:_commands];
    vkCmdSetDepthTestEnable(_commands, false);
    vkCmdSetDepthWriteEnable(_commands, false);
    vkCmdSetStencilTestEnable(_commands, false);
}

void Draws::setViewports(const MTLViewport *viewports, NSUInteger count) {
    VkViewport flipped[16];
    for (NSUInteger i = 0; i < count; i++) {
        const MTLViewport &one = viewports[i];         // Metal's clip space points up, Vulkan's down
        flipped[i] = {float(one.originX), float(one.originY + one.height), float(one.width), float(-one.height), float(one.znear), float(one.zfar)};
    }
    vkCmdSetViewportWithCount(_commands, uint32_t(count), flipped);
    if (count != _viewports) {
        _viewports = uint32_t(count);
        applyScissors();
    }
}

void Draws::setScissors(const MTLScissorRect *rects, NSUInteger count) {
    for (NSUInteger i = 0; i < count; i++) {
        const uint32_t x = uint32_t(std::min<NSUInteger>(rects[i].x, _pass.width())), y = uint32_t(std::min<NSUInteger>(rects[i].y, _pass.height()));
        const uint32_t width = uint32_t(std::min<NSUInteger>(rects[i].width, _pass.width() - x));
        const uint32_t height = uint32_t(std::min<NSUInteger>(rects[i].height, _pass.height() - y));
        _scissors[i] = {{int32_t(x), int32_t(y)}, {width, height}};
    }
    _scissorsSet = uint32_t(count);
    applyScissors();
}

// Vulkan wants one for each viewport. Metal's are the whole target until they are set.
void Draws::applyScissors() {
    _scissor = {};
    for (uint32_t i = 0; i < _viewports; i++) {
        if (i >= _scissorsSet) _scissors[i] = {{0, 0}, {_pass.width(), _pass.height()}};
        _scissor = join(_scissor, _scissors[i]);
    }
    vkCmdSetScissorWithCount(_commands, _viewports, _scissors);
}

void Draws::setCullMode(MTLCullMode mode) {
    static constexpr VkCullModeFlags modes[] = {VK_CULL_MODE_NONE, VK_CULL_MODE_FRONT_BIT, VK_CULL_MODE_BACK_BIT};
    vkCmdSetCullMode(_commands, modes[mode]);
}
void Draws::setFrontFacing(MTLWinding winding) {
    vkCmdSetFrontFace(_commands, winding == MTLWindingClockwise ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE);
}
void Draws::setFillMode(MTLTriangleFillMode mode) {
    vkCmdSetPolygonModeEXT(_commands, mode == MTLTriangleFillModeFill ? VK_POLYGON_MODE_FILL : VK_POLYGON_MODE_LINE);
}
void Draws::setDepthClipMode(MTLDepthClipMode mode) {
    vkCmdSetDepthClampEnableEXT(_commands, mode == MTLDepthClipModeClamp);
    vkCmdSetDepthClipEnableEXT(_commands, mode == MTLDepthClipModeClip);
}
void Draws::setDepthBias(float bias, float slope, float clamp) {
    vkCmdSetDepthBiasEnable(_commands, bias != 0 || slope != 0);
    vkCmdSetDepthBias(_commands, bias, clamp, slope);
}
void Draws::setDepthBounds(float min, float max) {
    vkCmdSetDepthBoundsTestEnable(_commands, min > 0 || max < 1);
    vkCmdSetDepthBounds(_commands, min, max);
}
void Draws::setBlendColor(float red, float green, float blue, float alpha) {
    const float constants[4] = {red, green, blue, alpha};
    vkCmdSetBlendConstants(_commands, constants);
}
void Draws::setStencilReferences(uint32_t front, uint32_t back) {
    vkCmdSetStencilReference(_commands, VK_STENCIL_FACE_FRONT_BIT, front);
    vkCmdSetStencilReference(_commands, VK_STENCIL_FACE_BACK_BIT, back);
}
void Draws::setLineWidth(float width) { vkCmdSetLineWidth(_commands, std::clamp(width, 1.f, _recording.device.limits->maxLineWidth)); }

void Draws::setTessellationFactors(uint64_t address, AdrenoMemory *memory, NSUInteger instanceStride) {
    _factorMemory = memory;
    _factors.address = address;
    _factors.instanceStride = uint32_t(instanceStride);
    _vertex.rewrite();
}
void Draws::setTessellationFactorScale(float scale) {
    _factors.scale = scale;
    _vertex.rewrite();
}
void Draws::setControlPointIndices(uint64_t address) {
    _factors.controlPointIndices = address;
    _vertex.rewrite();
}

void Draws::setTable(const StageArguments &table, MTLRenderStages stages) {
    if (stages & MTLRenderStageVertex) _vertex.set(table);
    if (stages & MTLRenderStageFragment) _fragment.set(table);
}

// ---- counting visible samples

void Draws::endQuery() {
    if (_counting) vkCmdEndQuery(_commands, _queries, _queriesUsed - 1);
    _counting = false;
}

void Draws::setVisibilityResult(MTLVisibilityResultMode mode, NSUInteger offset) {
    endQuery();
    if (mode == MTLVisibilityResultModeDisabled) return;
    if (!_pass.hasVisibilityBuffer()) return _recording.fail(@"setVisibilityResultMode: without a visibility result buffer");
    if (!_queries || _queriesUsed == queriesPerPool) {
        const VkQueryPoolCreateInfo info = {
            .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
            .queryType = VK_QUERY_TYPE_OCCLUSION,
            .queryCount = queriesPerPool,
        };
        if (vkCreateQueryPool(_recording.device->_gpu->handle, &info, nullptr, &_queries) != VK_SUCCESS)
            return _recording.failWithoutMemoryFor(@"queries");
        upkeep.retain(_queries);
        _queriesUsed = 0;
    }
    _part.queries.push_back({_queries, _queriesUsed, offset});
    vkCmdBeginQuery(_commands, _queries, _queriesUsed++, mode == MTLVisibilityResultModeCounting ? VK_QUERY_CONTROL_PRECISE_BIT : 0);
    _counting = true;
}

// ---- draws

void Draws::use(AdrenoMemory *__unsafe_unretained memory, Units units, bool written) {
    Access &access = _part.accesses[memory];
    access.reads |= units;
    if (written) access.writes |= units;
}

void Draws::writeArguments(BoundArguments &bound, const StageInterface &function, shader::Stage stage, const shader::TessellationFactors *factors) {
    const shader::Arguments &arguments = function.arguments;
    const Units unit = bit(stage == shader::Stage::Vertex ? UnitVertex : UnitFragment);
    bound->forEachMemory(arguments, [&](AdrenoMemory *__unsafe_unretained memory, bool written) { use(memory, unit, written); });
    bound->forEachCopy(arguments, [&](AdrenoTexture *__unsafe_unretained texture, bool written) { _part.copies.add(texture, written); });
    const auto push = [&](uint32_t offset, const auto &constants) {
        vkCmdPushConstants(_commands, _recording.device->_gpu->layout, VK_SHADER_STAGE_ALL, offset, sizeof constants, &constants);
    };
    push(shader::recordAddressOffset(stage), bound->write(upkeep, function, nullptr, factors));
    bound.written();
    if (!arguments.buffersApart) return;
    push(shader::bufferTableOffset(stage), bound->writeBuffers(upkeep, arguments));
    if (stage == shader::Stage::Vertex) push(shader::baseVertexOffset, uint64_t(0));       // and baseInstanceOffset
}

void Draws::bindVertexBuffers() {
    const VertexBuffers &wanted = _pipeline->_vertexBuffers;
    if (!wanted.used) return;
    adreno::Memory buffers[31] = {};
    VkDeviceSize strides[31] = {};
    forEachBit(wanted.used, [&](unsigned i) {
        const BoundBuffer &bound = _vertex->buffer(i);
        buffers[i] = {bound.address(), bound.bytes()};
        strides[i] = wanted.dynamicStrides >> i & 1 ? bound.stride : wanted.strides[i];
        if (bound.memory) use(bound.memory, bit(UnitVertex), false);
    });
    // The whole range at once: each call has the GPU load every buffer again.
    const uint32_t first = std::countr_zero(wanted.used), count = std::bit_width(wanted.used) - first;
    adreno::bindVertexBuffers(_commands, first, {buffers + first, count}, strides + first);
}

// Everything a draw needs besides itself; false when it cannot be drawn.
bool Draws::prepare(const Topology &topology) {
    if (!_pipeline) {
        _recording.fail(@"a draw without a render pipeline");
        return false;
    }
    if (_pipelineChanged || _fragment.changed()) {
        // The fragment function is compiled for the textures that hold codes.
        AdrenoRenderPipeline *fitting = [_pipeline pipelineForCodedTextures:_fragment->coded(_pipeline->_fragment.arguments) in:_recording];
        if (!fitting) return false;
        if (fitting->_pipeline != _bound) {
            vkCmdBindPipeline(_commands, VK_PIPELINE_BIND_POINT_GRAPHICS, fitting->_pipeline);
            _bound = fitting->_pipeline;
        }
        writeArguments(_fragment, fitting->_fragment, shader::Stage::Fragment, nullptr);
    }
    if (_pipelineChanged || _vertex.changed()) {
        if (_vertex->coded(_pipeline->_vertex.arguments)) {
            _recording.fail(@"a texture of video or an extended range in a vertex function");
            return false;
        }
        const bool tessellated = _pipeline->_tessellation.vertices != 0;
        shader::TessellationFactors factors = _factors;
        if (tessellated) {
            const MTLTessellationFactorStepFunction step = _pipeline->_factorStep;
            const bool perPatch = step == MTLTessellationFactorStepFunctionPerPatch || step == MTLTessellationFactorStepFunctionPerPatchAndPerInstance;
            const bool perInstance = step == MTLTessellationFactorStepFunctionPerInstance || step == MTLTessellationFactorStepFunctionPerPatchAndPerInstance;
            const uint32_t bytes = _pipeline->_tessellation.vertices == 3 ? sizeof(MTLTriangleTessellationFactorsHalf) : sizeof(MTLQuadTessellationFactorsHalf);
            factors.patchStride = perPatch ? bytes : 0;
            if (!perInstance) factors.instanceStride = 0;
            if (!_pipeline->_scalesFactors) factors.scale = 1;
            factors.most = _pipeline->_mostFactor;
            if (_factorMemory) use(_factorMemory, bit(UnitVertex), false);
        }
        bindVertexBuffers();
        writeArguments(_vertex, _pipeline->_vertex, shader::Stage::Vertex, tessellated ? &factors : nullptr);
    }
    _part.usedColors |= _pipeline->_usedColors;
    _pipelineChanged = false;
    if (topology.vulkan != _topology) {
        _topology = topology.vulkan;
        vkCmdSetPrimitiveTopology(_commands, topology.vulkan);
        vkCmdSetPrimitiveRestartEnable(_commands, topology.restarts);
    }
    _part.drawn = join(_part.drawn, _scissor);
    _part.draws = true;
    return true;
}

void Draws::draw(MTLPrimitiveType type, NSUInteger start, NSUInteger count, NSUInteger instances, NSUInteger baseInstance) {
    if (prepare(topologies[type])) vkCmdDraw(_commands, uint32_t(count), uint32_t(instances), uint32_t(start), uint32_t(baseInstance));
}
void Draws::drawIndexed(MTLPrimitiveType type, const adreno::Memory &indices, MTLIndexType indexType, NSUInteger count, NSUInteger instances,
                        NSInteger baseVertex, NSUInteger baseInstance) {
    if (!prepare(topologies[type])) return;
    adreno::bindIndices(_commands, indices, vulkanType(indexType));
    vkCmdDrawIndexed(_commands, uint32_t(count), uint32_t(instances), 0, int32_t(baseVertex), uint32_t(baseInstance));
}

// Metal and Vulkan lay the arguments of indirect draws out alike.
void Draws::drawIndirect(MTLPrimitiveType type, uint64_t arguments) {
    static_assert(sizeof(MTLDrawPrimitivesIndirectArguments) == sizeof(VkDrawIndirectCommand));
    if (prepare(topologies[type])) adreno::drawIndirect(_commands, arguments);
}
void Draws::drawIndexedIndirect(MTLPrimitiveType type, const adreno::Memory &indices, MTLIndexType indexType, uint64_t arguments) {
    static_assert(sizeof(MTLDrawIndexedPrimitivesIndirectArguments) == sizeof(VkDrawIndexedIndirectCommand));
    if (!prepare(topologies[type])) return;
    adreno::bindIndices(_commands, indices, vulkanType(indexType));
    adreno::drawIndexedIndirect(_commands, arguments);
}

// A patch is one vertex, whose index is the patch's; see shader::TessellationFactors.
void Draws::drawPatches(NSUInteger start, NSUInteger count, const adreno::Memory &indices, NSUInteger instances, NSUInteger baseInstance) {
    if (!prepare(patches)) return;
    if (!indices.address) return vkCmdDraw(_commands, uint32_t(count), uint32_t(instances), uint32_t(start), uint32_t(baseInstance));
    adreno::bindIndices(_commands, indices, VK_INDEX_TYPE_UINT32);
    vkCmdDrawIndexed(_commands, uint32_t(count), uint32_t(instances), uint32_t(start), 0, uint32_t(baseInstance));
}

// Everything draws of COMMANDS need besides themselves, with the encoder's pipeline or another. They bring their own topology.
bool Draws::prepareToExecute(AdrenoIndirectCommands *commands, AdrenoRenderPipeline *pipeline) {
    if (pipeline) setPipeline(pipeline);
    if (_pipeline && !_pipeline->_takesCommands) {
        _recording.fail(@"a render pipeline without supportIndirectCommandBuffers, or of patches, for an indirect command buffer");
        return false;
    }
    if (!prepare(topologies[MTLPrimitiveTypeTriangle])) return false;
    upkeep.retain(commands);
    use(commands->_memory, bit(UnitCommand) | bit(UnitVertex) | bit(UnitFragment), false);
    return true;
}
bool Draws::execute(AdrenoIndirectCommands *commands, NSRange range) {
    AdrenoRenderPipeline *own = _pipeline;
    const bool executed = [commands forEachPartOf:range draw:[&](AdrenoRenderPipeline *pipeline, NSRange part) {
        if (prepareToExecute(commands, pipeline))
            adreno::draw(_commands, commands->_buffer->_address, commands->_layout.stride, uint32_t(part.location), uint32_t(part.length));
    }];
    setPipeline(own);
    return executed;
}
bool Draws::execute(AdrenoIndirectCommands *commands, uint64_t range) {
    static_assert(sizeof(MTLIndirectCommandBufferExecutionRange) == 2 * sizeof(uint32_t));
    const shader::DrawCommands &layout = commands->_layout;
    AdrenoRenderPipeline *own = _pipeline, *used = nil;
    int parts = 0;
    const bool executable = [commands forEachPartOf:NSMakeRange(0, layout.count) draw:[&](AdrenoRenderPipeline *pipeline, NSRange part) {
        used = pipeline;
        parts++;
    }];
    // The GPU knows neither pipelines nor a way to jump further than that.
    if (!executable || parts > 1 || uint64_t(layout.count) * layout.stride > adreno::mostCommandBytes) return false;
    if (!parts || !prepareToExecute(commands, used)) return true;
    const Slice scratch = upkeep.allocate(adreno::rangeScratchBytes);
    memset(scratch.contents, 0, adreno::rangeScratchBytes);
    adreno::draw(_commands, commands->_buffer->_address, layout.stride, range, {scratch.contents, scratch.address});
    setPipeline(own);
    return true;
}

// ---- order

void Draws::barrier(MTLRenderStages after, MTLRenderStages before, bool attachments) {
    // Draws find their arguments and commands before their vertex functions run.
    Barrier barrier;
    barrier.add(unitsOf(after), unitsOf(before) | (before & MTLRenderStageVertex ? bit(UnitCommand) : 0));
    // The client reads its attachments as textures now, at any place: naming the vertex functions as readers takes the pass out of tile
    // memory, where only an attachment's own pixel could be read.
    if (attachments) barrier.add(bit(UnitAttachment), unitsOf(before) | bit(UnitVertex));
    record(_commands, barrier, VK_DEPENDENCY_BY_REGION_BIT);
}
