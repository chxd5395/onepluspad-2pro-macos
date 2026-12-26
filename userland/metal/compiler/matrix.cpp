// SPDX-License-Identifier: BSD-2-Clause-Patent
// The 8x8 matrices that the 32 threads of a simdgroup hold together, air.simdgroup_matrix_8x8_*. Each thread has two elements of a row
// beside each other.
#include "builtins.h"

namespace compiler {

namespace {

// Which two is not ours to choose: the kernels of MLX and of MPS work it out from the thread's number and fill the lanes themselves.
// From the highest, the number's bits are those of the row and of the pair as r2, p1, r1, r0, p0.
struct Place {
    nir_def *row, *pair;                               // the columns are 2 * pair and the next
    explicit Place(nir_builder *b) {
        nir_def *thread = nir_load_subgroup_invocation(b);
        row = nir_ior(b, nir_iand_imm(b, nir_ushr_imm(b, thread, 1), 3), nir_iand_imm(b, nir_ushr_imm(b, thread, 2), 4));
        pair = nir_ior(b, nir_iand_imm(b, thread, 1), nir_iand_imm(b, nir_ushr_imm(b, thread, 2), 2));
    }
};

// Where memory has the thread's elements. After the pointer, AIR 2.8 gives an extent, the elements from one column and from one row to the
// next, and the column and row to start at; earlier versions the elements in a row of memory, the origin in memory and whether to transpose.
std::pair<nir_deref_instr *, nir_deref_instr *> cells(const Call &c, unsigned pointer, llvm::Type *element) {
    auto *b = c.b();
    auto word = [&](unsigned i) { return nir_u2u32(b, c.def(pointer + i)); };
    nir_def *step, *origin;
    if (c.operand(pointer + 1)->getType()->isVectorTy()) step = word(2), origin = word(3);
    else {
        nir_def *transposed = c.def(pointer + 3);
        auto turned = [&](nir_def *x) { return nir_bcsel(b, transposed, nir_vec2(b, nir_channel(b, x, 1), nir_channel(b, x, 0)), x); };
        step = turned(nir_vec2(b, nir_imm_int(b, 1), word(1)));
        origin = turned(word(2));
    }
    const Place place(b);
    nir_def *at = nir_imul(b, nir_iadd(b, nir_vec2(b, nir_ishl_imm(b, place.pair, 1), place.row), origin), step);
    auto *start = c.t.deref(c.operand(pointer), element, c.t.layout.getABITypeAlign(element).value());
    auto after = [&](nir_deref_instr *d, nir_def *count) { return nir_build_deref_ptr_as_array(b, d, nir_u2uN(b, count, d->def.bit_size)); };
    auto *first = after(start, nir_iadd(b, nir_channel(b, at, 0), nir_channel(b, at, 1)));
    return {first, after(first, nir_channel(b, step, 0))};
}

}  // namespace

Value loadMatrix(const Call &c) {
    auto [first, second] = cells(c, 0, c.call.getType()->getScalarType());
    return {nir_vec2(c.b(), nir_load_deref(c.b(), first), nir_load_deref(c.b(), second))};
}

Value storeMatrix(const Call &c) {
    nir_def *x = c.def(0);
    auto [first, second] = cells(c, 1, c.operand(0)->getType()->getScalarType());
    nir_store_deref(c.b(), first, nir_channel(c.b(), x, 0), 1);
    nir_store_deref(c.b(), second, nir_channel(c.b(), x, 1), 1);
    return {};
}

Value filledMatrix(const Call &c) { return {nir_replicate(c.b(), c.def(0), 2)}; }

Value diagonalMatrix(const Call &c) {
    auto *b = c.b();
    nir_def *x = filledMatrix(c).def;
    const Place place(b);
    nir_def *offset = nir_isub(b, place.row, nir_ishl_imm(b, place.pair, 1));          // of the diagonal, from the first column
    return {nir_bcsel(b, nir_ieq(b, nir_replicate(b, offset, 2), nir_imm_ivec2(b, 0, 1)), x, nir_imm_zero(b, 2, x->bit_size))};
}

Value elementsPerThread(const Call &c) { return {c.t.fit(nir_imm_int(c.b(), 2), c.call.getType())}; }

Value elementCoordinates(const Call &c) {
    auto *b = c.b();
    const Place place(b);
    return {c.t.fit(nir_vec2(b, nir_iadd(b, nir_ishl_imm(b, place.pair, 1), nir_u2u32(b, c.def(0))), place.row), c.call.getType())};
}

// The threads that hold this one's columns in the other rows are at constant distances from it, by exclusive or, for which the hardware
// has one instruction. The right matrix comes that way, row (row ^ k) at the distance of k, and the left row is put into the same order.
Value multiplyAccumulate(const Call &c) {
    auto *b = c.b();
    llvm::Type *types[] = {c.operand(0)->getType(), c.operand(1)->getType(), c.operand(2)->getType(), c.call.getType()};
    const bool halves = llvm::all_of(types, [](llvm::Type *t) { return t->getScalarType()->isHalfTy(); });
    auto *between = halves ? types[0] : llvm::Type::getFloatTy(c.call.getContext());
    nir_def *left = convertFloat(b, c.def(0), types[0], between), *right = convertFloat(b, c.def(1), types[1], between), *sum = convertFloat(b, c.def(2), types[2], between);

    // Lane n of the row is element 2 * pair ^ n: pair ^ 1 is the thread beside this one, and pair ^ 2 eight further.
    nir_def *beside = nir_quad_swap_horizontal(b, left);
    nir_def *near = nir_vec4(b, nir_channel(b, left, 0), nir_channel(b, left, 1), nir_channel(b, beside, 0), nir_channel(b, beside, 1));
    nir_def *far = nir_shuffle_xor(b, near, nir_imm_int(b, 8)), *lanes[8];
    for (unsigned n = 0; n < 8; ++n) lanes[n] = nir_channel(b, n < 4 ? near : far, n & 3);
    nir_def *order = nir_vec(b, lanes, 8);
    const Place place(b);
    nir_def *wanted = nir_ixor(b, place.row, nir_ishl_imm(b, place.pair, 1));          // lane k from lane k ^ wanted
    for (unsigned bit = 1; bit < 8; bit <<= 1) {
        unsigned swapped[8];
        for (unsigned n = 0; n < 8; ++n) swapped[n] = n ^ bit;
        order = nir_bcsel(b, nir_test_mask(b, wanted, bit), nir_swizzle(b, order, swapped, 8), order);
    }
    for (unsigned k = 0; k < 8; ++k) {
        nir_def *row = k ? nir_shuffle_xor(b, right, nir_imm_int(b, (k & 3) << 1 | (k & 4) << 2)) : right;
        sum = nir_fadd(b, nir_fmul(b, nir_channel(b, order, k), row), sum);
    }
    return {convertFloat(b, sum, between, types[3])};
}

}  // namespace compiler
