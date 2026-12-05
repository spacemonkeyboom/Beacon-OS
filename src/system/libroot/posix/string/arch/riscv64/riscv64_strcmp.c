/*
 * Copyright 2026, Beacon contributors.
 * Distributed under the terms of the MIT license.
 */

/* riscv64 strcmp: 8-byte words for any alignment pair, never reading past
 * the aligned word that holds the terminating NUL. */

#include <string.h>
#include "beacon_string_riscv64.h"
#undef strcmp


int
strcmp(const char* a, const char* b)
{
	return bm_strcmp(a, b);
}
