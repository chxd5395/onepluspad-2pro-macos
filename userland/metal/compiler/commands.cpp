// SPDX-License-Identifier: BSD-2-Clause-Patent
// Functions that write the commands of an indirect command buffer: shader::DrawCommands says what they are.
#include "builtins.h"
#include <algorithm>

namespace compiler {
namespace {

using Commands = shader::DrawCommands;

struct Place {
    nir_builder *b;
    nir_def *commands, *command;                       // addresses

    explicit Place(const Call &c, unsigned at = 0) : b(c.b()), commands(c.def(at)) {
        nir_def *offset = nir_imul(b, nir_u2u32(b, c.def(at + 1)), header(offsetof(Commands, stride)));
        command = nir_iadd(b, commands, nir_u2u64(b, nir_iadd_imm(b, offset, sizeof(Commands))));
    }
    nir_def *header(uint32_t offset) const {
        return nir_load_global(b, 1, 32, nir_iadd_imm(b, commands, offset), .access = gl_access_qualifier(ACCESS_NON_WRITEABLE | ACCESS_CAN_REORDER), .align_mul = 4);
    }
    nir_def *draw() const { return nir_iadd(b, command, nir_u2u64(b, header(offsetof(Commands, draw)))); }
    nir_def *buffer(nir_def *table, nir_def *index) const {
        return nir_iadd(b, command, nir_u2u64(b, nir_iadd(b, table, nir_imul_imm(b, index, shader::bufferTableStride))));
    }
    void write(nir_def *(&words)[Commands::drawWords]) const {
        nir_def *to = draw();
        for (unsigned i = 0; i < Commands::drawWords; i += 4) nir_store_global(b, nir_vec(b, words + i, 4), nir_iadd_imm(b, to, 4 * i), .align_mul = 4);
    }
};

void writeDraw(const Call &c, nir_def *type, nir_def *count, nir_def *indices, unsigned indexBits, nir_def *instances, nir_def *baseVertex, nir_def *baseInstance) {
    auto *b = c.b();
    nir_def *words[Commands::drawWords];
    for (unsigned i = 0; i < Commands::drawWords; ++i) words[i] = nir_imm_int(b, Commands::drawPackets[i]);
    words[Commands::BaseVertex] = words[Commands::VertexAdded] = baseVertex;
    words[Commands::BaseInstance] = words[Commands::InstanceAdded] = baseInstance;
    words[Commands::Instances] = instances;
    words[Commands::Count] = count;
    nir_def *initiator = nir_iand_imm(b, nir_ushr(b, nir_imm_int(b, Commands::primitives), nir_imul_imm(b, type, 4)), 15);
    if (indices) {
        words[Commands::Restarts] = words[Commands::RestartsVertices] = nir_iand_imm(b, nir_ushr(b, nir_imm_int(b, Commands::strips), type), 1);
        words[Commands::RestartIndex] = nir_imm_int(b, indexBits == 16 ? 0xffff : 0xffffffff);
        initiator = nir_ior_imm(b, initiator, indexBits == 16 ? Commands::indices16 : Commands::indices32);
        words[Commands::Indices] = nir_unpack_64_2x32_split_x(b, indices);
        words[Commands::Indices + 1] = nir_unpack_64_2x32_split_y(b, indices);
        words[Commands::MostIndices] = count;
    } else {
        initiator = nir_ior_imm(b, initiator, Commands::plain);
        words[Commands::drawAt] = nir_imm_int(b, Commands::plainDraw);
        words[Commands::restAt] = nir_imm_int(b, Commands::plainRest);
    }
    words[Commands::Initiator] = initiator;
    Place(c).write(words);
}

nir_def *word(const Call &c, unsigned i) { return nir_u2u32(c.b(), c.def(i)); }

}  // namespace

// (commands, index)
Value resetCommand(const Call &c) {
    nir_def *words[Commands::drawWords];
    std::ranges::fill(words, nir_imm_int(c.b(), shader::nothing));
    Place(c).write(words);
    return {};
}

// (commands, index, address, stride, buffer index). The stride is for a pipeline that leaves it open.
Value setCommandVertexBuffer(const Call &c) {
    if (c.constant(3) != ~uint64_t(0)) c.refuse("with a stride is not supported");
    const Place at(c);
    auto *b = c.b();
    nir_def *index = word(c, 4), *address = c.def(2), *known = nir_ult(b, index, at.header(offsetof(Commands, vertexBuffers)));
    c.t.when(known, [&] {
        nir_def *size = nir_bcsel(b, nir_ieq_imm(b, address, 0), nir_imm_int(b, 0), nir_imm_int(b, -1));
        nir_def *words = nir_vec3(b, nir_unpack_64_2x32_split_x(b, address), nir_unpack_64_2x32_split_y(b, address), size);
        nir_store_global(b, words, at.buffer(nir_imm_int(b, Commands::vertexTable), index), .align_mul = 8);
    });
    return {};
}
// (commands, index, address, buffer index)
Value setCommandFragmentBuffer(const Call &c) {
    const Place at(c);
    auto *b = c.b();
    nir_def *index = word(c, 3), *table = at.header(offsetof(Commands, fragmentTable)), *known = nir_ult(b, index, at.header(offsetof(Commands, fragmentBuffers)));
    c.t.when(known, [&] { nir_store_global(b, nir_unpack_64_2x32(b, c.def(2)), at.buffer(table, index), .align_mul = 8); });
    return {};
}

// (commands, index, type, first vertex, count, instances, base instance)
Value drawFromCommand(const Call &c) {
    writeDraw(c, word(c, 2), word(c, 4), nullptr, 0, word(c, 5), word(c, 3), word(c, 6));
    return {};
}
// (commands, index, type, count, indices, instances, base vertex, base instance)
Value drawIndexedFromCommand(const Call &c) {
    writeDraw(c, word(c, 2), word(c, 3), c.def(4), c.name.ends_with("i16") ? 16 : 32, word(c, 5), word(c, 6), word(c, 7));
    return {};
}

}  // namespace compiler
