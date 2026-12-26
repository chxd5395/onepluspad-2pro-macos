// SPDX-License-Identifier: BSD-2-Clause-Patent
// Methods of AdrenoComputeEncoder4 for which this GPU has no counterpart. ComputeEncoder4.mm includes them, as a protocol's methods have to
// be in the class's own implementation.

REFUSED(buildAccelerationStructure:(id<MTLAccelerationStructure>)structure descriptor:(MTL4AccelerationStructureDescriptor *)descriptor
                     scratchBuffer:(MTL4BufferRange)scratch)
REFUSED(refitAccelerationStructure:(id<MTLAccelerationStructure>)structure descriptor:(MTL4AccelerationStructureDescriptor *)descriptor
                       destination:(id<MTLAccelerationStructure>)destination scratchBuffer:(MTL4BufferRange)scratch)
REFUSED(refitAccelerationStructure:(id<MTLAccelerationStructure>)structure descriptor:(MTL4AccelerationStructureDescriptor *)descriptor
                       destination:(id<MTLAccelerationStructure>)destination scratchBuffer:(MTL4BufferRange)scratch
                           options:(MTLAccelerationStructureRefitOptions)options)
REFUSED(copyAccelerationStructure:(id<MTLAccelerationStructure>)source toAccelerationStructure:(id<MTLAccelerationStructure>)destination)
REFUSED(writeCompactedAccelerationStructureSize:(id<MTLAccelerationStructure>)structure toBuffer:(MTL4BufferRange)buffer)
REFUSED(copyAndCompactAccelerationStructure:(id<MTLAccelerationStructure>)source
                    toAccelerationStructure:(id<MTLAccelerationStructure>)destination)
REFUSED(serializePrimitiveAccelerationStructure:(id)structure toBuffer:(MTL4BufferRange)buffer)
REFUSED(serializeInstanceAccelerationStructure:(id)structure referencedAccelerationStructures:(id)structures toBuffer:(MTL4BufferRange)buffer)
REFUSED(deserializePrimitiveAccelerationStructure:(id)structure fromBuffer:(MTL4BufferRange)buffer)
REFUSED(deserializeInstanceAccelerationStructure:(id)structure referencedAccelerationStructures:(id)structures fromBuffer:(MTL4BufferRange)buffer)
REFUSED(writeAccelerationStructureSerializationData:(id)structure toBuffer:(MTL4BufferRange)buffer)
REFUSED(writeAccelerationStructureTraversalDepth:(id)structure toBuffer:(MTL4BufferRange)buffer)
REFUSED(writeDeserializedAccelerationStructureSize:(MTL4BufferRange)serialized toBuffer:(MTL4BufferRange)buffer)
REFUSED(writeSerializedAccelerationStructureSize:(id)structure toBuffer:(MTL4BufferRange)buffer)
REFUSED(writeGenericBVHStructureSizesOfAccelerationStructure:(id)structure toBuffer:(MTL4BufferRange)buffer)
- (BOOL)writeGenericBVHStructureSizesOfAccelerationStructure:(id)structure into:(id)sizes { return NO; }
- (BOOL)writeGenericBVHStructureOfAccelerationStructure:(id)structure into:(id)buffers { return NO; }
