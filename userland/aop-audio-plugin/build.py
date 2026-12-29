#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build, sign and stage the CoreAudio HAL plug-in publishing AOP Audio-1 for native Hey Siri."""
import os
from pathlib import Path
import plistlib
import subprocess
import sys

SOURCE = Path(__file__).resolve().parent
PROJECT = SOURCE.parents[1]
sys.path.insert(0, str(PROJECT / 'tools'))
from project_identity import bundle as stamp_bundle

NAME = 'ErhaiAOPAudioPlugin'
BUNDLE = f'Library/Audio/Plug-Ins/HAL/{NAME}.driver'
FACTORY_UUID = '6A91D48E-3B7F-4D58-9E2C-1A84F702E311'
PLUGIN_TYPE_UUID = '443ABAB8-E7B3-491A-B985-BEB9187030DB'  # kAudioServerPlugInTypeUUID


def info_plist():
    info = {
        'AudioServerPlugIn_IOKitUserClients': ['IOAudio2DeviceUserClient', 'Sm8750AudioUserClient'],
        'CFBundleDevelopmentRegion': 'en',
        'CFBundleExecutable': NAME,
        'CFBundleIdentifier': 'org.erhai.audio.ErhaiAOPAudioPlugin',
        'CFBundleInfoDictionaryVersion': '6.0',
        'CFBundleName': NAME,
        'CFBundlePackageType': 'BNDL',
        'CFBundleSupportedPlatforms': ['MacOSX'],
        'CFPlugInFactories': {FACTORY_UUID: 'ErhaiAOPAudioPluginFactory'},
        'CFPlugInTypes': {PLUGIN_TYPE_UUID: [FACTORY_UUID]},
        'LSMinimumSystemVersion': '14.0',
    }
    return stamp_bundle(info, {'copyright': ''})


def build(work):
    sdk, cc, ld, signer = (os.environ[k] for k in ('SDK', 'CC', 'LD', 'SIGNER'))
    bundle = work / 'install' / BUNDLE
    (bundle / 'Contents/MacOS').mkdir(parents=True, exist_ok=True)
    (bundle / 'Contents/Info.plist').write_bytes(plistlib.dumps(info_plist()))
    obj = work / f'{NAME}.o'
    subprocess.run([cc, '-target', 'arm64e-apple-macos14.0', '-isysroot', sdk, '-fobjc-arc',
                    '-Wall', '-Wextra', '-Werror', '-O2', '-I', SOURCE,
                    '-c', SOURCE / f'{NAME}.m', '-o', obj], check=True)
    binary = bundle / 'Contents/MacOS' / NAME
    subprocess.run([ld, '-arch', 'arm64e', '-platform_version', 'macos', '14.0', '26.1', '-syslibroot', sdk, '-bundle',
                    '-o', binary, obj, '-framework', 'CoreAudio', '-framework', 'CoreFoundation',
                    '-framework', 'Foundation', '-framework', 'IOKit', '-lSystem', '-lobjc'], check=True)
    subprocess.run([signer, 'sign', '--config-file', '/dev/null', bundle], check=True)
    binary.chmod(0o755)


if __name__ == '__main__':
    build(Path(sys.argv[1]))
