#!/bin/sh
# SPDX-License-Identifier: MIT
# Beacon: host test of beacon_growfs' partition decision (offset math).
# Usage: run_math_test.sh <bfs_shell> <work dir> [old Beacon .mmc.image]
set -u
BFS_SHELL=$1; WORK=$2; OLD=${3:-}
HERE=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$WORK"; cd "$WORK" || exit 1
g++ -O1 -Wall -I"$HERE/../../../../../../bin" "$HERE/growfs_math_test.cpp" \
	-o growfs_math_test || exit 1
fails=0
expect() { # name, expected prefix, args...
	name=$1; want=$2; shift 2
	got=$(./growfs_math_test "$@")
	case "$got" in
		"$want"*) echo "PASS: $name: $got" ;;
		*) echo "FAIL: $name: want $want, got $got"; fails=$((fails + 1)) ;;
	esac
}
MiB=1048576
OFF=$((66560 * 1024))			# OS partition offset in the new layout
P=$((1400 * MiB))
CARD32=31914983424				# a typical "32 GB" card
# fresh 1400 MiB volume with room to 256 GiB, placed at OFF in a sparse file
truncate -s 0 new.part; truncate -s $((OFF + P)) new.part
truncate -s $P vol.img
"$BFS_SHELL" --initialize vol.img "System Disk" \
	"block_size 2048; grow_reserve 262144" > /dev/null 2>&1
dd if=vol.img of=new.part bs=1M seek=65 conv=notrunc status=none
expect "32 GB card, fresh image" "resize new_size=" new.part $OFF $P $CARD32 0
target=$(( (CARD32 / MiB * MiB) - OFF ))
expect "target ends 1 MiB aligned at the card end" "resize new_size=$target" \
	new.part $OFF $P $CARD32 0
expect "partition grown, fs not yet" "wait-reboot" new.part $OFF $target $CARD32 0
expect "card same size as image" "none" new.part $OFF $P $((OFF + P)) 0
expect "card only 20 MiB bigger" "none" new.part $OFF $P $((OFF + P + 20 * MiB)) 0
expect "another partition follows" "skip-layout" new.part $OFF $P $CARD32 1
expect "1 TB card: capped at 256 GiB" "resize new_size=$((262144 * MiB))" \
	new.part $OFF $P 1000204886016 0
expect "3 TB disk: capped (BFS limit comes before the MBR limit)" "resize new_size=$((262144 * MiB))" new.part $OFF $P \
	3000592982016 0
# plain volume: no room
truncate -s $P plain.img
"$BFS_SHELL" --initialize plain.img "Plain" "block_size 2048" > /dev/null 2>&1
expect "plain BFS (no reserve)" "skip-no-room" plain.img 0 $P $CARD32 0 $OFF
# not BFS at all
truncate -s $((2 * MiB)) zero.img
expect "not BFS" "skip-invalid" zero.img 0 $P $CARD32 0 $OFF
# grown volume (from run_host_test.sh) after the next mount: done
if [ -n "${GROWN:-}" ] && [ -f "$GROWN" ]; then
	gsize=$(stat -c %s "$GROWN")
	expect "after the fs grew" "none" "$GROWN" 0 $gsize $((OFF + gsize + 4 * MiB)) 0 $OFF
fi
# the real old Beacon image: p3 follows p2 and BFS has no room
if [ -n "$OLD" ]; then
	expect "old Beacon image (p3 after BFS)" "skip-layout" "$OLD" \
		$((65540 * 512)) $((2867200 * 512)) $CARD32 1
	expect "old Beacon image, BFS itself" "skip-no-room" "$OLD" \
		$((65540 * 512)) $((2867200 * 512)) $CARD32 0
fi
echo "math test done: $fails failure(s)"
exit $fails
