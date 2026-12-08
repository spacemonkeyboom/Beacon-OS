#!/bin/sh
# SPDX-License-Identifier: MIT
# Beacon: board check of the hpkg_v4 set with NO Vulkan/EGL/Mesa variables.
# The package contents are unpacked into a RAM folder ($T, default ~/vk-test/v7):
# lib/ stands in for /boot/system/lib (only LIBRARY_PATH points at it), and
# the loader/libglvnd DEFAULT search paths are used through two temporary links
#   ~/config/non-packaged/add-ons/vulkan              -> $T/add-ons/vulkan
#   ~/config/non-packaged/add-ons/opengl/egl_vendor.d -> $T/add-ons/opengl/egl_vendor.d
# (both directories are on the default lists; removed again at the end).
# Apps are asked to quit with hey, never killed. Logs + PNGs in $T/logs.
T=${T:-$HOME/vk-test/v7}
NP=/boot/home/config/non-packaged/add-ons
NF=${NF:-$HOME/nfcap}
cd "$T" || exit 1
mkdir -p logs
LV=""; LE=""
[ -e $NP/vulkan ] || { ln -s $T/add-ons/vulkan $NP/vulkan && LV=1; }
[ -e $NP/opengl/egl_vendor.d ] || { ln -s $T/add-ons/opengl/egl_vendor.d $NP/opengl/egl_vendor.d && LE=1; }
unset VK_DRIVER_FILES VK_ICD_FILENAMES VK_ADD_DRIVER_FILES __EGL_VENDOR_LIBRARY_FILENAMES \
	__EGL_VENDOR_LIBRARY_DIRS PVR_I_WANT_A_BROKEN_VULKAN_DRIVER GALLIUM_DRIVER LIBGL_ALWAYS_SOFTWARE \
	MESA_VK_IGNORE_CONFORMANCE_WARNING
SYS="%A/lib:/boot/home/config/non-packaged/lib:/boot/home/config/lib:/boot/system/non-packaged/lib:/boot/system/lib"
export LIBRARY_PATH=$T/lib:$SYS
run() { # name seconds command...
	n=$1 s=$2; shift 2
	echo "== $n: $*"
	"$@" > logs/$n.log 2>&1 &
	p=$!
	sleep $s
	screenshot -s logs/$n.png >/dev/null 2>&1
	if kill -0 $p 2>/dev/null; then hey "$(basename $1)" quit >/dev/null 2>&1 || true; fi
	i=0; while kill -0 $p 2>/dev/null && [ $i -lt 10 ]; do sleep 1; i=$((i+1)); done
	kill -0 $p 2>/dev/null && echo "$n: still running after quit request (pid $p)"
	wait $p; echo "$n: exit $?"; grep -v "^$" logs/$n.log | head -8
}
echo "== vulkaninfo --summary"
bin/vulkaninfo --summary > logs/vulkaninfo.txt 2>&1; echo "exit $?"
grep -E "INFO|WARNING|ERROR|deviceName|driverName|apiVersion|GPU id" logs/vulkaninfo.txt | head -12
run vkcube 10 bin/vkcube --wsi haiku
run teapot_default 12 apps/GLTeapot
(export GALLIUM_DRIVER=softpipe; run teapot_softpipe 10 apps/GLTeapot)
(export LIBGL_ALWAYS_SOFTWARE=1; run teapot_sw 10 apps/GLTeapot)
# Netfarer's case: its bundled libGL.so.1 + libGLdispatch.so.0 (tls build) first,
# the system libEGL (this set) after, as the Netfarer launcher orders LIBRARY_PATH.
if [ -f "$NF/lib/libGL.so.1" ]; then
	(export LIBRARY_PATH=$NF/lib:$T/lib:$SYS; run teapot_nflibs 12 apps/GLTeapot)
fi
[ -n "$LV" ] && rm $NP/vulkan
[ -n "$LE" ] && rm $NP/opengl/egl_vendor.d
ls -la $NP $NP/opengl
echo done
