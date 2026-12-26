// SPDX-License-Identifier: BSD-2-Clause-Patent
// The GPU as the Metal driver sees it. Recording is plain Vulkan, called straight into Turnip in this image; this header has the
// parts Vulkan has no word for. Nothing here takes a lock the caller can see, and every function may be called on any thread.
#pragma once
#include <IOKit/IOKitLib.h>
#include <mach/mach_time.h>
#include <span>
#include "../shader_abi.h"
#include "coded_rows.h"

namespace adreno {

struct Limits {
    uint64_t workingSetBytes, maxBufferBytes;
    uint32_t linearTextureAlignment;                   // bytes, of address and row
    bool cachedMemory;                                 // Storage::Cached exists
};

struct Device {
    VkPhysicalDevice physical;
    VkDevice handle;
    VkPipelineLayout layout;                           // of every pipeline: the heap and the push constants of shader_abi.h
    Limits limits;
};

// The process's device, opened on the first call; null when the kernel has none.
Device *open(io_service_t accelerator);

// ---- memory

enum class Storage : uint8_t { Private, Shared, Cached, Memoryless };   // Shared is write-combined for the CPU, Cached is not

struct Block;                                          // memory that small allocations share

struct Allocation {
    VkDeviceMemory memory;
    VkDeviceSize offset, bytes;
    uint64_t address;
    void *contents;                                    // null for Private, Memoryless and surfaces
    Block *block;                                      // null for an allocation with its own memory
};

// Zeroed. Small requests share memory; large ones have their own. free may be called while the GPU still uses the memory.
bool allocate(Device *, VkDeviceSize bytes, VkDeviceSize alignment, Storage, Allocation *);
// KERN_SUCCESS, or why the kernel refused.
kern_return_t importSurface(Device *, uint32_t surfaceID, Allocation *);
kern_return_t importPages(Device *, void *pages, VkDeviceSize bytes, Allocation *);
void free(Device *, const Allocation &);
enum class Purgeable : uint8_t { Keep, Volatile, Empty };
// The state it was in: always Keep for an allocation that shares its memory. Empty, and still so, when there is no memory for it to Keep.
// Not for imports.
Purgeable setPurgeable(Device *, const Allocation &, Purgeable);

// ---- the heap of shader_abi.h

// No slot is ever zero: it reads as an unbound texture, and is the answer when there is no memory. A texture is written at up to
// maxLevels levels, each through a slot of its own (shader::writableSlot). One that may not be written has a slot that writes are lost
// in, since a shader may try. The heap keeps no view.
constexpr uint32_t maxLevels = 15;
uint32_t reserveTexture(Device *, uint32_t writableLevels);
uint32_t reserveSampler(Device *, const shader::SamplerState &);        // equal samplers share a slot
void writeTexture(Device *, uint32_t slot, VkImageView sampled, std::span<const VkImageView> writable);
void writeTexelBuffer(Device *, uint32_t slot, uint64_t address, VkDeviceSize bytes, VkFormat);      // with one level to write
void releaseSlot(Device *, uint32_t slot);

// ---- shaders

struct ShaderCode;
ShaderCode *loadShader(Device *, std::span<const uint8_t> code);        // one hardware stage of a CompiledStage
void freeShader(Device *, ShaderCode *);
// Chain it to a VkPipelineShaderStageCreateInfo whose module is null.
struct ShaderLink { VkStructureType sType; const void *pNext; void *shader; };
ShaderLink link(ShaderCode *);

// ---- recording

// A command buffer with the heap bound, ready for vkCmd calls. When the GPU has no memory for it, what is recorded goes nowhere and
// vkEndCommandBuffer fails; it is null only when the process has none either. It is submitted once.
VkCommandBuffer begin(Device *, VkCommandBufferLevel, const VkCommandBufferInheritanceInfo *);
void recycle(Device *, VkCommandBuffer);               // once its submission is done or abandoned

struct Dispatch {
    uint32_t threadsPerThreadgroup[3];
    uint32_t threadgroups[3];                          // or, when indirect is set, read from there
    uint32_t threadsPerGrid[3];                        // when not zero: a grid that need not be whole threadgroups
    uint64_t indirect;
    uint32_t threadgroupBytes;                         // all threadgroup memory, the function's own included
};
void dispatch(VkCommandBuffer, const Dispatch &);

// Commands on memory by its address, for which Vulkan wants a VkBuffer. VK_KHR_device_address_commands has them; Turnip has not got it yet.
struct Memory { uint64_t address, bytes; };            // at address zero: none
void bindVertexBuffers(VkCommandBuffer, uint32_t first, std::span<const Memory>, const VkDeviceSize *strides);
void bindIndices(VkCommandBuffer, const Memory &, VkIndexType);
void drawIndirect(VkCommandBuffer, uint64_t arguments);
void drawIndexedIndirect(VkCommandBuffer, uint64_t arguments);
void copy(VkCommandBuffer, uint64_t from, uint64_t to, uint64_t bytes);
void copy(VkCommandBuffer, uint64_t from, VkImage to, const VkBufferImageCopy &);
void copy(VkCommandBuffer, VkImage from, uint64_t to, const VkBufferImageCopy &);
void fill(VkCommandBuffer, const Memory &, uint32_t word);
void copyResult(VkCommandBuffer, VkQueryPool, uint32_t query, uint64_t to);         // 64 bits, once there is one
// The time when the GPU gets here, or when everything before is done; see hostTime. A pass in tile memory has the time of its last tile.
void writeTimestamp(VkCommandBuffer, uint64_t to, bool afterWork);
void waitForTimestamps(VkCommandBuffer);               // before commands that read them

// ---- commands in memory, see shader::DrawCommands

struct CommandDraw {
    uint32_t type;                                     // MTLPrimitiveType
    uint32_t count, instances, baseVertex, baseInstance;           // without indices the base is the first vertex
    uint32_t indexBytes;                               // two, four, or none for no indices
    uint64_t indices;
};
// Writes what COMMANDS says of itself to CONTENTS, which the GPU has at ADDRESS, and then that many commands that do nothing.
void clear(const shader::DrawCommands &commands, void *contents, uint64_t address);
// Each writes a part of one command. An address of zero is no buffer.
void setVertexBuffer(void *command, uint32_t index, uint64_t address);
void setFragmentBuffer(const shader::DrawCommands &, void *command, uint32_t index, uint64_t address);
void setDraw(const shader::DrawCommands &, void *command, const CommandDraw *);      // null for none

// Draws by the commands of the shader::DrawCommands at COMMANDS, with what is bound. The GPU reads them when it gets there, as it does the
// arguments of an indirect draw.
void draw(VkCommandBuffer, uint64_t commands, uint32_t stride, uint32_t first, uint32_t count);
// The first and the count are the two words at RANGE. SCRATCH has zeroes and is this draw's alone. For at most mostCommandBytes of commands.
constexpr uint32_t rangeScratchBytes = 512, mostCommandBytes = 4 * ((1 << 20) - 2);     // a jump's length has 20 bits, of words
struct Scratch { void *contents; uint64_t address; };
void draw(VkCommandBuffer, uint64_t commands, uint32_t stride, uint64_t range, const Scratch &);

// Fills the texture of the CodedRows at the address ROWS from their codes, or stores its colours there as codes; or copies CopiedRows of
// WIDTH words. The command buffer has another compute pipeline and other push constants afterwards.
enum class Conversion : uint8_t { Decode, Encode, Copy };
bool canConvert(Device *);                             // before convert; false when there is no memory for its pipelines
void convert(Device *, VkCommandBuffer, Conversion, uint64_t rows, uint32_t width, uint32_t height);

// ---- running

struct Queue;
Queue *makeQueue(Device *);
void freeQueue(Device *, Queue *);

struct Event;                                          // a timeline; other processes may share it
Event *makeEvent(Device *, uint64_t value);
Event *openEvent(Device *, mach_port_t);
mach_port_t exportEvent(Device *, Event *);
uint64_t value(const Event *);
void signal(Device *, Event *, uint64_t value);
void freeEvent(Device *, Event *);

struct EventPoint { Event *event; uint64_t value; };
struct SurfaceUse { VkDeviceMemory surface; bool written; };

// Submits on the calling thread and returns the queue's value once this work is done, or zero when the kernel refused it. Without
// command buffers the work is done as soon as its waits are.
uint64_t submit(Device *, Queue *, std::span<const VkCommandBuffer>, std::span<const SurfaceUse>, std::span<const EventPoint> waits,
                std::span<const EventPoint> signals);

uint64_t completed(const Queue *);                     // read from memory, no system call
uint64_t newestFault(const Queue *);                   // the newest value whose work hung or faulted
bool wait(Device *, const Queue *, uint64_t value, uint64_t deadline);  // mach_absolute_time; false when it passes or the GPU is lost
bool wait(Device *, const Event *, uint64_t value, uint64_t deadline);  // the same
constexpr size_t mostWaitPoints = 255;                 // that one call to the kernel can name
bool waitAny(Device *, std::span<const EventPoint>);   // sleeps at once, until one is reached; false when the GPU is lost
uint64_t hostTime(const Device *, uint64_t timestamp);                  // as mach_absolute_time
uint64_t gpuTime(const Device *, uint64_t hostTime);                    // the timestamp of then
constexpr uint64_t timestampsPerSecond = 19200000;
bool lost(const Device *);

// ---- windows of OpenGL, which the window server's library opens in this process: GpuWindow in gpu_abi.h

struct Window { uint32_t id, mode, width, height; };
bool findWindow(Device *, uint32_t id, Window *);
// HELD becomes the image INDEX, 0 or 1, that the window has: SURFACE unless that is zero. False when the window is gone or has another
// size than WINDOW says.
bool windowImage(Device *, const Window &window, uint32_t index, uint32_t surfaceID, uint32_t *held);

}  // namespace adreno
