// SPDX-License-Identifier: BSD-2-Clause-Patent
// Methods of AdrenoRenderEncoder for which this GPU has no counterpart. RenderEncoder.mm includes them, as a protocol's methods have to be
// in the class's own implementation.

// Patches whose arguments the GPU writes; see supportsIndirectTessellation.
REFUSED(drawPatches:(NSUInteger)controlPoints patchIndexBuffer:(id<MTLBuffer>)patches patchIndexBufferOffset:(NSUInteger)patchOffset
     indirectBuffer:(id<MTLBuffer>)indirect indirectBufferOffset:(NSUInteger)indirectOffset)
REFUSED(drawIndexedPatches:(NSUInteger)controlPoints patchIndexBuffer:(id<MTLBuffer>)patches patchIndexBufferOffset:(NSUInteger)patchOffset
   controlPointIndexBuffer:(id<MTLBuffer>)indices controlPointIndexBufferOffset:(NSUInteger)indexOffset
            indirectBuffer:(id<MTLBuffer>)indirect indirectBufferOffset:(NSUInteger)indirectOffset)

REFUSED(sampleCountersInBuffer:(id<MTLCounterSampleBuffer>)buffer atSampleIndex:(NSUInteger)index withBarrier:(BOOL)barrier)

// Tile, object and mesh functions.
REFUSED(dispatchThreadsPerTile:(MTLSize)threads inRegion:(MTLRegion)region)
REFUSED(drawMeshThreadgroupsWithIndirectBuffer:(id<MTLBuffer>)buffer indirectBufferOffset:(NSUInteger)offset
                   threadsPerObjectThreadgroup:(MTLSize)object threadsPerMeshThreadgroup:(MTLSize)mesh)

#define STAGE(NAME)                                                                                                                   \
    REFUSED(set##NAME##Buffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)index)                              \
    REFUSED(set##NAME##BufferOffset:(NSUInteger)offset atIndex:(NSUInteger)index)                                                     \
    REFUSED(set##NAME##Buffers:(const id<MTLBuffer> __unsafe_unretained [])buffers offsets:(const NSUInteger[])offsets                \
                     withRange:(NSRange)range)                                                                                        \
    REFUSED(set##NAME##Bytes:(const void *)bytes length:(NSUInteger)length atIndex:(NSUInteger)index)                                 \
    REFUSED(set##NAME##Texture:(id<MTLTexture>)texture atIndex:(NSUInteger)index)                                                     \
    REFUSED(set##NAME##Textures:(const id<MTLTexture> __unsafe_unretained [])textures withRange:(NSRange)range)                       \
    REFUSED(set##NAME##SamplerState:(id<MTLSamplerState>)sampler atIndex:(NSUInteger)index)                                           \
    REFUSED(set##NAME##SamplerStates:(const id<MTLSamplerState> __unsafe_unretained [])samplers withRange:(NSRange)range)             \
    REFUSED(set##NAME##SamplerState:(id<MTLSamplerState>)sampler lodMinClamp:(float)min lodMaxClamp:(float)max atIndex:(NSUInteger)index) \
    REFUSED(set##NAME##SamplerStates:(const id<MTLSamplerState> __unsafe_unretained [])samplers lodMinClamps:(const float[])min       \
                        lodMaxClamps:(const float[])max withRange:(NSRange)range)
STAGE(Tile)
STAGE(Object)
STAGE(Mesh)
#undef STAGE

// Tables of functions and ray tracing.
#define STAGE(NAME)                                                                                                                   \
    REFUSED(set##NAME##VisibleFunctionTable:(id<MTLVisibleFunctionTable>)table atBufferIndex:(NSUInteger)index)                       \
    REFUSED(set##NAME##VisibleFunctionTables:(const id<MTLVisibleFunctionTable> __unsafe_unretained [])tables withBufferRange:(NSRange)range) \
    REFUSED(set##NAME##IntersectionFunctionTable:(id<MTLIntersectionFunctionTable>)table atBufferIndex:(NSUInteger)index)             \
    REFUSED(set##NAME##IntersectionFunctionTables:(const id<MTLIntersectionFunctionTable> __unsafe_unretained [])tables               \
                                  withBufferRange:(NSRange)range)                                                                     \
    REFUSED(set##NAME##AccelerationStructure:(id<MTLAccelerationStructure>)structure atBufferIndex:(NSUInteger)index)
STAGE(Vertex)
STAGE(Fragment)
STAGE(Tile)
STAGE(Object)
STAGE(Mesh)
#undef STAGE
