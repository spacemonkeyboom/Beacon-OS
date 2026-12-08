/*
 * Copyright 2018-2020, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * Optimized byteswap functions from the rv8 test
 * suite licensed under the MIT License
 * https://github.com/rv8-io/rv8/tree/master/src/test
 *
 */

#include <asm_defs.h>

.text

/* float __swap_float(float value)
 *
 * Beacon: riscv64 Haiku uses the LP64D ABI, so a float argument and result
 * travel in fa0, not a0. The old code swapped whatever was in a0 and
 * returned fa0 untouched, so B_HOST_TO_BENDIAN_FLOAT() and friends were a
 * no-op. Translators write TranslatorBitmap bounds with that macro while
 * BBitmapStream swaps them with swap_data(), so JPEG/GIF/BMP decodes into a
 * BBitmap got garbage bounds, a tiny bitmap, and a crash in memcpy (Tracker
 * died on a JPEG wallpaper). Move the bits to a0, swap 64 bits, keep the
 * high word, move back.
 */
FUNCTION(__swap_float):
		fmv.x.w	a0, fa0
	1:	auipc   a4, %pcrel_hi(__bswap64_c1)
		ld      a4, %pcrel_lo(1b)(a4)
		slli    a5, a0, 8
		and     a5, a5, a4
		srli    a0, a0, 8
		srli    a4, a4, 8
		and     a0, a0, a4
		or      a5, a5, a0
	1:	auipc   a4, %pcrel_hi(__bswap64_c2)
		ld      a4, %pcrel_lo(1b)(a4)
		slli    a0, a5, 16
		and     a0, a0, a4
		srli    a5, a5, 16
		srli    a4, a4, 16
		and     a5, a5, a4
		or      a5, a5, a0
		slli    a0, a5, 32
		srli    a5, a5, 32
		or      a0, a0, a5
		srli    a0, a0, 32
		fmv.w.x	fa0, a0
		ret
FUNCTION_END(__swap_float)


/* double __swap_double(double value)
 *
 * Beacon: same as above, the value is in fa0 (LP64D).
 */
FUNCTION(__swap_double):
		fmv.x.d	a0, fa0
	1:	auipc   a4, %pcrel_hi(__bswap64_c1)
		ld      a4, %pcrel_lo(1b)(a4)
		slli    a5, a0, 8
		and     a5, a5, a4
		srli    a0, a0, 8
		srli    a4, a4, 8
		and     a0, a0, a4
		or      a5, a5, a0
	1:	auipc   a4, %pcrel_hi(__bswap64_c2)
		ld      a4, %pcrel_lo(1b)(a4)
		slli    a0, a5, 16
		and     a0, a0, a4
		srli    a5, a5, 16
		srli    a4, a4, 16
		and     a5, a5, a4
		or      a5, a5, a0
		slli    a0, a5, 32
		srli    a5, a5, 32
		or      a0, a0, a5
		fmv.d.x	fa0, a0
		ret
FUNCTION_END(__swap_double)


.section .rodata
__bswap32_c1: .4byte 0xFF00FF00ULL
__bswap64_c1: .8byte 0xFF00FF00FF00FF00ULL
__bswap64_c2: .8byte 0xFFFF0000FFFF0000ULL
