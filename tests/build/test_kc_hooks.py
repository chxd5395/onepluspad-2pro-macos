# SPDX-License-Identifier: BSD-2-Clause-Patent
"""The security hooks' type check (tools/build-support/kc/kc-hooks.py) on a made-up policy."""
import contextlib
import importlib.util
import io
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

TOOL = Path(__file__).resolve().parents[2] / 'tools/build-support/kc/kc-hooks.py'
sys.path.insert(0, str(TOOL.parent))
spec = importlib.util.spec_from_file_location('kc_hooks', TOOL)
kc_hooks = importlib.util.module_from_spec(spec)
spec.loader.exec_module(kc_hooks)

HOOKS = 24
HEADER = ''.join(f'typedef int mpo_h{i}_t(\n\tkauth_cred_t cred, /* a (comment) */\n\tstruct s{i} value\n\t);\n' for i in range(HOOKS)) + (
    'typedef void mpo_reserved_hook_t(void);\nstruct mac_policy_ops {\n' +
    ''.join(f'\tmpo_h{i}_t *mpo_h{i};\n' if i != 5 else '\tmpo_reserved_hook_t *mpo_reserved05;\n' for i in range(HOOKS)) + '\n};\n')
TABLE, CONF = 0x1000, 0x2000


def collection(changed=None):
    """An extension whose policy fills every hook; `changed` is signed with another type."""
    kinds = [kc_hooks.discriminator('FiP' + f'{len(str(i)) + 1}s{i}E') for i in range(HOOKS)]
    if changed is not None:
        kinds[changed] ^= 1
    sites = [(TABLE + 8 * i, 0, 0x9000, True, kind, False, 0) for i, kind in enumerate(kinds)] + [(CONF, 0, TABLE, False, 0, False, 0)]
    return mock.Mock(entries=['com.apple.kernel', 'org.example.policy'], chained_sites=lambda: sites,
                     macho=lambda name: {'segments': [{'name': '__DATA_CONST', 'va': TABLE, 'size': 0x2000}]})


class Hooks(unittest.TestCase):
    def check_types(self, kc):
        with tempfile.TemporaryDirectory() as work, mock.patch.object(kc_hooks.fileset_kc, 'Kernelcache', return_value=kc):
            header = Path(work, 'mac_policy.h')
            header.write_text(HEADER)
            out = io.StringIO()
            with mock.patch.object(sys, 'argv', ['kc-hooks.py', str(header), str(header)]), contextlib.redirect_stdout(out):
                kc_hooks.main()
            return out.getvalue()

    def test_matching_types_pass_and_uncalled_hooks_are_listed(self):
        self.assertEqual(self.check_types(collection()), 'org.example.policy: 24 security hooks; this kernel never calls 5\n')

    def test_a_changed_type_is_refused(self):
        with self.assertRaisesRegex(SystemExit, r'org\.example\.policy: hook 7 mpo_h7 is signed 0x[0-9a-f]{4}'):
            self.check_types(collection(changed=7))

    def test_encoding(self):
        self.assertEqual([kc_hooks.encoded(k) for k in ('void', 'const struct cs_blob *', 'struct vnode', 'vnode_t', 'user_addr_t')],
                         ['v', 'P', '5vnode', 'P', 'i'])


if __name__ == '__main__':
    unittest.main()
