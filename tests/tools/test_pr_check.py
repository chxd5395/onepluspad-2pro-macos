#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Tests for tools/pr-check."""
import hashlib
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

REPO = Path(__file__).resolve().parents[2]
PR_CHECK = REPO / 'tools/pr-check'

COMPLETE_PLAN = """## 1. What is the gap, and is it worth closing?
Users lose native extended BLE advertising because bluetoothd disables BT-spec sets.

## 2. Where does the gap begin?
Stock bluetoothd caches LEHardwareModel before 0xfc79 and the shim reports BCM4355.

## 3. What is the least mechanism needed?
Update boot-args and chip ID in ErhaiBtHciShim.h instead of emulating VSCs.

## 4. How do we know it works?
Host unit test for the shim plus live bluetoothd log confirming native 0x2035..0x203d.
"""

CHINESE_PLAN = """### 差异是什么、值不值得
用户态控制更新在并发调用下可能出现状态乱序。

### 差异从哪里开始
IOUserClient 默认读锁允许并发进入控制更新路径。

### 最少要多少
只串行化控制状态与传输更新，不在锁内发 Mach 消息。

### 怎么知道成了
主机单元测试覆盖状态快照与端口交换顺序。
"""

MISSING_Q3_PLAN = """## 1. Gap
Users lose hardware feature X.

## 2. Origin
The register is never programmed in driver Y.

## 4. Verification
Host test verifies the register sequence.
"""

EMPTY_Q2_PLAN = """## 1. Gap
Users lose hardware feature X.

## 2. Origin
<!-- fill later -->

## 3. Least mechanism
Write the missing register once in init.

## 4. Verification
Host test checks the register write.
"""


def run_git(repo, *args):
    subprocess.run(['git', '-C', repo, *args], check=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)


def init_sample_repo(tmp):
    repo = Path(tmp)
    repo.mkdir(exist_ok=True)
    run_git(repo, 'init', '-q', '-b', 'main')
    run_git(repo, 'config', 'user.name', 'Test User')
    run_git(repo, 'config', 'user.email', 'test@example.invalid')
    (repo / '.github').mkdir()
    (repo / 'docs').mkdir()
    shutil.copy2(REPO / 'CONTRIBUTING.en.md', repo / 'CONTRIBUTING.en.md')
    shutil.copy2(REPO / 'docs/contributing-examples.en.md', repo / 'docs/contributing-examples.en.md')
    shutil.copy2(REPO / '.github/pull_request_template.md', repo / '.github/pull_request_template.md')
    shutil.copy2(REPO / '.github/review-prompt.md', repo / '.github/review-prompt.md')
    (repo / 'pins').mkdir()
    (repo / 'pins/empty.toml').write_text('# SPDX-License-Identifier: BSD-2-Clause-Patent\n', encoding='utf-8')
    run_git(repo, 'add', '.')
    run_git(repo, 'commit', '-q', '-m', 'base: initial fixture')
    return repo


def make_pr_body(design_line):
    prefix = f'{design_line}\n\n' if design_line is not None else ''
    return (prefix +
            '## 现象与根因 / Symptom and root cause\n\nObserved gap and root cause.\n\n'
            '## 改动 / Change\n\nMinimal change at the origin layer.\n\n'
            '## 自审 / Self-review\n\nACCEPT in a fresh session.\n\n'
            '## 验证 / Validation\n\nUnit tests pass.\n\n'
            '## AI 协助 / AI assistance\n\nnone\n\n'
            '## 来源与许可 / Sources and licensing\n\nnone\n')


class PrCheckTests(unittest.TestCase):
    def run_check(self, cwd, *args, env=None):
        return subprocess.run([sys.executable, str(PR_CHECK), *args], cwd=cwd, env=env,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)

    def test_plan_passes_when_four_questions_answered(self):
        with tempfile.TemporaryDirectory() as tmp:
            for name, text in (('en.md', COMPLETE_PLAN), ('zh.md', CHINESE_PLAN)):
                plan = Path(tmp) / name
                plan.write_text(text, encoding='utf-8')
                res = self.run_check(REPO, '--plan', str(plan))
                self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
                self.assertIn('## Before writing code', res.stdout)
                self.assertIn('## Examples', res.stdout)
                self.assertIn('PROCEED, REVISE or OPEN DESIGN ISSUE', res.stdout)
                self.assertIn('## Plan', res.stdout)

    def test_plan_fails_when_question_missing_or_empty(self):
        with tempfile.TemporaryDirectory() as tmp:
            missing = Path(tmp) / 'missing.md'
            missing.write_text(MISSING_Q3_PLAN, encoding='utf-8')
            res = self.run_check(REPO, '--plan', str(missing))
            self.assertEqual(res.returncode, 1)
            self.assertIn('FAIL plan Q3 (least mechanism)', res.stdout)

            empty = Path(tmp) / 'empty.md'
            empty.write_text(EMPTY_Q2_PLAN, encoding='utf-8')
            res = self.run_check(REPO, '--plan', str(empty))
            self.assertEqual(res.returncode, 1)
            self.assertIn('FAIL plan Q2 (origin & layer)', res.stdout)

    def test_ai_section_names_the_models_that_took_part(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo = init_sample_repo(tmp)
            run_git(repo, 'checkout', '-q', '-b', 'feat')
            d = repo / 'mod/a'
            d.mkdir(parents=True)
            (d / 'item.txt').write_text('# SPDX-License-Identifier: BSD-2-Clause-Patent\nok\n', encoding='utf-8')
            run_git(repo, 'add', '.')
            run_git(repo, 'commit', '-q', '-m', 'mod: add a fixture file', '-m', 'Exercise the AI disclosure gate.',
                    '-m', 'Co-Authored-By: Claude Sonnet 4.5 <noreply@anthropic.com>')
            body = Path(tmp) / 'body.md'

            def check(ai, review=''):
                text = make_pr_body('设计 issue / Design issue: not needed, one file').replace(
                    '## AI 协助 / AI assistance\n\nnone\n', f'## AI 协助 / AI assistance\n\n{ai}\n')
                body.write_text(text.replace('ACCEPT in a fresh session.', review or 'ACCEPT in a fresh session.'),
                                encoding='utf-8')
                return self.run_check(repo, '--base', 'main', '--pr-body', str(body), '--no-tests').stdout

            self.assertIn('FAIL ai AI 协助 / AI assistance: says no AI was used, but commits carry', check('无 / None'))
            self.assertIn('FAIL ai AI 协助 / AI assistance: name each model with its exact version', check('Claude'))
            self.assertIn('does not name Claude Sonnet 4.5', check('GPT-5.2 for the review'))
            self.assertNotIn('FAIL ai', check('Claude Sonnet 4.5 wrote the change and ran the self-review'))

            run_git(repo, 'commit', '-q', '--amend', '-m', 'mod: add a fixture file', '-m', 'No trailer.')
            self.assertIn('the T1-T6 self-review', check('None', '| T1. Numbers | `OK` | from board.toml |'))
            self.assertNotIn('FAIL ai', check('None'))

    def test_template_design_line_and_oversized_gate(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo = init_sample_repo(tmp)
            run_git(repo, 'checkout', '-q', '-b', 'feat')
            # Touch 3 modules so the change exceeds the 2-module threshold.
            for mod in ('mod/a', 'mod/b', 'mod/c'):
                d = repo / mod
                d.mkdir(parents=True)
                (d / 'item.txt').write_text('# SPDX-License-Identifier: BSD-2-Clause-Patent\nok\n', encoding='utf-8')
            run_git(repo, 'add', '.')
            run_git(repo, 'commit', '-q', '-m', 'mod: add fixture files across three modules',
                    '-m', 'Exercise the oversized-change design-issue gate.')

            body = Path(tmp) / 'body.md'
            body.write_text(make_pr_body(None), encoding='utf-8')
            res = self.run_check(repo, '--base', 'main', '--pr-body', str(body), '--no-tests')
            self.assertEqual(res.returncode, 1)
            self.assertIn('FAIL template 设计 issue / Design issue', res.stdout)
            self.assertIn('FAIL size ', res.stdout)

            body.write_text(make_pr_body('设计 issue / Design issue: <!-- empty -->'), encoding='utf-8')
            res = self.run_check(repo, '--base', 'main', '--pr-body', str(body), '--no-tests')
            self.assertEqual(res.returncode, 1)
            self.assertIn('FAIL template 设计 issue / Design issue', res.stdout)
            self.assertIn('FAIL size ', res.stdout)

            body.write_text(make_pr_body('设计 issue / Design issue: N/A'), encoding='utf-8')
            res = self.run_check(repo, '--base', 'main', '--pr-body', str(body), '--no-tests')
            self.assertEqual(res.returncode, 1)
            self.assertIn('FAIL size ', res.stdout)

            body.write_text(make_pr_body('设计 issue / Design issue: #42'), encoding='utf-8')
            res = self.run_check(repo, '--base', 'main', '--pr-body', str(body), '--no-tests')
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
            self.assertIn('CHECK size ', res.stdout)

            body.write_text(make_pr_body('设计 issue / Design issue: agreed in architecture review'), encoding='utf-8')
            res = self.run_check(repo, '--base', 'main', '--pr-body', str(body), '--no-tests')
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)

            rev = self.run_check(repo, '--review', '--base', 'main', '--pr-body', str(body))
            self.assertEqual(rev.returncode, 0, rev.stdout + rev.stderr)
            self.assertIn('## Purpose and method', rev.stdout)
            self.assertIn('## Design rules', rev.stdout)
            self.assertIn('### Hard rules', rev.stdout)
            self.assertIn('## Examples', rev.stdout)
            self.assertIn('Fill in every table below', rev.stdout)

    def test_kernel_patch_series_bijection(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo = init_sample_repo(tmp)
            pdir = repo / 'kernel/patches/xnu-test'
            for rel in ('droidvm/0001-import.patch', 'local/first-change.patch', 'platform/armdt-options.patch'):
                p = pdir / rel
                p.parent.mkdir(parents=True, exist_ok=True)
                p.write_text('SPDX-License-Identifier: APSL-2.0\n', encoding='utf-8')
            (pdir / 'series').write_text(
                '# SPDX-License-Identifier: APSL-2.0\ndroidvm/0001-import.patch\nlocal/first-change.patch\n',
                encoding='utf-8',
            )
            run_git(repo, 'add', '.')
            run_git(repo, 'commit', '-q', '-m', 'kernel: add matching patch series')
            run_git(repo, 'checkout', '-q', '-b', 'feat')

            # Normal matching series (with platform/ outside series) passes.
            (pdir / 'local/second-change.patch').write_text('SPDX-License-Identifier: APSL-2.0\n', encoding='utf-8')
            (pdir / 'series').write_text(
                '# SPDX-License-Identifier: APSL-2.0\ndroidvm/0001-import.patch\n'
                'local/first-change.patch\nlocal/second-change.patch\n',
                encoding='utf-8',
            )
            run_git(repo, 'add', '.')
            run_git(repo, 'commit', '-q', '-m', 'kernel: add second local patch')
            res = self.run_check(repo, '--base', 'main', '--no-tests')
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)

            # Extra patch file not in series fails.
            (pdir / 'local/extra.patch').write_text('SPDX-License-Identifier: APSL-2.0\n', encoding='utf-8')
            run_git(repo, 'add', '.')
            run_git(repo, 'commit', '-q', '--amend', '--no-edit')
            res = self.run_check(repo, '--base', 'main', '--no-tests')
            self.assertEqual(res.returncode, 1)
            self.assertIn('FAIL series kernel/patches/xnu-test/local/extra.patch', res.stdout)
            (pdir / 'local/extra.patch').unlink()
            run_git(repo, 'add', '-A')

            # Missing patch file listed in series fails.
            (pdir / 'series').write_text(
                '# SPDX-License-Identifier: APSL-2.0\ndroidvm/0001-import.patch\n'
                'local/first-change.patch\nlocal/second-change.patch\nlocal/missing.patch\n',
                encoding='utf-8',
            )
            run_git(repo, 'add', '.')
            run_git(repo, 'commit', '-q', '--amend', '--no-edit')
            res = self.run_check(repo, '--base', 'main', '--no-tests')
            self.assertEqual(res.returncode, 1)
            self.assertIn('FAIL series kernel/patches/xnu-test/series: lists missing patch "local/missing.patch"',
                          res.stdout)

            # Duplicate line in series fails.
            (pdir / 'series').write_text(
                '# SPDX-License-Identifier: APSL-2.0\ndroidvm/0001-import.patch\n'
                'local/first-change.patch\nlocal/second-change.patch\nlocal/first-change.patch\n',
                encoding='utf-8',
            )
            run_git(repo, 'add', '.')
            run_git(repo, 'commit', '-q', '--amend', '--no-edit')
            res = self.run_check(repo, '--base', 'main', '--no-tests')
            self.assertEqual(res.returncode, 1)
            self.assertIn('FAIL series kernel/patches/xnu-test/series: duplicate entry "local/first-change.patch"',
                          res.stdout)

    def test_new_rfc_headings_and_issue_templates_compatible(self):
        rfc_zh = (
            '### 问题定义与端到端价值\n实测窗口合成掉帧至 30 fps。\n\n'
            '### 行为参照与根因边界\n对照真 Mac IOMobileFramebuffer swap_wait 非零标志语义。\n\n'
            '### 最小架构机制与接口契约\n在拥有者模块按请求号精确等待，不加开关。\n\n'
            '### 验证矩阵与放行判据\n宿主机 ASan 单测改前必败、改后通过。\n'
        )
        rfc_en = (
            '### Problem Statement & End-to-End Impact\nContinuous animation drops to 30 fps.\n\n'
            '### Reference Specification & Root-Cause Origin\nStock macOS swap_wait accepts non-zero option bits.\n\n'
            '### Minimal Architecture & Interface Contract\nHandle all option flags in the owning swap waiter.\n\n'
            '### Verification Matrix & Acceptance Criteria\nASan host unit test fails pre-fix and passes post-fix.\n'
        )
        with tempfile.TemporaryDirectory() as tmp:
            for idx, text in enumerate((rfc_zh, rfc_en)):
                plan = Path(tmp) / f'rfc_{idx}.md'
                plan.write_text(text, encoding='utf-8')
                res = self.run_check(REPO, '--plan', str(plan))
                self.assertEqual(res.returncode, 0, res.stdout + res.stderr)

            # Unfilled PR template directly from .github/pull_request_template.md fails every section cleanly.
            repo = init_sample_repo(tmp)
            run_git(repo, 'checkout', '-q', '-b', 'feat')
            (repo / 'docs/note.md').write_text('<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->\n# Note\n',
                                               encoding='utf-8')
            run_git(repo, 'add', '.')
            run_git(repo, 'commit', '-q', '-m', 'docs: add sample note')
            res = self.run_check(repo, '--base', 'main',
                                 '--pr-body', str(REPO / '.github/pull_request_template.md'), '--no-tests')
            self.assertEqual(res.returncode, 1)
            self.assertIn('FAIL template 设计 issue / Design issue', res.stdout)
            self.assertIn('FAIL template ## 自审 / Self-review', res.stdout)

        for tmpl in ('bug_report.yml', 'design.yml', 'feature_request.yml'):
            path = REPO / '.github/ISSUE_TEMPLATE' / tmpl
            self.assertTrue(path.is_file(), f'missing {tmpl}')
            head = path.read_text(encoding='utf-8').splitlines()[:5]
            self.assertTrue(any('SPDX-License-Identifier:' in l for l in head), f'missing SPDX in {tmpl}')

    def test_inner_patch_effective_line_counter_and_host_test_gate(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo = init_sample_repo(tmp)
            run_git(repo, 'checkout', '-q', '-b', 'feat')
            pdir = repo / 'drivers/soc/sample'
            pdir.mkdir(parents=True)

            # 1. Patch with >55 outer lines (headers, context, comments, blanks) but only 6 effective inner code lines:
            # must NOT trigger the >40 host-test gate.
            context = ''.join(f' int ctx_{i} = {i};\n' for i in range(45))
            comments = ''.join(f'+// explanatory comment {i}\n+\n' for i in range(8))
            inner_code = ''.join(f'+int changed_{i} = {i};\n' for i in range(6))
            patch_body = (
                '# SPDX-License-Identifier: BSD-2-Clause-Patent\n'
                'diff --git a/package/Sample/Sample.cpp b/package/Sample/Sample.cpp\n'
                'index 1111111..2222222 100644\n'
                '--- a/package/Sample/Sample.cpp\n'
                '+++ b/package/Sample/Sample.cpp\n'
                '@@ -1,45 +1,67 @@\n'
                + context + comments + inner_code
            )
            (pdir / 'small-change.patch').write_text(patch_body, encoding='utf-8')
            run_git(repo, 'add', '.')
            run_git(repo, 'commit', '-q', '-m', 'drivers/sample: patch six effective lines with large context')
            res = self.run_check(repo, '--base', 'main', '--no-tests')
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
            self.assertNotIn('FAIL tests', res.stdout)

            # 2. Patch with 45 effective inner non-test code lines and no host test update: must FAIL the tests gate.
            big_inner_code = ''.join(f'+int logic_{i} = {i};\n' for i in range(45))
            (pdir / 'small-change.patch').write_text(
                '# SPDX-License-Identifier: BSD-2-Clause-Patent\n'
                'diff --git a/package/Sample/Sample.cpp b/package/Sample/Sample.cpp\n'
                '--- a/package/Sample/Sample.cpp\n'
                '+++ b/package/Sample/Sample.cpp\n'
                '@@ -1,3 +1,48 @@\n'
                ' int base = 0;\n'
                + big_inner_code,
                encoding='utf-8',
            )
            run_git(repo, 'add', '.')
            run_git(repo, 'commit', '-q', '--amend',
                    '-m', 'drivers/sample: add forty-five effective patch code lines',
                    '-m', 'Verify the >40 effective changed code lines host-test gate.')
            res = self.run_check(repo, '--base', 'main', '--no-tests')
            self.assertEqual(res.returncode, 1)
            self.assertIn('FAIL tests ', res.stdout)
            self.assertIn('45 effective changed non-test code lines without host test updates', res.stdout)

            # 3. Adding an inner test hunk inside the same .patch satisfies test_changed without inflating non-test lines.
            (pdir / 'small-change.patch').write_text(
                (pdir / 'small-change.patch').read_text(encoding='utf-8')
                + 'diff --git a/package/Sample/tests/sample_host.cpp b/package/Sample/tests/sample_host.cpp\n'
                + '--- a/package/Sample/tests/sample_host.cpp\n'
                + '+++ b/package/Sample/tests/sample_host.cpp\n'
                + '@@ -1,2 +1,4 @@\n'
                + '+assert(logic_1 == 1);\n',
                encoding='utf-8',
            )
            run_git(repo, 'add', '.')
            run_git(repo, 'commit', '-q', '--amend', '--no-edit')
            res = self.run_check(repo, '--base', 'main', '--no-tests')
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)

    def test_architectural_invariants_reject_violations_and_allow_clean_code(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo = init_sample_repo(tmp)
            # Pre-seed an existing legacy file with pre-existing legacy constructs on main to verify zero false positives
            # when untouched or when lines around it are edited.
            legacy_dir = repo / 'drivers/soc/legacy'
            legacy_dir.mkdir(parents=True)
            (legacy_dir / 'PianoLegacy.cpp').write_text(
                '// SPDX-License-Identifier: BSD-2-Clause-Patent\n'
                'void existing_fn(void *ev) {\n'
                '    assert_wait(ev, 0);\n'
                '}\n',
                encoding='utf-8',
            )
            run_git(repo, 'add', '.')
            run_git(repo, 'commit', '-q', '-m', 'drivers/legacy: seed pre-existing baseline')

            # Case 1: editing an existing Piano* file with clean timed wait & comment mentioning proc_selfname passes.
            run_git(repo, 'checkout', '-q', '-b', 'clean-edit')
            (legacy_dir / 'PianoLegacy.cpp').write_text(
                '// SPDX-License-Identifier: BSD-2-Clause-Patent\n'
                '// Authenticate via entitlement, never proc_selfname( or NativeSandboxGrant.\n'
                '// Timeout from linux drivers/soc/qcom/sample.c.\n'
                'void existing_fn(void *ev) {\n'
                '    assert_wait(ev, 0);\n'
                '    assert_wait_deadline(ev, 0, 100);\n'
                '}\n',
                encoding='utf-8',
            )
            # Host mock under tests/ may define or call assert_wait( without failing.
            tdir = legacy_dir / 'tests'
            tdir.mkdir()
            (tdir / 'mock_host.cpp').write_text(
                '// SPDX-License-Identifier: GPL-2.0-only OR BSD-2-Clause-Patent\n'
                'int assert_wait(void *ev, int irq) { return ev != nullptr ? irq : -1; }\n',
                encoding='utf-8',
            )
            # Clean SoC and board new file names pass.
            (legacy_dir / 'Sm8750Helper.h').write_text(
                '// SPDX-License-Identifier: MIT OR GPL-2.0-only\n#pragma once\n',
                encoding='utf-8',
            )
            ub = repo / 'userland/torch'
            ub.mkdir(parents=True)
            (ub / 'erhai-torch.c').write_text(
                '// SPDX-License-Identifier: BSD-2-Clause-Patent\nint main(void) { return 0; }\n',
                encoding='utf-8',
            )
            run_git(repo, 'add', '.')
            run_git(repo, 'commit', '-q', '-m', 'drivers, userland: clean edits and dual-licensed additions')
            res = self.run_check(repo, '--base', 'main', '--no-tests')
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)

            # Case 2: process-name security bypass (proc_selfname / NativeSandboxGrant) in kernel/ or drivers/ fails.
            run_git(repo, 'checkout', '-q', 'main')
            run_git(repo, 'checkout', '-q', '-b', 'bad-sec')
            (legacy_dir / 'ErhaiGate.cpp').write_text(
                '// SPDX-License-Identifier: BSD-2-Clause-Patent\n'
                'void check(char *buf) { proc_selfname(buf, 16); }\n'
                'const char *kKey = "NativeSandboxGrant";\n',
                encoding='utf-8',
            )
            run_git(repo, 'add', '.')
            run_git(repo, 'commit', '-q', '-m', 'drivers/legacy: add process-name check')
            res = self.run_check(repo, '--base', 'main', '--no-tests')
            self.assertEqual(res.returncode, 1)
            self.assertIn('FAIL arch ', res.stdout)
            self.assertIn('proc_selfname / NativeSandboxGrant', res.stdout)

            # Case 3a: GPL-only SPDX license in kernel/, boot/menu/, or userland/ ALWAYS fails (even if NOTICE names it).
            run_git(repo, 'checkout', '-q', 'main')
            run_git(repo, 'checkout', '-q', '-b', 'bad-kernel-gpl')
            (repo / 'NOTICE').write_text('SPDX-License-Identifier: BSD-2-Clause-Patent\n0001-gpl.patch\nmenu_gpl.py\n',
                                         encoding='utf-8')
            kp = repo / 'kernel/patches/xnu-gpl'
            kp.mkdir(parents=True)
            (kp / '0001-gpl.patch').write_text('# SPDX-License-Identifier: GPL-2.0-only\n', encoding='utf-8')
            (kp / 'series').write_text('# SPDX-License-Identifier: APSL-2.0\n0001-gpl.patch\n', encoding='utf-8')
            bm = repo / 'boot/menu'
            bm.mkdir(parents=True)
            (bm / 'menu_gpl.py').write_text('# SPDX-License-Identifier: GPL-2.0-only\n', encoding='utf-8')
            ul = repo / 'userland/sample'
            ul.mkdir(parents=True)
            (ul / 'erhai-gpl.c').write_text('// SPDX-License-Identifier: GPL-2.0-only\nint x;\n', encoding='utf-8')
            run_git(repo, 'add', '.')
            run_git(repo, 'commit', '-q', '-m', 'kernel, boot, userland: test gpl rejection')
            res = self.run_check(repo, '--base', 'main', '--no-tests')
            self.assertEqual(res.returncode, 1)
            self.assertIn('GPL-only SPDX licence "# SPDX-License-Identifier: GPL-2.0-only" in kernel/', res.stdout)
            self.assertIn('GPL-only SPDX licence "# SPDX-License-Identifier: GPL-2.0-only" in boot/', res.stdout)
            self.assertIn('GPL-only SPDX licence "// SPDX-License-Identifier: GPL-2.0-only" in userland/', res.stdout)

            # Case 3b: GPL-only SPDX license in drivers/ fails without NOTICE entry, passes once listed in NOTICE.
            run_git(repo, 'checkout', '-q', 'main')
            run_git(repo, 'checkout', '-q', '-b', 'driver-gpl-notice')
            (legacy_dir / 'Sm8750GplOnly.h').write_text(
                '// SPDX-License-Identifier: GPL-2.0-only\n#pragma once\n',
                encoding='utf-8',
            )
            run_git(repo, 'add', '.')
            run_git(repo, 'commit', '-q', '-m', 'drivers/legacy: add unlisted gpl-only header')
            res = self.run_check(repo, '--base', 'main', '--no-tests')
            self.assertEqual(res.returncode, 1)
            self.assertIn('FAIL arch ', res.stdout)
            self.assertIn('without a matching NOTICE entry', res.stdout)

            (repo / 'NOTICE').write_text(
                'SPDX-License-Identifier: BSD-2-Clause-Patent\n'
                'Imported Linux register definitions: drivers/soc/legacy/Sm8750GplOnly.h (GPL-2.0-only).\n',
                encoding='utf-8',
            )
            run_git(repo, 'add', 'NOTICE')
            run_git(repo, 'commit', '-q', '--amend', '--no-edit')
            res = self.run_check(repo, '--base', 'main', '--no-tests')
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)

            # Case 4: untimed assert_wait( in drivers/ non-test C/C++/header is left to the review.
            run_git(repo, 'checkout', '-q', 'main')
            run_git(repo, 'checkout', '-q', '-b', 'bad-wait')
            (legacy_dir / 'ErhaiWait.cpp').write_text(
                '// SPDX-License-Identifier: BSD-2-Clause-Patent\n'
                'void block_forever(void *ev) { assert_wait(ev, 0); }\n',
                encoding='utf-8',
            )
            run_git(repo, 'add', '.')
            run_git(repo, 'commit', '-q', '-m', 'drivers/legacy: add untimed wait')
            res = self.run_check(repo, '--base', 'main', '--no-tests')
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
            self.assertIn('CHECK arch ', res.stdout)
            self.assertIn('untimed assert_wait()', res.stdout)

            # Case 5: newly added Piano* / piano-* file or directory under drivers/ or userland/ fails.
            run_git(repo, 'checkout', '-q', 'main')
            run_git(repo, 'checkout', '-q', '-b', 'bad-name')
            (repo / 'drivers/soc/PianoNew').mkdir(parents=True)
            (repo / 'drivers/soc/PianoNew/Core.cpp').write_text(
                '// SPDX-License-Identifier: BSD-2-Clause-Patent\nint x;\n',
                encoding='utf-8',
            )
            (repo / 'userland/util').mkdir(parents=True)
            (repo / 'userland/util/piano-tool.c').write_text(
                '// SPDX-License-Identifier: BSD-2-Clause-Patent\nint main(void) { return 0; }\n',
                encoding='utf-8',
            )
            run_git(repo, 'add', '.')
            run_git(repo, 'commit', '-q', '-m', 'drivers, userland: add forbidden piano names')
            res = self.run_check(repo, '--base', 'main', '--no-tests')
            self.assertEqual(res.returncode, 1)
            self.assertIn('PianoNew', res.stdout)
            self.assertIn('piano-tool.c', res.stdout)

            # Case 6: net-added legacy class/namespace/JSON descriptor inside non-patch in-tree modules fails,
            # while `using namespace pianopower;` (external contract import) stays allowed.
            run_git(repo, 'checkout', '-q', 'main')
            run_git(repo, 'checkout', '-q', '-b', 'using-ns-ok')
            (legacy_dir / 'Sm8750Bar.cpp').write_text(
                '// SPDX-License-Identifier: BSD-2-Clause-Patent\n'
                'void f() { using namespace pianopower; }\n',
                encoding='utf-8',
            )
            run_git(repo, 'add', '.')
            run_git(repo, 'commit', '-q', '-m', 'drivers/legacy: allow external using namespace import')
            res = self.run_check(repo, '--base', 'main', '--no-tests')
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)

            run_git(repo, 'checkout', '-q', 'main')
            run_git(repo, 'checkout', '-q', '-b', 'bad-in-tree-symbol')
            (legacy_dir / 'Sm8750Foo.cpp').write_text(
                '// SPDX-License-Identifier: BSD-2-Clause-Patent\n'
                'namespace pianofoo { class PianoFoo {}; }\n',
                encoding='utf-8',
            )
            run_git(repo, 'add', '.')
            run_git(repo, 'commit', '-q', '-m', 'drivers/legacy: add legacy class inside promoted module')
            res = self.run_check(repo, '--base', 'main', '--no-tests')
            self.assertEqual(res.returncode, 1)
            self.assertIn('FAIL arch ', res.stdout)
            self.assertIn('Sm8750Foo.cpp', res.stdout)

    def test_upstream_tree_import_is_exempt_from_line_and_size_gates(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo = init_sample_repo(tmp)
            run_git(repo, 'checkout', '-q', '-b', 'import')
            tree = repo / 'drivers/soc/upstream'
            (tree / 'PianoUp').mkdir(parents=True)
            (tree / 'ORIGIN.toml').write_text('# SPDX-License-Identifier: BSD-2-Clause-Patent\n', encoding='utf-8')
            (tree / 'PianoUp/PianoUp.cpp').write_text(
                '// SPDX-License-Identifier: BSD-2-Clause-Patent\n'
                '#pragma clang diagnostic ' 'ignored "-Wunused-variable"\n'
                'void name(char *buf) { proc_selfname(buf, 16); }\nclass PianoUp {};\n' + ''.join(f'int v{i} = {i};\n' for i in range(400)),
                encoding='utf-8')
            (repo / 'NOTICE').write_text('SPDX-License-Identifier: BSD-2-Clause-Patent\ndrivers/soc/upstream\n',
                                         encoding='utf-8')
            run_git(repo, 'add', '.')
            origin = 'Origin: upstream 0123456789abcdef0123456789abcdef01234567'
            message = ['-m', 'upstream: import the driver from upstream', '-m', 'Take the upstream files unchanged.']
            run_git(repo, 'commit', '-q', *message, '-m', origin)
            res = self.run_check(repo, '--base', 'main', '--no-tests')
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
            self.assertNotIn('CHECK size', res.stdout)

            # Without Origin:, the same lines are local code and checked in full.
            run_git(repo, 'commit', '-q', '--amend', *message)
            res = self.run_check(repo, '--base', 'main', '--no-tests')
            self.assertEqual(res.returncode, 1)
            self.assertIn('FAIL dead ', res.stdout)
            self.assertIn('FAIL arch ', res.stdout)
            self.assertIn('CHECK size', res.stdout)

            # Neither is an Origin: commit that also changes code outside the tree.
            (repo / 'drivers/soc/local.cpp').write_text('// SPDX-License-Identifier: BSD-2-Clause-Patent\nint x;\n',
                                                        encoding='utf-8')
            run_git(repo, 'add', '.')
            run_git(repo, 'commit', '-q', '--amend', *message, '-m', origin)
            res = self.run_check(repo, '--base', 'main', '--no-tests')
            self.assertEqual(res.returncode, 1)
            self.assertIn('FAIL arch ', res.stdout)

    def test_a_removed_test_or_assertion_goes_to_the_review(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo = init_sample_repo(tmp)
            spdx = '// SPDX-License-Identifier: BSD-2-Clause-Patent\n'
            tests = repo / 'drivers/soc/a/tests'
            tests.mkdir(parents=True)
            (tests / 'gone.c').write_text(spdx + 'int main(void) { return 0; }\n', encoding='utf-8')
            (tests / 'fewer.c').write_text(spdx + 'int main(void)\n{\n\tassert(1);\n\tassert(2);\n}\n', encoding='utf-8')
            run_git(repo, 'add', '.')
            run_git(repo, 'commit', '-q', '-m', 'base: two tests')
            run_git(repo, 'checkout', '-q', '-b', 'fewer')
            run_git(repo, 'rm', '-q', 'drivers/soc/a/tests/gone.c')
            (tests / 'fewer.c').write_text(spdx + 'int main(void)\n{\n\tassert(1);\n}\n', encoding='utf-8')
            run_git(repo, 'commit', '-q', '-a', '-m', 'a: check less', '-m', 'The rest went with the old rule.')
            res = self.run_check(repo, '--base', 'main', '--no-tests')
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
            self.assertRegex(res.stdout, r'CHECK dead \w+:drivers/soc/a/tests/gone.c: deletes a test file')
            self.assertRegex(res.stdout, r'CHECK dead \w+:drivers/soc/a/tests/fewer.c: removes 1 assertion lines and adds 0')


    def test_a_test_source_no_run_names_fails(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo = init_sample_repo(tmp)
            run_git(repo, 'checkout', '-q', '-b', 'feat')
            tests = repo / 'drivers/soc/a/tests'
            tests.mkdir(parents=True)
            spdx = '// SPDX-License-Identifier: BSD-2-Clause-Patent\n'
            program = spdx + 'int main(void) { return 0; }\n'
            for name in ('direct.c', 'loop.cpp', 'script.c', 'made.c', 'main.mm', 'forgotten.c'):
                (tests / name).write_text(program, encoding='utf-8')
            (tests / 'split.c').write_text(spdx + 'int\nmain(void)\n{\n\treturn 0;\n}\n', encoding='utf-8')
            (tests / 'fixture.c').write_text(spdx + 'int helper(void) { return 0; }\n', encoding='utf-8')
            (tests.parent / 'tool.c').write_text(program, encoding='utf-8')
            hashed = '# SPDX-License-Identifier: BSD-2-Clause-Patent\n'
            (tests / 'run.sh').write_text(hashed + 'cc script.c\n', encoding='utf-8')
            (tests.parent / 'Makefile').write_text(hashed + 'test: tests/made.c\n', encoding='utf-8')
            (repo / 'tests').mkdir()
            (repo / 'tests/host-tests.toml').write_text(
                hashed + '[[test]]\nname = "a"\npaths = ["drivers/soc/a/"]\nrun = \'\'\'\n'
                'cc drivers/soc/a/tests/direct.c\nfor t in loop; do c++ "drivers/soc/a/tests/$t.cpp"; done\n'
                'bash drivers/soc/a/tests/run.sh\nmake -s -C drivers/soc/a test\n\'\'\'\n', encoding='utf-8')
            run_git(repo, 'add', '.')
            run_git(repo, 'commit', '-q', '-m', 'a: test it', '-m', 'One of the tests was left out of the table.')
            res = self.run_check(repo, '--base', 'main', '--no-tests')
            self.assertEqual(re.findall(r'FAIL tests (\S+): defines main', res.stdout),
                             ['drivers/soc/a/tests/forgotten.c', 'drivers/soc/a/tests/split.c'],
                             res.stdout + res.stderr)

    def test_negated_host_test_line_must_fail_the_test(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo = init_sample_repo(tmp)
            run_git(repo, 'checkout', '-q', '-b', 'feat')
            (repo / 'tests').mkdir()
            table = repo / 'tests/host-tests.toml'
            run = "! grep -q bad README\\ntrue\\ncat <<'EOF'\\n! not shell\\nEOF\\n"
            table.write_text('# SPDX-License-Identifier: BSD-2-Clause-Patent\n'
                             f'[[test]]\nname = "absent"\npaths = ["README"]\nrun = "{run}"\n', encoding='utf-8')
            run_git(repo, 'add', '.')
            run_git(repo, 'commit', '-q', '-m', 'tests: forbid a string', '-m', 'Assert that README never says bad.')
            res = self.run_check(repo, '--base', 'main', '--no-tests')
            self.assertIn('FAIL tests absent: "! grep -q bad README" never fails the test', res.stdout)
            self.assertNotIn('! not shell', res.stdout)

            table.write_text(table.read_text(encoding='utf-8').replace('README\\n', 'README || exit 1\\n', 1),
                             encoding='utf-8')
            run_git(repo, 'commit', '-q', '-a', '--amend', '--no-edit')
            res = self.run_check(repo, '--base', 'main', '--no-tests')
            self.assertNotIn('FAIL tests absent', res.stdout)


    def test_docs_gate_reports_what_the_range_breaks_and_release_what_is_pending(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo = init_sample_repo(tmp)
            (repo / 'VERSION').write_text('0.2.0\n', encoding='utf-8')
            for name in ('CHANGELOG.md', 'CHANGELOG.en.md'):
                (repo / name).write_text('<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->\n# Log\n\n## 0.1.0\n',
                                         encoding='utf-8')
            run_git(repo, 'add', '.')
            run_git(repo, 'commit', '-q', '-m', 'base: a version')
            run_git(repo, 'checkout', '-q', '-b', 'feat')
            spdx = '<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->\n'
            (repo / 'docs/guide.md').write_text(spdx + '# 指南\n\n## 步骤\n\n[构建](BUILD.md)\n[别处](https://example.org/a.zh-CN.md)\n![图](a.jpg)\n', encoding='utf-8')
            (repo / 'docs/guide.en.md').write_text(spdx + '# Guide\n\n[Build](BUILD.md)\n<!-- Check: the step -->\n'
                                                   'See v0.1.0.\n[Elsewhere](https://example.org/a.md)\n![Picture](a.en.jpg)\n', encoding='utf-8')
            run_git(repo, 'add', '.')
            run_git(repo, 'commit', '-q', '-m', 'docs: a guide')
            res = self.run_check(repo, '--base', 'main', '--no-tests')
            self.assertIn('FAIL docs docs/guide.md:6: missing link target BUILD.md', res.stdout)
            self.assertIn('FAIL docs docs/guide.md / docs/guide.en.md: heading levels differ', res.stdout)
            self.assertNotIn('link targets differ', res.stdout)
            self.assertNotIn('images differ', res.stdout)
            # What the base already had (CONTRIBUTING's links into files the fixture lacks) is not this range's.
            self.assertNotIn('CONTRIBUTING.en.md', res.stdout)
            self.assertNotIn('FAIL release', res.stdout)

            res = self.run_check(repo, '--base', 'main', '--no-tests', '--release')
            self.assertIn('FAIL release docs/guide.en.md:5: review marker "Check: the step"', res.stdout)
            self.assertIn('FAIL release docs/guide.en.md:6: pinned release tag v0.1.0', res.stdout)
            self.assertIn('FAIL release CHANGELOG.md: newest entry is 0.1.0, but VERSION is 0.2.0', res.stdout)
            self.assertIn('FAIL release CHANGELOG.en.md: newest entry is 0.1.0', res.stdout)

    def test_container_tag_follows_its_recipe(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo = init_sample_repo(tmp)
            recipe = repo / 'tools/build-support/Dockerfile'
            recipe.parent.mkdir(parents=True)
            recipe.write_text('# SPDX-License-Identifier: BSD-2-Clause-Patent\nFROM scratch\n', encoding='utf-8')
            lock = repo / 'pins/kernel-build.lock.toml'

            def pin(text):
                tag = hashlib.sha256(text.encode()).hexdigest()[:16]
                lock.write_text('# SPDX-License-Identifier: BSD-2-Clause-Patent\n[container]\n'
                                f'image = "erhai-macos-build:{tag}"\n', encoding='utf-8')

            pin(recipe.read_text(encoding='utf-8'))
            run_git(repo, 'add', '.')
            run_git(repo, 'commit', '-q', '-m', 'base: a build container')
            run_git(repo, 'checkout', '-q', '-b', 'feat')
            recipe.write_text(recipe.read_text(encoding='utf-8') + 'ENV LANG=C.UTF-8\n', encoding='utf-8')
            run_git(repo, 'commit', '-q', '-a', '-m', 'build: run the container in a UTF-8 locale')
            res = self.run_check(repo, '--base', 'main', '--no-tests')
            self.assertIn('FAIL pins ', res.stdout)
            self.assertIn('pins/kernel-build.lock.toml: [container] image', res.stdout)

            pin(recipe.read_text(encoding='utf-8'))
            run_git(repo, 'commit', '-q', '-a', '--amend', '--no-edit')
            res = self.run_check(repo, '--base', 'main', '--no-tests')
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)

    def test_a_pull_request_tests_each_commit_and_a_release_what_they_touch_once_at_head(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo = init_sample_repo(tmp)
            run_git(repo, 'checkout', '-q', '-b', 'feat')
            (repo / 'tests').mkdir()
            (repo / 'tests/host-tests.toml').write_text(
                '# SPDX-License-Identifier: BSD-2-Clause-Patent\n'
                '[[test]]\nname = "touched"\npaths = ["drivers/"]\nrun = "test -f drivers/a.c"\n'
                '[[test]]\nname = "untouched"\npaths = ["x/"]\nrun = "test -f tests/host-tests.toml"\n',
                encoding='utf-8')
            (repo / 'drivers').mkdir()
            for n in range(3):
                (repo / 'drivers/a.c').write_text(f'// SPDX-License-Identifier: BSD-2-Clause-Patent\nint a{n};\n',
                                                  encoding='utf-8')
                run_git(repo, 'add', '.')
                run_git(repo, 'commit', '-q', '-m', f'drivers: value {n}')
            self.assertIn('(3 host test runs)', self.run_check(repo, '--base', 'main').stdout)
            res = self.run_check(repo, '--base', 'main', '--release')
            self.assertIn('(1 host test runs)', res.stdout)
            self.assertRegex(res.stdout, r'NOTE tests slowest: touched \d+ s')
            (repo / 'drivers/README.md').write_text('<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->\n# Drivers\n',
                                                    encoding='utf-8')
            run_git(repo, 'add', '.')
            run_git(repo, 'commit', '-q', '-m', 'docs: say what the drivers are')
            self.assertIn('(0 host test runs)', self.run_check(repo, '--base', 'HEAD~1', '--release').stdout)

    def test_test_inputs_are_the_checkers_and_their_commits_each_tested_commits(self):
        with tempfile.TemporaryDirectory() as tmp:
            upstream = Path(tmp) / 'upstream'
            upstream.mkdir()
            run_git(upstream, 'init', '-q', '-b', 'main')
            commits = []
            for value in ('42', '43'):
                (upstream / 'value').write_text(value + '\n', encoding='utf-8')
                run_git(upstream, 'add', '.')
                run_git(upstream, '-c', 'user.name=U', '-c', 'user.email=u@example.invalid', 'commit', '-q', '-m', value)
                commits.append(subprocess.run(['git', '-C', upstream, 'rev-parse', 'HEAD'], capture_output=True,
                                              text=True).stdout.strip())
            repo = init_sample_repo(Path(tmp) / 'repo')
            run_git(repo, 'checkout', '-q', '-b', 'feat')
            lock = repo / 'pins/turnipmetal.lock.toml'

            def pin(commit, value):
                lock.write_text('# SPDX-License-Identifier: BSD-2-Clause-Patent\n[source]\n'
                                f'url = "{upstream.as_uri()}"\ncommit = "{commit}"\n', encoding='utf-8')
                (repo / 'pins/expected').write_text(f'# SPDX-License-Identifier: BSD-2-Clause-Patent\n{value}\n',
                                                    encoding='utf-8')

            (repo / 'tests').mkdir()
            reader = 'commit=$(sed -n \'s/^commit = \\"\\\\(.*\\\\)\\"/\\\\1/p\' pins/turnipmetal.lock.toml)\\n' \
                     'test \\"$(git -C \\"$TURNIPMETAL\\" show $commit:value)\\" = \\"$(tail -1 pins/expected)\\"'
            # No [input] here: how an input is obtained is the checker's, which commit to fetch the tested commit's.
            (repo / 'tests/host-tests.toml').write_text(
                '# SPDX-License-Identifier: BSD-2-Clause-Patent\n'
                f'[[test]]\nname = "pinned"\npaths = ["pins/"]\nneeds = ["TURNIPMETAL"]\nrun = "{reader}"\n'
                '[[test]]\nname = "apple"\npaths = ["pins/"]\nneeds = ["KERNEL_COLLECTION"]\nrun = "ls $KERNEL_COLLECTION"\n'
                '[[test]]\nname = "unused"\npaths = ["x/"]\nneeds = ["KERNEL_COLLECTION"]\nrun = "true"\n'
                '[[test]]\nname = "undescribed"\npaths = ["x/"]\nneeds = ["NONE"]\nrun = "ls $NONE"\n',
                encoding='utf-8')
            pin(commits[0], '42')
            run_git(repo, 'add', '.')
            run_git(repo, 'commit', '-q', '-m', 'tests: read the value of the source')
            pin(commits[1], '43')
            run_git(repo, 'commit', '-q', '-a', '-m', 'pins: move to the next value')
            env = {**os.environ, 'XDG_CACHE_HOME': str(Path(tmp) / 'cache')}
            for name in ('TURNIPMETAL', 'KERNEL_COLLECTION'):
                env.pop(name, None)
            res = self.run_check(repo, '--base', 'main', env=env)
            self.assertTrue((Path(tmp) / 'cache/onepluspad-2pro-macos/TURNIPMETAL.git').is_dir())
            self.assertNotIn('pinned', res.stdout)
            self.assertIn('(2 host test runs)', res.stdout)
            self.assertIn('NOTE tests apple: skipped at', res.stdout)
            self.assertIn('FAIL tests unused: needs KERNEL_COLLECTION, but neither its run nor a script it names reads',
                          res.stdout)
            self.assertIn('FAIL tests undescribed: needs NONE, which tools/pr-check does not describe', res.stdout)

            res = self.run_check(repo, '--base', 'main', '--release', env=env)
            self.assertIn('FAIL tests apple: skipped at', res.stdout)

            pin('f' * 40, '43')
            run_git(repo, 'commit', '-q', '-a', '--amend', '--no-edit')
            res = self.run_check(repo, '--base', 'main', env=env)
            self.assertIn(f'FAIL tests {self.head(repo)}:TURNIPMETAL: cannot fetch the pinned input',
                          res.stdout)

    def head(self, repo):
        return subprocess.run(['git', '-C', repo, 'rev-parse', '--short=7', 'HEAD'], capture_output=True,
                              text=True).stdout.strip()


if __name__ == '__main__':
    unittest.main()
