// SPDX-License-Identifier: BSD-2-Clause-Patent
// The backend's parts and how they hang together. Locks are taken in the order they appear here.
#pragma once
#include <atomic>
#include <deque>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "adreno.h"
#include "tu_device.h"
#include "tu_knl_darwin.h"
#include "util/vma.h"

namespace adreno {

struct Queue : tu_darwin_queue {
    unsigned unfinished = 0;                           // of its jobs in Jobs
    bool closed = false;
};

// The jobs the GPU has not finished, oldest first. The kernel keeps whole allocations until the jobs that use them are done; this tells
// when a part of one, a range of a shared block or a slot of the heap, can be used again.
class Jobs {
public:
    uint64_t newest() const { return added.load(std::memory_order_acquire); }
    bool done(uint64_t job);
    void add(Queue *, uint64_t value);

    Queue *open(tu_device *);
    void close(Queue *);                               // for good once its last job is done

private:
    struct Job { Queue *queue; uint64_t value; };
    static void drop(Queue *);

    std::mutex mutex;                                  // also guards Turnip's list of queues
    std::deque<Job> unfinished;
    std::atomic<uint64_t> added = 0;
};

// Memory cut into ranges, for requests too small to have their own.
struct Block {
    Allocation whole;
    bool cached;
    util_vma_heap ranges;                              // of GPU addresses
};

struct Pool {
    std::mutex mutex;
    std::vector<Block *> blocks;
    struct Range { uint64_t job; Block *block; uint64_t address, bytes; };
    std::deque<Range> freed;                           // and maybe still in use by the GPU
};

struct SamplerHash { size_t operator()(const shader::SamplerState &) const; };

struct Heap {
    std::mutex mutex;
    Allocation memory{};
    std::atomic<uint64_t> address = 0;                 // changes only while State::submitting is held
    uint32_t capacity = 0, touched = 0;                // slots
    std::vector<uint32_t> free[2 + maxLevels];         // by how many slots there are in a row
    std::vector<uint8_t> counts;                       // which is kept at the first of them
    std::deque<std::pair<uint64_t, uint32_t>> freed;   // job, slot
    struct Sampler { uint32_t slot, uses; };
    std::unordered_map<shader::SamplerState, Sampler, SamplerHash> samplers;
    std::unordered_map<uint32_t, shader::SamplerState> samplerAt;
};

struct State : Device {
    tu_device *tu;

    Heap heap;
    Pool writeCombined, cached;
    std::mutex commandsMutex;
    VkCommandPool commands;
    std::mutex submitting;
    Jobs jobs;
    std::mutex conversionsMutex;
    VkPipeline conversions[3] = {};                    // by Conversion
};

inline State &state(Device *device) { return *static_cast<State *>(device); }

bool makeHeap(Device *);
uint64_t heapAddress(Device *);

}  // namespace adreno
