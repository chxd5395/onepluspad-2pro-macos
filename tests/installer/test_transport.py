#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Exercise real host framing against a PTY and a command-recording executable."""
import base64
import contextlib
import io
import json
import os
from pathlib import Path
import plistlib
import pty
import select
import shlex
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import time
import tomllib
import unittest
import unittest.mock

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / 'tools/installer'))
from layout import names
import transport
from transport import Fastboot, Serial


def usb_device(serial, *ports, children=(), kind='IOUSBHostDevice'):
    entry = {'IOObjectClass': kind, 'IOObjectInheritance': ['IOUSBDevice', 'IOUSBHostDevice'],
             'IORegistryEntryChildren': list(children)}
    if kind != 'IOUSBHostDevice':
        entry['IOObjectInheritance'].append(kind)
    if serial is not None:
        entry['USB Serial Number'] = serial
    for port in ports:
        client = {'IOObjectInheritance': ['IOSerialBSDClient'], 'IOCalloutDevice': port}
        driver = {'IOObjectInheritance': ['AppleUSBACMData'], 'IORegistryEntryChildren': [client]}
        entry['IORegistryEntryChildren'].append(
            {'IOObjectInheritance': ['IOUSBHostInterface'], 'IORegistryEntryChildren': [driver]})
    return entry


class TransportTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        # Scratch files live under out/, which a clean checkout does not have.
        (REPO / 'out').mkdir(exist_ok=True)

    def test_serial_roundtrip_and_exit_status(self):
        master, slave = pty.openpty()
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source = root / 'input.bin'
            # Two and a half pieces: incompressible bytes, then a padded image's zeros and text.
            source.write_bytes(os.urandom(transport.CHUNK) + bytes(transport.CHUNK) + bytes(range(256)) * 8192)
            upload = root / 'upload.bin'
            output = root / 'output.bin'
            # The actual target server is POSIX shell; run it through bash so the
            # host checks framing, terminal echo and exit propagation unchanged.
            server = REPO / 'boot/installer/server'
            command = ['bash', str(server)]
            if sys.platform == 'darwin':
                # The RAM image puts every BusyBox applet in /bin. macOS splits
                # the same utilities between /bin and /usr/bin.
                command = ['bash', '-c', server.read_text().replace('PATH=/bin ', 'PATH=/bin:/usr/bin ')]
            process = subprocess.Popen(command,
                                       stdin=master, stdout=master, stderr=master,
                                       start_new_session=True)
            try:
                log = io.StringIO()
                with contextlib.redirect_stdout(log):
                    serial = Serial(os.ttyname(slave))
                    self.assertEqual(serial.run("printf 'first\\nsecond\\n'"), 'first\nsecond')
                    self.assertEqual(serial.run("printf 'log \\356 byte'"), 'log \ufffd byte')
                    before = serial.sequence
                    serial.upload(source, str(upload))
                    # One command clears the target, then one per piece; the line is framed again right after.
                    self.assertEqual(serial.sequence - before, 1 + 3)
                    self.assertEqual(upload.read_bytes(), source.read_bytes())
                    self.assertEqual(serial.run('echo after'), 'after')
                    before = serial.sequence
                    serial.download(str(upload), output)
                    # One command for the size, then one per piece.
                    self.assertEqual(serial.sequence - before, 1 + 3)
                    self.assertEqual(source.read_bytes(), output.read_bytes())
                    # The line loses a newline of the first piece, which base64 does not need, a character of the second
                    # and half of the third: the last two are asked for again.
                    damage = {1: lambda t: t.replace('\n', '', 1), 2: lambda t: t[:500] + t[501:], 4: lambda t: t[:len(t) // 2]}
                    skips = []

                    def lossy(command, run=serial.run, **options):
                        reply = run(command, **options)
                        if not command.startswith('dd '):
                            return reply
                        skips.append(int(command.partition(' skip=')[2].split()[0]))
                        return damage.get(len(skips), lambda t: t)(reply)
                    with unittest.mock.patch.object(serial, 'run', lossy):
                        serial.download(str(upload), root / 'again.bin')
                        self.assertEqual(source.read_bytes(), (root / 'again.bin').read_bytes())
                        self.assertEqual(skips, [0, 1024, 1024, 2048, 2048])
                        damage.update(dict.fromkeys(range(6, 99), lambda t: t[:-9]))
                        with self.assertRaisesRegex(RuntimeError, f'Download of .* at byte 0 failed {transport.TRIES} times'):
                            serial.download(str(upload), root / 'broken.bin')
                    with self.assertRaises(RuntimeError):
                        serial.run('exit 7')
                    with self.assertRaisesRegex(RuntimeError, 'missing'):
                        serial.download(str(root / 'missing'), root / 'missing.out')
                    serial.close()
                # The log names the transfer once and then reports progress only.
                uploads = [line for line in log.getvalue().splitlines() if line.startswith('SERIAL upload')]
                self.assertEqual(uploads[0], f'SERIAL upload {source} -> {upload} ({source.stat().st_size} bytes)')
                self.assertEqual([line.split()[2] for line in uploads[1:]], ['40%', '80%', '100%'])
            finally:
                process.terminate()
                process.wait(timeout=5)
                os.close(master)
                os.close(slave)

    def test_installer_port_is_chosen_by_tablet_serial(self):
        # The trial boot's macOS debug gadget adds ACM ports with its own serial number next to the installer's.
        ports = {'/dev/ttyACM0': 'ERHAIDBG', '/dev/ttyACM1': 'ERHAIDBG', '/dev/ttyACM2': '28330443'}
        with unittest.mock.patch.object(transport.glob, 'glob', lambda p: sorted(ports) if 'ttyACM' in p else []), \
                unittest.mock.patch.object(transport, 'UDEV', Path('/nonexistent/udev')), \
                unittest.mock.patch.object(transport, 'usb_serial', lambda tty: ports['/dev/' + tty]):
            self.assertEqual(transport.installer_ports('28330443'), ['/dev/ttyACM2'])
            self.assertEqual(transport.installer_ports(None), sorted(ports))

    def test_installer_port_waits_for_udev(self):
        # 12-10: a freshly booted RAM installer's node was opened before udev had given it the plugdev group (EACCES).
        # With udevd running, a node counts once its /dev/serial/by-id link exists, which udev makes after the rules.
        links = {'/dev/serial/by-id/usb-Linux_USB_gadget_Erhai_RAM_installer_28330443-if00': '/dev/ttyACM2'}
        found = {'/dev/ttyACM*': ['/dev/ttyACM2'], '/dev/serial/by-id/*': []}
        with tempfile.TemporaryDirectory() as tmp, \
                unittest.mock.patch.object(transport, 'UDEV', Path(tmp)), \
                unittest.mock.patch.object(transport.glob, 'glob', lambda p: found.get(p, [])), \
                unittest.mock.patch.object(transport.os.path, 'realpath', lambda p: links.get(p, p)), \
                unittest.mock.patch.object(transport, 'usb_serial', lambda tty: '28330443'):
            self.assertEqual(transport.installer_ports('28330443'), [])
            found['/dev/serial/by-id/*'] = sorted(links)
            self.assertEqual(transport.installer_ports('28330443'), ['/dev/ttyACM2'])

    def test_macos_installer_port_is_chosen_by_usb_device_serial(self):
        ram = '/dev/cu.usbmodemdecafbad1'
        other = '/dev/cu.usbmodemdecafbad11'
        serialless = '/dev/cu.usbmodemfeedface1'
        debug = [f'/dev/cu.usbmodemERHAIDBG{i}' for i in (1, 3, 5)]
        ports = [*debug, ram, other, serialless]
        registry = plistlib.dumps([
            usb_device('ERHAIDBG', *debug),
            # A downstream device must override the upstream hub's serial, even when it has none.
            usb_device('feedface', children=(
                usb_device('decafbad', ram, kind='FixtureUSBHostDevice'),
                usb_device(None, serialless, kind='FixtureUSBHostDevice'),
            )),
            usb_device('decafbad1', other),
        ])
        with unittest.mock.patch.object(transport.glob, 'glob', lambda p: ports if 'usbmodem' in p else []), \
                unittest.mock.patch.object(transport.subprocess, 'check_output', return_value=registry) as ioreg:
            self.assertEqual(transport.installer_ports(None), ports)
            ioreg.assert_not_called()
            self.assertEqual(transport.installer_ports('decafbad'), [ram])
            self.assertEqual(transport.installer_ports('decafbad1'), [other])
            self.assertEqual(transport.installer_ports('feedface'), [])
            self.assertEqual(transport.installer_ports('missing'), [])
            ioreg.reset_mock()
            self.assertEqual(transport.installer_ports(), ports)
            ioreg.assert_not_called()

    def test_macos_registry_errors_explain_the_port_override(self):
        with unittest.mock.patch.object(transport.glob, 'glob',
                                        lambda p: ['/dev/cu.usbmodemfixture1'] if 'usbmodem' in p else []), \
                unittest.mock.patch.object(transport.subprocess, 'check_output') as ioreg:
            ioreg.return_value = b''
            self.assertEqual(transport.installer_ports('fixture'), [])
            for data in (b'not a plist', b'<?xml version="1.0"?><plist><array>', plistlib.dumps({})):
                with self.subTest(data=data):
                    ioreg.return_value = data
                    with self.assertRaisesRegex(RuntimeError, r'ioreg: invalid plist.*--port'):
                        transport.installer_ports('fixture')
            for error, detail in ((subprocess.CalledProcessError(1, 'ioreg', output=b'', stderr=b'access denied'),
                                   'access denied'), (OSError('launch failed'), 'launch failed')):
                with self.subTest(error=error):
                    ioreg.side_effect = error
                    with self.assertRaisesRegex(RuntimeError, f'ioreg: {detail}.*--port'):
                        transport.installer_ports('fixture')

    def test_macos_serial_waits_past_debug_ports_for_the_ram_installer(self):
        ram = '/dev/cu.usbmodemdecafbad1'
        debug = [f'/dev/cu.usbmodemERHAIDBG{i}' for i in (1, 3, 5)]
        ports = iter([debug, [*debug, ram]])
        debug_device = usb_device('ERHAIDBG', *debug)
        registries = [plistlib.dumps([debug_device]), plistlib.dumps([debug_device, usb_device('decafbad', ram)])]
        with unittest.mock.patch.object(transport.glob, 'glob', lambda p: next(ports) if 'usbmodem' in p else []), \
                unittest.mock.patch.object(transport.subprocess, 'check_output', side_effect=registries), \
                unittest.mock.patch.object(transport.Path, 'exists', return_value=True), \
                unittest.mock.patch.object(transport.time, 'sleep') as sleep, \
                unittest.mock.patch.object(transport.os, 'open', return_value=42) as open_port, \
                unittest.mock.patch.object(transport.tty, 'setraw'), \
                unittest.mock.patch.object(transport.termios, 'tcgetattr', return_value=[0] * 7), \
                unittest.mock.patch.object(transport.termios, 'tcsetattr'):
            Serial(serial='decafbad')
            sleep.assert_called_once_with(1)
            open_port.assert_called_once_with(ram, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)

    def test_fastboot_executable_records_exact_argv(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            fake = root / 'fake-fastboot'
            log = root / 'commands.jsonl'
            fake.write_text('#!' + sys.executable + '\nimport sys,json\n'
                            'with open(' + repr(str(log)) + ', "a") as out: out.write(json.dumps(sys.argv[1:])+"\\n")\n'
                            'print("(bootloader) current-slot: a\\nOKAY")\n')
            fake.chmod(0o755)
            fb = Fastboot('FIXTURE', str(fake))
            with contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(fb.variable('current-slot'), 'a')
                fb.flash('macos', root / 'disk image.sparse')
            commands = [json.loads(line) for line in log.read_text().splitlines()]
            self.assertEqual(commands, [['-s', 'FIXTURE', 'getvar', 'current-slot'],
                              ['-s', 'FIXTURE', '-S', '256M', 'flash', 'macos', str(root / 'disk image.sparse')]])

    def test_init_finds_the_disk_whatever_name_it_got(self):
        init = (REPO / 'boot/installer/init').read_text()
        init = init[init.index('has_partitions() {'):init.index('# Only an explicit write transaction')]
        board = tomllib.loads((REPO / 'boards/erhai/board.toml').read_text())['installer']
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / 'dev/disk/by-partlabel').mkdir(parents=True)
            (root / 'udc/a600000.usb').mkdir(parents=True)

            def disk(unit, name, *partitions, at='', size=8):
                """The SCSI disk UNIT as its probe leaves it, NAME, there from the start or after the AT-th wait."""
                (root / 'scsi' / unit).mkdir(parents=True)
                (root / 'scsi' / unit / 'type').write_text('0\n')
                (root / at / 'scsi' / unit / 'block' / name).mkdir(parents=True)
                (root / at / 'scsi' / unit / 'block' / name / 'size').write_text(f'{size}\n')
                for number, label in ((None, None), *partitions):
                    node = root / at / 'block' / f'{name}{number or ""}'
                    node.mkdir(parents=True)
                    (node / 'uevent').write_text(f'DEVNAME={node.name}\n' + (
                        f'PARTN={number}\nPARTNAME={label}\n' if number else 'DEVTYPE=disk\n'))
            # A small unit of the UFS and a USB disk answered first; the one with the boot partitions is still being probed, and
            # after it another with a partition that no model has to have.
            disk('0:0:0:1', 'sda', (1, 'ALIGN_TO_128K_1'))
            disk('1:0:0:0', 'sdb', (1, 'Ventoy'))
            disk('1:0:0:1', 'card', size=0)
            disk('0:0:0:0', 'sdc', (2, 'persist'), (14, 'super'), (15, 'userdata'), (16, 'macos_esp'))
            disk('0:0:0:4', 'late', (12, 'boot_a'), (20, 'init_boot_a'), (30, 'vendor_boot_a'), at='1')
            disk('0:0:0:3', 'later', (4, 'engineering_cdt_a'), at='2')
            (root / 'scsi/0:0:0:49488').mkdir()   # a well-known unit: no disk
            (root / 'scsi/0:0:0:49488/type').write_text('30\n')
            script = (f'n=0; sleep() {{ n=$((n + 1)); cp -r {shlex.quote(directory)}/$n/. {shlex.quote(directory)}/; }}\n'
                      'blockdev() { [ "$2" != /dev/card ]; }\n' + names() + f'DISK={root}{board["disk"]}\n' +
                      init.replace('/sys/class/block', f'{root}/block').replace('/sys/class/udc', f'{root}/udc')
                      .replace('/sys/bus/scsi/devices', f'{root}/scsi')
                      .replace(' /dev/disk', f' {root}/dev/disk').replace('"/dev/disk', f'"{root}/dev/disk'))
            subprocess.run(['sh', '-c', script], check=True)
            self.assertEqual(os.readlink(f'{root}{board["disk"]}'), '/dev/sdc')
            self.assertEqual(os.readlink(f'{root}{board["disk"]}16'), '/dev/sdc16')
            self.assertEqual({p.name: os.readlink(p) for p in (root / 'dev/disk/by-partlabel').glob('*_a')},
                             {'boot_a': '/dev/late12', 'init_boot_a': '/dev/late20', 'vendor_boot_a': '/dev/late30',
                              'engineering_cdt_a': '/dev/later4'})

    def test_init_keeps_pid1_alive_across_tty_hangup(self):
        init_src = (REPO / 'boot/installer/init').read_text()
        gadget_start = init_src.index('g=/sys/kernel/config/usb_gadget/erhai-installer')
        tail = init_src[gadget_start:]
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            fake_bin = root / 'bin'
            fake_bin.mkdir()
            gadget = root / 'config/usb_gadget/erhai-installer'
            (gadget / 'functions').mkdir(parents=True)
            (root / 'udc/a600000.usb').mkdir(parents=True)
            cmdline = root / 'cmdline'
            cmdline.write_text('androidboot.serialno=FIXTURE\n')
            stty_log = root / 'stty.log'

            real_stty = shutil.which('stty')
            self.assertIsNotNone(real_stty)
            (fake_bin / 'stty').write_text(
                f'#!/bin/sh\nprintf "%s %s\\n" "$PPID" "$*" >>{shlex.quote(str(stty_log))}\n'
                f'exec {shlex.quote(real_stty)} "$@"\n'
            )
            (fake_bin / 'stty').chmod(0o755)
            server_text = (REPO / 'boot/installer/server').read_text()
            if sys.platform == 'darwin':
                server_text = server_text.replace('PATH=/bin ', 'PATH=/bin:/usr/bin ')
            fake_server = fake_bin / 'installer-server'
            fake_server.write_text(server_text)
            fake_server.chmod(0o755)

            partner = root / 'port0-partner'
            partner.mkdir()
            m1, s1 = pty.openpty()
            m2, s2 = pty.openpty()
            tty_node = root / 'ttyGS0'
            os.symlink(os.ttyname(s1), tty_node)

            harness = (
                f'export PATH={shlex.quote(str(fake_bin))}:/usr/bin:/bin\n'
                'USB_VENDOR=0x1d6b\n'
                'USB_PRODUCT=0x0104\n'
                + tail.replace('/sys/kernel/config/usb_gadget/erhai-installer', str(gadget))
                      .replace('/sys/class/udc/*', f'{root}/udc/*')
                      .replace('/sys/class/typec/port0-partner', str(partner))
                      .replace('/run/erhai/abl-cmdline', str(cmdline))
                      .replace('/dev/ttyGS0', str(tty_node))
            )
            script = root / 'run-init.sh'
            script.write_text(harness)

            def read_until(fd, needle, timeout=5.0):
                buf = b''
                deadline = time.monotonic() + timeout
                while needle not in buf:
                    rem = deadline - time.monotonic()
                    if rem <= 0:
                        self.fail(f'timed out waiting for {needle!r}; got {buf!r}')
                    if not select.select([fd], [], [], rem)[0]:
                        self.fail(f'timed out waiting for {needle!r}; got {buf!r}')
                    chunk = os.read(fd, 4096)
                    if not chunk:
                        self.fail(f'unexpected EOF waiting for {needle!r}; got {buf!r}')
                    buf += chunk
                return buf

            proc = subprocess.Popen(['sh', str(script)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
            try:
                os.write(m1, b'I1 echo first\n')
                first = read_until(m1, b'END I1 0')
                self.assertIn(b'BEGIN I1\nfirst\n', first)

                # Swap ttyGS0 to the second PTY, then hang up the first PTY (real EOF).
                tmp_link = root / 'ttyGS0.next'
                os.symlink(os.ttyname(s2), tmp_link)
                os.replace(tmp_link, tty_node)
                os.close(m1)
                m1 = None
                os.close(s1)
                s1 = None

                os.write(m2, b'I2 echo second\n')
                second = read_until(m2, b'END I2 0')
                self.assertIn(b'BEGIN I2\nsecond\n', second)
                self.assertIsNone(proc.poll(), 'init shell exited on server EOF instead of staying PID 1')
            finally:
                proc.terminate()
                try:
                    _, stderr = proc.communicate(timeout=5)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    _, stderr = proc.communicate()
                for fd in (m1, s1, m2, s2):
                    if fd is not None:
                        os.close(fd)

            self.assertEqual(proc.returncode, -signal.SIGTERM)
            self.assertEqual(stderr, '')
            self.assertEqual((gadget / 'UDC').read_text().strip(), 'a600000.usb')
            stty_entries = stty_log.read_text().splitlines()
            self.assertEqual(stty_entries, [f'{proc.pid} raw -echo', f'{proc.pid} raw -echo'])


if __name__ == '__main__':
    unittest.main()
