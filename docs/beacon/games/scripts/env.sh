# SPDX-License-Identifier: MIT
# Beacon games: environment for the cross builds (source it).
G=$HOME/beacon/games
SR=$G/sysroot
CT=$HOME/beacon/haiku/generated.riscv64/cross-tools-riscv64/bin
X=$CT/riscv64-unknown-haiku-
export PATH=$HOME/beacon/vulkan/host/debroot/usr/bin:$CT:$PATH
export PKG_CONFIG_SYSROOT_DIR=$SR
export PKG_CONFIG_LIBDIR=$SR/boot/system/develop/lib/pkgconfig
export PKG_CONFIG_PATH=
PKGTOOL=$HOME/beacon/haiku/generated.riscv64/objects/linux/x86_64/release/tools/package/package
TC=$G/notes/haiku-riscv64-toolchain.cmake
# Haiku layout for configure/cmake
CMAKE_HAIKU="-DCMAKE_TOOLCHAIN_FILE=$TC -DCMAKE_INSTALL_PREFIX=/boot/system -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_INSTALL_INCLUDEDIR=develop/headers -DCMAKE_INSTALL_DATADIR=data -DCMAKE_INSTALL_DOCDIR=documentation -DCMAKE_BUILD_TYPE=Release"
AC_HAIKU="--host=riscv64-unknown-haiku --prefix=/boot/system --libdir=/boot/system/lib --includedir=/boot/system/develop/headers --datadir=/boot/system/data --mandir=/boot/system/documentation/man --docdir=/boot/system/documentation"
export CC="${X}gcc --sysroot=$SR" CXX="${X}g++ --sysroot=$SR" AR=${X}ar RANLIB=${X}ranlib STRIP=${X}strip
PFX="-ffile-prefix-map=$G/src=/boot/system/develop/sources"
# Copy a stage tree into the sysroot; .pc files move to develop/lib/pkgconfig,
# link-time .so symlinks go to develop/lib (Haiku layout).
sysroot_install() {
	local st=$1/boot/system
	( cd $st && find . -mindepth 1 \( -type f -o -type l \) | while read f; do
		mkdir -p "$SR/boot/system/$(dirname "$f")"; cp -P "$f" "$SR/boot/system/$f"; done )
	mkdir -p $SR/boot/system/develop/lib/pkgconfig
	[ -d $st/lib/pkgconfig ] && cp $st/lib/pkgconfig/*.pc $SR/boot/system/develop/lib/pkgconfig/
	[ -d $st/lib/cmake ] && mkdir -p $SR/boot/system/develop/lib/cmake && cp -r $st/lib/cmake/* $SR/boot/system/develop/lib/cmake/
	[ -d $st/lib ] && for l in $(cd $st/lib && ls | grep -E '\.so(\.|$)'); do
		ln -sf ../../lib/$l $SR/boot/system/develop/lib/$l; done
	true
}
