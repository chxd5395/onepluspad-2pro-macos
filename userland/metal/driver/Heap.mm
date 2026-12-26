// SPDX-License-Identifier: BSD-2-Clause-Patent
#import "Heap.h"
#import "Buffer.h"
#import "Texture.h"

#include <algorithm>
#include <map>
#include <os/lock.h>

namespace {

constexpr NSUInteger nowhere = NSUIntegerMax;

constexpr NSUInteger alignUp(NSUInteger value, NSUInteger alignment) { return (value + alignment - 1) / alignment * alignment; }

struct Range {
    NSUInteger offset, bytes;
};

}  // namespace

@implementation AdrenoHeap {
    AdrenoDevice *__unsafe_unretained _device;
    NSUInteger _size;
    os_unfair_lock _lock;
    std::map<const void *, Range> _live;               // the resources whose range nothing else may take
}

- (instancetype)initWithDevice:(AdrenoDevice *)device descriptor:(MTLHeapDescriptor *)descriptor {
    if (!(self = [super initWithType:descriptor.type options:descriptor.resourceOptions])) return nil;
    _device = device;
    _size = descriptor.size;
    _lock = OS_UNFAIR_LOCK_INIT;
    const MTLResourceOptions options = descriptor.resourceOptions;
    constexpr NSUInteger alignment = 4096;             // the most an image asks for
    _memory = [AdrenoMemory allocate:_size alignment:alignment options:options tracked:isTracked(options, false) device:device];
    return _memory ? self : nil;
}

- (id<MTLDevice>)device { return _device; }
- (NSUInteger)size { return _size; }
- (NSUInteger)currentAllocatedSize { return _memory->_allocation.bytes; }
- (NSUInteger)allocatedSize { return _memory->_allocation.bytes; }
- (uint64_t)gpuAddress { return _memory->_allocation.address; }
- (uint64_t)globalTraceObjectID { return _memory->_allocation.address; }
- (MTLHazardTrackingMode)hazardTrackingMode {
    return _memory->_tracked ? MTLHazardTrackingModeTracked : MTLHazardTrackingModeUntracked;
}
- (MTLPurgeableState)setPurgeableState:(MTLPurgeableState)state { return [_memory setPurgeableState:state]; }
- (NSUInteger)protectionOptions { return 0; }

- (NSUInteger)usedSize {
    os_unfair_lock_lock(&_lock);
    NSUInteger used = 0;
    for (const auto &[resource, range] : _live) used += range.bytes;
    os_unfair_lock_unlock(&_lock);
    return used;
}

// The gaps between live resources, in order.
- (void)forEachGap:(void (^)(NSUInteger from, NSUInteger to, BOOL *stop))visit {
    std::vector<Range> ranges;
    for (const auto &[resource, range] : _live) ranges.push_back(range);
    std::ranges::sort(ranges, {}, &Range::offset);
    NSUInteger from = 0;
    BOOL stop = NO;
    for (const Range &range : ranges) {
        if (range.offset > from) visit(from, range.offset, &stop);
        if (stop) return;
        from = std::max(from, range.offset + range.bytes);
    }
    if (_size > from) visit(from, _size, &stop);
}

- (NSUInteger)maxAvailableSizeWithAlignment:(NSUInteger)alignment {
    os_unfair_lock_lock(&_lock);
    __block NSUInteger most = 0;
    [self forEachGap:^(NSUInteger from, NSUInteger to, BOOL *stop) {
        from = alignUp(from, std::max<NSUInteger>(alignment, 1));
        if (to > from) most = std::max(most, to - from);
    }];
    os_unfair_lock_unlock(&_lock);
    return most;
}

// Finds room for a resource of an automatic heap, or takes the place a placement heap's client chose.
- (NSUInteger)place:(AdrenoResource *)resource size:(MTLSizeAndAlign)size at:(NSUInteger)offset {
    os_unfair_lock_lock(&_lock);
    __block NSUInteger found = offset;
    if (offset == nowhere) {
        [self forEachGap:^(NSUInteger from, NSUInteger to, BOOL *stop) {
            from = alignUp(from, size.align);
            if (from + size.size > to) return;
            found = from;
            *stop = YES;
        }];
    } else if (offset % size.align || offset + size.size > _size) {
        found = nowhere;
    }
    if (found != nowhere) _live[(__bridge const void *)resource] = {found, size.size};
    os_unfair_lock_unlock(&_lock);
    if (found == nowhere) {
        logRefusal(@"a resource that the room in its heap is too small for");
        return nowhere;
    }
    resource->_heap = self;
    resource->_heapOffset = found;
    resource->_heapBytes = size.size;
    return found;
}

- (bool)accepts:(MTLResourceOptions)options at:(NSUInteger)offset {
    const MTLResourceOptions storage = MTLResourceStorageModeMask;
    const bool accepted = (options & storage) == (self.resourceOptions & storage) &&
                          self.type == (offset == nowhere ? MTLHeapTypeAutomatic : MTLHeapTypePlacement);
    if (!accepted) logRefusal(@"a resource in a heap of another storage mode or type");
    return accepted;
}

- (id<MTLBuffer>)bufferWithLength:(NSUInteger)length options:(MTLResourceOptions)options at:(NSUInteger)offset {
    if (![self accepts:options at:offset]) return nil;
    AdrenoBuffer *buffer = [[AdrenoBuffer alloc] initInHeapOf:_device memory:_memory length:length options:options];
    const MTLSizeAndAlign size = [_device heapBufferSizeAndAlignWithLength:length options:options];
    const NSUInteger place = [self place:buffer size:size at:offset];
    if (place == nowhere) return nil;
    [buffer bindAtOffset:place];
    return buffer;
}

- (id<MTLTexture>)textureWithDescriptor:(MTLTextureDescriptor *)descriptor at:(NSUInteger)offset {
    if (![self accepts:descriptor.resourceOptions at:offset]) return nil;
    AdrenoTexture *texture = [[AdrenoTexture alloc] initInHeapOf:_device memory:_memory descriptor:descriptor];
    if (!texture) return nil;
    const NSUInteger place = [self place:texture size:texture.imageSize at:offset];
    if (place == nowhere) return nil;
    return [texture bindAtOffset:place] ? texture : nil;
}

- (id<MTLBuffer>)newBufferWithLength:(NSUInteger)length options:(MTLResourceOptions)options {
    return [self bufferWithLength:length options:options at:nowhere];
}
- (id<MTLBuffer>)newBufferWithLength:(NSUInteger)length options:(MTLResourceOptions)options offset:(NSUInteger)offset {
    return [self bufferWithLength:length options:options at:offset];
}
- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)descriptor {
    return [self textureWithDescriptor:descriptor at:nowhere];
}
- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)descriptor offset:(NSUInteger)offset {
    return [self textureWithDescriptor:descriptor at:offset];
}

- (void)vacate:(AdrenoResource *)resource {
    os_unfair_lock_lock(&_lock);
    _live.erase((__bridge const void *)resource);
    os_unfair_lock_unlock(&_lock);
}

REFUSED_OBJECT(newAccelerationStructureWithDescriptor:(MTLAccelerationStructureDescriptor *)descriptor)
REFUSED_OBJECT(newAccelerationStructureWithDescriptor:(MTLAccelerationStructureDescriptor *)descriptor offset:(NSUInteger)offset)
REFUSED_OBJECT(newAccelerationStructureWithSize:(NSUInteger)size)
REFUSED_OBJECT(newAccelerationStructureWithSize:(NSUInteger)size offset:(NSUInteger)offset)
REFUSED_OBJECT(newAccelerationStructureWithSize:(NSUInteger)size offset:(NSUInteger)offset resourceIndex:(NSUInteger)index)
REFUSED_OBJECT(newAccelerationStructureWithSize:(NSUInteger)size resourceIndex:(NSUInteger)index)

@end
