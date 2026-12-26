#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build what the shader compiler's tests load: compiler.so, the compiler for this machine, and gpu.so, Mesa's software Vulkan driver behind
a C interface. Both come from the Mesa of the driver, whose NIR goes from one to the other.

  build.py MESA_STORE LLVM OUTPUT

MESA_STORE is a git repository with the commit of pins/mesa.lock.toml, LLVM the prefix of an LLVM 21 with its headers and static
libraries, as /usr/lib/llvm-21 of Ubuntu's llvm-21-dev. Mesa takes any LLVM it supports from llvm-config, and needs libdrm-dev, which the
build container lacks. The tests run on the machine this ran on."""
import json
import os
from pathlib import Path
import runpy
import shlex
import subprocess
import sys

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[2]
OPTIONS = ('buildtype=debugoptimized gallium-drivers=llvmpipe vulkan-drivers=freedreno,swrast llvm=enabled shared-llvm=enabled freedreno-kmds=wsl '
           'platforms= glx=disabled egl=disabled gbm=disabled opengl=false gles1=disabled gles2=disabled tools= build-tests=false video-codecs= '
           'vulkan-layers= libunwind=disabled lmsensors=disabled valgrind=disabled zstd=disabled').split()
TURNIP, SOFTWARE = 'src/freedreno/vulkan/libvulkan_freedreno.so', 'src/gallium/targets/lavapipe/libvulkan_lvp.so'


def without(command, unwanted, with_value):
    """The arguments of a compiler or linker, less those that name its own files."""
    kept, arguments = [], iter(command[1:])
    for argument in arguments:
        if argument in with_value:
            next(arguments)
        elif argument not in ('g++', 'gcc', 'c++', 'cc', '-c', '-MD', '-shared') and not argument.startswith(unwanted):
            kept.append(argument)
    return kept


class Lab:
    def __init__(self, tree, build):
        self.tree, self.build = tree, build
        self.commands = {Path(c['file']).name: shlex.split(c['command']) for c in json.loads((build / 'compile_commands.json').read_text())}

    def library(self, target, sources, like, linked_like, includes=(), libraries=()):
        """SOURCES compiled as Mesa's file LIKE and linked with what its library LINKED_LIKE has."""
        flags = without(self.commands[like], ('-Werror', '-Wall', '-Wextra', '-std=', '-fno-exceptions', '-fno-rtti', '-D_GLIBCXX'), ('-o', '-MF', '-MQ'))
        flags = [f for f in flags if not f.endswith(('.cc', '.c'))]
        flags += ['-std=gnu++20', '-g', '-fno-rtti', '-fvisibility=hidden', f'-I{self.tree}/src', f'-I{self.tree}/include', *(f'-isystem{i}' for i in includes)]
        objects = [target.with_suffix('') / (source.stem + '.o') for source in sources]
        objects[0].parent.mkdir(exist_ok=True)
        running = [subprocess.Popen(['c++', *flags, '-c', source, '-o', object], cwd=self.build) for source, object in zip(sources, objects)]
        if any([process.wait() for process in running]):
            sys.exit(f'{target.name} does not build')
        line = subprocess.check_output(['ninja', '-C', self.build, '-t', 'commands', linked_like], text=True).splitlines()[-1]
        mesa = without(shlex.split(line), ('-Wl,-soname', '-Wl,--version-script', '-Wl,--no-undefined'), ('-o', '-Wl,--version-script'))
        subprocess.run(['c++', '-shared', '-o', target, *objects, *mesa, '-Wl,--start-group', *libraries, '-Wl,--end-group', '-lpthread', '-ldl', '-lz',
                        '-Wl,--no-undefined', '-Wl,--exclude-libs,ALL'], cwd=self.build, check=True)


def main():
    store, llvm, output = Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve(), Path(sys.argv[3]).resolve()
    output.mkdir(parents=True, exist_ok=True)
    tree, build = output / 'mesa', output / 'build'
    runpy.run_path(str(REPO / 'tools/build-support/metal_backend.py'))['prepare'](store, tree)
    if not (build / 'build.ninja').is_file():
        subprocess.run(['meson', 'setup', '--wrap-mode=nodownload', build, tree, *('-D' + o for o in OPTIONS)], check=True)
    subprocess.run(['ninja', '-C', build, '-j' + os.environ.get('JOBS', '6'), TURNIP, SOFTWARE], check=True)
    lab = Lab(tree, build)
    names = runpy.run_path(str(REPO / 'tools/build-support/metal_compiler.py'))['LLVM_LIBRARIES']
    lab.library(output / 'compiler.so', [*sorted((REPO / 'userland/metal/compiler').glob('*.cpp')), HERE / 'translate.cpp'], 'tu_shader.cc', TURNIP,
                [llvm / 'include'], [llvm / f'lib/libLLVM{name}.a' for name in names])
    lab.library(output / 'gpu.so', [HERE / 'gpu.cpp', REPO / 'userland/metal/compiler/simdgroups.cpp'], 'lvp_device.c', SOFTWARE)


if __name__ == '__main__':
    main()
