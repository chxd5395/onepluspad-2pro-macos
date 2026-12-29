#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""tools/build --board-dir: a board outside this repository, without the tablet's touch controller, a keyboard cover, a pen,
a charge pump, a hall sensor or SDAM bytes of its own, configures and links only the drivers it lists."""
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import tomllib
import unittest

REPO = Path(__file__).resolve().parents[2]
ERHAI = REPO / 'boards/erhai'
ABSENT = {'touch', 'keyboard', 'keyboard.layout', 'stylus.charger', 'power.pump', 'rtc', 'reset', 'sleep'}
# How the tablet's no-Android image gets its device tree: this board says nothing.
DEVICE_TREE = re.compile(r'(?m)^device_tree = .*\n')
SDAM = re.compile(r'(?m)^(?:trace_sdam_offset|sdam_(?:offset|stage_offset|header_offset|header_value)) *=.*\n')
MANIFEST = '''
drivers = "../drivers"
firmware = "../firmware"
pins = "../pins"
modules = ["NativeUfs", "ErhaiBootMailbox", "Sm8750Dpu", "ErhaiButtons", "Sm8750Thermal", "Sm8750Policy", "Lamp"]
[group.lamp]
modules = ["Lamp"]
'''
PROBE = '''
import json, runpy, sys
from pathlib import Path
build = runpy.run_path(sys.argv[1] + '/tools/build')
board = build['board_files']()
build['boot_arguments'].__globals__['wifi_country'] = lambda output: 'CN'
hook = runpy.run_path(sys.argv[1] + '/tools/boot-hook.py')
print(json.dumps({
    'groups': build['driver_groups'](), 'keys': build['driver_versions'](),
    'kernel': build['kernel_version'](), 'stage0': build['stage0_version'](),
    'stage0 to bootloader': build['stage0_version'](build['stage0_bootloader_flags']()),
    'firmware': build['firmware_version'](True),
    'arguments': build['boot_arguments'](Path('/none'), True).split(),
    'device tree': build['boot_device_tree'](Path('/none'), Path('/none')), 'stage0 flags': build['stage0_bootloader_flags'](),
    'modules': runpy.run_path(sys.argv[1] + '/tools/build-support/collection.py')['MODULES'],
    'programs': [p for p in ('Applications/ErhaiCamera.app/Contents/Info.plist', 'usr/local/bin/erhai-torch', 'usr/local/bin/erhai-bench')
                 if runpy.run_path(sys.argv[1] + '/tools/build-support/desktop.py')['has_hardware'](p, board['MODULES'])],
    'identity': runpy.run_path(sys.argv[1] + '/tools/project_identity.py')['firmware']()['system-firmware-version'],
    'lamp': str(board['container_path'](board['DRIVERS'] / 'lamp/compile.py')), 'docker': board['docker_args'](),
    'boot chain': {k: hook['load_board_config'](board['TOML'])[k] for k in ('sdam_offset', 'sdam_stage_offset')}}))
'''


class BoardDirectory(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()
        self.board = self.root / 'board'
        for name in ('board', 'drivers/lamp', 'firmware', 'pins'):
            (self.root / name).mkdir(parents=True)
        # The tablet's parameters without the sections of what this board lacks.
        sections = re.split(r'(?m)^(?=\[)', (ERHAI / 'board.toml').read_text())
        (self.board / 'board.toml').write_text(''.join(
            DEVICE_TREE.sub('', SDAM.sub('', text)) for text in sections if text.partition(']')[0].strip('[') not in ABSENT))
        shutil.copy(ERHAI / 'gop.toml', self.board)
        shutil.copy(ERHAI / 'erhai.dts', self.board / 'example.dts')
        (self.board / 'modules.toml').write_text(MANIFEST)
        (self.root / 'drivers/lamp/compile.py').write_text('')
        shutil.copy(REPO / 'firmware/vendor/erhai/SecParti.cfg', self.root / 'firmware')
        for command in (['init', '-q'], ['add', '-A']):
            subprocess.run(['git', '-C', self.root, *command], check=True)

    def probe(self):
        result = subprocess.run([sys.executable, '-c', PROBE, REPO], env=dict(os.environ, BOARD_DIR=str(self.board)),
                                stdout=subprocess.PIPE, text=True, check=True)
        return json.loads(result.stdout.splitlines()[-1])

    def test_only_what_the_board_has(self):
        found = self.probe()
        self.assertEqual(found['modules'], tomllib.loads(MANIFEST)['modules'])
        self.assertEqual(found['groups'], ['storage', 'display', 'input', 'thermal', 'policy', 'lamp'])
        self.assertEqual(set(found['keys']), set(found['groups']))
        self.assertEqual(found['lamp'], '/board/drivers/lamp/compile.py')
        self.assertIn('BOARD_DIR=/board/board', found['docker'])
        arguments = dict(a.partition('=')[::2] for a in found['arguments'])
        self.assertEqual((arguments['sm8750-sleep-wake'], arguments['sm8750-policy-lid']), ('0x5', '0'))
        self.assertEqual(found['boot chain'], {'sdam_offset': 0, 'sdam_stage_offset': 0})
        self.assertIsNone(found['device tree'])
        for name in ('sm8750-rtc', 'sm8750-rtc-sdam-offset', 'erhai-reset-cause-sdam', 'erhai-panic-record', 'sm8750-sleep-hall-gpio',
                     'sm8750-sleep-kbd-gpio'):
            self.assertNotIn(name, arguments)

    def test_a_key_wakes_only_a_board_that_can_tell_an_open_cover(self):
        toml = self.board / 'board.toml'
        bare = toml.read_text()
        hall = 'hall_gpio = 97\nlid_enabled = true\n'
        for keys, wake in ((hall, 0x7), ('kbd_gpio = 96\n', 0x5), (hall + 'kbd_gpio = 96\n', 0x17)):
            toml.write_text(f'{bare}\n[sleep]\n{keys}')
            self.assertIn(f'sm8750-sleep-wake={wake:#x}', self.probe()['arguments'])

    def test_a_stage_0_that_resets_to_the_bootloader_is_another_one(self):
        found = self.probe()
        self.assertEqual(found['stage0 flags'], '-DSTAGE0_REBOOT_PPID=0x71u -DSTAGE0_REBOOT_OFFSET=0x48u '
                         '-DSTAGE0_REBOOT_SHIFT=0x1u -DSTAGE0_REBOOT_MODE=0x2u')
        self.assertNotEqual(found['stage0'], found['stage0 to bootloader'])

    def test_the_board_s_boot_arguments_replace_the_desktop_s(self):
        toml = self.board / 'board.toml'
        toml.write_text(toml.read_text().replace('[boot]\n', '[boot]\narguments = ["sm8750-sleep=0", "sm8750-dpu-panel=1"]\n'))
        arguments = self.probe()['arguments']
        self.assertEqual([a for a in arguments if a.startswith('sm8750-sleep=')], ['sm8750-sleep=0'])
        self.assertIn('sm8750-dpu-panel=1', arguments)

    def test_a_change_to_the_board_changes_its_keys(self):
        before = self.probe()
        (self.root / 'drivers/lamp/compile.py').write_text('# changed\n')
        (self.board / 'uefi.patch').write_text('')
        after = self.probe()
        self.assertNotEqual(before['keys'].pop('lamp'), after['keys'].pop('lamp'))
        self.assertEqual(before['keys'], after['keys'])
        self.assertNotEqual(before['firmware'], after['firmware'])
        toml = self.board / 'board.toml'
        toml.write_text(re.sub(r'(?m)^(product-name = )"[^"]*"', r'\1"Example"', toml.read_text()))
        self.assertNotEqual(self.probe()['keys']['display'], after['keys']['display'])

    def test_generated_headers_leave_the_sdam_alone(self):
        out = self.root / 'header.h'
        subprocess.run([sys.executable, REPO / 'drivers/soc/usb/host/board-header.py', self.board / 'board.toml', out], check=True)
        text = out.read_text()
        self.assertIn('traceSdamOffset = 0x0;', text)
        self.assertIn('forceGen1 = true;', text)
        omitted = self.root / 'omitted-board.toml'
        omitted.write_text(re.sub(r'(?m)^force_gen1\s*=.*\n', '', self.board.joinpath('board.toml').read_text()))
        subprocess.run([sys.executable, REPO / 'drivers/soc/usb/host/board-header.py', omitted, out], check=True)
        self.assertIn('forceGen1 = false;', out.read_text())
        bad = self.root / 'bad-board.toml'
        bad.write_text(re.sub(r'(?m)^force_gen1\s*=.*$', 'force_gen1 = "false"', self.board.joinpath('board.toml').read_text()))
        r = subprocess.run([sys.executable, REPO / 'drivers/soc/usb/host/board-header.py', bad, out], capture_output=True, text=True)
        self.assertNotEqual(r.returncode, 0)

    def test_the_desktop_is_the_board_s(self):
        toml = self.board / 'board.toml'
        toml.write_text(toml.read_text().replace('name = "onepluspad-2pro-macos"', 'name = "example-macos"'))
        found = self.probe()
        self.assertEqual(found['programs'], ['usr/local/bin/erhai-bench'])
        self.assertTrue(found['identity'].startswith('example-macos '))

    def test_the_option_wants_a_board_directory(self):
        command = [sys.executable, REPO / 'tools/build', '--board-dir']
        subprocess.run([*command, self.board, '--help'], check=True, stdout=subprocess.DEVNULL)
        refused = subprocess.run([*command, self.root / 'pins', '--help'], stderr=subprocess.PIPE, text=True)
        self.assertEqual(refused.returncode, 2)
        self.assertIn('no modules.toml', refused.stderr)


if __name__ == '__main__':
    unittest.main()
