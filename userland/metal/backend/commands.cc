// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "device.h"

namespace adreno {

using Commands = shader::DrawCommands;

static uint32_t *wordsAt(void *command, uint32_t offset) { return reinterpret_cast<uint32_t *>(static_cast<char *>(command) + offset); }

static void writeAddress(uint32_t *words, uint64_t address) {
    words[0] = uint32_t(address);
    words[1] = uint32_t(address >> 32);
}

void clear(const Commands &commands, void *contents, uint64_t address) {
    memcpy(contents, &commands, sizeof commands);
    const uint32_t words = commands.stride / 4;
    for (uint32_t i = 0; i < commands.count; i++) {
        const uint32_t offset = sizeof commands + i * commands.stride;
        uint32_t *command = wordsAt(contents, offset);
        std::fill_n(command, words, shader::nothing);
        if (!commands.draw) continue;                  // it inherits its buffers
        command[0] = Commands::tablesPacket;
        writeAddress(command + 1, address + offset + commands.fragmentTable);
        writeAddress(command + 3, address + offset + Commands::vertexTable);
        for (uint32_t n = 0; n < commands.vertexBuffers; n++) {
            command[5 + 4 * n] = Commands::vertexPacket(n);
            setVertexBuffer(command, n, 0);
        }
        if (!commands.fragmentBuffers) continue;
        uint32_t *table = command + commands.fragmentTable / 4;
        table[-1] = shader::packet(CP_NOP, 4 * commands.fragmentBuffers);
        std::fill_n(table, 4 * commands.fragmentBuffers, 0u);
    }
}

void setVertexBuffer(void *command, uint32_t index, uint64_t address) {
    uint32_t *words = wordsAt(command, Commands::vertexTable + index * shader::bufferTableStride);
    writeAddress(words, address);
    words[2] = address ? ~0u : 0;                      // its size
}

void setFragmentBuffer(const Commands &commands, void *command, uint32_t index, uint64_t address) {
    writeAddress(wordsAt(command, commands.fragmentTable + index * shader::bufferTableStride), address);
}

void setDraw(const Commands &commands, void *command, const CommandDraw *draw) {
    uint32_t words[Commands::drawWords];
    if (!draw) {
        std::ranges::fill(words, shader::nothing);
    } else {
        std::ranges::copy(Commands::drawPackets, words);
        words[Commands::BaseVertex] = words[Commands::VertexAdded] = draw->baseVertex;
        words[Commands::BaseInstance] = words[Commands::InstanceAdded] = draw->baseInstance;
        words[Commands::Initiator] = Commands::primitives >> 4 * draw->type & 15;
        words[Commands::Instances] = draw->instances;
        words[Commands::Count] = draw->count;
        if (draw->indexBytes) {
            words[Commands::Restarts] = words[Commands::RestartsVertices] = Commands::strips >> draw->type & 1;
            words[Commands::RestartIndex] = draw->indexBytes == 2 ? 0xffff : ~0u;
            words[Commands::Initiator] |= draw->indexBytes == 2 ? Commands::indices16 : Commands::indices32;
            writeAddress(words + Commands::Indices, draw->indices);
            words[Commands::MostIndices] = draw->count;
        } else {
            words[Commands::Initiator] |= Commands::plain;
            words[Commands::drawAt] = Commands::plainDraw;
            words[Commands::restAt] = Commands::plainRest;
        }
    }
    memcpy(wordsAt(command, commands.draw), words, sizeof words);
}

}  // namespace adreno
