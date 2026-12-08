#!/bin/sh
# SPDX-License-Identifier: MIT
# Beacon: hpkgs with the Haiku Vulkan WSI (hpkg_v3): vulkan_loader-101,
# mesa_powervr-101 (+ vk_haiku_surface.h), vulkan_beacon_tests-101 (+ stock
# vkcube, Sascha Willems samples). libglvnd and mesa (EGL) stay at hpkg_v2.
# Usage: make-packages-wsi.sh <vk-test wsi tree> <pvr driver .so> <new pkg tree dir> <out dir>
set -e
V=$HOME/beacon/vulkan
S=$1 DRV=$2 T=$3 O=$4
[ -n "$T" ] && [ ! -e "$T" ] && [ -n "$O" ] && [ ! -e "$O" ] || { echo "usage: $0 <tree> <driver> <new tree> <new out>"; exit 1; }
PKG=$HOME/beacon/haiku/generated.riscv64/objects/linux/x86_64/release/tools/package/package
STRIP=$HOME/beacon/haiku/generated.riscv64/cross-tools-riscv64/bin/riscv64-unknown-haiku-strip
mkdir -p $O
B=$T/vulkan_loader; mkdir -p $B/lib; cp -P $S/lib/libvulkan* $B/lib/
B=$T/mesa_powervr; mkdir -p $B/add-ons/vulkan $B/develop/headers/vulkan
cp -rP $S/add-ons/vulkan/icd.d $B/add-ons/vulkan/
cp $DRV $B/add-ons/vulkan/icd.d/libvulkan_powervr_mesa.so; $STRIP $B/add-ons/vulkan/icd.d/libvulkan_powervr_mesa.so
cp $S/develop/headers/vulkan/vk_haiku_surface.h $B/develop/headers/vulkan/
B=$T/vulkan_beacon_tests; mkdir -p $B/bin $B/apps
cp $S/bin/vulkaninfo $S/bin/vkcube_beacon $S/bin/vkcube $B/bin/; cp $S/bin/GLTeapot $B/apps/
cp -r $S/samples $B/apps/vulkan-samples
for p in vulkan_loader mesa_powervr vulkan_beacon_tests; do
	mkdir -p $T/$p/data/licenses/beacon-vulkan; cp $V/THIRD_PARTY.md $T/$p/data/licenses/beacon-vulkan/
	cp $V/notes/${p}_wsi.PackageInfo $T/$p/.PackageInfo
	ver=$(awk '$1=="version"{print $2}' $V/notes/${p}_wsi.PackageInfo)
	$PKG create -C $T/$p $O/$p-$ver-riscv64.hpkg
done
sha256sum $O/*.hpkg
