# SPDX-License-Identifier: BSD-2-Clause-Patent
"""The 8x8 matrices that a simdgroup of 32 threads holds together, against plain ones worked out here."""
import random
import struct
import unittest

import air
import lab

LETTERS = {'float': 'f32', 'half': 'f16', 'bfloat': 'bf16'}
SMALL = '<2 x i64> <i64 8, i64 8>, <2 x i64> <i64 1, i64 8>, <2 x i64> zeroinitializer'         # eight elements in a row, from the first
# What MLX's and MPS's kernels take a thread's row and first column to be.
PLACE = '''%half = lshr i32 %lane, 1
%low = and i32 %half, 3
%fourth = lshr i32 %lane, 2
%high = and i32 %fourth, 4
%row = or i32 %low, %high
%eighth = and i32 %half, 4
%double = shl i32 %lane, 1
%beside = and i32 %double, 2
%column = or i32 %eighth, %beside
'''


def pack(t, values):
    if t == 'bfloat':
        return b''.join(struct.pack('<f', x)[2:] for x in values)
    return air.pack(t, values)


def unpack(t, data):
    if t == 'bfloat':
        return [struct.unpack('<f', bytes(2) + data[i:i + 2])[0] for i in range(0, len(data), 2)]
    return air.unpack(t, data)


def load(t, space=1):
    return f'@air.simdgroup_matrix_8x8_load.v64{LETTERS[t]}.p{space}{LETTERS[t]}'


def store(t):
    return f'@air.simdgroup_matrix_8x8_store.v64{LETTERS[t]}.p1{LETTERS[t]}'


def product(*types):
    return '@air.simdgroup_matrix_8x8_multiply_accumulate.' + '.'.join('v64' + LETTERS[t] for t in types)


def declare(*types):
    three = '<2 x i64>, <2 x i64>, <2 x i64>'
    return ''.join(f'declare <64 x {t}> {load(t)}(ptr addrspace(1), {three})\ndeclare void {store(t)}(<64 x {t}>, ptr addrspace(1), {three})\n' for t in types)


def declare_product(result, a, b, c):
    return f'declare <64 x {result}> {product(result, a, b, c)}(<64 x {a}>, <64 x {b}>, <64 x {c}>)\n'


def whole(seed, count=64):
    """Numbers so small that a sum of eight products is exact in every type."""
    return random.Random(seed).choices([float(n) for n in range(-4, 5)], k=count)


def sums(a, b, c):
    return [c[8 * i + j] + sum(a[8 * i + k] * b[8 * k + j] for k in range(8)) for i in range(8) for j in range(8)]


class Matrices(unittest.TestCase):
    def execute(self, body, buffers, declarations):
        """body over (type, values), in one simdgroup. Returns what the buffers hold then."""
        types = [t for t, _ in buffers]
        lanes = [{'bfloat': 'i16'}.get(t, t) for t in types]
        text = air.kernel(body, lanes, [], declarations, extra=[('i32 %lane', '!"air.thread_index_in_simdgroup"')])
        nir, header = lab.compile(air.assemble(text), lab.COMPUTE)
        self.assertEqual(32, header.threadExecutionWidth)
        memory = [lab.Buffer(pack(t, values)) for t, values in buffers]
        lab.dispatch(nir, header, lab.record(header, lab.Heap(), {n: m.address for n, m in enumerate(memory)}), (1, 1, 1), (32, 1, 1), simdgroup=32)
        return [unpack(t, m.bytes()) for t, m in zip(types, memory)]

    def test_load_and_store(self):
        """A row of memory has 20 elements, and the matrix starts at column 3 of row 2, transposed or not."""
        given, elements = [float(n) for n in range(300)], range(64)
        for t in LETTERS:
            for transposed in (False, True):
                far = [(n // 8 + 2) * 20 + n % 8 + 3 for n in elements]
                if transposed:
                    far = [far[n % 8 * 8 + n // 8] for n in elements]
                new = ('<2 x i64> <i64 8, i64 20>, <2 x i64> <i64 20, i64 1>, <2 x i64> <i64 2, i64 3>' if transposed else
                       '<2 x i64> <i64 20, i64 8>, <2 x i64> <i64 1, i64 20>, <2 x i64> <i64 3, i64 2>')
                old = f'i64 20, <2 x i64> <i64 3, i64 2>, i1 {int(transposed)}'
                for version, operands, types in ((2.8, new, '<2 x i64>, <2 x i64>, <2 x i64>'), (2.7, old, 'i64, <2 x i64>, i1')):
                    with self.subTest(t, transposed=transposed, air=version):
                        near = SMALL if version == 2.8 else 'i64 8, <2 x i64> zeroinitializer, i1 false'
                        _, loaded, stored = self.execute(f'''%m = call <64 x {t}> {load(t)}(ptr addrspace(1) %b0, {operands})
call void {store(t)}(<64 x {t}> %m, ptr addrspace(1) %b1, {near})
%n = call <64 x {t}> {load(t)}(ptr addrspace(1) %b0, {near})
call void {store(t)}(<64 x {t}> %n, ptr addrspace(1) %b2, {operands})''', [(t, [x % 251 for x in given]), (t, [0.0] * 64), (t, [-1.0] * 300)],
                                                         f'declare <64 x {t}> {load(t)}(ptr addrspace(1), {types})\ndeclare void {store(t)}(<64 x {t}>, ptr addrspace(1), {types})')
                        self.assertEqual([far[n] % 251 for n in elements], loaded)
                        self.assertEqual([float(far.index(n)) if n in far else -1.0 for n in range(300)], stored)

    def test_threadgroup_memory(self):
        a = whole(1)
        _, got = self.execute(f'''%second = add i32 %lane, 32
%y = getelementptr float, ptr addrspace(1) %b0, i32 %second
%other = load float, ptr addrspace(1) %y
%to = getelementptr [64 x float], ptr addrspace(3) @shared, i32 0, i32 %lane
%and = getelementptr [64 x float], ptr addrspace(3) @shared, i32 0, i32 %second
store float %x0, ptr addrspace(3) %to
store float %other, ptr addrspace(3) %and
call void @air.wg.barrier(i32 2, i32 1)
%m = call <64 x float> {load("float", 3)}(ptr addrspace(3) @shared, {SMALL})
call void {store("float")}(<64 x float> %m, ptr addrspace(1) %b1, {SMALL})''', [('float', a), ('float', [0.0] * 64)], declare('float') +
                              f'@shared = internal addrspace(3) global [64 x float] undef\ndeclare void @air.wg.barrier(i32, i32)\n'
                              f'declare <64 x float> {load("float", 3)}(ptr addrspace(3), <2 x i64>, <2 x i64>, <2 x i64>)')
        self.assertEqual(a, got)

    def test_filled_and_diagonal(self):
        for t in LETTERS:
            with self.subTest(t):
                value = '0xR4040' if t == 'bfloat' else '3.0'
                filled, diagonal = self.execute(''.join(f'%m{n} = call <64 x {t}> @air.simdgroup_matrix_8x8_{f}.v64{LETTERS[t]}.{LETTERS[t]}({t} {value})\n'
                                                        f'call void {store(t)}(<64 x {t}> %m{n}, ptr addrspace(1) %b{n}, {SMALL})\n' for n, f in enumerate(('init_filled', 'init_diag'))),
                                                [(t, [0.0] * 64)] * 2, declare(t) +
                                                ''.join(f'declare <64 x {t}> @air.simdgroup_matrix_8x8_{f}.v64{LETTERS[t]}.{LETTERS[t]}({t})\n' for f in ('init_filled', 'init_diag')))
                self.assertEqual([3.0] * 64, filled)
                self.assertEqual([3.0 * (n % 9 == 0) for n in range(64)], diagonal)

    def test_multiply_accumulate(self):
        a, b, c = whole(1), whole(2), whole(3)
        F, H, B = LETTERS
        for types in ((F, F, F, F), (H, H, H, H), (F, B, B, F), (F, F, H, F), (H, F, H, F), (B, B, B, B)):
            with self.subTest(types):
                body = ''.join(f'%m{n} = call <64 x {t}> {load(t)}(ptr addrspace(1) %b{n}, {SMALL})\n' for n, t in enumerate(types[1:]))
                body += (f'%m = call fast <64 x {types[0]}> {product(*types)}({", ".join(f"<64 x {t}> %m{n}" for n, t in enumerate(types[1:]))})\n'
                         f'call void {store(types[0])}(<64 x {types[0]}> %m, ptr addrspace(1) %b3, {SMALL})')
                *_, got = self.execute(body, [*zip(types[1:], (a, b, c)), (types[0], [0.0] * 64)], declare(*set(types)) + declare_product(*types))
                self.assertEqual(sums(a, b, c), got)

    def test_sum_in_a_loop(self):
        """As a kernel multiplies larger matrices: the sum goes around in a phi, and the threads fill the lanes by themselves."""
        turns, a, b = 5, whole(1, 320), whole(2, 320)
        reads = ''.join(f'''%at{n} = getelementptr float, ptr addrspace(1) %b{n}, i32 {start}
%v{n} = load <2 x float>, ptr addrspace(1) %at{n}, align 4
%w{n} = shufflevector <2 x float> %v{n}, <2 x float> poison, <64 x i32> <i32 0, i32 1{", i32 poison" * 62}>
''' for n, start in enumerate(('%inA', '%inB')))
        *_, got = self.execute(f'''{PLACE}%rowA = mul i32 %row, 40
%startA = add i32 %rowA, %column
%rowB = shl i32 %row, 3
%startB = add i32 %rowB, %column
%length = load i32, ptr addrspace(1) %b2
br label %loop
loop:
%turn = phi i32 [ 0, %0 ], [ %next, %loop ]
%sum = phi <64 x float> [ zeroinitializer, %0 ], [ %more, %loop ]
%step = shl i32 %turn, 3
%inA = add i32 %startA, %step
%down = shl i32 %turn, 6
%inB = add i32 %startB, %down
{reads}%more = call fast <64 x float> {product(*['float'] * 4)}(<64 x float> %w0, <64 x float> %w1, <64 x float> %sum)
%next = add i32 %turn, 1
%again = icmp slt i32 %next, %length
br i1 %again, label %loop, label %after
after:
call void {store("float")}(<64 x float> %more, ptr addrspace(1) %b3, {SMALL})''', [('float', a), ('float', b), ('i32', [turns] * 32), ('float', [0.0] * 64)],
                               declare('float') + declare_product(*['float'] * 4))
        self.assertEqual([sum(a[40 * i + k] * b[8 * k + j] for k in range(40)) for i in range(8) for j in range(8)], got)

    def test_private_memory(self):
        """Matrices in an array, one lane through a pointer, and lanes that nobody holds."""
        a = whole(1)
        *_, got = self.execute(f'''%array = alloca [3 x {{ <64 x float> }}]
%whole = getelementptr [3 x {{ <64 x float> }}], ptr %array, i32 0, i32 %x1, i32 0
%m = call <64 x float> {load("float")}(ptr addrspace(1) %b0, {SMALL})
store <64 x float> %m, ptr %whole
%second = getelementptr <64 x float>, ptr %whole, i32 0, i32 %x1
%value = load float, ptr %second
%new = fadd float %value, 1.0
store float %new, ptr %second
%changed = load <64 x float>, ptr %whole
%twice = fadd <64 x float> %changed, %changed
%beyond = insertelement <64 x float> %twice, float 100.0, i64 2
call void {store("float")}(<64 x float> %beyond, ptr addrspace(1) %b2, {SMALL})''', [('float', a), ('i32', [1] * 32), ('float', [0.0] * 64)], declare('float'))
        self.assertEqual([2 * (x + n % 2) for n, x in enumerate(a)], got)

    def test_element_coordinates(self):
        """Column and row of what a thread holds, where MLX and MPS have it."""
        name = '@air.simdgroup_matrix_8x8_get_'
        coordinates, own = self.execute(PLACE + f'''%n = call i16 {name}num_elements_per_thread()
%wide = zext i16 %n to i32
%first = call <2 x i16> {name}element_coordinates(i16 0)
%second = call <2 x i16> {name}element_coordinates(i16 1)
''' + ''.join(f'''%c{n} = extractelement <2 x i16> %{which}, i32 {k}
%v{n} = zext i16 %c{n} to i32
''' for n, (which, k) in enumerate((('first', 0), ('first', 1), ('second', 0), ('second', 1)))) + '''%r0 = insertelement <4 x i32> undef, i32 %v0, i32 0
%r1 = insertelement <4 x i32> %r0, i32 %v1, i32 1
%r2 = insertelement <4 x i32> %r1, i32 %v2, i32 2
%r3 = insertelement <4 x i32> %r2, i32 %v3, i32 3
store <4 x i32> %r3, ptr addrspace(1) %p0
%o0 = insertelement <4 x i32> undef, i32 %column, i32 0
%o1 = insertelement <4 x i32> %o0, i32 %row, i32 1
%next = add i32 %column, 1
%o2 = insertelement <4 x i32> %o1, i32 %next, i32 2
%o3 = insertelement <4 x i32> %o2, i32 %row, i32 3
store <4 x i32> %o3, ptr addrspace(1) %p1''', [('<4 x i32>', [(0,) * 4] * 32)] * 2, f'declare i16 {name}num_elements_per_thread()\ndeclare <2 x i16> {name}element_coordinates(i16)')
        self.assertEqual(own, coordinates)
        self.assertEqual(64, len({x[k:k + 2] for x in own for k in (0, 2)}))

    def test_larger_matrices(self):
        name = '@air.simdgroup_matrix_16x16x16_multiply_accumulate.f.f.v8f32.v8f32.v8f32.v8f32'
        with self.assertRaisesRegex(lab.Refused, 'simdgroup_matrix_16x16x16_multiply_accumulate.* is not supported'):
            self.execute(f'%m = call <8 x float> {name}(<8 x float> %x0, i1 false, <8 x float> %x0, i1 false, <8 x float> %x0)', [('<8 x float>', [(0.0,) * 8] * 32)],
                         f'declare <8 x float> {name}(<8 x float>, i1, <8 x float>, i1, <8 x float>)')


if __name__ == '__main__':
    unittest.main()
