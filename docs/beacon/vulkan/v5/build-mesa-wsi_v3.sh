#!/bin/sh
# SPDX-License-Identifier: MIT
# Beacon: cross-build Mesa 26.2.8 + RenkuOS PR #730 patchsets + Haiku Vulkan WSI (haiku-pi) for Haiku
# riscv64: PowerVR (imagination) Vulkan with the Haiku winsys, EGL (Haiku
# platform) with softpipe + Zink, glvnd vendor library. No target LLVM:
# mesa_clc, vtn_bindgen2 and pco_clc come from the host build
# (build-host-tools.sh), from the same patched tree.
# v3 (2026-12-06): presented frames synced by their owner (POWERVR_IMPORT_CLIENT_SYNC,
# POWERVR_SYNC_MEMORY; WSI and EGL), pvr vkFlush/InvalidateMappedMemoryRanges.
# v2 (Beacon 0.7 image): pvr accepted on the JH7110 without
# PVR_I_WANT_A_BROKEN_VULKAN_DRIVER, EGL picks zink when /dev/gpu/powervr_jh7110
# exists (softpipe fallback), drirc.d installed under data/.
# Usage: build-mesa-wsi_v3.sh <new build dir> <new DESTDIR>
set -e
V=$HOME/beacon/vulkan
. $V/notes/env.sh
M=$HOME/beacon/qt5/tools/venv/bin/meson
$M setup "$1" $V/src/mesa-26.2.8-wsi_v3 --cross-file $V/notes/haiku-riscv64.meson-cross \
	--buildtype=release --prefix=/boot/system --libdir=lib --datadir=data \
	--includedir=develop/headers/os/opengl \
	-Dplatforms=haiku -Degl=enabled -Dglvnd=enabled -Dglx=disabled \
	-Dgallium-drivers=softpipe,zink -Dvulkan-drivers=imagination \
	-Dvulkan-icd-dir=add-ons/vulkan/icd.d \
	-Dmesa-clc=system -Dprecomp-compiler=system \
	-Dllvm=disabled -Dgallium-rusticl=false -Dgallium-va=disabled \
	-Dgallium-mediafoundation=disabled \
	-Dlibunwind=disabled -Dlmsensors=disabled -Dvalgrind=disabled \
	-Dzstd=enabled -Dexpat=enabled -Dbuild-tests=false
ninja -C "$1" -j${JOBS:-3}
# meson resolves a relative DESTDIR inside the build dir: make it absolute
DESTDIR="$(realpath -m "$2")" $M install -C "$1"
