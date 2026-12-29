# SPDX-License-Identifier: BSD-2-Clause-Patent
"""POSIX USB ACM transport, and the local backend for the installer on the tablet; Python standard library only."""
import base64
import binascii
from collections import deque
import glob
import grp
import gzip
import os
from pathlib import Path
import plistlib
import re
import select
import shlex
import shutil
import subprocess
import sys
import termios
import time
import tty
from xml.parsers.expat import ExpatError
import zlib

from sparse import write as sparse_write


RULE = '70-onepluspad-2pro-macos-installer.rules'
RULE_DIRS = ('/etc/udev/rules.d', '/usr/lib/udev/rules.d', '/lib/udev/rules.d')
RULE_HELP = (f'  sudo install -m 644 tools/installer/{RULE} /etc/udev/rules.d/\n'
             '  sudo udevadm control --reload')
ACCESS_HELP = 'This user cannot open the installer USB serial port. Install the udev rule once, then retry:\n' + RULE_HELP
MODEM_HELP = ('ModemManager is running and would type AT commands into the installer shell. Install the current\n'
              'udev rule, which keeps it away from the tablet, then retry:\n' + RULE_HELP)
# Raw bytes per transfer command. Each command starts a few processes on the tablet, about a second in all
# for a 200 MB payload at this size, and one piece still crosses a slow link well within the reply timeout.
CHUNK = 4 << 20
# How often a piece is asked for before the link counts as broken.
TRIES = 5


def quote(value):
    return shlex.quote(str(value))


def progress(verb, before, done, size):
    """One log line per tenth of a transfer."""
    if done * 10 // size > before * 10 // size:
        print(f'SERIAL {verb} {done * 100 // size}% ({done} of {size} bytes)', flush=True)


def intact(ask, size, what):
    """The SIZE bytes, at most CHUNK, that the command run by ASK() read on the tablet and piped into gzip and base64.
    gzip's CRC and the size show a reply that lost bytes on the way, and only that one is asked for again."""
    for _ in range(TRIES):
        encoded = ask()
        try:
            data = gzip.decompress(base64.b64decode(encoded))
            if len(data) == size:
                return data
            error = f'{len(data)} bytes instead of {size}'
        except (binascii.Error, EOFError, OSError, zlib.error) as damage:
            error = damage
        print(f'SERIAL {what}: damaged reply ({error})', flush=True)
    raise RuntimeError(f'{what} failed {TRIES} times: {error}')


def preflight():
    """Stop before booting the tablet when the serial port would be refused or disturbed on Linux."""
    if sys.platform != 'linux':
        return
    rules = [Path(d, RULE) for d in RULE_DIRS if Path(d, RULE).exists()]
    if modem_manager_running():
        if not any('ID_MM_DEVICE_IGNORE' in r.read_text() for r in rules):
            raise PermissionError(MODEM_HELP)
    if os.geteuid() == 0 or rules:
        return
    try:
        dialout = grp.getgrnam('dialout').gr_gid
    except KeyError:
        return
    if dialout not in os.getgroups():
        raise PermissionError(ACCESS_HELP)


def modem_manager_running():
    """True when a ModemManager process exists (it probes every new ACM port)."""
    for status in Path('/proc').glob('[0-9]*/comm'):
        try:
            if status.read_text().strip() == 'ModemManager':
                return True
        except OSError:
            continue
    return False


def usb_serial(tty):
    """USB serial number of the device behind a Linux tty, or None."""
    try:
        return Path('/sys/class/tty', tty, 'device', '..', 'serial').read_text().strip()
    except OSError:
        return None


def macos_serial_ports(serial):
    """Callouts whose nearest USB device reports the requested serial number."""
    hint = 'Select the installer serial port with --port'
    # Include USB subclasses when walking through hubs to the device owning each callout.
    command = ['/usr/sbin/ioreg', '-alir', '-c', 'IOUSBHostDevice']
    try:
        output = subprocess.check_output(command, stderr=subprocess.PIPE)
    except (OSError, subprocess.CalledProcessError) as error:
        detail = str(error)
        if isinstance(error, subprocess.CalledProcessError) and error.stderr:
            detail = error.stderr.decode(errors='replace').strip() or detail
        raise RuntimeError(f'ioreg: {detail}. {hint}') from None
    try:
        roots = plistlib.loads(output) if output else []
        if not isinstance(roots, list):
            raise plistlib.InvalidFileException('expected a list of USB devices')
    except (ExpatError, ValueError) as error:
        raise RuntimeError(f'ioreg: invalid plist ({error}). {hint}') from None

    ports = set()
    pending = [(root, None) for root in roots]
    while pending:
        entry, owner_serial = pending.pop()
        if 'IOUSBHostDevice' in entry['IOObjectInheritance']:
            owner_serial = entry.get('USB Serial Number')
        if owner_serial == serial and 'IOCalloutDevice' in entry:
            ports.add(entry['IOCalloutDevice'])
        pending.extend((child, owner_serial) for child in entry.get('IORegistryEntryChildren', ()))
    return ports


UDEV = Path('/run/udev/control')  # present while udevd runs: ports are offered once udev is done with them


def installer_ports(serial=None):
    """Ports the RAM installer of tablet `serial` may be on. Its gadget reports the tablet serial number
    (boot/installer/init), which leaves out other ACM devices, such as the macOS debug gadget that
    the trial boot brings up on the same tablet."""
    linux = [p for p in glob.glob('/dev/ttyACM*') if serial is None or usb_serial(Path(p).name) == serial]
    if linux and UDEV.exists():
        # udev makes a node's /dev/serial/by-id link after its rules have set the node's group and mode
        # (70-onepluspad-2pro-macos-installer.rules); before that the node is root's alone and opening it fails.
        done = {os.path.realpath(link) for link in glob.glob('/dev/serial/by-id/*')}
        linux = [p for p in linux if p in done]
    macos = glob.glob('/dev/cu.usbmodem*')
    if macos and serial is not None:
        matches = macos_serial_ports(serial)
        macos = [p for p in macos if p in matches]
    return linux + macos


class Serial:
    def __init__(self, path=None, timeout=120, serial=None):
        deadline = time.monotonic() + timeout
        while True:
            paths = [path] if path else installer_ports(serial)
            paths = [p for p in paths if Path(p).exists()]
            if len(paths) > 1:
                raise ValueError('Multiple serial devices; select one with --port')
            if paths:
                break
            if time.monotonic() >= deadline:
                raise TimeoutError('Installer USB serial did not appear')
            time.sleep(1)
        try:
            self.fd = os.open(paths[0], os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        except PermissionError:
            raise PermissionError(ACCESS_HELP) from None
        tty.setraw(self.fd)
        settings = termios.tcgetattr(self.fd)
        settings[4] = settings[5] = termios.B115200
        termios.tcsetattr(self.fd, termios.TCSANOW, settings)
        self.partial = b''
        self.lines = deque()
        self.sequence = 0

    def close(self):
        os.close(self.fd)

    def write(self, data, deadline):
        view = memoryview(data)
        while view:
            if not select.select([], [self.fd], [], max(0, deadline - time.monotonic()))[1]:
                raise TimeoutError('Serial write timed out')
            view = view[os.write(self.fd, view):]

    def line(self, deadline):
        while not self.lines:
            if not select.select([self.fd], [], [], max(0, deadline - time.monotonic()))[0]:
                raise TimeoutError('Serial response timed out')
            chunk = os.read(self.fd, 1 << 20)
            if not chunk:
                raise ConnectionError('Installer serial disconnected')
            *complete, self.partial = (self.partial + chunk).split(b'\n')
            self.lines.extend(complete)
        return self.lines.popleft().rstrip(b'\r')

    def run(self, command, timeout=180, label=None, data=None, quiet=False):
        """Run one shell command on the tablet. With data, the command prints READY and then reads the data from
        its standard input: nothing follows the command line until the shell has passed it on, as a shell may
        read ahead of the line it was asked for."""
        self.sequence += 1
        token = f'I{self.sequence}'
        if not quiet:
            print('SERIAL ' + (label or command), flush=True)
        deadline = time.monotonic() + timeout
        self.write((token + ' ' + command + '\n').encode(), deadline)
        output = bytearray()
        started = False
        while True:
            line = self.line(deadline)
            if line == f'BEGIN {token}'.encode():
                started = True
                continue
            if not started:
                continue
            if data is not None and line == b'READY':
                self.write(data, deadline)
                data = None
                continue
            if line.startswith(f'END {token} '.encode()):
                if int(line.split()[-1]):
                    raise RuntimeError(output.decode(errors='replace'))
                # Replies are text, but some carry logs, such as the last boot's console, with stray bytes.
                return output.decode(errors='replace').strip()
            output += line + b'\n'

    def download(self, remote, local):
        """Copy a tablet file or partition to the host in CHUNK pieces, one command each as in upload: a single reply for a
        whole partition is a stream of tens of seconds, and one byte lost in it costs all of it. The caller checks the
        whole file's digest on the tablet."""
        size = int(self.run(f'wc -c <{quote(remote)}', quiet=True))
        print(f'SERIAL download {remote} -> {local} ({size} bytes)', flush=True)
        with Path(local).open('xb') as stream:
            for start in range(0, size, CHUNK):
                # A sysfs file gives at most a page per read, so dd counts pages.
                command = (f'dd if={quote(remote)} bs=4096 skip={start // 4096} count={CHUNK // 4096} 2>/dev/null | '
                           'gzip | base64')
                done = stream.write(intact(lambda: self.run(command, quiet=True), min(CHUNK, size - start),
                                           f'Download of {remote} at byte {start}'))
                progress('download', start, start + done, size)
            stream.flush()
            os.fsync(stream.fileno())

    def upload(self, local, remote):
        """Stream a host file to the tablet in CHUNK pieces, each compressed and base64 encoded. One command per
        piece reads exactly the text sent after its READY (head -c), so there is one exchange per piece, not per
        line. The text has no spaces: should a reader stop early, what the shell reads of the rest as a command
        line has no command in it. The caller checks the whole file's digest on the tablet."""
        size = Path(local).stat().st_size
        print(f'SERIAL upload {local} -> {remote} ({size} bytes)', flush=True)
        self.run(f': > {quote(remote)}', quiet=True)
        sent = 0
        with Path(local).open('rb') as stream:
            while chunk := stream.read(CHUNK):
                text = base64.b64encode(gzip.compress(chunk, compresslevel=1, mtime=0)) + b'\n'
                self.run(f"printf 'READY\\n'; head -c {len(text)} | base64 -d | gunzip -c >> {quote(remote)}",
                         data=text, quiet=True)
                sent += len(chunk)
                progress('upload', sent - len(chunk), sent, size)

    def reboot_bootloader(self):
        # ACK before reboot; do not require a reply over a disappearing USB link.
        self.run('sync; (sleep 1; reboot-bootloader) >/dev/null 2>&1 &')


class Fastboot:
    def __init__(self, serial, executable='fastboot'):
        self.base = [executable, '-s', serial]

    def run(self, *args):
        command = [*self.base, *map(str, args)]
        print('HOST ' + shlex.join(command), flush=True)
        result = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                text=True, timeout=1800 if 'flash' in args else 120)
        # Print before raising: the bootloader's reason for a refusal is only in this output.
        print(result.stdout.strip(), flush=True)
        result.check_returncode()
        return result.stdout

    def variable(self, name):
        import re
        out = self.run('getvar', name)
        match = re.search(r'(?:^|\s)' + re.escape(name) + r':\s*(\S+)', out)
        if not match:
            raise RuntimeError('Missing fastboot variable ' + name)
        return match[1]

    def flash(self, name, path):
        self.run('-S', '256M', 'flash', name, path)


class LocalSerial:
    """The installer's own shell, for the installer running on the tablet: the commands the host sends over USB run
    here, and a transfer is a copy. ROOT prefixes the paths this side opens itself (tests give a scratch tree)."""

    def __init__(self, root='/'):
        self.root = Path(root)

    def path(self, name):
        return self.root / str(name).lstrip('/')

    def close(self):
        pass

    def run(self, command, timeout=600, label=None, data=None, quiet=False):
        if not quiet:
            print('LOCAL ' + (label or command), flush=True)
        result = subprocess.run(['sh', '-c', command], input=data, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                timeout=timeout)
        output = result.stdout
        if data is not None:
            output = output.removeprefix(b'READY\n')
        text = output.decode(errors='replace')
        if result.returncode:
            raise RuntimeError(text)
        return text.strip()

    def download(self, remote, local):
        print(f'LOCAL copy {remote} -> {local}', flush=True)
        with self.path(remote).open('rb') as src, Path(local).open('xb') as dst:
            shutil.copyfileobj(src, dst, 4 << 20)
            dst.flush()
            os.fsync(dst.fileno())

    def upload(self, local, remote):
        print(f'LOCAL copy {local} -> {remote}', flush=True)
        shutil.copyfile(local, self.path(remote))

    def reboot_bootloader(self):
        """Nothing to restart: the installer on the tablet writes every partition itself."""
        self.run('sync', quiet=True)


ABL_CMDLINE = '/run/erhai/abl-cmdline'


def cmdline_words(text):
    return dict(word.split('=', 1) for word in text.split() if '=' in word)


class LocalFastboot:
    """Fastboot's partition commands done by the installer on the tablet: flash writes the partition through the sparse
    writer and reads it back, erase discards it as the bootloader's erase unmaps it, and the variables come from ABL's
    identity arguments. Partitions are found by name in sysfs, which follows the table the kernel has read last."""

    def __init__(self, shell, disk):
        self.shell = shell
        self.disk = disk
        self.base = ['local']

    def run(self, *args):
        args = tuple(map(str, args))
        print('LOCAL fastboot ' + shlex.join(args), flush=True)
        if args[0] == 'getvar':
            return f'{args[1]}: {self.variable(args[1])}\n'
        if args[0] == 'erase':
            self.erase(args[1])
        elif 'flash' in args:
            self.flash(args[-2], args[-1])
        elif args[0] != 'reboot':   # the setup server restarts the tablet once the user has seen the result
            raise ValueError('Not available on the tablet: fastboot ' + args[0])
        return ''

    def words(self):
        """The bootloader's identity arguments, which the installer's init keeps from ABL's command line or, started
        by the boot menu, from the copy the menu puts in the device tree."""
        return cmdline_words(self.shell.path(ABL_CMDLINE).read_text())

    def variable(self, name):
        if name == 'current-slot':
            return self.active_slot()
        if name == 'serialno':
            words = self.words()
            return words.get('androidboot.serialno') or words['oplusboot.serialno']
        if name == 'is-userspace':
            return 'no'
        if name.startswith('partition-size:'):
            return hex(int(self.sysfs(name.split(':', 1)[1]).joinpath('size').read_text()) * 512)
        raise RuntimeError('Missing fastboot variable ' + name)

    def active_slot(self):
        """The slot whose boot partition has the A/B active attribute (bit 50) in its GPT entry: the one ABL boots. The
        bootloader's arguments do not say it when the boot menu started this environment."""
        active = []
        for slot in ('a', 'b'):
            uevent = self.sysfs('boot_' + slot).joinpath('uevent').read_text()
            node = re.search(r'^DEVNAME=(\S+)$', uevent, re.M)[1]
            number = re.search(r'^PARTN=(\d+)$', uevent, re.M)[1]
            info = self.shell.run(f'sgdisk -i {number} /dev/{re.sub(r"[0-9]+$", "", node)}')
            if int(re.search(r'Attribute flags: ([0-9A-Fa-f]{16})', info)[1], 16) >> 50 & 1:
                active.append(slot)
        if len(active) != 1:
            raise RuntimeError(f'Active boot slots: {active or "none"}')
        return active[0]

    def sysfs(self, name):
        for uevent in sorted(self.shell.path('/sys/class/block').glob('*/uevent')):
            if f'PARTNAME={name}\n' in uevent.read_text() + '\n':
                return uevent.parent
        raise ValueError(f'No partition named {name}')

    def device(self, name):
        node = re.search(r'^DEVNAME=(\S+)$', self.sysfs(name).joinpath('uevent').read_text(), re.M)[1]
        return '/dev/' + node

    def erase(self, name):
        self.shell.run('blockdev --setrw ' + self.disk)
        self.shell.run('blkdiscard ' + quote(self.device(name)))

    def flash(self, name, path):
        self.shell.run('blockdev --setrw ' + self.disk)
        device = self.device(name)
        print(f'LOCAL flash {name} ({device}): {sparse_write(path, self.shell.path(device))} bytes written and read back',
              flush=True)
