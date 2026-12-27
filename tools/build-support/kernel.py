#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build the host tools, SDK overlay, platform archives and native kernel."""
import hashlib
import json
import os
from pathlib import Path
import runpy
import shutil
import sys
import subprocess
import tomllib

PROJECT = Path('/project')
WORK = Path.cwd()
FILES = Path('/build/downloads')
X = WORK / 'out/x12377'
LINUX = WORK / 'toolchains/linux'
APPLE_TC = Path('/opt/apple-toolchain')
IOS_SDK = Path(os.environ.get('IOS_SDK', '/ios-sdk'))
PIN = tomllib.loads((PROJECT / 'pins/kernel-build.lock.toml').read_text())
ENV = runpy.run_path(str(WORK / 'scripts/setup-env.py'))
LOCK = ENV['LOCK']
JOBS = os.environ['JOBS']

# OSKextGrabPgoDataLocked() (libkern/c++/OSKext.cpp) references these symbols for PGO-instrumented kexts only.
PGO_STUB_SOURCE = """/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <stddef.h>
#include <stdint.h>

uint64_t __llvm_profile_get_size_for_buffer_internal(
    const char *data_begin, const char *data_end,
    const char *counters_begin, const char *counters_end,
    const char *bitmap_begin, const char *bitmap_end,
    const char *names_begin, const char *names_end,
    const char *vtable_begin, const char *vtable_end,
    const char *vnames_begin, const char *vnames_end) {
  (void)data_begin; (void)data_end; (void)counters_begin; (void)counters_end;
  (void)bitmap_begin; (void)bitmap_end; (void)names_begin; (void)names_end;
  (void)vtable_begin; (void)vtable_end; (void)vnames_begin; (void)vnames_end;
  return 0;
}

int __llvm_profile_write_buffer_internal(
    char *buffer,
    const char *data_begin, const char *data_end,
    const char *counters_begin, const char *counters_end,
    const char *bitmap_begin, const char *bitmap_end,
    const char *names_begin, const char *names_end) {
  (void)buffer; (void)data_begin; (void)data_end; (void)counters_begin;
  (void)counters_end; (void)bitmap_begin; (void)bitmap_end;
  (void)names_begin; (void)names_end;
  return -1;
}
"""


def run(*args, **kwargs):
    subprocess.run([str(a) for a in args], check=True, **kwargs)


def _symlink_overlay(dst, src, mutable):
    """Build a shallow symlink tree of src at dst, leaving relative paths in mutable writable."""
    dst.mkdir(parents=True, exist_ok=True)
    recurse = {parts[0] for parts in mutable if len(parts) > 1}
    skip = {parts[0] for parts in mutable if len(parts) == 1}
    for entry in src.iterdir():
        name = entry.name
        child = dst / name
        if name in skip:
            if child.is_symlink():
                child.unlink()
            if not child.exists() and entry.is_file():
                shutil.copyfile(entry, child)
            continue
        if name in recurse and entry.is_dir():
            sub = [parts[1:] for parts in mutable if parts[0] == name and len(parts) > 1]
            _symlink_overlay(child, entry, sub)
        elif not child.is_symlink() or os.readlink(child) != str(entry):
            if child.is_symlink() or child.is_file():
                child.unlink()
            elif child.is_dir():
                shutil.rmtree(child)
            child.symlink_to(entry)
    for parts in mutable:
        if len(parts) > 1 and not (dst / Path(*parts[:-1])).exists():
            (dst / Path(*parts[:-1])).mkdir(parents=True, exist_ok=True)


def stage_ios_sdk(target):
    """Stage the read-only /ios-sdk mount with writable slots for AvailabilityVersions."""
    if not (IOS_SDK / 'SDKSettings.json').is_file():
        raise FileNotFoundError(f'Missing read-only iPhoneOS SDK mount at {IOS_SDK}')
    _symlink_overlay(target, IOS_SDK, [
        ('usr', 'include', 'AvailabilityVersions.h'),
        ('usr', 'local', 'libexec', 'availability.pl'),
    ])


def build_pgo_stub(archive):
    """Build a freestanding PGO stub archive replacing Apple's closed-source kext runtime."""
    source = archive.with_suffix('.c')
    obj = archive.with_suffix('.o')
    if not source.is_file() or source.read_text() != PGO_STUB_SOURCE:
        source.write_text(PGO_STUB_SOURCE)
    run('/usr/lib/llvm-21/bin/clang', '-target', 'arm64e-apple-ios26.0', '-ffreestanding',
        '-fno-stack-protector', '-mno-implicit-float', '-O2', '-Wall', '-Wextra', '-Werror',
        '-c', source, '-o', obj)
    archive.unlink(missing_ok=True)
    run(APPLE_TC / 'bin/aarch64-apple-darwin-ar', 'rcs', archive, obj)


def write_gunyah_mk():
    """Generate gunyah-linux.mk and point host tools and kernel runtime at /opt/apple-toolchain."""
    ENV['gunyah_mk']()
    mk = X / 'gunyah-linux.mk'
    cctools = APPLE_TC / 'cctools-dev'
    tc_bin = APPLE_TC / 'bin'
    overrides = {
        'LINUX_HOST_CFLAGS': (f'-I{WORK}/compat/xnu-linux/linux -I{cctools}/include '
                              f'-idirafter {cctools}/include/foreign -include bsd/stdlib.h '
                              '-include bsd/unistd.h -D__private_extern__=extern'),
        'LINUX_HOST_LIBS': (f'{cctools}/lib/libmacho.a {cctools}/lib/libstuff.a '
                            '/usr/lib/x86_64-linux-gnu/libbsd.a /usr/lib/x86_64-linux-gnu/libmd.a -luuid'),
        'LD_KERNEL_LIBS': str(LINUX / 'libkext_pgo_stub.a'),
        'MIG': str(tc_bin / 'mig'),
        'MIGCOM': str(tc_bin / 'migcom'),
        'STRIP': str(tc_bin / 'aarch64-apple-darwin-strip'),
        'LIPO': str(tc_bin / 'aarch64-apple-darwin-lipo'),
        'LIBTOOL': str(tc_bin / 'aarch64-apple-darwin-libtool'),
        'OTOOL': str(tc_bin / 'aarch64-apple-darwin-otool'),
        'NM': str(tc_bin / 'aarch64-apple-darwin-nm'),
        'NMEDIT': str(tc_bin / 'aarch64-apple-darwin-nmedit'),
    }
    seen = set()
    lines = []
    for line in mk.read_text().splitlines():
        if line.startswith('override ') and ' :=' in line:
            key = line.split(' ', 1)[1].split(' :=', 1)[0].strip()
            if key in overrides:
                line = f'override {key} := {overrides[key]}'
                seen.add(key)
        lines.append(line)
    missing = set(overrides) - seen
    if missing:
        raise ValueError(f'gunyah-linux.mk missing expected overrides: {sorted(missing)}')
    mk.write_text('\n'.join(lines) + '\n')


def build_tools():
    sdk = WORK / LOCK['toolchain']['sdk']
    stage_ios_sdk(sdk)
    LINUX.mkdir(parents=True, exist_ok=True)
    pgo_stub = LINUX / 'libkext_pgo_stub.a'
    if not pgo_stub.is_file():
        build_pgo_stub(pgo_stub)
    py_deps = LINUX / 'python-deps'
    if not py_deps.is_symlink() or os.readlink(py_deps) != str(APPLE_TC / 'python-deps'):
        if py_deps.is_symlink() or py_deps.is_file():
            py_deps.unlink()
        elif py_deps.is_dir():
            shutil.rmtree(py_deps)
        py_deps.symlink_to(APPLE_TC / 'python-deps')
    settings_path = sdk / 'SDKSettings.json'
    settings = json.loads(settings_path.read_text())
    if 'iphoneos' not in settings.get('SupportedTargets', {}) or int(settings['Version'].split('.')[0]) < 17:
        raise ValueError('XNU build requires an iPhoneOS 17 or later SDK')
    for rel in ('usr/include/TargetConditionals.h', 'usr/include/mach/mach_types.h', 'usr/include/sys/cdefs.h'):
        if not (sdk / rel).is_file():
            raise ValueError(f'Incomplete iPhoneOS SDK: {rel}')
    bin26 = LINUX / 'bin26'
    bin26.mkdir(exist_ok=True)
    adapter = WORK / 'compat/xnu-linux/linux/darwin-tool.py'
    for name in ('xcrun', 'target-clang', 'target-clang++', 'target-iig', 'plutil', 'ditto'):
        link = bin26 / name
        if not link.is_symlink() or os.readlink(link) != str(adapter):
            link.unlink(missing_ok=True)
            link.symlink_to(adapter)
    tc_bin = APPLE_TC / 'bin'
    llvm_bin = Path('/usr/lib/llvm-21/bin')
    tools = {
        'clang': str(bin26 / 'target-clang'),
        'clang++': str(bin26 / 'target-clang++'),
        'mig': str(tc_bin / 'mig'),
        'migcom': str(tc_bin / 'migcom'),
        'git': '/usr/bin/git',
        'cmake': '/usr/bin/cmake',
        'ninja': '/usr/bin/ninja',
        'unifdef': '/usr/bin/unifdef',
        'python3': '/usr/bin/python3',
        'dsymutil': str(llvm_bin / 'dsymutil'),
    }
    for name in ('ar', 'nm', 'lipo', 'libtool', 'otool', 'strip', 'nmedit'):
        tools[name] = str(tc_bin / ('aarch64-apple-darwin-' + name))
    config = {
        'sdk': str(sdk),
        'sdk_version': settings['Version'],
        'clang': str(llvm_bin / 'clang'),
        'clangxx': str(llvm_bin / 'clang++'),
        'ld': str(tc_bin / 'aarch64-apple-darwin-ld'),
        'tools': tools,
        'python_deps': str(APPLE_TC / 'python-deps'),
        'sdk_settings_sha256': hashlib.sha256(settings_path.read_bytes()).hexdigest(),
        'xnu_build_verified': False,
    }
    config.update(LOCK['toolchain']['bin26'])
    for binary in (config['clang'], config['clangxx'], config['ld'], *tools.values()):
        if not os.access(binary, os.X_OK):
            raise ValueError(f'Missing executable {binary}')
    (bin26 / 'linux-toolchain.json').write_text(json.dumps(config, indent=2) + '\n')


def build_headers():
    write_gunyah_mk()
    ENV['fakeroot'](X / 'fakeroot', int(JOBS))
    if (X / 'kdk').is_dir() and any((X / 'kdk').rglob('*.h')):
        return
    tmp = X / 'build/tmp'
    tmp.mkdir(exist_ok=True)
    run('python3', PROJECT / 'tools/build-support/kdk-headers.py', '--dmg', FILES / PIN['kdk']['filename'],
        X / 'kdk', env=dict(os.environ, TMPDIR=str(tmp)))


def refresh_fakeroot_headers():
    """Incrementally run XNU installhdrs and update only changed header files in fakeroot."""
    write_gunyah_mk()
    hdrs_obj = X / 'build/xnu/hdrs-obj'
    hdrs_dst = X / 'build/xnu/hdrs-dst'
    fakeroot = X / 'fakeroot'
    for source in (WORK / 'k27/iig').rglob('*'):
        if source.is_file():
            target = hdrs_obj / source.relative_to(WORK / 'k27/iig')
            if not target.is_file():
                target.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy(source, target)
    logs = X / 'build/fakeroot-logs'
    logs.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ, XNU_BUILD_TARGET='installhdrs', XNU_TREE='../k27/xnu', XNU_OBJ='hdrs',
               XNU_ARCH='arm64e', JOBS=JOBS,
               XNU_DEPLOYMENT_TARGET_FLAGS='-miphoneos-version-min=26.0 -DXNU_TARGET_OS_OSX')
    with (logs / 'installhdrs.log').open('w') as log:
        run('bash', WORK / 'k27/x12377/build-kernel.sh', env=env, stdout=log, stderr=subprocess.STDOUT)
    for src in hdrs_dst.rglob('*'):
        if src.is_file() and not src.is_symlink():
            dst = fakeroot / src.relative_to(hdrs_dst)
            data = src.read_bytes()
            if not dst.is_file() or dst.read_bytes() != data:
                dst.parent.mkdir(parents=True, exist_ok=True)
                dst.unlink(missing_ok=True)
                dst.write_bytes(data)
                dst.chmod(0o444)


def compile_platform_object(name, source, obj_name='native-obj'):
    """Compile a single platform driver object using the kernel's C++ recipe through ccache."""
    tree = X / 'build/xnu' / obj_name / 'DEVELOPMENT_ARM64_BCM2837'
    record = json.JSONDecoder().raw_decode((tree / 'iokit/DEVELOPMENT/IOPlatformExpert.cpo.json').read_text())[0]
    source = Path(source).resolve()
    if name == 'ArmCpu':
        # build-platform-cpu.sh has just regenerated this source from the pinned upstream patches.
        counts = PROJECT / 'kernel/patches/xnu-12377.121.6/platform/armcpu-spi-counts.patch'
        run('patch', '--batch', '--forward', '--fuzz=0', '-p1', '-i', counts, cwd=source.parent)
    out = X / 'native-kexts' / name
    out.mkdir(parents=True, exist_ok=True)
    destination = out / (source.stem + '.o')
    command, arguments, index = ['/usr/bin/ccache'], record['arguments'], 0
    while index < len(arguments):
        value = arguments[index]
        if value == record['file']:
            command.append(str(source))
        elif value == '-o':
            command += ['-o', str(destination)]
            index += 1
        elif value in ('-MF', '-MJ', '-MT', '-MQ'):
            index += 1
        elif value == '-Xclang' and arguments[index + 1].startswith('-W'):
            index += 1
        elif value not in ('-MD', '-MMD', '-MP', '-g') and not value.startswith('-W'):
            command.append(value)
        index += 1
    command += ['-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-Wno-c99-designator',
                '-Wno-reorder-init-list', '-Wno-deprecated-enum-enum-conversion',
                '-Wframe-larger-than=2048',   # as in drivers.py
                '-Wno-unnecessary-virtual-specifier', '-Wno-missing-designated-field-initializers']
    env = dict(os.environ, CCC_OVERRIDE_OPTIONS='+-Wno-error=missing-designated-field-initializers')
    result = subprocess.run(command, cwd=record['directory'], capture_output=True, text=True, env=env)
    if result.returncode:
        sys.exit(result.stdout + result.stderr)
    (out / 'objects.json').write_text(json.dumps([str(destination)], indent=1) + '\n')
    print(f'{name}: 1 object(s) in {out}')


def build_kernel(incremental=False):
    output = WORK / 'out/k27'
    obj = X / 'build/xnu/native-obj'
    if not incremental:
        shutil.copytree(WORK / 'k27/iig', obj, copy_function=shutil.copy)
    platform = X / 'un/build/platform-12377-arm64e'
    options = PROJECT / 'kernel/patches/xnu-12377.121.6/platform/armdt-options.patch'
    applied = subprocess.run(['patch', '--dry-run', '--reverse', '--force', '--batch', '--fuzz=0', '-p1', '-i', str(options)],
                             cwd=X / 'un', stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    if applied.returncode:
        run('patch', '--batch', '--forward', '--fuzz=0', '-p1', '-i', options, cwd=X / 'un')
        for stale in (platform / 'ArmDTPlatform').rglob('*.a'):
            stale.unlink()
        for stale in (X / 'un').rglob('*.o'):
            if 'ArmDTPlatform' in str(stale):
                stale.unlink()
    archives = [platform / name / f'lib{name}.a' for name in ('ArmDTPlatform', 'ArmCpu')]
    # The native Mach-O segments fit the gaps in the mac17j collection.
    offsets = PIN['mac17j_segments']
    layout = ' '.join(f'-Wl,-segaddr,{name},{0xfffffff007004000 + offset:#x}' for name, offset in offsets.items())
    sdam_off = runpy.run_path(str(PROJECT / 'tools/board.py'))['CONFIG'].get('sleep', {}).get('sdam_poll_offset', 0)   # 0: no record
    if sdam_off and not 0x40 <= sdam_off <= 0x78:
        raise ValueError(f'sleep.sdam_poll_offset {sdam_off:#x} outside SDAM2 nvmem window 0x40..0x78')
    cflags = ('-DXNU_NATIVE_CS_HASH_CACHE=1 -DXNU_VM_GUEST=0 '
              '-DXNU_OWNER_DATA_MOUNT=1 -DXNU_NATIVE_RAM_BLOCK=1 -DXNU_OWNER_CACHE_MOUNT=1 '
              '-DXNU_OWNER_BOOT_MANIFEST=1 '
              f'-DSM8750_SLEEP_SDAM_OFFSET={sdam_off:#x} -ffile-prefix-map=/build/builder/=')
    firehose = X / 'fakeroot/usr/local/lib/kernel-arm64e'
    linker = f'-Wl,-no_fixup_chains -Wl,-threaded_starts_section -Wl,-oso_prefix,{WORK}/ -L{firehose} -lfirehose_kernel'
    identity = runpy.run_path(str(PROJECT / 'tools/project_identity.py'))
    xnu_version = tomllib.loads((PROJECT / 'pins/kernel.lock.toml').read_text())['xnu']['version']
    env = dict(os.environ, KERNEL_BUILDER='yzddmr6',
               KERNEL_BUILD_OBJROOT=f"onepluspad-2pro-macos-{identity['version']()}/{xnu_version}",
               XNU_ARCH='arm64e', XNU_OBJ='native', XNU_ARM_DT_PLATFORM='1',
               XNU_ARMCPU='1', XNU_TREE='../k27/xnu', KDK='kdk', XNU_SOURCE_CORECRYPTO14='0',
               CCC_OVERRIDE_OPTIONS='+-Wno-error=missing-designated-field-initializers',
               XNU_DEPLOYMENT_TARGET_FLAGS='-miphoneos-version-min=26.0 -DXNU_TARGET_OS_OSX',
               XNU_EXTRA_CFLAGS=cflags, XNU_LD_ARCHIVES=linker,
               XNU_KC_SEGADDRS=f'-Wl,-rename_section,__TEXT,__cstring,__TEXT_EXEC,__cstring {layout}')
    # VERSION is outside the XNU tree, so make cannot track this input itself.
    (obj / 'DEVELOPMENT_ARM64_BCM2837/version.c').unlink(missing_ok=True)
    command = ['bash', WORK / 'k27/x12377/build-kernel.sh']
    # The first link lacks these two archives. Its object recipes compile their sources.
    if not incremental:
        log = output / 'bootstrap.log'
        with log.open('w') as stream:
            result = subprocess.run(command, env=env, stdout=stream, stderr=subprocess.STDOUT)
        if result.returncode and not (obj / 'DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json').is_file():
            raise RuntimeError(f'XNU bootstrap failed; see {log}')
    for name, script in [('ArmDTPlatform', 'rtc'), ('ArmCpu', 'cpu')]:
        (platform / name).mkdir(parents=True, exist_ok=True)
        recipe = (WORK / f'k27/build-platform-{script}.sh').read_text()
        recipe = recipe.replace('--obj k27-obj', '--obj native-obj')
        recipe = recipe.replace('python3 scripts/build-native-kext.py',
                                'python3 /project/tools/build-support/kernel.py --platform-compile')
        if name == 'ArmDTPlatform':
            # The power patch includes excludeList() as unchanged context.
            power = WORK / 'patches/drivers/ArmDTPlatform-power-hierarchy.patch'
            adjusted = WORK / 'k27/ArmDTPlatform-power-hierarchy.patch'
            adjusted.write_text(power.read_text().replace('  return "()";', '  return "(\'options\')";'))
            recipe = recipe.replace('patches/drivers/ArmDTPlatform-power-hierarchy.patch', str(adjusted))

        # Preserve the upstream script directory used to resolve its source tree.
        adapted = WORK / f'k27/build-native-{script}.sh'
        adapted.write_text(recipe)
        run('bash', adapted)
    env.update(XNU_LD_ARCHIVES=linker + ''.join(f' -Wl,-force_load,{a}' for a in archives),
               XNU_ARCHIVE_DEPS=' '.join(map(str, archives)))
    log = output / 'kernel.log'
    with log.open('w') as stream:
        run(*command, env=env, stdout=stream, stderr=subprocess.STDOUT)
    kernel = output / 'kernel.next.macho'
    shutil.copyfile(obj / 'DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837.unstripped.noctf', kernel)
    kernel.replace(output / 'kernel.macho')


if __name__ == '__main__':
    if len(sys.argv) >= 4 and sys.argv[1] == '--platform-compile':
        obj_name = sys.argv[5] if len(sys.argv) >= 6 and sys.argv[4] == '--obj' else 'native-obj'
        compile_platform_object(sys.argv[2], sys.argv[3], obj_name)
    else:
        flags = set(sys.argv[1:])
        incremental = '--incremental' in flags
        refresh_headers = '--refresh-headers' in flags
        if not incremental:
            build_tools()
            build_headers()
        else:
            if IOS_SDK.is_dir():
                stage_ios_sdk(WORK / LOCK['toolchain']['sdk'])
            if refresh_headers:
                refresh_fakeroot_headers()
        build_kernel(incremental)
