/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright 2022, Haiku, Inc. All rights reserved.
 * Copyright 2026, The Beacon Project.
 * Distributed under the terms of the MIT License.
 *
 * Glue for the RTL8852BS SDIO driver (if_rtw89_sdio.c, GPL-2.0).
 * Modelled on the aic8800 / broadcomfullmac glue.
 */

#include <sys/haiku-module.h>


HAIKU_FBSD_WLAN_DRIVER_GLUE(rtw89, rtw89, sdio)
NO_HAIKU_FBSD_MII_DRIVER();
NO_HAIKU_REENABLE_INTERRUPTS();
HAIKU_DRIVER_REQUIREMENTS(OBSD_WLAN);
HAIKU_FIRMWARE_VERSION(0);
NO_HAIKU_FIRMWARE_NAME_MAP();


int
HAIKU_CHECK_DISABLE_INTERRUPTS(device_t dev)
{
	// No card interrupt handler: milestone 1 only uses CMD52 at attach.
	return 0;
}
