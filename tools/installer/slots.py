# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Which slot holds the Android that starts. The active slot does not say: fastboot --set-active moves it alone.

The systems of both slots share the space in super, so the one written last is whole and the other is not. A slot's vbmeta
names the root of each partition's hash tree, and the top block of that tree gives the same root while the partition is whole.

The installer environment runs this file. It only reads, and prints one line:
SLOTS active=a|b android=a|b|updating|unknown vendor_boot_a=BYTES:SALT:SHA256|-
where the last is what vbmeta_a wants of vendor_boot_a, which goes_with() checks an image against."""
import hashlib
from pathlib import Path
import runpy
import struct

from layout import CFG
from transport import LocalFastboot, LocalSerial

AVB = runpy.run_path(str(Path(__file__).resolve().parents[1] / 'build-support/avbtool.py'))
PAGE = 4096
UNREADABLE = (OSError, ValueError, LookupError, struct.error, AVB['AvbError'])
# hardware/interfaces boot/1.1/types.hal MergeStatus.
SNAPSHOTTED, MERGING = 2, 3


def updating(misc, active):
    """Whether part of the system is still in an update's snapshots on userdata, by the misc_virtual_ab_message Android keeps in
    MISC at 32 KiB (bootable/recovery bootloader_message.h). A snapshot whose own slot starts again is dropped
    (libboot_control.cpp GetMiscVirtualAbMergeStatus)."""
    version, magic, status, source = struct.unpack_from('<BIBB', misc, 32 << 10)
    return (version, magic) == (2, 0x56740AB0) and (
        status == MERGING or status == SNAPSHOTTED and source != 'ab'.index(active))


def vbmeta(path):
    """The flags and the descriptors of the vbmeta image at PATH."""
    data = path.read_bytes()
    header = AVB['AvbVBMetaHeader'](data[:256])
    start = 256 + header.authentication_data_block_size + header.descriptors_offset
    return header.flags, AVB['parse_descriptors'](data[start:start + header.descriptors_size])


def extents(super_, slot):
    """The (first byte, bytes) runs in SUPER_ of each partition of SLOT (system/core liblp/metadata_format.h)."""
    super_.seek(PAGE)
    size = struct.unpack_from('<I', super_.read(PAGE), 40)[0]
    super_.seek(3 * PAGE + 'ab'.index(slot) * size)
    data = super_.read(size)
    header = struct.unpack_from('<I', data, 8)[0]
    parts, count, step, runs, _, width = struct.unpack_from('<6I', data, 80)
    found = {}
    for at in range(header + parts, header + parts + count * step, step):
        name, _, first, number = struct.unpack_from('<36s3I', data, at)
        linear = [struct.unpack_from('<QIQ', data, header + runs + i * width) for i in range(first, first + number)]
        found[name.rstrip(b'\0').decode()] = [(sector * 512, sectors * 512) for sectors, _, sector in linear]
    return found


def block(super_, runs, at):
    """The block AT bytes into the partition of RUNS; nothing past its end."""
    for first, size in runs:
        if at < size:
            super_.seek(first + at)
            return super_.read(PAGE)
        at -= size
    return b''


def whole(path, slot):
    """Whether super holds every partition of SLOT as its vbmeta describes it; None when that does not describe any, or has
    verification off, as with a system of one's own."""
    try:
        trees = []
        for name in ('vbmeta', 'vbmeta_system', 'vbmeta_vendor'):
            flags, found = vbmeta(path(f'{name}_{slot}'))
            if flags:
                return None
            trees += [d for d in found if isinstance(d, AVB['AvbHashtreeDescriptor'])]
        with path('super').open('rb') as super_:
            runs = extents(super_, slot)
            tops = [block(super_, runs.get(f'{d.partition_name}_{slot}', ()), d.tree_offset) for d in trees]
        return all(hashlib.new(d.hash_algorithm, d.salt + top).digest() == d.root_digest
                   for d, top in zip(trees, tops)) if trees else None
    except UNREADABLE:
        return None


def android(path, active):
    if updating(path('misc').read_bytes(), active):
        return 'updating'
    slots = {slot: whole(path, slot) for slot in 'ab'}
    if slots[active] is None:
        return 'unknown'
    # The same version installed again leaves both whole. So does an update of partitions that no vbmeta describes.
    if all(slots.values()):
        return active if path('vbmeta_a').read_bytes() == path('vbmeta_b').read_bytes() else 'unknown'
    found = next((slot for slot in 'ab' if slots[slot]), None)
    return found or ('updating' if None not in slots.values() else 'unknown')


def wanted(path):
    try:
        flags, found = vbmeta(path('vbmeta_a'))
    except UNREADABLE:
        return '-'
    return next((f'{d.image_size}:{d.salt.hex()}:{d.digest.hex()}' for d in found
                 if not flags and isinstance(d, AVB['AvbHashDescriptor']) and d.partition_name == 'vendor_boot'), '-')


def goes_with(image, want):
    """Whether the vendor_boot IMAGE is the one that WANT, of a SLOTS line, describes."""
    size, salt, digest = want.split(':')
    with open(image, 'rb') as stream:
        return hashlib.sha256(bytes.fromhex(salt) + stream.read(int(size))).hexdigest() == digest


def report(shell):
    def path(name):
        return shell.path('/dev/disk/by-partlabel/' + name)
    active = LocalFastboot(shell, CFG['disk']).variable('current-slot')
    return f'SLOTS active={active} android={android(path, active)} vendor_boot_a={wanted(path)}'


if __name__ == '__main__':
    print(report(LocalSerial()))
