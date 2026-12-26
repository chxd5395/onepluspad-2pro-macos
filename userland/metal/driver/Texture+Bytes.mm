// SPDX-License-Identifier: BSD-2-Clause-Patent
// The CPU's access to texels.
#import "Buffer.h"
#import "Texture.h"

@implementation AdrenoTexture (Bytes)

- (void)copy:(char *)bytes
        bytesPerRow:(NSUInteger)bytesPerRow
      bytesPerImage:(NSUInteger)bytesPerImage
             region:(MTLRegion)region
              level:(NSUInteger)level
              slice:(NSUInteger)slice
          toTexture:(bool)toTexture {
    const format::Info &info = format::info(_shape.pixelFormat);
    const NSUInteger rowBytes = (region.size.width + info.blockWidth - 1) / info.blockWidth * info.blockBytes;
    const NSUInteger rows = (region.size.height + info.blockHeight - 1) / info.blockHeight;
    if (!info.blockBytes || (_aspects & (_aspects - 1))) return logRefusal(@"CPU access to a texture without a defined layout");
    if (!bytesPerRow) bytesPerRow = rowBytes;
    if (_rows) {
        for (NSUInteger y = 0; y < rows; y++) {
            char *row = _rows + (region.origin.y / info.blockHeight + y) * _bytesPerRow + region.origin.x / info.blockWidth * info.blockBytes;
            char *line = bytes + y * bytesPerRow;
            memcpy(toTexture ? row : line, toTexture ? line : row, rowBytes);
        }
        return;
    }
    const VkImageSubresourceLayers layers = [self layersOfLevel:level slice:slice count:1];
    const VkOffset3D offset = {int32_t(region.origin.x), int32_t(region.origin.y), int32_t(region.origin.z)};
    const VkExtent3D extent = {uint32_t(region.size.width), uint32_t(region.size.height), uint32_t(region.size.depth)};
    const VkDevice device = _device->_gpu->handle;
    if (_hostTransfer) {
        const uint32_t rowTexels = uint32_t(bytesPerRow / info.blockBytes * info.blockWidth);
        const uint32_t imageRows = bytesPerImage ? uint32_t(bytesPerImage / bytesPerRow * info.blockHeight) : 0;
        if (toTexture) {
            const VkMemoryToImageCopy part = {
                .sType = VK_STRUCTURE_TYPE_MEMORY_TO_IMAGE_COPY,
                .pHostPointer = bytes,
                .memoryRowLength = rowTexels,
                .memoryImageHeight = imageRows,
                .imageSubresource = layers,
                .imageOffset = offset,
                .imageExtent = extent,
            };
            const VkCopyMemoryToImageInfo copy = {
                .sType = VK_STRUCTURE_TYPE_COPY_MEMORY_TO_IMAGE_INFO,
                .dstImage = _image,
                .dstImageLayout = VK_IMAGE_LAYOUT_GENERAL,
                .regionCount = 1,
                .pRegions = &part,
            };
            vkCopyMemoryToImage(device, &copy);
        } else {
            const VkImageToMemoryCopy part = {
                .sType = VK_STRUCTURE_TYPE_IMAGE_TO_MEMORY_COPY,
                .pHostPointer = bytes,
                .memoryRowLength = rowTexels,
                .memoryImageHeight = imageRows,
                .imageSubresource = layers,
                .imageOffset = offset,
                .imageExtent = extent,
            };
            const VkCopyImageToMemoryInfo copy = {
                .sType = VK_STRUCTURE_TYPE_COPY_IMAGE_TO_MEMORY_INFO,
                .srcImage = _image,
                .srcImageLayout = VK_IMAGE_LAYOUT_GENERAL,
                .regionCount = 1,
                .pRegions = &part,
            };
            vkCopyImageToMemory(device, &copy);
        }
        return;
    }
    // The GPU's own layout: it moves the texels.
    const NSUInteger imageBytes = rowBytes * rows;
    AdrenoBuffer *staging = [[AdrenoBuffer alloc] initWithDevice:_device
                                                          length:imageBytes * region.size.depth
                                                         options:MTLResourceStorageModeShared];
    if (!staging) return;
    auto forEachRow = [&](auto &&move) {
        for (NSUInteger z = 0; z < region.size.depth; z++)
            for (NSUInteger y = 0; y < rows; y++)
                move(static_cast<char *>(staging.contents) + z * imageBytes + y * rowBytes, bytes + z * bytesPerImage + y * bytesPerRow);
    };
    if (toTexture) forEachRow([&](char *texel, const char *line) { memcpy(texel, line, rowBytes); });
    const VkBufferImageCopy part = {.imageSubresource = layers, .imageOffset = offset, .imageExtent = extent};
    const VkImage image = _image;
    [_device run:[&](VkCommandBuffer commands) {
        if (toTexture) adreno::copy(commands, staging->_address, image, part);
        else adreno::copy(commands, image, staging->_address, part);
    } on:_memory];
    if (!toTexture) forEachRow([&](const char *texel, char *line) { memcpy(line, texel, rowBytes); });
}

@end
