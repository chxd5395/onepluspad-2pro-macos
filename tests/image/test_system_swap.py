#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Another system in place of the installed one, from a disk in the installed container's own free blocks: real containers of
the pinned mkapfs on a sparse partition file, checked with the pinned apfsck after each step."""
import hashlib
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import tomllib
import types
import unittest
from unittest import mock
import uuid

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / 'image'))
import system_disk  # noqa: E402
sys.path.insert(0, str(REPO / 'tools/installer'))
import isc_volumes  # noqa: E402
from transport import LocalSerial  # noqa: E402
from packed_ramdisk import data_ranges  # noqa: E402

PAGE, GIB = system_disk.PAGE, 1 << 30
PARTITION = 96 * GIB
BESIDE = 24 * GIB
UUIDS = {name: str(uuid.uuid5(uuid.NAMESPACE_OID, name)).upper() for name in ('Data', 'Preboot', 'VM', *system_disk.ISC_VOLUMES)}
OLD, NEW = (str(uuid.uuid5(uuid.NAMESPACE_OID, name)).upper() for name in ('old', 'new'))


class Partition:
    """A macos partition in a sparse file."""

    def __init__(self, path, disk):
        self.path, self.pages = path, system_disk.store_pages(PARTITION)
        self.first = 1 + system_disk.bitmap_blocks(self.pages)
        bitmap, present = bytearray((self.first - 1) * PAGE), 0
        with open(path, 'xb') as handle:
            handle.truncate(PARTITION)
        for start, end in self.copy(disk, self.first * PAGE):
            for page in range(start // PAGE, -(-end // PAGE)):
                bitmap[page >> 3] |= 1 << (page & 7)
                present += 1
        self.write(1, bytes(bitmap))
        self.write(0, system_disk.store_header(self.pages, present))

    def copy(self, disk, offset):
        with open(disk, 'rb') as source, open(self.path, 'r+b') as target:
            ranges = list(data_ranges(source, os.fstat(source.fileno()).st_size))
            for start, end in ranges:
                os.pwrite(target.fileno(), os.pread(source.fileno(), end - start, start), offset + start)
        return ranges

    def write(self, block, data):
        with open(self.path, 'r+b') as handle:
            os.pwrite(handle.fileno(), data, block * PAGE)

    def read(self, blocks):
        with open(self.path, 'rb') as handle:
            return {block: os.pread(handle.fileno(), PAGE, block * PAGE) for block in blocks}

    def system(self, *args, **kwargs):
        return system_disk.SystemUpdate(self.read, self.pages, *args, **kwargs)

    def volumes(self):
        """{slot: runs of partition blocks} of the installed volumes."""
        system = self.system()
        base = system.store.block(system.first)
        return {index: [(base + first, count) for first, count in system.tools.Volume(system.live, block, apsb).runs()]
                for index, _, block, apsb in system.tools.Transaction(system.live).volumes()}

    def data(self):
        """{slot: what add_data() put there} of the installed volumes."""
        system = self.system()
        base, found = system.store.block(system.first), {}
        for index, _, block, apsb in system.tools.Transaction(system.live).volumes():
            (first, count), = system.tools.Volume(system.live, block, apsb, files=True).file_extents()
            found[index] = b''.join(self.read(range(base + first, base + first + count)).values())
        return found


def add_record(node, key, value):
    """Put a record into NODE, the only node of a B-tree with keys and values of any size, in its place in the order of the keys."""
    count, = struct.unpack_from('<I', node, 36)
    toc = 56 + struct.unpack_from('<H', node, 40)[0]
    keys, values = toc + struct.unpack_from('<H', node, 42)[0], PAGE - 40
    free, room = struct.unpack_from('<HH', node, 44)
    entries = [struct.unpack_from('<HHHH', node, toc + 8 * i) for i in range(count)]
    first = lambda k: (struct.unpack_from('<Q', node, keys + k)[0] & (1 << 60) - 1, node[keys + k + 7] >> 4)   # noqa: E731
    end = values - (keys + free + room) + len(value)
    node[keys + free:keys + free + len(key)] = key
    node[values - end:values - end + len(value)] = value
    entries.append((free, len(key), end, len(value)))
    entries.sort(key=lambda entry: first(entry[0]))
    for i, entry in enumerate(entries):
        struct.pack_into('<HHHH', node, toc + 8 * i, *entry)
    struct.pack_into('<I', node, 36, count + 1)
    struct.pack_into('<HH', node, 44, free + len(key), room - len(key) - len(value))
    longest_key, longest_value, records = struct.unpack_from('<IIQ', node, PAGE - 24)
    struct.pack_into('<IIQ', node, PAGE - 24, max(longest_key, len(key)), max(longest_value, len(value)), records + 1)


def add_data(tools, image, contents):
    """Give the root directory of each volume of a container {slot: blocks of data} in an extended attribute, whose blocks are
    recorded as a file's are."""
    txn = tools.Transaction(tools.Blocks(image))
    record = lambda oid, kind, rest: struct.pack('<Q', kind << tools.TYPE_SHIFT | oid) + rest   # noqa: E731
    for slot, _, block, apsb in txn.volumes():
        volume, data = tools.Volume(txn.source, block, apsb, files=True), contents[slot]
        size, oid = len(data), tools.u64(apsb, 176)   # apfs_next_obj_id
        target, = txn.place([(0, size // PAGE)])
        (files,), (extents,) = volume.fs_nodes, volume.extref_nodes
        add_record(files.data, record(2, 4, struct.pack('<H', 5) + b'data\0'),   # APFS_TYPE_XATTR, a data stream
                   struct.pack('<HHQQQQQQ', 1, 48, oid, size, size, 0, size, 0))
        add_record(files.data, record(oid, tools.APFS_TYPE_FILE_EXTENT, bytes(8)), struct.pack('<QQQ', size, target, 0))
        add_record(extents.data, record(target, tools.APFS_TYPE_EXTENT, b''), struct.pack('<QQI', 1 << 60 | size // PAGE, oid, 1))
        struct.pack_into('<Q', apsb, 176, oid + 1)
        for count in (tools.APSB_ALLOC, 224):   # apfs_total_blocks_alloced
            struct.pack_into('<Q', apsb, count, tools.u64(apsb, count) + size // PAGE)
        for at, node in ((files.block, files.data), (extents.block, extents.data), (block, apsb)):
            txn.put(at, node)
        image.map[target * PAGE:target * PAGE + size] = data
    txn.apply(image)


def meets(runs, others):
    return any(a < d + n and d < a + m for a, m in runs for d, n in others)


class Replace(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.folder = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.folder.cleanup)
        cls.root = Path(cls.folder.name)
        pin = tomllib.loads((REPO / 'pins/image-tools.lock.toml').read_text())['apfsprogs']
        source = cls.root / 'apfsprogs'
        source.mkdir()
        archive = subprocess.run(['git', '-C', os.environ['APFSPROGS'], 'archive', pin['commit']], stdout=subprocess.PIPE, check=True)
        subprocess.run(['tar', '-x', '-C', source], input=archive.stdout, check=True)
        for patch in pin['patches']:
            subprocess.run(['patch', '-s', '-p1', '-d', source, '-i', REPO / 'image' / patch], check=True)
        for name in ('mkapfs', 'apfsck'):
            subprocess.run(['make', '-s', '-C', source / name], check=True, stdout=subprocess.DEVNULL)
        cls.mkapfs, cls.apfsck = source / 'mkapfs/mkapfs', source / 'apfsck/apfsck'
        cls.contents = {}   # {System volume: {slot: data}}
        # Installed by a version before 0.17.0.
        with mock.patch.multiple(system_disk, ISC_VOLUMES={'xART': 'X', 'Hardware': 'H'}, ISC_SLOTS=2):
            cls.record = cls.disk('installed.img', system_disk.store_pages(PARTITION) * PAGE, OLD)
        cls.new = cls.disk('new.img', BESIDE, NEW)
        Partition(cls.root / 'installed', cls.root / 'installed.img')

    @classmethod
    def disk(cls, name, size, system):
        """A system disk whose System volume has the UUID SYSTEM, assembled as the build does from an empty one of Apple's."""
        image = cls.root / 'os.img'
        with open(image, 'wb') as handle:
            handle.truncate(512 << 20)
        subprocess.run(['unshare', '-r', cls.mkapfs, '-s', '-L', 'System', '-u', system, image], check=True)
        tools = system_disk.volume_tools(cls.mkapfs)
        container = tools.Image(image)
        (_, _, block, apsb), = tools.Container(container).volumes()
        struct.pack_into('<H', apsb, tools.APSB_ROLE, tools.ROLES['S'])
        container.put(block, apsb)
        container.map.flush()
        layout = system_disk.assemble(image, cls.root / name, size, UUIDS, cls.mkapfs)
        with open(cls.root / name, 'rb') as disk:
            for offset, data in system_disk.gpt(size):
                disk.seek(offset)
                assert disk.read(len(data)) == data, f'the partition table at {offset}'
        main = system_disk.geometry(size)[1]
        # longer than one read of the copy (system_disk.RUN) in the System volume
        contents = {slot: b''.join(f'{system} {slot} {i}'.encode().ljust(PAGE, b'.') for i in range(blocks))
                    for slot, blocks in enumerate((system_disk.RUN + 3, 5, 7, 2))}
        disk = tools.Image(cls.root / name, *main)
        add_data(tools, disk, contents)
        disk.handle.close()
        cls.contents[system] = contents
        return layout

    def setUp(self):
        path = self.root / self.id()
        subprocess.run(['cp', '--sparse=always', self.root / 'installed', path], check=True)
        self.addCleanup(path.unlink)
        self.partition = Partition.__new__(Partition)
        self.partition.path, self.partition.pages = path, system_disk.store_pages(PARTITION)

    def check(self, container=1):
        """The CONTAINER of the disk the store holds, as the driver serves it, is sound."""
        store_of, target = self.partition.system().store, self.root / 'container.img'
        offset, size = system_disk.geometry(self.partition.pages * PAGE)[container]
        with open(target, 'wb') as out, open(self.partition.path, 'rb') as store:
            out.truncate(size)
            base = store_of.block(offset // PAGE)
            for start, end in data_ranges(store, PARTITION):
                for block in range(max(start // PAGE, base), min(-(-end // PAGE), base + size // PAGE)):
                    if store_of.has(offset // PAGE + block - base):
                        os.pwrite(out.fileno(), os.pread(store.fileno(), PAGE, block * PAGE), (block - base) * PAGE)
        subprocess.run([self.apfsck, target], check=True)

    def fill(self, keep):
        """Take every free block but the runs KEEP {bytes from the first free block: bytes}."""
        system = self.partition.system()
        txn = system.tools.Transaction(system.live)
        start, count = max(txn.free_runs(), key=lambda run: run[1])
        keep = [(start + at // PAGE, size // PAGE) for at, size in keep.items()]
        for first, blocks in list(system.tools.without([(start, count)], keep)):
            txn.mark(first, blocks, 1)
        writes, commit = txn.commit()
        update = system_disk.StoreUpdate(system.store, system.first, writes, txn.copies, commit)
        for step in update.STEPS:
            for block, data in update.blocks(step):
                self.partition.write(block, data)
        return [(system.store.block(system.first + first), blocks) for first, blocks in keep]

    def test_the_system_is_replaced_from_free_blocks_of_its_own_container(self):
        # The new disk and what else is held lie where the copy would go first.
        system, held = self.partition.system(), []
        for start, count in system.tools.Transaction(system.live).free_runs():
            held.append((system.store.block(system.first + start), min(count, BESIDE // PAGE)))
            if count * PAGE > BESIDE:
                break
        offset = held[-1][0] * PAGE
        self.partition.copy(self.root / 'new.img', offset)
        update = self.partition.system(self.new, system_disk.PlainDisk(self.partition.path, offset), held)
        self.assertTrue(update.differs())
        volumes = self.partition.volumes()
        kept = {run: self.partition.read(range(run[0], sum(run))) for slot in (1, 3) for run in volumes[slot]}
        plan, writes = update.replace()
        self.assertEqual(plan['data_blocks'], sum(len(self.contents[NEW][slot]) for slot in (0, 2)) // PAGE)
        self.assertEqual((plan['installed'][0], plan['new'][0]), (OLD, NEW))
        for step in writes.STEPS:
            wrote = [(block, len(content) // PAGE) for block, content in writes.blocks(step)]
            self.assertTrue(wrote)
            self.assertFalse(meets(wrote, held), step)
            if step == 'pages':
                self.assertFalse(any(meets(wrote, runs) for runs in volumes.values()))
            for block, content in writes.blocks(step):
                self.partition.write(block, content)
            if step == 'bitmap':
                blocks, digest = writes.check
                read = self.partition.read(blocks)
                self.assertEqual(digest, hashlib.sha256(b''.join(read[b] for b in blocks)).hexdigest())
            now = OLD if step in ('pages', 'bitmap') else NEW
            self.assertEqual(self.partition.system().installed[0][1], now)
            self.assertEqual(self.partition.data(), {**self.contents[OLD], **{s: self.contents[now][s] for s in (0, 2)}})
            self.check()
        installed = self.partition.system().installed
        self.assertEqual([installed[slot] for slot in (1, 3)], [system.installed[slot] for slot in (1, 3)])
        self.assertEqual({run: self.partition.read(range(run[0], sum(run))) for run in kept}, kept)
        self.assertEqual([self.partition.volumes()[slot] for slot in (1, 3)], [volumes[slot] for slot in (1, 3)])
        # The iBoot system container's volumes go into the store the new system has just marked.
        self.assertTrue(self.add_volumes())
        self.check(0)
        self.check()
        self.assertEqual(self.partition.data(), {**self.contents[OLD], **{s: self.contents[NEW][s] for s in (0, 2)}})

    def test_the_iboot_system_container_gets_the_volumes_it_lacks(self):
        tools = system_disk.volume_tools()
        roles = {tools.ROLES[letter] for letter in system_disk.ISC_VOLUMES.values()}
        self.assertEqual({volume['role'] for volume in self.new['isc']['volumes']}, roles)
        self.assertEqual({volume['role'] for volume in self.record['isc']['volumes']}, roles - {tools.ROLES['B']})
        volumes = lambda: system_disk.volumes_of(tools.Transaction(self.partition.system().store.window(system_disk.MIB // PAGE)), tools)   # noqa: E731
        before = volumes()
        writes = self.partition.system().complete_isc(self.mkapfs, UUIDS)
        for step in writes.STEPS:
            for block, content in writes.blocks(step):
                self.partition.write(block, content)
            self.assertEqual(volumes(), before if step in ('pages', 'bitmap')
                             else {**before, len(before): (tools.ROLES['B'], UUIDS['iSCPreboot'])})
            self.check(0)
        self.assertIsNone(self.partition.system().complete_isc(self.mkapfs, UUIDS))
        self.check()

    def add_volumes(self):
        """What the installer's tool does to the partition; the commands it runs for it."""
        shell = LocalSerial(self.root)
        assembly = dict(PROGRAMS=self.mkapfs.parent, build_volumes=types.SimpleNamespace(UUID=UUIDS))
        with mock.patch.object(isc_volumes, 'macos_device', return_value=self.partition.path.name), \
                mock.patch.object(shell, 'run') as run:
            isc_volumes.main(shell, assembly)
        return run.call_args_list

    def test_the_installer_adds_the_volumes_once(self):
        self.assertTrue(self.add_volumes())
        self.check(0)
        self.assertIsNone(self.partition.system().complete_isc(self.mkapfs, UUIDS))
        self.assertFalse(self.add_volumes())

    def test_the_pieces_set_aside_are_the_last_that_hold_them(self):
        self.assertIsNone(self.partition.system().set_aside([BESIDE] * 5))
        pieces = self.fill({0: 23 * GIB, 24 * GIB: 25 * GIB, 60 * GIB: 24 * GIB})
        system = self.partition.system()
        (_, _), (first, blocks), last = pieces
        self.assertEqual(system.set_aside([BESIDE, BESIDE]), [last, (first + blocks - BESIDE // PAGE, BESIDE // PAGE)])
        self.assertIsNone(system.set_aside([BESIDE] * 3))   # 72 GiB are free, not in three pieces

    def test_a_container_that_cannot_be_read_for_certain_is_refused(self):
        system = self.partition.system()
        txn = system.tools.Transaction(system.live)
        chunk = next(c for c in range(len(txn.chunks)) if txn.chunk(c)[4])
        bitmap = system.store.block(system.first + txn.chunk(chunk)[4])
        reaper = next(system.tools.u64(m, 32) for m in txn.ephemeral
                      if system.tools.u64(m, 24) == system.tools.u64(txn.sb, system.tools.NX_REAPER))
        busy = bytearray(system.live.read([reaper])[reaper])
        struct.pack_into('<Q', busy, 80, next(oid for index, oid, _, _ in txn.volumes() if index == 0))
        for what, block, data in (('its bitmap has', bitmap, bytes(PAGE)),
                                  ('reaper is still deleting', system.store.block(system.first + reaper), system.tools.seal(busy))):
            with self.subTest(what):
                before = self.partition.read([block])[block]
                self.partition.write(block, data)
                with self.assertRaisesRegex(ValueError, what):
                    self.partition.system().set_aside([BESIDE])
                self.partition.write(block, before)
        self.assertTrue(self.partition.system().set_aside([BESIDE]))


if __name__ == '__main__':
    unittest.main()
