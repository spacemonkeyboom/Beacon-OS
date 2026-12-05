/*
 * Copyright 2026, Beacon contributors.
 * Distributed under the terms of the MIT license.
 *
 * Word-at-a-time memcpy/memmove/memset/memcmp/strcmp cores for riscv64.
 *
 * Why: the SiFive U74 (JH7110: VisionFive 2, VF2 Lite, Orange Pi RV) has no
 * misaligned access in hardware. A misaligned lw/ld/sw/sd traps to OpenSBI,
 * which emulates it in ~500-700 ns. The old generic memcpy therefore fell back
 * to a byte loop (~220-230 MB/s) whenever source and destination alignment
 * differed. These cores never issue a misaligned word access: the destination
 * is aligned first, and a source with a different alignment is read with
 * aligned 8-byte loads that are shifted and merged ("shifted copy", the same
 * idea as Linux arch/riscv/lib/memcpy.S, written from scratch here).
 *
 * Every word load touches at least one byte the caller asked for, so a load
 * never crosses into a page the caller did not name (safe for user_memcpy()
 * in the kernel and for strings that end just before an unmapped page).
 *
 * Plain C, RV64GC only (no V, no Zb*). Little-endian only. Built for riscv64
 * libroot, the kernel and the boot loader, and for the host-side test in
 * src/tests/system/libroot/posix/string/riscv64_fastmem_test.c.
 */
#ifndef BEACON_STRING_RISCV64_H
#define BEACON_STRING_RISCV64_H


#include <stddef.h>
#include <stdint.h>


#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#	error "beacon_string_riscv64.h assumes a little-endian target"
#endif

#if defined(__GNUC__) && !defined(__clang__)
	/* Keep GCC from turning the byte loops below back into memcpy()/memset()
	 * calls (that would recurse). -fno-builtin does not cover this. */
#	pragma GCC optimize("no-tree-loop-distribute-patterns")
#endif


typedef uint64_t __attribute__((__may_alias__)) bm_word;

#define BM_INLINE static inline __attribute__((__always_inline__))
#define BM_ALIGNED8(p) (((uintptr_t)(p) & 7) == 0)
#define BM_ONES ((uint64_t)0x0101010101010101ULL)
#define BM_HIGHS ((uint64_t)0x8080808080808080ULL)
#define BM_HASZERO(x) (((x) - BM_ONES) & ~(x) & BM_HIGHS)


/* Forward copy. Safe for overlapping buffers when d < s (each source word is
 * read before the destination bytes at or above it are written), so memmove
 * uses it too. No restrict, on purpose. */
BM_INLINE void
bm_copy_forward(unsigned char* d, const unsigned char* s, size_t n)
{
	if (n < 16) {
		if (n >= 8 && BM_ALIGNED8((uintptr_t)d | (uintptr_t)s)) {
			*(bm_word*)d = *(const bm_word*)s;
			d += 8;
			s += 8;
			n -= 8;
		}
		while (n != 0) {
			*d++ = *s++;
			n--;
		}
		return;
	}

	/* align the destination */
	while (!BM_ALIGNED8(d)) {
		*d++ = *s++;
		n--;
	}

	bm_word* dw = (bm_word*)d;
	unsigned shift = (uintptr_t)s & 7;

	if (shift == 0) {
		const bm_word* sw = (const bm_word*)s;
		while (n >= 64) {
			uint64_t w0 = sw[0], w1 = sw[1], w2 = sw[2], w3 = sw[3];
			uint64_t w4 = sw[4], w5 = sw[5], w6 = sw[6], w7 = sw[7];
			dw[0] = w0; dw[1] = w1; dw[2] = w2; dw[3] = w3;
			dw[4] = w4; dw[5] = w5; dw[6] = w6; dw[7] = w7;
			sw += 8;
			dw += 8;
			n -= 64;
		}
		while (n >= 8) {
			*dw++ = *sw++;
			n -= 8;
		}
		s = (const unsigned char*)sw;
	} else {
		/* sw walks aligned source words; prev holds the word that contains
		 * the next source byte (at byte offset 'shift'). */
		const bm_word* sw = (const bm_word*)(s - shift);
		const unsigned rs = shift * 8, ls = 64 - rs;
		uint64_t prev = *sw++;
		while (n >= 64) {
			uint64_t w0 = sw[0], w1 = sw[1], w2 = sw[2], w3 = sw[3];
			uint64_t w4 = sw[4], w5 = sw[5], w6 = sw[6], w7 = sw[7];
			dw[0] = (prev >> rs) | (w0 << ls);
			dw[1] = (w0 >> rs) | (w1 << ls);
			dw[2] = (w1 >> rs) | (w2 << ls);
			dw[3] = (w2 >> rs) | (w3 << ls);
			dw[4] = (w3 >> rs) | (w4 << ls);
			dw[5] = (w4 >> rs) | (w5 << ls);
			dw[6] = (w5 >> rs) | (w6 << ls);
			dw[7] = (w6 >> rs) | (w7 << ls);
			prev = w7;
			sw += 8;
			dw += 8;
			n -= 64;
		}
		while (n >= 8) {
			uint64_t w = *sw++;
			*dw++ = (prev >> rs) | (w << ls);
			prev = w;
			n -= 8;
		}
		s = (const unsigned char*)sw - 8 + shift;
	}

	d = (unsigned char*)dw;
	while (n != 0) {
		*d++ = *s++;
		n--;
	}
}


/* Backward copy (from the end down). Safe for overlapping buffers when
 * d > s. */
BM_INLINE void
bm_copy_backward(unsigned char* d, const unsigned char* s, size_t n)
{
	unsigned char* de = d + n;
	const unsigned char* se = s + n;

	if (n < 16) {
		if (n >= 8 && BM_ALIGNED8((uintptr_t)de | (uintptr_t)se)) {
			de -= 8;
			se -= 8;
			*(bm_word*)de = *(const bm_word*)se;
			n -= 8;
		}
		while (n != 0) {
			*--de = *--se;
			n--;
		}
		return;
	}

	/* align the destination end */
	while (!BM_ALIGNED8(de)) {
		*--de = *--se;
		n--;
	}

	bm_word* dw = (bm_word*)de;
	unsigned shift = (uintptr_t)se & 7;

	if (shift == 0) {
		const bm_word* sw = (const bm_word*)se;
		while (n >= 64) {
			uint64_t w7 = sw[-1], w6 = sw[-2], w5 = sw[-3], w4 = sw[-4];
			uint64_t w3 = sw[-5], w2 = sw[-6], w1 = sw[-7], w0 = sw[-8];
			dw[-1] = w7; dw[-2] = w6; dw[-3] = w5; dw[-4] = w4;
			dw[-5] = w3; dw[-6] = w2; dw[-7] = w1; dw[-8] = w0;
			sw -= 8;
			dw -= 8;
			n -= 64;
		}
		while (n >= 8) {
			*--dw = *--sw;
			n -= 8;
		}
		se = (const unsigned char*)sw;
	} else {
		/* sw points at the aligned word holding the last wanted source
		 * bytes; next holds that word. */
		const bm_word* sw = (const bm_word*)(se - shift);
		const unsigned rs = shift * 8, ls = 64 - rs;
		uint64_t next = *sw;
		while (n >= 64) {
			uint64_t w7 = sw[-1], w6 = sw[-2], w5 = sw[-3], w4 = sw[-4];
			uint64_t w3 = sw[-5], w2 = sw[-6], w1 = sw[-7], w0 = sw[-8];
			dw[-1] = (w7 >> rs) | (next << ls);
			dw[-2] = (w6 >> rs) | (w7 << ls);
			dw[-3] = (w5 >> rs) | (w6 << ls);
			dw[-4] = (w4 >> rs) | (w5 << ls);
			dw[-5] = (w3 >> rs) | (w4 << ls);
			dw[-6] = (w2 >> rs) | (w3 << ls);
			dw[-7] = (w1 >> rs) | (w2 << ls);
			dw[-8] = (w0 >> rs) | (w1 << ls);
			next = w0;
			sw -= 8;
			dw -= 8;
			n -= 64;
		}
		while (n >= 8) {
			uint64_t w = *--sw;
			*--dw = (w >> rs) | (next << ls);
			next = w;
			n -= 8;
		}
		se = (const unsigned char*)sw + shift;
	}

	de = (unsigned char*)dw;
	while (n != 0) {
		*--de = *--se;
		n--;
	}
}


/* memmove semantics; memcpy uses this too, so overlapping memcpy calls keep
 * working like they did with the old forward-copying generic memcpy (and
 * better: they are correct in both directions). */
BM_INLINE void*
bm_memmove(void* dest, const void* source, size_t n)
{
	unsigned char* d = (unsigned char*)dest;
	const unsigned char* s = (const unsigned char*)source;

	if (d == s || n == 0)
		return dest;
	/* d - s < n (unsigned) means d lies inside (s, s + n): copy backward */
	if ((uintptr_t)d - (uintptr_t)s < n)
		bm_copy_backward(d, s, n);
	else
		bm_copy_forward(d, s, n);
	return dest;
}


BM_INLINE void*
bm_memset(void* dest, int c, size_t n)
{
	unsigned char* d = (unsigned char*)dest;
	const unsigned char b = (unsigned char)c;

	if (n < 16) {
		if (n >= 8 && BM_ALIGNED8(d)) {
			*(bm_word*)d = BM_ONES * b;
			d += 8;
			n -= 8;
		}
		while (n != 0) {
			*d++ = b;
			n--;
		}
		return dest;
	}

	const uint64_t v = BM_ONES * b;
	while (!BM_ALIGNED8(d)) {
		*d++ = b;
		n--;
	}
	bm_word* dw = (bm_word*)d;
	while (n >= 64) {
		dw[0] = v; dw[1] = v; dw[2] = v; dw[3] = v;
		dw[4] = v; dw[5] = v; dw[6] = v; dw[7] = v;
		dw += 8;
		n -= 64;
	}
	while (n >= 8) {
		*dw++ = v;
		n -= 8;
	}
	d = (unsigned char*)dw;
	while (n != 0) {
		*d++ = b;
		n--;
	}
	return dest;
}


BM_INLINE int
bm_memcmp(const void* _a, const void* _b, size_t n)
{
	const unsigned char* a = (const unsigned char*)_a;
	const unsigned char* b = (const unsigned char*)_b;

	if (n >= 16) {
		while (!BM_ALIGNED8(a)) {
			if (*a != *b)
				return *a - *b;
			a++;
			b++;
			n--;
		}
		unsigned shift = (uintptr_t)b & 7;
		if (shift == 0) {
			while (n >= 16) {
				if (*(const bm_word*)a != *(const bm_word*)b)
					break;
				if (((const bm_word*)a)[1] != ((const bm_word*)b)[1]) {
					a += 8;
					b += 8;
					n -= 8;
					break;
				}
				a += 16;
				b += 16;
				n -= 16;
			}
			while (n >= 8 && *(const bm_word*)a == *(const bm_word*)b) {
				a += 8;
				b += 8;
				n -= 8;
			}
		} else {
			const bm_word* bw = (const bm_word*)(b - shift);
			const unsigned rs = shift * 8, ls = 64 - rs;
			uint64_t prev = *bw++;
			while (n >= 8) {
				uint64_t w = *bw;
				if (*(const bm_word*)a != ((prev >> rs) | (w << ls)))
					break;
				prev = w;
				bw++;
				a += 8;
				b += 8;
				n -= 8;
			}
		}
		/* the byte loop below finds the difference inside the next word */
	}

	while (n != 0) {
		if (*a != *b)
			return *a - *b;
		a++;
		b++;
		n--;
	}
	return 0;
}


BM_INLINE int
bm_strcmp(const char* _a, const char* _b)
{
	const unsigned char* a = (const unsigned char*)_a;
	const unsigned char* b = (const unsigned char*)_b;

	if ((((uintptr_t)a ^ (uintptr_t)b) & 7) == 0) {
		/* same alignment: whole aligned words, stop at a difference or a
		 * NUL. Aligned loads never cross a page. */
		while (!BM_ALIGNED8(a)) {
			if (*a != *b || *a == 0)
				return *a - *b;
			a++;
			b++;
		}
		for (;;) {
			uint64_t x = *(const bm_word*)a;
			if (x != *(const bm_word*)b || BM_HASZERO(x))
				break;
			a += 8;
			b += 8;
		}
	} else {
		/* different alignment: align a, and read b with shifted aligned
		 * loads. The next b word is only loaded once the bytes of b we
		 * already hold are known to contain no NUL, so it always holds a
		 * byte strcmp has to look at. */
		while (!BM_ALIGNED8(a)) {
			if (*a != *b || *a == 0)
				return *a - *b;
			a++;
			b++;
		}
		unsigned shift = (uintptr_t)b & 7;
		const bm_word* bw = (const bm_word*)(b - shift);
		const unsigned rs = shift * 8, ls = 64 - rs;
		uint64_t prev = *bw++;
		for (;;) {
			/* b bytes still in prev: no NUL among them? */
			uint64_t tail = (prev >> rs) | (~(uint64_t)0 << (64 - rs));
			if (BM_HASZERO(tail))
				break;
			uint64_t w = *bw;
			uint64_t x = *(const bm_word*)a;
			if (x != ((prev >> rs) | (w << ls)) || BM_HASZERO(x))
				break;
			prev = w;
			bw++;
			a += 8;
			b += 8;
		}
	}

	while (*a == *b && *a != 0) {
		a++;
		b++;
	}
	return *a - *b;
}


#endif	/* BEACON_STRING_RISCV64_H */
