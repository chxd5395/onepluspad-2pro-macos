// SPDX-License-Identifier: BSD-2-Clause-Patent
#import "RenderPass.h"

#include <algorithm>

namespace {

bool resolves(MTLStoreAction action) {
    return action == MTLStoreActionMultisampleResolve || action == MTLStoreActionStoreAndMultisampleResolve;
}
bool stores(MTLStoreAction action) {
    return action == MTLStoreActionStore || action == MTLStoreActionStoreAndMultisampleResolve || action == MTLStoreActionCustomSampleDepthStore;
}

VkClearValue clearColor(MTLClearColor color, MTLPixelFormat pixelFormat) {
    const double channels[4] = {color.red, color.green, color.blue, color.alpha};
    VkClearValue clear = {};
    for (int i = 0; i < 4; i++) {
        switch (format::info(pixelFormat).values) {
        case format::Values::Float: clear.color.float32[i] = float(channels[i]); break;
        case format::Values::Unsigned: clear.color.uint32[i] = uint32_t(std::clamp(channels[i], 0.0, double(UINT32_MAX))); break;
        case format::Values::Signed:
            clear.color.int32[i] = int32_t(std::clamp(channels[i], double(INT32_MIN), double(INT32_MAX)));
            break;
        }
    }
    if (pixelFormat == MTLPixelFormatBGR10_XR)          // the code of the colour, see shader::ColorCode
        for (int i = 0; i < 3; i++) clear.color.float32[i] = clear.color.float32[i] * 510 / 1023 + 384.0f / 1023;
    return clear;
}

Attachment attachment(MTLRenderPassAttachmentDescriptor *descriptor) {
    auto *texture = (AdrenoTexture *)descriptor.texture, *resolve = (AdrenoTexture *)descriptor.resolveTexture;
    const bool volume = texture && texture->_shape.type == MTLTextureType3D;
    const bool resolveVolume = resolve && resolve->_shape.type == MTLTextureType3D;
    return {
        .texture = texture,
        .resolveTexture = resolve,
        .level = descriptor.level,
        .slice = volume ? descriptor.depthPlane : descriptor.slice,
        .resolveLevel = descriptor.resolveLevel,
        .resolveSlice = resolveVolume ? descriptor.resolveDepthPlane : descriptor.resolveSlice,
        .load = descriptor.loadAction,
        .store = descriptor.storeAction,
    };
}

VkFormat formatOf(const Attachment &attachment) { return attachment.texture ? attachment.texture->_format : VK_FORMAT_UNDEFINED; }

VkRenderingAttachmentInfo renderingInfo(const Attachment &attachment, uint32_t layers) {
    VkRenderingAttachmentInfo info = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
        .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
        .loadOp = attachment.load == MTLLoadActionLoad    ? VK_ATTACHMENT_LOAD_OP_LOAD
                  : attachment.load == MTLLoadActionClear ? VK_ATTACHMENT_LOAD_OP_CLEAR
                                                          : VK_ATTACHMENT_LOAD_OP_DONT_CARE,
        .storeOp = stores(attachment.store) ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE,
        .clearValue = attachment.clear,
    };
    if (!attachment.texture) return info;
    info.imageView = [attachment.texture attachmentViewOfLevel:attachment.level slice:attachment.slice layers:layers];
    if (resolves(attachment.store) && attachment.resolveTexture) {
        info.resolveMode = attachment.resolveMode;
        info.resolveImageLayout = VK_IMAGE_LAYOUT_GENERAL;
        info.resolveImageView = [attachment.resolveTexture attachmentViewOfLevel:attachment.resolveLevel
                                                                           slice:attachment.resolveSlice
                                                                          layers:layers];
    }
    return info;
}

}  // namespace

VkRect2D join(const VkRect2D &a, const VkRect2D &b) {
    if (!a.extent.width || !a.extent.height) return b;
    if (!b.extent.width || !b.extent.height) return a;
    const int32_t left = std::min(a.offset.x, b.offset.x), top = std::min(a.offset.y, b.offset.y);
    const int32_t right = std::max(a.offset.x + int32_t(a.extent.width), b.offset.x + int32_t(b.extent.width));
    const int32_t bottom = std::max(a.offset.y + int32_t(a.extent.height), b.offset.y + int32_t(b.extent.height));
    return {{left, top}, {uint32_t(right - left), uint32_t(bottom - top)}};
}

bool RenderPass::make(MTLRenderPassDescriptor *descriptor, NSString **problem) {
    if ((*problem = describe(descriptor))) {
        *this = {};                                    // something small that an encoder can still record for
        _width = _height = 1;
    }
    return !*problem;
}

NSString *RenderPass::describe(MTLRenderPassDescriptor *descriptor) {
    for (uint32_t i = 0; i < 8; i++) {
        MTLRenderPassColorAttachmentDescriptor *color = descriptor.colorAttachments[i];
        if (!color.texture) continue;
        const AdrenoTexture *texture = (AdrenoTexture *)color.texture;
        const MTLPixelFormat pixelFormat = texture->_shape.pixelFormat;
        if (!(texture->_features & VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BIT) || texture->_aspects != VK_IMAGE_ASPECT_COLOR_BIT ||
            texture->_format != format::info(pixelFormat).format)
            return [NSString stringWithFormat:@"pixel format %lu as a colour attachment", pixelFormat];
        _color[i] = attachment(color);
        _color[i].clear = clearColor(color.clearColor, pixelFormat);
        const bool averages = format::info(pixelFormat).values == format::Values::Float;
        _color[i].resolveMode = averages ? VK_RESOLVE_MODE_AVERAGE_BIT : VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;
        _colors = i + 1;
    }
    if (MTLRenderPassDepthAttachmentDescriptor *depth = descriptor.depthAttachment; depth.texture) {
        _depth = attachment(depth);
        _depth.clear.depthStencil.depth = float(depth.clearDepth);
        const bool firstSample = depth.depthResolveFilter == MTLMultisampleDepthResolveFilterSample0;
        _depth.resolveMode = firstSample ? VK_RESOLVE_MODE_SAMPLE_ZERO_BIT : VK_RESOLVE_MODE_NONE;
    }
    if (MTLRenderPassStencilAttachmentDescriptor *stencil = descriptor.stencilAttachment; stencil.texture) {
        _stencil = attachment(stencil);
        _stencil.clear.depthStencil.stencil = stencil.clearStencil;
        _stencil.resolveMode = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;
    }

    NSUInteger width = NSUIntegerMax, height = NSUIntegerMax, samples = 0;
    forEachAttachment([&](const Attachment &one) {
        if (!one.texture) return;
        const MTLSize size = one.texture->_shape.sizeOfLevel(one.level);
        width = std::min(width, size.width);
        height = std::min(height, size.height);
        samples = one.texture->_shape.samples;
    });
    // The GPU hangs in the first draw with them.
    if (_depth.texture && _stencil.texture && _depth.texture->_format == VK_FORMAT_D16_UNORM) return @"Depth16Unorm with a stencil attachment";
    if (descriptor.rasterizationRateMap) return @"a rasterization rate map";
    if (descriptor.visibilityResultType == MTLVisibilityResultTypeAccumulate) return @"visibility results that accumulate";

    const bool attached = width != NSUIntegerMax;
    if (!attached && (!descriptor.renderTargetWidth || !descriptor.renderTargetHeight)) return @"neither attachments nor a size";
    _width = uint32_t(descriptor.renderTargetWidth ? std::min(width, descriptor.renderTargetWidth) : width);
    _height = uint32_t(descriptor.renderTargetHeight ? std::min(height, descriptor.renderTargetHeight) : height);
    _layers = uint32_t(std::max<NSUInteger>(descriptor.renderTargetArrayLength, 1));
    _samples = VkSampleCountFlagBits(std::max<NSUInteger>(attached ? samples : descriptor.defaultRasterSampleCount, 1));
    _visibility = (AdrenoBuffer *)descriptor.visibilityResultBuffer;
    return nil;
}

VkCommandBuffer RenderPass::beginPart(adreno::Device *gpu) const {
    VkFormat formats[8];
    for (uint32_t i = 0; i < _colors; i++) formats[i] = formatOf(_color[i]);
    const VkCommandBufferInheritanceRenderingInfo rendering = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_RENDERING_INFO,
        .colorAttachmentCount = _colors,
        .pColorAttachmentFormats = formats,
        .depthAttachmentFormat = formatOf(_depth),
        .stencilAttachmentFormat = formatOf(_stencil),
        .rasterizationSamples = _samples,
    };
    const VkCommandBufferInheritanceInfo inheritance = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO, .pNext = &rendering};
    return adreno::begin(gpu, VK_COMMAND_BUFFER_LEVEL_SECONDARY, &inheritance);
}

void RenderPass::setStoreAction(MTLStoreAction action, unsigned color) { _color[color].store = action; }

void RenderPass::storeAs(const RenderPass &last) {
    const auto take = [](Attachment &one, const Attachment &from) {
        one.store = from.store;
        one.resolveTexture = from.resolveTexture;
        one.resolveLevel = from.resolveLevel;
        one.resolveSlice = from.resolveSlice;
        one.resolveMode = from.resolveMode;
    };
    for (uint32_t i = 0; i < _colors; i++) take(_color[i], last._color[i]);
    take(_depth, last._depth);
    take(_stencil, last._stencil);
}

bool RenderPass::onlyLoads() {
    bool only = true;
    forEachAttachment([&](const Attachment &one) {
        if (one.texture && ((one.load == MTLLoadActionClear && stores(one.store)) || resolves(one.store))) only = false;
    });
    return only;
}

NSString *RenderPass::problemWithResolves() const {
    const bool filtered = resolves(_depth.store) && _depth.resolveTexture && !_depth.resolveMode;
    return filtered ? @"a depth resolve filter other than the first sample" : nil;
}

// Drops the colour attachments that no draw touches and the pass leaves as they were, or as nobody may read them: it would still find
// tile memory or memory for them. Core Animation gives each of its passes a memoryless one that few use.
void RenderPass::leaveOutUnused(uint8_t usedColors) {
    for (uint32_t i = 0; i < _colors; i++) {
        Attachment &one = _color[i];
        if (!one.texture) continue;
        const bool cleared = one.load == MTLLoadActionClear;
        if (!(usedColors >> i & 1) && !resolves(one.store) && !(cleared && stores(one.store))) one = {};
        else if (one.texture.storageMode == MTLStorageModeMemoryless && !cleared) {
            one.load = MTLLoadActionClear;             // to zero, as Metal's memoryless textures begin
            one.clear = clearColor({}, one.texture->_shape.pixelFormat);
        }
    }
}

// The GPU moves blocks between memory and its tile memory fast, and anything else by drawing it.
VkRect2D RenderPass::inWholeBlocks(VkRect2D area, const adreno::Device *gpu) const {
    const VkRenderingAreaInfo info = {.sType = VK_STRUCTURE_TYPE_RENDERING_AREA_INFO};
    VkExtent2D block;
    vkGetRenderingAreaGranularity(gpu->handle, &info, &block);
    const uint32_t x = uint32_t(area.offset.x) / block.width * block.width, y = uint32_t(area.offset.y) / block.height * block.height;
    const uint32_t right = uint32_t(area.offset.x) + area.extent.width, bottom = uint32_t(area.offset.y) + area.extent.height;
    return {{int32_t(x), int32_t(y)},
            {std::min(_width, (right + block.width - 1) / block.width * block.width) - x,
             std::min(_height, (bottom + block.height - 1) / block.height * block.height) - y}};
}

void RenderPass::record(Recording &recording, std::span<PassPart *const> parts) {
    if (recording.failure()) return;
    if (NSString *problem = problemWithResolves()) return recording.fail([@"render pass: " stringByAppendingString:problem]);
    Hazards &hazards = recording.hazards;
    VkCommandBuffer commands = recording.commands();

    bool matters = false;
    VkRect2D drawn = {};
    uint8_t usedColors = 0;
    hazards.beginEncoder();
    for (PassPart *part : parts) {
        matters |= part->commandsMatter();
        drawn = join(drawn, part->drawn);
        usedColors |= part->usedColors;
        part->copies.refresh(recording);
    }
    leaveOutUnused(usedColors);
    Copies targets;
    forEachAttachment([&](const Attachment &one) {
        if (one.texture && one.texture->_copied) targets.add(one.texture, stores(one.store));
        if (one.resolveTexture && one.resolveTexture->_copied) targets.add(one.resolveTexture, resolves(one.store));
    });
    targets.refresh(recording);

    hazards.beginScope();
    for (PassPart *part : parts) {
        for (const PassPart::FenceUse &wait : part->waits) recording.waitForFence(wait.fence, wait.units);
        hazards.wait(part->before);
        hazards.access(part->accesses);
        for (const PassPart::Query &query : part->queries) vkCmdResetQueryPool(commands, query.pool, query.index, 1);
    }
    const bool partial = onlyLoads();
    if (matters || !partial) {
        bool found = true;
        forEachAttachment([&](const Attachment &one) { found &= !one.texture || [one.texture findMemory]; });
        if (!found) return recording.failWithoutMemoryFor(@"a memoryless texture");
        forEachAttachment([&](const Attachment &one) {
            if (!one.texture) return;
            // A memoryless one is of no use to anyone after its pass, and the commands do not refer to it: its memory is free for the next.
            if (!one.texture.isMemoryless) recording.upkeep.retain(one.texture);
            hazards.access(one.texture->_memory, one.load == MTLLoadActionLoad ? bit(UnitAttachment) : 0, bit(UnitAttachment));
            if (!resolves(one.store) || !one.resolveTexture) return;
            recording.upkeep.retain(one.resolveTexture);
            hazards.access(one.resolveTexture->_memory, 0, bit(UnitAttachment));
        });
        recording.recordBarrier();

        VkRenderingAttachmentInfo colors[8];
        for (uint32_t i = 0; i < _colors; i++) colors[i] = renderingInfo(_color[i], _layers);
        const VkRenderingAttachmentInfo depth = renderingInfo(_depth, _layers), stencil = renderingInfo(_stencil, _layers);
        const VkRenderingInfo rendering = {
            .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
            .flags = VK_RENDERING_CONTENTS_SECONDARY_COMMAND_BUFFERS_BIT,
            // What is not drawn to need not be loaded and stored again, if the pass does nothing else to it.
            .renderArea = partial && drawn.extent.width && drawn.extent.height ? inWholeBlocks(drawn, recording.device->_gpu)
                                                                               : VkRect2D{{0, 0}, {_width, _height}},
            .layerCount = _layers,
            .colorAttachmentCount = _colors,
            .pColorAttachments = colors,
            .pDepthAttachment = _depth.texture ? &depth : nullptr,
            .pStencilAttachment = _stencil.texture ? &stencil : nullptr,
        };
        vkCmdBeginRendering(commands, &rendering);
        for (PassPart *part : parts)
            if (part->commandsMatter()) vkCmdExecuteCommands(commands, 1, &part->commands);
        vkCmdEndRendering(commands);
        targets.writeBack(recording);
        for (PassPart *part : parts) part->copies.writeBack(recording);
    }

    bool counted = false;
    for (PassPart *part : parts) counted |= !part->queries.empty();
    if (counted) {
        hazards.beginScope();
        hazards.access(_visibility->_memory, 0, bit(UnitTransfer));
        recording.recordBarrier();
        recording.upkeep.retain(_visibility);
    }
    for (PassPart *part : parts) {
        for (const PassPart::Query &query : part->queries)
            adreno::copyResult(commands, query.pool, query.index, _visibility->_address + query.offset);
        for (const PassPart::FenceUse &update : part->updates) recording.updateFence(update.fence, update.units);
        hazards.wait(part->after);
        recording.upkeep.absorb(std::move(part->upkeep));
    }
}
