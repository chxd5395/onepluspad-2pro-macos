#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build TurnipMetal.bundle from userland/metal/driver: compile it, link it with the backend's static libraries, put the compiler
plug-in beside it with the identity Metal's shader cache knows it by, and sign both. Runs in the build container.

Without --backend and --compiler it stops after a link that leaves the backend out, and checks that nothing else is missing."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import os
from pathlib import Path
import re
import shutil
import subprocess

PROJECT = Path(__file__).resolve().parents[2]
METAL = PROJECT / 'userland/metal'
SDK = Path(os.environ.get('MACOS_SDK', '/macos-sdk'))
LLVM = Path('/usr/lib/llvm-21/bin')
LD = '/opt/apple-toolchain/bin/aarch64-apple-darwin-ld'
DEPLOYMENT, SDK_VERSION = '26.0', '26.1'
PRINCIPAL = '_OBJC_CLASS_$_TurnipMetalDevice'

FLAGS = ['-target', f'arm64e-apple-macos{DEPLOYMENT}', '-isysroot', SDK, '-std=c++20', '-O2', '-fobjc-arc', '-fno-exceptions',
         '-fvisibility=hidden', '-fstack-protector-strong', '-Wall', '-Werror']

IOGPU_TBD = """--- !tapi-tbd
tbd-version:     4
targets:         [ arm64e-macos ]
install-name:    '/System/Library/PrivateFrameworks/IOGPU.framework/Versions/A/IOGPU'
exports:
  - targets:         [ arm64e-macos ]
    objc-classes:    [ IOGPUMetalDevice ]
...
"""

# What the backend defines (userland/metal/backend/adreno.h): its own namespace, and Vulkan by its public names.
BACKEND_SYMBOL = re.compile(r'__ZN[K]?6adreno|_vk[A-Z]')


def run(*args, **options):
    return subprocess.run([str(a) for a in args], check=True, **options)


def compile_units(vulkan, objects):
    objects.mkdir(parents=True, exist_ok=True)
    units = sorted((METAL / 'driver').rglob('*.mm'))
    wanted = {unit.stem + '.o' for unit in units}
    for stale in objects.glob('*.o'):
        if stale.name not in wanted:
            stale.unlink()
    compiler = ['/usr/bin/ccache', LLVM / 'clang++'] if Path('/usr/bin/ccache').exists() else [LLVM / 'clang++']
    with ThreadPoolExecutor(int(os.environ.get('JOBS', '6'))) as pool:
        list(pool.map(lambda unit: run(*compiler, *FLAGS, '-I', vulkan, '-c', unit, '-o', objects / (unit.stem + '.o')), units))
    return [objects / (unit.stem + '.o') for unit in units]


def link(objects, archives, frameworks, target, *flags):
    iogpu = frameworks / 'IOGPU.framework'
    iogpu.mkdir(parents=True, exist_ok=True)
    (iogpu / 'IOGPU.tbd').write_text(IOGPU_TBD)
    names = ['Foundation', 'CoreFoundation', 'Metal', 'IOSurface', 'IOKit', 'IOGPU']
    run(LD, '-arch', 'arm64e', '-platform_version', 'macos', DEPLOYMENT, SDK_VERSION, '-syslibroot', SDK, '-bundle', '-dead_strip',
        '-exported_symbol', PRINCIPAL, '-F', frameworks, *flags, '-o', target, *objects, *archives,
        *(argument for name in names for argument in ('-framework', name)), '-lobjc', '-lc++', '-lz', '-lSystem')


def missing_symbols(bundle):
    """What the bundle looks for at run time, less what the backend is there to define."""
    listing = run(LLVM / 'llvm-nm', '-m', '--undefined-only', bundle, capture_output=True, text=True).stdout
    names = [line.split('external ')[1].split()[0] for line in listing.splitlines() if 'dynamically looked up' in line]
    return [name for name in names if not BACKEND_SYMBOL.match(name)]


def compiler_identity(plugin):
    """Names what a cached shader was compiled by. The plug-in contains the compiler's sources and its Mesa; the header is what the
    driver that runs the shader was built from."""
    return hashlib.sha256(plugin.read_bytes() + (METAL / 'shader_abi.h').read_bytes()).digest()


def assemble(executable, plugin, output):
    signer = ['rcodesign', 'sign', '--config-file', '/dev/null']
    bundle = output / 'assembled/TurnipMetal.bundle'
    shutil.rmtree(bundle.parent, ignore_errors=True)
    contents, resources = bundle / 'Contents', bundle / 'Contents/Resources'
    (contents / 'MacOS').mkdir(parents=True)
    resources.mkdir()
    shutil.copyfile(METAL / 'driver/Info.plist', contents / 'Info.plist')
    shutil.copyfile(executable, contents / 'MacOS/TurnipMetal')
    (contents / 'MacOS/TurnipMetal').chmod(0o755)
    shutil.copyfile(plugin, resources / 'libAdrenoCompiler.dylib')
    (resources / 'libAdrenoCompiler.dylib').chmod(0o755)
    (resources / 'compiler.identity').write_bytes(compiler_identity(plugin))
    run(*signer, resources / 'libAdrenoCompiler.dylib')
    signed = output / bundle.name
    shutil.rmtree(signed, ignore_errors=True)
    run(*signer, bundle, signed)
    return signed


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--vulkan', type=Path, required=True, help="the include directory of the backend's Mesa")
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--backend', type=Path, nargs='+', default=[], help='static libraries')
    parser.add_argument('--compiler', type=Path, help='the compiler plug-in, unsigned')
    args = parser.parse_args()
    if bool(args.backend) != bool(args.compiler):
        parser.error('--backend and --compiler go together')

    args.output.mkdir(parents=True, exist_ok=True)
    objects = compile_units(args.vulkan, args.output / 'objects')
    executable = args.output / 'TurnipMetal'
    if not args.backend:
        link(objects, [], args.output / 'frameworks', executable, '-undefined', 'dynamic_lookup')
        if missing := missing_symbols(executable):
            raise SystemExit('undefined:\n  ' + '\n  '.join(missing))
        print(f'{executable}: linked without a backend')
        return
    link(objects, args.backend, args.output / 'frameworks', executable, '-S')
    print(assemble(executable, args.compiler, args.output))


if __name__ == '__main__':
    main()
