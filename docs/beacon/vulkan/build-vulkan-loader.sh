#!/bin/sh
# SPDX-License-Identifier: MIT
# Beacon: cross-build Khronos Vulkan-Headers + Vulkan-Loader 1.4.367
# (HaikuPorts patches) for Haiku riscv64. Headers go into the sysroot too.
# Usage: build-vulkan-loader.sh <new build dir> <new DESTDIR>
set -e
V=$HOME/beacon/vulkan
B=$1 D=$2
H="-DCMAKE_INSTALL_PREFIX=/boot/system -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_INSTALL_INCLUDEDIR=develop/headers -DCMAKE_INSTALL_DATADIR=data -DCMAKE_INSTALL_BINDIR=bin"
T="-DCMAKE_TOOLCHAIN_FILE=$V/notes/haiku-riscv64-toolchain.cmake"
cmake -S $V/src/Vulkan-Headers-1.4.367 -B $B/headers -G Ninja $T $H -DCMAKE_BUILD_TYPE=Release
ninja -C $B/headers
DESTDIR=$D ninja -C $B/headers install
DESTDIR=$V/sysroot ninja -C $B/headers install
cmake -S $V/src/Vulkan-Loader-1.4.367 -B $B/loader -G Ninja $T $H -DCMAKE_BUILD_TYPE=Release \
	-DVulkanHeaders_DIR=$V/sysroot/boot/system/data/cmake/VulkanHeaders \
	-DBUILD_WSI_XCB_SUPPORT=OFF -DBUILD_WSI_XLIB_SUPPORT=OFF -DBUILD_WSI_WAYLAND_SUPPORT=OFF \
	-DBUILD_TESTS=OFF
ninja -C $B/loader -j3
DESTDIR=$D ninja -C $B/loader install
DESTDIR=$V/sysroot ninja -C $B/loader install
