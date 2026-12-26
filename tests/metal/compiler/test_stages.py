# SPDX-License-Identifier: BSD-2-Clause-Patent
"""What connects stages with each other and with a draw: varyings, attachments, patches, linked functions."""
import math
import struct
import unittest

import air
import lab

R32F, RGBA32UI, RGBA32SI, RGBA32F, D32F = 100, 107, 108, 109, 126
SIZE = 16
VERTEX = '''define <{{ {types} }}> @corners(i32 %id{parameters}) {{
%one = icmp eq i32 %id, 1
%two = icmp eq i32 %id, 2
%x = select i1 %one, float 3.0, float -1.0
%y = select i1 %two, float 3.0, float -1.0
%p0 = insertelement <4 x float> <float 0.0, float 0.0, float 0.0, float 1.0>, float %x, i32 0
%p = insertelement <4 x float> %p0, float %y, i32 1
%r0 = insertvalue <{{ {types} }}> undef, <4 x float> %p, 0
{body}
}}
!air.vertex = !{{!0}}
!0 = !{{ptr @corners, !{{!{{!"air.position"}}{outputs}}}, !{{!{{i32 0, !"air.vertex_id"}}}}}}
'''


def corners(varyings=()):
    """A vertex function whose triangle covers the target. varyings: (type, constant, location or None)."""
    types = ['<4 x float>'] + [t for t, _, _ in varyings]
    whole = '<{ ' + ', '.join(types) + ' }>'
    body = [f'%r{n + 1} = insertvalue {whole} %r{n}, {t} {v}, {n + 1}' for n, (t, v, _) in enumerate(varyings)]
    outputs = ''.join(f', !{{!"air.vertex_output", !"v{n}"' + (f', !"air.location", i32 {at}' if at is not None else '') + '}' for n, (_, _, at) in enumerate(varyings))
    return VERTEX.format(types=', '.join(types), parameters='', body='\n'.join([*body, f'ret {whole} %r{len(varyings)}']), outputs=outputs)


def fragment(body, inputs, outputs=('!{!"air.render_target", i32 0, i32 0}',), returns='<4 x float>', declarations=''):
    """inputs: (parameter, metadata)."""
    metadata = ', '.join(f'!{{i32 {n}, {m}}}' for n, (_, m) in enumerate(inputs))
    return f'''{declarations}
define {returns} @shade({", ".join(p for p, _ in inputs)}) {{
{body}
}}
!air.fragment = !{{!0}}
!0 = !{{ptr @shade, !{{{", ".join(outputs)}}}, !{{{metadata}}}}}
'''


def varying(n, location):
    return f'!"air.fragment_input", !"v{n}", !"air.center", !"air.perspective", !"air.location", i32 {location}'


class Target:
    def __init__(self, heap, clear=(0.0,) * 4):
        self.slot = heap.texture(1, RGBA32F, 16, SIZE, SIZE)
        lab.upload(self.slot, struct.pack('<4f', *clear) * SIZE * SIZE)

    def pixels(self):
        data = lab.download(self.slot, SIZE * SIZE * 16)
        return [struct.unpack_from('<4f', data, 16 * n) for n in range(SIZE * SIZE)]


def draw(vertex, shade, targets, vertices=3, instances=1, tessellation=(0, 0, 0, 0), buffers=None, factors=b'', indices=None, color_codes=0, depth=-1, depth_compare=0):
    heap = lab.Heap()
    heap.next = max(t.slot for t in targets) + 2
    shade_nir, shade_header = lab.compile(air.assemble(shade), lab.FRAGMENT, color_codes=color_codes)
    vertex_nir, vertex_header = lab.compile(air.assemble(vertex), lab.VERTEX, tessellation=tessellation, varyings=shade_header.varyings)
    records = [lab.record(vertex_header, heap, buffers, factors=factors)[0], lab.record(shade_header, heap, buffers)[0]]
    d = lab.Draw(vertices=vertices, instances=instances, topology=3, width=SIZE, height=SIZE, layers=1, samples=1, depth=depth, depthCompare=depth_compare)
    for i in range(8):
        d.colours[i] = targets[i].slot if i < len(targets) else -1
    d.constants[0], d.constants[1] = records[0].address, records[1].address
    index = struct.pack(f'<{len(indices)}I', *indices) if indices else None
    d.indices = lab.c.cast(lab.c.c_char_p(index), lab.c.c_void_p)
    lab.gpu().gpu_draw(vertex_nir, len(vertex_nir), shade_nir, len(shade_nir), d)


class Varyings(unittest.TestCase):
    def test_locations_connect_the_stages_in_any_order(self):
        vertex = corners([('float', '1.0', 2), ('<2 x float>', '<float 2.0, float 3.0>', 0), ('half', '0xH4400', 1), ('float', '9.0', -1)])
        shade = fragment('''%c = fpext half %c1 to float
%r = insertelement <4 x float> undef, float %a, i32 0
%b0 = extractelement <2 x float> %b, i32 0
%b1 = extractelement <2 x float> %b, i32 1
%s = insertelement <4 x float> %r, float %b0, i32 1
%t = insertelement <4 x float> %s, float %b1, i32 2
%u = insertelement <4 x float> %t, float %c, i32 3
ret <4 x float> %u''', [('float %a', varying(0, 2)), ('half %c1', varying(2, 1)), ('<2 x float> %b', varying(1, 0))])
        target = Target(lab.Heap())
        draw(vertex, shade, [target])
        self.assertEqual({(1.0, 2.0, 3.0, 4.0)}, set(target.pixels()))

    def test_infinite_float_varyings_are_signed_max_finite(self):
        """Metal interpolates an infinite varying as the largest finite value of its sign; Adreno's bary.f returns NaN."""
        vertex = corners([('float', '0x7FF0000000000000', 0),
                          ('<3 x float>', '<float 0xFFF0000000000000, float 1.5, float 2.25>', 1)])
        shade = fragment('''%a0 = insertelement <4 x float> undef, float %a, i32 0
%b0 = extractelement <3 x float> %b, i32 0
%b1 = extractelement <3 x float> %b, i32 1
%b2 = extractelement <3 x float> %b, i32 2
%a1 = insertelement <4 x float> %a0, float %b0, i32 1
%a2 = insertelement <4 x float> %a1, float %b1, i32 2
%r = insertelement <4 x float> %a2, float %b2, i32 3
ret <4 x float> %r''', [('float %a', varying(0, 0)), ('<3 x float> %b', varying(1, 1))])
        target = Target(lab.Heap())
        draw(vertex, shade, [target])
        for pixel in target.pixels():
            self.assertEqual((3.4028234663852886e+38, -3.4028234663852886e+38, 1.5, 2.25), pixel)

    def test_infinite_half_varyings_are_infinite(self):
        vertex = corners([('half', '0xH7C00', 0), ('<2 x half>', '<half 0xH7C00, half 0xHFC00>', 1)])
        shade = fragment('''%f = fpext half %h to float
%v0 = extractelement <2 x half> %v, i32 0
%v1 = extractelement <2 x half> %v, i32 1
%f0 = fpext half %v0 to float
%f1 = fpext half %v1 to float
%r0 = insertelement <4 x float> undef, float %f, i32 0
%r1 = insertelement <4 x float> %r0, float %f0, i32 1
%r = insertelement <4 x float> %r1, float %f1, i32 2
ret <4 x float> %r''', [('half %h', varying(0, 0)), ('<2 x half> %v', varying(1, 1))])
        target = Target(lab.Heap())
        draw(vertex, shade, [target])
        for pixel in target.pixels():
            self.assertEqual((math.inf, math.inf, -math.inf), pixel[:3])

    def test_infinite_integer_varying_is_unchanged(self):
        vertex = corners([('i32', '-8388608', 0)])
        shade = fragment('%f = sitofp i32 %k to float\n%r = insertelement <4 x float> undef, float %f, i32 0\nret <4 x float> %r',
                         [('i32 %k', varying(0, 0))])
        target = Target(lab.Heap())
        draw(vertex, shade, [target])
        self.assertEqual({-8388608.0}, {pixel[0] for pixel in target.pixels()})

    def test_a_name_is_no_attribute(self):
        ramp = VERTEX.format(types='<4 x float>, float', parameters='', outputs=', !{!"air.vertex_output", !"v0", !"air.location", i32 0}',
                             body='%r1 = insertvalue <{ <4 x float>, float }> %r0, float %x, 1\nret <{ <4 x float>, float }> %r1')
        shade = fragment('%r = insertelement <4 x float> zeroinitializer, float %a, i32 0\nret <4 x float> %r', [('float %a', varying(0, 0) + ', !"air.arg_type_name", !"float", !"air.arg_name", !"flat"')])
        target = Target(lab.Heap())
        draw(ramp, shade, [target])
        self.assertAlmostEqual(-1 + 1 / SIZE, target.pixels()[0][0], 5)
        self.assertAlmostEqual(1 - 1 / SIZE, target.pixels()[SIZE - 1][0], 5)

    def test_names_connect_what_has_no_location(self):
        """As OpenGL's stages are: here the fragment function reads the vertex function's third output, then its first."""
        named = lambda n, how: f'!"air.fragment_input", !"v{n}", !"air.center", !"air.{how}"'
        vertex = corners([('float', '1.0', None), ('float', '9.0', None), ('<2 x i32>', '<i32 -2, i32 3>', None)])
        shade = fragment('''%f = sitofp <2 x i32> %b to <2 x float>
%w = shufflevector <2 x float> %f, <2 x float> undef, <4 x i32> <i32 0, i32 1, i32 2, i32 2>
%r = insertelement <4 x float> %w, float %a, i32 2
%s = insertelement <4 x float> %r, float 4.0, i32 3
ret <4 x float> %s''', [('<2 x i32> %b', named(2, 'flat')), ('float %a', named(0, 'perspective'))])
        target = Target(lab.Heap())
        draw(vertex, shade, [target])
        self.assertEqual({(-2.0, 3.0, 1.0, 4.0)}, set(target.pixels()))

    def test_an_input_nothing_connects_is_refused(self):
        shade = fragment('ret <4 x float> %a', [('<4 x float> %a', varying(0, -1) + ', !"air.arg_name", !"tint"')])
        with self.assertRaisesRegex(lab.Refused, 'tint has no location'):
            lab.compile(air.assemble(shade), lab.FRAGMENT)


class Positions(unittest.TestCase):
    def test_an_invariant_one_is_the_same_from_every_function(self):
        """A pass draws only where the depth equals what a pass of another function left, which also hands on a part of its product.
        Times 0.0008, the products of most vertices round differently in another order."""
        body = """%k = mul i32 %id, 7
%m = add i32 %k, 13
%n = add i32 %m, 4
%f = uitofp i32 %m to float
%g = uitofp i32 %n to float
%a = fmul fast float %f, %g
%b = fmul fast float %a, 0x3F4A36E2E0000000
"""
        whole = '<{ <4 x float>, float }>'
        place = '%q = insertelement <4 x float> %p, float %b, i32 2\n'
        first = VERTEX.format(types='<4 x float>', parameters='', body=body + place + '%r1 = insertvalue <{ <4 x float> }> %r0, <4 x float> %q, 0\nret <{ <4 x float> }> %r1', outputs='')
        second = VERTEX.format(types='<4 x float>, float', parameters='', outputs=', !{!"air.vertex_output", !"v0", !"air.location", i32 0}',
                               body=f'{body}{place}%r1 = insertvalue {whole} %r0, <4 x float> %q, 0\n%r2 = insertvalue {whole} %r1, float %a, 1\nret {whole} %r2')
        shade = fragment('ret <4 x float> <float 1.0, float 1.0, float 1.0, float 1.0>', [])
        heap = lab.Heap()
        target, depth = Target(heap), heap.texture(1, D32F, 4, SIZE, SIZE)
        always, equal = 7, 2
        first, second = (v.replace('!"air.position"', '!"air.position", !"air.invariant"') for v in (first, second))
        draw(first, fragment('ret <4 x float> zeroinitializer', []), [target], depth=depth, depth_compare=always)
        draw(second, shade, [target], depth=depth, depth_compare=equal)
        self.assertEqual({(1.0,) * 4}, set(target.pixels()))


class DepthTests(unittest.TestCase):
    def test_early_ones_keep_the_function_from_running(self):
        """A buffer is written by the fragments that are drawn although their depth never passes."""
        shade = fragment('store i32 1, ptr addrspace(1) %b\nret <4 x float> zeroinitializer', [('ptr addrspace(1) %b', '!"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write"')])
        for early in (0, 1):
            heap = lab.Heap()
            target, depth, memory = Target(heap), heap.texture(1, D32F, 4, SIZE, SIZE), lab.Buffer(bytes(4))
            never = 0
            draw(corners(), shade.replace('}}}', '}}, !"early_fragment_tests"}') if early else shade, [target], buffers={0: memory.address}, depth=depth, depth_compare=never)
            self.assertEqual(1 - early, memory.bytes()[0])


class Attachments(unittest.TestCase):
    def test_a_function_reads_what_the_attachments_hold(self):
        heap = lab.Heap()
        targets = [Target(heap, (0.25, 0.5, 1.0, 2.0)), Target(heap, (8.0, 0.0, 0.0, 1.0))]
        shade = fragment('''%s = fadd <4 x float> %a, %b
%r0 = insertvalue { <4 x float>, <4 x float> } undef, <4 x float> %s, 0
%r1 = insertvalue { <4 x float>, <4 x float> } %r0, <4 x float> %a, 1
ret { <4 x float>, <4 x float> } %r1''', [('<4 x float> %a', '!"air.render_target", i32 0'), ('<4 x float> %b', '!"air.render_target", i32 1')],
                         ('!{!"air.render_target", i32 0, i32 0}', '!{!"air.render_target", i32 1, i32 0}'), '{ <4 x float>, <4 x float> }')
        draw(corners(), shade, targets)
        self.assertEqual({(8.25, 0.5, 1.0, 3.0)}, set(targets[0].pixels()))
        self.assertEqual({(0.25, 0.5, 1.0, 2.0)}, set(targets[1].pixels()))


    def test_narrow_integers_keep_their_sign(self):
        for name, want in (('short4', (-1, -2, 3, -32768)), ('ushort4', (65535, 65534, 3, 32768))):
            heap = lab.Heap()
            target = Target(heap)
            target.slot = heap.texture(1, RGBA32SI, 16, SIZE, SIZE)
            shade = fragment('ret <4 x i16> <i16 -1, i16 -2, i16 3, i16 -32768>', [], (f'!{{!"air.render_target", i32 0, i32 0, !"air.arg_type_name", !"{name}"}}',), '<4 x i16>')
            draw(corners(), shade, [target])
            self.assertEqual(want, struct.unpack_from('<4i', lab.download(target.slot, SIZE * SIZE * 16)))

    def test_an_unused_attachment_is_not_read(self):
        shade = fragment('ret <4 x float> zeroinitializer', [('<4 x float> %a', '!"air.render_target", i32 0'), ('<4 x float> %b', '!"air.render_target", i32 1')])
        header = lab.compile(air.assemble(shade), lab.FRAGMENT)[1]
        self.assertEqual((0, 1), (header.readsAttachments, header.writesAttachments))

    def test_extended_range_is_written_as_codes(self):
        """See ColorCode: 0 plain, 1 coded, 2 coded times alpha, 3 without the constant."""
        shade = fragment('ret <4 x float> <float 1.0, float -0.5, float 0.25, float 0.5>', [])
        for code, constant in ((0, None), (1, 384 / 1023), (2, 192 / 1023), (3, 0)):
            target = Target(lab.Heap())
            draw(corners(), shade, [target], color_codes=code)
            want = [1.0, -0.5, 0.25] if constant is None else [x * 510 / 1023 + constant for x in (1.0, -0.5, 0.25)]
            for got, wanted in zip(target.pixels()[0], [*want, 0.5]):
                self.assertAlmostEqual(got, wanted, 6)

    def test_extended_range_is_read_as_colours(self):
        heap = lab.Heap()
        targets = [Target(heap, (894 / 1023, 129 / 1023, 384 / 1023, 0.0)), Target(heap)]
        shade = fragment('ret <4 x float> %a', [('<4 x float> %a', '!"air.render_target", i32 0')], ('!{!"air.render_target", i32 1, i32 0}',))
        draw(corners(), shade, targets, color_codes=1)
        for got, wanted in zip(targets[1].pixels()[0], (1.0, -0.5, 0.0, 1.0)):
            self.assertAlmostEqual(got, wanted, 6)


class Textures(unittest.TestCase):
    def test_a_gather_compares_each_texel(self):
        heap = lab.Heap()
        depth = heap.texture(1, D32F, 4, 4, 4)
        lab.upload(depth, struct.pack('<16f', *(n / 16 for n in range(16))))
        less = heap.sampler(lab.SamplerState(minFilter=1, magFilter=1, addressU=2, addressV=2, addressW=2, compareOp=1, maxAnisotropy=1))
        source = air.kernel("""%g = call { <4 x float>, i8 } @air.gather_compare_depth_2d.f32(ptr addrspace(1) %t, ptr addrspace(2) %s, i32 1, <2 x float> <float 0.5, float 0.5>, float 0.5625, i1 false, <2 x i32> zeroinitializer, i32 0)
%r0 = extractvalue { <4 x float>, i8 } %g, 0
%status = extractvalue { <4 x float>, i8 } %g, 1
%r1 = zext i8 %status to i32""", [], ['<4 x float>', 'i32'], 'declare { <4 x float>, i8 } @air.gather_compare_depth_2d.f32(ptr addrspace(1), ptr addrspace(2), i32, <2 x float>, float, i1, <2 x i32>, i32)',
                            extra=[('ptr addrspace(1) %t', '!"air.texture", !"air.location_index", i32 0, i32 1, !"air.sample"'), ('ptr addrspace(2) %s', '!"air.sampler", !"air.location_index", i32 0, i32 1')])
        nir, header = lab.compile(air.assemble(source), lab.COMPUTE)
        out, status = lab.Buffer(bytes(16)), lab.Buffer(bytes(4))
        lab.dispatch(nir, header, lab.record(header, heap, {0: out.address, 1: status.address}, {0: depth}, {0: less}), (1, 1, 1), (1, 1, 1))
        self.assertEqual((0.0, 1.0, 0.0, 0.0), struct.unpack('<4f', out.bytes()))       # texels 9, 10, 6 and 5 of sixteenths
        self.assertEqual(0, status.bytes()[0] & 1)                                      # nothing is missing


    def test_only_integers_are_not_filtered(self):
        heap = lab.Heap()
        image, colours = heap.texture(1, RGBA32UI, 16, 2, 1), heap.texture(1, RGBA32F, 16, 2, 1)
        lab.upload(image, struct.pack('<8I', 7, 0, 0, 0, 9, 0, 0, 0))
        lab.upload(colours, struct.pack('<8f', 0, 0, 0, 0, 8, 0, 0, 0))
        linear = 1 | 1 << 3 | 1 << 6 | 1 << 9 | 1 << 11
        operands = 'ptr addrspace(2) @s, <2 x float> <float 0.625, float 0.5>, i1 true, <2 x i32> zeroinitializer, i1 false, float 0.0, float 0.0, i32 0'
        parameters = 'ptr addrspace(1), ptr addrspace(2), <2 x float>, i1, <2 x i32>, i1, float, float, i32'
        source = air.kernel(f"""%x = call {{ <4 x i32>, i8 }} @air.sample_texture_2d.u.v4i32(ptr addrspace(1) %t, {operands})
%r0 = extractvalue {{ <4 x i32>, i8 }} %x, 0
%y = call {{ <4 x float>, i8 }} @air.sample_texture_2d.v4f32(ptr addrspace(1) %u, {operands})
%r1 = extractvalue {{ <4 x float>, i8 }} %y, 0""", [], ['<4 x i32>', '<4 x float>'], f"""@s = internal addrspace(2) constant i64 {linear}
!air.sampler_states = !{{!9}}
!9 = !{{!"air.sampler_state", ptr addrspace(2) @s}}
declare {{ <4 x i32>, i8 }} @air.sample_texture_2d.u.v4i32({parameters})
declare {{ <4 x float>, i8 }} @air.sample_texture_2d.v4f32({parameters})""",
                            extra=[(f'ptr addrspace(1) %{name}', f'!"air.texture", !"air.location_index", i32 {n}, i32 1, !"air.sample"') for n, name in enumerate('tu')])
        nir, header = lab.compile(air.assemble(source), lab.COMPUTE)
        self.assertEqual(2, header.constantSamplers)
        out = [lab.Buffer(bytes(16)) for _ in range(2)]
        lab.dispatch(nir, header, lab.record(header, heap, {0: out[0].address, 1: out[1].address}, {0: image, 1: colours}), (1, 1, 1), (1, 1, 1))
        self.assertEqual((9, 0, 0, 0), struct.unpack('<4I', out[0].bytes()))
        self.assertEqual((6, 0, 0, 0), struct.unpack('<4f', out[1].bytes()))

    def test_a_sampler_filters_by_a_spline(self):
        source = air.kernel("""%x = call { <4 x float>, i8 } @air.sample_texture_2d.v4f32(ptr addrspace(1) %t, ptr addrspace(2) @s, <2 x float> zeroinitializer, i1 true, <2 x i32> zeroinitializer, i1 false, float 0.0, float 0.0, i32 0)
%r0 = extractvalue { <4 x float>, i8 } %x, 0""", [], ['<4 x float>'], f"""@s = internal addrspace(2) constant i64 {2 << 9 | 2 << 11}
!air.sampler_states = !{{!9}}
!9 = !{{!"air.sampler_state", ptr addrspace(2) @s}}
declare {{ <4 x float>, i8 }} @air.sample_texture_2d.v4f32(ptr addrspace(1), ptr addrspace(2), <2 x float>, i1, <2 x i32>, i1, float, float, i32)""",
                            extra=[('ptr addrspace(1) %t', '!"air.texture", !"air.location_index", i32 0, i32 1, !"air.sample"')])
        written = lab.compile(air.assemble(source), lab.COMPUTE)[1].constantSampler[0]
        self.assertEqual((2, 2), (written.magFilter, written.minFilter))        # filterCubic; the software driver has no such filter

    def test_a_cube_is_read_by_face(self):
        heap = lab.Heap()
        cube = heap.texture(3, R32F, 4, 8, 8, layers=6, levels=2)
        for face in range(6):
            for level in range(2):
                size = 8 >> level
                lab.upload(cube, struct.pack(f'<{size * size}f', *(1000 * face + 100 * level + n for n in range(size * size))), level, face)
        source = air.kernel("""%x = and i32 %i, 7
%y0 = lshr i32 %i, 3
%y = and i32 %y0, 7
%face = lshr i32 %i, 6
%at0 = insertelement <2 x i32> undef, i32 %x, i32 0
%at = insertelement <2 x i32> %at0, i32 %y, i32 1
%half = lshr <2 x i32> %at, <i32 1, i32 1>
%r0 = call <4 x float> @air.read_texture_cube.v4f32(ptr addrspace(1) %t, <2 x i32> %at, i32 %face, i32 0, i32 1)
%r1 = call <4 x float> @air.read_texture_cube.v4f32(ptr addrspace(1) %t, <2 x i32> %half, i32 %face, i32 1, i32 1)""", [], ['<4 x float>'] * 2,
                            'declare <4 x float> @air.read_texture_cube.v4f32(ptr addrspace(1), <2 x i32>, i32, i32, i32)',
                            extra=[('ptr addrspace(1) %t', '!"air.texture", !"air.location_index", i32 0, i32 1, !"air.read"')])
        nir, header = lab.compile(air.assemble(source), lab.COMPUTE)
        out = [lab.Buffer(bytes(16 * 384)) for _ in range(2)]
        lab.dispatch(nir, header, lab.record(header, heap, {0: out[0].address, 1: out[1].address}, {0: cube}), (6, 1, 1), (64, 1, 1))
        first, second = ([v[0] for v in air.unpack('<4 x float>', o.bytes())] for o in out)
        self.assertEqual([1000 * (n >> 6) + (n & 63) for n in range(384)], first)
        self.assertEqual([1000 * (n >> 6) + 100 + (n >> 4 & 3) * 4 + (n >> 1 & 3) for n in range(384)], second)

    def test_each_level_is_written(self):
        heap = lab.Heap()
        pyramid, cube, other = heap.texture(1, R32F, 4, 4, 4, levels=3), heap.texture(3, R32F, 4, 4, 4, layers=6, levels=3), heap.texture(1, R32F, 4, 4, 4)
        source = air.kernel("""%a = uitofp i32 %i to float
%v = insertelement <4 x float> zeroinitializer, float %a, i32 0
call void @air.write_texture_2d.v4f32(ptr addrspace(1) %t, <2 x i32> zeroinitializer, <4 x float> %v, i32 %i, i32 2)
call void @air.write_texture_cube.v4f32(ptr addrspace(1) %u, <2 x i32> zeroinitializer, i32 4, <4 x float> %v, i32 %i, i32 2)
%r0 = add i32 0, 0""", [], ['i32'], """declare void @air.write_texture_2d.v4f32(ptr addrspace(1), <2 x i32>, <4 x float>, i32, i32)
declare void @air.write_texture_cube.v4f32(ptr addrspace(1), <2 x i32>, i32, <4 x float>, i32, i32)""",
                            extra=[(f'ptr addrspace(1) %{name}', f'!"air.texture", !"air.location_index", i32 {n}, i32 1, !"air.write"') for n, name in enumerate('tu')])
        nir, header = lab.compile(air.assemble(source), lab.COMPUTE)
        out = lab.Buffer(bytes(12))
        lab.dispatch(nir, header, lab.record(header, heap, {0: out.address}, {0: pyramid, 1: cube}), (1, 1, 1), (3, 1, 1))
        first = lambda slot, layer, level: struct.unpack_from('<f', lab.download(slot, (4 >> level) ** 2 * 4, level, layer))[0]
        self.assertEqual([0, 1, 2], [first(pyramid, 0, level) for level in range(3)])
        self.assertEqual([0, 1, 2], [first(cube, 4, level) for level in range(3)])
        self.assertEqual([0] * 3, [first(cube, 3, level) for level in range(3)])
        self.assertEqual(0, first(other, 0, 0))

    def test_each_level_is_read_back(self):
        heap = lab.Heap()
        pyramid = heap.texture(1, R32F, 4, 4, 4, levels=3)
        for level in range(3):
            lab.upload(pyramid, struct.pack('<f', level + 1) * (4 >> level) ** 2, level)
        source = air.kernel('%t0 = call <4 x float> @air.read_texture_2d.v4f32(ptr addrspace(1) %t, <2 x i32> zeroinitializer, i32 %i, i32 3)\n%r0 = extractelement <4 x float> %t0, i32 0', [], ['float'],
                            'declare <4 x float> @air.read_texture_2d.v4f32(ptr addrspace(1), <2 x i32>, i32, i32)',
                            extra=[('ptr addrspace(1) %t', '!"air.texture", !"air.location_index", i32 0, i32 1, !"air.read_write"')])
        nir, header = lab.compile(air.assemble(source), lab.COMPUTE)
        out = lab.Buffer(bytes(12))
        lab.dispatch(nir, header, lab.record(header, heap, {0: out.address}, {0: pyramid}), (1, 1, 1), (3, 1, 1))
        self.assertEqual((1, 2, 3), struct.unpack('<3f', out.bytes()))

    def test_a_branch_chooses_between_constexpr_samplers(self):
        heap = lab.Heap()
        colours = heap.texture(1, RGBA32F, 16, 2, 1)
        lab.upload(colours, struct.pack('<8f', 0, 0, 0, 0, 8, 0, 0, 0))
        nearest, linear = 1 | 1 << 3 | 1 << 6, 1 | 1 << 3 | 1 << 6 | 1 << 9 | 1 << 11
        source = air.kernel("""%even = icmp eq i32 %i, 0
br i1 %even, label %one, label %other
one:
br label %end
other:
br label %end
end:
%s = phi ptr addrspace(2) [ @nearest, %one ], [ @linear, %other ]
%x = call { <4 x float>, i8 } @air.sample_texture_2d.v4f32(ptr addrspace(1) %t, ptr addrspace(2) %s, <2 x float> <float 0.625, float 0.5>, i1 true, <2 x i32> zeroinitializer, i1 false, float 0.0, float 0.0, i32 0)
%r0 = extractvalue { <4 x float>, i8 } %x, 0""", [], ['<4 x float>'], f"""@nearest = internal addrspace(2) constant i64 {nearest}
@linear = internal addrspace(2) constant i64 {linear}
!air.sampler_states = !{{!8, !9}}
!8 = !{{!"air.sampler_state", ptr addrspace(2) @nearest}}
!9 = !{{!"air.sampler_state", ptr addrspace(2) @linear}}
declare {{ <4 x float>, i8 }} @air.sample_texture_2d.v4f32(ptr addrspace(1), ptr addrspace(2), <2 x float>, i1, <2 x i32>, i1, float, float, i32)""",
                            extra=[('ptr addrspace(1) %t', '!"air.texture", !"air.location_index", i32 0, i32 1, !"air.sample"')])
        nir, header = lab.compile(air.assemble(source), lab.COMPUTE)
        out = lab.Buffer(bytes(32))
        lab.dispatch(nir, header, lab.record(header, heap, {0: out.address}, {0: colours}), (1, 1, 1), (2, 1, 1))
        self.assertEqual([8, 6], [v[0] for v in air.unpack('<4 x float>', out.bytes())])

    def test_an_array_is_indexed_while_the_function_runs(self):
        heap = lab.Heap()
        images = [heap.texture(1, RGBA32F, 16, 1, 1) for _ in range(5)]
        for n, image in enumerate(images):
            lab.upload(image, struct.pack('<4f', n, 0, 0, 0))
        source = air.kernel("""%k = zext i32 %i to i64
%p = getelementptr [4 x { ptr addrspace(1) }], ptr %many, i64 0, i64 %k, i32 0
%t = load ptr addrspace(1), ptr %p
%r0 = call <4 x float> @air.read_texture_2d.v4f32(ptr addrspace(1) %t, <2 x i32> zeroinitializer, i32 0, i32 1)
%q = getelementptr [4 x { ptr addrspace(1) }], ptr %many, i64 0, i64 2, i32 0
%u = load ptr addrspace(1), ptr %q
%r1 = call <4 x float> @air.read_texture_2d.v4f32(ptr addrspace(1) %u, <2 x i32> zeroinitializer, i32 0, i32 1)""", [], ['<4 x float>'] * 2,
                            'declare <4 x float> @air.read_texture_2d.v4f32(ptr addrspace(1), <2 x i32>, i32, i32)',
                            extra=[('ptr byval([4 x ptr addrspace(1)]) %many', '!"air.texture", !"air.location_index", i32 1, i32 4, !"air.read"')])
        nir, header = lab.compile(air.assemble(source), lab.COMPUTE)
        out = [lab.Buffer(bytes(64)) for _ in range(2)]
        lab.dispatch(nir, header, lab.record(header, heap, {0: out[0].address, 1: out[1].address}, dict(enumerate(images))), (1, 1, 1), (4, 1, 1))
        first, second = ([v[0] for v in air.unpack('<4 x float>', o.bytes())] for o in out)
        self.assertEqual(([1, 2, 3, 4], [3] * 4), (first, second))


class Resources(unittest.TestCase):
    def test_the_address_of_an_array_is_kept(self):
        source = air.kernel("""%kept = alloca { ptr addrspace(8), i64, ptr addrspace(8) }
%buffers = addrspacecast ptr %many to ptr addrspace(8)
store ptr addrspace(8) %buffers, ptr %kept
%images = addrspacecast ptr %pictures to ptr addrspace(8)
%place = getelementptr { ptr addrspace(8), i64, ptr addrspace(8) }, ptr %kept, i32 0, i32 2
store ptr addrspace(8) %images, ptr %place
%list = load ptr addrspace(8), ptr %kept
%k = zext i32 %i to i64
%p = getelementptr ptr addrspace(1), ptr addrspace(8) %list, i64 %k
%one = load ptr addrspace(1), ptr addrspace(8) %p
%r0 = load i32, ptr addrspace(1) %one
%shown = load ptr addrspace(8), ptr %place
%q = getelementptr ptr addrspace(1), ptr addrspace(8) %shown, i64 %k
%image = load ptr addrspace(1), ptr addrspace(8) %q
%r1 = call <4 x float> @air.read_texture_2d.v4f32(ptr addrspace(1) %image, <2 x i32> zeroinitializer, i32 0, i32 1)
%odd = trunc i32 %i to i1
%either = select i1 %odd, ptr addrspace(8) %buffers, ptr addrspace(8) %list
%s = getelementptr ptr addrspace(1), ptr addrspace(8) %either, i64 1
%second = load ptr addrspace(1), ptr addrspace(8) %s
%r2 = load i32, ptr addrspace(1) %second""", [], ['i32', '<4 x float>', 'i32'], 'declare <4 x float> @air.read_texture_2d.v4f32(ptr addrspace(1), <2 x i32>, i32, i32)',
                            extra=[('ptr byval([3 x ptr addrspace(1)]) %many', '!"air.buffer", !"air.location_index", i32 4, i32 3, !"air.read"'),
                                   ('ptr byval([3 x ptr addrspace(1)]) %pictures', '!"air.texture", !"air.location_index", i32 7, i32 3, !"air.read"')])
        nir, header = lab.compile(air.assemble(source), lab.COMPUTE)
        heap, held = lab.Heap(), [lab.Buffer(struct.pack('<I', 10 * n)) for n in range(3)]
        images = [heap.texture(1, RGBA32F, 16, 1, 1) for _ in range(3)]
        for n, image in enumerate(images):
            lab.upload(image, struct.pack('<4f', n + 0.5, 0, 0, 0))
        out = [lab.Buffer(bytes(size)) for size in (12, 48, 12)]
        buffers = {**{n: b.address for n, b in enumerate(out)}, **{4 + n: b.address for n, b in enumerate(held)}}
        lab.dispatch(nir, header, lab.record(header, heap, buffers, {7 + n: image for n, image in enumerate(images)}), (1, 1, 1), (3, 1, 1))
        self.assertEqual((0, 10, 20), struct.unpack('<3I', out[0].bytes()))
        self.assertEqual([0.5, 1.5, 2.5], [v[0] for v in air.unpack('<4 x float>', out[1].bytes())])
        self.assertEqual((10,) * 3, struct.unpack('<3I', out[2].bytes()))

    def test_pointers_from_private_memory_reach_an_array(self):
        """One kept there, which the thread's number finds, and one of two that the function chooses."""
        source = air.kernel("""%kept = alloca [3 x { ptr, i32 }]
%second = getelementptr [3 x ptr addrspace(1)], ptr %pictures, i64 0, i64 1
%third = getelementptr [3 x ptr addrspace(1)], ptr %pictures, i64 0, i64 2
%k0 = getelementptr [3 x { ptr, i32 }], ptr %kept, i32 0, i32 0, i32 0
%k1 = getelementptr [3 x { ptr, i32 }], ptr %kept, i32 0, i32 1, i32 0
%k2 = getelementptr [3 x { ptr, i32 }], ptr %kept, i32 0, i32 2, i32 0
store ptr %pictures, ptr %k2
store ptr %second, ptr %k1
store ptr %third, ptr %k0
%k = getelementptr [3 x { ptr, i32 }], ptr %kept, i32 0, i32 %i, i32 0
%place = load ptr, ptr %k
%image = load ptr addrspace(1), ptr %place
%r0 = call <4 x float> @air.read_texture_2d.v4f32(ptr addrspace(1) %image, <2 x i32> zeroinitializer, i32 0, i32 1)
%odd = trunc i32 %i to i1
%either = select i1 %odd, ptr %third, ptr %pictures
%other = load ptr addrspace(1), ptr %either
%r1 = call <4 x float> @air.read_texture_2d.v4f32(ptr addrspace(1) %other, <2 x i32> zeroinitializer, i32 0, i32 1)""", [], ['<4 x float>'] * 2,
                            'declare <4 x float> @air.read_texture_2d.v4f32(ptr addrspace(1), <2 x i32>, i32, i32)',
                            extra=[('ptr byval([3 x ptr addrspace(1)]) %pictures', '!"air.texture", !"air.location_index", i32 7, i32 3, !"air.read"')])
        nir, header = lab.compile(air.assemble(source), lab.COMPUTE)
        heap = lab.Heap()
        images = [heap.texture(1, RGBA32F, 16, 1, 1) for _ in range(3)]
        for n, image in enumerate(images):
            lab.upload(image, struct.pack('<4f', n + 0.5, 0, 0, 0))
        out = [lab.Buffer(bytes(48)) for _ in range(2)]
        lab.dispatch(nir, header, lab.record(header, heap, {n: b.address for n, b in enumerate(out)}, {7 + n: image for n, image in enumerate(images)}), (1, 1, 1), (3, 1, 1))
        self.assertEqual([[2.5, 1.5, 0.5], [0.5, 2.5, 0.5]], [[v[0] for v in air.unpack('<4 x float>', o.bytes())] for o in out])

    def test_a_kept_pointer_reaches_an_array_the_function_made(self):
        source = air.kernel("""%own = alloca [2 x ptr addrspace(1)]
%first = getelementptr [3 x ptr addrspace(1)], ptr %many, i64 0, i64 2
%a = load ptr addrspace(1), ptr %first
%b = load ptr addrspace(1), ptr %many
store ptr addrspace(1) %a, ptr %own
%o1 = getelementptr [2 x ptr addrspace(1)], ptr %own, i64 0, i64 1
store ptr addrspace(1) %b, ptr %o1
%kept = alloca [2 x ptr addrspace(8)]
%list = addrspacecast ptr %own to ptr addrspace(8)
%whole = addrspacecast ptr %many to ptr addrspace(8)
store ptr addrspace(8) %list, ptr %kept
%k1 = getelementptr [2 x ptr addrspace(8)], ptr %kept, i32 0, i32 1
store ptr addrspace(8) %whole, ptr %k1
%which = and i32 %i, 1
%k = getelementptr [2 x ptr addrspace(8)], ptr %kept, i32 0, i32 %which
%found = load ptr addrspace(8), ptr %k
%half = lshr i32 %i, 1
%n = zext i32 %half to i64
%p = getelementptr ptr addrspace(1), ptr addrspace(8) %found, i64 %n
%one = load ptr addrspace(1), ptr addrspace(8) %p
%r0 = load i32, ptr addrspace(1) %one""", [], ['i32'], extra=[('ptr byval([3 x ptr addrspace(1)]) %many', '!"air.buffer", !"air.location_index", i32 4, i32 3, !"air.read"')])
        nir, header = lab.compile(air.assemble(source), lab.COMPUTE)
        held, out = [lab.Buffer(struct.pack('<I', 10 * n)) for n in range(3)], lab.Buffer(bytes(16))
        lab.dispatch(nir, header, lab.record(header, lab.Heap(), {0: out.address, **{4 + n: b.address for n, b in enumerate(held)}}), (1, 1, 1), (4, 1, 1))
        self.assertEqual((20, 0, 0, 10), struct.unpack('<4I', out.bytes()))


class Threads(unittest.TestCase):
    def test_the_threadgroups_at_the_edge_are_smaller(self):
        """7 by 3 threads by 4 by 2, of which the software driver runs those beyond the grid too."""
        values = {'thread_index_in_threadgroup': 'i32', 'threads_per_threadgroup': '<3 x i32>', 'dispatch_threads_per_threadgroup': '<3 x i32>', 'quadgroups_per_threadgroup': 'i32'}
        body = """%x = extractelement <3 x i32> %at, i32 0
%y = extractelement <3 x i32> %at, i32 1
%row = mul i32 %y, 8
%n = add i32 %row, %x
""" + ''.join(f'%o{n} = getelementptr {t}, ptr addrspace(1) %b{n}, i32 %n\nstore {t} %v{n}, ptr addrspace(1) %o{n}\n' for n, t in enumerate(values.values()))
        parameters = [f'ptr addrspace(1) %b{n}' for n in range(4)] + ['<3 x i32> %at'] + [f'{t} %v{n}' for n, t in enumerate(values.values())]
        items = [f'!{{i32 {n}, !"air.buffer", !"air.location_index", i32 {n}, i32 1, !"air.read_write"}}' for n in range(4)] + ['!{i32 4, !"air.thread_position_in_grid"}']
        items += [f'!{{i32 {5 + n}, !"air.{name}"}}' for n, name in enumerate(values)]
        source = f'define void @test({", ".join(parameters)}) {{\n{body}ret void\n}}\n!air.kernel = !{{!0}}\n!0 = !{{ptr @test, !{{}}, !{{{", ".join(items)}}}}}\n'
        nir, header = lab.compile(air.assemble(source), lab.COMPUTE)
        out = [lab.Buffer(bytes(16 * 32)) for _ in range(4)]
        lab.dispatch(nir, header, lab.record(header, lab.Heap(), {n: o.address for n, o in enumerate(out)}, grid=(7, 3, 1)), (2, 2, 1), (4, 2, 1))
        index, size, full, quads = (air.unpack(t, o.bytes()) for t, o in zip(values.values(), out))
        for y in range(3):
            for x in range(7):
                wide, high = min(4, 7 - x // 4 * 4), min(2, 3 - y // 2 * 2)
                n = 8 * y + x
                self.assertEqual((y % 2 * wide + x % 4, (wide, high, 1), (4, 2, 1), (wide * high + 3) // 4), (index[n], size[n], full[n], quads[n]), (x, y))


    def test_the_stage_in_region(self):
        names = ('stage_in_grid_origin', 'stage_in_grid_size')
        source = air.kernel('%r0 = add <3 x i32> %origin, zeroinitializer\n%r1 = add <3 x i32> %size, zeroinitializer', [], ['<3 x i32>'] * 2,
                            extra=[(f'<3 x i32> %{name.split("_")[-1]}', f'!"air.{name}"') for name in names])
        nir, header = lab.compile(air.assemble(source), lab.COMPUTE)
        out = [lab.Buffer(bytes(16)) for _ in range(2)]
        lab.dispatch(nir, header, lab.record(header, lab.Heap(), {n: b.address for n, b in enumerate(out)}, grid=range(1, 10)), (1, 1, 1), (1, 1, 1))
        self.assertEqual([(4, 5, 6), (7, 8, 9)], [struct.unpack_from('<3I', b.bytes()) for b in out])


class CodedTextures(unittest.TestCase):
    """See TextureCodes."""
    MATRIX = (1.0, 0.5, 0.0, 0.25, 0.0, 2.0, -1.0, 0.5, 1.0, 1.0, 1.0, -0.125)

    def evaluate(self, call, result, chroma=False, coded=1, matrix=MATRIX, alpha=(0, 1), plane_is_alpha=0, srgb=0):
        heap = lab.Heap()
        first = heap.texture(1, RGBA32F, 16, 4, 4)
        lab.upload(first, b''.join(struct.pack('<4f', n / 16, n / 8, n / 4, 9.0) for n in range(16)))
        second = 0
        if chroma:
            second = heap.texture(1, RGBA32F, 16, 2, 2)
            lab.upload(second, b''.join(struct.pack('<4f', n, 10 * n, 7.0, 7.0) for n in range(4)))
        source = air.kernel(call, [], ['<4 x float>'], result, extra=[('ptr addrspace(1) %t', '!"air.texture", !"air.location_index", i32 3, i32 1, !"air.sample"'),
                                                                     ('ptr addrspace(2) %s', '!"air.sampler", !"air.location_index", i32 0, i32 1')])
        nir, header = lab.compile(air.assemble(source), lab.COMPUTE, coded_textures=coded << 3)
        self.assertEqual(coded << 3, header.arguments.codedTextures)
        out = lab.Buffer(bytes(16))
        nearest = heap.sampler(lab.SamplerState(addressU=2, addressV=2, addressW=2, maxAnisotropy=1))
        codes = struct.pack('<14f3I', *matrix, *alpha, second, plane_is_alpha, srgb)
        lab.dispatch(nir, header, lab.record(header, heap, {0: out.address}, {3: first}, {0: nearest}, codes={3: codes}), (1, 1, 1), (1, 1, 1))
        return struct.unpack('<4f', out.bytes())

    def colour(self, *codes):
        m = self.MATRIX
        return (*(sum(a * b for a, b in zip(m[4 * r:4 * r + 3], codes)) + m[4 * r + 3] for r in range(3)), 1.0)

    READ = ('%r0 = call <4 x float> @air.read_texture_2d.v4f32(ptr addrspace(1) %t, <2 x i32> <i32 1, i32 2>, i32 0, i32 1)', 'declare <4 x float> @air.read_texture_2d.v4f32(ptr addrspace(1), <2 x i32>, i32, i32)')
    SAMPLE = ("""%x = call { <4 x float>, i8 } @air.sample_texture_2d.v4f32(ptr addrspace(1) %t, ptr addrspace(2) %s, <2 x float> <float 0.375, float 0.375>, i1 true, <2 x i32> <i32 0, i32 1>, i1 true, float 0.0, float 0.0, i32 0)
%r0 = extractvalue { <4 x float>, i8 } %x, 0""", 'declare { <4 x float>, i8 } @air.sample_texture_2d.v4f32(ptr addrspace(1), ptr addrspace(2), <2 x float>, i1, <2 x i32>, i1, float, float, i32)')

    def check(self, got, want):
        for g, w in zip(got, want):
            self.assertAlmostEqual(g, w, 2)

    def test_one_plane(self):
        for call in (self.READ, self.SAMPLE):                 # texel (1, 2) is the tenth
            self.check(self.evaluate(*call, chroma=False), self.colour(9 / 16, 9 / 8, 9 / 4))

    def test_the_second_plane_is_filtered(self):
        # The centre of texel (1, 2) of 4 by 4 is at (1.5, 2.5) / 4: between the texels of 2 by 2 by (1/4, 3/4).
        between = 0.75 * (0.25 * 0 + 0.75 * 2) + 0.25 * (0.25 * 1 + 0.75 * 3)
        for call in (self.READ, self.SAMPLE):
            self.check(self.evaluate(*call, chroma=True), self.colour(9 / 16, between, 10 * between))

    def test_the_second_plane_is_sampled_in_pixels(self):
        call, declaration = self.SAMPLE
        call = call.replace('ptr addrspace(2) %s', 'ptr addrspace(2) @pixels').replace('0.375', '1.5')
        declaration += f"""\n@pixels = internal addrspace(2) constant i64 {1 | 1 << 3 | 1 << 6 | 1 << 15}
!air.sampler_states = !{{!9}}
!9 = !{{!"air.sampler_state", ptr addrspace(2) @pixels}}"""
        between = 0.75 * (0.25 * 0 + 0.75 * 2) + 0.25 * (0.25 * 1 + 0.75 * 3)
        self.check(self.evaluate(call, declaration, chroma=True), self.colour(9 / 16, between, 10 * between))

    def test_alpha_is_a_code_too(self):
        *rgb, _ = self.colour(9 / 16, 9 / 8, 9 / 4)
        self.check(self.evaluate(*self.READ, alpha=(2, -0.5)), (*rgb, 17.5))
        between = 0.75 * (0.25 * 0 + 0.75 * 2) + 0.25 * (0.25 * 1 + 0.75 * 3)
        self.check(self.evaluate(*self.SAMPLE, chroma=True, alpha=(1, 0), plane_is_alpha=1), (*rgb, between))

    def test_encoded_colours_become_linear(self):
        got = self.evaluate(*self.READ, matrix=(0, 0, 0, 0.03, 0, 0, 0, 1.2, 0, 0, 0, -0.5), srgb=1)
        for g, w in zip(got, (0.03 / 12.92, 1.255 ** 2.4 / 1.055 ** 2.4, -(0.555 / 1.055) ** 2.4, 1)):
            self.assertAlmostEqual(g / w, 1, 3)

    def test_a_texture_of_colours_is_left_alone(self):
        self.check(self.evaluate(*self.READ, chroma=False, coded=0), (9 / 16, 9 / 8, 9 / 4, 9.0))

    def test_what_cannot_be_decoded_is_refused(self):
        write = air.kernel('call void @air.write_texture_2d.v4f32(ptr addrspace(1) %t, <2 x i32> zeroinitializer, <4 x float> zeroinitializer, i32 0, i32 2)\n%r0 = add i32 0, 0', [], ['i32'],
                           'declare void @air.write_texture_2d.v4f32(ptr addrspace(1), <2 x i32>, <4 x float>, i32, i32)', extra=[('ptr addrspace(1) %t', '!"air.texture", !"air.location_index", i32 0, i32 1, !"air.write"')])
        with self.assertRaisesRegex(lab.Refused, 'write_texture_2d.* BGR10_XR'):
            lab.compile(air.assemble(write), lab.COMPUTE, coded_textures=1)


class Metadata(unittest.TestCase):
    def test_what_cannot_be_read_is_refused(self):
        for node in ('!{ptr @test, null, null}', '!{ptr @test}', '!{ptr @test, !{}, !{null}}', '!{ptr @test, !{!{}}, !{!{}}}'):
            with self.subTest(node), self.assertRaises(lab.Refused):
                lab.compile(air.assemble(f'define float @test(ptr addrspace(1) %b) {{\nret float 0.0\n}}\n!air.kernel = !{{!0}}\n!0 = {node}\n'), lab.COMPUTE)


class RasterOrderGroups(unittest.TestCase):
    def test_only_attachments_have_one(self):
        shade = fragment('store i32 1, ptr addrspace(1) %b\nret <4 x float> zeroinitializer', [('ptr addrspace(1) %b', '!"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.raster_order_group", i32 0, !"air.arg_name", !"links"')])
        with self.assertRaisesRegex(lab.Refused, 'raster order group of links'):
            lab.compile(air.assemble(shade), lab.FRAGMENT)


# Marks buffer 1 at each generated vertex's place in a grid of 64ths, and covers the square of its patch, one of four beside each other.
PATCH = '''declare float @air.convert.f.f32.u.i32(i32)
declare i32 @air.convert.u.i32.f.f32(float)
declare float @air.rint.f32(float)
define <{{ <4 x float>, i32 }}> @patch({domain} %at, i32 %patch, i32 %instance, ptr addrspace(1) %marks) {{
%u = extractelement {domain} %at, i32 0
%v = extractelement {domain} %at, i32 1
%u64 = fmul float %u, 64.0
%v64 = fmul float %v, 64.0
%ur = call float @air.rint.f32(float %u64)
%vr = call float @air.rint.f32(float %v64)
%ui = call i32 @air.convert.u.i32.f.f32(float %ur)
%vi = call i32 @air.convert.u.i32.f.f32(float %vr)
%row = mul i32 %vi, 65
%cell = add i32 %row, %ui
%mark = getelementptr i32, ptr addrspace(1) %marks, i32 %cell
store i32 1, ptr addrspace(1) %mark
%n = call float @air.convert.f.f32.u.i32(i32 %patch)
%x0 = fadd float %u, %n
%x1 = fmul float %x0, 0.5
%x = fadd float %x1, -1.0
%y0 = fmul float %v, 2.0
%y = fsub float 1.0, %y0
%p0 = insertelement <4 x float> <float 0.0, float 0.0, float 0.0, float 1.0>, float %x, i32 0
%p = insertelement <4 x float> %p0, float %y, i32 1
%tag0 = mul i32 %instance, 10
%tag = add i32 %tag0, %patch
%r0 = insertvalue <{{ <4 x float>, i32 }}> undef, <4 x float> %p, 0
%r1 = insertvalue <{{ <4 x float>, i32 }}> %r0, i32 %tag, 1
ret <{{ <4 x float>, i32 }}> %r1
}}
!air.vertex = !{{!0}}
!0 = !{{ptr @patch, !{{!{{!"air.position"}}, !{{!"air.vertex_output", !"tag", !"air.location", i32 0}}}}, !{{!{{i32 0, !"air.position_in_patch"}},
!{{i32 1, !"air.patch_id"}}, !{{i32 2, !"air.instance_id"}}, !{{i32 3, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write"}}}}, !{{!"air.patch", !"{name}"}}}}
'''
TAGGED = fragment('''%t = call float @air.convert.f.f32.u.i32(i32 %tag)
%f = call float @air.convert.f.f32.u.i1(i1 %front)
%r = insertelement <4 x float> zeroinitializer, float %t, i32 0
%s = insertelement <4 x float> %r, float %f, i32 1
%u = insertelement <4 x float> %s, float 1.0, i32 3
ret <4 x float> %u''', [('i32 %tag', '!"air.fragment_input", !"tag", !"air.flat", !"air.location", i32 0'), ('i1 %front', '!"air.front_facing"')],
                  declarations='declare float @air.convert.f.f32.u.i32(i32)\ndeclare float @air.convert.f.f32.u.i1(i1)')
POW2, INTEGER, ODD, EVEN = range(4)


class Patches(unittest.TestCase):
    def draw(self, factors, partition=INTEGER, vertices=4, clockwise=1, scale=1.0, most=16.0, patches=1, instances=1, instance_bytes=0, indices=None, points=None):
        """factors: one tuple per patch; points: control point indices, the first of a patch standing for its number. Returns the pixels and the marked places."""
        marks, target = lab.Buffer(bytes(4 * 65 * 65)), Target(lab.Heap())
        size = 2 * len(factors[0])
        memory = lab.Buffer(b''.join(struct.pack(f'<{len(f)}e', *f) for f in factors))
        listed = lab.Buffer(struct.pack(f'<{len(points or [0])}H', *(points or [0])))
        header = struct.pack('<QIIffQ', memory.address, instance_bytes, size, scale, most, listed.address)
        source = PATCH.format(domain='<3 x float>' if vertices == 3 else '<2 x float>', name='triangle' if vertices == 3 else 'quad')
        if points:
            source = source.replace('i32 %patch,', 'i32 %number,').replace('ptr addrspace(1) %marks) {', """ptr addrspace(1) %marks, ptr addrspace(1) %points) {
%first = mul i32 %number, 4
%place = getelementptr i16, ptr addrspace(1) %points, i32 %first
%point = load i16, ptr addrspace(1) %place
%patch = zext i16 %point to i32""").replace('!"air.read_write"}', '!"air.read_write"}, !{i32 4, !"air.control_point_index_buffer"}')
        draw(source, TAGGED, [target], patches, instances, (vertices, partition, clockwise, 0), {1: marks.address}, header, indices)
        cells = struct.unpack(f'<{65 * 65}I', marks.bytes())
        return target.pixels(), {(n % 65, n // 65) for n, marked in enumerate(cells) if marked}

    def segments(self, *args, **options):
        """Generated vertices on the edge v = 0, less one."""
        return len({u for u, v in self.draw(*args, **options)[1] if v == 0}) - 1

    def test_partitions_round_factors(self):
        quad = lambda n: [(n,) * 6]
        self.assertEqual([1, 3, 5, 16], [self.segments(quad(n)) for n in (0.3, 2.5, 5, 40)])
        self.assertEqual([1, 2, 4, 8, 16], [self.segments(quad(n), POW2) for n in (1, 2, 3, 4.5, 40)])
        self.assertEqual([1, 3, 5], [self.segments(quad(n), ODD) for n in (1, 2.5, 5)])
        self.assertEqual([2, 4, 6], [self.segments(quad(n), EVEN) for n in (1, 2.5, 5.5)])
        self.assertEqual(4, self.segments(quad(8), scale=0.5))
        self.assertEqual(6, self.segments(quad(8), most=6.0))

    def test_each_edge_has_its_own_factor(self):
        _, marks = self.draw([(2.0, 4.0, 8.0, 16.0, 1.0, 1.0)])
        edges = [{v for u, v in marks if u == 0}, {u for u, v in marks if v == 0}, {v for u, v in marks if u == 64}, {u for u, v in marks if v == 64}]
        self.assertEqual([2, 4, 8, 16], [len(e) - 1 for e in edges])
        _, marks = self.draw([(2.0, 4.0, 8.0, 1.0)], vertices=3)
        edges = [{v for u, v in marks if u == 0}, {u for u, v in marks if v == 0}, {u for u, v in marks if u + v == 64}]
        self.assertEqual([2, 4, 8], [len(e) - 1 for e in edges])

    def test_an_edge_factor_of_zero_discards_the_patch(self):
        for edge in (0.0, -1.0, float('nan')):
            pixels, marks = self.draw([(1.0, edge, 1.0, 1.0, 1.0, 1.0)])
            self.assertEqual((set(), {0.0}), (marks, {p[3] for p in pixels}))

    def test_patches_and_instances_have_their_own_factors_and_numbers(self):
        two, none = (2.0,) * 6, (0.0,) * 6
        row = lambda pixels: [p[0] if p[3] else None for p in pixels[:SIZE]]
        pixels, _ = self.draw([two, none, two, two], patches=4)
        self.assertEqual([0.0] * 4 + [None] * 4 + [2.0] * 4 + [3.0] * 4, row(pixels))
        pixels, _ = self.draw([none, two, two, none], patches=2, instances=2, instance_bytes=24)
        self.assertEqual([10.0] * 4 + [1.0] * 4 + [None] * 8, row(pixels))
        pixels, _ = self.draw([two, none, two, two], patches=2, indices=[3, 1])
        self.assertEqual([None] * 12 + [3.0] * 4, row(pixels))

    def test_the_function_reads_the_indices_of_control_points(self):
        pixels, _ = self.draw([(2.0,) * 6] * 2, patches=2, points=[3, 0, 0, 0, 1, 0, 0, 0])
        self.assertEqual([None] * 4 + [1.0] * 4 + [None] * 4 + [3.0] * 4, [p[0] if p[3] else None for p in pixels[:SIZE]])

    def test_winding(self):
        for vertices in (3, 4):
            factors = [(2.0,) * (4 if vertices == 3 else 6)]
            fronts = [{p[1] for p in self.draw(factors, vertices=vertices, clockwise=c)[0] if p[3]} for c in (1, 0)]
            self.assertEqual([1, 1], [len(f) for f in fronts])
            self.assertNotEqual(*fronts)


class LinkedFunctions(unittest.TestCase):
    def test_a_table_calls_the_function_whose_place_it_holds(self):
        source = '''declare ptr @air.get_function_pointer_visible_function_table(ptr addrspace(1), i32)
declare i1 @air.is_null_visible_function_table(ptr addrspace(1))
define i32 @twice(i32 %x) { %r = mul i32 %x, 2
ret i32 %r }
define i32 @negate(i32 %x) { %r = sub i32 0, %x
ret i32 %r }
define float @other(float %x) { ret float %x }
define void @test(ptr addrspace(1) %table, ptr addrspace(1) %out, i32 %i, ptr addrspace(1) %absent) {
%f = call ptr @air.get_function_pointer_visible_function_table(ptr addrspace(1) %table, i32 %i)
%r = call i32 %f(i32 21)
%no = call i1 @air.is_null_visible_function_table(ptr addrspace(1) %absent)
%n = select i1 %no, i32 1000, i32 0
%s = add i32 %r, %n
%p = getelementptr i32, ptr addrspace(1) %out, i32 %i
store i32 %s, ptr addrspace(1) %p
ret void }
!air.visible = !{!1, !2, !3}
!1 = !{ptr @twice}
!2 = !{ptr @other}
!3 = !{ptr @negate}
!air.kernel = !{!0}
!0 = !{ptr @test, !{}, !{!{i32 0, !"air.visible_function_table", !"air.location_index", i32 0, i32 1, !"air.read"},
!{i32 1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write"}, !{i32 2, !"air.thread_position_in_grid"},
!{i32 3, !"air.visible_function_table", !"air.location_index", i32 2, i32 1, !"air.read"}}}
'''
        nir, header = lab.compile(air.assemble(source), lab.COMPUTE)
        out, table = lab.Buffer(bytes(16)), lab.Buffer(struct.pack('<4Q', 3, 1, 1, 3))        # by name: negate, other, twice
        lab.dispatch(nir, header, lab.record(header, lab.Heap(), {0: table.address, 1: out.address, 2: 0}), (1, 1, 1), (4, 1, 1))
        self.assertEqual((1042, 979, 979, 1042), struct.unpack('<4i', out.bytes()))


if __name__ == '__main__':
    unittest.main()
