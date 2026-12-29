// SPDX-License-Identifier: BSD-2-Clause-Patent
// Only the GPU reads its compression. A private texture of the display's size is laid out as the display's surfaces are
// (SurfacePixels.h), so the bytes of the scanout, copied to where such a texture lies in a heap, are its contents. In the memory of either
// red comes first; read as BGR10A2 the texture gives rows with blue first, which is ARGB2101010.
#import <Metal/Metal.h>

#include <stdlib.h>
#include <string.h>

#include "GopShot.h"

int gop_shot_decompress(const GopShotHeader *raw, size_t bytes, GopShotHeader **plain, size_t *plain_bytes)
{
    const size_t payload = bytes - sizeof *raw;
    const uint32_t width = raw->width, height = raw->height;
    if (gop_shot_frame_bytes(width, height, plain_bytes))
        return EPROTO;
    @autoreleasepool {
        id<MTLDevice> device = MTLCreateSystemDefaultDevice();
        if (!device)
            return ENODEV;
        MTLTextureDescriptor *image = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGR10A2Unorm
                                                                                         width:width height:height mipmapped:NO];
        image.storageMode = MTLStorageModePrivate;
        image.usage = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget;
        if ([device heapTextureSizeAndAlignWithDescriptor:image].size != payload)
            return ENOTSUP;   // laid out otherwise: not the driver these bytes come from
        MTLHeapDescriptor *room = [MTLHeapDescriptor new];
        room.type = MTLHeapTypePlacement;
        room.storageMode = MTLStorageModePrivate;
        room.size = [device heapBufferSizeAndAlignWithLength:payload options:MTLResourceStorageModePrivate].size;
        id<MTLHeap> heap = [device newHeapWithDescriptor:room];
        id<MTLBuffer> laid = [heap newBufferWithLength:payload options:MTLResourceStorageModePrivate offset:0];
        id<MTLTexture> texture = [heap newTextureWithDescriptor:image offset:0];
        id<MTLBuffer> in = [device newBufferWithBytes:raw + 1 length:payload options:MTLResourceStorageModeShared];
        id<MTLBuffer> out = [device newBufferWithLength:*plain_bytes - sizeof *raw options:MTLResourceStorageModeShared];
        id<MTLFence> written = [device newFence];
        id<MTLCommandBuffer> commands = [[device newCommandQueue] commandBuffer];
        if (!laid || !texture || !in || !out || !written || !commands)
            return ENOMEM;
        id<MTLBlitCommandEncoder> blit = [commands blitCommandEncoder];
        [blit copyFromBuffer:in sourceOffset:0 toBuffer:laid destinationOffset:0 size:payload];
        [blit updateFence:written];   // a heap's resources are not tracked
        [blit endEncoding];
        blit = [commands blitCommandEncoder];
        [blit waitForFence:written];
        [blit copyFromTexture:texture sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0)
                   sourceSize:MTLSizeMake(width, height, 1) toBuffer:out destinationOffset:0
       destinationBytesPerRow:width * 4u destinationBytesPerImage:out.length];
        [blit endEncoding];
        [commands commit];
        [commands waitUntilCompleted];
        if (commands.status != MTLCommandBufferStatusCompleted)
            return EIO;
        GopShotHeader *frame = malloc(*plain_bytes);
        if (!frame)
            return ENOMEM;
        *frame = *raw;
        frame->format = GOP_SHOT_ARGB2101010;
        memcpy(frame + 1, out.contents, out.length);
        *plain = frame;
    }
    return 0;
}
