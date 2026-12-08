#!/bin/sh
# SPDX-License-Identifier: MIT
# Beacon: Haiku Vulkan WSI checks on the board (run from ~/vk-test/wsi).
# Each app runs a fixed time, a screenshot is taken while it runs, then it is
# asked to quit ("hey <app> quit"; no kill). Logs + PNGs go to ./logs.
# Usage: sh vk-wsi-board-test.sh [app ...]   apps: vkcube triangle gears computenbody occlusionquery
cd "$(dirname "$0")"
. ./env.sh
mkdir -p logs
export HAIKU_VK_FPS=1
run() { # name seconds command...
	n=$1 s=$2; shift 2
	echo "== $n: $*"
	"$@" > logs/$n.log 2>&1 &
	p=$!
	sleep $s
	screenshot -s logs/$n.png >/dev/null 2>&1
	sleep 3
	if kill -0 $p 2>/dev/null; then hey "$(basename $1)" quit >/dev/null 2>&1 || true; fi
	i=0; while kill -0 $p 2>/dev/null && [ $i -lt 10 ]; do sleep 1; i=$((i+1)); done
	kill -0 $p 2>/dev/null && echo "$n: still running after quit request (pid $p)"
	wait $p; echo "$n: exit $?"; tail -5 logs/$n.log
}
SR=$PWD/samples
for a in ${@:-vkcube triangle gears computenbody occlusionquery}; do
	case $a in
	vkcube) run vkcube 12 vkcube --wsi haiku ;;
	*) run $a 15 $SR/bin/$a -rp $SR ;;
	esac
done
