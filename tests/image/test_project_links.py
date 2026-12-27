#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Host tests for the jobs image/project-links.sh keeps disabled in launchd's overrides, for the entries of Apple's Data
template it adds to the Data volume, and for the account an old installer kept out of SecureToken."""
from pathlib import Path
import plistlib
import shutil
import subprocess
import sys
import tempfile
import unittest

SCRIPT = Path(__file__).resolve().parents[2] / 'image/project-links.sh'

# launchd's domains: system, and gui/<uid> for each uid listed in $STATE/sessions (an account logged in).
LAUNCHCTL = r'''#!/bin/sh
printf '%s\n' "$*" >> "$STATE/calls"
session() { grep -qx "${1#gui/}" "$STATE/sessions"; }
case $1 in
print-disabled)
    case $2 in gui/*) session "$2" || exit 112 ;; esac
    printf 'disabled services = {\n'; sed 's/.*/\t"&" => disabled/' "$STATE/overrides"; printf '}\n' ;;
print) case $2 in gui/*/*) exit 113 ;; gui/*) session "$2" || exit 112 ;; *) exit 113 ;; esac ;;
esac
'''

# PlistBuddy's Print, Set and Add of a top-level boolean, on a real property list.
PLISTBUDDY = r'''import plistlib, sys
from pathlib import Path
command, path = sys.argv[2], Path(sys.argv[3])
verb, key, *value = command.split(' ', 1)[0], *command.split(' ', 1)[1].lstrip(':').split(' ')
data = plistlib.loads(path.read_bytes()) if path.exists() else {}
if verb == 'Print':
    if key not in data:
        sys.exit(1)
    print(str(data[key]).lower())
elif verb == 'Set' and key in data or verb == 'Add' and key not in data:
    data[key] = value[-1] == 'true'
    path.write_bytes(plistlib.dumps(data))
else:
    sys.exit(1)
'''


def run(listed, applied=None, overrides=(), uids=(), sessions=(), files=None):
    """launchctl calls, the record and the accounts' override files after one boot with the image listing LISTED."""
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        (tmp / 'state').mkdir()
        (tmp / 'state/overrides').write_text(''.join(f'{job}\n' for job in overrides))
        (tmp / 'state/sessions').write_text(''.join(f'{uid}\n' for uid in sessions))
        (tmp / 'db').mkdir()
        for uid, values in (files or {}).items():
            (tmp / f'db/disabled.{uid}.plist').write_bytes(plistlib.dumps(values))
        (tmp / 'launchctl').write_text(LAUNCHCTL)
        (tmp / 'plistbuddy.py').write_text(PLISTBUDDY)
        (tmp / 'plistbuddy').write_text(f'#!/bin/sh\nexec {sys.executable} {tmp / "plistbuddy.py"} "$@"\n')
        (tmp / 'defaults').write_text('#!/bin/sh\nprintf \'defaults %s\\n\' "$*" >> "$STATE/calls"\nexit 1\n')
        for tool in ('launchctl', 'plistbuddy', 'defaults'):
            (tmp / tool).chmod(0o755)
        (tmp / 'relocated').write_text('')
        for uid in uids:
            (tmp / 'Users' / str(uid)).mkdir(parents=True)
        (tmp / 'disabled-jobs').write_text(''.join(f'{job}\n' for job in listed))
        if applied is not None:
            (tmp / 'applied').write_text(''.join(f'{job}\n' for job in applied))
        text = SCRIPT.read_text()
        for old, new in [('/bin/launchctl', tmp / 'launchctl'), ('/usr/bin/defaults', tmp / 'defaults'),
                         ('/usr/libexec/PlistBuddy', tmp / 'plistbuddy'),
                         ('/private/var/db/com.apple.xpc.launchd', tmp / 'db'),
                         ('/opt/erhai/share/disabled-jobs', tmp / 'disabled-jobs'),
                         ('/private/etc/bluetool', tmp / 'bluetool'),
                         ('/private/var/db/.AppleSetupDone', tmp / 'relocated'),
                         ('/Library/Managed Preferences', tmp / 'managed'), ('/usr/bin/chflags uchg', 'chmod a-w'),
                         ('/private/var/db/erhai-disabled-jobs', tmp / 'applied'),
                         ('"$root"/usr/local/bin/* "$root"/Applications/* "$root/Library/Input Methods"/*', ''),
                         ('/Users/*', f'{tmp}/Users/*'), ('/usr/bin/stat -f %u', 'basename')]:
            assert str(old) in text, old
            text = text.replace(str(old), str(new))
        for tool in ('/usr/bin/grep', '/usr/bin/sed', '/usr/bin/tr', '/bin/cat', '/bin/mv'):
            text = text.replace(tool, shutil.which(Path(tool).name))
        subprocess.run(['sh', '-c', text, 'project-links', str(tmp / 'relocated')],
                       env={'PATH': '/usr/bin:/bin', 'STATE': str(tmp / 'state')}, capture_output=True)
        # What BlueTool looks for before it updates a serial flash this controller does not have.
        assert (tmp / 'bluetool/SkipBluetoothAutomaticFirmwareUpdate').exists()
        pages = plistlib.loads((tmp / 'managed/com.apple.SetupAssistant.managed.plist').read_bytes())
        assert pages == {'SkipSetupItems': ['All']}
        written = {int(f.name.split('.')[1]): plistlib.loads(f.read_bytes()) for f in (tmp / 'db').glob('disabled.*.plist')}
        return (tmp / 'state/calls').read_text().splitlines(), (tmp / 'applied').read_text().split(), written


class DisabledJobs(unittest.TestCase):
    def test_screen_sharing_offers_no_high_performance_mode(self):
        calls, _, _ = run([])
        self.assertIn('defaults write /Library/Preferences/com.apple.ScreenSharingServer hostSettings -dict-add '
                      'preventHighPerformanceConnections -bool true', calls)

    def test_airplay_mirrors_without_444(self):
        calls, _, _ = run([])
        self.assertIn('defaults write /Library/Preferences/com.apple.airplay senderSupports4k60444 -int 0', calls)

    def test_airplay_avoids_avconference_screen_mirroring(self):
        calls, _, _ = run([])
        self.assertIn('defaults write /Library/Preferences/com.apple.airplay AVConferenceBasedScreenMirroring -int 0',
                      calls)

    def test_airplay_uses_standard_videotoolbox_codec(self):
        calls, _, _ = run([])
        self.assertIn('defaults write /Library/Preferences/com.apple.coremedia '
                      'wirelessdisplay_encoder_codec_type -string avc1', calls)

    def test_a_job_the_list_no_longer_has_is_enabled(self):
        calls, record, _ = run(['a.job'], applied=['a.job', 'dropped.job'], overrides=['a.job', 'dropped.job'])
        self.assertIn('enable system/dropped.job', calls)
        self.assertNotIn('enable system/a.job', calls)
        self.assertEqual(record, ['a.job'])

    def test_jobs_disabled_by_others_stay_disabled(self):
        calls, _, _ = run(['a.job'], applied=['a.job'], overrides=['a.job', 'com.openssh.sshd'])
        self.assertFalse([c for c in calls if c.startswith('enable ')])

    def test_comments_are_not_jobs(self):
        calls, record, _ = run(['# why', 'a.job  # reason'])
        self.assertEqual([c for c in calls if c.startswith('disable ')], ['disable system/a.job'])
        self.assertEqual(record, ['a.job'])

    def test_gui_jobs_are_written_for_accounts_without_a_session(self):
        # At boot no account is logged in: launchd reads disabled.<uid>.plist when it creates the session.
        calls, record, written = run(['gui/a.agent'], applied=['gui/b.agent'], uids=[0, 501, 502],
                                     files={501: {'b.agent': True, 'user.choice': True}})
        self.assertEqual(written, {501: {'a.agent': True, 'b.agent': False, 'user.choice': True},
                                   502: {'a.agent': True, 'b.agent': False}})
        self.assertFalse([c for c in calls if c.split()[0] in ('enable', 'disable', 'bootout')])
        self.assertEqual(record, ['gui/a.agent'])

    def test_gui_jobs_also_go_to_a_running_session(self):
        calls, _, written = run(['gui/a.agent'], applied=['gui/b.agent'], uids=[501, 502], sessions=[502])
        self.assertEqual(written[502], {'a.agent': True, 'b.agent': False})
        self.assertIn('disable gui/502/a.agent', calls)
        self.assertIn('enable gui/502/b.agent', calls)
        self.assertNotIn('disable gui/501/a.agent', calls)

    def test_a_written_account_is_left_alone(self):
        calls, _, written = run(['gui/a.agent'], applied=['gui/a.agent'], uids=[501], files={501: {'a.agent': True}})
        self.assertEqual(written, {501: {'a.agent': True}})

    def test_first_boot_records_the_list(self):
        calls, record, _ = run(['a.job', 'b.job'], overrides=['a.job'])
        self.assertFalse([c for c in calls if c.startswith('enable ')])
        self.assertIn('disable system/b.job', calls)
        self.assertNotIn('disable system/a.job', calls)
        self.assertEqual(record, ['a.job', 'b.job'])



def boot(tmp, build):
    """One boot of the script on system BUILD, with TMP/template as the System volume's Data template, TMP/rootless.conf as
    its rootless.conf and TMP/data as the Data volume; returns what it printed."""
    text = SCRIPT.read_text()
    (tmp / 'sw_vers').write_text(f'#!/bin/sh\necho {build}\n')
    # ditto: a directory's contents merged into the target, or a file copied, with their metadata
    (tmp / 'ditto').write_text('#!/bin/sh\nif [ -d "$1" ]; then mkdir -p "$2" && cp -a "$1/." "$2"; else cp -a "$1" "$2"; fi\n')
    for tool in ('sw_vers', 'ditto'):
        (tmp / tool).chmod(0o755)
    for old, new in [('/bin/launchctl', 'true'), ('/usr/bin/defaults', 'true'), ('/usr/bin/sw_vers', tmp / 'sw_vers'),
                     ('/usr/bin/ditto', tmp / 'ditto'), ('/System/Library/Sandbox/rootless.conf', tmp / 'rootless.conf'),
                     ('/System/Library/Templates/Data', tmp / 'template'), ('/System/Volumes/Data', tmp / 'data'),
                     ('/private/var/db/erhai-data-template', tmp / 'stamp'), ('/usr/share/firmlinks', tmp / 'firmlinks'),
                     ('/opt/erhai/share/disabled-jobs', tmp / 'jobs'), ('/private/var/db/erhai-disabled-jobs', tmp / 'applied'),
                     ('"$root"/usr/local/bin/* "$root"/Applications/* "$root/Library/Input Methods"/*', '')]:
        assert str(old) in text, old
        text = text.replace(str(old), str(new))
    for tool in ('/usr/bin/grep', '/usr/bin/find', '/usr/bin/sort', '/usr/bin/readlink', '/usr/bin/sed', '/usr/bin/tr', '/bin/cat',
                 '/bin/cp', '/bin/mv', '/bin/mkdir', '/bin/ls', '/bin/rm', '/bin/ln'):
        text = text.replace(tool, shutil.which(Path(tool).name))
    (tmp / 'jobs').write_text('')
    (tmp / 'relocated').write_text('')
    return subprocess.run(['sh', '-c', text, 'project-links', str(tmp / 'relocated')], env={'PATH': '/usr/bin:/bin'},
                          capture_output=True, text=True).stdout


def tree(root, files):
    for name, text in files.items():
        path = root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        if text is None:
            path.mkdir()
        else:
            path.write_text(text)


# dscl on a directory with one file per account: its UID on the first line, an authentication authority on each other line.
DSCL = r'''#!/bin/sh
shift
case $1 in
-search) grep -lx "$4" "$ACCOUNTS"/* | while read -r f; do printf '%s\t\tUniqueID = (\n    %s\n)\n' "${f##*/}" "$4"; done ;;
-read) printf 'AuthenticationAuthority:'; sed '1d;s/^/ /' "$ACCOUNTS/${2##*/}" | tr -d '\n'; echo ;;
-delete) grep -vxF -e "$4" "$ACCOUNTS/${2##*/}" > "$ACCOUNTS.new"; mv "$ACCOUNTS.new" "$ACCOUNTS/${2##*/}" ;;
esac
'''
HASH, MARK = ';ShadowHash;HASHLIST:<SALTED-SHA512-PBKDF2>', ';DisabledTags;SecureToken'


def accounts_after_boot(accounts):
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        tree(tmp / 'accounts', {name: ''.join(f'{line}\n' for line in lines) for name, lines in accounts.items()})
        (tmp / 'dscl').write_text(DSCL)
        (tmp / 'dscl').chmod(0o755)
        text = SCRIPT.read_text()
        text = text[text.index("mark='"):text.index('bt=/Library')].replace('/usr/bin/dscl', str(tmp / 'dscl'))
        for tool in ('/usr/bin/sed', '/usr/bin/grep'):
            text = text.replace(tool, shutil.which(Path(tool).name))
        subprocess.run(['sh', '-uc', text], env={'PATH': '/usr/bin:/bin', 'ACCOUNTS': str(tmp / 'accounts')}, capture_output=True)
        return {f.name: f.read_text().splitlines() for f in (tmp / 'accounts').iterdir()}


class InstalledAccount(unittest.TestCase):
    def test_the_account_from_an_old_installation_loses_the_mark_and_keeps_its_password(self):
        after = accounts_after_boot({'owner': ['501', HASH, MARK], 'other': ['502', HASH, MARK]})
        self.assertEqual(after, {'owner': ['501', HASH], 'other': ['502', HASH, MARK]})

    def test_an_account_without_the_mark_is_left_alone(self):
        accounts = {'owner': ['501', HASH, ';SecureToken;'], 'other': ['502', HASH]}
        self.assertEqual(accounts_after_boot(accounts), accounts)


class Links(unittest.TestCase):
    def test_links_follow_the_list_and_a_program_that_is_gone_loses_its_own(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / 'root'
            keyboard, gone, mine = (root / 'Library/Input Methods' / name for name in ('Ours.app', 'Gone.app', 'Mine.app'))
            tree(root, {'opt/erhai/Applications/Ours.app/x': '', 'Library/Input Methods/Mine.app/x': 'the user\'s'})
            gone.symlink_to('/opt/erhai/Applications/Gone.app')
            (Path(tmp) / 'list').write_text('Library/Input Methods/Ours.app\topt/erhai/Applications/Ours.app\n')
            text = SCRIPT.read_text()
            for tool in ('/usr/bin/readlink', '/usr/bin/dirname', '/bin/mkdir', '/bin/ln', '/bin/rm'):
                text = text.replace(tool, shutil.which(Path(tool).name))
            subprocess.run(['sh', '-c', text, 'project-links', f'{tmp}/list', str(root)], check=True, capture_output=True)
            self.assertEqual(str(keyboard.readlink()), '/opt/erhai/Applications/Ours.app')
            self.assertFalse(gone.is_symlink())
            self.assertTrue((mine / 'x').is_file())


class DataTemplate(unittest.TestCase):
    def test_a_new_system_brings_apples_paths_and_only_adds_elsewhere(self):
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            template = tmp / 'template'
            # rootless.conf as macOS has it: no owner, Apple's installers alone; a service, or open (*)
            (tmp / 'rootless.conf').write_text(''.join(f'{owner}\t\t\t{template}/{path}\n' for owner, path in [
                ('', 'Library/Apple'), ('', 'System'), ('MobileAsset', 'System/Library/AssetsV2'), ('*', 'System/Library/Caches'),
                ('', 'Library/Preferences/SystemConfiguration/com.apple.Boot.plist'), ('', 'Applications/Safari.app'),
                ('SystemPolicyConfiguration', 'private/var/db/SystemPolicyConfiguration'), ('*', 'Users')]) +
                '# symlinks\n\t\t\t/etc\n')
            tree(template, {'Library/Apple/XProtect/changed': 'new', 'Library/Apple/XProtect/added': 'added',
                            'Library/Apple/Unchanged/file': 'same',
                            'System/Library/CoreServices/CoreTypes.bundle/Contents/Library/MobileDevices.bundle/icon': 'moved',
                            'System/Library/AssetsV2/asset': 'template asset', 'System/Library/Caches': None,
                            'Library/Preferences/SystemConfiguration/com.apple.Boot.plist': 'new boot',
                            'private/var/db/SystemPolicyConfiguration/gke': 'new gke', 'Library/New/a.plist': 'new',
                            'Library/Fonts/font': 'template font', 'Users/Shared/x': 'template'})
            (template / 'Applications').mkdir()
            (template / 'Applications/Safari.app').symlink_to('/System/Cryptexes/App/System/Applications/Safari.app')
            data = tmp / 'data'
            tree(data, {'Library/Apple/XProtect/changed': 'old', 'Library/Apple/Unchanged/file': 'same',
                        'Library/Apple/Gone/file': 'old only', 'Library/Apple/XProtect/gone': 'old only',
                        'System/Library/CoreServices/CoreTypes.bundle/Contents/Library/MobileDevices-0004.bundle/icon': 'old',
                        'System/Library/AssetsV2/downloaded': 'MobileAsset\'s', 'System/Library/Caches/cache': 'a cache',
                        'System/Library/Old/x': 'old only',
                        'Library/Preferences/SystemConfiguration/com.apple.Boot.plist': 'old boot',
                        'private/var/db/SystemPolicyConfiguration/gke': 'old gke',
                        'private/var/db/SystemPolicyConfiguration/SystemPolicy': 'syspolicyd\'s',
                        'Library/Fonts/font': 'the user\'s font', 'Library/Fonts/mine': 'the user\'s', 'Users/Shared': None})
            (data / 'Applications').mkdir()
            (data / 'Applications/Safari.app').symlink_to('/old/Safari.app')
            (tmp / 'firmlinks').write_text('/Applications\tApplications\n/Library\tLibrary\n/usr/local\tusr/local\n')
            printed = boot(tmp, '26C62')

            def text(path):
                return (data / path).read_text()
            # Apple's: what the template has, changed or new, and nothing it no longer has
            self.assertEqual(text('Library/Apple/XProtect/changed'), 'new')
            self.assertEqual(text('Library/Apple/XProtect/added'), 'added')
            self.assertEqual(text('Library/Apple/Unchanged/file'), 'same')
            self.assertFalse((data / 'Library/Apple/Gone').exists())
            self.assertFalse((data / 'Library/Apple/XProtect/gone').exists())
            core = 'System/Library/CoreServices/CoreTypes.bundle/Contents/Library'
            self.assertEqual(text(f'{core}/MobileDevices.bundle/icon'), 'moved')
            self.assertFalse((data / core / 'MobileDevices-0004.bundle').exists())
            self.assertFalse((data / 'System/Library/Old').exists())
            self.assertEqual(text('Library/Preferences/SystemConfiguration/com.apple.Boot.plist'), 'new boot')
            self.assertEqual(str((data / 'Applications/Safari.app').readlink()),
                             '/System/Cryptexes/App/System/Applications/Safari.app')
            # what rootless.conf leaves to a service or open, inside Apple's or not, and everything else: only added to
            self.assertEqual(text('System/Library/AssetsV2/downloaded'), 'MobileAsset\'s')
            self.assertEqual(text('System/Library/AssetsV2/asset'), 'template asset')
            self.assertEqual(text('System/Library/Caches/cache'), 'a cache')
            self.assertEqual(text('private/var/db/SystemPolicyConfiguration/gke'), 'old gke')
            self.assertEqual(text('private/var/db/SystemPolicyConfiguration/SystemPolicy'), 'syspolicyd\'s')
            self.assertEqual(text('Library/Fonts/font'), 'the user\'s font')
            self.assertEqual(text('Library/Fonts/mine'), 'the user\'s')
            self.assertEqual(text('Library/New/a.plist'), 'new')
            self.assertEqual(text('Users/Shared/x'), 'template')
            self.assertTrue((data / 'usr/local').is_dir())
            self.assertIn('added /Library/New\n', printed)
            self.assertNotIn('added /Library/New/a.plist', printed)
            self.assertEqual((tmp / 'stamp').read_text(), '26C62\n')
            # Once for each build: the same build again changes nothing, though the Data volume differs from the template now.
            (data / 'Library/Apple/XProtect/changed').write_text('changed again')
            (data / 'Library/New/a.plist').unlink()
            self.assertNotIn('project-links: added', boot(tmp, '26C62'))
            self.assertEqual(text('Library/Apple/XProtect/changed'), 'changed again')
            printed = boot(tmp, '26D1')
            self.assertEqual(text('Library/Apple/XProtect/changed'), 'new')
            self.assertIn('added /Library/New/a.plist', printed)

if __name__ == '__main__':
    unittest.main()
