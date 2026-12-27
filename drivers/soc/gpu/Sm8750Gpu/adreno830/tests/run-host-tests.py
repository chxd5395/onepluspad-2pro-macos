#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Run the Adreno830 host tests.

Every test is compiled with ${CC:-cc}/${CXX:-c++} -O2 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all
against host doubles: IOKit/IOTypes.h and the other kernel headers the driver includes are replaced by
tests/XnuMemoryFixture.h, or by TurnipMetal's tests/kernel/GpuHost.h for a test that includes GpuHost.h (and kern/clock.h by
tests/Adreno830HostClock.h). Each test must exit 0 and print its PASS line; known tests must print exactly the pinned line.
A test that is not in KNOWN names its sources in a comment line "host-test: <path> <path> ...", relative to adreno830/, to
TurnipMetal (kernel/, tests/) or to the repository root (drivers/); without that line tests/test_sm8750_<name>.c is built with
the platform/sm8750 (or drivers/common/scm) sources whose name contains <name>.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import json
import os
import re
import shlex
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
REPO = ROOT.parents[4]
COMMON = ROOT.parents[3] / 'common'
TESTS = ROOT / 'tests'
PM4 = ROOT.parent / 'kits/AdrenoPM4'
FLAGS = ['-O2', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', '-fno-sanitize-recover=all']
SMMU_HOST = ['ArmSmmu4KContext', 'ArmSmmu4KProgram', 'ArmSmmu4KPaged']
# name: (repository sources, pinned PASS line or None)
KNOWN = {
    'test_sha256': (['NativeAdrenoSha256.cpp', 'NativeAdrenoFirmware.cpp'], None),   # run per gen80000 image
    'test_pwrup': (['NativeAdrenoPwrup.cpp'],
        'PASS: 1 exact cpu_gpu_lock image, 1 Gen8 list (77 IFPC + 49 pwrup pairs, 60 pipe triplets) with zero tail, 1 empty '
        'list, 6 capacity/argument refusals and 3 aperture refusals'),
    'test_sm8750_power': (['platform/sm8750/Sm8750GpuPower.c'],
        'PASS: SM8750 GPU power-up follows the Linux clock semantics observed on PKX110'),
}


def cc():
    return shlex.split(os.environ.get('CC') or 'cc')


def cxx():
    return shlex.split(os.environ.get('CXX') or 'c++')


def run(command, **kw):
    return subprocess.run([str(c) for c in command], capture_output=True, text=True, **kw)


class Runner:
    def __init__(self, args):
        self.out = args.out
        self.out.mkdir(parents=True, exist_ok=True)
        self.core = args.turnipmetal / 'kernel'
        self.doubles = args.turnipmetal / 'tests/kernel'
        self.failures, self.passed, self.skipped = [], 0, []
        self.macos = ['-DADRENO830_MACOS'] if args.macos else []
        self.objects = []

    def includes(self, test):
        """The include path of a test; the kernel headers are one-line stand-ins for its host doubles."""
        doubles = 'GpuHost.h' if '#include "GpuHost.h"' in test.read_text(errors='replace') else 'XnuMemoryFixture.h'
        host = self.out / f'host-include-{Path(doubles).stem}'
        for name in ('IOKit/IOTypes.h', 'IOKit/IOReturn.h', 'IOKit/IOBufferMemoryDescriptor.h', 'IOKit/IOLib.h', 'kern/task.h'):
            path = host / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(f'#include "{doubles}"\n')
        (host / 'kern/clock.h').write_text('#include "Adreno830HostClock.h"\n')
        folders = (host, TESTS, self.doubles, ROOT, COMMON / 'include', COMMON / 'scm', COMMON / 'rpmh',
                   self.core, self.core / 'ArmSmmu4K', PM4, ROOT / 'platform/sm8750')
        return [flag for folder in folders for flag in ('-I', folder)] + self.macos

    def kit_objects(self):
        for source in [*(self.core / 'ArmSmmu4K' / f'{stem}.c' for stem in SMMU_HOST), PM4 / 'AdrenoPM4.c']:
            obj = self.out / f'{source.stem}-host.o'
            result = run([*cc(), '-std=c11', *FLAGS, '-c', source, '-o', obj])
            if result.returncode:
                raise SystemExit(f'host kit {source.stem}: {result.stderr[-2000:]}')
            self.objects.append(obj)

    def build(self, name, test, sources, includes):
        binary = self.out / name
        c_sources = [s for s in sources if s.suffix == '.c']
        cpp_sources = [s for s in sources if s.suffix == '.cpp']
        if test.suffix == '.c':
            command = [*cc(), '-std=c11', *FLAGS, *includes, test, *c_sources, '-o', binary]
        else:
            objects = list(self.objects)
            for source in c_sources:
                obj = self.out / f'{name}-{source.stem}.o'
                result = run([*cc(), '-std=c11', *FLAGS, *includes, '-c', source, '-o', obj])
                if result.returncode:
                    return None, result.stdout + result.stderr
                objects.append(obj)
            command = [*cxx(), '-std=c++23', *FLAGS, '-pthread', '-DGPU_HOST_TEST', *includes, *cpp_sources, test,
                       *objects, '-o', binary]
        result = run(command)
        if result.returncode:
            return None, result.stdout + result.stderr
        return binary, ''

    def check(self, name, binary, expected, arguments=(), label=None):
        label = label or name
        result = run([binary, *arguments], timeout=600)
        lines = [line for line in result.stdout.splitlines() if line.startswith('PASS')]
        if result.returncode or not lines:
            self.failures.append(f'{label}: exit {result.returncode}\n{(result.stdout + result.stderr)[-3000:]}')
            print(f'FAIL {label}')
            return
        if expected and lines[-1] != expected:
            self.failures.append(f'{label}: printed\n  {lines[-1]}\nexpected\n  {expected}')
            print(f'FAIL {label}: unexpected PASS line')
            return
        self.passed += 1
        print(f'{label}: {lines[-1]}')


def discovered_sources(test, turnipmetal):
    directive = re.search(r'host-test:\s*([^\n*]+)', test.read_text(errors='replace'))
    if directive:
        roots = {'kernel': turnipmetal, 'tests': turnipmetal, 'drivers': REPO}
        return [roots.get(item.split('/')[0], ROOT) / item for item in directive.group(1).split()]
    token = test.stem.removeprefix('test_sm8750_').replace('_', '')
    candidates = sorted((ROOT / 'platform/sm8750').glob('*.c')) + sorted((COMMON / 'scm').glob('*.c'))
    return [p for p in candidates if token in p.stem.lower()]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--turnipmetal', type=Path, required=True, help="TurnipMetal's sources")
    parser.add_argument('--firmware', type=Path, help='directory with the gen80000 images (test_sha256 per image)')
    parser.add_argument('--pins', type=Path, help='firmware pins (default: <firmware>/../../../scripts/data/sm8750-gpu-inputs.json)')
    parser.add_argument('--macos', action='store_true', help='exercise the native macOS conditional paths')
    parser.add_argument('--out', type=Path, default=ROOT / 'build/host-tests')
    parser.add_argument('--skip', action='append', default=[], metavar='NAME', help='skip an individual test (repeatable)')
    parser.add_argument('names', nargs='*', help='run only these tests (e.g. test_status)')
    args = parser.parse_args()
    tests = sorted(TESTS.glob('test_*.c*'))
    known_names = {test.stem for test in tests}
    unknown_skips = sorted(set(args.skip) - known_names)
    if unknown_skips:
        parser.error('unknown tests to skip: ' + ', '.join(unknown_skips))
    unknown_names = sorted(set(args.names) - known_names)
    if unknown_names:
        parser.error('unknown tests: ' + ', '.join(unknown_names))
    runner = Runner(args)
    runner.kit_objects()
    chosen = []
    for test in tests:
        name = test.stem
        if args.names and name not in args.names:
            continue
        if name in args.skip:
            print(f'SKIP {name}: requested by --skip')
            runner.skipped.append(name)
            continue
        if name in KNOWN:
            sources, expected = KNOWN[name]
            sources = [ROOT / s for s in sources]
        else:
            sources, expected = discovered_sources(test, args.turnipmetal), None
        chosen.append((expected, (name, test, sources, runner.includes(test))))
    with ThreadPoolExecutor(min(4, os.cpu_count())) as pool:
        built = list(pool.map(lambda item: runner.build(*item[1]), chosen))
    for (expected, (name, *_)), (binary, error) in zip(chosen, built):
        if not binary:
            runner.failures.append(f'{name}: build failed\n{error[-3000:]}')
            print(f'FAIL {name}: build')
            continue
        if name != 'test_sha256':
            runner.check(name, binary, expected)
            continue
        runner.check(name, binary, 'PASS: 4 FIPS vectors; no firmware path supplied', label='test_sha256 (vectors)')
        if not args.firmware:
            print('SKIP test_sha256 gen80000 images: no --firmware')
            runner.skipped.append('test_sha256 firmware')
            continue
        pins_path = args.pins or args.firmware.resolve().parents[2] / 'scripts/data/sm8750-gpu-inputs.json'
        pins = json.loads(pins_path.read_text())['firmware']['files']
        for file, pin in pins.items():
            path = args.firmware / file
            if not path.is_file():
                runner.failures.append(f'test_sha256: {path} missing')
                continue
            runner.check(name, binary,
                         f'PASS: 4 FIPS vectors and the pinned GMU firmware ({pin["bytes"]} bytes) validated, 6 malformed/limit refusals',
                         [path, pin['sha256']], label=f'test_sha256 {file}')
    for failure in runner.failures:
        print('\n' + failure, file=sys.stderr)
    print(f'\n{runner.passed} passed, {len(runner.failures)} failed, {len(runner.skipped)} skipped')
    sys.exit(1 if runner.failures else 0)


if __name__ == '__main__':
    main()
