#!/bin/sh
# SPDX-License-Identifier: MIT
# Beacon: hpkgs from the board test tree (make-vktest-tarball.sh output),
# laid out like HaikuPorts (drivers in add-ons/{vulkan/icd.d,opengl/egl_vendor.d}).
# Usage: make-packages.sh <vk-test tree> <new pkg tree dir> <out dir>
set -e
V=$HOME/beacon/vulkan
S=$1 T=$2 O=$3
[ -n "$T" ] && [ ! -e "$T" ] && [ -n "$O" ] || { echo "usage: $0 <vk-test tree> <new tree> <out>"; exit 1; }
PKG=$HOME/beacon/haiku/generated.riscv64/objects/linux/x86_64/release/tools/package/package
mkdir -p $O
B=$T/libglvnd; mkdir -p $B/lib; cp -P $S/lib/libGL* $S/lib/libEGL* $S/lib/libOpenGL* $B/lib/
B=$T/vulkan_loader; mkdir -p $B/lib; cp -P $S/lib/libvulkan* $B/lib/
B=$T/mesa; mkdir -p $B/add-ons/opengl; cp -rP $S/add-ons/opengl/egl_vendor.d $B/add-ons/opengl/
B=$T/mesa_powervr; mkdir -p $B/add-ons/vulkan; cp -rP $S/add-ons/vulkan/icd.d $B/add-ons/vulkan/
B=$T/vulkan_beacon_tests; mkdir -p $B/bin $B/apps
cp $S/bin/vulkaninfo $S/bin/vkcube_beacon $B/bin/; cp $S/bin/GLTeapot $B/apps/
for p in libglvnd vulkan_loader mesa mesa_powervr vulkan_beacon_tests; do
	mkdir -p $T/$p/data/licenses/beacon-vulkan; cp $V/THIRD_PARTY.md $T/$p/data/licenses/beacon-vulkan/
	cp $V/notes/$p.PackageInfo $T/$p/.PackageInfo
	ver=$(awk '$1=="version"{print $2}' $V/notes/$p.PackageInfo)
	$PKG create -C $T/$p $O/$p-$ver-riscv64.hpkg
done
sha256sum $O/*.hpkg
