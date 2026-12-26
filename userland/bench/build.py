#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build the identical workload for macOS arm64e and Linux aarch64 in the pinned build container."""
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import subprocess
import sys
root=Path(__file__).resolve().parent
out=Path(sys.argv[1]); out.mkdir(parents=True,exist_ok=True)
def run(*args): subprocess.run([str(a) for a in args],check=True)
sdk=os.environ['MACOS_SDK']
cc=os.environ.get('CC','/usr/lib/llvm-21/bin/clang')
macos=['-target','arm64e-apple-macos14.0','-isysroot',sdk,'-Wall','-Wextra','-Werror']
def link(name,objects,*libraries,oldest='14.0'):
    run(os.environ['LD'],'-arch','arm64e','-platform_version','macos',oldest,'26.1','-syslibroot',sdk,'-o',out/name,*objects,*libraries,'-lSystem')
    run(os.environ['SIGNER'],'sign','--config-file','/dev/null','--binary-identifier','org.unixnu.'+name.removesuffix('-macos'),out/name)
run(cc,*macos,'-std=c11','-D_DARWIN_C_SOURCE','-O2','-c',root/'erhai-bench.c','-o',out/'bench.o')
link('erhai-bench-macos',[out/'bench.o'],'-framework','IOKit','-framework','CoreFoundation','-framework','CoreGraphics')
run(cc,'--target=aarch64-linux-gnu','--gcc-toolchain=/usr','-std=c11','-O2','-Wall','-Wextra','-Werror','-pthread',root/'erhai-bench.c','-o',out/'erhai-bench-linux')
# The imported measuring tools (snapdragon-hackintosh/ORIGIN.toml): cpu_mem_bw.c as its build line gives for both systems (-O3,
# the compiler's default C dialect, which declares posix_memalign on glibc), the Objective-C tools at -O2 as erhai-bench.
tools=root/'snapdragon-hackintosh/tools'
mem_bw=tools/'perf-suite/cpu_mem_bw.c'
run(cc,*macos,'-O3','-c',mem_bw,'-o',out/'mem-bw.o')
link('erhai-mem-bw-macos',[out/'mem-bw.o'])
run(cc,'--target=aarch64-linux-gnu','--gcc-toolchain=/usr','-O3','-Wall','-Wextra','-Werror','-pthread',mem_bw,'-o',out/'erhai-mem-bw-linux')
for name,source,language,frameworks in (
    ('erhai-gpu-microbench','perf-suite/gpu_microbench.mm',['-std=c++17'],['Foundation','Metal','OpenCL']),
    ('erhai-pixel-regression','stage4-native-metal/probes/pixel_regression.m',[],['AppKit','CoreImage','Foundation','IOSurface','Metal','QuartzCore']),
    ('erhai-mouse-drag','perf-suite/real_mouse_drag.m',[],['Cocoa','CoreGraphics']),
    ('erhai-window-drag','frame-pacing/native_window_drag.m',[],['Cocoa','CoreVideo','QuartzCore']),
    ('erhai-safari-drag','frame-pacing/auto_safari_drag.m',[],['Cocoa','Carbon','CoreGraphics','CoreVideo','QuartzCore']),
):
    run(cc,*macos,*language,'-O2','-fobjc-arc','-c',tools/source,'-o',out/(name+'.o'))
    link(name,[out/(name+'.o')],*(v for f in frameworks for v in ('-framework',f)),'-lobjc',*(['-lc++'] if source.endswith('.mm') else []))
# The Metal programs, which open a device the same way. Their shaders are compiled on the tablet; what clang can say about them is
# asked here.
conformance=root.parents[1]/'tests/metal/conformance'
run(sys.executable,conformance/'host/check_shaders.py',cc+'++')
device=root/'metal/MetalDevice.mm'
programs={
    'erhai-metal-bench':[device,root/'metal/Benchmark.mm'],
    'erhai-metal-conformance':[device,*sorted(f for d in (conformance,conformance/'cases') for f in d.iterdir() if f.suffix in ('.mm','.cpp'))],
}
def compile_metal(source):
    made=out/(source.stem+'.metal.o')
    run(cc+'++','-target','arm64e-apple-macos26.0',*macos[2:],'-Wextra','-std=c++20','-O2',
        *(['-fobjc-arc'] if source.suffix=='.mm' else []),'-c',source,'-o',made)
    return made
sources=sorted({source for used in programs.values() for source in used})
with ThreadPoolExecutor(int(os.environ.get('JOBS','4'))) as pool:
    objects=dict(zip(sources,pool.map(compile_metal,sources)))
for name,used in programs.items():
    link(name,[objects[source] for source in used],*(v for f in ('CoreVideo','Foundation','IOKit','IOSurface','Metal','QuartzCore') for v in ('-framework',f)),
         '-lobjc','-lc++',oldest='26.0')
# Reuse the project's CodeDirectory reader; one line per macOS binary for trust_bundle.
import runpy
trust=runpy.run_path(str(root.parent/'camera/trust.py'))
macos_binaries=('erhai-bench-macos','erhai-mem-bw-macos','erhai-gpu-microbench','erhai-pixel-regression','erhai-mouse-drag','erhai-window-drag','erhai-safari-drag',*programs)
(out/'cdhash.txt').write_text(''.join(f"{trust['cdhash'](out/name).hex()} {name}\n" for name in macos_binaries))
