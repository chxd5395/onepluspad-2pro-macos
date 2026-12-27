#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""TurnipMetal's sources: the commit in pins/turnipmetal.lock.toml, or the directory TURNIPMETAL_DIR names (tools/build --turnipmetal).

  turnipmetal.py DIR     for a host test: put the pinned commit, from the git repository TURNIPMETAL names, into DIR and print where the sources are"""
import hashlib
import os
from pathlib import Path
import subprocess
import sys
import tomllib

PIN = tomllib.loads((Path(__file__).resolve().parents[2] / 'pins/turnipmetal.lock.toml').read_text())['source']
LOCAL = os.environ.get('TURNIPMETAL_DIR')


def version():
    """What stands for the sources in the key of a product: the commit, or the content of a directory that may have changes."""
    if not LOCAL:
        return PIN['commit']
    state = hashlib.sha256()
    names = subprocess.check_output(['git', '-C', LOCAL, 'ls-files', '-z', '--cached', '--others', '--exclude-standard'], text=True)
    for name in sorted(set(names.split('\0'))):
        if name and (file := Path(LOCAL) / name).is_file():
            state.update(name.encode() + b'\0' + hashlib.sha256(file.read_bytes()).digest())
    return state.hexdigest()


def unpack(directory):
    if LOCAL:
        return LOCAL
    archive = subprocess.check_output(['git', '-C', os.environ['TURNIPMETAL'], 'archive', '--prefix=turnipmetal/', PIN['commit']])
    subprocess.run(['tar', '-x', '-C', directory], input=archive, check=True)
    return Path(directory) / 'turnipmetal'


if __name__ == '__main__':
    print(unpack(sys.argv[1]))
