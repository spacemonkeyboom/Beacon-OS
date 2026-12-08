#!/bin/sh
# SPDX-License-Identifier: MIT
# Beacon games: Duke Nukem 3D shareware episode with EDuke32.
# The package ships 3D Realms' original shareware release 3dduke13.zip
# unmodified. On the first run its files are unpacked (the zip holds the
# self-extracting archive DN3DSW13.SHR, itself readable by unzip) into the
# user's data folder; the game then reads DUKE3D.GRP from there.
user=$(finddir B_USER_NONPACKAGED_DATA_DIRECTORY 2>/dev/null || echo "$HOME/config/non-packaged/data")
dest="$user/duke3d_shareware"
if [ ! -f "$dest/DUKE3D.GRP" ]; then
	zip=
	for d in "$(finddir B_USER_DATA_DIRECTORY 2>/dev/null)" "$(finddir B_SYSTEM_DATA_DIRECTORY 2>/dev/null)"; do
		[ -n "$d" ] && [ -f "$d/duke3d_shareware/3dduke13.zip" ] && zip="$d/duke3d_shareware/3dduke13.zip" && break
	done
	if [ -z "$zip" ]; then
		alert --stop "Duke Nukem 3D shareware data (3dduke13.zip) not found." "OK"
		exit 1
	fi
	tmp="$dest.unpack.$$"
	rm -rf "$tmp"; mkdir -p "$tmp" || exit 1
	if unzip -q -o "$zip" -d "$tmp" && unzip -q -o "$tmp/DN3DSW13.SHR" -d "$tmp/files" \
			&& [ -f "$tmp/files/DUKE3D.GRP" ]; then
		mkdir -p "$dest" && cp -p "$tmp"/files/* "$dest"/ && cp -p "$tmp/LICENSE.TXT" "$dest/LICENSE.TXT"
		rm -rf "$tmp"
	else
		rm -rf "$tmp"
		alert --stop "Could not unpack the Duke Nukem 3D shareware data." "OK"
		exit 1
	fi
fi
cd "$dest" || exit 1
exec eduke32 -nosetup "-j$dest" -gamegrp DUKE3D.GRP "$@"
