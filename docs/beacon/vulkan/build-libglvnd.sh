#!/bin/sh
# SPDX-License-Identifier: MIT
# Beacon: cross-build libglvnd 1.7.0 = HaikuPorts patch + RenkuOS rev 5
# (BGLView transparent view colour) + Beacon riscv64 fixes, for Haiku riscv64.
# -Dtls=false as RenkuOS rev 5: Haiku gives dlopen()ed libraries dynamic TLS
# only, so libGLdispatch uses pthread_getspecific() instead of __thread.
# Usage: build-libglvnd.sh <new build dir> <new DESTDIR>
set -e
V=$HOME/beacon/vulkan
. $V/notes/env.sh
M=$HOME/beacon/qt5/tools/venv/bin/meson
$M setup "$1" $V/src/libglvnd-v1.7.0 --cross-file $V/notes/haiku-riscv64.meson-cross \
	--buildtype=release --prefix=/boot/system --libdir=lib --bindir=bin \
	--datadir=data --sysconfdir=settings --libexecdir=lib \
	--includedir=develop/headers/os/opengl \
	-Dx11=disabled -Dglx=disabled -Dasm=disabled -Dtls=false -Dhgl=true
ninja -C "$1" -j3
DESTDIR="$2" $M install -C "$1"
S="$2/boot/system"
mv $S/develop/headers/os/opengl/OpenGLKit.h $S/develop/headers/os/OpenGLKit.h
mv $S/develop/headers/os/opengl/opengl/GLView.h $S/develop/headers/os/opengl/GLView.h
rmdir $S/develop/headers/os/opengl/opengl
