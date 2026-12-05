/*
 * Copyright 2026, Beacon contributors.
 * Distributed under the terms of the MIT license.
 */

/* riscv64 memcmp: word compare, shifted loads for mismatched alignment
 * (the generic memcmp compared byte by byte unless both were aligned). */

#include <string.h>
#include "beacon_string_riscv64.h"
#undef memcmp


int
memcmp(const void* a, const void* b, size_t count)
{
	return bm_memcmp(a, b, count);
}
