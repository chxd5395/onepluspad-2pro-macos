# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 yzddmr6
# Origin: https://github.com/yzddmr6/onepluspad-2pro-mainline
# 0d1d32e870c94e5aff06f5b5b01aa5f3372ceaaf, tools/install.py (adapted workflow).
"""Standalone host installation, upgrade and recovery transactions."""
import argparse
import base64
import binascii
from contextlib import contextmanager
from dataclasses import asdict, replace
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import re
import runpy
import shlex
import shutil
import struct
import sys
import tarfile
import tempfile
import time
import uuid
import zlib

from layout import (
    BOOTLOADER,
    CFG,
    GIB,
    LAYOUT_SYSTEMS,
    LAYOUTS,
    LINUX_ROOTFS_NAME,
    MACOS_NAME,
    TRIPLET,
    TYPES,
    VARIANTS,
    Partition,
    Table,
    commands,
    identify,
    keep_partitions,
    need,
    parse,
    plan,
    product,
    show,
    stock,
    validate,
)
import boot_slot
import identity
import isc_volumes
import sensors
import slots
from sparse import encode, logical_size, zero_image
from transport import CHUNK, Fastboot, Serial, intact, preflight, quote

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / 'boot/menu'))
import config as menu_config  # noqa: E402
sys.path.insert(0, str(REPO / 'image'))
import system_disk  # noqa: E402

MENU = 'EFI/UniXNU/unixnu.toml'
MEMORY_RULES = REPO / 'tools/erhai-memory.py'
HOOK_TOOL = REPO / 'tools/boot-hook.py'
AVBTOOL = REPO / 'tools/build-support/avbtool.py'
BOARD = runpy.run_path(str(REPO / 'tools/board.py'))
HAS_SENSORS = 'Sm8750Sensors' in BOARD['MODULES']
STAGE0_META_MAGIC = b'STAGE0-META-V1\0\0'
INSTALLER_MARK = b'erhai.installer=1'
GUARD_RECORD_BYTES = 64
# XNU 0056 timed warm reset (machine_routines.c). Measured OPD2413 fresh-install first boots (flattening
# 26,879 Data seed pages): WindowServer exec at 41 s, loginwindow at 51-53 s, full desktop at 96-99 s
# (resumed boots reach desktop in 31-39 s). 180 s leaves ~80 s idle desktop headroom after boot-healthy.
TRIAL_RESET_SECONDS = 180
TRIAL_BOOT_ARGS = f'erhai-reset-after={TRIAL_RESET_SECONDS}'
# Derived from TRIAL_RESET_SECONDS plus the 120 s RAM-session reconnect ceiling: measured pre-XNU boot
# (ABL + UEFI + 3 s multi-OS menu + DarwinBoot) is ~20 s and warm reset into the RAM installer is <25 s.
TRIAL_RECONNECT_SECONDS = TRIAL_RESET_SECONDS + 120


def decode_guard(raw):
    """The newest valid boot guard record (boot/guard/boot_guard.h) from the first 64 bytes of both macos_nvram
    slots: (launcher, boot_bin, macos, linux_os), all zero when neither slot is valid."""
    if len(raw) != 2 * GUARD_RECORD_BYTES:
        raise ValueError(f'Expected {2 * GUARD_RECORD_BYTES} boot guard bytes, got {len(raw)}')
    best = None
    for start in (0, GUARD_RECORD_BYTES):
        record = raw[start:start + GUARD_RECORD_BYTES]
        magic, version, sequence = struct.unpack_from('<4sII', record)
        if magic != b'BGRD' or version != 1 or struct.unpack_from('<I', record, 60)[0] != zlib.crc32(record[:60]):
            continue
        if best is None or 0 < (sequence - best[0]) % 2**32 < 2**31:
            best = (sequence, tuple(record[12:16]))
    return best[1] if best else (0, 0, 0, 0)


def digest(path):
    with Path(path).open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def version_fields(text):
    """The fields of an ESP's VERSION file; none when it is not one."""
    try:
        fields = json.loads(text)
    except json.JSONDecodeError:
        return {}
    return fields if isinstance(fields, dict) else {}


def save_json(path, obj):
    with Path(path).open('x') as stream:
        json.dump(obj, stream, indent=2)
        stream.write('\n')
        stream.flush()
        os.fsync(stream.fileno())


UPDATE_FORMAT = 'update-1'
SCAN = 'EFI/DARWIN/scan'
# What an update on the tablet takes BOOT.BIN's trust from instead of the system disk: it goes with the system on the disk.
SCAN_FILES = dict(scan_inventory='root-inventory.json', scan_trust='apple.trustcache', scan_region='recipe.toml',
                  scan_disk='disk.json')
# The ESP files an update replaces, in the order they take their names: role, path, the name the one before keeps. The scan's
# disk.json is the last: it says which system the others go with (staged_files).
ESP_FILES = (('payload', 'EFI/DARWIN/BOOT.BIN', 'EFI/DARWIN/BOOT.PREV.BIN'), ('version', 'EFI/DARWIN/VERSION', None),
             ('uni_xnu_efi', 'EFI/UniXNU/UniXNU.efi', 'EFI/UniXNU/UniXNU.prev.efi'),
             ('ext4_dxe', 'EFI/UniXNU/Ext4Dxe.efi', None),
             *((role, f'{SCAN}/{name}', None) for role, name in SCAN_FILES.items()))
# An update that replaced the system and then could not write boot_a keeps the ESP files that go with the new system.
REPLACED_ROLLBACK = ('was restored; the system was replaced, so the ESP keeps this bundle\'s BOOT.BIN, which goes with it. To go '
                     'back, run update with the previous installation bundle and the tools/install of its version: it puts that '
                     'system back and keeps the Data volume')


UPDATE_FILES = dict(installer='installer.img', payload='BOOT.BIN', version='VERSION', stage0='stage0.bin',
                    uefi_esp='uefi-esp.img', uni_xnu_efi='UniXNU.efi', ext4_dxe='Ext4Dxe.efi', **SCAN_FILES)


def update_files(layout):
    linux = 'linux' in LAYOUT_SYSTEMS[layout]
    return {role: name for role, name in UPDATE_FILES.items() if linux or role != 'ext4_dxe'}


# The error screen shows 300 characters.
ON_B = ('Android is in slot B, and the boot partitions of slot A are of an older version: Android would show a black screen after '
        'the installation. Nothing was written. Start Android, install the full package of the same version once with its local '
        'installation, which moves it to slot A, then install again')
UPDATING = ('Android has not finished a system update, and part of it is still on userdata: Android would not start once that is '
            'erased. Nothing was written. Start Android, wait until the update has finished, then try again')
UNFINISHED = ('Android has not finished a system update, and this erases the part of it on userdata: Android will not start again until '
              'its full package has been flashed')


class Installer:
    boot_unmarked = False
    earlier_backup = None   # the tablet's, from its ESP

    def __init__(self, args, fastboot=None, serial=None, board_toml=BOARD['TOML'], gop_toml=BOARD['GOP']):
        self.args = args
        self.fb = fastboot or Fastboot(args.serial, args.fastboot)
        self.channel = serial
        self.work = args.work.resolve()
        self.bundle = args.bundle.resolve() if args.bundle else None
        self.manifest = json.loads((self.bundle / 'install.json').read_text()) if self.bundle else None
        self.apply = args.erase_android or args.execute
        self.verified = set()
        self.board_toml = Path(board_toml)
        self.gop_toml = Path(gop_toml)
        if self.bundle:
            need(isinstance(self.manifest, dict), 'Invalid install.json')
            fmt = self.manifest.get('format')
            need(fmt == UPDATE_FORMAT or (type(fmt) is int and fmt == 2), 'Unknown bundle format')
            if fmt == UPDATE_FORMAT:
                need(args.action == 'update' and not args.installer_image,
                     'An update bundle requires update without --installer-image')
                self.validate_update_bundle()
            elif args.action == 'update':
                self.validate_bundle()

    def file(self, role):
        entry = self.manifest['files'][role]
        path = self.bundle / entry['name']
        need(path.is_file(), f'Missing {role}: {path}')
        need(path.stat().st_size == entry['bytes'], f'{role} file size differs')
        return path

    def verify_files(self, roles):
        for role in roles:
            if role not in self.verified:
                need(digest(self.file(role)) == self.manifest['files'][role]['sha256'], f'{role} digest differs')
                self.verified.add(role)

    def connect(self, timeout=120):
        need(self.fb.variable('is-userspace') == 'no', 'Use bootloader fastboot, not fastbootd')
        need(self.fb.variable('current-slot') == 'a', 'Only active slot A is supported')
        need(self.fb.variable('unlocked').lower() in ('yes', 'true'), 'Unlock the tablet before installation')
        if not self.args.installer_image:
            self.verify_files(['installer'])
        image = self.args.installer_image or self.file('installer')
        if self.channel is None:
            preflight()
        self.fb.run('boot', image)
        self.wait_ram_session(timeout=timeout)

    def wait_ram_session(self, timeout=120):
        if self.channel is None:
            self.channel = Serial(self.args.port, timeout=timeout, serial=self.args.serial)
        self.read_tablet(self.channel.run('installer-device inspect'))

    def boot_identity(self, words):
        """The board project IDs ABL gave this boot, checked against the tablet the installer was pointed at."""
        projects = [w.removeprefix('oplusboot.prjname=') for w in words if w.startswith('oplusboot.prjname=')]
        need(any(pid in v['project_ids'] for v in VARIANTS.values() for pid in projects), 'Wrong board project ID')
        need(any(s in words for s in ('oplusboot.serialno=' + self.args.serial, 'androidboot.serialno=' + self.args.serial)),
             'Serial port belongs to a different tablet')
        return projects

    def read_tablet(self, raw):
        model = re.search(r'^MODEL=(.*)$', raw, re.M)
        cmdline = re.search(r'^CMDLINE=(.*)$', raw, re.M)
        default, codename = BOARD['CONFIG']['variants'][0]['product'], BOARD['DTS'].stem
        need(model and (model[1] == default or f',{codename}-' in model[1]), 'Wrong tablet model')
        need(cmdline is not None, 'Missing bootloader identity')
        words = cmdline[1].split()
        projects = self.boot_identity(words)
        need('rdinit=/init' in words and 'erhai.installer=1' in words, 'Not running the RAM installer')
        mounts = raw.partition('\nMOUNTS\n')[2]
        need(not re.search(r'^/dev/(?:sd|disk/)', mounts, re.M), 'A storage filesystem is already mounted')
        slots = re.search(r'^SLOTS active=(\S+) android=(\S+) vendor_boot_a=(\S+)$', raw, re.M)
        need(slots, 'The installer environment did not report the slots')
        active, self.android, self.wanted = slots.groups()
        need(active == 'a', 'Only active slot A is supported')
        self.raw = raw
        self.table = parse(raw)
        self.existing = validate(self.table)
        tablet = self.model = identify(self.table)
        if projects is not None:
            need(any(pid in tablet['project_ids'] for pid in projects),
                 f'Project ID {", ".join(projects)} is not one of the {tablet["product"]}\'s '
                 f'({", ".join(tablet["project_ids"])}), the model its GPT is from; nothing was written')
        self.product = product(tablet, projects)
        print(f'Model: {self.product or tablet["product"]} ({tablet["name"].upper()}), '
              f'project ID {", ".join(projects or ["from the GPT"])}')
        if self.manifest is not None:
            built = VARIANTS.get(self.manifest.get('model'), {}).get('product', 'another model')
            need(self.manifest.get('model') == tablet['name'],
                 f'This bundle is for the {built}; build one for this tablet with --model {tablet["name"]}')
        print(f'Disk: {self.table.sectors} sectors')
        show(self.table)

    def to_bootloader(self):
        """Back to fastboot, the way every step there is reached: slot A has to be the active one still."""
        self.channel.reboot_bootloader()
        need(self.fb.variable('current-slot') == 'a', 'Active slot changed')

    def finish_preview(self):
        self.to_bootloader()
        print('Returned to fastboot without issuing storage write commands.')

    def inspect(self):
        self.check_memory()

    def check_memory(self):
        """Refuse a tablet whose live device tree the boot firmware could not turn into a memory map: SEC and
        DarwinLoader apply the same rules at every boot."""
        with tempfile.TemporaryDirectory() as temporary:
            fdt = Path(temporary) / 'live.dtb'
            self.channel.download('/sys/firmware/fdt', fdt)
            try:
                runpy.run_path(str(MEMORY_RULES))['extract'](fdt)
            except (ValueError, KeyError, IndexError, struct.error) as error:
                raise ValueError(f'The boot firmware cannot build a memory map from this tablet\'s device tree ({error}); '
                                 'nothing was written') from error

    def mark_boot(self):
        """Last, whether or not this run wrote boot_a: its starts have been counted since it was first written."""
        self.boot_unmarked = not boot_slot.request(self.channel, CFG['disk'] + str(self.table.part('macos_esp').number))

    def preview_mark_boot(self):
        self.preview('mark boot_a as started successfully: its A/B attribute bits and the CRCs over them in both copies of the '
                     f'GPT; the sectors before are kept on the ESP in {boot_slot.SAVED}')

    def preview(self, command):
        print('PLAN ' + command, flush=True)

    def boot_info(self):
        """The size and SHA-256 of each boot partition, and of the bootloader's that this model has."""
        text = self.channel.run('installer-device boot-info')
        found = {name: dict(bytes=int(size), sha256=sha) for name, size, sha in re.findall(
            r'^(\S+) (\d+)\n([a-f0-9]{64})\s+/dev/disk/by-partlabel/\1$', text, re.M)}
        for name in TRIPLET:
            need(name in found, f'Missing full-partition identity for {name}')
        return found

    def backup(self, info):
        # New directory only: failed runs never overwrite a known recovery set.
        backup = self.work / 'backup'
        need(not backup.exists(), 'Backup already exists; choose a new --work directory and retain the old backup')
        backup.mkdir(parents=True)
        self.channel.run('sgdisk --backup=/run/gpt.bin ' + CFG['disk'])
        self.channel.download('/run/gpt.bin', backup / 'gpt.bin')
        need(digest(backup / 'gpt.bin') == self.channel.run('sha256sum /run/gpt.bin').split()[0],
             'GPT backup transfer mismatch; refusing writes')
        (backup / 'table.txt').write_text(self.raw)
        android = backup / 'android'
        android.mkdir()
        record = dict(serial=self.args.serial, disk_guid=self.table.guid,
                      table_sha256=digest(backup / 'table.txt'), gpt_sha256=digest(backup / 'gpt.bin'),
                      current=self.save(TRIPLET, info, backup / 'current'),
                      bootloader=self.save([name for name in BOOTLOADER if name in info], info, backup / 'bootloader'),
                      android_source=self.original_android(backup / 'current', android, info))
        record['android'] = {path.stem: {'bytes': path.stat().st_size, 'sha256': digest(path)} for path in android.iterdir()}
        if record['android_source'] == 'current-stock-layout':
            for name in TRIPLET:
                need(record['android'][name] == info[name], f'Incomplete original {name} backup; refusing writes')
        save_json(backup / 'backup.json', record)
        return backup

    def save(self, names, info, directory):
        """Copy the partitions NAMES into DIRECTORY, each checked against INFO of boot_info()."""
        directory.mkdir(parents=True)
        for name in names:
            path = directory / (name + '.img')
            self.channel.download('/dev/disk/by-partlabel/' + name, path)
            need(dict(bytes=path.stat().st_size, sha256=digest(path)) == info[name], f'Incomplete {name} backup; refusing writes')
        return {name: info[name] for name in names}

    def original_android(self, current, android, info):
        """Put Android's own boot images in ANDROID and say where they are from: CURRENT while boot_a is not hooked, as nothing
        writes it before the end of an installation, and Android may have been installed again since an earlier backup."""
        source, place, refusal = 'host-archive', self.args.android_backup, None
        if not place and (self.existing == 'stock' or self.inspect_boot(current / 'boot_a.img') == (True, None) and
                          self.described(current / 'vendor_boot_a.img')):
            boot = (current / 'boot_a.img').read_bytes()
            try:
                self.check_original_boot(boot)
                runpy.run_path(str(HOOK_TOOL))['parse_avb_footer'](boot)
                source, place = 'current-stock-layout', current
            except ValueError as error:
                refusal = error
        if not place and self.earlier_backup:
            source, place = 'earlier-backup', self.earlier_backup / 'android'
        if not place:
            if any(p.name == LINUX_ROOTFS_NAME for p in self.table.parts) and self.fetch_switch_archive(android, info):
                return 'erhai-switch-android-archive'
            return self.no_android_backup(refusal)
        for name in TRIPLET:
            original = place / (name + '.img')
            need(original.is_file() and original.stat().st_size == info[name]['bytes'],
                 f'Supply a full original {name}.img in --android-backup')
            with original.open('rb') as src, (android / original.name).open('xb') as dst:
                shutil.copyfileobj(src, dst)
                dst.flush()
                os.fsync(dst.fileno())
        return source

    def described(self, vendor_boot):
        """Whether VENDOR_BOOT goes with the Android of slot A, as far as its vbmeta says."""
        return self.wanted == '-' or slots.goes_with(vendor_boot, self.wanted)

    def no_android_backup(self, refusal):
        raise refusal or ValueError('Reinstallation needs the original --android-backup triplet')

    @staticmethod
    def inspect_boot(path):
        """(whole, hooked): whether the boot_a image at PATH is one, not what a power cut left of its replacement, and what
        inspect_hooked_boot finds in it."""
        try:
            return True, runpy.run_path(str(HOOK_TOOL))['inspect_hooked_boot'](Path(path).read_bytes())
        except (ValueError, struct.error, zlib.error):
            return False, None

    @staticmethod
    def check_original_boot(raw_boot):
        """A stock GPT alone does not prove a stock boot. Refuse installer, Linux and Stage 0 markers."""
        head = raw_boot[:4096]
        need(INSTALLER_MARK not in head,
             'boot_a holds the RAM installer that an earlier installation put there before it stopped; it is not '
             'the original Android boot. Run again with that installation\'s Android backup, '
             '--android-backup EARLIER_WORK/backup/android, or first flash EARLIER_WORK/backup/current/boot_a.img '
             'to boot_a')
        need(b'erhai.boot=mainline' not in head, 'Current boot is Linux; supply --android-backup')
        need(STAGE0_META_MAGIC not in raw_boot, 'Current boot already carries Stage 0; supply --android-backup')

    def fetch_switch_archive(self, android, info):
        """The original Android triplet Ubuntu's boot switcher keeps in linux_rootfs.
        Returns False when linux_rootfs holds no valid switch archive."""
        try:
            self.channel.run('installer-device android-archive')
        except RuntimeError as error:
            print(f'linux_rootfs has no Android switch archive: {error}'.strip(), flush=True)
            return False
        try:
            for name in TRIPLET:
                remote = '/run/linux/var/lib/erhai/switch/android/' + name.removesuffix('_a') + '.img'
                path = android / (name + '.img')
                self.channel.download(remote, path)
                expected = self.channel.run('sha256sum ' + quote(remote)).split()[0]
                need(path.stat().st_size == info[name]['bytes'] and digest(path) == expected,
                     f'Incomplete original {name} backup')
        finally:
            self.channel.run('umount /run/linux')
        return True

    def validate_update_bundle(self):
        manifest = self.manifest
        need(manifest.get('layout') in LAYOUTS, 'Bundle layout is missing or unsupported')
        names = update_files(manifest['layout'])
        files = manifest.get('files')
        need(isinstance(files, dict) and files.keys() == names.keys(), 'Unexpected update bundle roles')
        for role, name in names.items():
            entry = files[role]
            need(isinstance(entry, dict) and entry.get('name') == name, f'Expected {name} for {role}')
            need(type(entry.get('bytes')) is int and entry['bytes'] > 0 and 'sha256' in entry, f'Invalid {role} record')
        self.verify_files(names)
        version = json.loads(self.file('version').read_text())
        need(isinstance(version, dict), 'Invalid VERSION')
        need(type(manifest.get('store_bytes')) is int and manifest['store_bytes'] > 0, 'Invalid store size')
        hashes = ['root_code_sha256']
        if 'project_sha256' in manifest or 'project_sha256' in version:
            hashes.append('project_sha256')
        for record in (manifest, version):
            for key in ('version', 'macos'):
                need(isinstance(record.get(key), str) and record[key].strip(), f'Invalid {key}')
            need(type(record.get('disk_bytes')) is int and record['disk_bytes'] > 0, 'Invalid disk_bytes')
            for key in hashes:
                val = record.get(key)
                need(isinstance(val, str) and re.fullmatch('[0-9a-fA-F]{64}', val), f'Invalid {key}')
        for key in ('version', 'macos', 'disk_bytes', *hashes):
            need(version[key] == manifest[key], f'VERSION differs from install.json for {key}')

    def validate_bundle(self):
        need(self.manifest and self.manifest.get('format') == 2, 'Expected installer bundle format 2')
        need(self.manifest.get('layout') in LAYOUTS, 'Bundle layout is missing or unsupported')
        need(self.manifest['disk_bytes'] > 0, 'Invalid system disk size')
        for role in ('disk', 'disk_header'):
            need(logical_size(self.file(role)) == self.manifest['store_bytes'], 'System disk store size differs')
        need(self.file('esp').stat().st_size == GIB, 'Expected a 1 GiB ESP')
        for role in ('stage0', 'uefi_esp', 'uni_xnu_efi', 'unixnu_toml', *SCAN_FILES):
            need(role in self.manifest['files'], f'Bundle is missing {role}')
        if 'linux' in LAYOUT_SYSTEMS[self.manifest['layout']]:
            need('ext4_dxe' in self.manifest['files'], 'Linux layout bundle is missing ext4_dxe')

    def validate_next_boot(self):
        if self.args.next_boot is None:
            return
        systems = LAYOUT_SYSTEMS[self.args.layout]
        need(self.args.next_boot in systems,
             f'--next-boot {self.args.next_boot} is not in layout {self.args.layout} '
             f'(available: {", ".join(systems)})')

    def compose_boot_target(self, expected_bytes):
        """Build the Stage 0 boot_a image on the host via tools/boot-hook.py before modifying partitions."""
        hook = runpy.run_path(str(HOOK_TOOL))['hook_boot_image']
        target = self.work / 'boot-target.img'
        has_android = 'android' in LAYOUT_SYSTEMS[self.args.layout]
        android_boot = (self.work / 'backup/android/boot_a.img') if has_android else None
        hook(
            android_path=android_boot,
            no_android=not has_android,
            stage0_path=self.file('stage0'),
            uefi_path=self.file('uefi_esp'),
            output_path=target,
            board_path=self.board_toml,
            gop_path=self.gop_toml,
            avbtool_path=AVBTOOL,
        )
        need(target.stat().st_size == expected_bytes,
             f'Hooked boot_a image ({target.stat().st_size} B) differs from boot_a ({expected_bytes} B)')
        return target

    def unfinished_update(self, boot):
        """The backup directory of the update that stopped while BOOT, the live boot_a, was the RAM installer or part written
        (its AVB digest fails); None when BOOT is an installed one."""
        data = Path(boot).read_bytes()
        try:
            runpy.run_path(str(HOOK_TOOL))['parse_avb_footer'](data)
            if INSTALLER_MARK not in data[:4096]:
                return None
        except (ValueError, struct.error):
            pass
        for path in sorted((self.work / 'update-backup').glob('*/backup.json'), reverse=True):
            record = json.loads(path.read_text())
            if self.owns_backup(record):
                need(digest(path.with_name('boot_a.img')) == record['current']['boot_a']['sha256'],
                     f'{path.with_name("boot_a.img")} differs from its record')
                return path.parent
        restore = shlex.join([*self.fb.base, 'flash', 'boot_a', 'EARLIER_WORK/update-backup/TIME/boot_a.img'])
        raise ValueError(
            f'boot_a holds the RAM installer, or part of an image, from a run that did not finish, and '
            f'{self.work / "update-backup"} has no boot_a of this tablet. An installation goes on with resume. An update goes on '
            'when it is run again with the --work directory it was started with; if that is refused too, put back the boot_a it '
            f'saved there, in bootloader fastboot, and run update again:\n  {restore}')

    def keeps_boot(self, boot):
        """Keep a matching boot_a. Only installation can start from an unhooked image."""
        hook = runpy.run_path(str(HOOK_TOOL))
        data = Path(boot).read_bytes()
        try:
            hooked = hook['inspect_hooked_boot'](data)
        except zlib.error as exc:
            raise ValueError('Invalid compressed kernel in boot_a') from exc
        if hooked is None:
            need(self.args.action != 'update',
                 'boot_a does not carry the unified Stage 0 boot image; reinstall with a full bundle')
            return False
        layout = self.manifest['layout']
        android = 'android' in LAYOUT_SYSTEMS[layout]
        need(hooked['have_android'] == android,
             f'boot_a {"holds the" if not android else "has no"} Android kernel, and layout {layout} would '
             f'{"drop" if not android else "add"} it; give the installed layout')
        return hook['is_hooked_with'](data, stage0_path=self.file('stage0'), uefi_path=self.file('uefi_esp'),
                                      board_path=self.board_toml, gop_path=self.gop_toml)

    def resume_command(self):
        return shlex.join([
            'python3', 'tools/install', 'resume', '--serial', self.args.serial, '--bundle', str(self.bundle),
            '--work', str(self.work), '--execute' if self.state.get('keep_android_linux') else '--erase-android',
            *(('--next-boot', self.args.next_boot) if self.args.next_boot else ()),
        ])

    def install(self):
        # Keeping Android and Linux: no partition moves or changes and userdata and metadata are not erased; boot_a is
        # written only when this bundle would change it, as update does.
        keep = getattr(self.args, 'keep_android_linux', False)
        self.validate_bundle()
        self.check_memory()
        need(self.manifest.get('layout') == self.args.layout, 'Bundle was built for a different layout')
        self.validate_next_boot()
        new = plan(self.table, self.args.layout, self.manifest['disk_bytes'],
                   android_gib=getattr(self.args, 'android_gib', None),
                   linux_gib=getattr(self.args, 'linux_gib', None))
        if keep:
            new = keep_partitions(self.table, new)
        # The store holds the system disk for one partition size, the one BOOT.BIN's disk is sized for.
        need(new.part(MACOS_NAME).size == self.manifest['store_bytes'],
             f'This bundle is for a {self.manifest["store_bytes"]}-byte macos partition; the plan gives '
             f'{new.part(MACOS_NAME).size}. Build one with --disk-sectors {self.table.sectors} and the --android-gib and '
             '--linux-gib given here')
        systems = LAYOUT_SYSTEMS[self.args.layout]
        self.check_slot('android' in systems, keep)
        print('Proposed layout (Android and Linux are kept; macOS user data will be lost):' if keep else
              'Proposed layout (all Android, Linux and macOS user data will be lost):')
        show(new)
        new.parts = [replace(p, guid=str(uuid.uuid4()).upper()) if not p.guid else p for p in new.parts]
        cmd = commands(self.table, new)
        if keep:
            # In the read-only plan too: a tablet without its identity is refused, and the kept files are shown.
            with tempfile.TemporaryDirectory() as temporary:
                self.keep_installed_files(self.work / 'kept' if self.apply else Path(temporary))
        self.preview('installer-device boot-info')
        if HAS_SENSORS:
            self.preview_sensor_read()
        self.preview('sgdisk --backup=/run/gpt.bin ' + CFG['disk'])
        self.preview('download /run/gpt.bin -> ' + str(self.work / 'backup/gpt.bin'))
        self.preview('sha256sum /run/gpt.bin')
        for name in TRIPLET:
            self.preview('download /dev/disk/by-partlabel/' + name + ' -> ' +
                         str(self.work / 'backup/current' / (name + '.img')))
        if self.args.android_backup:
            self.preview('copy original host Android triplet -> ' + str(self.work / 'backup/android'))
        elif self.existing == 'stock':
            self.preview('retain current stock triplet -> ' + str(self.work / 'backup/android'))
        elif any(p.name == 'linux_rootfs' for p in self.table.parts):
            self.preview('installer-device android-archive')
            for name in TRIPLET:
                remote = '/run/linux/var/lib/erhai/switch/android/' + name.removesuffix('_a') + '.img'
                self.preview('download ' + remote + ' -> ' + str(self.work / 'backup/android' / (name + '.img')))
                self.preview('sha256sum ' + remote)
            self.preview('umount /run/linux')
        else:
            self.preview('retain current triplet, when boot_a is Android\'s own -> ' + str(self.work / 'backup/android'))
        when = 'when this bundle changes boot_a: ' if keep else ''
        hook_mode = ('--android ' + str(self.work / 'backup/android/boot_a.img')) if 'android' in systems else '--no-android'
        self.preview(f'{when}tools/boot-hook.py {hook_mode} --stage0 stage0.bin --uefi uefi-esp.img -o ' +
                     str(self.work / 'boot-target.img'))
        self.preview(f'{when}sync; reboot-bootloader; fastboot flash boot_a installer.img (with the boot version '
                     'properties of boot-target.img); fastboot boot installer.img; '
                     'sha256sum /dev/disk/by-partlabel/boot_a')
        self.preview('installer-device inspect')
        if cmd:
            self.preview('blockdev --setrw ' + CFG['disk'])
            self.preview(shlex.join(cmd))
            self.preview('sgdisk --verify ' + CFG['disk'])
        else:
            self.preview('GPT unchanged')
        self.preview('installer-device inspect')
        self.preview('sync; reboot-bootloader')
        for part in new.parts[14:]:
            self.preview(shlex.join([*self.fb.base, 'getvar', 'partition-size:' + part.name]))
        if not keep:
            for name in ('userdata', 'metadata'):
                self.preview(shlex.join([*self.fb.base, 'erase', name]))
        # The store's header last (system_disk.py): an installation stopped before it leaves no valid store.
        for name, file in [('macos_esp', self.work / 'esp.sparse'),
                           ('macos_nvram', self.work / 'nvram-init.sparse'),
                           (MACOS_NAME, self.file('disk')),
                           (MACOS_NAME, self.file('disk_header'))]:
            self.preview(shlex.join([*self.fb.base, '-S', '256M', 'flash', name, str(file)]))
        self.preview_device_files(new)
        self.preview(when + shlex.join([*self.fb.base, 'boot', str(self.work / 'boot-target.img')]) +
                     ' (verify default system boot clears the boot guard counters before flashing boot_a)')
        self.preview(when + shlex.join([*self.fb.base, '-S', '256M', 'flash', 'boot_a', str(self.work / 'boot-target.img')]) +
                     '; fastboot boot installer.img; sha256sum /dev/disk/by-partlabel/boot_a')
        self.preview_mark_boot()
        if self.args.next_boot:
            self.preview(f'installer-device set-next-boot {self.args.next_boot}')
        if 'linux' in systems and not keep:
            self.linux_next()
        if not self.apply:
            print('Read-only plan. Add --execute to run this installation, which keeps Android and Linux.' if keep else
                  'Read-only plan. Add --erase-android to execute this destructive installation.')
            return
        self.verify_files(['disk', 'disk_header', 'esp', 'stage0', 'uefi_esp', 'uni_xnu_efi', 'unixnu_toml'] +
                          (['ext4_dxe'] if 'ext4_dxe' in self.manifest['files'] else []))
        live_sizes = self.boot_info()
        self.work.mkdir(parents=True, exist_ok=True)
        encode(self.file('esp'), self.work / 'esp.sparse', first_lba=new.part('macos_esp').first)
        zero_image(self.work / 'nvram-init.sparse', new.part('macos_nvram').size)
        self.sensor_pack()
        self.identity_file()
        backup_dir = self.backup(live_sizes)
        if 'android' in systems:
            self.check_aux_boot(live_sizes, json.loads((backup_dir / 'backup.json').read_text()))
        rehook = not (keep and self.keeps_boot(backup_dir / 'current/boot_a.img'))
        if rehook:
            self.compose_boot_target(live_sizes['boot_a']['bytes'])
        self.state = dict(
            serial=self.args.serial,
            layout=self.args.layout,
            manifest_sha256=digest(self.bundle / 'install.json'),
            boot_bytes=live_sizes['boot_a']['bytes'],
            verified_boot_sha256=None,
            table=asdict(new),
            completed=[],
            keep_android_linux=keep,
            rehook_boot=rehook,
        )
        self.save_state()
        original = self.table
        if rehook:
            self.park_boot(self.work / 'boot-target.img')
        self.write_table(original, new, cmd)
        self.finish_install(new)

    def check_aux_boot(self, live_sizes, record):
        modified_aux = [
            name for name in ('init_boot_a', 'vendor_boot_a')
            if live_sizes[name]['sha256'] != record['android'][name]['sha256']
        ]
        need(not modified_aux,
             f'Live {", ".join(modified_aux)} differ from stock Android; this installer does not write those '
             'partitions. Restore stock Android first (e.g. tools/install restore-android or erhai-switch) before '
             f'installing --layout {self.args.layout}')

    def write_table(self, original, new, cmd):
        """Write the planned GPT over the one read at planning, and require the kernel to read back the plan."""
        need(parse(self.channel.run('installer-device inspect')) == original, 'GPT changed since planning')
        if cmd:
            self.channel.run('blockdev --setrw ' + CFG['disk'])
            self.channel.run(shlex.join(cmd))
            checked = self.channel.run('sgdisk --verify ' + CFG['disk'])
            need('No problems found' in checked, 'GPT verification failed; keep backup and stop')
        actual = parse(self.channel.run('installer-device inspect'))
        need(actual == new, 'Written GPT differs from plan')

    def reconnect(self, timeout=120):
        if self.channel:
            self.channel.close()
            self.channel = None
        self.connect(timeout=timeout)

    def wait_after_trial_boot(self, timeout=TRIAL_RECONNECT_SECONDS):
        if self.channel:
            self.channel.close()
            self.channel = None
        self.wait_ram_session(timeout=timeout)

    def park_boot(self, trial=None, mismatch_message='boot_a does not hold the RAM installer; the GPT is unchanged, stop'):
        """Put the sealed RAM installer in boot_a before the table changes, then start it again.
        An old system left in boot_a would start after any reset on partitions the new table re-points;
        an erased boot_a is no way out either, as this bootloader then refuses `fastboot boot` (Load
        Error). A reset now starts the read-only RAM installer, whose session ends in fastboot.
        ABL takes the boot version of the TRIAL image started with `fastboot boot` from boot_a, so the parked
        installer carries TRIAL's."""
        self.to_bootloader()
        image = self.args.installer_image or self.file('installer')
        with image.open('rb') as stream:
            stream.seek(-64, os.SEEK_END)
            sealed = stream.read(4) == b'AVBf'
        need(sealed and image.stat().st_size == int(self.fb.variable('partition-size:boot_a'), 16),
             'The RAM installer image must be AVB sealed to fill boot_a')
        if trial is not None:
            image = runpy.run_path(str(HOOK_TOOL))['seal_boot_version'](image, trial, AVBTOOL,
                                                                         self.work / 'installer-parked.img')
        self.fb.flash('boot_a', image)
        self.reconnect()
        text = self.channel.run('sha256sum /dev/disk/by-partlabel/boot_a')
        need(text.split()[:1] == [digest(image)], mismatch_message)

    def save_state(self):
        path = self.work / 'install-state.json'
        temporary = path.with_suffix('.tmp')
        with temporary.open('w') as stream:
            json.dump(self.state, stream, indent=2)
            stream.flush()
            os.fsync(stream.fileno())
        temporary.replace(path)
        fd = os.open(self.work, os.O_RDONLY)
        try:
            os.fsync(fd)
        finally:
            os.close(fd)

    def resume(self):
        self.validate_bundle()
        self.state = json.loads((self.work / 'install-state.json').read_text())
        need(self.state['serial'] == self.args.serial and
             self.state['manifest_sha256'] == digest(self.bundle / 'install.json'),
             'Resume requires the original tablet and bundle')
        self.args.layout = self.state['layout']
        keep = self.state.get('keep_android_linux', False)
        need(keep or not self.args.execute, 'This installation erases userdata and metadata; resume it with --erase-android')
        self.validate_next_boot()
        saved = self.state['table']
        new = Table(saved['sectors'], saved['last'], saved['guid'],
                    [Partition(**p) for p in saved['parts']])
        need(self.table == new, 'Live GPT differs from saved plan; restore GPT before continuing')
        need('No problems found' in self.channel.run('sgdisk --verify ' + CFG['disk']),
             'Live GPT is invalid')
        show(new)
        if self.args.next_boot:
            self.preview(f'installer-device set-next-boot {self.args.next_boot}')
        if not self.apply:
            print('Read-only resume plan. Add ' + ('--execute' if keep else '--erase-android') + ' to finish installation.')
            return
        self.verify_files(['disk', 'disk_header', 'esp', 'stage0', 'uefi_esp', 'uni_xnu_efi', 'unixnu_toml'] +
                          (['ext4_dxe'] if 'ext4_dxe' in self.manifest['files'] else []))
        encode(self.file('esp'), self.work / 'esp.sparse', first_lba=new.part('macos_esp').first)
        zero_image(self.work / 'nvram-init.sparse', new.part('macos_nvram').size)
        if self.state.get('rehook_boot', True):
            self.compose_boot_target(self.state['boot_bytes'])
        if 'device-files:macos_esp' not in self.state['completed'] and not (self.work / 'sensors/erhai-sensors.pack').is_file():
            self.sensor_pack()
        self.finish_install(new)

    def preview_sensor_read(self):
        self.preview('installer-device sensors')
        self.preview('download /run/sensors/persist.tar -> ' + str(self.work / 'sensors/persist.tar'))
        self.preview('sha256sum /run/sensors/persist.tar')
        self.preview('make-erhai-sensor-pack.py -> ' + str(self.work / 'sensors/erhai-sensors.pack'))

    def sensor_pack(self):
        """This tablet's sensor pack, built on the host from its persist registry and SoC identity; the RAM
        environment mounts persist read-only and ends the read within its own deadline. None for a board without the
        sensor driver; None, with a warning, when the pack cannot be built: macOS still installs and runs, without
        automatic brightness and rotation."""
        if not HAS_SENSORS:
            return None
        stage = self.work / 'sensors'
        try:
            text = self.channel.run('installer-device sensors', timeout=120)
            shutil.rmtree(stage, ignore_errors=True)
            stage.mkdir(parents=True)
            self.channel.download('/run/sensors/persist.tar', stage / 'persist.tar')
            need(digest(stage / 'persist.tar') == self.channel.run('sha256sum /run/sensors/persist.tar').split()[0],
                 'Sensor registry transfer mismatch')
            return sensors.build(text, stage)
        except (RuntimeError, ValueError, tarfile.TarError) as error:
            shutil.rmtree(stage, ignore_errors=True)
            print('WARNING No sensor pack was built: ' + ' '.join(str(error).split()), flush=True)
            print('WARNING macOS works without it, but automatic brightness and automatic rotation stay off. '
                  'To add it later, run update with this bundle; it builds the pack when the ESP has none:', flush=True)
            print('WARNING   ' + shlex.join(['python3', 'tools/install', 'update', '--serial', self.args.serial,
                                           '--bundle', str(self.bundle), '--work', '/path/to/new-private-work',
                                           '--execute']), flush=True)
            return None

    def identity_file(self):
        """The identity this installation writes to the ESP (tools/installer/identity.py), kept in --work/identity."""
        path = self.work / 'identity/IDENTITY.BIN'
        if path.is_file():
            identity.unpack(path.read_bytes())
        else:
            data = identity.generate()
            path.parent.mkdir(parents=True, exist_ok=True)
            with path.open('xb') as stream:
                stream.write(data)
                stream.flush()
                os.fsync(stream.fileno())
        return path

    def esp_has(self, rel):
        """The ESP mounted at /run/esp has the file REL."""
        return self.channel.run(f'if [ -f /run/esp/{rel} ]; then echo present; fi') == 'present'

    def fetch_esp(self, rel, local):
        """Copy REL from the ESP mounted at /run/esp to LOCAL, checked against its SHA-256 on the tablet."""
        sha = self.channel.run(f'sha256sum /run/esp/{rel}').split()[0]
        self.channel.download('/run/esp/' + rel, local)
        need(digest(local) == sha, f'{rel} backup transfer mismatch')
        return Path(local)

    def fetch_menu(self, local):
        """The menu configuration on the ESP mounted at /run/esp. The one of a trial boot that did not finish resets macOS
        after TRIAL_RESET_SECONDS and is not the user's: the default takes its place."""
        self.fetch_esp(MENU, local)
        if TRIAL_BOOT_ARGS.encode() in local.read_bytes():
            local.write_text(menu_config.generate_unixnu_toml(LAYOUT_SYSTEMS[self.manifest['layout']],
                                                              board_config=self.board_toml), encoding='utf-8')
        return local

    def keep_installed_files(self, kept):
        """Before an installation that keeps Android and Linux rewrites the ESP, keep what update keeps there, the
        tablet's identity and the user's menu configuration, copied into KEPT. Every installation writes an identity, so
        an ESP without a readable one is an installation stopped before it wrote the identity back: refused."""
        kept.mkdir(parents=True, exist_ok=True)
        self.channel.run(f'mkdir -p /run/esp; mount -t vfat -o ro {CFG["disk"]}{self.table.part("macos_esp").number} /run/esp')
        try:
            existing = (self.fetch_esp(identity.FILE, kept / 'IDENTITY.BIN.prev').read_bytes()
                        if self.esp_has(identity.FILE) else None)
            menu = self.fetch_menu(kept / 'unixnu.toml') if self.esp_has(MENU) else None
        finally:
            self.channel.run('if grep -q " /run/esp " /proc/mounts; then umount /run/esp; fi')
        refusal = ('The ESP {}; an installation that keeps Android and Linux keeps the tablet\'s identity, so nothing was '
                   'written. If an earlier installation stopped after rewriting the ESP, finish it with tools/install '
                   'resume, its --bundle and --work, and --execute')
        need(existing is not None, refusal.format('has no ' + identity.FILE))
        try:
            identity.unpack(existing)
            data = existing
        except ValueError as error:
            raise ValueError(refusal.format(f'holds an unreadable {identity.FILE} ({error})')) from error
        whose = "the user's" if menu else "no menu of the user's (the bundle's stays):"
        self.preview(f'keep the identity on the ESP and {whose} {MENU}; write them back after flashing macos_esp')
        if self.apply:
            path = self.work / 'identity/IDENTITY.BIN'
            need(not path.is_file() or path.read_bytes() == data,
                 f'{path} holds another identity than this tablet\'s ESP; choose a new --work directory')
            if not path.is_file():
                path.parent.mkdir(parents=True, exist_ok=True)
                with path.open('xb') as stream:
                    stream.write(data)
                    stream.flush()
                    os.fsync(stream.fileno())

    def kept_menu(self):
        """The user's unixnu.toml that an installation keeping Android and Linux carries over, or None."""
        menu = self.work / 'kept/unixnu.toml'
        return menu if self.state.get('keep_android_linux') and menu.is_file() else None

    def device_files(self):
        """This tablet's own ESP files, as (host file, ESP path): its identity, its sensor pack when one was built, and
        the user's menu configuration when the installation keeps it."""
        pack = self.work / 'sensors/erhai-sensors.pack'
        menu = self.kept_menu()
        return ([(self.identity_file(), identity.FILE)] + ([(pack, sensors.PACK)] if pack.is_file() else []) +
                ([(menu, MENU)] if menu else []))

    def preview_device_files(self, table):
        esp = CFG['disk'] + str(table.part('macos_esp').number)
        files = [(self.work / 'identity/IDENTITY.BIN', identity.FILE)]
        if HAS_SENSORS:
            files.append((str(self.work / 'sensors/erhai-sensors.pack') + ' (when built)', sensors.PACK))
        self.preview('fastboot boot installer.img')
        for local, target in files:
            staged = '/run/' + PurePosixPath(target).name
            self.preview(f'upload {local} -> {staged}; sha256sum {staged}')
        self.preview(f'blockdev --setrw {CFG["disk"]}; mount -t vfat -w {esp} /run/esp')
        for _, target in files:
            path = '/run/esp/' + target
            self.preview(f'cp /run/{PurePosixPath(target).name} {path}.NEW && sync && mv {path}.NEW {path} && sync; '
                         f'sha256sum {path}')
        self.preview('umount /run/esp; sync; reboot-bootloader')

    def write_device_files(self, table, next_boot=None):
        """Add this tablet's files to the freshly written ESP from the RAM installer, and mark boot_a and request NEXT_BOOT
        when no boot_a write follows to do it."""
        self.reconnect()
        self.install_files(self.device_files(), CFG['disk'] + str(table.part('macos_esp').number))
        if not self.state.get('rehook_boot', True):
            self.mark_boot()
        if next_boot:
            self.channel.run('installer-device set-next-boot ' + next_boot)
        self.to_bootloader()

    @contextmanager
    def mounted_esp(self, esp, write=False):
        """The ESP on the block device ESP mounted at /run/esp on the tablet."""
        if write:
            self.channel.run('blockdev --setrw ' + CFG['disk'])
        # BusyBox's mount falls back to read-only without a word, also with -o rw; not with -w.
        self.channel.run(f'mkdir -p /run/esp; mount -t vfat {"-w" if write else "-o ro"} {esp} /run/esp')
        try:
            yield
        finally:
            self.channel.run('if grep -q " /run/esp " /proc/mounts; then umount /run/esp; fi')

    def stage_files(self, files, esp):
        """Put (host file, ESP path) pairs on the ESP beside their names, as .NEW, and read them back: each is staged in RAM and
        checked before the ESP becomes writable. No other file of an update stays staged."""
        for local, target in files:
            staged = '/run/' + PurePosixPath(target).name
            self.channel.upload(local, staged)
            need(self.channel.run('sha256sum ' + staged).split()[0] == digest(local), f'{target} transfer mismatch')
        with self.mounted_esp(esp, write=True):
            self.channel.run('rm -f ' + ' '.join(f'/run/esp/{rel}.NEW' for _, rel, _ in ESP_FILES))
            for local, target in files:
                path = '/run/esp/' + target
                self.channel.run(f'mkdir -p {quote(str(PurePosixPath(path).parent))} && '
                                 f'cp /run/{PurePosixPath(target).name} {path}.NEW && sync')
                need(self.channel.run(f'sha256sum {path}.NEW').split()[0] == digest(local), f'{target} readback mismatch')

    def name_files(self, files, esp, replaced=False):
        """Give the staged files their names: (ESP path, the name the file there keeps, or None) pairs. With the system REPLACED,
        the previous BOOT.BIN, which was for the system before, goes first."""
        with self.mounted_esp(esp, write=True):
            if replaced:
                self.channel.run('rm -f /run/esp/EFI/DARWIN/BOOT.PREV.BIN')
            for target, previous in files:
                path = '/run/esp/' + target
                if previous:
                    self.channel.run(f'mv {path} /run/esp/{previous} && sync')
                self.channel.run(f'mv {path}.NEW {path} && sync')

    def install_files(self, files, esp):
        """Write (host file, ESP path) pairs from the RAM installer."""
        self.stage_files(files, esp)
        self.name_files([(target, None) for _, target in files], esp)

    def staged_files(self, system, esp):
        """What an update left staged on the ESP when it was cut off after its system was committed: the disk holds the system
        of the staged disk.json, the last to take its name, and not that of the one in place. The paths of the files still
        staged, and the VERSION among them or already in place; ([], None) otherwise."""
        def read(rel):
            return version_fields(self.channel.run('cat /run/esp/' + rel)) if self.esp_has(rel) else {}

        with self.mounted_esp(esp):
            disk = f'{SCAN}/{SCAN_FILES["scan_disk"]}'
            staged, named = (system_disk.system_volumes(read(rel)) for rel in (disk + '.NEW', disk))
            if not staged or staged != system.system(system.installed) or staged == named:
                return [], None
            files = [rel for _, rel, _ in ESP_FILES if self.esp_has(rel + '.NEW')]
            version = 'EFI/DARWIN/VERSION'
            return files, read(version + '.NEW' if version in files else version)

    def name_staged(self, system, esp):
        """Give the files staged_files() finds their names: the VERSION that goes with the system on the disk, None without any."""
        staged, version = self.staged_files(system, esp)
        if staged:
            print(f'System: an update put {system.system(system.installed)[0]} on the disk and stopped; the ESP files that go with it '
                  'are staged on the ESP', flush=True)
            self.preview('give them their names: ' + ', '.join(staged))
            if self.apply:
                self.name_files([(rel, None) for rel in staged], esp, replaced=True)
        return version

    def trial_boot(self, image, layout, esp, timed_out):
        """Start IMAGE with `fastboot boot` once, into a macOS that resets itself; that reset, or the Gunyah watchdog's on a hang,
        starts the RAM installer in boot_a. Returns whether macOS reached the desktop: ErhaiBootMailbox then clears the
        linux=1 trial sentinel and the counters in macos_nvram."""
        menu = self.work / 'unixnu-trial.toml'
        menu.write_text(menu_config.generate_unixnu_toml(LAYOUT_SYSTEMS[layout], board_config=self.board_toml,
                                                         macos=menu_config.MacosEntry(args=TRIAL_BOOT_ARGS)), encoding='utf-8')
        self.install_files([(menu, MENU)], esp)
        self.channel.run('installer-device clear-boot-state')
        self.to_bootloader()
        self.fb.run('boot', image)
        try:
            self.wait_after_trial_boot()
        except TimeoutError as exc:
            raise TimeoutError(f'Trial boot did not return to the RAM installer within {TRIAL_RECONNECT_SECONDS} s ({exc}); '
                               + timed_out) from None
        guard = re.search(r'^GUARD_B64=(\S*)$', self.channel.run('installer-device check-default-boot'), re.M)
        try:
            guard = base64.b64decode(guard[1]) if guard else b''
        except binascii.Error:
            return False
        return len(guard) == 2 * GUARD_RECORD_BYTES and decode_guard(guard) == (0, 0, 0, 0)

    def verify_boot_target(self, table, boot_target):
        """Try the hooked boot_a image before it is flashed."""
        esp = CFG['disk'] + str(table.part('macos_esp').number)
        boot_sha = digest(boot_target)
        self.reconnect()
        healthy = self.trial_boot(
            boot_target, self.args.layout, esp,
            'boot_a was NOT written and still holds the RAM installer. The tablet is stopped either in the UniXNU menu, inside '
            'macOS (if the timed reset did not fire), or in the RAM installer if its USB serial did not enumerate. Force a '
            'reboot to bootloader fastboot (or let the RAM installer session time out into fastboot) and run:\n  ' +
            self.resume_command())
        try:
            self.install_files([(self.kept_menu() or self.file('unixnu_toml'), MENU)], esp)
            if not healthy:
                self.channel.run('installer-device clear-guard')
        finally:
            self.to_bootloader()
        need(healthy,
             'Temporary boot of hooked boot_a did not clear the boot guard counters; boot_a was not written')
        need(digest(boot_target) == boot_sha, 'boot-target.img changed during temporary boot')
        return boot_sha

    def flash_verified_boot(self, boot_target):
        """Write the temporary-boot-verified boot_a image once, then read back and compare full SHA-256."""
        want_sha = digest(boot_target)
        need(want_sha == self.state.get('verified_boot_sha256'),
             'boot-target.img changed since temporary boot verification; re-run verify-boot')
        self.fb.flash('boot_a', boot_target)
        self.reconnect()
        got = self.channel.run('sha256sum /dev/disk/by-partlabel/boot_a').split()[:1]
        if got != [want_sha]:
            resume_cmd = self.resume_command()
            restore_cmd = shlex.join([
                'python3', 'tools/install', 'restore-android', '--serial', self.args.serial,
                '--bundle', str(self.bundle), '--backup', str(self.work / 'backup'), '--erase-android',
            ])
            print('WARNING boot_a readback differed from the verified image; restoring the RAM installer into '
                  'boot_a so fastboot boot stays usable.', flush=True)
            self.park_boot(
                boot_target,
                mismatch_message='Failed to re-park the RAM installer in boot_a after readback mismatch; '
                                 f'backups are in {self.work / "backup"}'
            )
            self.to_bootloader()
            print('NEXT The tablet is in bootloader fastboot with the verified RAM installer parked in boot_a.')
            print('NEXT Retry flashing boot_a with:\n  ' + resume_cmd)
            print('NEXT Or restore stock Android with:\n  ' + restore_cmd)
            raise ValueError(
                'boot_a readback differed from the written image; the RAM installer was re-parked and verified in '
                f'boot_a and backups are in {self.work / "backup"}. Next, run:\n  {resume_cmd}'
            )
        self.mark_boot()
        if self.args.next_boot:
            self.channel.run('installer-device set-next-boot ' + self.args.next_boot)
        self.to_bootloader()

    def finish_install(self, new):
        keep = self.state.get('keep_android_linux', False)
        rehook = self.state.get('rehook_boot', True)
        self.to_bootloader()
        for part in new.parts[14:]:
            size = int(self.fb.variable('partition-size:' + part.name), 16)
            need(size == part.size, f'Fastboot has stale geometry for {part.name}')
        boot_target = self.work / 'boot-target.img'
        if 'verify-boot:boot_a' in self.state['completed'] and 'flash-boot:boot_a' not in self.state['completed']:
            if self.state.get('verified_boot_sha256') != digest(boot_target):
                self.state['completed'] = [k for k in self.state['completed'] if k != 'verify-boot:boot_a']
                self.state['verified_boot_sha256'] = None
                self.save_state()
        actions = [] if keep else [('erase', name, None) for name in ('userdata', 'metadata')]
        actions += [('flash', name, file) for name, file in [
            ('macos_esp', self.work / 'esp.sparse'), ('macos_nvram', self.work / 'nvram-init.sparse'),
            (MACOS_NAME, self.file('disk'))]]
        # The store's header last, after the rest of the store is written (system_disk.py).
        actions.append(('flash-header', MACOS_NAME, self.file('disk_header')))
        # The identity always, the sensor pack when it was built: one RAM session for both.
        actions.append(('device-files', 'macos_esp', None))
        if rehook:
            actions.append(('verify-boot', 'boot_a', boot_target))
            actions.append(('flash-boot', 'boot_a', boot_target))
        for operation, name, file in actions:
            key = operation + ':' + name
            if key in self.state['completed']:
                continue
            if operation == 'erase':
                self.fb.run('erase', name)
            elif operation == 'device-files':
                self.write_device_files(new, next_boot=None if rehook else self.args.next_boot)
            elif operation == 'verify-boot':
                self.state['verified_boot_sha256'] = self.verify_boot_target(new, file)
            elif operation == 'flash-boot':
                self.flash_verified_boot(file)
            else:
                self.fb.flash(name, file)
            self.state['completed'].append(key)
            self.save_state()
        print('Installation written and boot_a verified by temporary boot + full readback. Keep the host backup.' if rehook
              else 'Installation written; this bundle does not change boot_a, which was not written. '
                   'Keep the host backup.')
        if 'linux' in LAYOUT_SYSTEMS[self.args.layout] and not keep:
            self.linux_next()
        self.fb.run('reboot')

    def linux_next(self):
        print('Linux partitions are created; populate linux_rootfs and linux_data without rewriting boot_a:')
        print('NEXT Stage tools/boot-switch/linux/install (DESTDIR=<mounted-rootfs>) into your Ubuntu rootfs so '
              '/boot/erhai is populated, then erase and flash linux_rootfs and linux_data in fastboot:')
        for name in ('linux_rootfs', 'linux_data'):
            print('  ' + shlex.join([*self.fb.base, 'erase', name]))
            print('  ' + shlex.join([*self.fb.base, '-S', '256M', 'flash', name, f'/path/to/{name}.img']))

    def installed_version(self):
        need(all(any(p.name == name and p.kind == TYPES[name] for p in self.table.parts)
                 for name in ('macos_esp', MACOS_NAME)), 'Missing typed macOS partitions')
        text = self.channel.run('installer-device version')
        print('Installed VERSION: ' + text)
        print('Candidate VERSION: ' + self.manifest['version'])
        installed = version_fields(text)
        if self.manifest.get('project_sha256'):
            print('Project image: ' + (installed.get('project_sha256') or 'none') +
                  ' -> ' + self.manifest['project_sha256'])
        return installed

    def macos_device(self):
        return CFG['disk'] + str(self.table.part(MACOS_NAME).number)

    def macos_blocks(self, blocks, into):
        """Run INTO on the tablet over BLOCKS of the macos partition, read in block order (a pipeline's stage): its output."""
        runs = []
        for block in blocks:
            if runs and runs[-1][0] + runs[-1][1] == block:
                runs[-1][1] += 1
            else:
                runs.append([block, 1])
        listing = ''.join(f'{start} {count}\n' for start, count in runs).encode()
        self.channel.run(f"printf 'READY\\n'; head -c {len(listing)} > /run/blocks", data=listing, quiet=True)
        device = self.macos_device()
        return self.channel.run(f'while read start count; do dd if={device} bs=4096 skip=$start count=$count 2>/dev/null; '
                                f'done < /run/blocks | {into}', timeout=600, quiet=True)

    def read_macos(self, blocks):
        """Blocks of the macos partition, read on the tablet in pieces as a download is: {block: data}."""
        blocks = sorted(set(blocks))
        page = system_disk.PAGE
        data = b''
        for i in range(0, len(blocks), CHUNK // page):
            piece = blocks[i:i + CHUNK // page]
            data += intact(lambda: self.macos_blocks(piece, 'gzip | base64'), page * len(piece),
                           f'Reading the macos partition at block {piece[0]}')
        self.blocks_read = getattr(self, 'blocks_read', 0) + len(blocks)
        return {block: data[i * page:(i + 1) * page] for i, block in enumerate(blocks)}

    def macos_digest(self, blocks):
        """The SHA-256 of BLOCKS of the macos partition."""
        return self.macos_blocks(blocks, 'sha256sum').split()[0]

    def installed_system(self):
        """The installed system disk, read from the macos partition, against this bundle's (system_disk.SystemUpdate)."""
        pages = self.manifest['disk_bytes'] // system_disk.PAGE
        disk = system_disk.StoreImage(self.file('disk'), pages) if 'disk' in self.manifest['files'] else None
        return system_disk.SystemUpdate(self.read_macos, pages, json.loads(self.file('scan_disk').read_text()), disk)

    def update(self):
        """Upgrade ESP components in place, replace the System and Preboot volumes when the bundle's system is another (the
        Data volume stays), and re-hook Stage 0 / UEFI in boot_a after trial boot if needed."""
        self.check_memory()
        need(self.channel.run(f'if [ -f {isc_volumes.TOOL} ]; then echo present; fi') == 'present',
             f'The installer environment has no {isc_volumes.TOOL}: an installer.img goes with the tools/install of its own version; '
             'nothing was written')
        installed = self.installed_version()
        systems = LAYOUT_SYSTEMS[self.manifest['layout']]
        need((self.existing == 'linux-macos') == ('linux' in systems), 'Linux presence differs from bundle layout')
        self.check_slot('android' in systems, keep=True)
        need(self.table.part(MACOS_NAME).size == self.manifest['store_bytes'], 'macos partition size differs from bundle')
        system = self.installed_system()
        esp_device = CFG['disk'] + str(self.table.part('macos_esp').number)
        code = (self.name_staged(system, esp_device) or installed).get('root_code_sha256')
        replace = self.args.reinstall_system or system.differs() or code != self.manifest['root_code_sha256']
        new_system = None
        if replace:
            need(system.disk is not None,
                 'The installed system is not this bundle\'s and an update bundle carries none: run update with the '
                 'installation bundle, which replaces the system and keeps the Data volume')
            self.verify_files(['disk'])
            plan, new_system = system.replace()
            gib = (plan['metadata_blocks'] + plan['data_blocks']) * system_disk.PAGE / GIB
            print(f'System: {plan["installed"][0]} -> {plan["new"][0]}: the System and Preboot volumes are replaced in '
                  f'checkpoint {plan["xid"][1]}; the Data volume and the others beside them are not written', flush=True)
            self.preview(f'read {self.blocks_read} blocks of the macos partition (done); the installed Preboot volume was last '
                         f'written by {", ".join(plan["preboot_writers"])}')
            self.preview(f'write {plan["metadata_blocks"]} metadata and {plan["data_blocks"]} data blocks ({gib:.1f} GiB) '
                         f'into blocks free now, free the {plan["freed_blocks"]} blocks of the replaced volumes')
            flash = [shlex.join([*self.fb.base, '-S', '256M', 'flash', MACOS_NAME, str(self.system_image(step))])
                     for step in system_disk.StoreUpdate.STEPS]
            for command in flash[:2]:
                self.preview(command)
            self.preview('fastboot boot installer.img; the metadata pages and bitmap blocks written are read back and compared '
                         '(SHA-256); a difference stops here, before the commit, with the installed system as it was')
            for command in flash[2:]:
                self.preview(command)
            self.preview('remove EFI/DARWIN/BOOT.PREV.BIN (the previous BOOT.BIN is for the replaced system)')
        else:
            print(f'System: {system.system(system.installed)[0]}, this bundle\'s; the System and Preboot volumes are not written', flush=True)
        managed = [(role, rel, None if replace and role == 'payload' else previous)
                   for role, rel, previous in ESP_FILES if role in self.manifest['files']]

        backup = self.work / 'update-backup' / time.strftime('%Y%m%dT%H%M%SZ', time.gmtime())
        self.preview('download /dev/disk/by-partlabel/boot_a (verify Stage 0 and board UEFI match bundle; '
                     're-hook and trial-boot if changed)')
        self.preview(f'mkdir -p /run/esp; mount -t vfat -o ro {esp_device} /run/esp')
        for _, rel, _ in managed:
            self.preview(f'if [ -f /run/esp/{rel} ]; then sha256sum /run/esp/{rel}; fi')
        self.preview(f'test -f /run/esp/{sensors.PACK}')
        self.preview('umount /run/esp')
        if HAS_SENSORS:
            self.preview('when the ESP has no sensor pack:')
            self.preview_sensor_read()
        for role, rel, prev_rel in managed:
            name = PurePosixPath(rel).name
            self.preview(f'when /run/esp/{rel} changes: upload {self.file(role)} -> /run/{name}; sha256sum /run/{name}; '
                         f'cp /run/{name} /run/esp/{rel}.NEW && sync; sha256sum /run/esp/{rel}.NEW')
        if replace:
            self.preview('the system images (above), once every file is staged')
        for _, rel, prev_rel in managed:
            keep = f'mv /run/esp/{rel} /run/esp/{prev_rel} && sync; ' if prev_rel else ''
            self.preview(f'when /run/esp/{rel} changes: {keep}mv /run/esp/{rel}.NEW /run/esp/{rel} && sync')
        self.preview('add to the iBoot system container on the macos partition the volumes it lacks, if any')
        self.preview('when this bundle changes boot_a: re-hook boot_a, park installer.img (with the boot '
                     'version properties of the re-hooked image) in boot_a, '
                     f'trial-boot with "{TRIAL_BOOT_ARGS}", verify the boot guard counters clear, '
                     'then flash boot_a and readback; otherwise reboot via fastboot (boot_a untouched)')
        self.preview_mark_boot()
        self.verify_files([role for role, _, _ in managed] + ['stage0', 'uefi_esp'])

        with tempfile.TemporaryDirectory() as temporary:
            boot_copy = Path(temporary) / 'boot_a.img'
            self.channel.download('/dev/disk/by-partlabel/boot_a', boot_copy)
            need(digest(boot_copy) == self.channel.run('sha256sum /dev/disk/by-partlabel/boot_a').split()[0],
                 'boot_a transfer mismatch while checking Stage 0')
            earlier = self.unfinished_update(boot_copy)
            if earlier:
                print(f'boot_a: an update stopped before it wrote it; going on from {earlier}', flush=True)
            boot_ok = self.keeps_boot(earlier / 'boot_a.img' if earlier else boot_copy) and not earlier
            if not self.apply:
                print('boot_a: unchanged' if boot_ok else 'boot_a: re-hook required')
                print('Read-only update plan. Add --execute to apply updates; the Android partitions and the Data volume are '
                      'untouched.')
                return
            boot_target = None
            if not boot_ok:
                if earlier:
                    backup = earlier
                else:
                    backup.mkdir(parents=True, exist_ok=True)
                    shutil.copyfile(boot_copy, backup / 'boot_a.img')
                    save_json(backup / 'backup.json', dict(
                        serial=self.args.serial, disk_guid=self.table.guid,
                        current={'boot_a': {'bytes': boot_copy.stat().st_size, 'sha256': digest(boot_copy)}}))
                boot_backup = backup / 'boot_a.img'
                have_android = 'android' in systems
                self.work.mkdir(parents=True, exist_ok=True)
                boot_target = self.work / 'boot-target.img'
                runpy.run_path(str(HOOK_TOOL))['hook_boot_image'](
                    android_path=boot_backup if have_android else None,
                    no_android=not have_android,
                    stage0_path=self.file('stage0'),
                    uefi_path=self.file('uefi_esp'),
                    output_path=boot_target,
                    board_path=self.board_toml,
                    gop_path=self.gop_toml,
                    avbtool_path=AVBTOOL,
                )
                need(boot_target.stat().st_size == boot_copy.stat().st_size,
                     f'Re-hooked boot_a ({boot_target.stat().st_size} B) differs from live boot_a ({boot_copy.stat().st_size} B)')

        backup.mkdir(parents=True, exist_ok=True)
        live = {}
        with self.mounted_esp(esp_device):
            for role, rel, _ in managed:
                if self.esp_has(rel):
                    live[role] = self.channel.run(f'sha256sum /run/esp/{rel}').split()[0]
            changed = [(role, rel, prev_rel) for role, rel, prev_rel in managed
                       if live.get(role) != self.manifest['files'][role]['sha256']]
            has_pack = self.esp_has(sensors.PACK)
            # What an unfinished update saved is from before it: the ESP files here now, and its trial menu, are not.
            saved = {rel: backup / PurePosixPath(rel).name for _, rel, _ in managed}
            before = {rel for rel, dst in saved.items() if dst.is_file()}
            for role, rel, _ in changed:
                if role in live and rel not in before:
                    self.channel.download('/run/esp/' + rel, saved[rel])
                    need(digest(saved[rel]) == live[role], f'{rel} backup transfer mismatch')
            backed_up = [(dst, rel) for rel, dst in saved.items() if dst.is_file()]
            if boot_target is not None and not earlier and self.esp_has(MENU):
                self.fetch_menu(backup / 'unixnu.toml')

        # Everything the ESP needs is on it before the system is committed: after that, a cut leaves only names to give.
        pack = None if has_pack else self.sensor_pack()
        if pack:
            self.install_files([(pack, sensors.PACK)], esp_device)
        if changed:
            self.stage_files([(self.file(role), rel) for role, rel, _ in changed], esp_device)
        if new_system:
            self.write_system(new_system)
        if changed:
            self.name_files([(rel, prev_rel if role in live and rel not in before else None) for role, rel, prev_rel in changed],
                            esp_device, replace)

        # The tool reads the store anew, as the system written above marked its pages there. Before boot_a: a failure here must not
        # come between writing boot_a and marking it.
        print(self.channel.run(f'python3 {isc_volumes.TOOL}'), flush=True)

        if boot_target is not None:
            # The saved VERSION names the system the saved BOOT.BIN is for.
            old = backup / 'VERSION'
            replaced = replace or (old.is_file() and version_fields(old.read_text()).get('root_code_sha256') !=
                                   self.manifest['root_code_sha256'])
            self.update_boot(boot_target, backup, backed_up, replaced, esp_device)

        self.mark_boot()
        self.to_bootloader()
        boot_note = ('boot_a (Stage 0/UEFI) and ESP' if boot_target is not None
                     else ('ESP boot components' if changed else 'ESP'))
        print(boot_note + (' updated' if (changed or boot_target is not None) else ' unchanged') +
              ('; sensor pack added' if pack else '') +
              ('; the System and Preboot volumes replaced' if replace else '') +
              ('. The Data volume was not written.' if boot_target is not None
               else '. boot_a and the Data volume were not written.'))
        self.fb.run('reboot')

    def update_boot(self, boot_target, backup, backed_up, replaced, esp_device):
        """Put the re-hooked BOOT_TARGET in boot_a once a trial boot has shown it reaches the desktop; otherwise put back
        the boot_a and ESP files BACKUP holds, but no ESP files when the system they go with was REPLACED."""
        want_boot_sha = digest(boot_target)
        self.park_boot(boot_target,
                       mismatch_message='boot_a does not hold the RAM installer before update trial boot; stop')
        healthy = self.trial_boot(
            boot_target, self.manifest['layout'], esp_device,
            f'boot_a holds the sealed RAM installer and the previous boot_a backup is at {backup / "boot_a.img"}. Force a reboot '
            'to bootloader fastboot and run update again with the same --work: it goes on from that backup.')
        if (backup / 'unixnu.toml').is_file():
            self.install_files([(backup / 'unixnu.toml', 'EFI/UniXNU/unixnu.toml')], esp_device)
        else:
            self.channel.run('blockdev --setrw ' + CFG['disk'])
            self.channel.run(f'mkdir -p /run/esp && mount -t vfat -w {esp_device} /run/esp && '
                             'rm -f /run/esp/EFI/UniXNU/unixnu.toml && sync; '
                             'if grep -q " /run/esp " /proc/mounts; then umount /run/esp; fi')
        if not healthy:
            # The previous BOOT.BIN is for the system replaced: with a new system, the ESP keeps this bundle's files.
            if backed_up and not replaced:
                self.install_files(backed_up, esp_device)
            self.channel.run('installer-device clear-guard')
            self.to_bootloader()
            self.fb.flash('boot_a', backup / 'boot_a.img')
            self.reconnect()
            need(self.channel.run('sha256sum /dev/disk/by-partlabel/boot_a').split()[:1] == [digest(backup / 'boot_a.img')],
                 'Failed to restore original boot_a after unhealthy trial boot')
            self.to_bootloader()
            need(False,
                 'Temporary boot of updated boot_a did not clear the boot guard counters; original boot_a ' +
                 (REPLACED_ROLLBACK if replaced else 'and ESP updates were rolled back'))
        self.to_bootloader()
        self.fb.flash('boot_a', boot_target)
        self.reconnect()
        got = self.channel.run('sha256sum /dev/disk/by-partlabel/boot_a').split()[:1]
        if got != [want_boot_sha]:
            print('WARNING updated boot_a readback differed; restoring original boot_a.', flush=True)
            if backed_up and not replaced:
                self.install_files(backed_up, esp_device)
            self.to_bootloader()
            self.fb.flash('boot_a', backup / 'boot_a.img')
            self.fb.run('reboot')
            need(False, 'Updated boot_a readback mismatch; restored original boot_a ' +
                 (REPLACED_ROLLBACK if replaced else 'and ESP files'))

    def write_system(self, update):
        """Write a system_disk.StoreUpdate, which replaces the System and Preboot volumes: the new pages, all free in the installed
        container, then the bitmap blocks that mark them present, which leave the container as it was; once the metadata pages
        and bitmap blocks read back as written, the checkpoint superblock that commits the new system, and block 0's copy of it.
        A stop before the commit leaves the installed system, and update starts anew; a stop after it leaves the new system and
        its files staged on the ESP, and update goes on from them."""
        print(f'System: {update.pages} pages and {len(update.bitmap)} bitmap blocks', flush=True)
        self.put_system(update, update.STEPS[:2])
        blocks, expected = update.check
        need(self.macos_digest(blocks) == expected, f'The macos partition does not read back what was written ({len(blocks)} '
             'metadata and bitmap blocks); the system was not committed and the installed one is as it was. Run update again')
        self.put_system(update, update.STEPS[2:])

    def system_image(self, step):
        return self.work / 'system-update' / (step + '.sparse')

    def put_system(self, update, steps):
        """Write STEPS of a StoreUpdate from fastboot."""
        target = self.system_image(steps[0]).parent
        shutil.rmtree(target, ignore_errors=True)
        target.mkdir(parents=True)
        need(shutil.disk_usage(target).free > update.pages * system_disk.PAGE,
             f'{target} needs room for the system images; the macos partition was not written')
        self.to_bootloader()
        for step in steps:
            update.image(step, self.system_image(step), self.manifest['store_bytes'])
            self.fb.flash(MACOS_NAME, self.system_image(step))
        shutil.rmtree(target)
        self.reconnect()

    def owns_backup(self, record):
        return record['serial'] == self.args.serial and record['disk_guid'] == self.table.guid

    def check_slot(self, android, keep):
        """Whether the Android of a layout that has ANDROID starts afterwards, from slot A and, but for KEEP, without the data on
        userdata. Slot B's boot partitions are never written."""
        if android and not keep:
            need(self.android != 'b', ON_B)
            need(self.android != 'updating', UPDATING)
        if android and self.android == 'b':
            print('Android is in slot B: its entry in the boot menu does not start it', flush=True)
        elif android and self.android == 'unknown':
            print('Which slot Android is in could not be confirmed; slot A is assumed', flush=True)
        elif not android and self.android == 'updating' and self.holds_android():
            print(UNFINISHED, flush=True)

    def original_table(self, backup, record):
        """The table Android goes back to, once BACKUP is found whole and this tablet's: the saved one or, when macOS was already
        on the disk as it was saved, the stock one. The protected partitions stay as they are, as an Android update changes
        their types and flags."""
        need(self.owns_backup(record), 'Backup belongs to a different tablet or disk')
        need(digest(backup / 'table.txt') == record['table_sha256'], 'GPT backup differs from saved record')
        saved = parse((backup / 'table.txt').read_text())
        kind = validate(saved)
        place = lambda table: [(p.number, p.first, p.last, p.name, p.guid) for p in table.parts[:14]]
        need(place(saved) == place(self.table), 'Protected partitions differ from backup')
        saved.parts[:14] = self.table.parts[:14]
        return stock(saved) if kind.endswith('macos') else saved

    def original_boot(self, backup, record):
        """The directory of the boot images that go with the Android in slot A; None for one in slot B, which has its own."""
        if self.android == 'updating':
            need(not self.holds_android(), UPDATING)
            print(UNFINISHED, flush=True)
        if self.android == 'b':
            return None
        images = self.args.android_backup or backup / 'android'
        need(self.args.android_backup or record.get('android_source'), 'The backup holds no original Android boot')
        for name in TRIPLET:
            path = images / (name + '.img')
            need(path.is_file() and path.stat().st_size == record['current'][name]['bytes'],
                 f'{path} is not an image of the whole partition')
            need(self.args.android_backup or digest(path) == record['android'][name]['sha256'],
                 'Original Android triplet backup differs')
        vendor = images / 'vendor_boot_a.img'
        need(self.described(vendor) or digest(vendor) == self.channel.run('sha256sum /dev/disk/by-partlabel/vendor_boot_a').split()[0],
             'Android was updated after this backup was made, and the boot images in the backup do not fit the updated system; '
             'nothing was written')
        if self.wanted == '-':
            print('Verification is off, so whether these boot images fit the installed Android could not be checked. If it does not '
                  'start, flash its full package', flush=True)
        return images

    def holds_android(self):
        """Whether userdata is that of an Android which starts: a layout without one erases it, and a stock boot_a beside macOS is
        what a restore that stopped part way leaves."""
        if not self.existing.endswith('macos'):
            return True
        with tempfile.TemporaryDirectory() as temporary:
            boot = Path(temporary) / 'boot_a.img'
            self.channel.download('/dev/disk/by-partlabel/boot_a', boot)
            hooked = self.inspect_boot(boot)[1]
        return bool(hooked and hooked['have_android'])

    def restore_boot(self, images):
        """Before the table: the ESP, which may hold the backup, goes with that, and a reset in between starts Android."""
        self.to_bootloader()
        for name in ('init_boot_a', 'vendor_boot_a', 'boot_a'):
            self.fb.flash(name, images / (name + '.img'))
        self.reconnect()

    def restore_table(self, original):
        self.write_table(self.table, original, commands(self.table, original))
        self.to_bootloader()
        for name in ('userdata', 'metadata'):
            self.fb.run('erase', name)
        if self.android == 'b':
            print('Original GPT restored. Android is in slot B: with the tablet in fastboot, run '
                  'fastboot --set-active=b && fastboot reboot', flush=True)
            return
        self.fb.run('reboot')
        print('Original Android boot and GPT restored. Complete Android setup again.', flush=True)

    def restore_android(self):
        backup = self.args.backup.resolve()
        record = json.loads((backup / 'backup.json').read_text())
        original = self.original_table(backup, record)
        images = self.original_boot(backup, record)
        cmd = commands(self.table, original)
        show(original)
        if images:
            for name in ('init_boot_a', 'vendor_boot_a', 'boot_a'):
                self.preview(shlex.join([*self.fb.base, '-S', '256M', 'flash', name, str(images / (name + '.img'))]))
            self.preview('fastboot boot installer.img')
        self.preview(shlex.join(cmd) if cmd else 'keep the GPT, already the original')
        self.preview('fastboot erase userdata; fastboot erase metadata')
        self.preview('fastboot reboot' if images else 'left to you: fastboot --set-active=b, where Android is; fastboot reboot')
        if not self.apply:
            print('Read-only recovery plan. Add --erase-android to restore and erase Android data.')
            return
        if images:
            self.restore_boot(images)
        self.restore_table(original)
        print('This does not recover erased files or old Linux/macOS filesystems. Keep the bootloader unlocked.')


def cli(argv=None):
    p = argparse.ArgumentParser(description='Standalone Erhai installer. Default: read-only plan.')
    p.add_argument('action', nargs='?', choices=('inspect', 'install', 'resume', 'update', 'restore-android'), default='install')
    p.add_argument('--serial', required=True)
    p.add_argument('--bundle', type=Path, help='Local bundle produced by tools/installer-pack')
    p.add_argument('--layout', choices=LAYOUTS, default='macos')
    p.add_argument('--android-gib', type=int, help='install: Android userdata size in GiB (default: board minimum)')
    p.add_argument('--linux-gib', type=int, help='install: total Linux (rootfs + data) size in GiB (default: 50/50 split)')
    p.add_argument('--keep-android-linux', action='store_true',
                   help='install: keep every partition before macOS (Android userdata, Linux) and its data; replace '
                        'only the macOS partitions and their contents. Executes with --execute')
    p.add_argument('--next-boot', choices=menu_config.SYSTEM_ORDER,
                   help='One-shot OS to boot once after install/resume (menu default unchanged)')
    p.add_argument('--work', type=Path, default=Path('erhai-install'), help='Private host backup and scratch directory')
    p.add_argument('--backup', type=Path, help='Saved backup directory for restore-android')
    p.add_argument('--android-backup', type=Path, help='Original full boot_a.img/init_boot_a.img/vendor_boot_a.img')
    p.add_argument('--installer-image', type=Path, help='RAM image, required for restore without a bundle')
    p.add_argument('--port', help='Override the USB ACM path selected by the tablet serial number')
    p.add_argument('--fastboot', default='fastboot', help='Fastboot executable')
    p.add_argument('--erase-android', action='store_true', help='Execute the printed transaction (install/restore destroy data)')
    p.add_argument('--execute', action='store_true',
                   help='update, install --keep-android-linux and its resume: write the printed changes')
    p.add_argument('--reinstall-system', action='store_true',
                   help='update: replace the System and Preboot volumes with the bundle\'s even when they are the same system, '
                        'keeping the Data volume (repair)')
    args = p.parse_args(argv)
    if args.action in ('install', 'resume', 'update') and not args.bundle:
        p.error('--bundle is required')
    if args.action == 'inspect' and not (args.bundle or args.installer_image):
        p.error('inspect needs --installer-image or --bundle')
    if args.action == 'inspect' and (args.erase_android or args.execute):
        p.error('inspect is always read-only; omit --erase-android and --execute')
    if args.keep_android_linux and (args.action != 'install' or args.erase_android):
        p.error('--keep-android-linux applies to install, which then erases no Android data and executes with --execute')
    if args.erase_android and args.action == 'update':
        p.error('update erases nothing and executes with --execute')
    if args.execute and args.action not in ('update', 'resume') and not args.keep_android_linux:
        p.error('--execute applies to update and install --keep-android-linux; install, resume and restore-android '
                'need --erase-android')
    if args.action == 'restore-android' and (not args.backup or not (args.bundle or args.installer_image)):
        p.error('restore-android needs --backup and --bundle or --installer-image')
    if args.reinstall_system and args.action != 'update':
        p.error('--reinstall-system applies to update')
    if args.next_boot and args.action not in ('install', 'resume'):
        p.error('--next-boot applies to install and resume')
    if args.next_boot and args.action == 'install' and args.next_boot not in LAYOUT_SYSTEMS[args.layout]:
        p.error(f'--next-boot {args.next_boot} is not in layout {args.layout} '
                f'(available: {", ".join(LAYOUT_SYSTEMS[args.layout])})')
    if (args.android_gib is not None or args.linux_gib is not None) and args.action != 'install':
        p.error('--android-gib and --linux-gib apply to install')
    if args.linux_gib is not None and 'linux' not in LAYOUT_SYSTEMS[args.layout]:
        p.error(f'--linux-gib requires a Linux layout (not {args.layout})')
    if not re.fullmatch(r'[A-Za-z0-9_-]+', args.serial):
        p.error('Invalid serial')
    os.umask(0o077)
    app = Installer(args)
    if app.apply and app.manifest and args.action in ('install', 'resume', 'update'):
        # Hash the bundle (the system disk store alone is tens of GB) before the RAM installer's session timer starts.
        roles = (UPDATE_FILES if args.action == 'update' else
                 ('disk', 'esp', 'payload', 'version', 'stage0', 'uefi_esp', 'uni_xnu_efi', 'ext4_dxe', 'unixnu_toml'))
        app.verify_files([role for role in roles if role in app.manifest['files']])
    try:
        app.connect()
        try:
            getattr(app, args.action.replace('-', '_'))()
        except ValueError as refusal:
            if not app.apply and args.action == 'update':
                try:
                    app.finish_preview()
                except Exception as exit_error:
                    raise refusal from exit_error
            raise
        if not app.apply:
            app.finish_preview()
    finally:
        if app.channel:
            app.channel.close()


if __name__ == '__main__':
    cli()
