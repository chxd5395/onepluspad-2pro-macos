#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Check that every security hook the collection's extensions implement has the type this kernel calls it by.

    kc-hooks.py KC MAC_POLICY_H

A MAC policy is a table of signed function pointers (struct mac_policy_ops). The signature of each carries a hash of its type, so a
hook whose return value or arguments Apple changed faults at its first call. A hook this kernel has no name for is never called: it
is listed, not refused."""
import argparse
from collections import Counter
from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import fileset_kc  # noqa: E402
from ptrauth_disc import discriminator  # noqa: E402

# Typedefs of pointers among the hooks' parameters; every other name is an integer, an enumeration or a struct.
POINTERS = {'kauth_cred_t', 'vnode_t', 'ipc_port_t', 'proc_t', 'io_object_t', 'thread_t', 'task_t', 'task_ident_t', 'proc_ident_t',
            'launch_constraint_data_t', 'mount_t', 'socket_t', 'thread_state_t', 'caddr_t', 'kauth_acl_t'}
MIN_HOOKS = 4


def encoded(kind):
    """A type as clang's function type discrimination writes it."""
    if '*' in kind or '[' in kind:
        return 'P'
    words = [w for w in kind.split() if w != 'const']
    if words[0] == 'struct':
        return f'{len(words[1])}{words[1]}'
    return 'v' if words[0] == 'void' else 'P' if words[0] in POINTERS else 'i'


def hooks(header):
    """[(field, type discriminator)] of struct mac_policy_ops."""
    text = re.sub(r'/\*.*?\*/', '', header, flags=re.S)
    types = {}
    for result, name, arguments in re.findall(r'typedef\s+([\w\s*]+?)\s*\b(mpo_\w+_t)\s*\(\s*(.*?)\s*\)\s*;', text, re.S):
        kinds = []
        for argument in arguments.split(','):
            argument = argument.strip()
            words = argument.split()
            kinds.append(encoded(argument if '*' in argument or '[' in argument or len(words) == 1 else ' '.join(words[:-1])))
        types[name] = discriminator('F' + encoded(result) + ('' if kinds == ['v'] else ''.join(kinds)) + 'E')
    table = re.search(r'struct mac_policy_ops \{(.*?)\n\};', text, re.S)[1]
    return [(field, types[kind]) for kind, field in re.findall(r'(mpo_\w+_t)\s*\*(mpo_\w+);', table)]


def pointers(kc):
    """{extension: ({address: discriminator} of its data's signed pointers, {target of every pointer})}."""
    ranges = sorted((s['va'], s['va'] + s['size'], entry) for entry in kc.entries if entry != 'com.apple.kernel'
                    for s in kc.macho(entry)['segments'] if s['name'].startswith('__DATA') and s['size'])
    found, at = {}, 0
    for site, _, target, signed, diversity, by_address, _ in sorted(kc.chained_sites()):
        while at < len(ranges) and ranges[at][1] <= site:
            at += 1
        if at < len(ranges) and ranges[at][0] <= site:
            sites, targets = found.setdefault(ranges[at][2], ({}, set()))
            targets.add(target)
            if signed and not by_address:
                sites[site] = diversity
    return found


def policy(sites, targets, wanted):
    """The extension's hook table: what its mac_policy_conf points to, with most of the filled hooks of the wanted type."""
    places = {}
    for index, (_, kind) in enumerate(wanted):
        places.setdefault(kind, []).append(8 * index)
    votes = Counter(site - offset for site, kind in sites.items() for offset in places.get(kind, ()))
    for base, matches in votes.most_common():
        if matches < MIN_HOOKS:
            return None
        if base in targets and 2 * matches > sum(base + 8 * index in sites for index in range(len(wanted))):
            return base
    return None


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('kc', type=Path)
    parser.add_argument('header', type=Path)
    args = parser.parse_args()
    kc = fileset_kc.Kernelcache(args.kc.read_bytes())
    wanted, wrong = hooks(args.header.read_text()), []
    for extension, (sites, targets) in sorted(pointers(kc).items()):
        base = policy(sites, targets, wanted)
        if base is None:
            continue
        own = [(index, field, kind) for index, (field, kind) in enumerate(wanted) if base + 8 * index in sites]
        uncalled = [str(index) for index, field, _ in own if field.startswith('mpo_reserved')]
        wrong += [f'{extension}: hook {index} {field} is signed {sites[base + 8 * index]:#06x}, this kernel calls it as {kind:#06x}'
                  for index, field, kind in own if not field.startswith('mpo_reserved') and sites[base + 8 * index] != kind]
        print(f'{extension}: {len(own)} security hooks' + (f'; this kernel never calls {", ".join(uncalled)}' if uncalled else ''))
    if wrong:
        raise SystemExit('\n'.join(wrong))


if __name__ == '__main__':
    main()
