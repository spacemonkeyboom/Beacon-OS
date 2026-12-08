#!/bin/sh
# SPDX-License-Identifier: MIT
# Beacon: the complete Vulkan/GL hpkg set, hpkg_v9 (2026-12-07): hpkg_v8 with
#   mesa_powervr-26.2.8-106  transfer jobs free the memory of their previous
#                            submission (GPU memory leak with the Haiku WSI's
#                            reused copy command buffers); PVR_HAIKU_LEAKLOG
# mesa-26.2.8-106, libglvnd-1.7.0-103, vulkan_loader-1.4.367-102 and
# vulkan_beacon_tests-1.4.367-102 are the hpkg_v8 packages, copied unchanged.
# Usage: make-packages_v9.sh <mesa stage (stage/mesa_wsi_v7)> <new pkg tree dir> <new out dir>
set -e
V=$HOME/beacon/vulkan
MS=$1/boot/system T=$2 O=$3
[ -d "$MS" ] && [ -n "$T" ] && [ ! -e "$T" ] && [ -n "$O" ] && [ ! -e "$O" ] \
	|| { echo "usage: $0 <mesa stage> <new tree> <new out>"; exit 1; }
PKG=$HOME/beacon/haiku/generated.riscv64/objects/linux/x86_64/release/tools/package/package
STRIP=$HOME/beacon/haiku/generated.riscv64/cross-tools-riscv64/bin/riscv64-unknown-haiku-strip
mkdir -p $O
for p in mesa-26.2.8-106 libglvnd-1.7.0-103 vulkan_loader-1.4.367-102 vulkan_beacon_tests-1.4.367-102; do
	cp $V/pkg/hpkg_v8/$p-riscv64.hpkg $O/
done
B=$T/mesa_powervr; mkdir -p $B/add-ons/vulkan/icd.d $B/develop/headers/vulkan
cp $MS/lib/libvulkan_powervr_mesa.so $B/add-ons/vulkan/icd.d/; $STRIP $B/add-ons/vulkan/icd.d/libvulkan_powervr_mesa.so
sed 's#"library_path": "[^"]*"#"library_path": "./libvulkan_powervr_mesa.so"#' \
	$MS/add-ons/vulkan/icd.d/powervr_mesa_icd.riscv64.json > $B/add-ons/vulkan/icd.d/powervr_mesa_icd.riscv64.json
cp $MS/develop/headers/vulkan/vk_haiku_surface.h $B/develop/headers/vulkan/
mkdir -p $B/data/licenses/beacon-vulkan; cp $V/THIRD_PARTY.md $B/data/licenses/beacon-vulkan/
cp $V/notes/mesa_powervr_v9.PackageInfo $B/.PackageInfo
ver=$(awk '$1=="version"{print $2}' $V/notes/mesa_powervr_v9.PackageInfo)
$PKG create -C $B $O/mesa_powervr-$ver-riscv64.hpkg
(cd $O && sha256sum *.hpkg > SHA256SUMS && cat SHA256SUMS)
