#!/bin/sh
# SPDX-License-Identifier: MIT
# Beacon: the complete Vulkan/GL hpkg set, hpkg_v6 (2026-12-07): hpkg_v5 with
#   mesa-26.2.8-103         EGL: pipelined presentation (presenter thread,
#                           three shared frames), depth/stencil dropped at swap
#   mesa_powervr-26.2.8-104 pvr: asynchronous winsys submits, opaque fragment
#                           shaders for static one-sample state, no
#                           VK_EXT_color_write_enable on Haiku, PVR_HAIKU_JOBLOG
# libglvnd-1.7.0-102, vulkan_loader-1.4.367-102 and
# vulkan_beacon_tests-1.4.367-102 are the hpkg_v4 packages (as in v5), copied unchanged.
# Usage: make-packages_v6.sh <mesa stage (ninja install of build/mesa_wsi_v4)> <new pkg tree dir> <new out dir>
set -e
V=$HOME/beacon/vulkan
MS=$1/boot/system T=$2 O=$3
[ -d "$MS" ] && [ -n "$T" ] && [ ! -e "$T" ] && [ -n "$O" ] && [ ! -e "$O" ] || { echo "usage: $0 <mesa stage> <new tree> <new out>"; exit 1; }
PKG=$HOME/beacon/haiku/generated.riscv64/objects/linux/x86_64/release/tools/package/package
STRIP=$HOME/beacon/haiku/generated.riscv64/cross-tools-riscv64/bin/riscv64-unknown-haiku-strip
mkdir -p $O
for p in libglvnd-1.7.0-102 vulkan_loader-1.4.367-102 vulkan_beacon_tests-1.4.367-102; do
	cp $V/pkg/hpkg_v4/$p-riscv64.hpkg $O/
done
B=$T/mesa; mkdir -p $B/add-ons/opengl/egl_vendor.d $B/data/drirc.d
cp -P $MS/lib/libEGL_mesa.so.0 $MS/lib/libEGL_mesa.so.0.0.0 $B/add-ons/opengl/egl_vendor.d/
$STRIP $B/add-ons/opengl/egl_vendor.d/libEGL_mesa.so.0.0.0
cp $HOME/beacon/qt5/notes/50_mesa.json $B/add-ons/opengl/egl_vendor.d/
cp $MS/data/drirc.d/00-mesa-defaults.conf $MS/data/drirc.d/00-zink-defaults.conf $B/data/drirc.d/
B=$T/mesa_powervr; mkdir -p $B/add-ons/vulkan/icd.d $B/develop/headers/vulkan
cp $MS/lib/libvulkan_powervr_mesa.so $B/add-ons/vulkan/icd.d/; $STRIP $B/add-ons/vulkan/icd.d/libvulkan_powervr_mesa.so
sed 's#"library_path": "[^"]*"#"library_path": "./libvulkan_powervr_mesa.so"#' \
	$MS/add-ons/vulkan/icd.d/powervr_mesa_icd.riscv64.json > $B/add-ons/vulkan/icd.d/powervr_mesa_icd.riscv64.json
cp $MS/develop/headers/vulkan/vk_haiku_surface.h $B/develop/headers/vulkan/
for p in mesa mesa_powervr; do
	mkdir -p $T/$p/data/licenses/beacon-vulkan; cp $V/THIRD_PARTY.md $T/$p/data/licenses/beacon-vulkan/
	cp $V/notes/${p}_v6.PackageInfo $T/$p/.PackageInfo
	ver=$(awk '$1=="version"{print $2}' $V/notes/${p}_v6.PackageInfo)
	$PKG create -C $T/$p $O/$p-$ver-riscv64.hpkg
done
(cd $O && sha256sum *.hpkg > SHA256SUMS && cat SHA256SUMS)
