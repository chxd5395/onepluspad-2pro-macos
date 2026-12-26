// SPDX-License-Identifier: BSD-2-Clause-Patent
// Reads the command streams of a job as the command processor would, far enough to see what the hardware is told.
#pragma once
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <utility>
#include <vector>
#include "common/fd6_hw.h"
#include "fake_kernel.h"

struct Packet {
    uint32_t opcode;                                   // of CP_*
    std::vector<uint32_t> payload;
    const std::map<uint32_t, uint32_t> &registers;     // as written so far
};

class Streams {
public:
    explicit Streams(std::function<void(const Packet &)> visit) : visit(std::move(visit)) {}

    void run(const fake::Job &job) {
        for (const GpuIb &ib : job.ibs)
            run(ib.iova, ib.dwords);
    }

    std::map<uint32_t, uint32_t> registers;

private:
    static const uint32_t *words(uint64_t iova, uint32_t dwords) {
        const fake::Bo *bo = fake::find(iova);
        if (!bo || iova + 4ull * dwords > bo->iova + bo->bytes) {
            printf("a stream of %u words at %#lx is not in live memory\n", dwords, iova);
            abort();
        }
        return reinterpret_cast<const uint32_t *>(bo->memory + (iova - bo->iova));
    }

    static std::vector<uint32_t> copied(uint64_t iova, uint32_t dwords) {
        const uint32_t *first = words(iova, dwords);
        return {first, first + dwords};
    }

    // While a buffer that the primary (level 1) calls is run, the hardware fetches the start of the next one it calls. EARLY is that.
    void run(uint64_t iova, uint32_t dwords, int level = 1, const std::vector<uint32_t> &early = {}) {
        std::vector<uint32_t> fetched = copied(iova, dwords);
        std::copy(early.begin(), early.end(), fetched.begin());
        const uint32_t *at = fetched.data(), *end = at + dwords;
        std::vector<uint32_t> next;
        while (at < end) {
            const uint32_t header = *at++;
            if (header >> 28 == 4) {
                const uint32_t count = header & 0x7f, base = (header >> 8) & 0x3ffff;
                for (uint32_t i = 0; i < count; i++)
                    registers[base + i] = *at++;
            } else if (header >> 28 == 7) {
                Packet packet = {(header >> 16) & 0x7f, {at, at + (header & 0x3fff)}, registers};
                at += header & 0x3fff;
                const bool calls = packet.opcode == CP_INDIRECT_BUFFER, chains = packet.opcode == CP_INDIRECT_BUFFER_CHAIN;
                if (!calls && !chains) {
                    execute(packet);
                    continue;
                }
                visit(packet);
                if (chains ? at != end : level == 3) {
                    printf("a call at %#lx that the hardware cannot make\n", iova + 4 * (dwords - (end - at) - 4));
                    abort();
                }
                const auto now = std::exchange(next, {});
                if (level == 1 && at + 3 < end && at[0] == shader::packet(CP_INDIRECT_BUFFER, 3)) next = copied(at[1] | uint64_t(at[2]) << 32, std::min(at[3] & 0xfffff, 512u));
                run(packet.payload[0] | uint64_t(packet.payload[1]) << 32, packet.payload[2] & 0xfffff, level + calls, now);
            } else {
                printf("%#x at %#lx is no packet\n", header, iova + 4 * (dwords - (end - at) - 1));
                abort();
            }
        }
    }

    void execute(const Packet &packet) {
        const auto &p = packet.payload;
        auto address = [&](size_t i) { return p[i] | uint64_t(p[i + 1]) << 32; };
        if (packet.opcode == CP_DRAW_INDX_OFFSET || packet.opcode == CP_DRAW_INDIRECT_MULTI || packet.opcode == CP_DRAW_AUTO)
            for (const auto &[group, state] : std::exchange(waiting, {}))
                run(state.first, state.second, 4);
        visit(packet);
        switch (packet.opcode) {
        case CP_SET_DRAW_STATE:                        // which waits for the next draw
            for (size_t i = 0; i + 2 < p.size(); i += 3) {
                const uint32_t group = (p[i] & CP_SET_DRAW_STATE__0_GROUP_ID__MASK) >> CP_SET_DRAW_STATE__0_GROUP_ID__SHIFT;
                if (p[i] & CP_SET_DRAW_STATE__0_DISABLE_ALL_GROUPS) waiting.clear();
                else if (const uint32_t count = p[i] & 0xffff; count && !(p[i] & CP_SET_DRAW_STATE__0_DISABLE)) waiting[group] = {address(i + 1), count};
                else waiting.erase(group);
            }
            break;
        case CP_MEM_TO_MEM: {
            const bool wide = p[0] & CP_MEM_TO_MEM_0_DOUBLE;
            uint64_t sum = 0;
            for (size_t i = 3, n = 0; i + 1 < p.size(); i += 2, n++) {
                const uint32_t *from = words(address(i), wide ? 2 : 1);
                const uint64_t value = from[0] | (wide ? uint64_t(from[1]) << 32 : 0);
                sum += p[0] >> n & 1 ? -value : value;
            }
            memcpy(const_cast<uint32_t *>(words(address(1), wide ? 2 : 1)), &sum, wide ? 8 : 4);
            break;
        }
        case CP_CONTEXT_REG_BUNCH:
            for (size_t i = 0; i + 1 < p.size(); i += 2)
                registers[p[i]] = p[i + 1];
            break;
        }
    }

    std::function<void(const Packet &)> visit;
    std::map<uint32_t, std::pair<uint64_t, uint32_t>> waiting;            // draw states by their group
};
