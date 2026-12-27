#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""The mark on boot_a's GPT entry, on tables built here in the shape of the tablet's: what changes, every refusal, a power
cut at every write, and writes that do not read back."""
import contextlib
import io
from itertools import product
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest import mock
import zlib

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / 'tools/installer'))
import boot_slot  # noqa: E402
from boot_slot import Damaged, mark  # noqa: E402
from transport import LocalSerial  # noqa: E402

SECTOR = 4096
LAST = 634879
ENTRIES, BACKUP_ENTRIES = 2, 634875
COUNT, ENTRY_SIZE = 96, 128
BOOT_A, BOOT_B = 12, 48
FLASHED = 0x003F << 48   # what fastboot flash leaves
SLOT_AT = 1456 + 6   # boot_a's A/B byte in the first sector of the entries
COPIES = {1: ENTRIES, LAST: BACKUP_ENTRIES}


def extent(number):
    return 6 + (number - 1) * 24576, 5 + number * 24576


def entries(names=None, flags=None):
    names = {BOOT_A: 'boot_a', BOOT_B: 'boot_b', **(names or {})}
    flags = {BOOT_A: FLASHED | 1, BOOT_B: 0x0082 << 48, **(flags or {})}
    table = b''.join(struct.pack('<16s16sQQQ72s', b'K' * 16, bytes([n]) * 16, *(extent(n) if n <= 24 else (n, n)),
                                 flags.get(n, 0), names.get(n, f'part{n}').encode('utf-16-le')) for n in range(1, 61))
    return table.ljust(COUNT * ENTRY_SIZE, b'\0')


def header(lba, other, table, at=None):
    def pack(crc):
        return struct.pack('<8sIIIIQQQQ16sQIII', b'EFI PART', 0x10000, 92, crc, 0, lba, other, 6, 634874, b'D' * 16,
                           at or COPIES[lba], COUNT, ENTRY_SIZE, zlib.crc32(table))
    # Bytes after the header proper are the writer's own and must survive.
    return pack(zlib.crc32(pack(0))).ljust(SECTOR - 4, b'\0') + b'tail'


def image(table=None, backup=None, headers=None):
    """{sector: data} of a disk whose copies hold TABLE and BACKUP."""
    table = table or entries()
    disk = {}
    for lba, data in ((1, table), (LAST, backup or table)):
        disk[lba] = (headers or {}).get(lba) or header(lba, LAST + 1 - lba, data)
        disk.update((COPIES[lba] + i, data[i * SECTOR:(i + 1) * SECTOR]) for i in range(len(data) // SECTOR))
    return disk


def complete(disk, lba):
    """The entries of the copy whose header is at LBA when both its CRCs hold, else None."""
    head = disk[lba]
    table = b''.join(disk[COPIES[lba] + i] for i in range(3))
    good = (zlib.crc32(head[:16] + bytes(4) + head[20:92]) == struct.unpack_from('<I', head, 16)[0] and
            zlib.crc32(table) == struct.unpack_from('<I', head, 88)[0])
    return table if good else None


class PowerCut(BaseException):
    pass


class FakeDisk:
    """A disk with a write cache of its own: a power cut before operation CUT_AT keeps any part of what was not flushed.
    LOSE maps a sector to how many of its writes the disk drops while reporting success, SPOIL one to how many it garbles."""
    sector = SECTOR

    def __init__(self, sectors, cut_at=None, lose=None, spoil=None, misread=None):
        self.stored, self.cached = dict(sectors), []
        self.cut_at, self.lose, self.spoil, self.misread = cut_at, dict(lose or {}), dict(spoil or {}), dict(misread or {})
        self.operations, self.written = 0, []

    def view(self):
        return {**self.stored, **dict(self.cached)}

    def step(self):
        if self.operations == self.cut_at:
            raise PowerCut
        self.operations += 1

    def read(self, lba, count):
        view = self.view()
        data = b''.join(view.get(lba + i, bytes(SECTOR)) for i in range(count) if lba + i <= LAST)
        boot_slot.need(len(data) == count * SECTOR, 'short read')
        if lba in self.misread:
            self.misread[lba] -= 1
            if self.misread[lba] == 0:
                return bytes(len(data))
        return data

    def write(self, lba, data):
        assert len(data) == SECTOR
        self.written.append(lba)
        self.cached.append((lba, data))
        self.step()
        if self.lose.get(lba):
            self.lose[lba] -= 1
            self.cached.pop()
        elif self.spoil.get(lba):
            self.spoil[lba] -= 1
            self.cached[-1] = (lba, b'\xff' * SECTOR)

    def flush(self):
        self.step()
        self.stored, self.cached = self.view(), []

    def after_cut(self):
        """Every disk the cut can leave: each unflushed write done, not done, or half done."""
        for outcome in product((0, SECTOR // 2, SECTOR), repeat=len(self.cached)):
            disk = dict(self.stored)
            for (lba, data), size in zip(self.cached, outcome):
                disk[lba] = data[:size] + disk[lba][size:]
            yield disk


def run(disk, saved=None):
    saved = [] if saved is None else saved
    return mark(disk, (BOOT_A, *extent(BOOT_A)), saved.append)


MARKED = image(entries(flags={BOOT_A: 0x007F << 48 | 1}))


class Mark(unittest.TestCase):
    def test_only_the_slot_byte_and_the_four_crcs_change(self):
        before, saved = image(), []
        disk = FakeDisk(before)
        self.assertTrue(run(disk, saved))
        self.assertEqual(disk.stored, MARKED)
        self.assertEqual(disk.written, [BACKUP_ENTRIES, LAST, ENTRIES, 1])
        changed = {(lba, i) for lba in before for i in range(SECTOR) if before[lba][i] != disk.stored[lba][i]}
        crcs = {(lba, i) for lba in COPIES for i in (*range(16, 20), *range(88, 92))}
        self.assertLessEqual(changed, crcs | {(ENTRIES, SLOT_AT), (BACKUP_ENTRIES, SLOT_AT)})
        self.assertLessEqual({(ENTRIES, SLOT_AT), (BACKUP_ENTRIES, SLOT_AT)}, changed)
        kept = {lba + i: data[i * SECTOR:(i + 1) * SECTOR] for copy in saved[0] for lba, data in copy.runs()
                for i in range(len(data) // SECTOR)}
        self.assertEqual(kept, before)

    def test_every_other_attribute_bit_stays(self):
        # Slot A as ABL leaves it after its last start: no retries, unbootable; and bits outside the A/B byte.
        disk = FakeDisk(image(entries(flags={BOOT_A: 0xA587 << 48 | 5})))
        self.assertTrue(run(disk))
        self.assertEqual(disk.stored, image(entries(flags={BOOT_A: 0xA57F << 48 | 5})))

    def test_a_marked_table_is_not_written(self):
        disk, saved = FakeDisk(MARKED), []
        self.assertFalse(run(disk, saved))
        self.assertEqual((disk.written, saved), ([], []))

    def test_a_table_that_is_not_as_expected_is_not_written(self):
        good, table = image(), entries()

        def flip(lba, at):
            return {**good, lba: good[lba][:at] + bytes([good[lba][at] ^ 1]) + good[lba][at + 1:]}
        other = entries(flags={7: 1 << 60})
        cases = {
            'primary header CRC': flip(1, 40),
            'primary entries CRC': flip(ENTRIES + 1, 0),
            'backup header CRC': flip(LAST, 40),
            'backup entries CRC': flip(BACKUP_ENTRIES + 1, 0),
            'the copies differ': image(table, other),
            'the backup header points elsewhere': image(headers={LAST: header(LAST, 2, table)}),
            'the primary header points elsewhere': image(headers={1: header(1, LAST - 1, table)}),
            'the primary header points past the disk': image(headers={1: header(1, LAST + 1, table)}),
            'both headers share the entries': image(headers={LAST: header(LAST, 1, table, at=ENTRIES)}),
            'boot_b is active': image(entries(flags={BOOT_B: 0x0086 << 48})),
            'boot_a is not active': image(entries(flags={BOOT_A: 0x003B << 48})),
            'no boot_a': image(entries(names={BOOT_A: 'boot'})),
            'two boot_a': image(entries(names={5: 'boot_a'})),
            'no boot_b': image(entries(names={BOOT_B: 'boot'})),
            'no GPT': {},
        }
        for name, sectors in cases.items():
            with self.subTest(name):
                disk, saved = FakeDisk(sectors), []
                with self.assertRaises(ValueError):
                    run(disk, saved)
                self.assertEqual((disk.written, saved), ([], []))
        first, last = extent(BOOT_A)
        for boot_a in ((BOOT_A + 1, first, last), (BOOT_A, first + 1, last), (BOOT_A, first, last - 1)):
            with self.subTest(boot_a=boot_a):
                disk = FakeDisk(good)
                with self.assertRaisesRegex(ValueError, 'elsewhere'):
                    mark(disk, boot_a, self.fail)
                self.assertEqual(disk.written, [])

    def test_nothing_is_written_unless_the_sectors_are_kept(self):
        disk = FakeDisk(image())
        with self.assertRaises(OSError):
            mark(disk, (BOOT_A, *extent(BOOT_A)), mock.Mock(side_effect=OSError('No space left on device')))
        self.assertEqual(disk.written, [])

    def test_a_write_that_does_not_read_back_is_undone(self):
        faults = [{kind: {lba: 1}} for kind in ('lose', 'spoil') for lba in (BACKUP_ENTRIES, LAST, ENTRIES, 1)]
        # The backup copy reads wrong only once both are written: its third read, after the check and its own readback.
        faults.append(dict(misread={LAST: 3}))
        for fault in faults:
            with self.subTest(fault):
                disk = FakeDisk(image(), **fault)
                with self.assertRaisesRegex(ValueError, 'put back as it was'):
                    run(disk)
                self.assertEqual(disk.stored, image())
                self.assertEqual(disk.cached, [])

    def test_a_copy_that_cannot_be_put_back_leaves_the_other_alone(self):
        for bad, other, state in ((LAST, 1, image()), (BACKUP_ENTRIES, 1, image()), (1, LAST, MARKED), (ENTRIES, LAST, MARKED)):
            with self.subTest(bad=bad):
                disk = FakeDisk(image(), spoil={bad: 99})
                with self.assertRaises(Damaged):
                    run(disk)
                self.assertEqual(complete(disk.stored, other), complete(state, other))

    def test_a_power_cut_at_any_point_leaves_a_complete_table(self):
        whole = {complete(image(), 1), complete(MARKED, 1)}
        faults = [{}, dict(misread={LAST: 3})] + [
            {kind: {lba: times}} for kind in ('lose', 'spoil') for lba in (BACKUP_ENTRIES, LAST, ENTRIES, 1) for times in (1, 99)]
        for fault in faults:
            uncut = FakeDisk(image(), **fault)
            with contextlib.suppress(ValueError, Damaged):
                run(uncut)
            self.assertGreaterEqual(uncut.operations, 6 if not fault else 3)
            for cut_at in range(uncut.operations):
                disk = FakeDisk(image(), cut_at=cut_at, **fault)
                with self.assertRaises(PowerCut):
                    run(disk)
                for left in disk.after_cut():
                    tables = {complete(left, lba) for lba in COPIES} - {None}
                    self.assertTrue(tables, (fault, cut_at))
                    self.assertLessEqual(tables, whole, (fault, cut_at))


class ScratchShell(LocalSerial):
    """The installer environment over a scratch tree, the ESP a directory."""

    def run(self, command, **kwargs):
        self.commands.append(command)
        point = self.path(boot_slot.ESP_MOUNT)
        if ' && mount ' in command:
            point.symlink_to(self.root / 'esp')
        elif 'umount' in command:
            point.unlink()
        return ''


class OnTheTablet(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        for path in ('run', 'dev', 'esp', 'sys/class/block/sde/queue', 'sys/class/block/sde12'):
            (self.root / path).mkdir(parents=True)
        block = self.root / 'sys/class/block'
        (block / 'sde/queue/logical_block_size').write_text('4096\n')
        (block / 'sde/uevent').write_text('MAJOR=8\nMINOR=64\nDEVNAME=sde\nDEVTYPE=disk\n')
        (block / 'sde12/uevent').write_text('MAJOR=8\nMINOR=76\nDEVNAME=sde12\nDEVTYPE=partition\nPARTN=12\nPARTNAME=boot_a\n')
        first, last = extent(BOOT_A)
        (block / 'sde12/start').write_text(f'{first * 8}\n')
        (block / 'sde12/size').write_text(f'{(last - first + 1) * 8}\n')
        self.store(image())
        self.shell = ScratchShell(self.root)
        self.shell.commands = []

    def store(self, sectors):
        with (self.root / 'dev/sde').open('wb') as disk:
            disk.truncate((LAST + 1) * SECTOR)
            for lba, data in sectors.items():
                disk.seek(lba * SECTOR)
                disk.write(data)

    def stored(self):
        with (self.root / 'dev/sde').open('rb') as disk:
            found = {}
            for lba in image():
                disk.seek(lba * SECTOR)
                found[lba] = disk.read(SECTOR)
            return found

    def main(self):
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            boot_slot.main(self.shell, '/dev/sda18')
        return out.getvalue()

    def test_marks_the_disk_and_keeps_its_sectors_on_the_esp(self):
        self.assertIn('marked as started successfully in both copies', self.main())
        self.assertEqual(self.stored(), MARKED)
        kept = {}
        for path in (self.root / 'esp' / boot_slot.SAVED).iterdir():
            lba, data = int(path.stem.removeprefix('sector-')), path.read_bytes()
            kept.update((lba + i, data[i * SECTOR:(i + 1) * SECTOR]) for i in range(len(data) // SECTOR))
        self.assertEqual(kept, image())
        self.assertIn('mount -t vfat -w /dev/sda18 ', self.shell.commands[0])
        self.assertIn('blockdev --setrw /dev/sde ', self.shell.commands[0])
        self.assertEqual(self.shell.commands[1:], [f'sync; umount {boot_slot.ESP_MOUNT}'])
        self.shell.commands.clear()
        self.assertIn('already marked', self.main())
        self.assertEqual(self.shell.commands, [])

    def test_a_refusal_says_how_to_start_slot_a_again_and_is_no_failure(self):
        broken = {**image(), 1: bytes(SECTOR)}
        self.store(broken)
        report = self.main()
        self.assertTrue(report.startswith('WARNING'))
        self.assertIn('fastboot --set-active=a', report)
        self.assertEqual(self.stored(), broken)

    def test_a_damaged_table_stops_here_and_again(self):
        with mock.patch.object(boot_slot, 'mark', side_effect=Damaged('sector 1')):
            with self.assertRaisesRegex(SystemExit, 'Do not restart'):
                self.main()
        self.assertTrue((self.root / 'run/installer-hold').is_file())
        with self.assertRaisesRegex(SystemExit, 'sector 1'):
            self.main()
        self.assertEqual(self.stored(), image())


if __name__ == '__main__':
    unittest.main()
