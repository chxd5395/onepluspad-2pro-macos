// SPDX-License-Identifier: BSD-2-Clause-Patent
#import "Device.h"
#import "ArgumentBuffer.h"
#import "Buffer.h"
#import "Events.h"
#import "GLDrawable.h"
#import "Heap.h"
#import "IndirectCommands.h"
#import "Queue.h"
#import "ResidencySet.h"
#import "States.h"
#import "Submissions.h"
#import "Texture.h"
#import "metal4/ArgumentTable.h"
#import "metal4/CommandBuffer4.h"
#import "metal4/Compiler4.h"
#import "metal4/CounterHeap.h"
#import "metal4/Queue4.h"

#include <algorithm>
#include <chrono>
#include <mach/mach_time.h>
#include <mutex>
#include <os/log.h>
#include <pthread.h>

namespace {

using Clock = std::chrono::steady_clock;
// A screen of RGBA16F is 65 MB, and a pass that renders outside tile memory has the kernel find and clear that.
constexpr size_t memorylessKept = 4;
constexpr std::chrono::seconds memorylessIdle(2);

constexpr uint64_t isSpecial = uint64_t(1) << 32;      // in a MTLResourceID, of which shaders read the lower half

}  // namespace

// Each reason once, and no more than a log has room for. Standard error reaches the log of a browser whose sandbox has no system log.
void logRefusal(NSString *what) {
    static NSMutableSet<NSString *> *told = [NSMutableSet set];
    @synchronized(told) {
        if (told.count == 500 || [told containsObject:what]) return;
        [told addObject:what];
    }
    os_log_error(OS_LOG_DEFAULT, "Adreno Metal: refused: %{public}@", what);
    fprintf(stderr, "Adreno Metal: refused: %s\n", what.UTF8String);
}

NSError *driverError(NSString *text) {
    return [NSError errorWithDomain:@"AdrenoMetal" code:1 userInfo:@{NSLocalizedDescriptionKey: text}];
}

void startThread(const char *name, std::function<void()> run) {
    struct Start {
        const char *name;
        std::function<void()> run;
    };
    pthread_attr_t attributes;
    pthread_attr_init(&attributes);
    pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
    pthread_attr_set_qos_class_np(&attributes, QOS_CLASS_USER_INTERACTIVE, 0);
    pthread_t thread;
    pthread_create(&thread, &attributes, [](void *argument) -> void * {
        const std::unique_ptr<Start> start(static_cast<Start *>(argument));
        pthread_setname_np(start->name);
        start->run();
        return nullptr;
    }, new Start{name, std::move(run)});
    pthread_attr_destroy(&attributes);
}

@implementation AdrenoDevice {
    MTLCompiler *_compiler, *_openGLCompiler;
    std::once_flag _openGL;
    io_service_t _accelerator;
    id _acceleratorService;
    __weak id _wrapper;
    NSMapTable<NSNumber *, AdrenoMemory *> *_surfaces;
    NSMapTable<NSNumber *, AdrenoTexture *> *_specialTextures;          // by slot
    std::vector<std::weak_ptr<Submissions>> _queues;
    std::mutex _queuesLock;
    adreno::Queue *_queue;                             // for work of the driver's own
    std::mutex _queueLock;

    struct Idle {
        AdrenoMemory *memory;
        Clock::time_point since;
    };
    std::vector<Idle> _memoryless;                     // that no texture has, oldest first
    std::mutex _memorylessLock;
    bool _trimming;
}

@synthesize registryID = _registryID, noMemory = _noMemory;

- (instancetype)initWithAccelerator:(io_service_t)accelerator {
    if (!(self = [super init]) || !(_gpu = adreno::open(accelerator)) || !(_queue = adreno::makeQueue(_gpu))) return nil;
    if (!(_compiler = [self newCompilerWithFlags:shader::serviceFlags])) return nil;
    _surfaces = [NSMapTable strongToWeakObjectsMapTable];
    _specialTextures = [NSMapTable strongToWeakObjectsMapTable];
    _noMemory = [AdrenoMemory noneYetOn:self];
    IOObjectRetain(accelerator);
    _accelerator = accelerator;
    IORegistryEntryGetRegistryEntryID(accelerator, &_registryID);
    return self;
}

- (MTLCompiler *)compiler { return _compiler; }

// ---- what the system registers and wraps a device by

- (io_service_t)acceleratorPort { return _accelerator; }      // the compositor draws in software for a device without one
- (void)_setAcceleratorService:(id)service { _acceleratorService = service; }
- (id)_deviceWrapper { return _wrapper ?: self; }
- (void)_setDeviceWrapper:(id)wrapper { _wrapper = wrapper; }

// ---- work of its own

- (bool)run:(const std::function<void(VkCommandBuffer)> &)record on:(AdrenoMemory *)memory {
    VkCommandBuffer commands = adreno::begin(_gpu, VK_COMMAND_BUFFER_LEVEL_PRIMARY, nullptr);
    if (!commands) return false;
    record(commands);
    const bool recorded = vkEndCommandBuffer(commands) == VK_SUCCESS;
    const adreno::SurfaceUse surface = {memory->_allocation.memory, true};
    std::lock_guard lock(_queueLock);
    const uint64_t value = recorded ? adreno::submit(_gpu, _queue, {&commands, 1}, {&surface, memory->_surface ? 1u : 0u}, {}, {}) : 0;
    const bool done = value && adreno::wait(_gpu, _queue, value, UINT64_MAX) && adreno::newestFault(_queue) != value;
    adreno::recycle(_gpu, commands);
    return done;
}

- (AdrenoMemory *)memoryOfSurface:(IOSurfaceRef)surface {
    NSNumber *name = @(IOSurfaceGetID(surface));
    @synchronized(_surfaces) {
        AdrenoMemory *known = [_surfaces objectForKey:name];
        if (!known && (known = [AdrenoMemory importSurface:surface device:self])) [_surfaces setObject:known forKey:name];
        return known;
    }
}

- (MTLResourceID)resourceIDOfSpecial:(AdrenoTexture *)texture {
    @synchronized(_specialTextures) { [_specialTextures setObject:texture forKey:@(texture->_slot)]; }
    return {texture->_slot | isSpecial};
}
- (AdrenoTexture *)specialTextureAt:(MTLResourceID)resource {
    if (!(resource._impl & isSpecial)) return nil;
    @synchronized(_specialTextures) { return [_specialTextures objectForKey:@(uint32_t(resource._impl))]; }
}

- (AdrenoMemory *)takeMemoryless:(MTLSizeAndAlign)size {
    {
        std::lock_guard lock(_memorylessLock);
        auto best = _memoryless.end();
        for (auto one = _memoryless.begin(); one != _memoryless.end(); ++one) {
            const uint64_t bytes = one->memory->_allocation.bytes;
            if (bytes >= size.size && bytes <= 2 * size.size && (best == _memoryless.end() || bytes < best->memory->_allocation.bytes)) best = one;
        }
        if (best != _memoryless.end()) {
            AdrenoMemory *memory = best->memory;
            _memoryless.erase(best);
            return memory;
        }
    }
    return [AdrenoMemory allocate:size.size alignment:size.align options:MTLResourceStorageModeMemoryless tracked:true device:self];
}

- (void)giveMemoryless:(AdrenoMemory *)memory {
    std::lock_guard lock(_memorylessLock);
    _memoryless.push_back({memory, Clock::now()});
    if (_memoryless.size() > memorylessKept) _memoryless.erase(_memoryless.begin());
    if (!_trimming) [self trimMemoryless];
}

// Lets go of what has been idle for long, and looks again as long as there is any. The caller has the lock.
- (void)trimMemoryless {
    _trimming = true;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, std::chrono::nanoseconds(memorylessIdle).count()),
                   dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
        std::lock_guard lock(self->_memorylessLock);
        std::erase_if(self->_memoryless, [now = Clock::now()](const Idle &one) { return now - one.since >= memorylessIdle; });
        self->_trimming = false;
        if (!self->_memoryless.empty()) [self trimMemoryless];
    });
}

- (void)add:(const std::shared_ptr<Submissions> &)queue {
    std::lock_guard lock(_queuesLock);
    std::erase_if(_queues, [](const auto &one) { return one.expired(); });
    _queues.push_back(queue);
}
- (std::vector<std::shared_ptr<Submissions>>)queues {
    std::lock_guard lock(_queuesLock);
    std::vector<std::shared_ptr<Submissions>> live;
    for (const auto &one : _queues)
        if (auto queue = one.lock()) live.push_back(std::move(queue));
    return live;
}
- (bool)isUsing:(AdrenoMemory *)memory {
    return std::ranges::any_of(self.queues, [&](const auto &queue) { return queue->newestUsing(memory) != 0; });
}
- (void)waitForUseOf:(AdrenoMemory *)memory {
    for (const auto &queue : self.queues)
        if (const uint64_t value = queue->newestUsing(memory)) queue->wait(value);
}

// ---- buffers

- (id<MTLBuffer>)newBufferWithLength:(NSUInteger)length options:(MTLResourceOptions)options {
    return [[AdrenoBuffer alloc] initWithDevice:self length:length options:options];
}
- (id<MTLBuffer>)newBufferWithBytes:(const void *)bytes length:(NSUInteger)length options:(MTLResourceOptions)options {
    AdrenoBuffer *buffer = [[AdrenoBuffer alloc] initWithDevice:self length:length options:options];
    if (!buffer.contents) return nil;
    memcpy(buffer.contents, bytes, length);
    return buffer;
}
- (id<MTLBuffer>)newBufferWithBytesNoCopy:(void *)bytes
                                   length:(NSUInteger)length
                                  options:(MTLResourceOptions)options
                              deallocator:(void (^)(void *, NSUInteger))deallocator {
    return [[AdrenoBuffer alloc] initWithDevice:self bytes:bytes length:length options:options deallocator:deallocator];
}
- (id<MTLBuffer>)newBufferWithIOSurface:(IOSurfaceRef)surface {
    AdrenoMemory *memory = [self memoryOfSurface:surface];
    return memory ? [[AdrenoBuffer alloc] initWithSurface:memory] : nil;
}

// ---- textures

- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)descriptor {
    if (descriptor.textureType != MTLTextureTypeTextureBuffer) return [[AdrenoTexture alloc] initWithDevice:self descriptor:descriptor];
    const NSUInteger bytes = descriptor.width * format::info(descriptor.pixelFormat).blockBytes;
    return [[self newBufferWithLength:bytes options:descriptor.resourceOptions] newTextureWithDescriptor:descriptor offset:0 bytesPerRow:bytes];
}
- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)descriptor iosurface:(IOSurfaceRef)surface plane:(NSUInteger)plane {
    AdrenoMemory *memory = [self memoryOfSurface:surface];
    return memory ? [[AdrenoTexture alloc] initWithSurface:memory plane:plane descriptor:descriptor] : nil;
}
- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)descriptor
                                 iosurface:(IOSurfaceRef)surface
                                     plane:(NSUInteger)plane
                                     slice:(NSUInteger)slice {
    if (slice) logRefusal(@"a slice of an IOSurface");
    return slice ? nil : [self newTextureWithDescriptor:descriptor iosurface:surface plane:plane];
}
// The surface behind a texture that another process can open; Metal mutates the dictionary to add what the texture is.
- (NSMutableDictionary *)copyIOSurfaceSharedTextureProperties:(MTLTextureDescriptor *)descriptor {
    const format::Info &info = format::info(descriptor.pixelFormat);
    if (descriptor.textureType != MTLTextureType2D || descriptor.mipmapLevelCount != 1 || info.blockWidth != 1 || !info.blockBytes) return nil;
    const NSUInteger alignment = _gpu->limits.linearTextureAlignment;
    const NSUInteger bytesPerRow = (descriptor.width * info.blockBytes + alignment - 1) / alignment * alignment;
    return [@{
        (__bridge NSString *)kIOSurfaceWidth: @(descriptor.width),
        (__bridge NSString *)kIOSurfaceHeight: @(descriptor.height),
        (__bridge NSString *)kIOSurfaceBytesPerElement: @(info.blockBytes),
        (__bridge NSString *)kIOSurfaceBytesPerRow: @(bytesPerRow),
        (__bridge NSString *)kIOSurfaceAllocSize: @(bytesPerRow * descriptor.height),
    } mutableCopy];
}

- (MTLSize)sparseTileSizeWithTextureType:(MTLTextureType)type pixelFormat:(MTLPixelFormat)format sampleCount:(NSUInteger)samples { return {}; }
- (MTLSize)sparseTileSizeWithTextureType:(MTLTextureType)type
                             pixelFormat:(MTLPixelFormat)format
                             sampleCount:(NSUInteger)samples
                          sparsePageSize:(MTLSparsePageSize)page {
    return {};
}

// ---- heaps

- (id<MTLHeap>)newHeapWithDescriptor:(MTLHeapDescriptor *)descriptor { return [[AdrenoHeap alloc] initWithDevice:self descriptor:descriptor]; }
- (MTLSizeAndAlign)heapBufferSizeAndAlignWithLength:(NSUInteger)length options:(MTLResourceOptions)options {
    return {(length + bufferAlignment - 1) / bufferAlignment * bufferAlignment, bufferAlignment};
}
- (MTLSizeAndAlign)heapTextureSizeAndAlignWithDescriptor:(MTLTextureDescriptor *)descriptor {
    return [AdrenoTexture imageSizeOf:descriptor device:self];
}
- (NSUInteger)currentAllocatedSize { return _allocatedBytes; }

// ---- state, order and commands

- (id<MTLSamplerState>)newSamplerStateWithDescriptor:(MTLSamplerDescriptor *)descriptor {
    return [[AdrenoSampler alloc] initWithDevice:self descriptor:descriptor];
}
- (id<MTLDepthStencilState>)newDepthStencilStateWithDescriptor:(MTLDepthStencilDescriptor *)descriptor {
    return [[AdrenoDepthStencil alloc] initWithDevice:self descriptor:descriptor];
}

- (id<MTLCommandQueue>)newCommandQueueWithDescriptor:(MTLCommandQueueDescriptor *)descriptor {
    return [[AdrenoQueue alloc] initWithDevice:self descriptor:descriptor];
}
- (id<MTLFence>)newFence { return [[AdrenoFence alloc] initWithDevice:self]; }

- (id<MTLEvent>)newEvent { return [[AdrenoEvent alloc] initWithDevice:self]; }
- (id<MTLSharedEvent>)newSharedEvent { return [[AdrenoEvent alloc] initWithDevice:self]; }
- (id<MTLSharedEvent>)newSharedEventWithOptions:(NSInteger)options { return self.newSharedEvent; }
- (id<MTLSharedEvent>)newSharedEventWithHandle:(MTLSharedEventHandle *)handle {
    return [[AdrenoEvent alloc] initWithDevice:self port:handle.eventPort label:handle.label];
}
- (id<MTLSharedEvent>)newSharedEventWithMachPort:(mach_port_t)port { return [[AdrenoEvent alloc] initWithDevice:self port:port label:nil]; }

- (void)sampleTimestamps:(MTLTimestamp *)cpu gpuTimestamp:(MTLTimestamp *)gpu {
    static mach_timebase_info_data_t base;
    if (!base.denom) mach_timebase_info(&base);
    const uint64_t now = mach_absolute_time();
    *cpu = now * base.numer / base.denom;              // in nanoseconds
    *gpu = adreno::gpuTime(_gpu, now);
}

- (id<MTLIndirectCommandBuffer>)newIndirectCommandBufferWithDescriptor:(MTLIndirectCommandBufferDescriptor *)descriptor
                                                       maxCommandCount:(NSUInteger)count
                                                               options:(MTLResourceOptions)options {
    return [[AdrenoIndirectCommands alloc] initWithDevice:self descriptor:descriptor count:count options:options];
}
- (id<MTLIndirectCommandBuffer>)newIndirectCommandBufferWithDescriptor:(MTLIndirectCommandBufferDescriptor *)descriptor
                                                              maxCount:(NSUInteger)count
                                                               options:(MTLResourceOptions)options {
    return [self newIndirectCommandBufferWithDescriptor:descriptor maxCommandCount:count options:options];
}
- (AdrenoResidencySet *)allocResidencySet { return [AdrenoResidencySet alloc]; }

// ---- argument buffers

- (_MTLIndirectArgumentBufferLayout *)newIndirectArgumentBufferLayoutWithStructType:(MTLStructType *)type {
    return [[AdrenoArgumentLayout alloc] initWithDevice:self structType:type alignment:1];
}
- (id<MTLArgumentEncoder>)newIndirectArgumentEncoderWithLayout:(_MTLIndirectArgumentBufferLayout *)layout {
    return [[AdrenoArgumentEncoder alloc] initWithDevice:self layout:(AdrenoArgumentLayout *)layout];
}

// ---- Metal 4

- (id<MTL4CommandQueue>)newMTL4CommandQueue { return [self newMTL4CommandQueueWithDescriptor:[MTL4CommandQueueDescriptor new] error:nil]; }
- (id<MTL4CommandQueue>)newMTL4CommandQueueWithDescriptor:(MTL4CommandQueueDescriptor *)descriptor error:(NSError **)error {
    AdrenoQueue4 *queue = [[AdrenoQueue4 alloc] initWithDevice:self descriptor:descriptor];
    if (!queue && error) *error = driverError(@"the kernel has no queue left");
    return queue;
}
- (id<MTL4CommandAllocator>)newCommandAllocator {
    return [self newCommandAllocatorWithDescriptor:[MTL4CommandAllocatorDescriptor new] error:nil];
}
- (id<MTL4CommandAllocator>)newCommandAllocatorWithDescriptor:(MTL4CommandAllocatorDescriptor *)descriptor error:(NSError **)error {
    return [[AdrenoCommandAllocator alloc] initWithDevice:self descriptor:descriptor];
}
- (id<MTL4CommandBuffer>)newCommandBuffer { return [[AdrenoCommandBuffer4 alloc] initWithDevice:self]; }
- (id<MTL4ArgumentTable>)newArgumentTableWithDescriptor:(MTL4ArgumentTableDescriptor *)descriptor error:(NSError **)error {
    return [[AdrenoArgumentTable alloc] initWithDevice:self descriptor:descriptor];
}
- (id<MTL4Compiler>)newCompilerWithDescriptor:(MTL4CompilerDescriptor *)descriptor error:(NSError **)error {
    return [[AdrenoCompiler4 alloc] initWithDevice:self descriptor:descriptor];
}
- (id<MTL4CounterHeap>)newCounterHeapWithDescriptor:(MTL4CounterHeapDescriptor *)descriptor error:(NSError **)error {
    AdrenoCounterHeap *heap = [[AdrenoCounterHeap alloc] initWithDevice:self descriptor:descriptor];
    if (!heap && error) *error = driverError(@"out of memory for the counters");
    return heap;
}
- (NSUInteger)sizeOfCounterHeapEntry:(MTL4CounterHeapType)type { return sizeof(MTL4TimestampHeapEntry); }
- (uint64_t)queryTimestampFrequency { return adreno::timestampsPerSecond; }

#define NOT_SUPPORTED(WHAT, ...)                                                                                                      \
    - (id)__VA_ARGS__ error:(NSError **)error REFUSAL {                                                                               \
        logRefusal(NSStringFromSelector(_cmd));                                                                                       \
        if (error) *error = driverError(WHAT @" are not supported");                                                                  \
        return nil;                                                                                                                   \
    }
NOT_SUPPORTED(@"archives of pipelines", newArchiveWithURL:(NSURL *)url)
NOT_SUPPORTED(@"pools of texture views", newTextureViewPoolWithDescriptor:(MTLResourceViewPoolDescriptor *)descriptor)
NOT_SUPPORTED(@"tensors", newTensorWithDescriptor:(MTLTensorDescriptor *)descriptor)
NOT_SUPPORTED(@"tensors", newTensorWithDescriptor:(MTLTensorDescriptor *)descriptor attachments:(id)attachments)
- (MTLSizeAndAlign)tensorSizeAndAlignWithDescriptor:(MTLTensorDescriptor *)descriptor { return {}; }
REFUSED_OBJECT(newBufferWithLength:(NSUInteger)length options:(MTLResourceOptions)options placementSparsePageSize:(MTLSparsePageSize)page)
REFUSED_OBJECT(functionHandleWithBinaryFunction:(id<MTL4BinaryFunction>)function)

// ---- OpenGL

- (id<MTLRenderPipelineState>)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)descriptor
                                                           options:(MTLPipelineOption)options
                                                        reflection:(MTLAutoreleasedRenderPipelineReflection *)reflection
                                                             error:(NSError **)error {
    if (!descriptor.openGLModeEnabled) return [super newRenderPipelineStateWithDescriptor:descriptor options:options reflection:reflection error:error];
    std::call_once(_openGL, [self] { self->_openGLCompiler = [self newCompilerWithFlags:shader::openGLServiceFlags]; });
    return [_openGLCompiler newRenderPipelineStateWithDescriptor:descriptor options:options reflection:reflection error:error completionHandler:nil];
}
- (id)newGLDrawable { return [[AdrenoGLDrawable alloc] initWithDevice:self]; }
- (int)getSurfaceMode:(uint64_t *)mode width:(uint32_t *)width height:(uint32_t *)height forId:(uint32_t)window {
    adreno::Window found;
    if (!adreno::findWindow(_gpu, window, &found)) return kIOReturnNotFound;
    *mode = found.mode;
    *width = found.width;
    *height = found.height;
    return 0;
}

- (MTLAccelerationStructureSizes)accelerationStructureSizesWithDescriptor:(MTLAccelerationStructureDescriptor *)descriptor { return {}; }
- (MTLSizeAndAlign)heapAccelerationStructureSizeAndAlignWithSize:(NSUInteger)size { return {}; }
- (BOOL)isCompatibleWithAccelerationStructure:(MTLAccelerationStructureVersion)version { return NO; }

- (void)refuse:(SEL)method { logRefusal(NSStringFromSelector(method)); }

// Apple's tiled layout, in which Core Animation and RenderBox have compressed images ready; they do without when it is refused.
REFUSED_OBJECT(newTextureWithBytesNoCopy:(void *)bytes length:(NSUInteger)length descriptor:(MTLTextureDescriptor *)descriptor
                             deallocator:(void (^)(void *, NSUInteger))deallocator)
REFUSED_OBJECT(newTiledTextureWithBytesNoCopy:(void *)bytes length:(NSUInteger)length deallocator:(void (^)(void *, NSUInteger))deallocator
                                   descriptor:(MTLTextureDescriptor *)descriptor offset:(NSUInteger)offset bytesPerRow:(NSUInteger)bytesPerRow)
REFUSED_OBJECT(newTiledTextureWithBytesNoCopy:(void *)bytes length:(NSUInteger)length descriptor:(MTLTextureDescriptor *)descriptor
                                       offset:(NSUInteger)offset bytesPerRow:(NSUInteger)bytesPerRow)

REFUSED_OBJECT(newIndirectRenderCommandEncoderWithBuffer:(id<MTLBuffer>)buffer)
REFUSED_OBJECT(newIndirectComputeCommandEncoderWithBuffer:(id<MTLBuffer>)buffer)

// Function pointers and ray tracing.
REFUSED_OBJECT(newVisibleFunctionTableWithDescriptor:(MTLVisibleFunctionTableDescriptor *)descriptor)
REFUSED_OBJECT(newIntersectionFunctionTableWithDescriptor:(MTLIntersectionFunctionTableDescriptor *)descriptor)
REFUSED_OBJECT(functionHandleWithFunction:(id<MTLFunction>)function)
REFUSED_OBJECT(functionHandleWithFunction:(id<MTLFunction>)function resourceIndex:(NSUInteger)index)
REFUSED_OBJECT(newAccelerationStructureWithSize:(NSUInteger)size)
REFUSED_OBJECT(newAccelerationStructureWithSize:(NSUInteger)size resourceIndex:(NSUInteger)index)
REFUSED_OBJECT(newAccelerationStructureWithSize:(NSUInteger)size withDescriptor:(MTLAccelerationStructureDescriptor *)descriptor)
REFUSED_OBJECT(newAccelerationStructureWithDescriptor:(MTLAccelerationStructureDescriptor *)descriptor)
REFUSED_OBJECT(newAccelerationStructureWithBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset)
REFUSED_OBJECT(newAccelerationStructureWithBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset resourceIndex:(NSUInteger)index)
REFUSED_OBJECT(deserializePrimitiveAccelerationStructureFromBytes:(void *)bytes withDescriptor:(id)descriptor)
REFUSED_OBJECT(deserializeInstanceAccelerationStructureFromBytes:(void *)bytes primitiveAccelerationStructures:(NSArray *)structures
                                                  withDescriptor:(id)descriptor)
REFUSED(deserializePrimitiveAccelerationStructure:(id)structure fromBytes:(const void *)bytes withDescriptor:(id)descriptor)
REFUSED(deserializeInstanceAccelerationStructure:(id)structure fromBytes:(const void *)bytes
                 primitiveAccelerationStructures:(NSArray *)structures withDescriptor:(id)descriptor)

@end
