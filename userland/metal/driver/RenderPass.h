// SPDX-License-Identifier: BSD-2-Clause-Patent
// A render pass. The draws are recorded on their own while the client encodes them, and the pass around them only when it ends: by then
// it is known what they touch and what they wait for, how the client wants the attachments stored, and which part of them is drawn to.
#pragma once
#import "Buffer.h"
#import "Texture.h"

#include <algorithm>
#include <span>

NS_ASSUME_NONNULL_BEGIN

struct Attachment {
    AdrenoTexture *_Nullable texture, *_Nullable resolveTexture;        // null: nothing is attached
    NSUInteger level, slice, resolveLevel, resolveSlice;
    MTLLoadAction load;
    MTLStoreAction store;
    VkClearValue clear;
    VkResolveModeFlagBits resolveMode;                 // VK_RESOLVE_MODE_NONE: one that this GPU does not have
};

// The draws of one encoder and what they need.
struct PassPart {
    VkCommandBuffer commands;
    Upkeep upkeep;                                     // when it is encoded apart from the rest; else its encoder uses the recording's
    Accesses accesses;
    Copies copies;                                     // that the shaders use
    struct FenceUse {
        AdrenoFence *fence;
        Units units;
    };
    std::vector<FenceUse> waits, updates;
    Barrier before, after;                             // between the pass and all that comes before it, or after
    struct Query {
        VkQueryPool pool;
        uint32_t index;
        VkDeviceSize offset;                           // in the visibility result buffer
    };
    std::vector<Query> queries;
    bool draws;
    VkRect2D drawn;                                    // the scissors of every draw together
    uint8_t usedColors;                                // the colour attachments that a draw may have written or read
    bool commandsMatter() const { return draws || !queries.empty(); }
};

VkRect2D join(const VkRect2D &, const VkRect2D &);

class RenderPass {
public:
    // False, with the reason, for a descriptor that cannot be a pass; drawing in what it makes then is harmless.
    bool make(MTLRenderPassDescriptor *descriptor, NSString *_Nullable *_Nonnull problem);

    // The command buffer an encoder records its draws in.
    VkCommandBuffer beginPart(adreno::Device *) const;
    void setStoreAction(MTLStoreAction, unsigned color);
    void setDepthStoreAction(MTLStoreAction action) { _depth.store = action; }
    void setStencilStoreAction(MTLStoreAction action) { _stencil.store = action; }
    void storeAs(const RenderPass &last);              // the pass that goes on with this one

    void record(Recording &recording, std::span<PassPart *const> parts);

    uint32_t width() const { return _width; }
    uint32_t height() const { return _height; }
    bool hasVisibilityBuffer() const { return _visibility != nil; }

private:
    template <typename Visit> void forEachAttachment(Visit visit) {
        for (uint32_t i = 0; i < _colors; i++) visit(_color[i]);
        visit(_depth);
        visit(_stencil);
    }
    NSString *_Nullable describe(MTLRenderPassDescriptor *descriptor);  // or why it cannot be a pass
    NSString *_Nullable problemWithResolves() const;
    void leaveOutUnused(uint8_t usedColors);
    VkRect2D inWholeBlocks(VkRect2D area, const adreno::Device *gpu) const;
    bool onlyLoads();                                  // drawing nothing in this pass changes nothing

    Attachment _color[8] = {}, _depth = {}, _stencil = {};
    uint32_t _colors = 0, _width = 0, _height = 0, _layers = 1;
    VkSampleCountFlagBits _samples = VK_SAMPLE_COUNT_1_BIT;
    AdrenoBuffer *_Nullable _visibility = nil;
};

NS_ASSUME_NONNULL_END
