#!/bin/sh
# SPDX-License-Identifier: MIT
# Beacon games: build every games package into a NEW folder, add the unmodified
# HaikuPorts runtime packages the image lacks, and write SHA256SUMS,
# IMAGE_PACKAGES.txt / IMAGE_PACKAGES_full.txt (names for BEACON_GAMES_HPKGS)
# and FILES.txt.
# Usage: make-pkg-dir.sh <new out dir> <image package names...>
# The live packages to copy come from LIVE (space separated hpkg file names).
set -e
G=$HOME/beacon/games
out=$1; shift
[ -e "$out" ] && { echo "out dir must be new: $out"; exit 1; }
tree=$G/pkgtree/$(basename "$out")-tree
python3 "$G/notes/make-games-packages.py" "$tree" "$out" "$@"
for f in $LIVE; do cp -p "$G/dl/hp/$f" "$out/"; done
cd "$out"
# sdl12_compat is built but no game needs it, so it stays off the image.
ls *.hpkg | grep -v '^sdl12_compat-' > IMAGE_PACKAGES_full.txt
# SuperTux (+physfs) is ~290 MB; IMAGE_PACKAGES.txt leaves it out.
grep -v -E '^(supertux|physfs)-' IMAGE_PACKAGES_full.txt > IMAGE_PACKAGES.txt
# Alternative without UZDoom and the packages only it needs (checked against
# the test image 2026-12-07: git needs libpcre2_8 >= 0.12, the image's 10.43).
grep -v -E '^(uzdoom|zmusic|glib2|libffi|libvpx|libpcre2)-' IMAGE_PACKAGES.txt > IMAGE_PACKAGES_nouzdoom.txt
sha256sum *.hpkg > SHA256SUMS
ls -l *.hpkg | awk '{print $5, $9}' > FILES.txt
du -cb *.hpkg | tail -1
