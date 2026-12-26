// SPDX-License-Identifier: BSD-2-Clause-Patent
// The dispatches of one encoder, of either Metal: the state they run with, and their order.
#pragma once
#import "Arguments.h"

NS_ASSUME_NONNULL_BEGIN

@class AdrenoIndirectCommands;

class Dispatches {
public:
    // COPIES are the encoder's, which writes them back when it ends. A serial encoder's dispatches wait for each other where they have to.
    Dispatches(Recording &recording, Copies &copies, bool serial);
    Dispatches(const Dispatches &) = delete;

    void setPipeline(AdrenoComputePipeline *_Nullable pipeline);
    void setBuffer(AdrenoBuffer *_Nullable buffer, NSUInteger offset, NSUInteger index);
    void setThreadgroupMemory(NSUInteger bytes, NSUInteger index);
    void setStageInRegion(const MTLRegion &region);
    StageArguments arguments;                          // that Metal 3 sets one by one, until a table is set
    void setTable(const StageArguments &table) { _arguments.set(table); }

    void dispatchThreadgroups(MTLSize threadgroups, MTLSize threads);
    void dispatchThreads(MTLSize grid, MTLSize threads);
    void dispatchIndirect(uint64_t threadgroups, AdrenoMemory *_Nullable memory, MTLSize threads);
    bool execute(AdrenoIndirectCommands *commands, NSRange range);      // false when they cannot be

    void use(AdrenoMemory *memory, bool written);      // that dispatches reach without being given it
    void refresh(AdrenoTexture *texture, bool written);                 // such a copy
    void wait(Units units, Units work = bit(UnitCommand) | bit(UnitCompute));       // WORK from here on for what UNITS did before

private:
    void dispatch(const adreno::Dispatch &asked, AdrenoMemory *_Nullable indirect);

    Recording &_recording;
    Copies &_copies;
    const bool _serial;
    AdrenoComputePipeline *__unsafe_unretained _Nullable _pipeline = nil;
    AdrenoComputePipeline *__unsafe_unretained _Nullable _coded = nil;  // the pipeline for the coded textures of the last dispatch
    AdrenoComputePipeline *__unsafe_unretained _Nullable _bound = nil;  // and for the size of its threadgroups
    uint32_t _conversions = 0;                         // of the recording, when it was bound
    BoundArguments _arguments{arguments};
    uint32_t _threadgroupBytes[31] = {};
    shader::Grid _grid = {};                           // that the last record holds
    Accesses _indirect;                                // what the client says its dispatches use
};

NS_ASSUME_NONNULL_END
