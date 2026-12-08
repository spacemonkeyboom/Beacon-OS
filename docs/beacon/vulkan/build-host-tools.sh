#!/bin/sh
# SPDX-License-Identifier: MIT
# Beacon: build Mesa's host build tools (mesa_clc, vtn_bindgen2, pco_clc) for
# the Linux laptop from the SAME patched Mesa tree used for the riscv64 build.
# LLVM 19 / clang from Debian; clang headers, LLVMSPIRVLib, SPIRV-Tools,
# glslang from Debian .debs extracted (dpkg -x) into host/debroot, no root.
# Usage: build-host-tools.sh <new build dir> <new install prefix>
set -e
V=$HOME/beacon/vulkan
M=$HOME/beacon/qt5/tools/venv/bin/meson
export PKG_CONFIG_PATH=$V/host/pkgconfig
export PATH=$V/host/debroot/usr/bin:$PATH
$M setup "$1" $V/src/mesa-26.2.8 --native-file $V/host/native.ini \
	--buildtype=release --prefix="$2" \
	-Dplatforms= -Dglx=disabled -Degl=disabled -Dgbm=disabled -Dopengl=false \
	-Dgles1=disabled -Dgles2=disabled -Dgallium-drivers= -Dvulkan-drivers= \
	-Dmesa-clc=enabled -Dinstall-mesa-clc=true \
	-Dprecomp-compiler=enabled -Dinstall-precomp-compiler=true \
	-Dimagination-srv=false -Dtools=imagination \
	-Dllvm=enabled -Dshared-llvm=enabled -Dgallium-rusticl=false \
	-Dlibunwind=disabled -Dlmsensors=disabled -Dvalgrind=disabled -Dbuild-tests=false
ninja -C "$1" -j3
$M install -C "$1"
