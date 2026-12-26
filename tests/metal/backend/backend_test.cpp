// SPDX-License-Identifier: BSD-2-Clause-Patent
// The backend against the kernel of fake_kernel.h, with the machine code shaders.cpp wrote: what it asks of the kernel, and what its command
// streams tell the GPU.
#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <unistd.h>

#include <mach/mach_time.h>
#include "darwin/backend/adreno.h"
#include "tu_util.h"
#include "../../../drivers/common/include/SurfacePixels.h"
#include "streams.h"

#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); \
            _exit(1); \
        } \
    } while (0)

using namespace adreno;

static Device *device;
static std::string shaders;

static std::vector<uint8_t> code(const char *name) {
    std::ifstream file(shaders + "/" + name, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), {}};
}

static Allocation allocation(VkDeviceSize bytes, Storage storage = Storage::Shared, VkDeviceSize alignment = 16) {
    Allocation result;
    CHECK(allocate(device, bytes, alignment, storage, &result));
    return result;
}

static VkCommandBuffer commands() {
    VkCommandBuffer result = begin(device, VK_COMMAND_BUFFER_LEVEL_PRIMARY, nullptr);
    CHECK(result);
    return result;
}

static uint64_t run(Queue *queue, VkCommandBuffer buffer) {
    CHECK(vkEndCommandBuffer(buffer) == VK_SUCCESS);
    return submit(device, queue, {&buffer, 1}, {}, {}, {});
}

// ---- memory

static bool zeroed(const Allocation &a) {
    const char *bytes = static_cast<const char *>(a.contents);
    return std::all_of(bytes, bytes + a.bytes, [](char c) { return !c; });
}

static void smallAllocationsShareMemory() {
    const unsigned before = fake::calls[GpuMethodBoCreate];
    const Allocation a = allocation(100), b = allocation(100, Storage::Private), c = allocation(100, Storage::Cached), d = allocation(100);
    CHECK(fake::calls[GpuMethodBoCreate] == before + 2);
    CHECK(a.memory == b.memory && a.memory == d.memory && a.memory != c.memory);
    CHECK(a.contents && !b.contents && zeroed(a) && zeroed(c));
    CHECK(a.address / 64 != d.address / 64 && a.address % 64 == 0);
    CHECK(fake::find(a.address)->iova + a.offset == a.address);
    CHECK(fake::find(c.address)->flags == GpuBoCached && !fake::find(a.address)->flags);
    CHECK(allocation(100, Storage::Shared, 4096).address % 4096 == 0);
    CHECK(setPurgeable(device, a, Purgeable::Empty) == Purgeable::Keep && fake::find(a.address)->state == GpuBoKeep);
    for (const Allocation &each : {a, b, c, d})
        free(device, each);
}

static void aRangeIsReusedOnceTheGpuIsDone(Queue *queue) {
    fake::finishAtOnce(false);
    const Allocation a = allocation(1000);
    memset(a.contents, 1, a.bytes);
    VkCommandBuffer buffer = commands();
    CHECK(run(queue, buffer));
    free(device, a);
    std::vector<Allocation> others;
    for (int i = 0; i < 200; i++) {
        others.push_back(allocation(1000));
        CHECK(others.back().address + 1000 <= a.address || others.back().address >= a.address + 1000);
    }
    fake::finish(1);
    bool reused = false;
    for (int i = 0; i < 300; i++) {
        others.push_back(allocation(1000));
        reused |= others.back().address == a.address && zeroed(others.back());
    }
    CHECK(reused);

    const size_t most = fake::live();
    for (const Allocation &each : others)
        free(device, each);
    free(device, allocation(1000));
    allocation(1000);
    CHECK(fake::live() < most);                        // blocks with nothing in them go back
    recycle(device, buffer);
    fake::finishAtOnce(true);
}

static void largeAllocationsAreTheKernels(Queue *queue) {
    const Allocation a = allocation(1 << 20, Storage::Private);
    const fake::Bo *bo = fake::find(a.address);
    CHECK(bo->iova == a.address && !a.offset && !a.contents && bo->flags == GpuBoNoCpu);
    CHECK(setPurgeable(device, a, Purgeable::Volatile) == Purgeable::Keep && bo->state == GpuBoVolatile);
    CHECK(setPurgeable(device, a, Purgeable::Keep) == Purgeable::Volatile);
    CHECK(setPurgeable(device, a, Purgeable::Empty) == Purgeable::Keep);
    fake::budget = fake::liveBytes();
    for (int i = 0; i < 2; i++)                        // no memory to come back to, and no harm in asking
        CHECK(setPurgeable(device, a, Purgeable::Keep) == Purgeable::Empty && bo->state == GpuBoEmpty);
    fake::budget = UINT64_MAX;
    CHECK(setPurgeable(device, a, Purgeable::Keep) == Purgeable::Empty && setPurgeable(device, a, Purgeable::Keep) == Purgeable::Keep);

    fake::finishAtOnce(false);
    VkCommandBuffer buffer = commands();
    CHECK(run(queue, buffer));
    free(device, a);
    CHECK(bo->closed && fake::find(a.address));        // closed at once, gone once the job is done
    fake::finish(1);
    CHECK(!fake::find(a.address));
    recycle(device, buffer);
    fake::finishAtOnce(true);

    fake::budget = 0;
    Allocation none;
    CHECK(!allocate(device, 1 << 20, 16, Storage::Shared, &none));
    fake::budget = UINT64_MAX;
}

static void importsKeepTheirIdentity() {
    Allocation surface, pages;
    CHECK(!importSurface(device, 42, &surface));
    const fake::Bo *bo = fake::find(surface.address);
    CHECK(bo->source == GpuBoSurface && bo->object == 42 && surface.bytes == bo->bytes && !surface.contents);
    void *memory = aligned_alloc(16384, 32768);
    CHECK(!importPages(device, memory, 32768, &pages));
    CHECK(pages.contents == memory && fake::find(pages.address)->object == reinterpret_cast<uintptr_t>(memory));
    free(device, surface);
    free(device, pages);
    CHECK(!fake::find(surface.address) && !fake::find(pages.address));
    ::free(memory);
}

// ---- the heap

static uint64_t slotAddress(uint64_t base, uint32_t slot) { return base + slot * uint64_t(shader::heapSlotBytes); }

static const uint32_t *descriptor(uint64_t base, uint32_t slot) {
    const fake::Bo *bo = fake::find(slotAddress(base, slot));
    CHECK(bo);
    return reinterpret_cast<const uint32_t *>(bo->memory + (slotAddress(base, slot) - bo->iova));
}

static shader::SamplerState linear(float lodMax) {
    return {.minFilter = VK_FILTER_LINEAR, .magFilter = VK_FILTER_LINEAR, .maxAnisotropy = 1, .mipmapped = 1, .lodMax = lodMax};
}

static void equalSamplersShareASlot() {
    const uint32_t a = reserveSampler(device, linear(1)), b = reserveSampler(device, linear(1)), c = reserveSampler(device, linear(2));
    CHECK(a && a == b && c && a != c);
    releaseSlot(device, a);
    CHECK(reserveSampler(device, linear(1)) == a);     // the other user still has it
    releaseSlot(device, a);
    releaseSlot(device, b);
    CHECK(reserveSampler(device, linear(3)) == a);     // with no user left the slot is anyone's
    releaseSlot(device, a);
    releaseSlot(device, c);
}

static uint64_t heapBase(const fake::Job &job, uint32_t base) {
    std::vector<uint64_t> bases;
    Streams streams([](const Packet &) {});
    streams.run(job);
    return (streams.registers[base] | uint64_t(streams.registers[base + 1]) << 32) & ~63ull;
}

// ---- pictures

struct Picture {
    VkImage image;
    VkImageView view;
    Allocation memory;
};

static VkImageAspectFlags aspects(VkFormat format) {
    switch (format) {
    case VK_FORMAT_D16_UNORM: case VK_FORMAT_D32_SFLOAT: return VK_IMAGE_ASPECT_DEPTH_BIT;
    case VK_FORMAT_S8_UINT: return VK_IMAGE_ASPECT_STENCIL_BIT;
    case VK_FORMAT_D32_SFLOAT_S8_UINT: return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    default: return VK_IMAGE_ASPECT_COLOR_BIT;
    }
}

static Picture picture(uint32_t width, uint32_t height, VkFormat format = VK_FORMAT_B8G8R8A8_UNORM, bool memoryless = false,
                       VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT, const Allocation *memory = nullptr) {
    Picture p;
    const bool color = aspects(format) == VK_IMAGE_ASPECT_COLOR_BIT;
    const VkImageUsageFlags attachment = color ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT : VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    const VkImageUsageFlags usage = attachment | (memoryless ? VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT
                                                             : VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT) |
                                    (color && !memoryless ? VK_IMAGE_USAGE_STORAGE_BIT : 0);
    const VkImageCreateInfo info = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = format,
                                    .extent = {width, height, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = samples, .usage = usage};
    CHECK(vkCreateImage(device->handle, &info, nullptr, &p.image) == VK_SUCCESS);
    VkMemoryRequirements needs;
    vkGetImageMemoryRequirements(device->handle, p.image, &needs);
    p.memory = memory ? *memory : allocation(needs.size, memoryless ? Storage::Memoryless : Storage::Private, needs.alignment);
    CHECK(vkBindImageMemory(device->handle, p.image, p.memory.memory, p.memory.offset) == VK_SUCCESS);
    const VkImageViewCreateInfo view = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = p.image, .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                        .format = format, .subresourceRange = {aspects(format), 0, 1, 0, 1}};
    CHECK(vkCreateImageView(device->handle, &view, nullptr, &p.view) == VK_SUCCESS);
    return p;
}

static void destroy(const Picture &p) {
    vkDestroyImageView(device->handle, p.view, nullptr);
    vkDestroyImage(device->handle, p.image, nullptr);
    free(device, p.memory);
}

// With a format for depth or stencil: tests and writes them, and draws to nothing else.
static VkPipeline graphics(const char *fragment, bool blends = false, VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT,
                           VkFormat depth = VK_FORMAT_UNDEFINED, VkFormat stencil = VK_FORMAT_UNDEFINED) {
    ShaderCode *stages[] = {loadShader(device, code("vertex")), loadShader(device, code(fragment))};
    CHECK(stages[0] && stages[1]);
    const ShaderLink links[] = {link(stages[0]), link(stages[1])};
    const VkPipelineShaderStageCreateInfo infos[] = {
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .pNext = &links[0], .stage = VK_SHADER_STAGE_VERTEX_BIT, .pName = "main"},
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .pNext = &links[1], .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .pName = "main"}};
    const VkPipelineVertexInputStateCreateInfo input = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    const VkPipelineInputAssemblyStateCreateInfo assembly = {.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                             .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    const VkPipelineViewportStateCreateInfo viewport = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1,
                                                        .scissorCount = 1};
    const VkPipelineRasterizationStateCreateInfo raster = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .lineWidth = 1};
    const VkPipelineMultisampleStateCreateInfo multisample = {.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                                              .rasterizationSamples = samples};
    const VkPipelineColorBlendAttachmentState attachment = {
        blends, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_OP_ADD,
        VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_OP_ADD, 0xf};
    const uint32_t colors = !depth && !stencil;
    const VkPipelineColorBlendStateCreateInfo blend = {.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
                                                       .logicOp = VK_LOGIC_OP_COPY, .attachmentCount = colors, .pAttachments = &attachment};
    const VkStencilOpState replaces = {.failOp = VK_STENCIL_OP_KEEP, .passOp = VK_STENCIL_OP_REPLACE, .depthFailOp = VK_STENCIL_OP_KEEP,
                                       .compareOp = VK_COMPARE_OP_ALWAYS, .compareMask = 0xff, .writeMask = 0xff, .reference = 1};
    const VkPipelineDepthStencilStateCreateInfo tests = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, .depthTestEnable = depth != VK_FORMAT_UNDEFINED,
        .depthWriteEnable = depth != VK_FORMAT_UNDEFINED, .depthCompareOp = VK_COMPARE_OP_LESS,
        .stencilTestEnable = stencil != VK_FORMAT_UNDEFINED, .front = replaces, .back = replaces};
    const VkDynamicState states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    const VkPipelineDynamicStateCreateInfo dynamic = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2,
                                                      .pDynamicStates = states};
    const VkFormat format = VK_FORMAT_B8G8R8A8_UNORM;
    const VkPipelineRenderingCreateInfo rendering = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = colors,
                                                     .pColorAttachmentFormats = &format, .depthAttachmentFormat = depth,
                                                     .stencilAttachmentFormat = stencil};
    const VkGraphicsPipelineCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &rendering, .flags = VK_PIPELINE_CREATE_DESCRIPTOR_BUFFER_BIT_EXT,
        .stageCount = 2, .pStages = infos, .pVertexInputState = &input, .pInputAssemblyState = &assembly, .pViewportState = &viewport,
        .pRasterizationState = &raster, .pMultisampleState = &multisample, .pDepthStencilState = &tests, .pColorBlendState = &blend,
        .pDynamicState = &dynamic,
        .layout = device->layout};
    VkPipeline pipeline;
    CHECK(vkCreateGraphicsPipelines(device->handle, VK_NULL_HANDLE, 1, &info, nullptr, &pipeline) == VK_SUCCESS);
    freeShader(device, stages[0]);                     // the pipeline has its own reference
    freeShader(device, stages[1]);
    return pipeline;
}

static VkPipeline compute(const char *name) {
    ShaderCode *shader = loadShader(device, code(name));
    CHECK(shader);
    const ShaderLink chained = link(shader);
    const VkComputePipelineCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .flags = VK_PIPELINE_CREATE_DESCRIPTOR_BUFFER_BIT_EXT,
        .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .pNext = &chained, .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                  .pName = "main"},
        .layout = device->layout};
    VkPipeline pipeline;
    CHECK(vkCreateComputePipelines(device->handle, VK_NULL_HANDLE, 1, &info, nullptr, &pipeline) == VK_SUCCESS);
    freeShader(device, shader);
    return pipeline;
}

static void beginPass(VkCommandBuffer buffer, const Picture &target, VkRect2D area, VkRenderingFlags flags = 0,
                      VkAttachmentLoadOp load = VK_ATTACHMENT_LOAD_OP_LOAD, VkAttachmentStoreOp store = VK_ATTACHMENT_STORE_OP_STORE) {
    const VkRenderingAttachmentInfo color = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = target.view,
                                             .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = load, .storeOp = store};
    const VkRenderingInfo info = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .flags = flags, .renderArea = area, .layerCount = 1,
                                  .colorAttachmentCount = 1, .pColorAttachments = &color};
    vkCmdBeginRendering(buffer, &info);
}

static void draw(VkCommandBuffer buffer, VkPipeline pipeline, VkExtent2D size, uint32_t mark = 0) {
    const uint32_t constants[shader::pushConstantBytes(false) / 4] = {mark};
    const VkViewport viewport = {0, 0, float(size.width), float(size.height), 0, 1};
    const VkRect2D scissor = {{0, 0}, size};
    vkCmdBindPipeline(buffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdSetViewport(buffer, 0, 1, &viewport);
    vkCmdSetScissor(buffer, 0, 1, &scissor);
    vkCmdPushConstants(buffer, device->layout, VK_SHADER_STAGE_ALL, 0, sizeof(constants), constants);
    vkCmdDraw(buffer, 3, 1, 0, 0);
}

constexpr uint32_t graphicsHeap = REG_A7XX_SP_GFX_BINDLESS_BASE(0), computeHeap = REG_A7XX_SP_CS_BINDLESS_BASE(0);

// A shader that writes a texture not made for that writes through the slot behind the texture's own.
static void writesToATextureNotMadeForThemAreLost(Queue *queue) {
    const Picture target = picture(64, 64);
    const VkImageView view[] = {target.view};
    const uint32_t before = reserveTexture(device, 1);
    writeTexture(device, before, target.view, view);
    releaseSlot(device, before);                       // so that the next one finds a used slot
    const uint32_t readOnly = reserveTexture(device, 0), next = reserveTexture(device, 0);
    writeTexture(device, readOnly, target.view, {});
    writeTexture(device, next, target.view, {});
    VkPipeline kernel = compute("kernel");
    VkCommandBuffer buffer = commands();
    vkCmdBindPipeline(buffer, VK_PIPELINE_BIND_POINT_COMPUTE, kernel);
    dispatch(buffer, {.threadsPerThreadgroup = {32, 1, 1}, .threadgroups = {1, 1, 1}});
    CHECK(run(queue, buffer));
    const uint64_t base = heapBase(fake::jobs.back(), computeHeap);
    CHECK(*descriptor(base, readOnly) && *descriptor(base, next));
    CHECK(shader::writableSlot(readOnly) != next && !*descriptor(base, shader::writableSlot(readOnly)));
    recycle(device, buffer);
    releaseSlot(device, readOnly);
    releaseSlot(device, next);
    vkDestroyPipeline(device->handle, kernel, nullptr);
    destroy(target);
}

static void theHeapMovesUnderCommandsBeingRecorded(Queue *queue) {
    const Picture target = picture(64, 64);
    VkPipeline pipeline = graphics("fragment0"), kernel = compute("kernel");
    VkCommandBuffer first = commands();
    CHECK(run(queue, first));
    recycle(device, first);

    fake::finishAtOnce(false);
    const VkImageView levels[] = {target.view, target.view};
    const uint32_t before = reserveTexture(device, 2);
    writeTexture(device, before, target.view, levels);
    const VkFormat format = VK_FORMAT_B8G8R8A8_UNORM;
    const VkCommandBufferInheritanceRenderingInfo inherited = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_RENDERING_INFO, .colorAttachmentCount = 1, .pColorAttachmentFormats = &format,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    const VkCommandBufferInheritanceInfo inheritance = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO, .pNext = &inherited};
    VkCommandBuffer child = begin(device, VK_COMMAND_BUFFER_LEVEL_SECONDARY, &inheritance);
    draw(child, pipeline, {64, 64});
    CHECK(vkEndCommandBuffer(child) == VK_SUCCESS);

    std::vector<uint32_t> slots;
    auto fill = [&](size_t count) {
        while (slots.size() < count) {
            slots.push_back(reserveTexture(device, 1));
            CHECK(slots.back());
        }
    };
    fill(2000);
    VkCommandBuffer buffer = commands();
    beginPass(buffer, target, {{0, 0}, {64, 64}}, VK_RENDERING_CONTENTS_SECONDARY_COMMAND_BUFFERS_BIT);
    vkCmdExecuteCommands(buffer, 1, &child);
    vkCmdEndRendering(buffer);
    vkCmdBindPipeline(buffer, VK_PIPELINE_BIND_POINT_COMPUTE, kernel);
    dispatch(buffer, {.threadsPerThreadgroup = {32, 1, 1}, .threadgroups = {1, 1, 1}});

    fill(9000);
    const uint32_t after = slots.back();
    writeTexture(device, after, target.view, {levels, 1});
    CHECK(run(queue, buffer));
    const uint64_t base = heapBase(fake::jobs.back(), graphicsHeap);
    CHECK(base == heapBase(fake::jobs.back(), computeHeap));
    // What was written before the heap moved and what was written after are both where the job looks.
    CHECK(!memcmp(descriptor(base, before), descriptor(base, after), 2 * shader::heapSlotBytes) && *descriptor(base, before));
    CHECK(*descriptor(base, shader::writableSlot(before)) && *descriptor(base, shader::writableSlot(before, 1)));
    for (uint32_t level = 0; level < maxLevels; level++)
        CHECK(!*descriptor(base, 0) && !*descriptor(base, shader::writableSlot(0, level)));

    releaseSlot(device, before);
    CHECK(reserveTexture(device, 2) != before);        // the job may still read it
    fake::finish(1);
    CHECK(reserveTexture(device, 1) != before && reserveTexture(device, 0) != before);     // of another size
    CHECK(reserveTexture(device, 2) == before);
    recycle(device, buffer);
    recycle(device, child);
    fake::finishAtOnce(true);
    vkDestroyPipeline(device->handle, pipeline, nullptr);
    vkDestroyPipeline(device->handle, kernel, nullptr);
    destroy(target);
}

// ---- drawing

struct Seen {
    std::vector<uint32_t> primMode;                    // GRAS_SC_CNTL.SINGLE_PRIM_MODE at each draw
    unsigned sysmemOnly = 0, tiles = 0, draws = 0;
};

static Seen look(const fake::Job &job) {
    Seen seen;
    Streams streams([&](const Packet &packet) {
        if (packet.opcode == CP_DRAW_INDX_OFFSET || packet.opcode == CP_DRAW_AUTO) {
            seen.draws++;
            const auto at = packet.registers.find(REG_A8XX_GRAS_SC_CNTL);
            seen.primMode.push_back(at == packet.registers.end() ? ~0u : (at->second & A8XX_GRAS_SC_CNTL_SINGLE_PRIM_MODE__MASK) >>
                                                                             A8XX_GRAS_SC_CNTL_SINGLE_PRIM_MODE__SHIFT);
        } else if (packet.opcode == CP_COND_REG_EXEC && (packet.payload[0] & CP_COND_REG_EXEC_0_SYSMEM) &&
                   !(packet.payload[0] & CP_COND_REG_EXEC_0_GMEM)) {
            seen.sysmemOnly++;
        } else if (packet.opcode == CP_SET_MARKER && (packet.payload[0] & A8XX_CP_SET_MARKER_0_MODE__MASK) == RM6_BIN_RENDER_START) {
            seen.tiles++;
        }
    });
    streams.run(job);
    return seen;
}

static void onlyShadersThatReadAttachmentsPayForOrder(Queue *queue) {
    const Picture target = picture(1024, 1024);
    VkPipeline plain = graphics("fragment0", true), fetches = graphics("fetch");
    auto pass = [&](VkPipeline pipeline) {
        VkCommandBuffer buffer = commands();
        beginPass(buffer, target, {{0, 0}, {1024, 1024}});
        for (uint32_t i = 0; i < 3; i++)
            draw(buffer, pipeline, {1024, 1024}, i);
        vkCmdEndRendering(buffer);
        CHECK(run(queue, buffer));
        const Seen seen = look(fake::jobs.back());
        recycle(device, buffer);
        return seen;
    };
    const Seen a = pass(plain), b = pass(fetches);
    CHECK(a.draws && b.draws);
    CHECK(std::all_of(a.primMode.begin(), a.primMode.end(), [](uint32_t mode) { return mode == NO_FLUSH; }));
    CHECK(std::any_of(b.primMode.begin(), b.primMode.end(), [](uint32_t mode) { return mode == FLUSH_PER_OVERLAP; }));
    CHECK(!a.sysmemOnly && b.sysmemOnly >= b.draws);
    vkDestroyPipeline(device->handle, plain, nullptr);
    vkDestroyPipeline(device->handle, fetches, nullptr);
    destroy(target);
}

// What the hardware is told at each draw of a pass: its registers and the packet.
struct DrawSeen {
    std::map<uint32_t, uint32_t> registers;
    std::vector<uint32_t> packet;
    bool operator==(const DrawSeen &) const = default;
};
static std::vector<DrawSeen> drawsOf(const fake::Job &job) {
    std::vector<DrawSeen> draws;
    Streams streams([&](const Packet &packet) {
        if (packet.opcode == CP_DRAW_INDX_OFFSET) draws.push_back({packet.registers, packet.payload});
    });
    streams.run(job);
    return draws;
}

static void drawsFromMemoryAreLikeOthers(Queue *queue) {
    const Picture target = picture(1024, 1024);
    VkPipeline pipeline = graphics("fragment0");
    const shader::DrawCommands commandsOf = shader::DrawCommands::make(6, false, 3, 2), inheriting = shader::DrawCommands::make(6, true, 3, 2);
    CHECK(commandsOf.stride == 192 && inheriting.stride == 88 && !inheriting.draw);
    const Allocation memory = allocation(8192, Storage::Shared, 256), vertices = allocation(4096);
    const Allocation scratch = allocation(rangeScratchBytes), range = allocation(8);

    // Each of these is drawn both ways. The index buffer is bound as large as the draw.
    const CommandDraw wanted[] = {{0, 5, 2, 7, 3}, {4, 9, 1, uint32_t(-2), 1, 2, vertices.address + 64}, {2, 6, 1, 0, 0, 4, vertices.address + 128}, {3, 12, 4, 1, 0, 4, vertices.address}};
    const auto pass = [&](auto body) {
        VkCommandBuffer buffer = commands();
        beginPass(buffer, target, {{0, 0}, {1024, 1024}});
        const Memory bound[] = {{vertices.address + 256, 3840}, {vertices.address + 512, 3584}, {vertices.address + 768, 3328}};
        bindVertexBuffers(buffer, 0, bound, nullptr);
        draw(buffer, pipeline, {1024, 1024}, 1);
        body(buffer);
        draw(buffer, pipeline, {1024, 1024}, 1);
        vkCmdEndRendering(buffer);
        CHECK(run(queue, buffer));
        std::vector<DrawSeen> draws = drawsOf(fake::jobs.back());
        recycle(device, buffer);
        return draws;
    };
    const std::vector<DrawSeen> plain = pass([&](VkCommandBuffer buffer) {
        for (const CommandDraw &one : wanted) {
            if (!one.indexBytes) {
                vkCmdDraw(buffer, one.count, one.instances, one.baseVertex, one.baseInstance);
                continue;
            }
            bindIndices(buffer, {one.indices, one.count * one.indexBytes}, one.indexBytes == 2 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32);
            vkCmdDrawIndexed(buffer, one.count, one.instances, 0, int32_t(one.baseVertex), one.baseInstance);
        }
    });
    CHECK(plain.size() % 6 == 0 && plain.size());

    const auto fill = [&](const shader::DrawCommands &layout) {
        clear(layout, memory.contents, memory.address);
        for (uint32_t i = 0; i < 4; i++) {
            void *command = static_cast<char *>(memory.contents) + sizeof layout + (i + 1) * layout.stride;
            if (layout.vertexBuffers) {
                for (uint32_t n = 0; n < 3; n++) setVertexBuffer(command, n, vertices.address + 256 * (n + 1));
                setFragmentBuffer(layout, command, 1, 0x123456789a00);
            }
            setDraw(layout, command, &wanted[i]);
        }
    };
    // Except for what a command has of its own, which is looked at below: the topology, the size of a vertex buffer and more push constants.
    // Like an indirect draw it also drops the numbers that an earlier draw would have the vertex function told.
    const auto alike = [&](DrawSeen a, DrawSeen b, bool indexed, uint32_t type) {
        std::vector<uint32_t> own = {REG_A8XX_PC_RESTART_INDEX, REG_A8XX_SP_UPDATE_CNTL};
        for (uint32_t i = 4; i < 10; i++) own.push_back(REG_A8XX_SP_SHARED_CONSTANT_GFX(i));
        for (uint32_t i = 0; i < 3; i++) own.push_back(REG_A6XX_VFD_VERTEX_BUFFER_SIZE(i));
        for (uint32_t at : own) {
            a.registers.erase(at);
            b.registers.erase(at);
        }
        if (indexed) b.registers[REG_A8XX_PC_CNTL] = b.registers[REG_A8XX_VPC_PC_CNTL] = 0;
        const uint32_t kept = CP_DRAW_INDX_OFFSET_0_PRIM_TYPE__MASK | (indexed ? 0 : CP_DRAW_INDX_OFFSET_0_INDEX_SIZE__MASK);
        a.packet[0] = (a.packet[0] & ~kept) | (b.packet[0] & kept);
        for (const auto &[at, value] : a.registers)
            if (!b.registers.contains(at) || b.registers[at] != value) fprintf(stderr, "draw of type %u: register %#x is %#x, not %#x\n", type, at, b.registers[at], value);
        for (size_t i = 0; i < a.packet.size() && i < b.packet.size(); i++)
            if (a.packet[i] != b.packet[i]) fprintf(stderr, "draw of type %u: word %zu is %#x, not %#x\n", type, i, b.packet[i], a.packet[i]);
        return a == b;
    };
    for (const auto &layout : {commandsOf, inheriting}) {
        fill(layout);
        const uint32_t ranges[][2] = {{0, 6}, {1, 4}, {3, 2}, {1, 0}};
        for (const auto &some : ranges) {
            const std::vector<DrawSeen> seen = pass([&](VkCommandBuffer buffer) {
                if (!some[0]) return adreno::draw(buffer, memory.address, layout.stride, 0, 6);
                memcpy(range.contents, some, sizeof some);
                memset(scratch.contents, 0, rangeScratchBytes);
                adreno::draw(buffer, memory.address, layout.stride, range.address, {scratch.contents, scratch.address});
            });
            const size_t skipped = some[0] ? some[0] - 1 : 0, each = std::min(some[1], 4u) + 2;
            CHECK(seen.size() == plain.size() / 6 * each);
            for (size_t i = 0; i < seen.size(); i++) {
                if (i % each == 0 || i % each + 1 == each) {
                    CHECK(alike(plain[i / each * 6 + (i % each ? 5 : 0)], seen[i], false, 3));
                    continue;
                }
                const size_t draw = i % each + skipped;
                const CommandDraw &one = wanted[draw - 1];
                CHECK(alike(plain[i / each * 6 + draw], seen[i], one.indexBytes, one.type));
                auto registers = seen[i].registers;
                const auto constant = [&](uint32_t n) { return registers[REG_A8XX_SP_SHARED_CONSTANT_GFX(n)] | uint64_t(registers[REG_A8XX_SP_SHARED_CONSTANT_GFX(n + 1)]) << 32; };
                CHECK(constant(8) == (one.baseVertex | uint64_t(one.baseInstance) << 32));
                CHECK(((seen[i].packet[0] & CP_DRAW_INDX_OFFSET_0_PRIM_TYPE__MASK) == std::array{DI_PT_POINTLIST, DI_PT_LINELIST, DI_PT_LINESTRIP, DI_PT_TRILIST, DI_PT_TRISTRIP}[one.type]));
                CHECK(registers[REG_A8XX_PC_CNTL] == (one.indexBytes && (one.type == 2 || one.type == 4)) && registers[REG_A8XX_PC_CNTL] == registers[REG_A8XX_VPC_PC_CNTL]);
                CHECK(!one.indexBytes || registers[REG_A8XX_PC_RESTART_INDEX] == (one.indexBytes == 2 ? 0xffff : ~0u));
                if (!layout.vertexBuffers) continue;
                const uint64_t command = memory.address + sizeof layout + draw * layout.stride;
                CHECK(constant(4) == command + layout.fragmentTable && constant(6) == command + layout.vertexTable);
                const uint64_t *table = reinterpret_cast<const uint64_t *>(fake::find(command)->memory + (constant(4) - fake::find(command)->iova));
                CHECK(!table[0] && table[2] == 0x123456789a00);
            }
        }
    }
    for (const Allocation &each : {memory, vertices, scratch, range}) free(device, each);
    vkDestroyPipeline(device->handle, pipeline, nullptr);
    destroy(target);
}

// Whichever allocation the kernel refuses, the work it was for fails by itself, and nothing after that.
static void anyAllocationMayBeRefused(Queue *queue) {
    const Picture tiled = picture(3392, 2400, VK_FORMAT_B8G8R8A8_UNORM, true, VK_SAMPLE_COUNT_4_BIT), tuned = picture(1024, 1024);
    VkPipeline plain = graphics("fragment0", true), multisampled = graphics("fragment0", false, VK_SAMPLE_COUNT_4_BIT), kernel = compute("kernel");
    const VkFormat format = VK_FORMAT_B8G8R8A8_UNORM;
    const VkCommandBufferInheritanceRenderingInfo inherited = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_RENDERING_INFO, .colorAttachmentCount = 1, .pColorAttachmentFormats = &format,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    const VkCommandBufferInheritanceInfo inheritance = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO, .pNext = &inherited};
    std::vector<VkCommandBuffer> used;                 // kept, so that each round needs memory of its own
    bool accepted = false;
    unsigned refused = 0;
    for (uint64_t room = 0; !accepted; room += 16384, refused += !accepted) {
        fake::budget = fake::liveBytes() + room;
        VkCommandBuffer child = begin(device, VK_COMMAND_BUFFER_LEVEL_SECONDARY, &inheritance), buffer = commands();
        for (uint32_t i = 0; i < 3; i++)
            draw(child, plain, {1024, 1024}, i);
        const bool drawn = vkEndCommandBuffer(child) == VK_SUCCESS;
        if (drawn) {
            beginPass(buffer, tuned, {{0, 0}, {1024, 1024}}, VK_RENDERING_CONTENTS_SECONDARY_COMMAND_BUFFERS_BIT);
            vkCmdExecuteCommands(buffer, 1, &child);
            vkCmdEndRendering(buffer);
        }
        beginPass(buffer, tiled, {{0, 0}, {3392, 2400}}, 0, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_DONT_CARE);
        draw(buffer, multisampled, {3392, 2400});
        vkCmdEndRendering(buffer);
        vkCmdBindPipeline(buffer, VK_PIPELINE_BIND_POINT_COMPUTE, kernel);
        dispatch(buffer, {.threadsPerThreadgroup = {32, 1, 1}, .threadgroups = {1, 1, 1}});
        accepted = vkEndCommandBuffer(buffer) == VK_SUCCESS && drawn && submit(device, queue, {&buffer, 1}, {}, {}, {});
        used.insert(used.end(), {child, buffer});
    }
    CHECK(refused > 5 && look(fake::jobs.back()).draws >= 4);
    fake::budget = UINT64_MAX;
    for (VkCommandBuffer buffer : used)
        recycle(device, buffer);
    VkCommandBuffer again = commands();                // one of those that failed
    CHECK(run(queue, again));
    recycle(device, again);
    for (VkPipeline pipeline : {plain, multisampled, kernel})
        vkDestroyPipeline(device->handle, pipeline, nullptr);
    destroy(tiled);
    destroy(tuned);
}

static void memorylessPicturesTakeNoMemory(Queue *queue) {
    const Picture target = picture(1024, 1024, VK_FORMAT_B8G8R8A8_UNORM, true, VK_SAMPLE_COUNT_4_BIT);
    CHECK(fake::find(target.memory.address)->state == GpuBoEmpty && !target.memory.contents);
    VkPipeline pipeline = graphics("fragment0", false, VK_SAMPLE_COUNT_4_BIT);
    VkCommandBuffer buffer = commands();
    beginPass(buffer, target, {{0, 0}, {1024, 1024}}, 0, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_DONT_CARE);
    draw(buffer, pipeline, {1024, 1024});
    vkCmdEndRendering(buffer);
    CHECK(run(queue, buffer));
    CHECK(look(fake::jobs.back()).tiles && fake::find(target.memory.address)->state == GpuBoEmpty);
    recycle(device, buffer);
    vkDestroyPipeline(device->handle, pipeline, nullptr);
    destroy(target);
    CHECK(!fake::find(target.memory.address));
}

static void memorylessMemoryGetsItsPagesOnce(Queue *queue) {
    // Two pictures in the same memory, each in a pass that stores it.
    const Picture first = picture(256, 256, VK_FORMAT_B8G8R8A8_UNORM, true);
    const Picture second = picture(256, 256, VK_FORMAT_B8G8R8A8_UNORM, true, VK_SAMPLE_COUNT_1_BIT, &first.memory);
    const unsigned before = fake::calls[GpuMethodBoState];
    for (const Picture &target : {first, second}) {
        VkCommandBuffer buffer = commands();
        beginPass(buffer, target, {{0, 0}, {256, 256}}, 0, VK_ATTACHMENT_LOAD_OP_CLEAR);
        vkCmdEndRendering(buffer);
        CHECK(run(queue, buffer));
        recycle(device, buffer);
        CHECK(fake::find(first.memory.address)->state == GpuBoKeep && fake::calls[GpuMethodBoState] == before + 1);
    }
    vkDestroyImageView(device->handle, second.view, nullptr);
    vkDestroyImage(device->handle, second.image, nullptr);
    destroy(first);
}

// What a pass drew can be read back as a texture, anywhere in it, only outside of tile memory. A barrier in front of the fragment
// functions alone does not tell; one in front of the vertex functions too does, see textureBarrier.
static void aBarrierForVertexFunctionsLeavesTileMemory(Queue *queue) {
    const Picture target = picture(1024, 1024, VK_FORMAT_B8G8R8A8_UNORM, true, VK_SAMPLE_COUNT_4_BIT);
    VkPipeline pipeline = graphics("fragment0", false, VK_SAMPLE_COUNT_4_BIT);
    auto tiles = [&](VkPipelineStageFlags2 readers) {
        VkCommandBuffer buffer = commands();
        beginPass(buffer, target, {{0, 0}, {1024, 1024}}, 0, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_DONT_CARE);
        draw(buffer, pipeline, {1024, 1024});
        const VkMemoryBarrier2 written = {
            .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, .srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
            .srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, .dstStageMask = readers, .dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT};
        const VkDependencyInfo barrier = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT,
                                          .memoryBarrierCount = 1, .pMemoryBarriers = &written};
        vkCmdPipelineBarrier2(buffer, &barrier);
        draw(buffer, pipeline, {1024, 1024});
        vkCmdEndRendering(buffer);
        CHECK(run(queue, buffer));
        recycle(device, buffer);
        return look(fake::jobs.back()).tiles;
    };
    CHECK(tiles(VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT));
    CHECK(!tiles(VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_PRE_RASTERIZATION_SHADERS_BIT));
    vkDestroyPipeline(device->handle, pipeline, nullptr);
    destroy(target);
}

static void onlyTilesOfTheRenderAreaAreDrawn(Queue *queue) {
    const Picture target = picture(3392, 2400, VK_FORMAT_B8G8R8A8_UNORM, true, VK_SAMPLE_COUNT_4_BIT);
    VkPipeline pipeline = graphics("fragment0", false, VK_SAMPLE_COUNT_4_BIT);
    auto tiles = [&](VkRect2D area) {
        VkCommandBuffer buffer = commands();
        beginPass(buffer, target, area, 0, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_DONT_CARE);
        draw(buffer, pipeline, {3392, 2400});
        vkCmdEndRendering(buffer);
        CHECK(run(queue, buffer));
        recycle(device, buffer);
        return look(fake::jobs.back()).tiles;
    };
    const unsigned all = tiles({{0, 0}, {3392, 2400}}), corner = tiles({{3000, 2000}, {100, 100}});
    CHECK(all > 2 && corner && corner <= all / 2);
    vkDestroyPipeline(device->handle, pipeline, nullptr);
    destroy(target);
}

// ---- depth and stencil

// Both of them, in one picture or in two, and a letter for the plane of each.
struct DepthStencil {
    struct Plane {
        char letter;
        uint64_t first, bytes;
    };
    Picture depth, stencil;                            // the same one for a format that has both
    VkFormat formats[2];                               // VK_FORMAT_UNDEFINED: not there
    std::vector<Plane> planes;
};

static DepthStencil depthStencil(VkExtent2D size, VkFormat depth, VkFormat stencil, VkSampleCountFlagBits samples, const char *letters) {
    DepthStencil made = {.formats = {depth, stencil}};
    if (depth) made.depth = picture(size.width, size.height, depth, false, samples);
    if (stencil) made.stencil = depth == stencil ? made.depth : picture(size.width, size.height, stencil, false, samples);
    const auto name = [&](char letter, const Picture &of, VkImageAspectFlags aspect) {
        if (!of.image) return;
        const VkImageSubresource subresource = {.aspectMask = aspect};
        VkSubresourceLayout layout;
        vkGetImageSubresourceLayout(device->handle, of.image, &subresource, &layout);
        made.planes.push_back({letter, of.memory.address + layout.offset, layout.size});
    };
    name(letters[0], made.depth, VK_IMAGE_ASPECT_DEPTH_BIT);
    name(letters[1], made.stencil, VK_IMAGE_ASPECT_STENCIL_BIT);
    return made;
}

static void destroy(const DepthStencil &both) {
    if (both.formats[0]) destroy(both.depth);
    if (both.formats[1] && both.formats[1] != both.formats[0]) destroy(both.stencil);
}

struct Actions {
    VkAttachmentLoadOp load = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    VkAttachmentStoreOp store = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    bool resolves = false;
};

// Everything that moves depth or stencil in a pass with one draw, a line for each and in order. An address is the letter of the plane it is in
// and how far, an offset in tile memory follows an @, and the numbers are what else tells the GPU how to go about it.
static std::string moves(Queue *queue, VkPipeline pipeline, const DepthStencil &target, const DepthStencil &resolved, VkExtent2D size,
                         VkSampleCountFlagBits samples, Actions depth, Actions stencil) {
    const auto attachment = [](const Picture &picture, const Picture &target, Actions actions, VkClearDepthStencilValue clear) {
        VkRenderingAttachmentInfo info = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = picture.view,
                                          .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = actions.load, .storeOp = actions.store,
                                          .clearValue = {.depthStencil = clear}};
        if (actions.resolves) {
            info.resolveMode = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;
            info.resolveImageView = target.view;
            info.resolveImageLayout = VK_IMAGE_LAYOUT_GENERAL;
        }
        return info;
    };
    const VkCommandBufferInheritanceRenderingInfo inherited = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_RENDERING_INFO, .depthAttachmentFormat = target.formats[0],
        .stencilAttachmentFormat = target.formats[1], .rasterizationSamples = samples};
    const VkCommandBufferInheritanceInfo inheritance = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO, .pNext = &inherited};
    VkCommandBuffer child = begin(device, VK_COMMAND_BUFFER_LEVEL_SECONDARY, &inheritance);
    draw(child, pipeline, size);
    CHECK(vkEndCommandBuffer(child) == VK_SUCCESS);

    const VkRenderingAttachmentInfo infos[] = {attachment(target.depth, resolved.depth, depth, {.depth = 0.75f}),
                                               attachment(target.stencil, resolved.stencil, stencil, {.stencil = 5})};
    const VkRenderingInfo info = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .flags = VK_RENDERING_CONTENTS_SECONDARY_COMMAND_BUFFERS_BIT,
                                  .renderArea = {{0, 0}, size}, .layerCount = 1, .pDepthAttachment = target.formats[0] ? &infos[0] : nullptr,
                                  .pStencilAttachment = target.formats[1] ? &infos[1] : nullptr};
    VkCommandBuffer buffer = commands();
    vkCmdBeginRendering(buffer, &info);
    vkCmdExecuteCommands(buffer, 1, &child);
    vkCmdEndRendering(buffer);
    CHECK(run(queue, buffer));

    std::string seen;
    Streams streams([&](const Packet &packet) {
        const auto word = [&](uint32_t reg) { return packet.registers.count(reg) ? packet.registers.at(reg) : 0; };
        const auto line = [&](const char *what, std::initializer_list<uint32_t> registers, uint32_t address, uint32_t tileMemory = 0) {
            seen += what;
            for (uint32_t reg : registers) seen += " " + std::to_string(word(reg));
            if (tileMemory) seen += " @" + std::to_string(word(tileMemory));
            const uint64_t at = word(address) | uint64_t(word(address + 1)) << 32;
            for (const auto &planes : {target.planes, resolved.planes})
                for (const auto &[letter, first, bytes] : planes)
                    if (address && at >= first && at < first + bytes) seen += std::string(" ") + letter + "+" + std::to_string(at - first);
            seen += "\n";
        };
        if (packet.opcode == CP_DRAW_INDX_OFFSET || packet.opcode == CP_DRAW_AUTO) {
            line("draw", {REG_A6XX_RB_DEPTH_CNTL, REG_A6XX_RB_STENCIL_CNTL, REG_A6XX_RB_DEPTH_PLANE_CNTL, REG_A8XX_GRAS_LRZ_CNTL}, 0);
            line("depth", {REG_A7XX_RB_DEPTH_BUFFER_INFO, REG_A6XX_RB_DEPTH_BUFFER_PITCH}, REG_A6XX_RB_DEPTH_BUFFER_BASE,
                 REG_A6XX_RB_DEPTH_GMEM_BASE);
            line("stencil", {REG_A7XX_RB_STENCIL_BUFFER_INFO, REG_A6XX_RB_STENCIL_BUFFER_PITCH}, REG_A6XX_RB_STENCIL_BUFFER_BASE,
                 REG_A6XX_RB_STENCIL_GMEM_BASE);
            line("color", {REG_A6XX_RB_MRT(0) + 2, REG_A6XX_RB_MRT_PITCH(0)}, REG_A6XX_RB_MRT_BASE(0));      // to clear or to copy
        } else if (packet.opcode == CP_EVENT_WRITE7 && (packet.payload[0] & CP_EVENT_WRITE7_0_EVENT__MASK) == CCU_RESOLVE) {
            const uint32_t type = word(REG_A6XX_RB_RESOLVE_OPERATION) & A6XX_RB_RESOLVE_OPERATION_TYPE__MASK;
            const bool clears = type == BLIT_EVENT_CLEAR || type == BLIT_EVENT_STORE_AND_CLEAR;
            line("tile memory", {REG_A6XX_RB_RESOLVE_OPERATION, clears ? REG_A6XX_RB_RESOLVE_CLEAR_COLOR_DW0 : 0,
                                 REG_A6XX_RB_RESOLVE_GMEM_BUFFER_INFO, REG_A6XX_RB_RESOLVE_SYSTEM_BUFFER_INFO,
                                 REG_A6XX_RB_RESOLVE_SYSTEM_BUFFER_PITCH},
                 REG_A6XX_RB_RESOLVE_SYSTEM_BUFFER_BASE, REG_A6XX_RB_RESOLVE_GMEM_BUFFER_BASE);
        } else if (packet.opcode == CP_BLIT) {
            line("from", {REG_A7XX_TPL1_A2D_SRC_TEXTURE_INFO, REG_A7XX_TPL1_A2D_SRC_TEXTURE_PITCH}, REG_A8XX_TPL1_A2D_SRC_TEXTURE_BASE);
            const bool clears = word(REG_A6XX_RB_A2D_BLT_CNTL) & A6XX_RB_A2D_BLT_CNTL_SOLID_COLOR;
            line("to", {REG_A6XX_RB_A2D_DEST_BUFFER_INFO, REG_A6XX_RB_A2D_DEST_BUFFER_PITCH, clears ? REG_A6XX_RB_A2D_CLEAR_COLOR_DW0 : 0},
                 REG_A6XX_RB_A2D_DEST_BUFFER_BASE);
        }
    });
    streams.run(fake::jobs.back());
    recycle(device, buffer);
    recycle(device, child);
    return seen;
}

// The different lines about a plane, wherever in tile memory it is.
static std::set<std::string> about(char letter, const std::string &seen) {
    std::set<std::string> found;
    std::istringstream lines(seen);
    for (std::string line; std::getline(lines, line);)
        if (line.find(std::string(" ") + letter + "+") != std::string::npos) found.insert(std::regex_replace(line, std::regex(" @[0-9]+"), ""));
    return found;
}

constexpr uint64_t tileMemory = TU_DEBUG_GMEM, exactly = TU_DEBUG_GMEM | TU_DEBUG_UNALIGNED_STORE, noTileMemory = TU_DEBUG_SYSMEM;

// The commands for two pictures are those for one that has both, but for the addresses.
static void depthAndStencilMayBeTwoPictures(Queue *queue) {
    constexpr VkFormat D32 = VK_FORMAT_D32_SFLOAT, S8 = VK_FORMAT_S8_UINT, D32S8 = VK_FORMAT_D32_SFLOAT_S8_UINT;
    constexpr VkExtent2D size = {1000, 700};
    const VkAttachmentLoadOp loads[] = {VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_DONT_CARE};
    const VkAttachmentStoreOp stores[] = {VK_ATTACHMENT_STORE_OP_STORE, VK_ATTACHMENT_STORE_OP_DONT_CARE};
    for (const VkSampleCountFlagBits samples : {VK_SAMPLE_COUNT_1_BIT, VK_SAMPLE_COUNT_4_BIT}) {
        VkPipeline draws = graphics("fragment0", false, samples, D32S8, D32S8), drawsToTwo = graphics("fragment0", false, samples, D32, S8);
        const DepthStencil one = depthStencil(size, D32S8, D32S8, samples, "ds"), two = depthStencil(size, D32, S8, samples, "ds");
        const DepthStencil other = depthStencil(size, D32S8, D32S8, samples, "xs");
        DepthStencil mixed = one;                      // the depth of one and the stencil of the other
        mixed.stencil = other.stencil;
        mixed.planes[1] = other.planes[1];
        const DepthStencil resolvedOne = depthStencil(size, D32S8, D32S8, VK_SAMPLE_COUNT_1_BIT, "DS");
        const DepthStencil resolvedTwo = depthStencil(size, D32, S8, VK_SAMPLE_COUNT_1_BIT, "DS");
        for (const uint64_t mode : {tileMemory, exactly, noTileMemory})
            for (unsigned each = 0; each < 36 * (samples > 1 ? 4 : 1); each++) {
                const Actions depth = {loads[each % 3], stores[each / 3 % 2], each / 36 % 2 == 1};
                const Actions stencil = {loads[each / 6 % 3], stores[each / 18 % 2], each / 72 == 1};
                tu_env.debug = mode;
                const std::string expected = moves(queue, draws, one, resolvedOne, size, samples, depth, stencil);
                CHECK(!about('d', expected).empty() && !about('s', expected).empty());
                CHECK(about('D', expected).empty() != depth.resolves && about('S', expected).empty() != stencil.resolves);
                CHECK(moves(queue, drawsToTwo, two, resolvedTwo, size, samples, depth, stencil) == expected);
                CHECK(moves(queue, draws, mixed, resolvedTwo, size, samples, depth, stencil) == expected);
            }
        for (const DepthStencil &each : {one, two, other, resolvedOne, resolvedTwo}) destroy(each);
        vkDestroyPipeline(device->handle, draws, nullptr);
        vkDestroyPipeline(device->handle, drawsToTwo, nullptr);
    }
    tu_env.debug = 0;
}

// The edge of the smaller one is not that of the other, where a move of whole blocks would go too far.
static void aLargerStencilKeepsItsEdges(Queue *queue) {
    constexpr VkFormat D32 = VK_FORMAT_D32_SFLOAT, S8 = VK_FORMAT_S8_UINT;
    constexpr VkExtent2D size = {1000, 700};
    VkPipeline draws = graphics("fragment0", false, VK_SAMPLE_COUNT_1_BIT, D32, S8);
    const Actions stored = {VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_STORE};
    tu_env.debug = tileMemory;
    for (const bool larger : {false, true}) {
        DepthStencil target = depthStencil(size, D32, VK_FORMAT_UNDEFINED, VK_SAMPLE_COUNT_1_BIT, "ds");
        const DepthStencil stencil = depthStencil(larger ? VkExtent2D{1024, 1024} : size, VK_FORMAT_UNDEFINED, S8, VK_SAMPLE_COUNT_1_BIT, "ds");
        target.stencil = stencil.stencil;
        target.formats[1] = S8;
        target.planes.push_back(stencil.planes[0]);
        bool blocks = false;
        for (const std::string &line : about('s', moves(queue, draws, target, {}, size, VK_SAMPLE_COUNT_1_BIT, stored, stored)))
            blocks |= line.starts_with("tile memory");
        CHECK(blocks == !larger);
        destroy(target);
    }
    tu_env.debug = 0;
    vkDestroyPipeline(device->handle, draws, nullptr);
}

static void memorylessStencilTakesNoMemory(Queue *queue) {
    constexpr VkFormat D32 = VK_FORMAT_D32_SFLOAT, S8 = VK_FORMAT_S8_UINT;
    VkPipeline draws = graphics("fragment0", false, VK_SAMPLE_COUNT_4_BIT, D32, S8);
    const Actions cleared = {VK_ATTACHMENT_LOAD_OP_CLEAR};
    DepthStencil target = {.formats = {D32, S8}};
    target.depth = picture(1024, 1024, D32, true, VK_SAMPLE_COUNT_4_BIT);
    target.stencil = picture(1024, 1024, S8, true, VK_SAMPLE_COUNT_4_BIT);
    for (const bool tiles : {true, false}) {
        tu_env.debug = tiles ? tileMemory : noTileMemory;
        moves(queue, draws, target, {}, {1024, 1024}, VK_SAMPLE_COUNT_4_BIT, cleared, cleared);
        CHECK(fake::find(target.stencil.memory.address)->state == (tiles ? GpuBoEmpty : GpuBoKeep));
    }
    CHECK(fake::find(target.depth.memory.address)->state == GpuBoKeep);
    tu_env.debug = 0;
    destroy(target);
    vkDestroyPipeline(device->handle, draws, nullptr);
}

// A picture of WIDTH x HEIGHT in the compression that the display reads too, as Texture.mm makes them: over a surface when LAYOUT places it
// there.
static VkImage compressedImage(uint32_t width, uint32_t height, const VkSubresourceLayout *layout) {
    const VkImageDrmFormatModifierExplicitCreateInfoEXT placed = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT, .drmFormatModifier = 5ull << 56 | 1,
        .drmFormatModifierPlaneCount = 1, .pPlaneLayouts = layout};
    const VkFormat twins[] = {VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_B8G8R8A8_SRGB};
    const VkImageFormatListCreateInfo list = {.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO, .pNext = layout ? &placed : nullptr,
                                              .viewFormatCount = 2, .pViewFormats = twins};
    const VkImageCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .pNext = &list, .flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT,
        .imageType = VK_IMAGE_TYPE_2D, .format = twins[0], .extent = {width, height, 1}, .mipLevels = 1, .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = layout ? VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT : VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                 VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
    VkImage image;
    CHECK(vkCreateImage(device->handle, &info, nullptr, &image) == VK_SUCCESS);
    return image;
}

static SurfacePixels compressedPixels(uint64_t offset, uint32_t width, uint32_t height, uint64_t surfaceBytes) {
    const SurfacePixels pixels = surfacePixels({.offset = offset, .width = width, .height = height, .bytesPerElement = 1024, .elementPixels = 256,
                                                .compressionType = SurfaceCompressionUniversal, .planes = 1, .surfaceBytes = surfaceBytes});
    CHECK(pixels.flagsBytesPerRow);
    return pixels;
}

static void aCompressedSurfaceIsDrawnAsTheDisplayReadsIt(Queue *queue) {
    // gop-shot lays the display's bytes under a private texture of its size.
    VkMemoryRequirements needs;
    const VkImage screen = compressedImage(3392, 2400, nullptr);
    vkGetImageMemoryRequirements(device->handle, screen, &needs);
    vkDestroyImage(device->handle, screen, nullptr);
    CHECK(needs.size == 32718848 && needs.size == compressedPixels(0, 3392, 2400, needs.size).flagsBytes + 13568ull * 2400);

    constexpr uint32_t width = 330, height = 201;
    Allocation surface;
    CHECK(!importSurface(device, 42, &surface));
    const SurfacePixels pixels = compressedPixels(8192, width, height, surface.bytes);
    const VkSubresourceLayout layout = {.offset = pixels.offset - pixels.flagsBytes, .rowPitch = pixels.bytesPerRow};
    Picture target = {.image = compressedImage(width, height, &layout), .memory = surface};
    CHECK(vkBindImageMemory(device->handle, target.image, surface.memory, 0) == VK_SUCCESS);

    VkPipeline pipeline = graphics("fragment0");
    for (const VkFormat format : {VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_B8G8R8A8_SRGB}) {
        const VkImageViewCreateInfo view = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = target.image,
                                            .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = format,
                                            .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        CHECK(vkCreateImageView(device->handle, &view, nullptr, &target.view) == VK_SUCCESS);
        VkCommandBuffer buffer = commands();
        beginPass(buffer, target, {{0, 0}, {width, height}});
        draw(buffer, pipeline, {width, height});
        vkCmdEndRendering(buffer);
        CHECK(run(queue, buffer));
        bool drawn = false;
        Streams streams([&](const Packet &packet) {
            if (packet.opcode != CP_DRAW_INDX_OFFSET && packet.opcode != CP_DRAW_AUTO) return;
            const auto word = [&](uint32_t reg) { return uint64_t(packet.registers.count(reg) ? packet.registers.at(reg) : 0); };
            const auto address = [&](uint32_t reg) { return word(reg) | word(reg + 1) << 32; };
            const uint32_t info = word(REG_A6XX_RB_MRT(0) + 2), pitches = word(REG_A6XX_RB_COLOR_FLAG_BUFFER_PITCH(0));
            CHECK((info & A7XX_RB_MRT_BUF_INFO_COLOR_FORMAT__MASK) >> A7XX_RB_MRT_BUF_INFO_COLOR_FORMAT__SHIFT == FMT6_8_8_8_8_UNORM);
            CHECK((info & A7XX_RB_MRT_BUF_INFO_COLOR_SWAP__MASK) >> A7XX_RB_MRT_BUF_INFO_COLOR_SWAP__SHIFT == WZYX);     // R, G, B, A
            CHECK((info & (A7XX_RB_MRT_BUF_INFO_LOSSLESSCOMPEN | A7XX_RB_MRT_BUF_INFO_MUTABLEEN)) == A7XX_RB_MRT_BUF_INFO_LOSSLESSCOMPEN);
            CHECK(address(REG_A6XX_RB_MRT_BASE(0)) == surface.address + pixels.offset);
            CHECK(address(REG_A6XX_RB_COLOR_FLAG_BUFFER_ADDR(0)) == surface.address + pixels.offset - pixels.flagsBytes);
            CHECK(word(REG_A6XX_RB_MRT_PITCH(0)) << 6 == pixels.bytesPerRow);
            CHECK((pitches & A6XX_RB_COLOR_FLAG_BUFFER_PITCH_PITCH__MASK) << 6 == pixels.flagsBytesPerRow);
            drawn = true;
        });
        streams.run(fake::jobs.back());
        CHECK(drawn);
        recycle(device, buffer);
        vkDestroyImageView(device->handle, target.view, nullptr);
    }
    vkDestroyPipeline(device->handle, pipeline, nullptr);
    vkDestroyImage(device->handle, target.image, nullptr);
    free(device, surface);
}

// ---- dispatching

struct Launch {
    std::map<uint32_t, uint32_t> registers;
    std::vector<uint32_t> payload;
    uint32_t opcode;
};

static Launch launch(Queue *queue, VkPipeline pipeline, const Dispatch &work) {
    VkCommandBuffer buffer = commands();
    vkCmdBindPipeline(buffer, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    dispatch(buffer, work);
    CHECK(run(queue, buffer));
    Launch seen = {};
    Streams streams([&](const Packet &packet) {
        if (packet.opcode == CP_EXEC_CS || packet.opcode == CP_EXEC_CS_INDIRECT)
            seen = {packet.registers, packet.payload, packet.opcode};
    });
    streams.run(fake::jobs.back());
    recycle(device, buffer);
    CHECK(seen.opcode);
    return seen;
}

static uint32_t field(uint32_t value, unsigned low, unsigned bits) { return value >> low & ((1u << bits) - 1); }

static void theDispatchSetsTheThreadgroup(Queue *queue) {
    VkPipeline pipeline = compute("anysize");
    auto last = [](const Launch &l) { return l.registers.at(REG_A7XX_SP_CS_NDRANGE_7); };
    auto size = [](const Launch &l) { return l.registers.at(REG_A7XX_SP_CS_NDRANGE_0); };
    auto memory = [](const Launch &l) { return l.registers.at(REG_A6XX_SP_CS_CNTL_1) & A6XX_SP_CS_CNTL_1_SHARED_SIZE__MASK; };

    const Launch whole = launch(queue, pipeline, {.threadsPerThreadgroup = {16, 8, 2}, .threadgroups = {5, 6, 7}, .threadgroupBytes = 32768});
    CHECK(whole.opcode == CP_EXEC_CS && whole.payload[1] == 5 && whole.payload[2] == 6 && whole.payload[3] == 7);
    CHECK(field(size(whole), 2, 10) == 15 && field(size(whole), 12, 10) == 7 && field(size(whole), 22, 10) == 1);
    CHECK(whole.registers.at(REG_A7XX_SP_CS_NDRANGE_1) == 80 && whole.registers.at(REG_A7XX_SP_CS_NDRANGE_3) == 48);
    CHECK(field(last(whole), 2, 10) == 15 && field(last(whole), 12, 10) == 7 && field(last(whole), 22, 10) == 1);
    CHECK(memory(whole) == 31);

    const Launch edges = launch(queue, pipeline, {.threadsPerThreadgroup = {16, 8, 1}, .threadsPerGrid = {100, 17, 1}, .threadgroupBytes = 2048});
    CHECK(edges.payload[1] == 7 && edges.payload[2] == 3 && edges.payload[3] == 1);
    CHECK(edges.registers.at(REG_A7XX_SP_CS_NDRANGE_1) == 100 && edges.registers.at(REG_A7XX_SP_CS_NDRANGE_3) == 17);
    CHECK(field(size(edges), 2, 10) == 15 && field(last(edges), 2, 10) == 3 && field(last(edges), 12, 10) == 0);
    CHECK(memory(edges) == 1);

    const Allocation arguments = allocation(16);
    const Launch indirect = launch(queue, pipeline, {.threadsPerThreadgroup = {4, 4, 4}, .indirect = arguments.address, .threadgroupBytes = 0});
    CHECK(indirect.opcode == CP_EXEC_CS_INDIRECT && (indirect.payload[1] | uint64_t(indirect.payload[2]) << 32) == arguments.address);
    CHECK(field(indirect.payload[3], 2, 10) == 3 && field(indirect.payload[3], 12, 10) == 3 && memory(indirect) == 1);
    free(device, arguments);
    vkDestroyPipeline(device->handle, pipeline, nullptr);
}

// What load_workgroup_size and load_num_workgroups read: ir3_driver_params_cs, which the shader gets through a UBO.
static void theShaderSeesTheThreadgroup(Queue *queue) {
    VkPipeline pipeline = compute("anysize");
    VkCommandBuffer buffer = commands();
    vkCmdBindPipeline(buffer, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    dispatch(buffer, {.threadsPerThreadgroup = {16, 8, 1}, .threadsPerGrid = {100, 17, 1}, .threadgroupBytes = 64});
    CHECK(run(queue, buffer));
    bool seen = false;
    Streams streams([&](const Packet &packet) {
        if (packet.opcode != CP_LOAD_STATE6_FRAG || packet.payload.size() != 5)
            return;
        const uint64_t address = packet.payload[3] | uint64_t(packet.payload[4] & 0x1ffff) << 32;
        const fake::Bo *bo = fake::find(address);
        if (!bo)
            return;
        const uint32_t *params = reinterpret_cast<const uint32_t *>(bo->memory + (address - bo->iova));
        seen |= params[0] == 7 && params[1] == 3 && params[2] == 1 && params[8] == 16 && params[9] == 8 && params[10] == 1;
    });
    streams.run(fake::jobs.back());
    CHECK(seen);
    recycle(device, buffer);
    vkDestroyPipeline(device->handle, pipeline, nullptr);
}

static void conversionsCoverEveryTexel(Queue *queue) {
    CHECK(canConvert(device) && canConvert(device));
    const Allocation rows = allocation(sizeof(CodedRows));
    for (Conversion conversion : {Conversion::Decode, Conversion::Encode, Conversion::Copy}) {
        VkCommandBuffer buffer = commands();
        convert(device, buffer, conversion, rows.address, 37, 5);
        CHECK(run(queue, buffer));
        unsigned dispatches = 0;
        Streams streams([&](const Packet &packet) {
            const auto width = packet.registers.find(REG_A7XX_SP_CS_NDRANGE_1), height = packet.registers.find(REG_A7XX_SP_CS_NDRANGE_3);
            if (packet.opcode != CP_EXEC_CS) return;
            dispatches++;
            CHECK(width != packet.registers.end() && width->second == 37 && height->second == 5);
        });
        streams.run(fake::jobs.back());
        CHECK(dispatches == 1);
        recycle(device, buffer);
    }
    free(device, rows);
}

// ---- running

static void aJobNamesWhatItTouches(Queue *queue) {
    Allocation a, b;
    CHECK(!importSurface(device, 1, &a) && !importSurface(device, 2, &b));
    Event *event = makeEvent(device, 5);
    VkCommandBuffer buffer = commands();
    CHECK(vkEndCommandBuffer(buffer) == VK_SUCCESS);
    const SurfaceUse uses[] = {{a.memory, false}, {b.memory, true}};
    const EventPoint waits[] = {{event, 5}}, signals[] = {{event, 9}};
    const uint64_t done = completed(queue);
    CHECK(submit(device, queue, {&buffer, 1}, uses, waits, signals) == done + 1);
    const fake::Job &job = fake::jobs.back();
    CHECK(job.surfaces.size() == 2 && job.surfaces[0].bo == fake::find(a.address)->handle && job.surfaces[0].access == GpuSurfaceRead);
    CHECK(job.surfaces[1].bo == fake::find(b.address)->handle && job.surfaces[1].access == (GpuSurfaceRead | GpuSurfaceWrite));
    CHECK(job.waits.size() == 1 && job.waits[0].value == 5 && job.signals.size() == 1 && value(event) == 9);
    recycle(device, buffer);
    freeEvent(device, event);
    free(device, a);
    free(device, b);
}

// A job holds 255 streams and names, and every one has to begin with a command buffer. The last one here is a pass that Turnip tunes, which
// puts a stream of its own behind it, on either side of that limit.
static void aJobEndsWhereACommandBufferDoes(Queue *queue) {
    const Picture target = picture(256, 256);
    VkPipeline pipeline = graphics("fragment0", true);
    Event *event = makeEvent(device, 0);
    for (size_t count = 245; count < 260; count++) {
        std::vector<VkCommandBuffer> buffers;
        while (buffers.size() < count)
            buffers.push_back(commands());
        beginPass(buffers.back(), target, {{0, 0}, {256, 256}});
        for (uint32_t i = 0; i < 6; i++)
            draw(buffers.back(), pipeline, {256, 256}, i);
        vkCmdEndRendering(buffers.back());
        for (VkCommandBuffer buffer : buffers)
            CHECK(vkEndCommandBuffer(buffer) == VK_SUCCESS);
        const EventPoint waits[] = {{event, 0}}, signals[] = {{event, count}};
        const size_t before = fake::jobs.size();
        CHECK(submit(device, queue, buffers, {}, waits, signals) == fake::jobs.back().value);
        size_t streams = 0, begins = 0;
        for (size_t i = before; i < fake::jobs.size(); i++) {
            const fake::Job &job = fake::jobs[i];
            streams += job.ibs.size();
            CHECK(job.waits.size() == (i == before) && job.signals.size() == (i == fake::jobs.size() - 1));
            const fake::Bo *bo = fake::find(job.ibs[0].iova);
            CHECK((*reinterpret_cast<uint32_t *>(bo->memory + (job.ibs[0].iova - bo->iova)) >> 16 & 0x7f) == CP_THREAD_CONTROL);
            begins += std::ranges::count(job.ibs, uint32_t(GpuIbBegins), &GpuIb::flags);
        }
        CHECK(streams > count && begins == count && fake::jobs.size() - before == (streams + 2 > 255 ? 2 : 1));
        for (VkCommandBuffer buffer : buffers)
            recycle(device, buffer);
    }
    freeEvent(device, event);
    vkDestroyPipeline(device->handle, pipeline, nullptr);
    destroy(target);
}

// Jobs without streams, in front of the commands' and behind it, take the names that one job has no room for.
static void aSubmissionNamesAnyNumberOfSurfaces(Queue *queue) {
    std::vector<Allocation> surfaces(600);
    std::vector<SurfaceUse> uses;
    for (Allocation &surface : surfaces) {
        CHECK(!importSurface(device, uint32_t(100 + uses.size()), &surface));
        uses.push_back({surface.memory, uses.size() % 3 == 0});
    }
    Event *event = makeEvent(device, 0);
    const EventPoint waits[] = {{event, 0}}, signals[] = {{event, 7}};
    const size_t before = fake::jobs.size();
    VkCommandBuffer buffer = commands();
    CHECK(vkEndCommandBuffer(buffer) == VK_SUCCESS);
    CHECK(submit(device, queue, {&buffer, 1}, uses, waits, signals) == fake::jobs.back().value);
    CHECK(fake::jobs.back().signals.size() == 1 && value(event) == 7);
    std::vector<GpuSurfaceUse> front, back;
    size_t waited = 0;
    bool ran = false;
    for (size_t i = before; i < fake::jobs.size(); i++) {
        const fake::Job &job = fake::jobs[i];
        waited += job.waits.size();
        if (!job.ibs.empty()) {
            CHECK(!ran && waited == 1 && front.size() == uses.size());
            ran = true;
        }
        auto &named = ran ? back : front;
        named.insert(named.end(), job.surfaces.begin(), job.surfaces.end());
    }
    CHECK(ran && waited == 1 && back.size() == uses.size());
    for (size_t i = 0; i < uses.size(); i++) {
        const uint64_t bo = fake::find(surfaces[i].address)->handle;
        CHECK(front[i].bo == bo && front[i].access == GpuSurfaceRead);
        CHECK(back[i].bo == bo && back[i].access == (i % 3 ? GpuSurfaceRead : GpuSurfaceRead | GpuSurfaceWrite));
    }
    recycle(device, buffer);
    freeEvent(device, event);
    for (const Allocation &surface : surfaces)
        free(device, surface);
}

static void waitingReadsMemoryFirst(Queue *queue) {
    VkCommandBuffer buffer = commands();
    const uint64_t done = run(queue, buffer);
    const unsigned before = fake::calls[GpuMethodWait];
    CHECK(wait(device, queue, done, UINT64_MAX) && fake::calls[GpuMethodWait] == before);
    recycle(device, buffer);

    fake::finishAtOnce(false);
    buffer = commands();
    const uint64_t next = run(queue, buffer);
    CHECK(completed(queue) == next - 1);
    CHECK(!wait(device, queue, next, mach_absolute_time() + 24000));
    std::thread other([] { usleep(5000); fake::fault(1); });
    CHECK(wait(device, queue, next, UINT64_MAX) && newestFault(queue) == next);
    other.join();
    recycle(device, buffer);

    fake::refuseSubmit = true;
    buffer = commands();
    CHECK(!run(queue, buffer));
    fake::refuseSubmit = false;
    recycle(device, buffer);
    fake::finishAtOnce(true);
}

static void withoutCommandsAJobIsItsWaits(Queue *queue) {
    Event *event = makeEvent(device, 0);
    const EventPoint waits[] = {{event, 4}}, signals[] = {{event, 5}};
    const uint64_t done = submit(device, queue, {}, {}, waits, signals);
    CHECK(done && fake::jobs.back().ibs.empty() && completed(queue) < done);
    CHECK(!wait(device, event, 5, mach_absolute_time() + 24000));
    signal(device, event, 4);
    CHECK(completed(queue) == done && wait(device, event, 5, UINT64_MAX));
    freeEvent(device, event);
}

static void eventsCrossProcesses() {
    Event *event = makeEvent(device, 3);
    const mach_port_t port = exportEvent(device, event);
    CHECK(port);
    Event *same = openEvent(device, port);
    CHECK(same && value(same) == 3);
    signal(device, same, 8);
    CHECK(value(event) == 8 && !openEvent(device, 0xdead));
    freeEvent(device, event);
    freeEvent(device, same);
}

static void oneOfSeveralEventsIsEnough() {
    Event *never = makeEvent(device, 0), *soon = makeEvent(device, 0);
    const EventPoint points[] = {{never, 1}, {soon, 3}};
    std::thread other([&] {
        usleep(5000);
        signal(device, soon, 2);
        signal(device, soon, 3);
    });
    CHECK(waitAny(device, points) && value(soon) == 3 && !value(never));
    other.join();
    freeEvent(device, never);
    freeEvent(device, soon);
}

static void aClosedQueueFinishesItsJobs() {
    fake::finishAtOnce(false);
    Queue *queue = makeQueue(device);
    VkCommandBuffer buffer = commands();
    const Allocation a = allocation(500);
    CHECK(run(queue, buffer));
    free(device, a);
    const unsigned before = fake::calls[GpuMethodClose];
    freeQueue(device, queue);
    CHECK(fake::calls[GpuMethodClose] == before);
    fake::finish(1);
    recycle(device, buffer);
    const unsigned recycled = fake::calls[GpuMethodClose];
    allocation(500);
    CHECK(fake::calls[GpuMethodClose] == recycled + 1);
    fake::finishAtOnce(true);
}

static void aCommandBufferIsUsedAgain(Queue *queue) {
    VkCommandBuffer buffer = commands();
    CHECK(run(queue, buffer));
    recycle(device, buffer);
    const unsigned before = fake::calls[GpuMethodBoCreate];
    CHECK(commands() == buffer && fake::calls[GpuMethodBoCreate] == before);
    recycle(device, buffer);
}

static size_t threads() { return std::distance(std::filesystem::directory_iterator("/proc/self/task"), {}); }

/* A thread that was joined may still be listed for a moment. */
static bool endsWith(size_t count) {
    for (int i = 0; i < 1000 && threads() != count; i++)
        usleep(1000);
    return threads() == count;
}

int main(int, char **arguments) {
    alarm(120);                                        // a deadlock is a failure
    shaders = arguments[1];
    const size_t alone = threads();
    device = open(1);
    CHECK(device && open(1) == device && !lost(device));
    CHECK(device->limits.workingSetBytes == 8ull << 30 && device->limits.cachedMemory);
    CHECK(hostTime(device, 0) == 5000 && hostTime(device, 19200000) == 24005000);    // a second of both
    std::vector<uint8_t> broken = code("kernel");
    broken.resize(broken.size() / 2);
    CHECK(!loadShader(device, broken));

    Queue *queue = makeQueue(device);
    smallAllocationsShareMemory();
    aRangeIsReusedOnceTheGpuIsDone(queue);
    largeAllocationsAreTheKernels(queue);
    importsKeepTheirIdentity();
    equalSamplersShareASlot();
    writesToATextureNotMadeForThemAreLost(queue);
    anyAllocationMayBeRefused(queue);
    theHeapMovesUnderCommandsBeingRecorded(queue);
    onlyShadersThatReadAttachmentsPayForOrder(queue);
    drawsFromMemoryAreLikeOthers(queue);
    memorylessPicturesTakeNoMemory(queue);
    memorylessMemoryGetsItsPagesOnce(queue);
    aBarrierForVertexFunctionsLeavesTileMemory(queue);
    onlyTilesOfTheRenderAreaAreDrawn(queue);
    depthAndStencilMayBeTwoPictures(queue);
    aLargerStencilKeepsItsEdges(queue);
    memorylessStencilTakesNoMemory(queue);
    aCompressedSurfaceIsDrawnAsTheDisplayReadsIt(queue);
    theDispatchSetsTheThreadgroup(queue);
    theShaderSeesTheThreadgroup(queue);
    conversionsCoverEveryTexel(queue);
    aJobNamesWhatItTouches(queue);
    aJobEndsWhereACommandBufferDoes(queue);
    aSubmissionNamesAnyNumberOfSurfaces(queue);
    waitingReadsMemoryFirst(queue);
    withoutCommandsAJobIsItsWaits(queue);
    eventsCrossProcesses();
    oneOfSeveralEventsIsEnough();
    aClosedQueueFinishesItsJobs();
    aCommandBufferIsUsedAgain(queue);
    CHECK(endsWith(alone));
    fake::loseGpu();
    CHECK(lost(device));
    freeQueue(device, queue);
    printf("backend: all passed\n");
}
