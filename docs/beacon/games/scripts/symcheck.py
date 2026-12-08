#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Beacon games: check that every undefined (non-weak) dynamic symbol of the
# given ELF files is defined by a library they NEED (searched transitively in
# the given library dirs, e.g. a copy of the board's /boot/system/lib).
# Usage: symcheck.py -L dir [-L dir...] elf...
import subprocess, sys, os, re
RE = os.path.expanduser('~/beacon/haiku/generated.riscv64/cross-tools-riscv64/bin/riscv64-unknown-haiku-readelf')
dirs, files = [], []
a = sys.argv[1:]
while a:
    x = a.pop(0)
    if x == '-L': dirs.append(a.pop(0))
    else: files.append(x)
cache = {}
def find(lib):
    for d in dirs:
        p = os.path.join(d, lib)
        if os.path.exists(p): return p
def info(p):
    if p in cache: return cache[p]
    out = subprocess.run([RE, '-W', '--dyn-syms', '-d', p], capture_output=True, text=True).stdout
    needed = re.findall(r'\(NEEDED\)\s+Shared library: \[(.+?)\]', out)
    defs, undef = set(), set()
    for l in out.splitlines():
        f = l.split()
        if len(f) >= 8 and f[0].endswith(':') and f[0][:-1].isdigit():
            name = f[7].split('@')[0]
            if f[6] == 'UND':
                if f[4] != 'WEAK' and name: undef.add(name)
            elif f[4] in ('GLOBAL', 'WEAK', 'UNIQUE'):
                defs.add(name)
    cache[p] = (needed, defs, undef); return cache[p]
bad = 0
for f in files:
    needed, defs, undef = info(f)
    seen, q, alldefs, missing_libs = set(), list(needed), set(defs), []
    while q:
        n = q.pop(0)
        if n in seen: continue
        seen.add(n); p = find(n)
        if not p: missing_libs.append(n); continue
        nd, d, _ = info(p); alldefs |= d; q += nd
    miss = sorted(undef - alldefs)
    if missing_libs or miss:
        bad = 1
        print('%s: missing libs %s; unresolved %d: %s' % (f, missing_libs, len(miss), ' '.join(miss[:30])))
    else:
        print('%s: ok (%d libs)' % (f, len(seen)))
sys.exit(bad)
