#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build the Metal shader compiler plug-in, libMetalCompiler.dylib, in the build container.

It holds this repository's userland/metal/compiler, the parts of LLVM that read bitcode, and the Turnip that metal_backend.py built for
the compiler. /build/metal-compiler/llvm has the unpacked archives of pins/metal-compiler.lock.toml by their names.
"""
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import shlex
import shutil
import subprocess

ROOT = Path('/build/metal-compiler')
TURNIP = Path('/build/metal-backend/compiler')
SOURCES = Path(__file__).resolve().parents[2] / 'userland/metal/compiler'
LLVM = Path('/usr/lib/llvm-21/bin')
LINKER = '/opt/apple-toolchain/bin/aarch64-apple-darwin-ld'
LLVM_LIBRARIES = ('BitReader', 'ScalarOpts', 'TransformUtils', 'Analysis', 'ProfileData', 'Core', 'Remarks', 'BitstreamReader', 'BinaryFormat', 'TargetParser', 'Support', 'Demangle')
WARNINGS = ('-Wall', '-Werror')


def run(*command, **options):
    subprocess.run([str(c) for c in command], check=True, **options)


def build_llvm(sdk, target, jobs):
    build = ROOT / 'llvm-build'
    options = dict(
        CMAKE_SYSTEM_NAME='Darwin', CMAKE_SYSTEM_PROCESSOR='arm64', CMAKE_OSX_SYSROOT=sdk, CMAKE_BUILD_TYPE='MinSizeRel', CMAKE_C_COMPILER=LLVM / 'clang',
        CMAKE_CXX_COMPILER=LLVM / 'clang++', CMAKE_C_COMPILER_LAUNCHER='/usr/bin/ccache', CMAKE_CXX_COMPILER_LAUNCHER='/usr/bin/ccache',
        CMAKE_ASM_COMPILER=LLVM / 'clang', CMAKE_AR=LLVM / 'llvm-ar', CMAKE_RANLIB=LLVM / 'llvm-ranlib', CMAKE_C_FLAGS=shlex.join(target), CMAKE_CXX_FLAGS=shlex.join(target),
        CMAKE_TRY_COMPILE_TARGET_TYPE='STATIC_LIBRARY', LLVM_NATIVE_TOOL_DIR=LLVM, LLVM_TABLEGEN=LLVM / 'llvm-tblgen',
        LLVM_HOST_TRIPLE='arm64e-apple-darwin25', LLVM_TARGETS_TO_BUILD='', LLVM_BUILD_TOOLS='OFF', LLVM_INCLUDE_TESTS='OFF', LLVM_INCLUDE_UTILS='OFF',
        LLVM_INCLUDE_EXAMPLES='OFF', LLVM_INCLUDE_BENCHMARKS='OFF', LLVM_INCLUDE_DOCS='OFF', LLVM_ENABLE_ZLIB='OFF', LLVM_ENABLE_ZSTD='OFF', LLVM_ENABLE_LIBXML2='OFF',
        LLVM_ENABLE_LIBEDIT='OFF', LLVM_ENABLE_LIBPFM='OFF', LLVM_ENABLE_ASSERTIONS='OFF', LLVM_ENABLE_CRASH_OVERRIDES='OFF', LLVM_ENABLE_BACKTRACES='OFF')
    # The archives' files keep their release's times, which ninja takes for older than the objects.
    archives = [digest.read_text() for digest in sorted((ROOT / 'llvm').glob('*.sha256'))]
    stamp, wanted = build / 'options', '\n'.join([os.environ['TOOLCHAIN'], *archives, *(f'{k}={v}' for k, v in options.items())])
    if not stamp.is_file() or stamp.read_text() != wanted:
        shutil.rmtree(build, ignore_errors=True)
        build.mkdir()
        run('cmake', '-G', 'Ninja', '-S', ROOT / 'llvm/llvm', '-B', build, *(f'-D{k}={v}' for k, v in options.items()))
        stamp.write_text(wanted)
    run('ninja', '-C', build, '-j' + jobs, *('LLVM' + n for n in LLVM_LIBRARIES))
    return [build / f'lib/libLLVM{n}.a' for n in LLVM_LIBRARIES]


def compile_sources(flags, objects, jobs):
    objects.mkdir(exist_ok=True)
    pairs = [(source, objects / (source.stem + '.o')) for source in sorted(SOURCES.glob('*.cpp'))]
    with ThreadPoolExecutor(int(jobs)) as pool:
        list(pool.map(lambda pair: run('/usr/bin/ccache', LLVM / 'clang++', *flags, '-c', pair[0], '-o', pair[1]), pairs))
    return [target for _, target in pairs]


def main():
    sdk, jobs = os.environ['MACOS_SDK'], os.environ.get('JOBS', '6')
    target = ['-target', 'arm64e-apple-macos26.0', '-isysroot', sdk, '-fstack-protector-strong']
    llvm = build_llvm(sdk, target, jobs)
    includes = [f'-isystem{ROOT / directory}' for directory in ('llvm/llvm/include', 'llvm-build/include')]
    objects = compile_sources([*target, '-std=c++20', '-O2', '-fno-rtti', '-fvisibility=hidden', *WARNINGS, *(TURNIP / 'flags').read_text().split('\n')[:-1], *includes], ROOT / 'objects', jobs)
    product = ROOT / 'libMetalCompiler.dylib'
    run(LINKER, '-dylib', '-arch', 'arm64e', '-platform_version', 'macos', '26.0', '26.1', '-syslibroot', sdk, '-dead_strip', '-S', '-x',
        '-install_name', '@rpath/' + product.name, '-exported_symbol', '_MTLCompiler*', '-o', product, *objects, TURNIP / 'libturnip.a', *llvm, '-lc++', '-lz', '-lSystem')
    print(product, product.stat().st_size)


if __name__ == '__main__':
    main()
