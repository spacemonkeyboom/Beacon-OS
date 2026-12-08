#!/bin/sh
# SPDX-License-Identifier: MIT
# Beacon: assemble the board test tree (installed as ~/vk-test, no system
# files touched) and tar it. Layout mirrors /boot/system so the same files
# can go into hpkgs later.
# Usage: make-vktest-tarball.sh <mesa stage> <new tree dir> <out .tar.gz>
set -e
V=$HOME/beacon/vulkan
MS=$1/boot/system T=$2 OUT=$3
[ -n "$T" ] && [ ! -e "$T" ] || { echo "tree dir must be new"; exit 1; }
STRIP=$HOME/beacon/haiku/generated.riscv64/cross-tools-riscv64/bin/riscv64-unknown-haiku-strip
G=$V/stage/glvnd_v1/boot/system L=$V/stage/vkloader_v1/boot/system
mkdir -p $T/lib $T/bin $T/add-ons/vulkan/icd.d $T/add-ons/opengl/egl_vendor.d
cp -P $G/lib/lib*.so.* $L/lib/libvulkan.so.* $T/lib/
cp $MS/lib/libvulkan_powervr_mesa.so $T/add-ons/vulkan/icd.d/
sed 's#"library_path": "[^"]*"#"library_path": "./libvulkan_powervr_mesa.so"#' \
	$MS/add-ons/vulkan/icd.d/powervr_mesa_icd.riscv64.json > $T/add-ons/vulkan/icd.d/powervr_mesa_icd.riscv64.json
cp -P $MS/lib/libEGL_mesa.so.0* $T/add-ons/opengl/egl_vendor.d/
# "./" = relative to the JSON file (libglvnd, like the Vulkan loader)
cp $HOME/beacon/qt5/notes/50_mesa.json $T/add-ons/opengl/egl_vendor.d/
cp $V/stage/vulkaninfo_v1/boot/system/bin/vulkaninfo $V/testapp/vkcube/vkcube_beacon \
	$V/testapp/glteapot/out/GLTeapot $T/bin/
for f in $(find $T -type f -name "*.so*") $T/bin/vulkaninfo $T/bin/vkcube_beacon; do $STRIP $f; done
cp $V/notes/vk-env.sh $T/env.sh
cp $V/THIRD_PARTY.md $T/
tar -C $(dirname $T) -czf $OUT $(basename $T)
sha256sum $OUT
