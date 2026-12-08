#!/bin/sh
# SPDX-License-Identifier: MIT
# Beacon: cross-build Haiku's GLTeapot (src/apps/glteapot, unchanged) against
# libglvnd's libGL, with a gluPerspective shim instead of GLU.
set -e
V=$HOME/beacon/vulkan
S=$HOME/beacon/haiku/src/apps/glteapot
CT=$HOME/beacon/haiku/generated.riscv64/cross-tools-riscv64/bin/riscv64-unknown-haiku-
T=$HOME/beacon/haiku/generated.riscv64/objects/linux/x86_64/release/tools
SR=$V/sysroot H=$SR/boot/system/develop/headers
O=$V/testapp/glteapot/out; mkdir -p $O
${CT}g++ --sysroot=$SR -O2 -o $O/GLTeapot $S/*.cpp -I$S -I$V/testapp/glteapot/glu-shim \
	-I$H/os/opengl -I$H/private/shared \
	-lGL -lbe -lgame -llocalestub -lgcc_s
$T/rc/rc -o $O/GLTeapot.rsrc $S/GLTeapot.rdef
$T/xres -o $O/GLTeapot $O/GLTeapot.rsrc
ls -la $O/GLTeapot
