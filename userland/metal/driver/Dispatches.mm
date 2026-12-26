// SPDX-License-Identifier: BSD-2-Clause-Patent
#import "Dispatches.h"
#import "IndirectCommands.h"

#include <algorithm>

Dispatches::Dispatches(Recording &recording, Copies &copies, bool serial) : _recording(recording), _copies(copies), _serial(serial) {}

void Dispatches::setPipeline(AdrenoComputePipeline *pipeline) {
    if (pipeline == _pipeline) return;
    _recording.upkeep.retain(pipeline);
    _pipeline = pipeline;
    _arguments.rewrite();
}
void Dispatches::setBuffer(AdrenoBuffer *buffer, NSUInteger offset, NSUInteger index) {
    _recording.upkeep.retain(buffer);
    arguments.setBuffer(buffer, offset, index);
}
void Dispatches::setThreadgroupMemory(NSUInteger bytes, NSUInteger index) {
    _threadgroupBytes[index] = uint32_t(bytes);
    _arguments.rewrite();
}
void Dispatches::setStageInRegion(const MTLRegion &region) {
    const uint32_t origin[] = {uint32_t(region.origin.x), uint32_t(region.origin.y), uint32_t(region.origin.z)};
    const uint32_t size[] = {uint32_t(region.size.width), uint32_t(region.size.height), uint32_t(region.size.depth)};
    std::ranges::copy(origin, _grid.origin);
    std::ranges::copy(size, _grid.size);
    _arguments.rewrite();
}

// Brings a copy up to date, once: nothing but a dispatch of this encoder that has the rows as a buffer could change them after that.
void Dispatches::refresh(AdrenoTexture *texture, bool written) {
    if (!_copies.add(texture, written)) return;
    [texture refreshIn:_recording];
    _recording.hazards.beginScope();
}

void Dispatches::dispatch(const adreno::Dispatch &asked, AdrenoMemory *indirect) {
    if (!_pipeline) return _recording.fail(@"a dispatch without a compute pipeline");
    Hazards &hazards = _recording.hazards;
    if (_arguments.changed()) _coded = [_pipeline pipelineForCodedTextures:_arguments->coded(_pipeline->_kernel.arguments) in:_recording];
    const uint32_t *size = asked.threadsPerThreadgroup;
    AdrenoComputePipeline *fitting = [_coded pipelineForThreadgroup:MTLSizeMake(size[0], size[1], size[2]) in:_recording];
    if (!fitting) return;
    const shader::Arguments &used = fitting->_kernel.arguments;
    VkCommandBuffer commands = _recording.commands();

    _arguments->forEachCopy(used, [&](AdrenoTexture *__unsafe_unretained texture, bool written) { refresh(texture, written); });
    if (fitting != _bound || _conversions != _recording.conversions) {
        vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, fitting->_pipeline);
        _arguments.rewrite();
    }
    _bound = fitting;
    _conversions = _recording.conversions;
    if (_serial) hazards.beginScope();
    _arguments->forEachMemory(used, [&](AdrenoMemory *__unsafe_unretained memory, bool written) {
        hazards.access(memory, bit(UnitCompute), written ? bit(UnitCompute) : 0);
    });
    hazards.access(_indirect);
    if (indirect) hazards.access(indirect, bit(UnitCommand), 0);
    _recording.recordBarrier();

    if (used.readsGrid && memcmp(asked.threadsPerGrid, _grid.threads, sizeof _grid.threads)) {
        memcpy(_grid.threads, asked.threadsPerGrid, sizeof _grid.threads);
        _arguments.rewrite();
    }
    const uint32_t declared = (_bound->_threadgroupBytes + 15) & ~15u;
    if (_arguments.changed()) {
        const KernelArguments kernel = {_grid, _threadgroupBytes, declared};
        const uint64_t record = _arguments->write(_recording.upkeep, _bound->_kernel, &kernel, nullptr);
        vkCmdPushConstants(commands, _recording.device->_gpu->layout, VK_SHADER_STAGE_ALL, shader::recordAddressOffset(shader::Stage::Compute),
                           sizeof record, &record);
        _arguments.written();
    }
    adreno::Dispatch dispatch = asked;
    dispatch.threadgroupBytes = declared;
    forEachBit(used.threadgroupBuffers, [&](unsigned i) { dispatch.threadgroupBytes += (_threadgroupBytes[i] + 15) & ~15u; });
    adreno::dispatch(commands, dispatch);
}

void Dispatches::dispatchThreadgroups(MTLSize threadgroups, MTLSize threads) {
    dispatch({
        .threadsPerThreadgroup = {uint32_t(threads.width), uint32_t(threads.height), uint32_t(threads.depth)},
        .threadgroups = {uint32_t(threadgroups.width), uint32_t(threadgroups.height), uint32_t(threadgroups.depth)},
    }, nil);
}
void Dispatches::dispatchThreads(MTLSize grid, MTLSize threads) {
    if (grid.width % threads.width == 0 && grid.height % threads.height == 0 && grid.depth % threads.depth == 0)
        return dispatchThreadgroups({grid.width / threads.width, grid.height / threads.height, grid.depth / threads.depth}, threads);
    dispatch({
        .threadsPerThreadgroup = {uint32_t(threads.width), uint32_t(threads.height), uint32_t(threads.depth)},
        .threadsPerGrid = {uint32_t(grid.width), uint32_t(grid.height), uint32_t(grid.depth)},
    }, nil);
}
void Dispatches::dispatchIndirect(uint64_t threadgroups, AdrenoMemory *memory, MTLSize threads) {
    dispatch({
        .threadsPerThreadgroup = {uint32_t(threads.width), uint32_t(threads.height), uint32_t(threads.depth)},
        .indirect = threadgroups,
    }, memory);
}

bool Dispatches::execute(AdrenoIndirectCommands *commands, NSRange range) {
    _recording.upkeep.retain(commands);
    // The commands set these for themselves only.
    Dispatches own(_recording, _copies, _serial);
    own.arguments = *_arguments;
    own._pipeline = _pipeline;
    own._grid = _grid;
    std::ranges::copy(_threadgroupBytes, own._threadgroupBytes);
    for (const auto &[memory, access] : _indirect.entries()) own._indirect[memory] = access;
    const bool executed = [commands executeRange:range with:own];
    _bound = nil;                                      // and the push constants are the commands' too
    return executed;
}

// ---- order

void Dispatches::use(AdrenoMemory *memory, bool written) {
    Access &access = _indirect[memory];
    access.reads = bit(UnitCompute);
    if (written) access.writes = bit(UnitCompute);
}
void Dispatches::wait(Units units, Units work) {
    _recording.hazards.beginScope();
    _recording.hazards.wait(units, work);
}
