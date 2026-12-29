# SPDX-License-Identifier: BSD-2-Clause-Patent
"""The macOS this version carries (pins/), and how a system is told from another one."""
import hashlib
import json
from pathlib import Path
import tomllib

PINS = Path(__file__).resolve().parents[1] / 'pins'


def system_code(records):
    """The identity of a macOS system: SHA-256 of the Mach-O records (path, architecture, code directory hash) of its System and
    Preboot volumes, from the inventory of a system disk. They are Apple's, so every build of one macOS has the same. The Data
    volume's are left out: a recipe adds programs there, and an update does not write that volume."""
    system = sorted((r for r in records if not r['path'].startswith('/image/Data/')),
                    key=lambda r: (r['path'], r['cpu'], r['subtype']))
    return hashlib.sha256(json.dumps(system, sort_keys=True, separators=(',', ':')).encode()).hexdigest()


def release():
    """The pinned macOS: its version with the build, as people read it, and its identity."""
    pin = tomllib.loads((PINS / 'kernel-build.lock.toml').read_text())
    build = pin['desktop_collection']['build']
    product = tomllib.loads((PINS / 'apple.lock.toml').read_text())['source'][build]['product']
    return dict(macos=f'{product.removeprefix("macOS ")} ({build})', root_code_sha256=pin['macos_system']['root_code_sha256'])


def check_release(records):
    """Refuse a system disk that is not the pinned macOS: the installer on the tablet goes by the pin alone."""
    pinned, code = release(), system_code(records)
    if code != pinned['root_code_sha256']:
        raise ValueError(f'the system disk of macOS {pinned["macos"]} has root_code_sha256 {code}, but [macos_system] in '
                         f'pins/kernel-build.lock.toml says {pinned["root_code_sha256"]}: with a new macOS, change them together')


def version_record(version, records, disk_bytes, project_image=None, product=None):
    """EFI/DARWIN/VERSION of a system disk of DISK_BYTES whose inventory is RECORDS, of the project image beside it, and the
    tablet's name."""
    record = dict(version=version, macos=release()['macos'], disk_bytes=disk_bytes, root_code_sha256=system_code(records))
    if project_image is not None:
        record['project_sha256'] = hashlib.sha256(project_image).hexdigest()
    if product is not None:
        record['product'] = product
    return record
