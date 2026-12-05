#!/bin/sh

# Beacon: on slow first boots this ran before Deskbar could take replicants,
# so the tray stayed empty (no sound or network icon). Wait until Deskbar
# answers messages, then give it a moment to finish building its tray.
/boot/system/bin/waitfor -m application/x-vnd.Be-TSKB
sleep 3

# install ProcessController, NetworkStatus, PowerStatus & volume control in the Deskbar
/boot/system/apps/ProcessController -deskbar
/boot/system/apps/NetworkStatus --deskbar
/boot/system/apps/PowerStatus --deskbar
/boot/system/bin/desklink --add-volume

# install KeymapSwitcher for certain locales
if [[ `locale -l` =~ ^(ru|uk|be)$ ]]; then
   /boot/system/preferences/KeymapSwitcher --deskbar
fi
