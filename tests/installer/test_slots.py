#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Which slot holds the Android that starts, told from super, vbmeta and misc images made here as a system update leaves them."""
import hashlib
from pathlib import Path
import struct
import sys
import tempfile
import unittest

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / 'tools/installer'))
import slots  # noqa: E402

PAGE = slots.PAGE
METADATA = 16 * PAGE
CHAINED = dict(vbmeta=('vendor_dlkm',), vbmeta_system=('system', 'product'), vbmeta_vendor=('vendor',))
PARTITIONS = [name for names in CHAINED.values() for name in names]
# Each partition is one data block and one hash tree block, in two runs of super that both slots use.
FIRST = 64


def tree(version, name):
    return hashlib.sha256(f'{version} {name}'.encode()).digest() * (PAGE // 32)


def vbmeta(descriptors, flags=0):
    header = slots.AVB['AvbVBMetaHeader']()
    data = b''.join(bytes(d.encode()) for d in descriptors)
    header.descriptors_size, header.auxiliary_data_block_size, header.flags = len(data), len(data), flags
    return (bytes(header.encode()) + data).ljust(64 << 10, b'\0')


def hashtree(version, name):
    d = slots.AVB['AvbHashtreeDescriptor']()
    d.dm_verity_version, d.image_size, d.tree_offset, d.tree_size = 1, PAGE, PAGE, PAGE
    d.data_block_size = d.hash_block_size = PAGE
    d.fec_num_roots = d.fec_offset = d.fec_size = d.flags = 0
    d.hash_algorithm, d.partition_name, d.salt = 'sha256', name, name.encode()
    d.root_digest = hashlib.sha256(d.salt + tree(version, name)).digest()
    return d


def vendor_boot(version):
    return f'vendor_boot {version}'.encode() * 100


def hash_descriptor(version):
    d = slots.AVB['AvbHashDescriptor']()
    d.image_size, d.hash_algorithm, d.partition_name, d.salt, d.flags = 1000, 'sha256', 'vendor_boot', b'salt', 0
    d.digest = hashlib.sha256(d.salt + vendor_boot(version)[:1000]).digest()
    return d


def metadata(slot):
    """The liblp metadata of SLOT: a run of one block for the data and one elsewhere for the tree of each partition."""
    parts, runs = b'', b''
    for i, name in enumerate(PARTITIONS):
        parts += struct.pack('<36s4I', f'{name}_{slot}'.encode(), 4, 2 * i, 2, 0)
        for block in (FIRST + i, FIRST + len(PARTITIONS) + i):
            runs += struct.pack('<QIQI', PAGE // 512, 0, block * PAGE // 512, 0)
    header = struct.pack('<IHHI', 0x414C5030, 10, 2, 256).ljust(80, b'\0')
    header += struct.pack('<12I', 0, len(PARTITIONS), 52, len(parts), 2 * len(PARTITIONS), 24, 0, 0, 48, 0, 0, 64)
    return (header.ljust(256, b'\0') + parts + runs).ljust(METADATA, b'\0')


class Slots(unittest.TestCase):
    def tablet(self, a='1', b='2', written=None, flags=(0, 0), status=0, source=0):
        """Images of a tablet whose vbmeta describe version A in slot A and B in slot B; WRITTEN is the version of each
        partition in super."""
        folder = Path(self.enterContext(tempfile.TemporaryDirectory()))
        written = {name: written for name in PARTITIONS} if isinstance(written, str) else written
        for slot, version, flag in (('a', a, flags[0]), ('b', b, flags[1])):
            for image, names in CHAINED.items():
                found = [hashtree(version, name) for name in names] + [hash_descriptor(version)] * (image == 'vbmeta')
                (folder / f'{image}_{slot}').write_bytes(vbmeta(found, flag if image == 'vbmeta' else 0))
        geometry = struct.pack('<II32sIII', 0x616C4467, 52, b'', METADATA, 3, PAGE).ljust(PAGE, b'\0')
        data = b''.join(name.encode().ljust(PAGE, b'\0') for name in PARTITIONS)
        trees = b''.join(tree(written[name], name) for name in PARTITIONS)
        (folder / 'super').write_bytes(
            (bytes(PAGE) + 2 * geometry + metadata('a') + metadata('b')).ljust(FIRST * PAGE, b'\0') + data + trees)
        (folder / 'misc').write_bytes(bytes(32 << 10) + struct.pack('<BIBB', 2, 0x56740AB0, status, source) + bytes(57))
        return lambda name: folder / name

    def test_the_slot_whose_system_is_in_super(self):
        for active in 'ab':
            self.assertEqual(slots.android(self.tablet(written='1'), active), 'a')
            self.assertEqual(slots.android(self.tablet(written='2'), active), 'b')

    def test_the_same_version_in_both_slots_starts_from_the_active_one(self):
        for active in 'ab':
            self.assertEqual(slots.android(self.tablet(a='1', b='1', written='1'), active), active)

    def test_two_whole_slots_of_different_versions_do_not_tell(self):
        path = self.tablet(a='1', b='1', written='1')
        with path('vbmeta_b').open('ab') as image:
            image.write(b'another version, in partitions that no vbmeta describes')
        self.assertEqual(slots.android(path, 'a'), 'unknown')

    def test_an_active_slot_without_verification_does_not_tell(self):
        self.assertEqual(slots.android(self.tablet(a='1', b='1', written='1', flags=(1, 0)), 'a'), 'unknown')

    def test_a_system_partly_replaced_is_an_update_under_way(self):
        written = dict.fromkeys(PARTITIONS, '1') | {'vendor': '2'}
        self.assertEqual(slots.android(self.tablet(written=written), 'a'), 'updating')

    def test_android_says_that_it_is_updating(self):
        """The partitions vbmeta does not describe can be merging still when every one it does describe is whole."""
        self.assertEqual(slots.android(self.tablet(written='1', status=slots.MERGING), 'a'), 'updating')
        # Made in slot B for slot A, which starts next; made in slot A, and slot A starts again without it.
        self.assertEqual(slots.android(self.tablet(written='2', status=slots.SNAPSHOTTED, source=1), 'a'), 'updating')
        self.assertEqual(slots.android(self.tablet(written='1', status=slots.SNAPSHOTTED, source=0), 'a'), 'a')

    def test_a_system_of_ones_own_is_not_taken_for_an_update(self):
        self.assertEqual(slots.android(self.tablet(written='mine', flags=(3, 0)), 'a'), 'unknown')
        path = self.tablet(written='mine')
        path('vbmeta_a').write_bytes(vbmeta([]))
        path('vbmeta_system_a').write_bytes(vbmeta([]))
        path('vbmeta_vendor_a').write_bytes(vbmeta([]))
        self.assertEqual(slots.android(path, 'a'), 'unknown')
        path('vbmeta_a').write_bytes(bytes(64 << 10))
        self.assertEqual(slots.android(path, 'a'), 'unknown')
        self.assertEqual(slots.wanted(path), '-')

    def test_what_vbmeta_a_wants_of_vendor_boot(self):
        want = slots.wanted(self.tablet(written='2'))
        with tempfile.NamedTemporaryFile() as image:
            for version, fits in (('1', True), ('2', False)):
                Path(image.name).write_bytes(vendor_boot(version) + b'footer')
                self.assertEqual(slots.goes_with(image.name, want), fits)
        self.assertEqual(slots.wanted(self.tablet(written='1', flags=(3, 0))), '-')


if __name__ == '__main__':
    unittest.main()
