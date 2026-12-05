#!/bin/sh
# SPDX-License-Identifier: MIT
# Beacon: when Webscape Netfarer is installed (it ships in the Beacon image),
# make it the preferred application for web links and HTML files. WebPositive
# stays installed. Netfarer's launcher carries the signature below (set by the
# Netfarer package); its Firefox binary keeps its own.

sig=application/x-vnd.Beacon-Netfarer
for launcher in /boot/system/apps/Netfarer/Netfarer \
		/boot/home/config/apps/Netfarer/Netfarer; do
	[ -x "$launcher" ] || continue
	# register the launcher's signature so the roster can find it
	/boot/system/bin/mimeset -apps -f "$launcher"
	for type in application/x-vnd.Be.URL.http application/x-vnd.Be.URL.https \
			text/html application/xhtml+xml; do
		/boot/system/bin/setmime -set "$type" -preferredAppSig "$sig"
	done
	echo "default browser: Netfarer ($launcher)" > /dev/dprintf
	break
done
