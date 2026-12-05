#!/bin/sh
# SPDX-License-Identifier: MIT
# Beacon host test for the fill-the-card feature (docs/beacon/FILL-CARD.md).
# Runs the real BFS code (bfs_shell, built from the same Volume.cpp the kernel
# uses) against sparse image files grown with truncate, and the partition math
# of beacon_growfs (beacon_growfs_math.h) via a small host program.
#
# Usage: run_host_test.sh <bfs_shell> <work dir>
set -u
BFS_SHELL=$1
WORK=$2
HERE=$(cd "$(dirname "$0")" && pwd)
SUPER="python3 $HERE/bfs_super.py"
mkdir -p "$WORK"
cd "$WORK" || exit 1
fails=0
ok() { echo "PASS: $*"; }
bad() { echo "FAIL: $*"; fails=$((fails + 1)); }
field() { $SUPER "$1" | tr ' ' '\n' | sed -n "s/^$2=//p"; }
shell() { # image, commands...
	img=$1; shift
	printf '%s\n' "$@" exit | "$BFS_SHELL" "$img" 2>&1
}
checkfs() {
	out=$(shell "$1" checkfs)
	echo "$out" | grep -q "^[[:space:]]*0 blocks could be freed" \
		&& ! echo "$out" | grep -qi "error\|corrupt\|invalid\|not reserved" \
		|| { echo "$out" | tail -20; return 1; }
}

# --- 1. a volume made like the Beacon image: 1400 MiB, room to 256 GiB
rm -f grow.img
truncate -s 1400M grow.img
"$BFS_SHELL" --initialize grow.img "System Disk" \
	"block_size 2048; grow_reserve 262144" > init.log 2>&1
[ "$(field grow.img gap)" -gt 0 ] && ok "image has a reserved gap: $($SUPER grow.img)" \
	|| bad "no gap after grow_reserve"
# some content, spread over the volume
shell grow.img "mkdir /myfs/data" "cp -r :/usr/include /myfs/data/include" \
	"cp -r :/usr/share/doc /myfs/data/doc" > fill.log
checkfs grow.img && ok "checkfs before growing" || bad "checkfs before growing"
used_before=$(field grow.img used)

# poison the reserved gap (old bitmap end .. log start) to prove the grow
# zeroes the new bitmap blocks itself and the old volume never reads them
gapstart=$(( $(field grow.img ags) + 1 ))
gaplen=$(field grow.img gap)
python3 -c "
import sys
f=open('grow.img','r+b'); f.seek($gapstart*2048); f.write(b'\xff'*($gaplen*2048))"
checkfs grow.img && ok "old volume ignores a garbage-filled gap" \
	|| bad "garbage in the gap upset the old volume"

# --- 2. the partition got bigger (a 32 GB card): mount grows the volume
truncate -s 29800M grow.img
shell grow.img info > mount1.log
[ "$(field grow.img size_mib)" -ge 29700 ] \
	&& ok "grown at mount: $($SUPER grow.img)" \
	|| { bad "not grown: $($SUPER grow.img)"; cat mount1.log | tail; }
grep -q "growing volume" mount1.log && ok "grow logged" || bad "no grow log line"
[ "$(field grow.img used)" -eq "$used_before" ] && ok "used blocks unchanged" \
	|| bad "used blocks changed $used_before -> $(field grow.img used)"
checkfs grow.img && ok "checkfs after growing" || bad "checkfs after growing"

# --- 3. the new space is usable: write well past the old end
dd if=/dev/urandom of=big.bin bs=1M count=1000 status=none
shell grow.img "cp :big.bin /myfs/big1" "cp :big.bin /myfs/big2" > big.log
echo "$(shell grow.img 'ls -l /myfs')" | grep -q big2 \
	&& ok "wrote 2 GB (more than the old volume)" || bad "big copy failed"
shell grow.img "cat /myfs/big2" | head -c 0
cmp_out=$(printf 'cp /myfs/big2 :big.back\nexit\n' | "$BFS_SHELL" grow.img > /dev/null 2>&1; cmp big.bin big.back && echo same)
[ "$cmp_out" = same ] && ok "data read back intact" || bad "data differs"
rm -f big.back
checkfs grow.img && ok "checkfs after filling" || bad "checkfs after filling"

# --- 4. idempotent: mounting again changes nothing
before=$($SUPER grow.img)
shell grow.img info > mount2.log
[ "$before" = "$($SUPER grow.img)" ] && ! grep -q "growing volume" mount2.log \
	&& ok "second mount is a no-op" || bad "second mount changed the volume"

# --- 5. a normal BFS volume (no gap) is never touched
rm -f plain.img
truncate -s 1400M plain.img
"$BFS_SHELL" --initialize plain.img "Plain" "block_size 2048" > /dev/null 2>&1
truncate -s 8000M plain.img
shell plain.img info > plain.log
[ "$(field plain.img size_mib)" -eq 1400 ] && ok "plain volume left alone" \
	|| bad "plain volume was changed"

# --- 6. a card bigger than the reservation: grows to the reserve limit only
rm -f cap.img
truncate -s 1400M cap.img
"$BFS_SHELL" --initialize cap.img "Cap" "block_size 2048; grow_reserve 4096" \
	> /dev/null 2>&1
truncate -s 20000M cap.img
shell cap.img info > cap.log
sz=$(field cap.img size_mib)
[ "$sz" -le 4096 ] && [ "$sz" -gt 1400 ] && ok "capped at the reserve: ${sz} MiB" \
	|| bad "cap wrong: $sz MiB"
checkfs cap.img && ok "checkfs capped volume" || bad "checkfs capped volume"

# --- 7. read-only mount does not grow (kernel path, not testable in bfs_shell;
#        covered by the IsReadOnly() check in Volume::Mount)

# --- 8. too small a difference (< 1 allocation group) is ignored
rm -f small.img
truncate -s 1400M small.img
"$BFS_SHELL" --initialize small.img "Small" "block_size 2048; grow_reserve 262144" \
	> /dev/null 2>&1
truncate -s 1420M small.img
shell small.img info > /dev/null
[ "$(field small.img size_mib)" -eq 1400 ] && ok "tiny growth ignored" \
	|| bad "tiny growth applied"

# --- 9. not unmounted cleanly (log holds transactions): grows after the
#        replay (bug seen 2026-12-04 on the Orange Pi RV: the grow was skipped
#        on every boot after a power cut / hang at shutdown). A dirty log is
#        caught by copying the image while bfs_shell is writing.
rm -f dirty.img dirty_snap.img
truncate -s 1400M dirty.img
"$BFS_SHELL" --initialize dirty.img "Dirty" "block_size 2048; grow_reserve 262144" \
	> /dev/null 2>&1
printf 'cp -r :/usr/include /myfs/inc\nexit\n' | "$BFS_SHELL" dirty.img \
	> /dev/null 2>&1 &
writer=$!
caught=no
for i in $(seq 1 100); do
	sleep 0.2
	cp --sparse=always dirty.img dirty_snap.img 2>/dev/null || continue
	lp=$(field dirty_snap.img log_ptr)
	if [ -n "$lp" ] && [ "${lp%/*}" != "${lp#*/}" ]; then caught=yes; break; fi
	kill -0 $writer 2>/dev/null || break
done
wait $writer
if [ $caught = yes ]; then
	truncate -s 8000M dirty_snap.img
	shell dirty_snap.img info > dirty.log
	grep -q "Replay log" dirty.log && [ "$(field dirty_snap.img size_mib)" -ge 7900 ] \
		&& ok "dirty log: replayed, then grown ($(field dirty_snap.img log_ptr))" \
		|| { bad "dirty log: not grown: $($SUPER dirty_snap.img)"; grep -v "replay block" dirty.log | tail; }
	checkfs dirty_snap.img && ok "checkfs after dirty-log grow" \
		|| bad "checkfs after dirty-log grow"
else
	echo "SKIP: could not catch a dirty log (writer too fast)"
fi
rm -f dirty_snap.img

rm -f big.bin
echo "host test done: $fails failure(s)"
exit $fails
