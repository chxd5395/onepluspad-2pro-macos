# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Add to the installed iBoot system container the volumes an earlier version left out: without iSCPreboot launchd waits 30 s at
each start.

The installer environment, which has mkapfs, runs this file for an update from a host and for one on the tablet."""
import os
from pathlib import Path
import runpy
import sys

from layout import CFG, MACOS_NAME, need, parse, validate
from transport import LocalSerial

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / 'image'))
import system_disk  # noqa: E402

TOOL = '/opt/erhai/src/tools/installer/isc_volumes.py'


def read_blocks(path, blocks):
    """BLOCKS of the macos partition at PATH: {block: data}."""
    with path.open('rb') as disk:
        return {block: os.pread(disk.fileno(), system_disk.PAGE, block * system_disk.PAGE) for block in blocks}


def write_store(shell, device, update, steps, wrote=None):
    """Write STEPS of a StoreUpdate to DEVICE, the macos partition, each on the disk before the next, and forget this kernel's
    copy of it. WROTE is told the pages of the first step as they are written."""
    shell.run('blockdev --setrw ' + CFG['disk'])
    with shell.path(device).open('r+b', buffering=0) as disk:
        for step in steps:
            for block, data in update.blocks(step):
                need(os.pwrite(disk.fileno(), data, block * system_disk.PAGE) == len(data), f'Short write to {device}')
                if wrote and step == 'pages':
                    wrote(len(data) // system_disk.PAGE)
            os.fsync(disk.fileno())
    shell.run(f'blockdev --flushbufs {device}')


def macos_device(shell):
    """The macos partition, by its name and type in a partition table that is one of ours."""
    table = parse(shell.run('installer-device inspect', quiet=True))
    need(validate(table).endswith('macos'), 'macOS is not installed here')
    return CFG['disk'] + str(table.part(MACOS_NAME).number)


def main(shell, assembly):
    """ASSEMBLY: build-support/tablet.py, which has the environment's programs and the volumes' UUIDs."""
    device = macos_device(shell)
    path = shell.path(device)
    with path.open('rb') as disk:
        pages = system_disk.store_pages(disk.seek(0, os.SEEK_END))
    update = system_disk.SystemUpdate(lambda blocks: read_blocks(path, blocks), pages).complete_isc(
        assembly['PROGRAMS'] / 'mkapfs', assembly['build_volumes'].UUID)
    if update:
        write_store(shell, device, update, update.STEPS)
    print('iBoot system container: ' + ('the volumes it lacked are added' if update else 'no volume is missing'))


if __name__ == '__main__':
    main(LocalSerial(), runpy.run_path(str(REPO / 'tools/build-support/tablet.py')))
