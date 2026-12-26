# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Indirect command buffers: the commands that functions write, and the functions that commands draw with."""
import struct
import unittest

import air
import lab
from test_stages import Target, SIZE

WRITER = '''declare void @air.reset_render_command(ptr addrspace(1), i32)
declare void @air.set_vertex_buffer_render_command.p1i8(ptr addrspace(1), i32, ptr addrspace(1), i64, i32)
declare void @air.set_fragment_buffer_render_command.p2i8(ptr addrspace(1), i32, ptr addrspace(2), i32)
declare void @air.draw_primitives_render_command(ptr addrspace(1), i32, i32, i32, i32, i32, i32)
declare void @air.draw_indexed_primitives_render_command.p1i16(ptr addrspace(1), i32, i32, i32, ptr addrspace(1), i32, i32, i32)
declare void @air.draw_indexed_primitives_render_command.p1i32(ptr addrspace(1), i32, i32, i32, ptr addrspace(1), i32, i32, i32)
define void @write(ptr addrspace(1) %argument, ptr addrspace(1) %data) {{
%commands = load ptr addrspace(1), ptr addrspace(1) %argument
%type = load i32, ptr addrspace(1) %data
%constant = addrspacecast ptr addrspace(1) %data to ptr addrspace(2)
{body}
ret void
}}
!air.kernel = !{{!0}}
!0 = !{{ptr @write, !{{}}, !{{!{{i32 0, !"air.indirect_buffer", !"air.location_index", i32 0, i32 1, !"air.read_write"}},
!{{i32 1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write"}}}}}}
'''
NOTHING = 0x70108000
RESTART, DRAW = (0x409b0181, 0x40930f01, 0x409b1501), 0x70380007


def layout(vertex, fragment, inherits=False):
    """The header of a command buffer: count, stride, fragment table, draw, vertex buffers, fragment buffers."""
    table = 24 + 16 * vertex
    draw = 0 if inherits else table + 16 * fragment
    stride = draw + 88
    return struct.pack('<16I', 4, stride, table, draw, *((0, 0) if inherits else (vertex, fragment)), *(0,) * 9, NOTHING), stride, draw


class Written(unittest.TestCase):
    def run_(self, body, data=0, inherits=False):
        """The words of the command after the function wrote it: four commands of two vertex buffers and one of the fragment function."""
        header, stride, draw = layout(2, 1, inherits)
        self.before = bytes(range(1, 256)) * 9
        commands = lab.Buffer(header + self.before[:4 * stride])
        values, argument = lab.Buffer(struct.pack('<4I', data, 0, 0, 0)), lab.Buffer(struct.pack('<Q', commands.address))
        nir, compiled = lab.compile(air.assemble(WRITER.format(body=body)), lab.COMPUTE)
        lab.dispatch(nir, compiled, lab.record(compiled, lab.Heap(), {0: argument.address, 1: values.address}), (1, 1, 1), (1, 1, 1))
        after, expected = commands.bytes(), header + self.before[:4 * stride]
        self.assertEqual(expected[:64 + 2 * stride] + expected[64 + 3 * stride:], after[:64 + 2 * stride] + after[64 + 3 * stride:])
        command, old = after[64 + 2 * stride:64 + 3 * stride], expected[64 + 2 * stride:64 + 3 * stride]
        return command, old, draw, values.address

    def test_reset(self):
        command, old, draw, _ = self.run_('call void @air.reset_render_command(ptr addrspace(1) %commands, i32 2)')
        self.assertEqual(old[:draw] + struct.pack('<20I', *(NOTHING,) * 20) + old[draw + 80:], command)

    def test_buffers(self):
        command, old, _, address = self.run_('''call void @air.set_vertex_buffer_render_command.p1i8(ptr addrspace(1) %commands, i32 2, ptr addrspace(1) %data, i64 -1, i32 1)
call void @air.set_vertex_buffer_render_command.p1i8(ptr addrspace(1) %commands, i32 2, ptr addrspace(1) null, i64 -1, i32 0)
call void @air.set_vertex_buffer_render_command.p1i8(ptr addrspace(1) %commands, i32 2, ptr addrspace(1) %data, i64 -1, i32 2)
call void @air.set_fragment_buffer_render_command.p2i8(ptr addrspace(1) %commands, i32 2, ptr addrspace(2) %constant, i32 0)
call void @air.set_fragment_buffer_render_command.p2i8(ptr addrspace(1) %commands, i32 2, ptr addrspace(2) %constant, i32 1)''')
        expected = bytearray(old)
        struct.pack_into('<QI', expected, 24, 0, 0)
        struct.pack_into('<QI', expected, 40, address, 0xffffffff)
        struct.pack_into('<Q', expected, 56, address)
        self.assertEqual(bytes(expected), command)

    def test_draw(self):
        for inherits in (False, True):
            for number, hardware in enumerate((9, 2, 3, 4, 6)):
                command, old, draw, _ = self.run_('call void @air.draw_primitives_render_command(ptr addrspace(1) %commands, i32 2, i32 %type, i32 5, i32 7, i32 11, i32 13)', number, inherits)
                words = struct.unpack_from('<20I', command, draw)
                self.assertEqual((0, 0, 5, 13, 5, 13), tuple(words[i] for i in (1, 3, 7, 8, 10, 11)))
                self.assertEqual((0x70388003, 1 << 8 | 2 << 6 | hardware, 11, 7, 0x70108003), words[12:17])
                self.assertEqual((old[:draw], old[draw + 80:]), (command[:draw], command[draw + 80:]))

    def test_indexed_draw(self):
        for bits, size, most in ((16, 1, 0xffff), (32, 2, 0xffffffff)):
            for number, restarts in enumerate((0, 0, 1, 0, 1)):
                command, _, draw, address = self.run_(f'''%at = getelementptr i{bits}, ptr addrspace(1) %data, i64 1
call void @air.draw_indexed_primitives_render_command.p1i{bits}(ptr addrspace(1) %commands, i32 2, i32 %type, i32 7, ptr addrspace(1) %at, i32 11, i32 -5, i32 13)''', number)
                words = struct.unpack_from('<20I', command, draw)
                self.assertEqual((restarts, restarts, most, 2**32 - 5, 13, 2**32 - 5, 13), tuple(words[i] for i in (1, 3, 5, 7, 8, 10, 11)))
                at = address + bits // 8
                self.assertEqual((0x70380007, 1 << 8 | size << 10 | (9, 2, 3, 4, 6)[number], 11, 7, 0, at & 0xffffffff, at >> 32, 7), words[12:20])


VERTEX = '''define <{ <4 x float>, i32 }> @corners(i32 %id, i32 %instance, i32 %first, i32 %base, ptr addrspace(2) %places, ptr addrspace(1) %seen) {
%at = getelementptr <2 x float>, ptr addrspace(2) %places, i32 %id
%place = load <2 x float>, ptr addrspace(2) %at
%p = shufflevector <2 x float> %place, <2 x float> <float 0.0, float 1.0>, <4 x i32> <i32 0, i32 1, i32 2, i32 3>
%a = mul i32 %instance, 10000
%b = mul i32 %first, 100
%c = add i32 %a, %b
%d = add i32 %c, %base
store i32 %d, ptr addrspace(1) %seen
%r0 = insertvalue <{ <4 x float>, i32 }> undef, <4 x float> %p, 0
%r1 = insertvalue <{ <4 x float>, i32 }> %r0, i32 %d, 1
ret <{ <4 x float>, i32 }> %r1
}
!air.vertex = !{!0}
!0 = !{ptr @corners, !{!{!"air.position"}, !{!"air.vertex_output", !"tag", !"air.location", i32 0}}, !{!{i32 0, !"air.vertex_id"}, !{i32 1, !"air.instance_id"},
!{i32 2, !"air.base_vertex"}, !{i32 3, !"air.base_instance"}, !{i32 4, !"air.buffer", !"air.location_index", i32 2, i32 1, !"air.read"},
!{i32 5, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write"}}}
'''
FRAGMENT = '''define <4 x float> @shade(i32 %tag, ptr addrspace(2) %colour) {
%c = load <4 x float>, ptr addrspace(2) %colour
%t = sitofp i32 %tag to float
%r = insertelement <4 x float> %c, float %t, i32 0
ret <4 x float> %r
}
!air.fragment = !{!0}
!0 = !{ptr @shade, !{!{!"air.render_target", i32 0, i32 0}}, !{!{i32 0, !"air.fragment_input", !"tag", !"air.flat", !"air.location", i32 0},
!{i32 1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read"}}}
'''


class DrawnWith(unittest.TestCase):
    def test_buffers_and_numbers_are_the_commands(self):
        heap = lab.Heap()
        target = Target(heap)
        shade, shade_header = lab.compile(air.assemble(FRAGMENT), lab.FRAGMENT, takes_commands=True)
        vertex, vertex_header = lab.compile(air.assemble(VERTEX), lab.VERTEX, varyings=shade_header.varyings, takes_commands=True)
        self.assertEqual((0, 0), (len(lab.record(vertex_header, heap)[0].bytes()) - 8, len(lab.record(shade_header, heap)[0].bytes()) - 8))
        places, seen, colour = lab.Buffer(struct.pack('<6f', -1, -1, 3, -1, -1, 3)), lab.Buffer(bytes(4)), lab.Buffer(struct.pack('<4f', 0, 2, 3, 4))
        vertices = lab.Buffer(struct.pack('<QQQQQQ', seen.address, 0, 0, 0, places.address, 0))
        fragments = lab.Buffer(struct.pack('<QQQ', 0, 0, colour.address))
        d = lab.Draw(vertices=3, instances=1, topology=3, width=SIZE, height=SIZE, layers=1, samples=1, depth=-1)
        d.colours[:] = [target.slot] + [-1] * 7
        d.constants[:] = [0, 0, fragments.address, vertices.address, 7 | 3 << 32, 0]
        lab.gpu().gpu_draw(vertex, len(vertex), shade, len(shade), d)
        # The instance is the hardware's, which counts from the base that a command's packets tell it. This draw has none.
        self.assertEqual({(703.0, 2.0, 3.0, 4.0)}, set(target.pixels()))
        self.assertEqual(703, struct.unpack('<I', seen.bytes())[0])
