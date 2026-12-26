// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "device.h"
#include "tu_buffer.h"
#include "tu_cmd_buffer.h"

namespace adreno {

static void bindHeap(Device *d, VkCommandBuffer commands) {
    const VkDescriptorBufferBindingInfoEXT heap = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_BUFFER_BINDING_INFO_EXT,
        .address = heapAddress(d),
        .usage = VK_BUFFER_USAGE_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT | VK_BUFFER_USAGE_SAMPLER_DESCRIPTOR_BUFFER_BIT_EXT,
    };
    vkCmdBindDescriptorBuffersEXT(commands, 1, &heap);
    const uint32_t buffer = 0;
    const VkDeviceSize offset = 0;
    for (VkPipelineBindPoint point : {VK_PIPELINE_BIND_POINT_GRAPHICS, VK_PIPELINE_BIND_POINT_COMPUTE})
        vkCmdSetDescriptorBufferOffsetsEXT(commands, point, d->layout, 0, 1, &buffer, &offset);
}

VkCommandBuffer begin(Device *d, VkCommandBufferLevel level, const VkCommandBufferInheritanceInfo *inheritance) {
    const VkCommandBufferAllocateInfo info = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = state(d).commands,
                                              .level = level, .commandBufferCount = 1};
    VkCommandBuffer commands;
    {
        std::lock_guard lock(state(d).commandsMutex);
        if (vkAllocateCommandBuffers(d->handle, &info, &commands) != VK_SUCCESS)
            return VK_NULL_HANDLE;
    }
    VkCommandBufferUsageFlags usage = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (inheritance && vk_find_struct_const(inheritance->pNext, COMMAND_BUFFER_INHERITANCE_RENDERING_INFO))
        usage |= VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT;
    const VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = usage, .pInheritanceInfo = inheritance};
    vkBeginCommandBuffer(commands, &begin);            // Turnip keeps a failure until the end
    bindHeap(d, commands);
    return commands;
}

void recycle(Device *d, VkCommandBuffer commands) {
    std::lock_guard lock(state(d).commandsMutex);
    vkFreeCommandBuffers(d->handle, state(d).commands, 1, &commands);
}

void dispatch(VkCommandBuffer commands, const Dispatch &work) {
    tu_cmd_buffer *cmd = tu_cmd_buffer_from_handle(commands);
    tu_dispatch_info info = {.unaligned = work.threadsPerGrid[0] != 0, .indirect = work.indirect, .shared_size = work.threadgroupBytes};
    for (int i = 0; i < 3; i++) {
        info.blocks[i] = info.unaligned ? work.threadsPerGrid[i] : work.threadgroups[i];
        info.local_size[i] = work.threadsPerThreadgroup[i];
    }
    TU_CALLX(cmd->device, tu_dispatch)(cmd, &info);
}

// ---- commands on memory by its address

// A buffer that lies wherever it is wanted, for as long as a call takes.
struct BufferAt : tu_buffer {
    BufferAt() : tu_buffer{} { vk.base.type = VK_OBJECT_TYPE_BUFFER; }
    BufferAt(uint64_t address, uint64_t bytes) : BufferAt() {
        vk.device_address = address;
        vk.size = bytes;
    }
    operator VkBuffer() { return tu_buffer_to_handle(this); }
};

void bindVertexBuffers(VkCommandBuffer commands, uint32_t first, std::span<const Memory> memory, const VkDeviceSize *strides) {
    BufferAt buffers[MAX_VBS];
    VkBuffer handles[MAX_VBS] = {};
    const VkDeviceSize offsets[MAX_VBS] = {};
    for (size_t i = 0; i < memory.size(); i++)
        if (memory[i].address) handles[i] = *new (&buffers[i]) BufferAt(memory[i].address, std::min<uint64_t>(memory[i].bytes, UINT32_MAX));
    vkCmdBindVertexBuffers2(commands, first, uint32_t(memory.size()), handles, offsets, nullptr, strides);
}
void bindIndices(VkCommandBuffer commands, const Memory &indices, VkIndexType type) {
    vkCmdBindIndexBuffer(commands, BufferAt(indices.address, indices.bytes), 0, type);
}
void drawIndirect(VkCommandBuffer commands, uint64_t arguments) {
    vkCmdDrawIndirect(commands, BufferAt(arguments, sizeof(VkDrawIndirectCommand)), 0, 1, 0);
}
void drawIndexedIndirect(VkCommandBuffer commands, uint64_t arguments) {
    vkCmdDrawIndexedIndirect(commands, BufferAt(arguments, sizeof(VkDrawIndexedIndirectCommand)), 0, 1, 0);
}
void copy(VkCommandBuffer commands, uint64_t from, uint64_t to, uint64_t bytes) {
    const VkBufferCopy region = {0, 0, bytes};
    vkCmdCopyBuffer(commands, BufferAt(from, bytes), BufferAt(to, bytes), 1, &region);
}
void copy(VkCommandBuffer commands, uint64_t from, VkImage to, const VkBufferImageCopy &region) {
    vkCmdCopyBufferToImage(commands, BufferAt(from, UINT64_MAX), to, VK_IMAGE_LAYOUT_GENERAL, 1, &region);
}
void copy(VkCommandBuffer commands, VkImage from, uint64_t to, const VkBufferImageCopy &region) {
    vkCmdCopyImageToBuffer(commands, from, VK_IMAGE_LAYOUT_GENERAL, BufferAt(to, UINT64_MAX), 1, &region);
}
void fill(VkCommandBuffer commands, const Memory &memory, uint32_t word) {
    vkCmdFillBuffer(commands, BufferAt(memory.address, memory.bytes), 0, memory.bytes, word);
}
void copyResult(VkCommandBuffer commands, VkQueryPool pool, uint32_t query, uint64_t to) {
    vkCmdCopyQueryPoolResults(commands, pool, query, 1, BufferAt(to, sizeof(uint64_t)), 0, sizeof(uint64_t),
                              VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
}

// As tu_CmdWriteTimestamp2 does it.
void writeTimestamp(VkCommandBuffer commands, uint64_t to, bool afterWork) {
    tu_cmd_buffer *cmd = tu_cmd_buffer_from_handle(commands);
    tu_cs *cs = cmd->state.pass ? &cmd->draw_cs : &cmd->cs;
    if (afterWork) {
        tu_cs_emit_wfi(cs);
        tu_cs_emit_pkt7(cs, CP_BARRIER, 1);
        tu_cs_emit(cs, 1);
    }
    cs->reg_to_mem(to, CP_ALWAYS_ON_COUNTER(A8XX));
}
void waitForTimestamps(VkCommandBuffer commands) { tu_cs_emit_pkt7(&tu_cmd_buffer_from_handle(commands)->cs, CP_WAIT_MEM_WRITES, 0); }

// ---- commands in memory, see shader::DrawCommands

using Commands = shader::DrawCommands;

static_assert(shader::CP_NOP == ::CP_NOP && shader::CP_DRAW_INDX_OFFSET == ::CP_DRAW_INDX_OFFSET);
static_assert(shader::PC_CNTL == REG_A8XX_PC_CNTL && shader::VPC_PC_CNTL == REG_A8XX_VPC_PC_CNTL && shader::PC_RESTART_INDEX == REG_A8XX_PC_RESTART_INDEX);
static_assert(shader::VFD_INDEX_OFFSET == REG_A6XX_VFD_INDEX_OFFSET && shader::VFD_INDEX_OFFSET + 1 == REG_A6XX_VFD_INSTANCE_START_OFFSET);
static_assert(shader::VFD_VERTEX_BUFFER == REG_A6XX_VFD_VERTEX_BUFFER_BASE(0) && shader::VFD_VERTEX_BUFFER + 4 == REG_A6XX_VFD_VERTEX_BUFFER_BASE(1));
static_assert(shader::SP_SHARED_CONSTANT_GFX == REG_A8XX_SP_SHARED_CONSTANT_GFX(0));
static_assert(Commands::plain == (CP_DRAW_INDX_OFFSET_0_VIS_CULL(USE_VISIBILITY) | CP_DRAW_INDX_OFFSET_0_SOURCE_SELECT(DI_SRC_SEL_AUTO_INDEX)));
static_assert(Commands::indices16 == (CP_DRAW_INDX_OFFSET_0_VIS_CULL(USE_VISIBILITY) | CP_DRAW_INDX_OFFSET_0_INDEX_SIZE(INDEX4_SIZE_16_BIT)));
static_assert(Commands::indices32 == (CP_DRAW_INDX_OFFSET_0_VIS_CULL(USE_VISIBILITY) | CP_DRAW_INDX_OFFSET_0_INDEX_SIZE(INDEX4_SIZE_32_BIT)));
static_assert(Commands::primitives == (DI_PT_POINTLIST | DI_PT_LINELIST << 4 | DI_PT_LINESTRIP << 8 | DI_PT_TRILIST << 12 | DI_PT_TRISTRIP << 16));

static void drawFrom(VkCommandBuffer commands, uint64_t packets, uint32_t bytes, uint32_t count) {
    tu_cmd_buffer *cmd = tu_cmd_buffer_from_handle(commands);
    TU_CALLX(cmd->device, tu_draw_memory)(cmd, packets, bytes, count);
}

void draw(VkCommandBuffer commands, uint64_t from, uint32_t stride, uint32_t first, uint32_t count) {
    constexpr uint32_t most = 1 << 20;                 // bytes for one jump, whose length has 20 bits of words
    for (uint32_t done = 0; done < count;) {
        const uint32_t some = std::min(count - done, most / stride);
        drawFrom(commands, from + sizeof(Commands) + uint64_t(first + done) * stride, some * stride, some);
        done += some;
    }
}

// The command processor works out a jump to the range, in memory, and jumps to that. It can add, so it multiplies bit by bit. In tile
// memory two processors run this at once: every place gets one value ever, so each finds what the other wrote or what it would write.
void draw(VkCommandBuffer commands, uint64_t from, uint32_t stride, uint64_t range, const Scratch &scratch) {
    struct Work {
        uint32_t jump[5];                              // nothing, then CP_INDIRECT_BUFFER_CHAIN, whose address is aligned
        uint32_t unused;
        uint64_t zero, one, start;
        uint64_t firsts[12], counts[12];               // the first and the count, and what comes of multiplying them
    };
    static_assert(sizeof(Work) <= rangeScratchBytes);
    if (!scratch.address) return;                      // the process has no memory for the GPU, and its command buffer will say so
    auto *work = static_cast<Work *>(scratch.contents);
    work->jump[0] = shader::nothing;
    work->jump[1] = shader::packet(CP_INDIRECT_BUFFER_CHAIN, 3);
    work->one = 1;
    work->start = from + offsetof(Commands, last);

    tu_cmd_buffer *cmd = tu_cmd_buffer_from_handle(commands);
    TU_CALLX(cmd->device, tu_emit_cache_flush_renderpass)(cmd);
    tu_cs *cs = &cmd->draw_cs;
    auto at = [&](size_t offset) { return scratch.address + offset; };
    auto add = [&](uint64_t to, uint64_t a, uint64_t b, uint64_t c, uint32_t flags) {
        tu_cs_emit_pkt7(cs, CP_MEM_TO_MEM, 9);
        tu_cs_emit(cs, flags | CP_MEM_TO_MEM_0_WAIT_FOR_MEM_WRITES);
        for (uint64_t address : {to, a, b, c}) tu_cs_emit_qw(cs, address);
    };
    const uint64_t zero = at(offsetof(Work, zero));
    auto multiply = [&](uint64_t values, uint32_t factor) {
        uint64_t product = values;
        for (int bit = std::bit_width(factor) - 2; bit >= 0; bit--) {
            const uint64_t next = product + sizeof(uint64_t);
            add(next, product, product, factor >> bit & 1 ? values : zero, CP_MEM_TO_MEM_0_DOUBLE);
            product = next;
        }
        return product;
    };
    const uint64_t firsts = at(offsetof(Work, firsts)), counts = at(offsetof(Work, counts));
    add(firsts, range, zero, zero, 0);
    add(counts, range + 4, zero, zero, 0);
    // One word early, since a jump may not be of no length.
    add(at(offsetof(Work, jump[2])), multiply(firsts, stride), at(offsetof(Work, start)), zero, CP_MEM_TO_MEM_0_DOUBLE);
    add(at(offsetof(Work, jump[4])), multiply(counts, stride / 4), at(offsetof(Work, one)), zero, 0);
    tu_cs_emit_pkt7(cs, CP_WAIT_MEM_WRITES, 0);
    tu_cs_emit_pkt7(cs, CP_WAIT_FOR_ME, 0);
    drawFrom(commands, scratch.address, sizeof work->jump, 1);
}

}  // namespace adreno
