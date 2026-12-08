#!/bin/sh
# SPDX-License-Identifier: MIT
# Beacon: cross-build vulkaninfo (Vulkan-Tools 1.4.367) for Haiku riscv64.
# No WSI platform on Haiku (only VK_KHR_display stubs + headless).
# Usage: build-vulkaninfo.sh <new build dir> <new DESTDIR>
set -e
V=$HOME/beacon/vulkan
cmake -S $V/src/Vulkan-Tools-1.4.367 -B $1 -G Ninja \
	-DCMAKE_TOOLCHAIN_FILE=$V/notes/haiku-riscv64-toolchain.cmake \
	-DCMAKE_INSTALL_PREFIX=/boot/system -DCMAKE_INSTALL_BINDIR=bin -DCMAKE_BUILD_TYPE=Release \
	-DVulkanHeaders_DIR=$V/sysroot/boot/system/data/cmake/VulkanHeaders \
	-DVulkanLoader_DIR=$V/sysroot/boot/system/lib/cmake/VulkanLoader \
	-DBUILD_CUBE=OFF -DBUILD_ICD=OFF -DBUILD_VULKANINFO=ON -DBUILD_TESTS=OFF
ninja -C $1 -j2
DESTDIR=$2 ninja -C $1 install
