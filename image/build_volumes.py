# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build the system disk or the packed project image from the pinned raw IPSW members.

The system disk (image/system_disk.py) is Apple's OS container with the Data, Preboot and VM volumes added and the Data volume
in a group with Apple's System volume. Apple's System volume is left as Apple made it: the OS cryptex (the dyld shared cache)
and the App cryptex go to the Preboot volume, at Cryptexes/OS and Cryptexes/App, where the System volume's
/System/Cryptexes links point. --cryptex-in-system instead lays the OS cryptex over the System volume's root and makes
Preboot's Cryptexes/OS a link to it, as macOS-DroidVM does; it changes Apple's System volume and is off by default.

Use a separate work directory for each concurrent invocation. An optional TOML recipe
has a [settings] table (user, password, auto_login, skip_setup, language, locale), plus [[file]] entries with volume ("Data"
or "Project"), source (regular file, relative to the recipe), path (volume-relative), optional uid,
gid and mode (integer). With Setup Assistant skipped, language (default "zh-Hans") and locale
(default "zh_CN" for it, "en_US" for "en"; required for other languages) set the system's and the
account's language and region. Keep recipes containing credentials private.

The project image holds the project's own components. The boot bundle carries it, and at boot
each directory listed in the recipe's project_mounts is shown read-only over the directory of
the same path: System/... of the system, every other of the Data volume. Such a view makes the
whole directory read-only, so list only directories nobody else writes. Every Project file lies
below one of those directories; the image records them in /.project-mounts for the kernel.
"""
import argparse
import io
import json
from pathlib import Path, PurePosixPath
import re
import runpy
import sys
import tarfile
import tempfile
import tomllib

from apfs_vm import HERE, Tools, job, q, run, volume_job
from packed_ramdisk import pack
import seed_settings as seed
import system_disk

BOARD = runpy.run_path(str(HERE.parent / 'tools/board.py'))['CONFIG']
# The kernel mounts Data and Preboot by these UUIDs (Data: kern_exec.c XNU_OWNER_DATA_VOLUME_UUID; Preboot: the board's
# /chosen/owner-preboot-uuid) and the project image by its own.
UUID = {'Data': '8748FE31-7E7F-4BFA-A7E2-7A4F5E14D0F6', 'Preboot': BOARD['adt']['chosen']['string']['owner-preboot-uuid'],
        'VM': '94D9A681-30FD-4E05-A25B-CCC880E223F4', 'xART': 'BEAD0774-B5B1-4340-AA3E-281CFF2E0EF1',
        'Hardware': '309C890D-A9BD-4465-9741-9826BB6C3C70', 'iSCPreboot': '8A7B9546-1F9B-402A-BB56-19ABF4557660',
        'Project': '5E1D2B7C-93A4-4F06-8C2E-6B0F4D9A71C3'}
VOLUME = {'System': 0, 'Data': 1, 'Preboot': 2, 'VM': 3}   # the main container's volumes, by the Linux driver's vol=
RECIPE_VOLUMES = ('Data', 'Project')
MOUNTS = '.project-mounts'


# File data is copied decompressed. APFS compression and link representation
# stay with the source inode; policy flags and ordinary Apple xattrs travel.
ARCHIVE_OPTIONS = """export TAR_OPTIONS='--xattrs --xattrs-include=trusted.apfs.archive_flags --xattrs-include=osx.* --xattrs-exclude=osx.com.apple.decmpfs --xattrs-exclude=osx.com.apple.fs.symlink --xattrs-exclude=osx.com.apple.fs.firmlink --xattrs-exclude=osx.com.apple.ResourceFork'
"""


def empty(path, size):
    with path.open('xb') as dest:
        dest.truncate(size)


def project_mounts(recipe):
    """The directories the project image provides, validated against its files."""
    mounts = [PurePosixPath(m) for m in recipe.get('project_mounts', [])]
    files = [PurePosixPath(i['path']) for i in recipe.get('file', []) if i['volume'] == 'Project']
    for mount in mounts:
        if mount.is_absolute() or '..' in mount.parts or not mount.parts or len(str(mount)) > 200:
            raise ValueError(f'invalid project mount: {mount}')
        if any(other != mount and other.is_relative_to(mount) for other in mounts):
            raise ValueError(f'project mount contains another: {mount}')
        if not any(file.is_relative_to(mount) and file != mount for file in files):
            raise ValueError(f'project mount without files: {mount}')
    for file in files:
        if not any(file.is_relative_to(mount) for mount in mounts):
            raise ValueError(f'project file outside the project mounts: {file}')
    listing = ''.join(f'{mount}\n' for mount in mounts).encode()
    if len(listing) > 4000:
        raise ValueError('too many project mounts for the kernel to read')
    return listing


def overlay(path, volume, recipe, settings, originals):
    with tarfile.open(path, 'x') as tar:
        has_launchd_overrides = False
        if volume == 'Project':
            listing = project_mounts(recipe)
            entry = tarfile.TarInfo(MOUNTS)
            entry.mode, entry.size = 0o644, len(listing)
            tar.addfile(entry, io.BytesIO(listing))
        for item in recipe.get('file', []):
            if item['volume'] not in RECIPE_VOLUMES:
                raise ValueError('invalid overlay volume')
            if item['volume'] != volume:
                continue
            dest = PurePosixPath(item['path'])
            if dest.is_absolute() or '..' in dest.parts or not dest.parts:
                raise ValueError('expected a relative destination within the volume')
            if 'link' in item:
                entry = tarfile.TarInfo(str(dest))
                entry.type, entry.linkname, entry.mode = tarfile.SYMTYPE, item['link'], 0o755
                tar.addfile(entry)
                continue
            src = recipe['base'] / item['source']
            if not src.is_file():
                raise ValueError(f'expected a regular file: {src}')
            entry = tarfile.TarInfo(str(dest))
            entry.size = src.stat().st_size
            entry.uid, entry.gid = item.get('uid', 0), item.get('gid', 0)
            entry.mode = item.get('mode', src.stat().st_mode & 0o777)
            if volume == 'Data' and str(dest) == seed.DISABLED:
                data = seed.launchd_overrides(src.read_bytes())
                entry.size = len(data)
                tar.addfile(entry, io.BytesIO(data))
                has_launchd_overrides = True
            else:
                with src.open('rb') as file:
                    tar.addfile(entry, file)
        if volume == 'Data':
            for dest, data, mode, uid, gid in seed.files(settings, originals):
                if dest == seed.DISABLED and has_launchd_overrides:
                    continue
                entry = tarfile.TarInfo(dest)
                if mode == seed.SYMLINK:
                    entry.type, entry.linkname, entry.mode, entry.uid, entry.gid = tarfile.SYMTYPE, data.decode(), 0o755, uid, gid
                    tar.addfile(entry)
                    continue
                entry.mode, entry.uid, entry.gid, entry.size = mode, uid, gid, len(data)
                tar.addfile(entry, io.BytesIO(data))


def original_settings(tools, os_image, tmp):
    """OS_IMAGE: Apple's OS container, an image path or a container window (volume_job)."""
    archive = tmp / 'originals.tar'
    empty(archive, 16 << 20)
    sources = ' '.join(map(q, (seed.USERS, seed.STAFF, seed.ADMIN, seed.LOGIN, seed.DISABLED)))
    script = f'''cd System/Library/Templates/Data
set --
for path in {sources} {q(seed.TEMPLATE)}/*/{q(seed.GLOBAL)}; do
    if test -e "$path"; then set -- "$@" "$path"; fi
done
test "$#" -gt 0
/usr/bin/tar -cf "$out" "$@"
'''
    volume_job(tools, 'preferences', os_image, VOLUME['System'], script, tmp.parent/'preferences.log',
               inputs={'out': (archive, 'output')}, writable=False)
    with tarfile.open(archive) as tar:
        return {e.name: tar.extractfile(e).read() for e in tar if e.isfile()}


def stage_data(tools, container, os_image, tmp, recipe):
    """Apple's Data template, the account and the recipe's Data files into the Data volume. OS_IMAGE: Apple's OS container, or
    None to read Apple's System volume from CONTAINER, where it is the same volume."""
    work = tmp.parent
    archive = tmp / 'overlay.tar'
    settings = recipe.get('settings', {})
    overlay(archive, 'Data', recipe, settings, original_settings(tools, os_image or container, tmp))
    env = {'SEED_USER': settings.get('user', ''), 'SEED_TEMPLATES': ' '.join(seed.user_templates(settings))}
    inputs = {'os': (os_image, 'apfs') if os_image else (VOLUME['System'], 'volume'), 'overlay': (archive, 'file')}
    volume_job(tools, 'Data', container, VOLUME['Data'], ARCHIVE_OPTIONS + (HERE / 'data-template.sh').read_text(),
               work/'Data.log', inputs=inputs, env=env)
    verify = '''ls -ld *
/usr/bin/tar -df "$overlay"
test -d private/var/db/dslocal/nodes/Default/users
ls -ld Library/Apple Users Volumes private/var
'''
    volume_job(tools, 'Data-verify', container, VOLUME['Data'], verify, work/'Data-verify.log',
               inputs={'overlay': (archive, 'file')}, writable=False)


def cryptexes(tools, container, system_cryptex, app_cryptex, in_system):
    """The OS and App cryptexes into the Preboot volume (or the OS cryptex over the System volume: --cryptex-in-system)."""
    work = tools.work.parent
    script = ARCHIVE_OPTIONS + (HERE / 'system-cryptex.sh').read_text()
    env = {'PART': 'preboot', 'IN_SYSTEM': int(in_system)}
    inputs = {'app': (app_cryptex, 'apfs'), 'os': (system_cryptex, 'apfs')}
    volume_job(tools, 'cryptex', container, VOLUME['Preboot'], script, work/'cryptex.log', inputs=inputs, env=env)
    if in_system:
        volume_job(tools, 'cryptex-system', container, VOLUME['System'], script, work/'cryptex-system.log',
                   inputs={'os': (system_cryptex, 'apfs')}, env={'PART': 'system', 'IN_SYSTEM': 1})


def check(tools, disk, layout, work=None):
    """The pinned apfsck over both containers of the disk, in the guest (each container is a window of the disk)."""
    work = work or tools.work.parent
    apfsck = tools.apfsck()
    script = ''.join(f'status=0; {q(apfsck)} {device} || status=$?; echo "apfsck {name}: $status"\n'
                     for device, name in (('/dev/vda', 'isc'), ('/dev/vdb', 'main')))
    windows = {i: (layout[name]['offset'], layout[name]['size']) for i, name in enumerate(('isc', 'main'))}
    text = job(tools, 'apfsck', script, [(disk, False), (disk, False)], work/'apfsck.log', ranges=windows,
               binaries={str(apfsck): apfsck})
    if re.findall(r'apfsck (isc|main): (\d+)', text) != [('isc', '0'), ('main', '0')]:
        raise RuntimeError(f'apfsck found errors in the system disk (log {work / "apfsck.log"})')


def system(tools, disk, size, image, recipe, in_system, tmp=None, grown=None):
    """The system disk DISK of SIZE bytes. On a disk written in place (system_disk.assemble), image('OS') is None (Apple's
    container is in place), GROWN the bytes its main container has until system_disk.finish, and TMP a scratch directory; the
    check then waits for finish()."""
    tmp = tmp or disk.parent
    layout = system_disk.assemble(image('OS'), disk, size, UUID, tools.mkapfs(), grown, tmp)
    container = (disk, layout['main']['offset'], grown or layout['main']['size'])
    cryptexes(tools, container, image('Cryptex1,SystemOS'), image('Cryptex1,AppOS'), in_system)
    stage_data(tools, container, image('OS'), tmp, recipe)
    if grown:
        return layout
    check(tools, disk, layout)
    layout = system_disk.volumes(disk, tools.mkapfs())
    for name, container in layout.items():
        for v in container['volumes']:
            print(f"{name} volume {v['index']} {v['name']!r} role {v['role']:#x} uuid {v['uuid']} group {v['group']} "
                  f"features {v['features']:#x}")
    return layout


def project(tools, disk, tmp, recipe):
    work = tmp.parent
    archive = tmp / 'overlay.tar'
    overlay(archive, 'Project', recipe, {}, {})
    inputs = {'overlay': (archive, 'file')}
    volume_job(tools, 'Project', disk, 0, ARCHIVE_OPTIONS + '/usr/bin/tar -xpf "$overlay"\n', work/'Project.log', inputs=inputs)
    run([tools.apfsck(), disk])
    verify = f'/usr/bin/tar -df "$overlay"\ncat {MOUNTS}\n'
    volume_job(tools, 'Project-verify', disk, 0, verify, work/'Project-verify.log', inputs=inputs, writable=False)


def project_size_mib(recipe):
    """Room for the files with a third to spare for APFS metadata, and never below the smallest container mkapfs lays out well."""
    content = sum((recipe['base'] / i['source']).stat().st_size for i in recipe.get('file', []) if i['volume'] == 'Project')
    return max(64, (content * 4 // 3 >> 20) + 32)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('volume', choices=('Disk', 'Project'))
    parser.add_argument('cache', type=Path, help='IPSW cache directory named for the build')
    parser.add_argument('work', type=Path)
    parser.add_argument('--recipe', type=Path)
    parser.add_argument('--release', help='installed guest kernel release with matching headers')
    parser.add_argument('--kernel', type=Path, help='readable kernel image for that release')
    parser.add_argument('--size-mib', type=int, help='Disk: the system disk\'s size')
    parser.add_argument('--cryptex-in-system', action='store_true',
                        help='Disk: lay the OS cryptex over Apple\'s System volume instead of into Preboot (changes that volume)')
    args = parser.parse_args()
    work = args.work.resolve()
    members = tomllib.loads((HERE.parent/'pins/apple.lock.toml').read_text())['member']
    def image(name):
        member, = (m for m in members if m['component'] == name and m['source'] == args.cache.name)
        file = args.cache / member.get('plain', member['file'])
        return file
    recipe = tomllib.loads(args.recipe.read_text()) if args.recipe else {}
    if args.recipe:
        recipe['base'] = args.recipe.parent
    tools = Tools(work, args.release, args.kernel)
    with tempfile.TemporaryDirectory(dir=work) as tmpdir:
        tmp = Path(tmpdir)
        if args.volume == 'Disk':
            disk = tmp / 'disk.img'
            layout = system(tools, disk, args.size_mib << 20, image, recipe, args.cryptex_in_system)
            (tmp / 'disk.json').write_text(json.dumps(layout, indent=2) + '\n')
            system_disk.empty_seed(tmp / 'scratch-disk.img', args.size_mib << 20)
            for name in ('disk.img', 'scratch-disk.img', 'disk.json'):
                (tmp / name).chmod(0o600)
                (tmp / name).replace(work / name)
            return
        disk = tmp / 'project.img'
        empty(disk, (args.size_mib or project_size_mib(recipe)) << 20)
        run([tools.mkapfs(), '-L', 'Project', '-u', UUID['Project'], disk])
        project(tools, disk, tmp, recipe)
        packed = tmp / 'scratch-project.img'
        print(pack(disk, packed))
        packed.chmod(0o600)
        packed.replace(work / packed.name)
        disk.chmod(0o600)
        disk.replace(work / disk.name)


if __name__ == '__main__':
    main()
