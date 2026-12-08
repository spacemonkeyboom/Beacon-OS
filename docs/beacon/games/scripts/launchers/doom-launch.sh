#!/bin/sh
# SPDX-License-Identifier: MIT
# Beacon games: start a Doom engine with an IWAD from the installed data
# packages (system or user data folder).
# Usage: doom-launch.sh <engine command> <iwad file name> [engine args...]
engine=$1; iwad=$2; shift 2
# Chocolate Doom: pick the presentation path per boot (not saved in its cfg).
# With the PowerVR GPU node: SDL's GL renderer through Zink, without the
# upscaled intermediate texture. Without it (softpipe only, e.g. VF2 Lite):
# SDL's software renderer. Override with BEACON_CHOCOLATE_ARGS.
case "$(basename "$engine")" in
chocolate-doom)
	# First run only: seed modern WASD + mouse controls from the templates
	# shipped next to this script. Existing user configs are never touched.
	cfgdir="$(finddir B_USER_SETTINGS_DIRECTORY 2>/dev/null || echo "$HOME/config/settings")/chocolate-doom"
	tpl="$(dirname "$(readlink -f "$0")")/beacon-defaults"
	if [ ! -e "$cfgdir/default.cfg" ] && [ -d "$tpl" ]; then
		mkdir -p "$cfgdir"
		cp "$tpl/default.cfg" "$cfgdir/default.cfg"
		[ -e "$cfgdir/chocolate-doom.cfg" ] || cp "$tpl/chocolate-doom.cfg" "$cfgdir/chocolate-doom.cfg"
	fi ;;
esac
case "$(basename "$engine")" in
chocolate-*)
	if [ -n "${BEACON_CHOCOLATE_ARGS+set}" ]; then
		set -- $BEACON_CHOCOLATE_ARGS "$@"
	elif [ -e /dev/gpu/powervr_jh7110 ]; then
		set -- -nosmoothscale "$@"
	else
		set -- -swrender "$@"
	fi ;;
esac
for d in "$(finddir B_USER_NONPACKAGED_DATA_DIRECTORY 2>/dev/null)" \
		"$(finddir B_USER_DATA_DIRECTORY 2>/dev/null)" \
		"$(finddir B_SYSTEM_DATA_DIRECTORY 2>/dev/null)"; do
	if [ -n "$d" ] && [ -f "$d/doomdata/$iwad" ]; then
		exec "$engine" -iwad "$d/doomdata/$iwad" "$@"
	fi
done
alert --stop "Game data not found: doomdata/$iwad. Install the matching data package." "OK"
exit 1
