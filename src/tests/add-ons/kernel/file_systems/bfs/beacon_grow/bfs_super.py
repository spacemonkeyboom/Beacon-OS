#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Beacon: print the BFS super block of a volume (file, optional byte offset).
# Usage: bfs_super.py <file> [offset]   -> one line "key=value ..."
import struct, sys

f = open(sys.argv[1], 'rb')
off = int(sys.argv[2]) if len(sys.argv) > 2 else 0
f.seek(off + 512)
sb = f.read(512)
(m1, bo, bs, bsh, nb, ub, isz, m2, bpag, agsh, nags, flags) = \
    struct.unpack('<iiIIqqiiiiii', sb[32:88])
ag, st, ln = struct.unpack('<iHH', sb[88:96])
ls, le = struct.unpack('<qq', sb[96:112])
logstart = (ag << agsh) + st
bitmap = (nb + bs * 8 - 1) // (bs * 8)
print("name=%s block_size=%d num_blocks=%d used=%d ags=%d ag_shift=%d "
      "bitmap_blocks=%d log_start=%d log_len=%d gap=%d log_ptr=%d/%d "
      "size_mib=%d max_mib=%d" % (
          sb[:32].rstrip(b'\0').decode(), bs, nb, ub, nags, agsh, bitmap,
          logstart, ln, logstart - 1 - nags * bpag, ls, le,
          nb * bs >> 20,
          min((logstart - 1) // bpag, 65535) * (1 << agsh) * bs >> 20))
