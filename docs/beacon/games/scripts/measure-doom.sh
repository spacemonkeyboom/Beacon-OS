#!/bin/sh
# SPDX-License-Identifier: MIT
# Beacon games: Chocolate Doom timedemo (demo3, E1M7, 2134 tics) for each
# presentation path; fps = gametics*35/realtics. Run with nothing else busy.
W=$(finddir B_USER_DATA_DIRECTORY)/doomdata/doom1.wad
[ -f "$W" ] || W=/boot/system/data/doomdata/doom1.wad
out=$HOME/games-shots; mkdir -p "$out"
for v in "-nosmoothscale" "" "-swrender" "-nosmoothscale -window -geometry 640x400" "-swrender -window -geometry 640x400"; do
	echo "== variant: ${v:-default (smooth upscale)}"
	chocolate-doom -iwad "$W" -nogui -nosound -nomusic -timedemo demo3 $v 2>&1 | grep -i 'timed' 
done
# UZDoom: vid_preferbackend 1 = Vulkan, 0 = OpenGL (Zink)
U=$(finddir B_USER_APPS_DIRECTORY)/UZDoom/UZDoom; [ -x "$U" ] || U=/boot/system/apps/UZDoom/UZDoom
for b in 1 0; do
	echo "== UZDoom vid_preferbackend $b"
	"$U" -iwad "$W" -nosound -timedemo demo3 +vid_preferbackend $b +queryiwad 0 2>&1 | grep -i -E 'realtics|fps' | tail -2
done
