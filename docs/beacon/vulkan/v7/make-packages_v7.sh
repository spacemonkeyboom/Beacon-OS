#!/bin/sh
# SPDX-License-Identifier: MIT
# Beacon: the complete Vulkan/GL hpkg set, hpkg_v7 (2026-12-07): hpkg_v6 with
#   mesa-26.2.8-105    EGL fullscreen scan-out (dc8200_overlay scan-out
#                      buffers, flips at vsync), from mesa-26.2.8-wsi_v5
#   libglvnd-1.7.0-103 BGLView scan-out query/listener (private exports)
#                      and no debugger stop at exit() with a BGLView open
# mesa_powervr-26.2.8-104, vulkan_loader-1.4.367-102 and
# vulkan_beacon_tests-1.4.367-102 are the hpkg_v6 packages, copied unchanged
# (the pvr driver source did not change in wsi_v5).
# Usage: make-packages_v7.sh <mesa stage (ninja install of build/mesa_wsi_v5)>
#        <libglvnd stage (stage/libglvnd_scanout_v1)> <new pkg tree dir> <new out dir>
set -e
V=$HOME/beacon/vulkan
MS=$1/boot/system GS=$2/boot/system T=$3 O=$4
[ -d "$MS" ] && [ -d "$GS" ] && [ -n "$T" ] && [ ! -e "$T" ] && [ -n "$O" ] && [ ! -e "$O" ] \
	|| { echo "usage: $0 <mesa stage> <libglvnd stage> <new tree> <new out>"; exit 1; }
PKG=$HOME/beacon/haiku/generated.riscv64/objects/linux/x86_64/release/tools/package/package
STRIP=$HOME/beacon/haiku/generated.riscv64/cross-tools-riscv64/bin/riscv64-unknown-haiku-strip
mkdir -p $O
for p in mesa_powervr-26.2.8-104 vulkan_loader-1.4.367-102 vulkan_beacon_tests-1.4.367-102; do
	cp $V/pkg/hpkg_v6/$p-riscv64.hpkg $O/
done
# mesa: the EGL vendor driver (as v6)
B=$T/mesa; mkdir -p $B/add-ons/opengl/egl_vendor.d $B/data/drirc.d
cp -P $MS/lib/libEGL_mesa.so.0 $MS/lib/libEGL_mesa.so.0.0.0 $B/add-ons/opengl/egl_vendor.d/
$STRIP $B/add-ons/opengl/egl_vendor.d/libEGL_mesa.so.0.0.0
cp $HOME/beacon/qt5/notes/50_mesa.json $B/add-ons/opengl/egl_vendor.d/
cp $MS/data/drirc.d/00-mesa-defaults.conf $MS/data/drirc.d/00-zink-defaults.conf $B/data/drirc.d/
# libglvnd: the runtime libraries only (as hpkg_v4)
B=$T/libglvnd; mkdir -p $B/lib
for l in libEGL.so.1 libEGL.so.1.1.0 libGL.so.1 libGL.so.1.0.0 libGLdispatch.so.0 \
		libGLdispatch.so.0.0.0 libGLESv1_CM.so.1 libGLESv1_CM.so.1.2.0 libGLESv2.so.2 \
		libGLESv2.so.2.1.0 libOpenGL.so.0 libOpenGL.so.0.0.0; do
	cp -P $GS/lib/$l $B/lib/
done
for l in $B/lib/*.so.*.*; do $STRIP $l; done
for p in mesa libglvnd; do
	mkdir -p $T/$p/data/licenses/beacon-vulkan; cp $V/THIRD_PARTY.md $T/$p/data/licenses/beacon-vulkan/
	cp $V/notes/${p}_v7.PackageInfo $T/$p/.PackageInfo
	ver=$(awk '$1=="version"{print $2}' $V/notes/${p}_v7.PackageInfo)
	$PKG create -C $T/$p $O/$p-$ver-riscv64.hpkg
done
(cd $O && sha256sum *.hpkg > SHA256SUMS && cat SHA256SUMS)
