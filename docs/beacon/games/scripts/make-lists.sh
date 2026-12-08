#!/bin/sh
# SPDX-License-Identifier: MIT
# Beacon games: (re)write the image lists, SHA256SUMS and FILES.txt in a
# package folder. Usage: make-lists.sh <pkg dir>
set -e
cd "$1"
ls *.hpkg | grep -v '^sdl12_compat-' > IMAGE_PACKAGES_full.txt
grep -v -E '^(supertux|physfs)-' IMAGE_PACKAGES_full.txt > IMAGE_PACKAGES.txt
grep -v -E '^(uzdoom|zmusic|glib2|libffi|libvpx|libpcre2)-' IMAGE_PACKAGES.txt > IMAGE_PACKAGES_nouzdoom.txt
sha256sum *.hpkg > SHA256SUMS
ls -l *.hpkg | awk '{print $5, $9}' > FILES.txt
wc -l IMAGE_PACKAGES*.txt
