#!/bin/sh
# SPDX-License-Identifier: MIT
# Beacon games: start SuperTux with its data folder next to the executable
# (its own install-path guess does not fit a Haiku package).
# First run only (no config yet): pick the OpenGL 2.0 renderer. Zink on the
# PowerVR GPU offers OpenGL 2.1, so the default "opengl" (3.3) renderer
# cannot compile its shaders. SuperTux saves the choice in its config, and
# the Options menu can change it later.
here=$(dirname "$(readlink -f "$0")")
cfg="$HOME/config/settings/supertux2/config"
first=
[ -e "$cfg" ] || first="--renderer opengl20"
case " $* " in *" --renderer "*) first= ;; esac
SUPERTUX2_DATA_DIR="$here/data" exec "$here/SuperTux" $first "$@"
