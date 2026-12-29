#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Offline: compose v2 ESP-loader images, seal AVB footers, hook Stage 0 (--android and --no-android),
and enforce splash_region DTB reservation invariants via tools/boot-hook.py."""
from pathlib import Path
import runpy
import struct
import tempfile
import tomllib
import unittest
import zlib

REPO = Path(__file__).resolve().parents[2]
TOOL = REPO / 'tools/boot-hook.py'
AVBTOOL = REPO / 'tools/build-support/avbtool.py'
H = runpy.run_path(str(TOOL))
PAGE = 4096
BOARD = dict(
    kernel_load=0xA8000000,
    initrd_top=0xB7FFF000,
    dtb_window=0x201000,
    splash_base=0xFC800000,
    splash_size=0x2B00000,
    boot_bytes=4 << 20,
)


def pad4(data):
    return data + bytes(-len(data) % 4)


def arm64_image(text=b'linux', size=PAGE, image_size=None, efi_stub=True):
    image = bytearray(size)
    code0 = 0xFA405A4D if efi_stub else 0xD503201F
    struct.pack_into('<IIQQQ', image, 0, code0, 0x14000000 | (64 - 4) // 4, 0, image_size or (2 * size), 0x0A)
    if efi_stub:
        image[:2] = b'MZ'
    image[56:60] = b'ARMd'
    image[64:64 + len(text)] = text
    return bytes(image)


def fdt(*children):
    # / { reserved-memory { #address-cells = <2>; #size-cells = <2>; ranges; CHILDREN }; };
    strings = bytearray()

    def prop(name, value):
        key = name.encode() + b'\0'
        if key not in strings:
            strings.extend(key)
        return struct.pack('>III', 3, len(value), strings.index(key)) + pad4(value)

    struct_block = struct.pack('>I', 1) + bytes(4) + struct.pack('>I', 1) + pad4(b'reserved-memory\0')
    struct_block += prop('#address-cells', struct.pack('>I', 2)) + prop('#size-cells', struct.pack('>I', 2))
    struct_block += prop('ranges', b'')
    for name, properties in children:
        struct_block += struct.pack('>I', 1) + pad4(name.encode() + b'\0')
        struct_block += b''.join(prop(key, value) for key, value in properties.items()) + struct.pack('>I', 2)
    struct_block += struct.pack('>III', 2, 2, 9)
    strings = bytes(strings)
    off_struct = 40 + 16
    header = struct.pack('>10I', 0xD00DFEED, off_struct + len(struct_block) + len(strings), off_struct,
                         off_struct + len(struct_block), 40, 17, 16, 0, len(strings), len(struct_block))
    return header + bytes(16) + struct_block + strings


def gzip_blob(data):
    compressor = zlib.compressobj(level=6, wbits=31)
    return compressor.compress(data) + compressor.flush()


def make_v4_boot(kernel, ramdisk=b'generic-ramdisk', cmdline=b'console=ttynull'):
    header = bytearray(PAGE)
    struct.pack_into('<8sIIII', header, 0, b'ANDROID!', len(kernel), len(ramdisk), 0x1E0001A7, 1584)
    struct.pack_into('<I', header, 40, 4)
    header[44:44 + len(cmdline)] = cmdline
    body = bytes(header) + kernel + bytes(-len(kernel) % PAGE)
    if ramdisk:
        body += ramdisk + bytes(-len(ramdisk) % PAGE)
    return body


class Compose(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.stage0 = self.root / 'stage0.bin'
        self.stage0.write_bytes(
            b'\x1f\x20\x03\xd5' * 4 + H['STAGE0_META_MAGIC'] + bytes(H['STAGE0_META_BYTES'] - 16 + H['STAGE0_STACK_BYTES'])
        )
        base_board = (REPO / 'boards/erhai/board.toml').read_text(encoding='utf-8')
        self.board = self.root / 'board.toml'
        self.board.write_text(
            base_board.replace('boot_bytes = 0x6000000', f'boot_bytes = {BOARD["boot_bytes"]:#x}'),
            encoding='utf-8',
        )
        self.gop = REPO / 'boards/erhai/gop.toml'

    def test_v2_boot_and_avb_seal_round_trip(self):
        kernel = arm64_image(b'bootshim-payload')
        ramdisk = b'vendor-ramdisk-payload'
        dtb = H['ensure_splash_dtb'](fdt(), BOARD['splash_base'], BOARD['splash_size'])
        addresses = (BOARD['kernel_load'], 0xB7000000, BOARD['kernel_load'] + 0x100000, 0)

        raw = H['write_v2_boot'](kernel, ramdisk, dtb, b'rdinit=/init erhai.root=x', 0x1E0001A7, addresses)
        parts = H['read_v2_boot'](raw)
        self.assertFalse(parts['compressed'])
        self.assertEqual(parts['kernel'], kernel)
        self.assertEqual((parts['ramdisk'], parts['dtb']), (ramdisk, dtb))
        self.assertEqual((parts['cmdline'], parts['version'], parts['addresses']),
                         (b'rdinit=/init erhai.root=x', 0x1E0001A7, addresses))

        packed = H['write_v2_boot'](gzip_blob(kernel) + dtb, ramdisk, b'', b'rdinit=/init', 0x1E0001A7, addresses)
        unpacked = H['read_v2_boot'](packed)
        self.assertTrue(unpacked['compressed'])
        self.assertEqual(unpacked['kernel'], kernel)
        self.assertEqual(unpacked['dtb'], dtb)
        self.assertEqual(unpacked['ramdisk'], ramdisk)

        sealed_path = self.root / 'sealed.img'
        avb_meta = dict(rollback_index=3, rollback_index_location=0, flags=0,
                        props={'com.android.build.boot.os_version': '15'})
        H['seal_boot_image'](raw, BOARD['boot_bytes'], avb_meta, AVBTOOL, sealed_path)
        sealed = sealed_path.read_bytes()
        self.assertEqual(len(sealed), BOARD['boot_bytes'])
        footer = H['parse_avb_footer'](sealed)
        self.assertIsNotNone(footer)
        self.assertEqual(footer['rollback_index'], 3)
        self.assertEqual(footer['props'], {'com.android.build.boot.os_version': '15'})
        tampered = bytearray(sealed)
        tampered[PAGE] ^= 0xFF
        with self.assertRaisesRegex(ValueError, 'AVB payload digest mismatch'):
            H['parse_avb_footer'](bytes(tampered))
        with self.assertRaisesRegex(ValueError, 'insufficient room in boot_a'):
            H['seal_boot_image'](bytes(BOARD['boot_bytes']), BOARD['boot_bytes'], None, AVBTOOL, self.root / 'over.img')
        self.assertFalse((self.root / 'over.img').exists())

    def test_a_hooked_image_is_kept_only_when_hooking_it_again_changes_nothing(self):
        dtb = H['ensure_splash_dtb'](fdt(), BOARD['splash_base'], BOARD['splash_size'])
        shim = arm64_image(b'uefi-bootshim', size=PAGE, image_size=PAGE, efi_stub=False)

        def uefi_image(name, shim=shim, dtb=dtb):
            path = self.root / name
            path.write_bytes(H['write_v2_boot'](shim, b'', dtb, b'', 0, (BOARD['kernel_load'], 0, 0, 0)))
            return path

        def board_with(name, old, new):
            path = self.root / name
            path.write_text(self.board.read_text(encoding='utf-8').replace(old, new), encoding='utf-8')
            return path

        inputs = dict(stage0_path=self.stage0, uefi_path=uefi_image('uefi.img'), board_path=self.board, gop_path=self.gop)
        android_path = self.root / 'android.img'
        H['seal_boot_image'](make_v4_boot(arm64_image(b'android-gki-kernel', size=2 * PAGE)), BOARD['boot_bytes'], None,
                             AVBTOOL, android_path)
        self.assertIsNone(H['inspect_hooked_boot'](android_path.read_bytes()))
        ram = self.root / 'ram.img'
        H['seal_boot_image'](H['write_v2_boot'](arm64_image(b'ram'), b'rd', dtb, b'rdinit=/init', 0,
                             (BOARD['kernel_load'], 0, 0, 0)), BOARD['boot_bytes'], None, AVBTOOL, ram)
        self.assertIsNone(H['inspect_hooked_boot'](ram.read_bytes()))

        other_stage0 = self.root / 'other-stage0.bin'
        other_stage0.write_bytes(b'\x00' * 16 + self.stage0.read_bytes()[16:])
        others = [
            ('Stage 0', dict(stage0_path=other_stage0), True),
            ('board', dict(board_path=board_with('splash.toml', '0x9cb00000', '0x9cb01000')), True),
            ('board', dict(board_path=board_with('sdam.toml', 'sdam_offset = 0x50', 'sdam_offset = 0x68')), True),
            ('UEFI', dict(uefi_path=uefi_image('shim.img', shim=arm64_image(b'other-shim', size=PAGE, image_size=PAGE,
                                                                            efi_stub=False))), True),
            # With Android the bootloader takes the device tree from vendor_boot.
            ('device tree', dict(uefi_path=uefi_image('dtb.img', dtb=fdt(('other', {'reg': b'1234'})))), False),
        ]
        for android in (True, False):
            hooked = self.root / 'hooked.img'
            H['hook_boot_image'](android_path=android_path if android else None, no_android=not android,
                                 output_path=hooked, avbtool_path=AVBTOOL, **inputs)
            data = hooked.read_bytes()
            self.assertEqual(H['inspect_hooked_boot'](data), dict(have_android=android, shim=shim))
            self.assertTrue(H['is_hooked_with'](data, **inputs))
            for what, change, with_android in others:
                with self.subTest(what, android=android):
                    self.assertEqual(H['is_hooked_with'](data, **{**inputs, **change}), android and not with_android)
            corrupt = bytearray(data)
            corrupt[PAGE] ^= 0xFF
            with self.assertRaisesRegex(ValueError, 'AVB payload digest mismatch'):
                H['is_hooked_with'](bytes(corrupt), **inputs)

    def test_splash_reservation(self):
        """The bootloader finds /reserved-memory/splash_region; the range is reserved once."""
        base, size = BOARD['splash_base'], BOARD['splash_size']
        reg = struct.pack('>QQ', base, size)
        label = b'cont_splash_region\0'
        dt = runpy.run_path(str(REPO / 'tools/erhai-memory.py'))['nodes']
        cases = [
            (fdt(), {'label': label, 'reg': reg}),
            (fdt(('splash@fc800000', {'reg': reg, 'no-map': b''})), {'label': label, 'reg': reg, 'no-map': b''}),
            (fdt(('splash_region', {'reg': reg})), {'label': label, 'reg': reg}),
        ]
        for source, expected in cases:
            out = H['ensure_splash_dtb'](source, base, size)
            props = dt(out)[0]
            self.assertEqual([path for path in props if path.startswith('/reserved-memory/')], ['/reserved-memory/splash_region'])
            self.assertEqual(props['/reserved-memory/splash_region'], expected)
            self.assertEqual(H['ensure_splash_dtb'](out, base, size), out)
        for source in (fdt(('splash_region', {'reg': struct.pack('>QQ', base, size // 2)})),
                       fdt(('other@fd000000', {'reg': struct.pack('>QQ', base + size // 2, size)})),
                       fdt(('splash@fc800000', {'reg': reg}), ('other@fc800000', {'reg': reg}))):
            with self.assertRaisesRegex(ValueError, 'overlapping splash framebuffer range inconsistently'):
                H['ensure_splash_dtb'](source, base, size)

    def test_every_soc_of_the_board(self):
        """The bootloader starts a tree only on a SoC it lists, and the Linux release's lists one part (#409)."""
        dt = runpy.run_path(str(REPO / 'tools/erhai-memory.py'))['nodes']
        before = (REPO / 'tests/linux_uefi/fixtures/android-live-sanitized.dtb').read_bytes()
        out = H['list_socs'](before)
        was, now = dt(before)[0], dt(out)[0]
        one = struct.pack('>II', 0x100027f, 0x20000)
        self.assertEqual(was[''].pop('qcom,msm-id'), one)
        listed = set(struct.iter_unpack('>II', now[''].pop('qcom,msm-id')))
        self.assertIn(struct.unpack('>II', one), listed)
        self.assertEqual({(soc & 0xffff, revision) for soc, revision in listed},
                         {(soc, revision) for soc in (618, 639) for revision in (0x10000, 0x20000)})
        self.assertEqual(now, was)
        self.assertEqual(struct.unpack_from('>I', out, 4)[0], len(out))
        self.assertEqual(H['list_socs'](out), out)
        with self.assertRaisesRegex(ValueError, 'names no SoC'):
            H['list_socs'](fdt())

    def test_the_crash_log_of_the_board(self):
        """A tablet with 8 GB has no memory where the Linux release keeps its crash log (#975)."""
        base, size = tomllib.loads(H['DEFAULT_BOARD'].read_text())['boot']['firmware']['ramoops_base'], 0x200000
        tree = lambda at: fdt(('other@81000000', {'reg': struct.pack('>QQ', 0x81000000, size)}),
                              ('ramoops@afff00000', {'reg': struct.pack('>QQ', at, size), 'record-size': b'\0\2\0\0'}))
        self.assertEqual(H['place_ramoops'](tree(0xafff00000), base), tree(base))
        with self.assertRaisesRegex(ValueError, 'reserves no ramoops'):
            H['place_ramoops'](fdt(), base)

    def test_unused_reservations(self):
        """The board's list is disabled in the bootloader's tree, which then grants that memory (#642)."""
        tool = runpy.run_path(str(REPO / 'tools/erhai-memory.py'))
        before = (REPO / 'tests/linux_uefi/fixtures/android-live-sanitized.dtb').read_bytes()
        names = ['mpss_region', 'qdss_apps_region']
        out = H['disable_reservations'](before, names)
        was, now = tool['nodes'](before)[0], tool['nodes'](out)[0]
        changed = {path for path in now if now[path] != was[path]}
        self.assertEqual({path.split('/')[2].split('@')[0] for path in changed}, set(names))
        for path in changed:
            self.assertEqual(now[path], {'status': b'disabled\0', **was[path]})
        self.assertEqual(list(now), list(was))
        self.assertEqual(struct.unpack_from('>I', out, 4)[0], len(out))
        with self.assertRaisesRegex(ValueError, 'reserves no modem'):
            H['disable_reservations'](before, ['modem'])


if __name__ == '__main__':
    unittest.main()
