#!/bin/sh
# SPDX-License-Identifier: MIT
# Beacon: end-to-end host test on a whole SD image made by the new MMCImage
# layout: "write" it to a bigger card (truncate), apply beacon_growfs'
# decision to MBR entry 2 (what _kern_resize_partition does on the board),
# then mount partition 2 with bfs_shell (the BFS grow-at-mount code) and check.
# Usage: run_chain_test.sh <bfs_shell> <sd image (new layout)> <work dir>
set -u
BFS_SHELL=$1; SRC=$2; WORK=$3
HERE=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$WORK"; cd "$WORK" || exit 1
fails=0
cp --sparse=always "$SRC" card.img
CARD=$((4 * 1024 * 1024 * 1024))
truncate -s $CARD card.img
before1=$(dd if=card.img bs=512 skip=4 count=65536 status=none | sha256sum)
before3=$(dd if=card.img bs=512 skip=67584 count=65536 status=none | sha256sum)
read off size <<E
$(python3 -c "
import struct
d=open('card.img','rb').read(512)
e=d[446+16:446+32]; s,n=struct.unpack('<II',e[8:16]); print(s*512, n*512)")
E
g++ -O1 -I"$HERE/../../../../../../bin" "$HERE/growfs_math_test.cpp" -o mt || exit 1
dec=$(./mt card.img $off $size $CARD 0)
echo "decision: $dec"
new=$(echo "$dec" | sed -n 's/^resize new_size=\([0-9]*\).*/\1/p')
[ -n "$new" ] || { echo "FAIL: no resize decision"; exit 1; }
python3 -c "
import struct
f=open('card.img','r+b'); d=bytearray(f.read(512))
o=446+16; d[o+12:o+16]=struct.pack('<I', $new//512)
f.seek(0); f.write(d)"
/sbin/sfdisk -d card.img | grep "card.img[123]"
end=$((off + new))
out=$(printf 'info\ncheckfs\nexit\n' | "$BFS_SHELL" --start-offset $off --end-offset $end card.img 2>&1)
echo "$out" | grep "growing\|grown"
echo "$out" | grep -q "^[[:space:]]*0 blocks could be freed" && echo "PASS: checkfs" \
	|| { echo "FAIL: checkfs"; fails=$((fails+1)); }
dd if=card.img bs=1 skip=$off count=1024 status=none > sb.bin
python3 "$HERE/bfs_super.py" sb.bin
sz=$(python3 "$HERE/bfs_super.py" sb.bin | tr ' ' '\n' | sed -n 's/^size_mib=//p')
[ "$sz" -ge $(( (new >> 20) - 32 )) ] && echo "PASS: BFS fills partition 2 ($sz MiB)" \
	|| { echo "FAIL: BFS is $sz MiB"; fails=$((fails+1)); }
[ "$before1" = "$(dd if=card.img bs=512 skip=4 count=65536 status=none | sha256sum)" ] \
	&& echo "PASS: EFI partition untouched" || { echo "FAIL: EFI changed"; fails=$((fails+1)); }
[ "$before3" = "$(dd if=card.img bs=512 skip=67584 count=65536 status=none | sha256sum)" ] \
	&& echo "PASS: VF2 FAT partition untouched" || { echo "FAIL: VF2 FAT changed"; fails=$((fails+1)); }
dec2=$(./mt card.img $off $new $CARD 0)
case "$dec2" in none*) echo "PASS: next boot decision: $dec2" ;;
	*) echo "FAIL: next boot decision: $dec2"; fails=$((fails+1)) ;; esac
echo "chain test done: $fails failure(s)"
exit $fails
