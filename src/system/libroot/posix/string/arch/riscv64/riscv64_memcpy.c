/*
 * Copyright 2026, Beacon contributors.
 * Distributed under the terms of the MIT license.
 */

/* riscv64 memcpy: aligned word copy, shifted copy for mismatched alignment.
 * Overlapping buffers are undefined for memcpy, but the old generic memcpy
 * copied forward and some programs may rely on that: an overlap is handled
 * like memmove (one compare up front). See beacon_string_riscv64.h. */

#include <string.h>
#include "beacon_string_riscv64.h"
#undef memcpy


void*
memcpy(void* dest, const void* source, size_t count)
{
	return bm_memmove(dest, source, count);
}
