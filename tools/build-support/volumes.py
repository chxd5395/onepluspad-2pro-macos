#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build the system disk (Apple's system and the Data volume in one APFS container) and the packed project image on Linux."""
import errno
import hashlib
import json
import os
from pathlib import Path
import runpy
import shutil
import subprocess
import sys
import tempfile
import tomllib

REPO = Path(__file__).resolve().parents[2]
IMAGE = REPO / 'image'
COMPONENTS = {'OS', 'Cryptex1,SystemOS', 'Cryptex1,AppOS', 'StaticTrustCache',
              'Cryptex1,SystemTrustCache', 'Cryptex1,AppTrustCache'}
TRUST_COMPONENTS = {'StaticTrustCache', 'Cryptex1,SystemTrustCache', 'Cryptex1,AppTrustCache'}


def _image_tools_digest(tools):
    state = hashlib.sha256()
    meta = {
        'apfsprogs': tools['apfsprogs']['commit'],
        'linux-apfs-rw': tools['linux-apfs-rw']['commit'],
        'guest': [tools['guest']['release'], *(deb['sha256'] for deb in tools['guest']['debs'])],
    }
    state.update(json.dumps(meta, sort_keys=True).encode())
    files = ['image/apfs_vm.py', 'image/packed_ramdisk.py']
    files += ['image/' + p for name in ('apfsprogs', 'linux-apfs-rw') for p in tools[name].get('patches', [])]
    for rel in files:
        state.update(rel.encode() + b'\0' + (REPO / rel).read_bytes() + b'\0')
    return state.hexdigest()


def disk_cache_key(root_identity, data_digest, size_mib, tools):
    """The system disk: its system part (root_inputs), what fills its Data volume, its size and the tools that write it."""
    board = runpy.run_path(str(REPO / 'tools/board.py'))['CONFIG']
    meta = {'root_identity': root_identity, 'data_digest': data_digest, 'size_mib': size_mib,
            'keyboard_types': board['desktop']['keyboard_types'], 'tools': _image_tools_digest(tools)}
    state = hashlib.sha256(json.dumps(meta, sort_keys=True).encode())
    for name in ('image/build_volumes.py', 'image/system_disk.py', 'image/data-template.sh', 'image/seed_settings.py',
                 'tools/build-support/volumes.py'):
        state.update(name.encode() + b'\0' + (REPO / name).read_bytes() + b'\0')
    return state.hexdigest()


def project_cache_key(project_digest, tools):
    meta = {'project_digest': project_digest, 'tools': _image_tools_digest(tools)}
    state = hashlib.sha256(json.dumps(meta, sort_keys=True).encode())
    state.update((IMAGE / 'build_volumes.py').read_bytes())
    return state.hexdigest()


def apple_trustcache_key(version, digests):
    state = hashlib.sha256('\0'.join([version, *sorted(digests)]).encode())
    state.update((IMAGE / 'apple_trust.py').read_bytes())
    return state.hexdigest()


def stage_encrypted(source, target, member):
    archive = source / member['file']
    saved = target / member['file']
    if archive.is_file() and not (saved.is_file() and not saved.is_symlink() and saved.samefile(archive)):
        with tempfile.TemporaryDirectory(dir=target) as temp:
            staged = Path(temp) / archive.name
            try:
                os.link(archive.resolve(), staged)
            except OSError as error:
                if error.errno not in (errno.EXDEV, errno.EPERM, errno.EACCES, errno.EOPNOTSUPP, errno.EMLINK):
                    raise
                shutil.copyfile(archive, staged)
            os.replace(staged, saved)
    key = Path('keys') / (member['file'] + '.fcs.pem')
    if (source / key).is_file():
        pem = (source / key).read_bytes()
        if hashlib.sha256(pem).hexdigest() != member['fcs_key_sha256']:
            raise ValueError(f'Wrong FCS key digest: {source / key}')
        (target / key.parent).mkdir(exist_ok=True)
        with tempfile.NamedTemporaryFile(dir=target / key.parent, delete=False) as tmp:
            tmp.write(pem)
        os.replace(tmp.name, target / key)


def verify_apple_file(path, want, message):
    """Verify a pinned Apple input once per (dev, ino, size, mtime_ns) identity."""
    path = Path(path)
    stamp = path.with_name(path.name + '.verified')
    st = path.stat()
    seen = f'{st.st_dev} {st.st_ino} {st.st_size} {st.st_mtime_ns} {want}\n'
    if not stamp.is_file() or stamp.read_text() != seen:
        with path.open('rb') as stream:
            if hashlib.file_digest(stream, 'sha256').hexdigest() != want:
                raise ValueError(message)
        stamp.write_text(seen)


def prepare_guest(work, inputs, guest, *, need_headers=True):
    base = work / 'tools'
    base.mkdir(exist_ok=True)
    root = base / ('guest-' + guest['release'])
    full_debs = guest['debs']
    kernel_debs = [d for d in full_debs if d['filename'].startswith('linux-image-')]
    debs = full_debs if need_headers else kernel_debs
    expected_full = hashlib.sha256(json.dumps([guest['release'], *(d['sha256'] for d in full_debs)]).encode()).hexdigest()
    expected = hashlib.sha256(json.dumps([guest['release'], *(d['sha256'] for d in debs)]).encode()).hexdigest()
    stamp = root / '.debs.sha256'
    valid = {expected_full} if need_headers else {expected_full, expected}
    if root.is_dir() and stamp.is_file() and stamp.read_text() in valid:
        return root
    stage_file = runpy.run_path(str(REPO / 'tools/build'))['stage_file']
    with tempfile.TemporaryDirectory(dir=base) as temp:
        extracted = Path(temp) / 'root'
        for pin in debs:
            deb = Path(temp) / pin['filename']
            try:
                stage_file(pin, inputs, deb)
            except SystemExit:
                if (inputs / pin['filename']).is_file():
                    raise
                print(f"Trying Ubuntu's Launchpad copy of {pin['filename']}", file=sys.stderr)
                stage_file(dict(pin, url=pin['mirror']), inputs, deb)
            subprocess.run(['dpkg-deb', '-x', deb, extracted], check=True)
        (extracted / '.debs.sha256').write_text(expected)
        if root.exists():
            shutil.rmtree(root, ignore_errors=True)
        try:
            extracted.rename(root)
        except OSError as error:
            if (error.errno not in (errno.EEXIST, errno.ENOTEMPTY)
                    or not (root / '.debs.sha256').is_file()
                    or (root / '.debs.sha256').read_text() not in valid):
                raise
    return root


def guest_environment(work, inputs):
    """Use the same pinned binaries for volume assembly and Mach-O inventory."""
    directory = os.environ.get('APFS_PREBUILT_DIR')
    if not directory:
        build = runpy.run_path(str(REPO / 'tools/build'))
        prebuilt = runpy.run_path(str(REPO / 'tools/build-support/prebuilt.py'))
        directory = prebuilt['build_host_tools'](work / 'tools', inputs, build, guest_work=work)
    guest = tomllib.loads((REPO / 'pins/image-tools.lock.toml').read_text())['guest']
    root = prepare_guest(work, inputs, guest, need_headers=False)
    return {'APFS_PREBUILT_DIR': str(directory), 'APFS_GUEST_ROOT': str(root)}


def scan_inventory(work, inputs, root, data, project, root_inventory):
    import trust_gate
    prev_env = dict(os.environ)
    try:
        os.environ.update(guest_environment(work, inputs))
        return trust_gate.scan(root, data, work, trust_gate.prepare_scanner(work), root_inventory=root_inventory,
                               project_image=project)
    finally:
        os.environ.clear()
        os.environ.update(prev_env)


def build(output, inputs, recipe, size, *, digests=None, root_identity=None, cryptex_in_system=False):
    """size: the system disk's size in MiB. digests and root_identity key the product cache (desktop.py)."""
    source_lock = REPO / 'pins/apple.lock.toml'
    lock = tomllib.loads(source_lock.read_text())
    build_pin = tomllib.loads((REPO / 'pins/kernel-build.lock.toml').read_text())
    version = build_pin['desktop_collection']['build']
    work = output / 'volumes'
    work.mkdir(parents=True, exist_ok=True)
    cache = work / 'apple' / version
    cache.mkdir(parents=True, exist_ok=True)
    pc = runpy.run_path(str(REPO / 'tools/build-support/product_cache.py'))
    cache_root = pc['resolve'](inputs)
    members = {m['component']: m for m in lock['member']
               if m['source'] == version and m['component'] in COMPONENTS}
    apple_digests = [m.get('plain_sha256', m['sha256']) for m in members.values()]
    images = {}
    fetch_lock = work / 'apple.lock.toml'

    def ensure_apple(needed):
        for comp in sorted(needed):
            if comp in images:
                continue
            m = members[comp]
            name = m.get('plain', m['file'])
            local = inputs / 'apple' / version / name
            if (cache / name).is_file():
                pass
            elif local.is_file():
                (cache / name).symlink_to(local.resolve())
            else:
                # fetch-inputs records verified digests. Keep that mutable state beside the output.
                if not fetch_lock.is_file():
                    shutil.copyfile(source_lock, fetch_lock)
                if m.get('plain'):
                    stage_encrypted(inputs / 'apple' / version, cache, m)
                subprocess.run([sys.executable, REPO / 'tools/fetch-inputs.py', 'fetch', '--lock', fetch_lock, '--cache', cache.parent,
                                '--source', version, '--only', m['file']], check=True)
            path = cache / name
            want = m.get('plain_sha256', m['sha256'])
            verify_apple_file(path, want, f'Wrong {name} digest; supply the pinned input at {local}')
            images[comp] = path

    env = dict(os.environ, PYTHONDONTWRITEBYTECODE='1')
    tools = tomllib.loads((REPO / 'pins/image-tools.lock.toml').read_text())

    def run_volume(volume, extra_args=()):
        env.update(guest_environment(work, inputs))
        command = [sys.executable, IMAGE / 'build_volumes.py', volume, cache, work]
        if recipe:
            command += ['--recipe', recipe.resolve()]
        command += list(extra_args)
        subprocess.run(command, check=True, env=env)

    # 1. The system disk (disk.img, its layout disk.json and the empty seed scratch-disk.img the boot bundle carries)
    names = ('disk.img', 'disk.json', 'scratch-disk.img')
    if (work / 'disk.img').is_file() and (work / 'disk.img').stat().st_size != size << 20:
        for stale in names:
            (work / stale).unlink(missing_ok=True)
    if not all((work / name).is_file() for name in names):
        key = (disk_cache_key(root_identity, digests['Data'], size, tools)
               if root_identity and digests and 'Data' in digests else None)
        items = [(name, work / name) for name in names]
        restored = key is not None and pc['restore_tree'](cache_root, 'disk', key, items, hardlink_items=('disk.img',),
                                                           sparse_items=('disk.img',), private=True) is not None
        if not restored:
            ensure_apple({'OS', 'Cryptex1,SystemOS', 'Cryptex1,AppOS'})
            run_volume('Disk', ['--size-mib', str(size), *(['--cryptex-in-system'] if cryptex_in_system else [])])
            if key is not None:
                pc['store_tree'](cache_root, 'disk', key, items, hardlink_items=('disk.img',), sparse_items=('disk.img',),
                                 private=True)

    # 3. Project volume (project.img + scratch-project.img)
    if recipe and not all((work / name).is_file() for name in ('project.img', 'scratch-project.img')):
        pkey = project_cache_key(digests['Project'], tools) if digests and 'Project' in digests else None
        restored_project = (pkey is not None and pc['restore_tree'](
            cache_root, 'project', pkey,
            [('project.img', work / 'project.img'), ('scratch-project.img', work / 'scratch-project.img')],
            hardlink_items=('project.img', 'scratch-project.img'), sparse_items=('project.img',), private=True) is not None)
        if not restored_project:
            run_volume('Project')
            if pkey is not None:
                pc['store_tree'](
                    cache_root, 'project', pkey,
                    [('project.img', work / 'project.img'), ('scratch-project.img', work / 'scratch-project.img')],
                    hardlink_items=('project.img', 'scratch-project.img'), sparse_items=('project.img',), private=True)

    # The Apple trust cache is cut from the pinned members: a new pin or tool change makes it again.
    stamp = work / 'apple.trustcache.sha256'
    tkey = apple_trustcache_key(version, apple_digests)
    if not (work / 'apple.trustcache').is_file() or not stamp.is_file() or stamp.read_text().strip() != tkey:
        if pc['restore_tree'](cache_root, 'apple-trustcache', tkey,
                              [('apple.trustcache', work / 'apple.trustcache')], private=True) is not None:
            stamp.write_text(tkey + '\n')
        else:
            ensure_apple(TRUST_COMPONENTS)
            (work / 'apple.trustcache').unlink(missing_ok=True)
            subprocess.run([sys.executable, IMAGE / 'apple_trust.py', cache, work / 'apple.trustcache'],
                           check=True, env=env)
            stamp.write_text(tkey + '\n')
            pc['store_tree'](cache_root, 'apple-trustcache', tkey,
                             [('apple.trustcache', work / 'apple.trustcache')], private=True)
    print(f'{work / "disk.img"}\n{work / "scratch-disk.img"}\n{work / "apple.trustcache"}')
    if (work / 'scratch-project.img').is_file():
        print(work / 'scratch-project.img')
