#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build, sign and stage the on-screen keyboard, the program that decides between it and the system's, and their LaunchAgents."""
import os
from pathlib import Path
import plistlib
import shutil
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tools'))
from project_identity import bundle as stamp_bundle

# The system takes only an identifier with .inputmethod. in it for an input method's.
IDENTIFIER = 'org.erhai.inputmethod.touchkeyboard'
NAME = 'ErhaiTouchKeyboard'
APP = f'Library/Input Methods/{NAME}.app'
TITLE = {'en': 'On-Screen Keyboard', 'zh-Hans': '屏幕键盘'}


def build(work):
    source = Path(__file__).resolve().parent
    root = work / 'install'
    sdk, cc, ld, signer = (os.environ[k] for k in ('SDK', 'CC', 'LD', 'SIGNER'))

    def link(program, target, *frameworks):
        obj = work / f'{program}.o'
        target.parent.mkdir(parents=True, exist_ok=True)
        subprocess.run([cc, '-target', 'arm64e-apple-macos14.0', '-isysroot', sdk, '-Wall', '-Wextra', '-Werror', '-O2',
                        '-fobjc-arc', '-fblocks', '-I', source.parents[1] / 'drivers/common/include',
                        f'-DTOUCH_KEYBOARD_ID="{IDENTIFIER}"', f'-DTOUCH_KEYBOARD_PRODUCT="{NAME}"', f'-DTOUCH_KEYBOARD_APP="/{APP}"',
                        '-c', source / f'{program}.m', '-o', obj], check=True)
        subprocess.run([ld, '-arch', 'arm64e', '-platform_version', 'macos', '14.0', '26.1', '-syslibroot', sdk, '-o', target, obj,
                        f'-F{sdk}/System/Library/PrivateFrameworks', *(v for f in ('Carbon', 'CoreFoundation', 'CoreGraphics', 'Foundation', 'IOKit', *frameworks)
                          for v in ('-framework', f)), '-lobjc', '-lSystem'], check=True)
        target.chmod(0o755)

    def sign(target, entitlements, *options):
        rights = work / f'{target.name}.entitlements.plist'
        rights.write_bytes(plistlib.dumps(dict.fromkeys(entitlements, True)))
        subprocess.run([signer, 'sign', '--config-file', '/dev/null', *options, '--entitlements-xml-file', rights, target], check=True)

    agent = root / 'usr/local/libexec/erhai-osk'
    link('erhai-osk', agent)
    sign(agent, ['com.apple.private.accessibility.visuals'], '--binary-identifier', 'org.erhai.osk')
    agents = root / 'Library/LaunchAgents'
    agents.mkdir(parents=True, exist_ok=True)
    for launch in source.glob('*.plist'):
        shutil.copyfile(launch, agents / launch.name)
        (agents / launch.name).chmod(0o644)

    app = root / APP
    shutil.rmtree(app, ignore_errors=True)
    link('TouchKeyboard', app / 'Contents/MacOS' / NAME, 'AppKit', 'InputMethodKit', 'QuartzCore', 'SkyLight')
    info = dict(CFBundleDevelopmentRegion='en', CFBundleDisplayName=TITLE['en'], CFBundleExecutable=NAME, CFBundleIdentifier=IDENTIFIER,
                CFBundleName=TITLE['en'], CFBundlePackageType='APPL', LSMinimumSystemVersion='14.0', LSUIElement=True,
                InputMethodType='palette', ComponentInvisibleInSystemUI=True, InputMethodConnectionName=f'{IDENTIFIER}_Connection',
                InputMethodServerControllerClass='TouchKeyboardController', tsInputMethodCharacterRepertoireKey=['Latn'])
    stamp_bundle(info, {'copyright': ''})
    (app / 'Contents/Info.plist').write_bytes(plistlib.dumps(info))
    for language, title in TITLE.items():
        strings = app / f'Contents/Resources/{language}.lproj/InfoPlist.strings'
        strings.parent.mkdir(parents=True)
        strings.write_bytes(plistlib.dumps({'CFBundleDisplayName': title, 'CFBundleName': title}))
    sign(app, ['com.apple.developer.hid.virtual.device', 'com.apple.private.SkyLight.accessibility.ui'])


if __name__ == '__main__':
    build(Path(sys.argv[1]))
