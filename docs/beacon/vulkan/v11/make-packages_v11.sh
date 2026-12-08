#!/bin/sh
# SPDX-License-Identifier: MIT
# Beacon: the complete Vulkan/GL hpkg set, hpkg_v11 (2026-12-07): hpkg_v10 with
#   mesa-26.2.8-108  presenter no longer sleeps in WAIT_FLIP (per-buffer free times)
# mesa_powervr-26.2.8-106, libglvnd-1.7.0-103, vulkan_loader-1.4.367-102 and
# vulkan_beacon_tests-1.4.367-102 are the hpkg_v10 packages, copied unchanged.
# Usage: make-packages_v11.sh <mesa stage (stage/mesa_wsi_v9)> <new pkg tree dir> <new out dir>
set -e
V=$HOME/beacon/vulkan
MS=$1/boot/system T=$2 O=$3
[ -d "$MS" ] && [ -n "$T" ] && [ ! -e "$T" ] && [ -n "$O" ] && [ ! -e "$O" ] \
	|| { echo "usage: $0 <mesa stage> <new tree> <new out>"; exit 1; }
PKG=$HOME/beacon/haiku/generated.riscv64/objects/linux/x86_64/release/tools/package/package
STRIP=$HOME/beacon/haiku/generated.riscv64/cross-tools-riscv64/bin/riscv64-unknown-haiku-strip
mkdir -p $O
for p in mesa_powervr-26.2.8-106 libglvnd-1.7.0-103 vulkan_loader-1.4.367-102 vulkan_beacon_tests-1.4.367-102; do
	cp $V/pkg/hpkg_v10/$p-riscv64.hpkg $O/
done
B=$T/mesa; mkdir -p $B/add-ons/opengl/egl_vendor.d $B/data/drirc.d
cp -P $MS/lib/libEGL_mesa.so.0 $MS/lib/libEGL_mesa.so.0.0.0 $B/add-ons/opengl/egl_vendor.d/
$STRIP $B/add-ons/opengl/egl_vendor.d/libEGL_mesa.so.0.0.0
cp $HOME/beacon/qt5/notes/50_mesa.json $B/add-ons/opengl/egl_vendor.d/
cp $MS/data/drirc.d/00-mesa-defaults.conf $MS/data/drirc.d/00-zink-defaults.conf $B/data/drirc.d/
mkdir -p $B/data/licenses/beacon-vulkan; cp $V/THIRD_PARTY.md $B/data/licenses/beacon-vulkan/
cp $V/notes/mesa_v11.PackageInfo $B/.PackageInfo
ver=$(awk '$1=="version"{print $2}' $V/notes/mesa_v11.PackageInfo)
$PKG create -C $B $O/mesa-$ver-riscv64.hpkg
(cd $O && sha256sum *.hpkg > SHA256SUMS && cat SHA256SUMS)
