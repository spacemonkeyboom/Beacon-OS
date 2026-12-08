#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Beacon games: version-aware check that every requirement of the packages in
# a folder (and, transitively, of any HaikuPorts package added for them) is
# met by the image's packages plus that folder. Prints what is missing and
# which live HaikuPorts package would satisfy it.
# Usage: resolve-pkgdir.py <pkg dir> <board-packages-info.txt> <live listing.txt>
#   (package tool from $PKGTOOL, run with the build's LD_LIBRARY_PATH)
import glob, os, re, subprocess, sys

def vkey(v):
    # Haiku-ish version order: compare numeric/alpha runs of the main part
    # (before '-revision'); '~' sorts before anything.
    v = v.split('-')[0]
    out = []
    for part in re.findall(r'~|\d+|[A-Za-z]+', v):
        if part == '~':
            out.append((-1, 0, ''))
        elif part.isdigit():
            out.append((1, int(part), ''))
        else:
            out.append((0, 0, part))
    return out

def parse_items(lines):
    """name -> {'prov': [(name, ver, compat)], 'req': [(name, op, ver)]}"""
    pk, cur = {}, None
    for line in lines:
        s = line.strip()
        if s.startswith('name: ') and (line.startswith('\tname: ') or line.startswith('name: ')):
            cur = s[6:]
            pk[cur] = {'prov': [], 'req': [], 'version': ''}
        elif cur is None:
            continue
        elif s.startswith('version: '):
            pk[cur]['version'] = s[9:]
        elif s.startswith('provides: '):
            m = re.match(r'(\S+)(?:\s*=\s*(\S+))?(?:\s*\(compatible\s*>=\s*(\S+)\))?', s[10:])
            pk[cur]['prov'].append((m.group(1), m.group(2), m.group(3)))
        elif s.startswith('requires: '):
            m = re.match(r'([^\s<>=!]+)\s*(>=|<=|==|=|<|>|!=)?\s*(\S+)?', s[10:])
            pk[cur]['req'].append((m.group(1), m.group(2), m.group(3)))
    return pk

def satisfies(prov, req):
    pname, pver, compat = prov
    rname, op, rver = req
    if pname != rname:
        return False
    if not op or not rver:
        return True
    if pver is None:
        return False
    a, b = vkey(pver), vkey(rver)
    if op == '>=':
        return a >= b
    if op == '>':
        return a > b
    if op in ('=', '=='):
        return a == b
    if op == '<':
        return a < b
    if op == '<=':
        return a <= b
    return True

def main():
    pkgdir, boardinfo, listing = sys.argv[1:4]
    pkgtool = os.environ['PKGTOOL']
    ours = {}
    for f in sorted(glob.glob(os.path.join(pkgdir, '*.hpkg'))):
        out = subprocess.run([pkgtool, 'list', '-i', f], capture_output=True, text=True).stdout
        ours.update(parse_items(out.splitlines()))
    board = parse_items(open(boardinfo, errors='replace'))
    live = parse_items(open(listing, errors='replace'))
    have = {}
    for name, v in list(board.items()) + list(ours.items()):
        have[name] = v
    def met(req):
        if req[0] in have and not req[1]:
            return True
        for v in have.values():
            for p in v['prov']:
                if satisfies(p, req):
                    return True
        return False
    todo = [(n, r) for n, v in ours.items() for r in v['req']]
    add, bad = [], []
    while todo:
        who, req = todo.pop()
        if met(req):
            continue
        cands = [(n, v) for n, v in live.items()
                 if not n.endswith(('_devel', '_debuginfo', '_source', '_doc'))
                 and any(satisfies(p, req) for p in v['prov'])]
        if not cands:
            bad.append((who, req))
            continue
        n, v = sorted(cands, key=lambda c: vkey(c[1]['version']))[-1]
        add.append('%s-%s (for %s: %s)' % (n, v['version'], who, ' '.join(x for x in req if x)))
        have[n] = v
        todo += [(n, r) for r in v['req']]
    for a in add:
        print('ADD', a)
    for who, req in bad:
        print('UNSATISFIED', who, ' '.join(x for x in req if x))
    print('checked %d packages; %d to add, %d unsatisfied' % (len(ours), len(add), len(bad)))
    sys.exit(1 if add or bad else 0)

main()
