#!/bin/sh
# SPDX-License-Identifier: MIT
# Beacon: the complete Vulkan/GL hpkg set for the Beacon 0.7 image (hpkg_v4),
# working with no environment variables:
#   libglvnd-1.7.0-102      libGL/libEGL/... (binaries as hpkg_v2)
#   mesa-26.2.8-101         EGL vendor driver (zink default on the JH7110,
#                           softpipe fallback) + data/drirc.d
#   mesa_powervr-26.2.8-102 pvr ICD, accepted on the BXE-4-32 without
#                           PVR_I_WANT_A_BROKEN_VULKAN_DRIVER
#   vulkan_loader-1.4.367-102, vulkan_beacon_tests-1.4.367-102 (as hpkg_v3)
# Default search paths: Vulkan loader = add-ons/vulkan/icd.d of every add-ons
# directory (find_paths B_FIND_PATH_ADD_ONS_DIRECTORY); libglvnd =
# {~/config,/boot/system}/{non-packaged/,}add-ons/opengl/egl_vendor.d.
# Usage: make-packages_v4.sh <mesa stage (build-mesa-wsi_v2.sh DESTDIR)> <new pkg tree dir> <new out dir>
set -e
V=$HOME/beacon/vulkan
MS=$1/boot/system T=$2 O=$3
[ -d "$MS" ] && [ -n "$T" ] && [ ! -e "$T" ] && [ -n "$O" ] && [ ! -e "$O" ] || { echo "usage: $0 <mesa stage> <new tree> <new out>"; exit 1; }
PKG=$HOME/beacon/haiku/generated.riscv64/objects/linux/x86_64/release/tools/package/package
STRIP=$HOME/beacon/haiku/generated.riscv64/cross-tools-riscv64/bin/riscv64-unknown-haiku-strip
V2=$V/pkg/hpkg_v2_tree V3=$V/pkg/hpkg_v3_tree
mkdir -p $O
B=$T/libglvnd; mkdir -p $B/lib; cp -P $V2/libglvnd/lib/* $B/lib/
B=$T/vulkan_loader; mkdir -p $B/lib; cp -P $V3/vulkan_loader/lib/* $B/lib/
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
B=$T/vulkan_beacon_tests; mkdir -p $B; cp -rP $V3/vulkan_beacon_tests/bin $V3/vulkan_beacon_tests/apps $B/
for p in libglvnd vulkan_loader mesa mesa_powervr vulkan_beacon_tests; do
	mkdir -p $T/$p/data/licenses/beacon-vulkan; cp $V/THIRD_PARTY.md $T/$p/data/licenses/beacon-vulkan/
	cp $V/notes/${p}_v4.PackageInfo $T/$p/.PackageInfo
	ver=$(awk '$1=="version"{print $2}' $V/notes/${p}_v4.PackageInfo)
	$PKG create -C $T/$p $O/$p-$ver-riscv64.hpkg
done
(cd $O && sha256sum *.hpkg > SHA256SUMS && cat SHA256SUMS)
