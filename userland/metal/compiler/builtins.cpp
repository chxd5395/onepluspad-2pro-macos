// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "builtins.h"
#include "precise.h"

#include <cmath>
#include <unordered_map>

#include "compiler/nir/nir_builtin_builder.h"
#include "compiler/nir/nir_format_convert.h"

namespace compiler {

using llvm::dyn_cast, llvm::isa, llvm::StringRef;

std::optional<uint64_t> Call::constant(unsigned i) const {
    auto *c = i < count() ? dyn_cast<llvm::ConstantInt>(operand(i)) : nullptr;
    return c ? std::optional(c->getZExtValue()) : std::nullopt;
}

uint64_t Call::immediate(unsigned i) const {
    auto value = constant(i);
    if (!value) refuse("needs a constant operand");
    return *value;
}

void Call::refuse(const std::string &why) const { throw Refusal("The function " + call.getCalledOperand()->getName().str() + " " + why); }

// ---- conversions

// A conversion loses what its type cannot hold, also where fast math would let a conversion back undo it.
nir_def *convertNumber(nir_builder *b, nir_def *x, char from, char to, unsigned bits) {
    Exact exact(b);
    if (x->bit_size == 1 && from != 'f') {
        if (bits == 1) return x;
        nir_def *n = to == 'f' ? nir_b2fN(b, x, bits) : nir_b2iN(b, x, bits);
        return from == 's' ? to == 'f' ? nir_fneg(b, n) : nir_ineg(b, n) : n;
    }
    if (bits == 1) return from == 'f' ? nir_fneu_imm(b, x, 0) : nir_ine_imm(b, x, 0);
    if (from == 'f' && to == 'f') return nir_f2fN(b, x, bits);
    if (from == 'f') {
        // Out of range takes the nearest value of the type, and NaN zero. The hardware does that for 32 bits only.
        if (bits >= 32) return to == 'u' ? nir_f2uN(b, x, bits) : nir_f2iN(b, x, bits);
        nir_def *wide = to == 'u' ? nir_umin_imm(b, nir_f2u32(b, x), (1u << bits) - 1)
                                  : nir_iclamp(b, nir_f2i32(b, x), nir_imm_int(b, -(1 << (bits - 1))), nir_imm_int(b, (1 << (bits - 1)) - 1));
        return nir_u2uN(b, wide, bits);
    }
    if (to == 'f') return from == 'u' ? nir_u2fN(b, x, bits) : nir_i2fN(b, x, bits);
    return from == 'u' ? nir_u2uN(b, x, bits) : nir_i2iN(b, x, bits);
}

namespace {

nir_def *bfloatToFloat(nir_builder *b, nir_def *x) { return nir_ishl_imm(b, nir_u2u32(b, x), 16); }

nir_def *floatToBfloat(nir_builder *b, nir_def *x) {          // to nearest, ties to even
    nir_def *bits = nir_iadd(b, x, nir_iadd_imm(b, nir_iand_imm(b, nir_ushr_imm(b, x, 16), 1), 0x7fff));
    return nir_u2u16(b, nir_ushr_imm(b, nir_bcsel(b, nir_fneu(b, x, x), nir_imm_int(b, 0x7fc00000), bits), 16));
}

bool isBfloat(const llvm::Type *t) { return t->getScalarType()->isBFloatTy(); }

}  // namespace

nir_def *convertFloat(nir_builder *b, nir_def *x, const llvm::Type *from, const llvm::Type *to) {
    Exact exact(b);
    if (isBfloat(from)) x = bfloatToFloat(b, x);
    if (isBfloat(to)) return floatToBfloat(b, nir_f2f32(b, x));
    return to->getScalarType()->isHalfTy() && x->bit_size == 32 ? nir_f2f16_rtne(b, x) : nir_f2fN(b, x, to->getScalarSizeInBits());
}

namespace {

// convert.<kind>.<type>.<kind>.<type>[.<rounding>[.sat]]
Value convert(const Call &c) {
    llvm::SmallVector<StringRef, 8> parts;
    c.name.split(parts, '.');
    if (parts.size() < 5) c.refuse();
    const auto *from = c.operand(0)->getType(), *to = c.call.getType();
    if (parts[2].contains("f8") || parts[4].contains("f8")) c.refuse();
    nir_def *x = c.def(0);
    const char fromKind = parts[3][0], toKind = parts[1][0];
    if (fromKind == 'f' && toKind == 'f') return {convertFloat(c.b(), x, from, to)};
    if (isBfloat(from)) x = bfloatToFloat(c.b(), x);
    if (isBfloat(to)) return {floatToBfloat(c.b(), convertNumber(c.b(), x, fromKind, 'f', 32))};
    return {convertNumber(c.b(), x, fromKind, toKind, to->getScalarSizeInBits())};
}

// ---- arithmetic

using Arithmetic = nir_def *(*)(nir_builder *, nir_def **);

nir_def *like(nir_builder *b, nir_def *x, double value) { return nir_imm_floatN_t(b, value, x->bit_size); }
nir_def *polynomial(nir_builder *b, nir_def *x, std::initializer_list<double> highToLow) {
    nir_def *sum = nullptr;
    for (double k : highToLow) sum = sum ? nir_fadd_imm(b, nir_fmul(b, sum, x), k) : like(b, x, k);
    return sum;
}
nir_def *exponential(nir_builder *b, nir_def *x) { return nir_fexp2(b, nir_fmul_imm(b, x, M_LOG2E)); }
nir_def *logarithm(nir_builder *b, nir_def *x) { return nir_fmul_imm(b, nir_flog2(b, x), M_LN2); }

// The closed forms below cancel near zero, where the series is exact.
nir_def *nearZero(nir_builder *b, nir_def *x, double limit, std::initializer_list<double> oddSeries, nir_def *otherwise) {
    return nir_bcsel(b, nir_flt_imm(b, nir_fabs(b, x), limit), nir_fmul(b, x, polynomial(b, nir_fmul(b, x, x), oddSeries)), otherwise);
}
// These take the exponential of the magnitude.
nir_def *hyperbolicSine(nir_builder *b, nir_def *x, nir_def *e) {
    nir_def *far = nir_copysign(b, nir_fmul_imm(b, nir_fsub(b, e, nir_frcp(b, e)), 0.5), x);
    return nearZero(b, x, 1, {1.0 / 362880, 1.0 / 5040, 1.0 / 120, 1.0 / 6, 1}, far);
}
nir_def *hyperbolicCosine(nir_builder *b, nir_def *e) { return nir_fmul_imm(b, nir_fadd(b, e, nir_frcp(b, e)), 0.5); }
nir_def *hyperbolicTangent(nir_builder *b, nir_def *x) {
    const double one = x->bit_size == 16 ? 5 : 9;      // where the result rounds to it
    nir_def *bounded = nir_fclamp(b, x, like(b, x, -one), like(b, x, one)), *e = exponential(b, nir_fmul_imm(b, bounded, 2));
    nir_def *far = nir_fdiv(b, nir_fadd_imm(b, e, -1), nir_fadd_imm(b, e, 1));
    return nearZero(b, x, 0.25, {62.0 / 2835, -17.0 / 315, 2.0 / 15, -1.0 / 3, 1}, far);
}
nir_def *inverseHyperbolicTangent(nir_builder *b, nir_def *x) {
    nir_def *far = nir_fmul_imm(b, logarithm(b, nir_fdiv(b, nir_fadd_imm(b, x, 1), nir_fsub_imm(b, 1, x))), 0.5);
    return nearZero(b, x, 0.25, {1.0 / 9, 1.0 / 7, 1.0 / 5, 1.0 / 3, 1}, far);
}
// acos(|x|) = sqrt(1 - |x|) times a polynomial: Abramowitz and Stegun, Handbook of Mathematical Functions, 4.4.46.
nir_def *arccosineOfMagnitude(nir_builder *b, nir_def *y) {
    nir_def *p = polynomial(b, y, {-0.0012624911, 0.0066700901, -0.0170881256, 0.0308918810, -0.0501743046, 0.0889789874, -0.2145988016, 1.5707963050});
    return nir_fmul(b, nir_fsqrt(b, nir_fsub_imm(b, 1, y)), p);
}
nir_def *arccosine(nir_builder *b, nir_def *x) {
    nir_def *p = arccosineOfMagnitude(b, nir_fabs(b, x));
    return nir_bcsel(b, nir_flt_imm(b, x, 0), nir_fsub_imm(b, M_PI, p), p);
}
// Above a half by way of asin(x) = pi / 2 - 2 asin(sqrt((1 - x) / 2)). The polynomial is that of S. L. Moshier's Cephes.
nir_def *arcsine(nir_builder *b, nir_def *x) {
    nir_def *y = nir_fabs(b, x), *great = nir_flt(b, like(b, x, 0.5), y), *z = nir_bcsel(b, great, nir_fmul_imm(b, nir_fsub_imm(b, 1, y), 0.5), nir_fmul(b, y, y));
    y = nir_bcsel(b, great, nir_fsqrt(b, z), y);
    y = nir_fadd(b, y, nir_fmul(b, nir_fmul(b, y, z), polynomial(b, z, {4.2163199048e-2, 2.4181311049e-2, 4.5470025998e-2, 7.4953002686e-2, 1.6666752422e-1})));
    return nir_copysign(b, nir_bcsel(b, great, nir_fsub_imm(b, M_PI_2, nir_fmul_imm(b, y, 2)), y), x);
}
// The angle of (x, y), from the series of Abramowitz and Stegun 4.4.49 for the smaller coordinate over the larger.
nir_def *angle(nir_builder *b, nir_def *y, nir_def *x) {
    nir_def *rise = nir_fabs(b, y), *run = nir_fabs(b, x), *greater = nir_fmax(b, rise, run);
    nir_def *slope = nir_bcsel(b, nir_feq_imm(b, greater, 0), like(b, x, 0), nir_fdiv(b, nir_fmin(b, rise, run), greater));
    nir_def *p = polynomial(b, nir_fmul(b, slope, slope), {0.0028662257, -0.0161657367, 0.0429096138, -0.0752896400, 0.1065626393, -0.1420889944, 0.1999355085, -0.3333314528, 1});
    p = nir_fmul(b, p, slope);
    p = nir_bcsel(b, nir_flt(b, run, rise), nir_fsub_imm(b, M_PI_2, p), p);
    p = nir_bcsel(b, nir_flt_imm(b, x, 0), nir_fsub_imm(b, M_PI, p), p);
    return nir_copysign(b, p, y);
}
nir_def *roundAway(nir_builder *b, nir_def *x) {
    nir_def *whole = nir_ftrunc(b, x), *up = nir_fge_imm(b, nir_fabs(b, nir_fsub(b, x, whole)), 0.5);
    return nir_fadd(b, whole, nir_bcsel(b, up, nir_copysign(b, like(b, x, 1), x), like(b, x, 0)));
}
// Of x half turns. The reduction to a quarter turn is exact, so whole and half values come out exact too.
nir_def *withinTurn(nir_builder *b, nir_def *x) { return nir_fsub(b, x, nir_fmul_imm(b, nir_fround_even(b, nir_fmul_imm(b, x, 0.5)), 2)); }
nir_def *sineOfHalfTurns(nir_builder *b, nir_def *x) {
    nir_def *t = withinTurn(b, x), *mirrored = nir_copysign(b, nir_fsub_imm(b, 1, nir_fabs(b, t)), t);
    return nir_fsin(b, nir_fmul_imm(b, nir_bcsel(b, nir_flt(b, like(b, x, 0.5), nir_fabs(b, t)), mirrored, t), M_PI));
}
nir_def *slope(nir_builder *b, const precise::Wave &wave) { return nir_fdiv(b, wave.sine, wave.cosine); }
nir_def *cosineOfHalfTurns(nir_builder *b, nir_def *x) { return nir_fsin(b, nir_fmul_imm(b, nir_fsub_imm(b, 0.5, nir_fabs(b, withinTurn(b, x))), M_PI)); }
// The magnitude's power, with the sign of an odd integral power of a negative base.
nir_def *power(nir_builder *b, nir_def *x, nir_def *y, nir_def *magnitude) {
    nir_def *whole = nir_feq(b, y, nir_ftrunc(b, y)), *half = nir_fmul_imm(b, y, 0.5), *odd = nir_iand(b, whole, nir_fneu(b, half, nir_ftrunc(b, half)));
    nir_def *negative = nir_bcsel(b, odd, nir_fneg(b, magnitude), nir_bcsel(b, whole, magnitude, like(b, x, NAN)));
    nir_def *result = nir_bcsel(b, nir_flt_imm(b, x, 0), negative, magnitude);
    return nir_bcsel(b, nir_feq_imm(b, y, 0), like(b, x, 1), result);
}
nir_def *integralPower(nir_builder *b, nir_def *x, nir_def *n) {
    nir_def *y = nir_i2fN(b, n, x->bit_size);
    return power(b, x, y, nir_fpow(b, nir_fabs(b, x), y));
}
nir_def *root(nir_builder *b, nir_def *x, nir_def *n) {
    nir_def *magnitude = nir_fpow(b, nir_fabs(b, x), nir_frcp(b, nir_i2fN(b, n, x->bit_size)));
    nir_def *negative = nir_bcsel(b, nir_i2b(b, nir_iand_imm(b, n, 1)), nir_fneg(b, magnitude), like(b, x, NAN));
    return nir_bcsel(b, nir_flt_imm(b, x, 0), negative, magnitude);
}
nir_def *hypotenuse(nir_builder *b, nir_def *x, nir_def *y) {              // scaled, so that no square overflows
    nir_def *greater = nir_fmax(b, nir_fabs(b, x), nir_fabs(b, y)), *slope = nir_fdiv(b, nir_fmin(b, nir_fabs(b, x), nir_fabs(b, y)), greater);
    return nir_bcsel(b, nir_feq_imm(b, greater, 0), greater, nir_fmul(b, greater, nir_fsqrt(b, nir_fadd_imm(b, nir_fmul(b, slope, slope), 1))));
}
nir_def *logarithmOfOneAnd(nir_builder *b, nir_def *x) {
    nir_def *near = nir_fmul_imm(b, inverseHyperbolicTangent(b, nir_fdiv(b, x, nir_fadd_imm(b, x, 2))), 2);
    return nir_bcsel(b, nir_flt_imm(b, nir_fabs(b, x), 0.5), near, logarithm(b, nir_fadd_imm(b, x, 1)));
}
nir_def *inverseHyperbolicSine(nir_builder *b, nir_def *x) {
    nir_def *y = nir_fabs(b, x), *inverse = nir_frcp(b, y);
    nir_def *more = nir_fmul(b, y, nir_frcp(b, nir_fadd(b, inverse, nir_fsqrt(b, nir_fadd_imm(b, nir_fmul(b, inverse, inverse), 1)))));
    return nir_copysign(b, logarithmOfOneAnd(b, nir_fadd(b, y, more)), x);
}
nir_def *inverseHyperbolicCosine(nir_builder *b, nir_def *x) {
    nir_def *more = nir_fadd_imm(b, x, -1);
    return logarithmOfOneAnd(b, nir_fadd(b, more, nir_fmul(b, nir_fsqrt(b, more), nir_fsqrt(b, nir_fadd_imm(b, x, 1)))));
}
nir_def *exponentialLessOne(nir_builder *b, nir_def *x) {
    return nir_fmul(b, hyperbolicTangent(b, nir_fmul_imm(b, x, 0.5)), nir_fadd_imm(b, exponential(b, x), 1));
}
nir_def *exponentOf(nir_builder *b, nir_def *x) {
    return nir_bcsel(b, nir_feq_imm(b, x, 0), like(b, x, -INFINITY), nir_i2fN(b, nir_iadd_imm(b, nir_frexp_exp(b, x), -1), x->bit_size));
}
nir_def *remainder(nir_builder *b, nir_def *x, nir_def *y) { return nir_fsub(b, x, nir_fmul(b, y, nir_fround_even(b, nir_fdiv(b, x, y)))); }
nir_def *median(nir_builder *b, nir_def **x, nir_def *(*least)(nir_builder *, nir_def *, nir_def *), nir_def *(*greatest)(nir_builder *, nir_def *, nir_def *)) {
    return greatest(b, least(b, greatest(b, x[0], x[1]), x[2]), least(b, x[0], x[1]));
}
nir_def *leadingZeros(nir_builder *b, nir_def *x) {
    if (x->bit_size == 64) {
        nir_def *high = nir_unpack_64_2x32_split_y(b, x), *low = nir_unpack_64_2x32_split_x(b, x);
        return nir_bcsel(b, nir_ieq_imm(b, high, 0), nir_iadd_imm(b, leadingZeros(b, low), 32), leadingZeros(b, high));
    }
    return nir_isub_imm(b, x->bit_size - 1, nir_ufind_msb(b, nir_u2u32(b, x)));       // of zero, find_msb is -1
}
nir_def *trailingZeros(nir_builder *b, nir_def *x) {
    if (x->bit_size == 64) {
        nir_def *high = nir_unpack_64_2x32_split_y(b, x), *low = nir_unpack_64_2x32_split_x(b, x);
        return nir_bcsel(b, nir_ieq_imm(b, low, 0), nir_iadd_imm(b, trailingZeros(b, high), 32), trailingZeros(b, low));
    }
    return nir_umin_imm(b, nir_find_lsb(b, nir_u2u32(b, x)), x->bit_size);
}
nir_def *reversed(nir_builder *b, nir_def *x) {
    if (x->bit_size == 64)
        return nir_pack_64_2x32_split(b, nir_bitfield_reverse(b, nir_unpack_64_2x32_split_y(b, x)), nir_bitfield_reverse(b, nir_unpack_64_2x32_split_x(b, x)));
    return nir_u2uN(b, nir_ushr_imm(b, nir_bitfield_reverse(b, nir_u2u32(b, x)), 32 - x->bit_size), x->bit_size);
}
nir_def *lowBits(nir_builder *b, nir_def *count, unsigned size) {            // so many ones, up to the whole width
    nir_def *all = nir_imm_intN_t(b, -1, size);
    return nir_bcsel(b, nir_uge_imm(b, count, size), all, nir_inot(b, nir_ishl(b, all, count)));
}
nir_def *extractBits(nir_builder *b, nir_def **x, bool isSigned) {
    const unsigned size = x[0]->bit_size;
    nir_def *offset = nir_u2u32(b, x[1]), *count = nir_u2u32(b, x[2]);
    if (!isSigned) return nir_iand(b, nir_ushr(b, x[0], offset), lowBits(b, count, size));
    nir_def *left = nir_isub_imm(b, size, nir_iadd(b, offset, count)), *right = nir_isub_imm(b, size, count);
    return nir_bcsel(b, nir_ieq_imm(b, count, 0), nir_imm_intN_t(b, 0, size), nir_ishr(b, nir_ishl(b, x[0], left), right));
}
nir_def *insertBits(nir_builder *b, nir_def **x) {
    nir_def *offset = nir_u2u32(b, x[2]), *mask = nir_ishl(b, lowBits(b, nir_u2u32(b, x[3]), x[0]->bit_size), offset);
    return nir_ior(b, nir_iand(b, x[0], nir_inot(b, mask)), nir_iand(b, nir_ishl(b, x[1], offset), mask));
}
nir_def *multiplyAddSaturating(nir_builder *b, nir_def **x, bool isSigned) {
    const unsigned size = x[0]->bit_size;
    if (size > 32) throw Refusal("The function mad_sat is not supported for 64-bit integers");
    nir_def *wide[3];
    for (int i = 0; i < 3; ++i) wide[i] = isSigned ? nir_i2i64(b, x[i]) : nir_u2u64(b, x[i]);
    nir_def *sum = nir_iadd(b, nir_imul(b, wide[0], wide[1]), wide[2]);
    const uint64_t most = ~uint64_t(0) >> (64 - size + isSigned);
    sum = isSigned ? nir_iclamp(b, sum, nir_imm_int64(b, -int64_t(most) - 1), nir_imm_int64(b, most)) : nir_umin(b, sum, nir_imm_int64(b, most));
    return nir_u2uN(b, sum, size);
}
nir_def *shiftLeft(nir_builder *b, nir_def *high, nir_def *low, nir_def *by) {         // the top half of high:low shifted left
    const unsigned size = high->bit_size;
    nir_def *n = nir_iand_imm(b, nir_u2u32(b, by), size - 1);
    return nir_ior(b, nir_ishl(b, high, n), nir_ushr(b, nir_ushr_imm(b, low, 1), nir_isub_imm(b, size - 1, n)));
}
nir_def *shiftRight(nir_builder *b, nir_def *high, nir_def *low, nir_def *by) {        // the bottom half of high:low shifted right
    const unsigned size = high->bit_size;
    nir_def *n = nir_iand_imm(b, nir_u2u32(b, by), size - 1);
    return nir_ior(b, nir_ushr(b, low, n), nir_ishl(b, nir_ishl_imm(b, high, 1), nir_isub_imm(b, size - 1, n)));
}
nir_def *byteSwap(nir_builder *b, nir_def *x) {
    if (x->bit_size == 16) return nir_ior(b, nir_ishl_imm(b, x, 8), nir_ushr_imm(b, x, 8));
    if (x->bit_size == 64) return nir_pack_64_2x32_split(b, byteSwap(b, nir_unpack_64_2x32_split_y(b, x)), byteSwap(b, nir_unpack_64_2x32_split_x(b, x)));
    nir_def *pairs = nir_ior(b, nir_iand_imm(b, nir_ushr_imm(b, x, 8), 0x00ff00ff), nir_ishl_imm(b, nir_iand_imm(b, x, 0x00ff00ff), 8));
    return nir_ior(b, nir_ishl_imm(b, pairs, 16), nir_ushr_imm(b, pairs, 16));
}
nir_def *derivative(nir_builder *b, nir_def *x, nir_def *(*op)(nir_builder *, nir_def *)) { return nir_f2fN(b, op(b, nir_f2f32(b, x)), x->bit_size); }
nir_def *horizontal(nir_builder *b, nir_def *x) { return nir_ddx(b, x); }
nir_def *vertical(nir_builder *b, nir_def *x) { return nir_ddy(b, x); }

// ---- packed formats

struct Field {
    uint8_t offset, bits;
};
nir_def *unpackFields(nir_builder *b, nir_def *word, std::initializer_list<Field> fields, bool isSigned) {
    nir_def *lanes[4];
    unsigned n = 0;
    word = nir_u2u32(b, word);
    for (auto f : fields) {
        nir_def *top = nir_ishl_imm(b, word, 32 - f.offset - f.bits);
        nir_def *x = isSigned ? nir_i2f32(b, nir_ishr_imm(b, top, 32 - f.bits)) : nir_u2f32(b, nir_ushr_imm(b, top, 32 - f.bits));
        x = nir_fdiv_imm(b, x, (1u << (f.bits - isSigned)) - 1);
        lanes[n++] = isSigned ? nir_fmax(b, x, nir_imm_float(b, -1)) : x;
    }
    return nir_vec(b, lanes, n);
}
nir_def *packFields(nir_builder *b, nir_def *x, std::initializer_list<Field> fields, bool isSigned) {
    nir_def *word = nir_imm_int(b, 0);
    unsigned n = 0;
    x = nir_f2f32(b, x);
    for (auto f : fields) {
        const int most = (1 << (f.bits - isSigned)) - 1;
        nir_def *lane = nir_f2i32(b, nir_fround_even(b, nir_fmul_imm(b, nir_channel(b, x, n++), most)));    // saturates, and NaN is zero
        lane = nir_iclamp(b, lane, nir_imm_int(b, isSigned ? -most : 0), nir_imm_int(b, most));
        word = nir_ior(b, word, nir_ishl_imm(b, nir_iand_imm(b, lane, (1u << f.bits) - 1), f.offset));
    }
    return word;
}
nir_def *srgbColour(nir_builder *b, nir_def *x, nir_def *(*curve)(nir_builder *, nir_def *)) {       // alpha is linear
    return nir_vector_insert_imm(b, nir_pad_vec4(b, curve(b, nir_trim_vector(b, x, 3))), nir_channel(b, x, 3), 3);
}

constexpr std::initializer_list<Field> bytes4 = {{0, 8}, {8, 8}, {16, 8}, {24, 8}}, words2 = {{0, 16}, {16, 16}}, tens = {{0, 10}, {10, 10}, {20, 10}, {30, 2}},
                                       r5g6b5 = {{0, 5}, {5, 6}, {11, 5}};

template <Arithmetic function> Value arithmetic(const Call &c) {
    nir_def *operands[4] = {};
    for (unsigned i = 0; i < std::min(c.count(), 4u); ++i)
        if (!c.operand(i)->getType()->isPointerTy()) operands[i] = c.def(i);
    return {c.t.fit(function(c.b(), operands), c.call.getType())};
}

// ---- threads that run together

nir_def *lane(nir_builder *b) { return nir_load_subgroup_invocation(b); }
nir_def *isHelper(nir_builder *b) { return b->shader->info.stage == MESA_SHADER_FRAGMENT ? nir_is_helper_invocation(b, 1) : nir_imm_false(b); }
nir_def *quadStart(nir_builder *b) { return nir_iand_imm(b, lane(b), ~3); }
nir_def *ballot(nir_builder *b, nir_def *x) { return nir_u2u64(b, nir_channel(b, nir_ballot(b, 4, 32, x), 0)); }
nir_def *quadBallot(nir_builder *b, nir_def *x) { return nir_iand_imm(b, nir_u2u32(b, nir_ushr(b, ballot(b, x), quadStart(b))), 15); }

template <nir_op op, unsigned cluster> nir_def *reduce(nir_builder *b, nir_def **x) { return nir_reduce(b, x[0], .reduction_op = op, .cluster_size = cluster); }
template <nir_op op> nir_def *exclusive(nir_builder *b, nir_def **x) { return nir_exclusive_scan(b, x[0], .reduction_op = op); }
template <nir_op op> nir_def *inclusive(nir_builder *b, nir_def **x) { return nir_inclusive_scan(b, x[0], .reduction_op = op); }

// A count that all threads agree on, as Metal asks for, is one instruction for these; nir_shuffle takes a loop.
nir_def *down(nir_builder *b, nir_def *x, nir_def *count) { return nir_shuffle_down(b, x, nir_u2u32(b, count)); }
nir_def *up(nir_builder *b, nir_def *x, nir_def *count) { return nir_shuffle_up(b, x, nir_u2u32(b, count)); }
// Without a thread that far off Metal leaves the result open. MLX's reductions to an index count on one that does no harm: the thread's own.
nir_def *downWithin(nir_builder *b, nir_def *x, nir_def *count) {
    nir_def *there = nir_ult(b, nir_iadd(b, lane(b), nir_u2u32(b, count)), nir_load_subgroup_size(b));
    return nir_bcsel(b, there, down(b, x, count), x);
}
nir_def *upWithin(nir_builder *b, nir_def *x, nir_def *count) { return nir_bcsel(b, nir_uge(b, lane(b), nir_u2u32(b, count)), up(b, x, count), x); }

nir_def *fromQuadThread(nir_builder *b, nir_def *x, nir_def *index) {
    index = nir_u2u32(b, index);
    if (nir_def_is_const(index)) return nir_quad_broadcast(b, x, index);
    nir_def *value = nir_quad_broadcast(b, x, nir_imm_int(b, 3));
    for (int i = 2; i >= 0; --i) value = nir_bcsel(b, nir_ieq_imm(b, index, i), nir_quad_broadcast(b, x, nir_imm_int(b, i)), value);
    return value;
}
nir_def *quadNeighbour(nir_builder *b, nir_def *x, nir_def *count, bool above) {
    nir_def *at = nir_iand_imm(b, lane(b), 3), *n = nir_u2u32(b, count);
    return fromQuadThread(b, x, nir_iand_imm(b, above ? nir_iadd(b, at, n) : nir_isub(b, at, n), 3));
}

// The value of the thread so many lanes above or below, going around in segments of x[3] lanes; what comes around is taken from x[1].
nir_def *shuffleAndFill(nir_builder *b, nir_def **x, bool above) {
    nir_def *count = nir_u2u32(b, x[2]), *size = nir_u2u32(b, x[3]), *at = nir_umod(b, lane(b), size), *rest = nir_isub(b, size, count);
    nir_def *inner = above ? nir_uge(b, at, count) : nir_ult(b, nir_iadd(b, at, count), size), *sent = nir_bcsel(b, inner, x[0], x[1]);
    return above ? nir_bcsel(b, nir_ult(b, at, rest), down(b, sent, count), up(b, sent, rest)) : nir_bcsel(b, nir_uge(b, at, count), up(b, sent, count), down(b, sent, rest));
}
nir_def *quadShuffleAndFill(nir_builder *b, nir_def **x, bool above) {
    nir_def *count = nir_u2u32(b, x[2]), *last = nir_iadd_imm(b, nir_u2u32(b, x[3]), -1), *thread = nir_iand_imm(b, lane(b), 3), *at = nir_iand(b, thread, last);
    nir_def *inner = above ? nir_uge(b, at, count) : nir_uge(b, last, nir_iadd(b, at, count));
    nir_def *from = nir_iand(b, above ? nir_iadd(b, at, count) : nir_isub(b, at, count), last);
    return fromQuadThread(b, nir_bcsel(b, inner, x[0], x[1]), nir_ior(b, from, nir_iand(b, thread, nir_inot(b, last))));
}

// ---- memory

nir_variable_mode memories(uint64_t flags) {
    unsigned modes = 0;
    if (flags & 1) modes |= nir_var_mem_global | nir_var_mem_ssbo;
    if (flags & (2 | 8)) modes |= nir_var_mem_shared;
    if (flags & 4) modes |= nir_var_image;
    return nir_variable_mode(modes);
}

// The operands are flags and scope, with the memory order between them since AIR 2.9; scope 4 is the simdgroup.
// OpenCL hands on its own flags, with global and local memory the other way round and not always constant: it gets all memories.
Value barrier(const Call &c) {
    const bool ordered = c.count() == 3;
    const uint64_t scope = c.immediate(ordered ? 2 : 1);
    const bool simdgroup = ordered ? c.name.starts_with("simdgroup") : scope == 4;
    auto modes = memories(ordered ? c.immediate(0) : 1 | 2 | 4);
    nir_barrier(c.b(), .execution_scope = simdgroup ? SCOPE_SUBGROUP : SCOPE_WORKGROUP, .memory_scope = !modes ? SCOPE_NONE : scope == 4 ? SCOPE_SUBGROUP : SCOPE_WORKGROUP,
                .memory_semantics = modes ? NIR_MEMORY_ACQ_REL : nir_memory_semantics(0), .memory_modes = modes);
    return {};
}
Value fence(const Call &c) {
    auto *flags = dyn_cast<llvm::ConstantInt>(c.operand(0));                // OpenCL's may be a variable here too
    if (auto modes = memories(flags ? flags->getZExtValue() : 1 | 2 | 4); modes && c.immediate(1))
        nir_barrier(c.b(), .execution_scope = SCOPE_NONE, .memory_scope = c.immediate(2) == 2 ? SCOPE_DEVICE : SCOPE_WORKGROUP, .memory_semantics = NIR_MEMORY_ACQ_REL, .memory_modes = modes);
    return {};
}
Value fenceTexture(const Call &c) {
    nir_barrier(c.b(), .execution_scope = SCOPE_NONE, .memory_scope = SCOPE_INVOCATION, .memory_semantics = NIR_MEMORY_ACQ_REL, .memory_modes = nir_var_image);
    return {};
}

// atomic.<global|local>.<operation>[.<sign>].<type>
Value atomic(const Call &c) {
    static const std::unordered_map<std::string_view, nir_atomic_op> operations = {
        {"add.u", nir_atomic_op_iadd}, {"add.s", nir_atomic_op_iadd}, {"sub.u", nir_atomic_op_iadd}, {"sub.s", nir_atomic_op_iadd}, {"min.s", nir_atomic_op_imin},
        {"min.u", nir_atomic_op_umin}, {"max.s", nir_atomic_op_imax}, {"max.u", nir_atomic_op_umax}, {"and.u", nir_atomic_op_iand}, {"and.s", nir_atomic_op_iand},
        {"or.u", nir_atomic_op_ior}, {"or.s", nir_atomic_op_ior}, {"xor.u", nir_atomic_op_ixor}, {"xor.s", nir_atomic_op_ixor}, {"xchg", nir_atomic_op_xchg},
        {"add", nir_atomic_op_fadd}, {"sub", nir_atomic_op_fadd}, {"min", nir_atomic_op_fmin}, {"max", nir_atomic_op_fmax}};
    auto [memory, rest] = c.name.drop_front(strlen("atomic.")).split('.');
    auto operation = rest.rsplit('.').first;
    if (memory != "global" && memory != "local") c.refuse();
    auto *b = c.b();
    auto *t = operation == "store" ? c.operand(1)->getType() : c.call.getType()->isVoidTy() ? c.operand(1)->getType() : c.call.getType();
    if (t->getScalarSizeInBits() != 32) c.refuse("needs 64-bit atomics, which the GPU does not have");
    auto *cell = c.t.deref(c.operand(0), t);
    constexpr auto coherent = gl_access_qualifier(ACCESS_COHERENT | ACCESS_ATOMIC);
    if (operation == "load") return c.t.load(cell, t, coherent);
    if (operation == "store") return c.t.store(cell, t, c.t.get(c.operand(1)), coherent), Value{};
    if (operation == "cmpxchg.weak") {                 // returns the old value and also leaves it in the expected one
        auto *expected = c.t.deref(c.operand(1), t);
        nir_def *old = nir_deref_atomic_swap(b, 32, &cell->def, nir_load_deref(b, expected), c.def(2), .access = coherent, .atomic_op = nir_atomic_op_cmpxchg);
        nir_store_deref(b, expected, old, 1);
        return {old};
    }
    auto it = operations.find(std::string_view(operation));
    if (it == operations.end()) c.refuse();
    nir_def *x = c.def(1);
    if (operation.starts_with("sub")) x = t->isFloatTy() ? nir_fneg(b, x) : nir_ineg(b, x);
    return {nir_deref_atomic(b, 32, &cell->def, x, .access = coherent, .atomic_op = it->second)};
}

// load.device_coherent.<type>.<pointer>, load.system_coherent.volatile...
Value coherentLoad(const Call &c) {
    auto *t = c.call.getType();
    return c.t.load(c.t.deref(c.operand(0), t), t, ACCESS_COHERENT | (c.name.contains("volatile") ? ACCESS_VOLATILE : 0));
}
Value coherentStore(const Call &c) {
    auto *t = c.operand(0)->getType();
    c.t.store(c.t.deref(c.operand(1), t), t, c.t.get(c.operand(0)), ACCESS_COHERENT | (c.name.contains("volatile") ? ACCESS_VOLATILE : 0));
    return {};
}

template <bool overlapping> Value copyMemory(const Call &c) {
    auto &m = llvm::cast<llvm::CallBase>(c.call);
    c.t.copy(c.operand(0), c.operand(1), c.immediate(2), m.getParamAlign(0).valueOrOne().value(), m.getParamAlign(1).valueOrOne().value(), overlapping);
    return {};
}
Value fillMemory(const Call &c) {
    c.t.fill(c.operand(0), c.immediate(1), c.immediate(2), llvm::cast<llvm::CallBase>(c.call).getParamAlign(0).valueOrOne().value());
    return {};
}

// ---- the rest

Value nothing(const Call &) { return {}; }
Value first(const Call &c) { return c.t.get(c.operand(0)); }
Value zeroOf(const Call &c) { return c.t.zero(c.call.getType()); }
// A visible function table is a buffer of uint64_t, each a function's place in the linked functions, or zero.
Value functionPointer(const Call &c) {
    nir_def *slot = nir_iadd(c.b(), c.def(0), nir_ishl_imm(c.b(), nir_u2u64(c.b(), c.def(1)), 3));
    return {nir_u2u32(c.b(), nir_load_global(c.b(), 1, 64, slot, .access = gl_access_qualifier(ACCESS_NON_WRITEABLE | ACCESS_CAN_REORDER), .align_mul = 8))};
}
Value isZero(const Call &c) { return {nir_ieq_imm(c.b(), c.def(0), 0)}; }
Value discard(const Call &c) { return nir_demote(c.b()), Value{}; }

Value reverseBits(const Call &c) {
    nir_def *x = c.def(0);
    return {nir_ushr_imm(c.b(), reversed(c.b(), x), x->bit_size - c.call.getType()->getScalarSizeInBits())};      // LLVM swaps two flags as an i2
}
Value sineAndCosine(const Call &c) {
    nir_def *x = c.def(0);
    auto *t = c.call.getType();
    c.t.store(c.t.deref(c.operand(1), t), t, {nir_fcos(c.b(), x)}, 0);
    return {nir_fsin(c.b(), x)};
}
Value preciseSineAndCosine(const Call &c) {
    const auto wave = precise::wave(c.b(), c.def(0));
    auto *t = c.call.getType();
    c.t.store(c.t.deref(c.operand(1), t), t, {wave.cosine}, 0);
    return {wave.sine};
}
Value fraction(const Call &c) {                       // OpenCL's leaves the whole part in a second operand
    auto *b = c.b();
    nir_def *x = c.def(0);
    if (auto *t = c.call.getType(); c.count() == 2) c.t.store(c.t.deref(c.operand(1), t), t, {nir_ffloor(b, x)}, 0);
    return {nir_fmin(b, nir_ffract(b, x), like(b, x, x->bit_size == 16 ? 0x1.ffcp-1 : 0x1.fffffep-1))};
}
Value fractionAndExponent(const Call &c) {
    nir_def *x = c.def(0);
    auto *t = c.call.getType(), *exponent = llvm::cast<llvm::Type>(llvm::Type::getInt32Ty(c.call.getContext()));
    if (auto *v = dyn_cast<llvm::FixedVectorType>(t)) exponent = llvm::FixedVectorType::get(exponent, v->getNumElements());
    c.t.store(c.t.deref(c.operand(1), exponent), exponent, {nir_frexp_exp(c.b(), x)}, 0);
    return {nir_frexp_sig(c.b(), x)};
}

// Kernel attributes read by a program-scope variable: get_<name>.<type>, with the lane of a vector one as operand.
Value system(const Call &c, const char *attribute) {
    nir_def *x = c.t.systemValue(attribute);
    if (!x) c.refuse("does not exist in this kind of function");
    return {c.t.fit(c.count() ? nir_vector_extract(c.b(), x, nir_u2u32(c.b(), c.def(0))) : x, c.call.getType())};
}

using Emit = Value (*)(const Call &);

#define A(expression) arithmetic<[](nir_builder *b, nir_def **x) -> nir_def * { return (void)b, expression; }>
// Of NaN and a number they choose the number, also with fast math: shaders clamp what pow() makes of a negative number.
#define N(expression) A((Math(b, nir_fp_preserve_nan), expression))
#define S(attribute) [](const Call &c) -> Value { return system(c, attribute); }

// Those of 32-bit floats, by name without type, that differ from their fast_ form.
const std::unordered_map<std::string_view, Emit> &preciseTable() {
    static const std::unordered_map<std::string_view, Emit> entries = {
        {"sqrt", A(precise::squareRoot(b, x[0]))}, {"fmod", A(precise::remainder(b, x[0], x[1]))},
        {"exp", A(precise::exponential(b, x[0]))}, {"exp10", A(precise::powerOfTen(b, x[0]))},
        {"sinh", A(hyperbolicSine(b, x[0], precise::exponential(b, nir_fabs(b, x[0]))))}, {"cosh", A(hyperbolicCosine(b, precise::exponential(b, nir_fabs(b, x[0]))))},
        {"pow", A(power(b, x[0], x[1], precise::powerOfMagnitude(b, x[0], x[1])))}, {"powr", A(precise::powerOfMagnitude(b, x[0], x[1]))},
        {"sin", A(precise::wave(b, x[0]).sine)}, {"cos", A(precise::wave(b, x[0]).cosine)}, {"tan", A(slope(b, precise::wave(b, x[0])))}, {"sincos", preciseSineAndCosine},
        {"sinpi", A(precise::waveOfHalfTurns(b, x[0]).sine)}, {"cospi", A(precise::waveOfHalfTurns(b, x[0]).cosine)}, {"tanpi", A(slope(b, precise::waveOfHalfTurns(b, x[0])))}};
    return entries;
}

// By name without prefix, sign (where it does not matter) and type.
const std::unordered_map<std::string_view, Emit> &table() {
    static const std::unordered_map<std::string_view, Emit> entries = {
        // float
        {"fabs", A(nir_fabs(b, x[0]))}, {"floor", A(nir_ffloor(b, x[0]))}, {"ceil", A(nir_fceil(b, x[0]))}, {"trunc", A(nir_ftrunc(b, x[0]))},
        {"rint", A(nir_fround_even(b, x[0]))}, {"round", A(roundAway(b, x[0]))}, {"fract", fraction},
        {"sqrt", A(nir_fsqrt(b, x[0]))}, {"rsqrt", A(nir_frsq(b, x[0]))}, {"sign", A(nir_fsign(b, x[0]))}, {"saturate", N(nir_fsat(b, x[0]))},
        {"exp", A(exponential(b, x[0]))}, {"exp2", A(nir_fexp2(b, x[0]))}, {"exp10", A(nir_fexp2(b, nir_fmul_imm(b, x[0], M_LN10 / M_LN2)))},
        {"log", A(logarithm(b, x[0]))}, {"log2", A(nir_flog2(b, x[0]))}, {"log10", A(nir_fmul_imm(b, nir_flog2(b, x[0]), M_LN2 / M_LN10))},
        {"sin", A(nir_fsin(b, x[0]))}, {"cos", A(nir_fcos(b, x[0]))}, {"tan", A(nir_fdiv(b, nir_fsin(b, x[0]), nir_fcos(b, x[0])))},
        {"sinpi", A(sineOfHalfTurns(b, x[0]))}, {"cospi", A(cosineOfHalfTurns(b, x[0]))}, {"tanpi", A(nir_fdiv(b, sineOfHalfTurns(b, x[0]), cosineOfHalfTurns(b, x[0])))},
        {"asin", A(arcsine(b, x[0]))}, {"acos", A(arccosine(b, x[0]))}, {"atan", A(angle(b, x[0], like(b, x[0], 1)))}, {"atan2", A(angle(b, x[0], x[1]))},
        {"sinh", A(hyperbolicSine(b, x[0], exponential(b, nir_fabs(b, x[0]))))}, {"cosh", A(hyperbolicCosine(b, exponential(b, nir_fabs(b, x[0]))))},
        {"tanh", A(hyperbolicTangent(b, x[0]))}, {"asinh", A(inverseHyperbolicSine(b, x[0]))},
        {"acosh", A(inverseHyperbolicCosine(b, x[0]))}, {"atanh", A(inverseHyperbolicTangent(b, x[0]))},
        {"pow", A(power(b, x[0], x[1], nir_fpow(b, nir_fabs(b, x[0]), x[1])))}, {"powr", A(nir_fpow(b, x[0], x[1]))}, {"fmod", A(nir_fsub(b, x[0], nir_fmul(b, x[1], nir_ftrunc(b, nir_fdiv(b, x[0], x[1])))))},
        {"fdim", A(nir_fmax(b, nir_fsub(b, x[0], x[1]), like(b, x[0], 0)))}, {"copysign", A(nir_copysign(b, x[0], x[1]))}, {"ldexp", A(nir_ldexp(b, x[0], x[1]))},
        {"fmin", N(nir_fmin(b, x[0], x[1]))}, {"fmax", N(nir_fmax(b, x[0], x[1]))}, {"minnum", N(nir_fmin(b, x[0], x[1]))}, {"maxnum", N(nir_fmax(b, x[0], x[1]))},
        {"fmin3", N(nir_fmin(b, nir_fmin(b, x[0], x[1]), x[2]))}, {"fmax3", N(nir_fmax(b, nir_fmax(b, x[0], x[1]), x[2]))},
        {"fmedian3", N(median(b, x, nir_fmin, nir_fmax))}, {"clamp", N(nir_fmin(b, nir_fmax(b, x[0], x[1]), x[2]))}, {"mix", A(nir_flrp(b, x[0], x[1], x[2]))},
        {"fma", A(nir_ffma_weak(b, x[0], x[1], x[2]))}, {"fmuladd", A(nir_ffma_weak(b, x[0], x[1], x[2]))}, {"dot", A(nir_fdot(b, x[0], x[1]))},
        {"sincos", sineAndCosine}, {"frexp", fractionAndExponent},
        {"mad", A(nir_ffma_weak(b, x[0], x[1], x[2]))}, {"hypot", A(hypotenuse(b, x[0], x[1]))}, {"cbrt", A(nir_copysign(b, nir_fpow(b, nir_fabs(b, x[0]), like(b, x[0], 1.0 / 3)), x[0]))},
        {"pown", A(integralPower(b, x[0], x[1]))}, {"rootn", A(root(b, x[0], x[1]))}, {"remainder", A(remainder(b, x[0], x[1]))},
        {"log1p", A(logarithmOfOneAnd(b, x[0]))}, {"expm1", A(exponentialLessOne(b, x[0]))}, {"logb", A(exponentOf(b, x[0]))},
        {"asinpi", A(nir_fmul_imm(b, arcsine(b, x[0]), M_1_PI))}, {"acospi", A(nir_fmul_imm(b, arccosine(b, x[0]), M_1_PI))},
        {"atanpi", A(nir_fmul_imm(b, angle(b, x[0], like(b, x[0], 1)), M_1_PI))}, {"atan2pi", A(nir_fmul_imm(b, angle(b, x[0], x[1]), M_1_PI))},
        {"dfdx", A(derivative(b, x[0], horizontal))}, {"dfdy", A(derivative(b, x[0], vertical))},
        {"fwidth", A(nir_fadd(b, nir_fabs(b, derivative(b, x[0], horizontal)), nir_fabs(b, derivative(b, x[0], vertical))))},

        // integer
        {"abs", A(nir_iabs(b, x[0]))}, {"abs.u", A(x[0])}, {"abs_diff.u", A(nir_isub(b, nir_umax(b, x[0], x[1]), nir_umin(b, x[0], x[1])))},
        {"abs_diff.s", A(nir_isub(b, nir_imax(b, x[0], x[1]), nir_imin(b, x[0], x[1])))},
        {"min.s", A(nir_imin(b, x[0], x[1]))}, {"min.u", A(nir_umin(b, x[0], x[1]))}, {"max.s", A(nir_imax(b, x[0], x[1]))}, {"max.u", A(nir_umax(b, x[0], x[1]))},
        {"smin", A(nir_imin(b, x[0], x[1]))}, {"umin", A(nir_umin(b, x[0], x[1]))}, {"smax", A(nir_imax(b, x[0], x[1]))}, {"umax", A(nir_umax(b, x[0], x[1]))},
        {"min3.s", A(nir_imin(b, nir_imin(b, x[0], x[1]), x[2]))}, {"min3.u", A(nir_umin(b, nir_umin(b, x[0], x[1]), x[2]))},
        {"max3.s", A(nir_imax(b, nir_imax(b, x[0], x[1]), x[2]))}, {"max3.u", A(nir_umax(b, nir_umax(b, x[0], x[1]), x[2]))},
        {"median3.s", A(median(b, x, nir_imin, nir_imax))}, {"median3.u", A(median(b, x, nir_umin, nir_umax))},
        {"clamp.s", A(nir_iclamp(b, x[0], x[1], x[2]))}, {"clamp.u", A(nir_uclamp(b, x[0], x[1], x[2]))},
        {"add_sat.s", A(nir_iadd_sat(b, x[0], x[1]))}, {"add_sat.u", A(nir_uadd_sat(b, x[0], x[1]))}, {"sub_sat.s", A(nir_isub_sat(b, x[0], x[1]))},
        {"sub_sat.u", A(nir_usub_sat(b, x[0], x[1]))}, {"sadd.sat", A(nir_iadd_sat(b, x[0], x[1]))}, {"uadd.sat", A(nir_uadd_sat(b, x[0], x[1]))},
        {"ssub.sat", A(nir_isub_sat(b, x[0], x[1]))}, {"usub.sat", A(nir_usub_sat(b, x[0], x[1]))},
        {"hadd.s", A(nir_ihadd(b, x[0], x[1]))}, {"hadd.u", A(nir_uhadd(b, x[0], x[1]))}, {"rhadd.s", A(nir_irhadd(b, x[0], x[1]))}, {"rhadd.u", A(nir_urhadd(b, x[0], x[1]))},
        {"mul_hi.s", A(nir_imul_high(b, x[0], x[1]))}, {"mul_hi.u", A(nir_umul_high(b, x[0], x[1]))},
        {"mad_hi.s", A(nir_iadd(b, nir_imul_high(b, x[0], x[1]), x[2]))}, {"mad_hi.u", A(nir_iadd(b, nir_umul_high(b, x[0], x[1]), x[2]))},
        {"mad_sat.s", A(multiplyAddSaturating(b, x, true))}, {"mad_sat.u", A(multiplyAddSaturating(b, x, false))},
        {"rotate", A(shiftLeft(b, x[0], x[0], x[1]))}, {"fshl", A(shiftLeft(b, x[0], x[1], x[2]))}, {"fshr", A(shiftRight(b, x[0], x[1], x[2]))},
        {"popcount", A(nir_bit_count(b, x[0]))}, {"ctpop", A(nir_bit_count(b, x[0]))}, {"clz", A(leadingZeros(b, x[0]))}, {"ctlz", A(leadingZeros(b, x[0]))},
        {"ctz", A(trailingZeros(b, x[0]))}, {"cttz", A(trailingZeros(b, x[0]))}, {"reverse_bits", A(reversed(b, x[0]))}, {"bitreverse", reverseBits},
        {"bswap", A(byteSwap(b, x[0]))}, {"extract_bits.s", A(extractBits(b, x, true))}, {"extract_bits.u", A(extractBits(b, x, false))}, {"insert_bits", A(insertBits(b, x))},
        {"any", A(nir_bany(b, x[0]))}, {"all", A(nir_ball(b, x[0]))},
        {"any_msb", A(nir_b2i32(b, nir_bany(b, nir_ilt_imm(b, x[0], 0))))}, {"all_msb", A(nir_b2i32(b, nir_ball(b, nir_ilt_imm(b, x[0], 0))))},
        {"mul24", A(nir_imul(b, x[0], x[1]))}, {"mad24", A(nir_iadd(b, nir_imul(b, x[0], x[1]), x[2]))},

        // packed formats
        {"pack.unorm4x8", A(packFields(b, x[0], bytes4, false))}, {"unpack.unorm4x8", A(unpackFields(b, x[0], bytes4, false))},
        {"pack.snorm4x8", A(packFields(b, x[0], bytes4, true))}, {"unpack.snorm4x8", A(unpackFields(b, x[0], bytes4, true))},
        {"pack.unorm2x16", A(packFields(b, x[0], words2, false))}, {"unpack.unorm2x16", A(unpackFields(b, x[0], words2, false))},
        {"pack.snorm2x16", A(packFields(b, x[0], words2, true))}, {"unpack.snorm2x16", A(unpackFields(b, x[0], words2, true))},
        {"pack.unorm.rgb10a2", A(packFields(b, x[0], tens, false))}, {"unpack.unorm.rgb10a2", A(unpackFields(b, x[0], tens, false))},
        {"pack.snorm.rgb10a2", A(packFields(b, x[0], tens, true))}, {"unpack.snorm.rgb10a2", A(unpackFields(b, x[0], tens, true))},
        {"pack.unorm.rgb565", A(packFields(b, x[0], r5g6b5, false))}, {"unpack.unorm.rgb565", A(unpackFields(b, x[0], r5g6b5, false))},
        {"pack.unorm4x8.srgb", A(packFields(b, srgbColour(b, nir_f2f32(b, x[0]), nir_format_linear_to_srgb), bytes4, false))},
        {"unpack.unorm4x8.srgb", A(srgbColour(b, unpackFields(b, x[0], bytes4, false), nir_format_srgb_to_linear))},
        {"pack.unorm.rg11b10f", A(nir_format_pack_11f11f10f(b, nir_f2f32(b, x[0])))}, {"unpack.unorm.rg11b10f", A(nir_format_unpack_11f11f10f(b, x[0]))},
        {"pack.unorm.rgb9e5", A(nir_format_pack_r9g9b9e5(b, nir_f2f32(b, x[0])))}, {"unpack.unorm.rgb9e5", A(nir_format_unpack_r9g9b9e5(b, x[0]))},

        // simdgroups and quads
        {"is_uniform", A(nir_imm_false(b))}, {"simd_is_first", A(nir_elect(b, 1))}, {"simd_any", A(nir_vote_any(b, 1, x[0]))}, {"simd_all", A(nir_vote_all(b, 1, x[0]))},
        {"simd_ballot", A(ballot(b, x[0]))}, {"simd_active_threads_mask", A(ballot(b, nir_imm_true(b)))},
        {"simd_broadcast_first", A(nir_read_first_invocation(b, x[0]))}, {"simd_broadcast", A(nir_read_invocation(b, x[0], nir_u2u32(b, x[1])))},
        {"simd_shuffle", A(nir_shuffle(b, x[0], nir_u2u32(b, x[1])))}, {"simd_shuffle_xor", A(nir_shuffle_xor(b, x[0], nir_u2u32(b, x[1])))},
        {"simd_shuffle_down", A(downWithin(b, x[0], x[1]))}, {"simd_shuffle_up", A(upWithin(b, x[0], x[1]))},
        {"simd_shuffle_rotate_down", A(nir_rotate(b, x[0], nir_u2u32(b, x[1])))},
        {"simd_shuffle_rotate_up", A(nir_rotate(b, x[0], nir_isub(b, nir_load_subgroup_size(b), nir_u2u32(b, x[1]))))},
        {"simd_shuffle_and_fill_down", A(shuffleAndFill(b, x, true))}, {"simd_shuffle_and_fill_up", A(shuffleAndFill(b, x, false))},
        {"quad_shuffle_and_fill_down", A(quadShuffleAndFill(b, x, true))}, {"quad_shuffle_and_fill_up", A(quadShuffleAndFill(b, x, false))},
        {"simd_sum", A((reduce<nir_op_fadd, 0>(b, x)))}, {"simd_sum.s", A((reduce<nir_op_iadd, 0>(b, x)))}, {"simd_sum.u", A((reduce<nir_op_iadd, 0>(b, x)))},
        {"simd_product", A((reduce<nir_op_fmul, 0>(b, x)))}, {"simd_product.s", A((reduce<nir_op_imul, 0>(b, x)))}, {"simd_product.u", A((reduce<nir_op_imul, 0>(b, x)))},
        {"simd_min", A((reduce<nir_op_fmin, 0>(b, x)))}, {"simd_min.s", A((reduce<nir_op_imin, 0>(b, x)))}, {"simd_min.u", A((reduce<nir_op_umin, 0>(b, x)))},
        {"simd_max", A((reduce<nir_op_fmax, 0>(b, x)))}, {"simd_max.s", A((reduce<nir_op_imax, 0>(b, x)))}, {"simd_max.u", A((reduce<nir_op_umax, 0>(b, x)))},
        {"simd_and", A((reduce<nir_op_iand, 0>(b, x)))}, {"simd_or", A((reduce<nir_op_ior, 0>(b, x)))}, {"simd_xor", A((reduce<nir_op_ixor, 0>(b, x)))},
        {"simd_prefix_exclusive_sum", A(exclusive<nir_op_fadd>(b, x))}, {"simd_prefix_exclusive_sum.s", A(exclusive<nir_op_iadd>(b, x))}, {"simd_prefix_exclusive_sum.u", A(exclusive<nir_op_iadd>(b, x))},
        {"simd_prefix_inclusive_sum", A(inclusive<nir_op_fadd>(b, x))}, {"simd_prefix_inclusive_sum.s", A(inclusive<nir_op_iadd>(b, x))}, {"simd_prefix_inclusive_sum.u", A(inclusive<nir_op_iadd>(b, x))},
        {"simd_prefix_exclusive_product", A(exclusive<nir_op_fmul>(b, x))}, {"simd_prefix_exclusive_product.s", A(exclusive<nir_op_imul>(b, x))}, {"simd_prefix_exclusive_product.u", A(exclusive<nir_op_imul>(b, x))},
        {"simd_prefix_inclusive_product", A(inclusive<nir_op_fmul>(b, x))}, {"simd_prefix_inclusive_product.s", A(inclusive<nir_op_imul>(b, x))}, {"simd_prefix_inclusive_product.u", A(inclusive<nir_op_imul>(b, x))},
        {"quad_is_first", A(nir_ieq(b, nir_find_lsb(b, quadBallot(b, nir_imm_true(b))), nir_iand_imm(b, lane(b), 3)))},
        {"quad_any", A(nir_ine_imm(b, quadBallot(b, x[0]), 0))}, {"quad_all", A(nir_ieq_imm(b, quadBallot(b, nir_inot(b, x[0])), 0))},
        {"quad_ballot", A(quadBallot(b, x[0]))}, {"quad_active_threads_mask", A(quadBallot(b, nir_imm_true(b)))},
        {"quad_broadcast_first", A(fromQuadThread(b, x[0], nir_find_lsb(b, quadBallot(b, nir_imm_true(b)))))},
        {"quad_broadcast", A(fromQuadThread(b, x[0], x[1]))}, {"quad_shuffle", A(fromQuadThread(b, x[0], x[1]))},
        {"quad_shuffle_xor", A(fromQuadThread(b, x[0], nir_iand_imm(b, nir_ixor(b, lane(b), nir_u2u32(b, x[1])), 3)))},
        {"quad_shuffle_down", A(quadNeighbour(b, x[0], x[1], true))}, {"quad_shuffle_up", A(quadNeighbour(b, x[0], x[1], false))},
        {"quad_shuffle_rotate_down", A(quadNeighbour(b, x[0], x[1], true))}, {"quad_shuffle_rotate_up", A(quadNeighbour(b, x[0], x[1], false))},
        {"quad_sum", A((reduce<nir_op_fadd, 4>(b, x)))}, {"quad_sum.s", A((reduce<nir_op_iadd, 4>(b, x)))}, {"quad_sum.u", A((reduce<nir_op_iadd, 4>(b, x)))},
        {"quad_product", A((reduce<nir_op_fmul, 4>(b, x)))}, {"quad_product.s", A((reduce<nir_op_imul, 4>(b, x)))}, {"quad_product.u", A((reduce<nir_op_imul, 4>(b, x)))},
        {"quad_min", A((reduce<nir_op_fmin, 4>(b, x)))}, {"quad_min.s", A((reduce<nir_op_imin, 4>(b, x)))}, {"quad_min.u", A((reduce<nir_op_umin, 4>(b, x)))},
        {"quad_max", A((reduce<nir_op_fmax, 4>(b, x)))}, {"quad_max.s", A((reduce<nir_op_imax, 4>(b, x)))}, {"quad_max.u", A((reduce<nir_op_umax, 4>(b, x)))},
        {"quad_and", A((reduce<nir_op_iand, 4>(b, x)))}, {"quad_or", A((reduce<nir_op_ior, 4>(b, x)))}, {"quad_xor", A((reduce<nir_op_ixor, 4>(b, x)))},
        {"simd_is_helper_thread", A(isHelper(b))}, {"quad_is_helper_thread", A(isHelper(b))},

        // matrices of a simdgroup
        {"simdgroup_matrix_8x8_load", loadMatrix}, {"simdgroup_matrix_8x8_load_bf16", loadMatrix}, {"simdgroup_matrix_8x8_store", storeMatrix},
        {"simdgroup_matrix_8x8_store_bf16", storeMatrix}, {"simdgroup_matrix_8x8_init_filled", filledMatrix}, {"simdgroup_matrix_8x8_init_diag", diagonalMatrix},
        {"simdgroup_matrix_8x8_get_num_elements_per_thread", elementsPerThread}, {"simdgroup_matrix_8x8_get_element_coordinates", elementCoordinates},
        {"simdgroup_matrix_8x8_multiply_accumulate", multiplyAccumulate},

        // memory
        {"wg.barrier", barrier}, {"simdgroup.barrier", barrier}, {"atomic.fence", fence},
        {"memcpy", copyMemory<false>}, {"memmove", copyMemory<true>}, {"memset", fillMemory},

        // commands of an indirect command buffer; a barrier in one is for mesh draws alone
        {"reset_render_command", resetCommand}, {"set_vertex_buffer_render_command", setCommandVertexBuffer}, {"set_fragment_buffer_render_command", setCommandFragmentBuffer},
        {"draw_primitives_render_command", drawFromCommand}, {"draw_indexed_primitives_render_command", drawIndexedFromCommand},
        {"set_barrier_render_command", nothing}, {"clear_barrier_render_command", nothing},

        // function pointers
        {"get_function_pointer_visible_function_table", functionPointer}, {"is_null_visible_function_table", isZero}, {"get_null_visible_function_table", zeroOf},

        // fragments
        {"discard_fragment", discard}, {"get_num_samples", [](const Call &c) -> Value { return {c.t.fit(nir_imm_int(c.b(), std::max<unsigned>(c.t.key.samples, 1)), c.call.getType())}; }},

        // attributes read through program-scope variables
        {"get_global_id", S("thread_position_in_grid")}, {"get_local_id", S("thread_position_in_threadgroup")}, {"get_group_id", S("threadgroup_position_in_grid")},
        {"get_local_size", S("threads_per_threadgroup")}, {"get_global_size", S("threads_per_grid")}, {"get_num_groups", S("threadgroups_per_grid")},
        {"get_dispatch_threads_per_threadgroup", S("dispatch_threads_per_threadgroup")}, {"get_local_linear_id", S("thread_index_in_threadgroup")},
        {"get_thread_index_in_simdgroup", S("thread_index_in_simdgroup")}, {"get_simdgroup_index_in_threadgroup", S("simdgroup_index_in_threadgroup")},
        {"get_simdgroups_per_threadgroup", S("simdgroups_per_threadgroup")}, {"get_dispatch_simdgroups_per_threadgroup", S("dispatch_simdgroups_per_threadgroup")},
        {"get_thread_index_in_quadgroup", S("thread_index_in_quadgroup")}, {"get_quadgroup_index_in_threadgroup", S("quadgroup_index_in_threadgroup")},
        {"get_quadgroups_per_threadgroup", S("quadgroups_per_threadgroup")}, {"get_simdgroup_size", S("threads_per_simdgroup")},

        // what carries no work
        {"normalize_function_constant_predicate", first}, {"get_read_sampler", zeroOf},
        {"lifetime.start", nothing}, {"lifetime.end", nothing}, {"assume", nothing}, {"dbg.value", nothing}, {"dbg.declare", nothing}, {"dbg.label", nothing},
        {"experimental.noalias.scope.decl", nothing}, {"donothing", nothing},
    };
    return entries;
}
#undef A
#undef N
#undef S

// Families whose names go on with a shape, tried in order when the table has no entry.
constexpr std::pair<const char *, Emit> prefixes[] = {
    {"convert.", convert}, {"atomic.", atomic}, {"load.device_coherent", coherentLoad}, {"load.system_coherent", coherentLoad}, {"store.device_coherent", coherentStore},
    {"store.system_coherent", coherentStore}, {"get_null_texture", zeroOf}, {"get_null_depth", zeroOf}, {"is_null_texture", isZero}, {"is_null_depth", isZero},
    {"fence_texture", fenceTexture}, {"sample_", emitTexture}, {"read_", emitTexture}, {"write_texture", emitTexture}, {"gather_", emitTexture},
    {"atomic_", emitTexture}, {"calculate_", emitTexture}, {"get_width_", emitTexture}, {"get_height_", emitTexture}, {"get_depth_", emitTexture},
    {"get_array_size_", emitTexture}, {"get_num_mip_levels_", emitTexture}, {"get_num_samples_", emitTexture}};

// clamp.v3f32 -> clamp; a type is a letter p, v, i, f or bf and digits, with the pointee after a pointer's.
std::string withoutTypes(StringRef name) {
    std::string family;
    for (; !name.empty();) {
        auto [part, rest] = name.split('.');
        name = rest;
        auto t = part;
        auto letters = [&](StringRef prefix) {
            auto s = t;
            if (!s.consume_front(prefix) || s.empty() || !isdigit(s[0])) return false;
            t = s.drop_while([](char ch) { return isdigit(ch); });
            return true;
        };
        const bool pointer = letters("p"), vector = letters("v"), scalar = letters("i") || letters("f") || letters("bf");
        if (t.empty() && (pointer || vector || scalar)) continue;
        family += (family.empty() ? "" : ".") + part.str();
    }
    return family;
}

Emit find(StringRef name) {
    const bool fast = llvm::any_of(std::initializer_list<StringRef>{"fast_", "native_", "half_"}, [&](StringRef prefix) { return name.consume_front(prefix); });
    auto &entries = table();
    std::string family = withoutTypes(name);
    if (!fast && name.ends_with("f32"))
        if (auto it = preciseTable().find(family); it != preciseTable().end()) return it->second;
    if (auto it = entries.find(family); it != entries.end()) return it->second;
    if (auto base = StringRef(family); base.consume_back(".s") || base.consume_back(".u"))
        if (auto it = entries.find(std::string_view(base)); it != entries.end()) return it->second;
    for (auto [prefix, emit] : prefixes)
        if (name.starts_with(prefix)) return emit;
    return nullptr;
}

}  // namespace

Value emitBuiltin(Translator &t, const llvm::CallInst &call, StringRef name) {
    StringRef bare = name;
    if (!bare.consume_front("air.") && !bare.consume_front("llvm.")) throw Refusal("The function " + name.str() + " is not linked in");
    auto emit = find(bare);
    if (!emit) throw Refusal("The function " + name.str() + " is not supported");
    if (bare.starts_with("simd_") || bare.starts_with("simdgroup_matrix_")) t.stage.threadExecutionWidth = simdgroupThreads;
    return emit({t, call, bare});
}

}  // namespace compiler
