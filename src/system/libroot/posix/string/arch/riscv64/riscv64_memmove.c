/*
 * Copyright 2026, Beacon contributors.
 * Distributed under the terms of the MIT license.
 */

/* riscv64 memmove: see beacon_string_riscv64.h. Replaces musl memmove.c,
 * which copied byte by byte when the alignments differed. */

#include <string.h>
#include "beacon_string_riscv64.h"
#undef memmove


void*
memmove(void* dest, const void* source, size_t count)
{
	return bm_memmove(dest, source, count);
}
