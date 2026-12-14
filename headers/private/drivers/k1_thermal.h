/*
 * Copyright 2026, The Beacon Project.
 * Distributed under the terms of the MIT License.
 *
 * SPDX-License-Identifier: MIT
 *
 * Kernel interface of the k1_thermal driver for other drivers: the
 * SpacemiT K1 CPU temperature (hottest of the two cluster sensors), same
 * shape as <jh7110_thermal.h>. Private: not part of Haiku's API.
 */
#ifndef _K1_THERMAL_H
#define _K1_THERMAL_H


#include <module.h>


#define K1_THERMAL_TEMPERATURE_MODULE_NAME \
	"drivers/power/k1_thermal/temperature_v1"


typedef struct k1_thermal_temperature_module_info {
	module_info	info;

	// the current CPU temperature in tenths of a degree Celsius;
	// B_DEV_NOT_READY while no sensor is attached or it reads nonsense
	status_t	(*read_temperature)(int32* _deciCelsius);
} k1_thermal_temperature_module_info;


#endif	// _K1_THERMAL_H
