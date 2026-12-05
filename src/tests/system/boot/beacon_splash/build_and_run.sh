#!/bin/sh
# SPDX-License-Identifier: MIT
# Builds and runs the boot splash panel host test.
#   build_and_run.sh [HAIKU_TREE]   (default: four levels up)
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
TREE=${1:-$HERE/../../../../..}
OUT=${OUT:-${TMPDIR:-/tmp}/beacon_splash_test}
mkdir -p "$OUT"
c++ -std=c++17 -O1 -Wall -Wno-unused-function -Wno-unused-variable -I"$HERE/shim" \
	-I"$TREE/headers/private/kernel" -o "$OUT/bsp_host_test" \
	"$HERE/bsp_host_test.cpp" -lz
"$OUT/bsp_host_test" --selftest
echo "binary: $OUT/bsp_host_test"
