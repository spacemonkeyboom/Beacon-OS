/*
 * Copyright 2026, Beacon contributors.
 * Distributed under the terms of the MIT license.
 */

/* riscv64 memset: aligned, unrolled 8-byte stores. */

#include <string.h>
#include "beacon_string_riscv64.h"
#undef memset


void*
memset(void* dest, int value, size_t count)
{
	return bm_memset(dest, value, count);
}
