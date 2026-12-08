/*
 * Copyright 2026, The Beacon Project.
 * Distributed under the terms of the MIT License.
 *
 * SPDX-License-Identifier: MIT
 *
 * Kernel interface of the jh7110_thermal driver for other drivers: the
 * JH7110 SoC temperature (powervr_jh7110 limits the GPU clock with it).
 * Private: not part of Haiku's API.
 */
#ifndef _JH7110_THERMAL_H
#define _JH7110_THERMAL_H


#include <module.h>


#define JH7110_THERMAL_TEMPERATURE_MODULE_NAME \
	"drivers/power/jh7110_thermal/temperature_v1"


typedef struct jh7110_thermal_temperature_module_info {
	module_info	info;

	// the current SoC temperature in tenths of a degree Celsius;
	// B_DEV_NOT_READY while no sensor is attached
	status_t	(*read_temperature)(int32* _deciCelsius);
} jh7110_thermal_temperature_module_info;


#endif	// _JH7110_THERMAL_H
