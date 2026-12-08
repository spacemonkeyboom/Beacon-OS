#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Beacon games: which live HaikuPorts riscv64 packages are needed (on top of
# the board image's packages) to satisfy the given requirements.
# Usage: resolve-live.py <live listing.txt> <board-packages-info.txt> req...
import re, sys
def parse(path, filemarks=False):
    pk, cur = {}, None
    for line in open(path, errors='replace'):
        s = line.strip()
        if line.startswith('\tname: ') or (filemarks and s.startswith('name: ')):
            cur = s.split(': ', 1)[1]; pk[cur] = {'prov': [], 'req': []}
        elif cur and s.startswith('provides: '):
            pk[cur]['prov'].append(s[10:].split()[0])
        elif cur and s.startswith('requires: '):
            pk[cur]['req'].append(re.split(r'[\s>=<]', s[10:])[0])
    return pk
live = parse(sys.argv[1]); board = parse(sys.argv[2], True)
bprov = {p for v in board.values() for p in v['prov']} | set(board)
need, chosen, todo = set(), [], list(sys.argv[3:])
while todo:
    r = todo.pop()
    if r in need or r in bprov or r.startswith('haiku'): continue
    need.add(r)
    cands = [n for n, v in live.items() if (r in v['prov'] or n == r) and not n.endswith(('_devel', '_debuginfo', '_source', '_doc'))]
    if not cands: print('UNSATISFIED', r); continue
    n = sorted(cands)[0]
    if n not in chosen:
        chosen.append(n); print('need', n, 'for', r); todo += live[n]['req']
print('PACKAGES:', ' '.join(chosen))
