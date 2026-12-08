# SPDX-License-Identifier: MIT
# Beacon: environment for the Vulkan/Mesa cross build (source it).
export PATH=$HOME/beacon/vulkan/host/mesa-tools/bin:$HOME/beacon/vulkan/host/debroot/usr/bin:$HOME/beacon/haiku/generated.riscv64/cross-tools-riscv64/bin:$PATH
export PKG_CONFIG_SYSROOT_DIR=$HOME/beacon/vulkan/sysroot
export PKG_CONFIG_LIBDIR=$HOME/beacon/vulkan/sysroot/boot/system/develop/lib/pkgconfig
export PKG_CONFIG_PATH=
