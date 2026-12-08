#!/bin/sh
# SPDX-License-Identifier: MIT
# Beacon: board test tree with the Haiku Vulkan WSI (vk-test_v4 and later):
# loader with the Haiku view surface copy, Mesa pvr with wsi_common_haiku,
# stock vkcube (Vulkan-Tools + Haiku window) and Sascha Willems samples.
# Installed as ~/vk-test/wsi (its own env.sh); nothing system-wide changes.
# Usage: make-vktest-tarball-wsi.sh <mesa stage> <loader stage> <new tree dir> <out .tar.gz>
set -e
V=$HOME/beacon/vulkan
MS=$1/boot/system L=$2/boot/system T=$3 OUT=$4
[ -n "$T" ] && [ ! -e "$T" ] || { echo "tree dir must be new"; exit 1; }
STRIP=$HOME/beacon/haiku/generated.riscv64/cross-tools-riscv64/bin/riscv64-unknown-haiku-strip
G=$V/stage/glvnd_v1/boot/system
mkdir -p $T/lib $T/bin $T/add-ons/vulkan/icd.d $T/add-ons/opengl/egl_vendor.d $T/develop/headers/vulkan
cp -P $G/lib/lib*.so.* $L/lib/libvulkan.so.* $T/lib/
cp $MS/lib/libvulkan_powervr_mesa.so $T/add-ons/vulkan/icd.d/
sed 's#"library_path": "[^"]*"#"library_path": "./libvulkan_powervr_mesa.so"#' \
	$MS/add-ons/vulkan/icd.d/powervr_mesa_icd.riscv64.json > $T/add-ons/vulkan/icd.d/powervr_mesa_icd.riscv64.json
cp -P $MS/lib/libEGL_mesa.so.0* $T/add-ons/opengl/egl_vendor.d/
cp $HOME/beacon/qt5/notes/50_mesa.json $T/add-ons/opengl/egl_vendor.d/
cp $MS/develop/headers/vulkan/vk_haiku_surface.h $T/develop/headers/vulkan/
cp $V/stage/vulkaninfo_v1/boot/system/bin/vulkaninfo $V/testapp/vkcube/vkcube_beacon \
	$V/build/vkcube_stock_v1/vkcube $V/testapp/glteapot/out/GLTeapot $T/bin/
# Sascha Willems samples: bin/<sample>, ../shaders/glsl/<sample>, ../assets
SW=$V/build/sascha_v1 SS=$V/src/SaschaWillems-Vulkan-haiku_v1
mkdir -p $T/samples/bin $T/samples/shaders/glsl
cp -r $V/dl/sascha-assets_v1/assets $T/samples/
for s in $(ls $SW/bin); do
	cp $SW/bin/$s $T/samples/bin/
	[ -d $SS/shaders/glsl/$s ] && cp -r $SS/shaders/glsl/$s $T/samples/shaders/glsl/
done
cp -r $SS/shaders/glsl/base $T/samples/shaders/glsl/
cp $SS/LICENSE.md $T/samples/LICENSE.md
for f in $(find $T -type f -name "*.so*") $T/bin/vulkaninfo $T/bin/vkcube_beacon $T/bin/vkcube $T/samples/bin/*; do $STRIP $f; done
cp $V/notes/vk-env-wsi.sh $T/env.sh
cp $V/notes/vk-wsi-board-test.sh $T/
cp $V/THIRD_PARTY.md $T/
tar -C $(dirname $T) -czf $OUT $(basename $T)
sha256sum $OUT
