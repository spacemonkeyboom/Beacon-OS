/*
 * Copyright 2026, Beacon project. Distributed under the terms of the MIT License.
 *
 * Minimal stand-in for Haiku's <SupportDefs.h> so the boot splash headers
 * build on a Linux host for bsp_host_test.
 */
#ifndef BEACON_HOST_SUPPORT_DEFS_H
#define BEACON_HOST_SUPPORT_DEFS_H

#include <stddef.h>
#include <stdint.h>

typedef int8_t int8;
typedef uint8_t uint8;
typedef int16_t int16;
typedef uint16_t uint16;
typedef int32_t int32;
typedef uint32_t uint32;
typedef int64_t int64;
typedef uint64_t uint64;
typedef int32 status_t;
typedef uintptr_t addr_t;

#define B_OK			0
#define B_ERROR			(-1)
#define B_NO_MEMORY		(-2147483647 - 1)
#define B_BAD_VALUE		(-2147483647 + 4)
#define B_BAD_DATA		(-2147483647 + 15)

#define min_c(a, b) ((a) > (b) ? (b) : (a))
#define max_c(a, b) ((a) > (b) ? (a) : (b))

#endif
