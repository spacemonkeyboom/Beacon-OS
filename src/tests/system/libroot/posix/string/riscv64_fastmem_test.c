/*
 * Copyright 2026, Beacon contributors.
 * Distributed under the terms of the MIT license.
 *
 * Correctness test and benchmark for the riscv64 libroot string cores
 * (src/system/libroot/posix/string/arch/riscv64/beacon_string_riscv64.h).
 *
 * The cores are compiled straight into this program, so the same source is
 * tested on the host (x86_64) and on the board (riscv64 Haiku):
 *
 *   host:  cc -O2 -Wall -I<haiku>/src/system/libroot/posix/string/arch/riscv64 \
 *             riscv64_fastmem_test.c -o fastmem_test && ./fastmem_test
 *   board: ./fastmem_test          (correctness, then exits 0/1)
 *          ./fastmem_test bench    (benchmark: new cores vs the old generic
 *                                   memcpy and vs the libroot in use)
 *
 * Correctness: every src/dst alignment 0-15, sizes 0-1024 plus large ones,
 * guard bytes around the destination, memmove overlaps in both directions,
 * memcmp/strcmp results against byte-by-byte references, and buffers that
 * end right before a PROT_NONE page (no word load may read past the data).
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include "beacon_string_riscv64.h"


static int sFailures = 0;

#define FAIL(...) do { \
	if (sFailures++ < 20) { printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); } \
} while (0)


static uint32_t sSeed = 12345;

static unsigned char
rnd(void)
{
	sSeed = sSeed * 1103515245 + 12345;
	return (unsigned char)(sSeed >> 16);
}


static void
fill(unsigned char* p, size_t n)
{
	for (size_t i = 0; i < n; i++)
		p[i] = rnd();
}


/* references, byte by byte, never optimised into library calls */
static int
ref_memcmp(const unsigned char* a, const unsigned char* b, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		if (((volatile const unsigned char*)a)[i] != b[i])
			return a[i] - b[i];
	}
	return 0;
}


static int
ref_strcmp(const unsigned char* a, const unsigned char* b)
{
	size_t i = 0;
	while (((volatile const unsigned char*)a)[i] == b[i] && a[i] != 0)
		i++;
	return a[i] - b[i];
}


static int
sign(int v)
{
	return (v > 0) - (v < 0);
}


#define GUARD 32
#define MAXN 1024


static void
test_copy(void)
{
	static unsigned char src[MAXN + 64], dst[MAXN + 64 + 2 * GUARD],
		expect[MAXN + 64 + 2 * GUARD];
	for (int sa = 0; sa < 16; sa++) {
		for (int da = 0; da < 16; da++) {
			for (size_t n = 0; n <= MAXN; n++) {
				fill(src, sizeof(src));
				fill(dst, sizeof(dst));
				memcpy(expect, dst, sizeof(dst));
				for (size_t i = 0; i < n; i++)
					expect[GUARD + da + i] = src[sa + i];
				void* r = bm_memmove(dst + GUARD + da, src + sa, n);
				if (r != dst + GUARD + da)
					FAIL("memcpy return sa=%d da=%d n=%zu", sa, da, n);
				if (ref_memcmp(dst, expect, sizeof(dst)) != 0)
					FAIL("memcpy sa=%d da=%d n=%zu", sa, da, n);
			}
		}
	}
}


static void
test_copy_large(void)
{
	static const size_t sizes[] = { 4095, 4096, 4097, 65536 + 3, 1 << 20 };
	for (size_t k = 0; k < sizeof(sizes) / sizeof(sizes[0]); k++) {
		size_t n = sizes[k];
		unsigned char* src = malloc(n + 32);
		unsigned char* dst = malloc(n + 32 + 2 * GUARD);
		unsigned char* expect = malloc(n + 32 + 2 * GUARD);
		for (int sa = 0; sa < 16; sa++) {
			for (int da = 0; da < 16; da += 3) {
				fill(src, n + 32);
				fill(dst, n + 32 + 2 * GUARD);
				memcpy(expect, dst, n + 32 + 2 * GUARD);
				for (size_t i = 0; i < n; i++)
					expect[GUARD + da + i] = src[sa + i];
				bm_memmove(dst + GUARD + da, src + sa, n);
				if (ref_memcmp(dst, expect, n + 32 + 2 * GUARD) != 0)
					FAIL("memcpy large sa=%d da=%d n=%zu", sa, da, n);
			}
		}
		free(src);
		free(dst);
		free(expect);
	}
}


static void
test_move(void)
{
	/* one buffer; copy n bytes from offset so to offset do, both in 0..63+ */
	enum { SPAN = 300 };
	static unsigned char buf[SPAN + 2 * 80 + 2 * GUARD], orig[sizeof(buf)],
		expect[sizeof(buf)];
	for (int so = 0; so < 80; so++) {
		for (int dof = 0; dof < 80; dof++) {
			for (size_t n = 0; n <= SPAN; n += (n < 40 ? 1 : 7)) {
				fill(buf, sizeof(buf));
				memcpy(orig, buf, sizeof(buf));
				memcpy(expect, buf, sizeof(buf));
				for (size_t i = 0; i < n; i++)
					expect[GUARD + dof + i] = orig[GUARD + so + i];
				bm_memmove(buf + GUARD + dof, buf + GUARD + so, n);
				if (ref_memcmp(buf, expect, sizeof(buf)) != 0)
					FAIL("memmove so=%d do=%d n=%zu", so, dof, n);
			}
		}
	}
	/* large overlaps, both directions */
	size_t n = 100000;
	unsigned char* b = malloc(n + 200);
	unsigned char* o = malloc(n + 200);
	unsigned char* e = malloc(n + 200);
	for (int delta = -67; delta <= 67; delta += 1) {
		if (delta == 0)
			continue;
		fill(b, n + 200);
		memcpy(o, b, n + 200);
		memcpy(e, b, n + 200);
		size_t so = 100, dof = 100 + delta;
		for (size_t i = 0; i < n - 100; i++)
			e[dof + i] = o[so + i];
		bm_memmove(b + dof, b + so, n - 100);
		if (ref_memcmp(b, e, n + 200) != 0)
			FAIL("memmove large delta=%d", delta);
	}
	free(b);
	free(o);
	free(e);
}


static void
test_memset(void)
{
	static unsigned char dst[MAXN + 64 + 2 * GUARD], expect[sizeof(dst)];
	for (int da = 0; da < 16; da++) {
		for (size_t n = 0; n <= MAXN; n++) {
			int c = (n & 1) ? 0 : (0x100 | rnd());
				/* high bits must be ignored */
			fill(dst, sizeof(dst));
			memcpy(expect, dst, sizeof(dst));
			for (size_t i = 0; i < n; i++)
				expect[GUARD + da + i] = (unsigned char)c;
			if (bm_memset(dst + GUARD + da, c, n) != dst + GUARD + da)
				FAIL("memset return");
			if (ref_memcmp(dst, expect, sizeof(dst)) != 0)
				FAIL("memset da=%d n=%zu", da, n);
		}
	}
}


static void
test_memcmp(void)
{
	static unsigned char a[MAXN + 32], b[MAXN + 32];
	for (int aa = 0; aa < 16; aa++) {
		for (int ba = 0; ba < 16; ba++) {
			for (size_t n = 0; n <= 300; n++) {
				fill(a, sizeof(a));
				memcpy(b + ba, a + aa, n);
				if (bm_memcmp(a + aa, b + ba, n) != 0)
					FAIL("memcmp equal aa=%d ba=%d n=%zu", aa, ba, n);
				/* one difference at every position (sampled for big n) */
				for (size_t p = 0; p < n; p += (n > 64 ? 5 : 1)) {
					unsigned char save = b[ba + p];
					b[ba + p] = rnd();
					int r = bm_memcmp(a + aa, b + ba, n);
					int e = ref_memcmp(a + aa, b + ba, n);
					if (sign(r) != sign(e) || (e != 0 && r != e))
						FAIL("memcmp aa=%d ba=%d n=%zu p=%zu r=%d e=%d",
							aa, ba, n, p, r, e);
					b[ba + p] = save;
				}
			}
		}
	}
}


static void
test_strcmp(void)
{
	static unsigned char a[400], b[400];
	for (int aa = 0; aa < 16; aa++) {
		for (int ba = 0; ba < 16; ba++) {
			for (size_t len = 0; len <= 200; len++) {
				fill(a, sizeof(a));
				for (size_t i = 0; i < len; i++) {
					if (a[aa + i] == 0)
						a[aa + i] = 1 + (i & 0x7f);
				}
				a[aa + len] = 0;
				fill(b, sizeof(b));
				memcpy(b + ba, a + aa, len + 1);
				if (bm_strcmp((char*)a + aa, (char*)b + ba) != 0)
					FAIL("strcmp equal aa=%d ba=%d len=%zu", aa, ba, len);
				for (size_t p = 0; p <= len; p += (len > 40 ? 3 : 1)) {
					unsigned char save = b[ba + p];
					b[ba + p] = rnd();
					if (b[ba + p] == save)
						b[ba + p] ^= 0x80;
					int r = bm_strcmp((char*)a + aa, (char*)b + ba);
					int e = ref_strcmp(a + aa, b + ba);
					if (sign(r) != sign(e))
						FAIL("strcmp aa=%d ba=%d len=%zu p=%zu r=%d e=%d",
							aa, ba, len, p, r, e);
					b[ba + p] = save;
				}
				/* high bytes compare as unsigned */
				if (len > 0) {
					unsigned char save = b[ba + len - 1];
					b[ba + len - 1] = 0xff;
					a[aa + len - 1] = 0x01;
					if (bm_strcmp((char*)a + aa, (char*)b + ba) >= 0)
						FAIL("strcmp unsigned aa=%d ba=%d len=%zu", aa, ba,
							len);
					b[ba + len - 1] = save;
				}
			}
		}
	}
}


/* Data that ends exactly at a page that is not mapped: any load beyond the
 * data's last aligned word would crash the test (SIGSEGV). */
static void
test_page_end(void)
{
	long page = sysconf(_SC_PAGESIZE);
	unsigned char* m = mmap(NULL, 4 * page, PROT_READ | PROT_WRITE,
		MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (m == MAP_FAILED) {
		printf("page-end test skipped (mmap)\n");
		return;
	}
	/* layout: [page A][PROT_NONE][page B][PROT_NONE] */
	mprotect(m + page, page, PROT_NONE);
	mprotect(m + 3 * page, page, PROT_NONE);
	unsigned char* endA = m + page;
	unsigned char* endB = m + 3 * page;
	static unsigned char tmp[600];

	for (size_t n = 0; n <= 520; n++) {
		for (int sa = 0; sa < 8; sa++) {
			/* source ends at endA - sa, dest ends at endB - da */
			for (int da = 0; da < 8; da++) {
				unsigned char* s = endA - sa - n;
				unsigned char* d = endB - da - n;
				fill(s, n);
				bm_memmove(d, s, n);
				if (ref_memcmp(d, s, n) != 0)
					FAIL("page-end memcpy n=%zu", n);
				if (bm_memcmp(d, s, n) != 0)
					FAIL("page-end memcmp n=%zu", n);
				/* backward move within page B ending at the guard */
				if (n > 3) {
					memcpy(tmp, d, n);
					bm_memmove(d + 3, d, n - 3);
					if (ref_memcmp(d + 3, tmp, n - 3) != 0)
						FAIL("page-end memmove n=%zu", n);
				}
				bm_memset(d, 0x5a, n);
			}
		}
	}
	/* strings ending right before the guard page, every alignment pair */
	for (size_t len = 0; len <= 100; len++) {
		for (int sa = 0; sa < 8; sa++) {
			for (int ba = 0; ba < 8; ba++) {
				unsigned char* s1 = endA - 1 - len - sa;
				unsigned char* s2 = endB - 1 - len - ba;
				memset(endA - 200, 0x41, 200);
				memset(endB - 200, 0x41, 200);
				/* place NULs so the string is len bytes, followed only by
				 * up to sa bytes */
				s1[len] = 0;
				s2[len] = 0;
				if (bm_strcmp((char*)s1, (char*)s2) != 0)
					FAIL("page-end strcmp len=%zu", len);
			}
		}
	}
	munmap(m, 4 * page);
}


/* ---- benchmark ---- */

/* the old Haiku generic memcpy (byte loop when alignments differ), copied
 * from src/system/libroot/posix/string/arch/generic/generic_memcpy.c */
static void* __attribute__((noinline))
old_memcpy(void* dest, const void* source, size_t count)
{
	uint8_t* d = (uint8_t*)dest;
	const uint8_t* s = (const uint8_t*)source;
	if (((uintptr_t)d & 7) == ((uintptr_t)s & 7)) {
		while (count > 0 && ((uintptr_t)d & 7) != 0) {
			*d++ = *s++;
			count--;
		}
		bm_word* dsz = (bm_word*)d;
		const bm_word* ssz = (const bm_word*)s;
		while (count >= 8) {
			*dsz++ = *ssz++;
			count -= 8;
		}
		d = (uint8_t*)dsz;
		s = (const uint8_t*)ssz;
	}
	while (count > 0) {
		*(volatile uint8_t*)d = *s;
		d++;
		s++;
		count--;
	}
	return dest;
}


static void* __attribute__((noinline))
new_memcpy(void* d, const void* s, size_t n)
{
	return bm_memmove(d, s, n);
}


static void* __attribute__((noinline))
new_memset(void* d, int c, size_t n)
{
	return bm_memset(d, c, n);
}


static double
now(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec * 1e-9;
}


typedef void* (*copy_fn)(void*, const void*, size_t);

static double
bench_copy(copy_fn f, unsigned char* dst, unsigned char* src, size_t n)
{
	size_t total = 0;
	size_t target = n >= 65536 ? (64u << 20) : (16u << 20);
	double t0 = now();
	while (total < target) {
		f(dst, src, n);
		__asm__ __volatile__("" ::: "memory");
		total += n;
	}
	double t = now() - t0;
	return total / t / 1e6;
}


static void
run_bench(void)
{
	static const size_t sizes[] = { 16, 64, 256, 4096, 1 << 20 };
	unsigned char* src = malloc((1 << 20) + 64);
	unsigned char* dst = malloc((1 << 20) + 64);
	fill(src, (1 << 20) + 64);
	memset(dst, 0, (1 << 20) + 64);
	printf("MB/s       size   align(s,d)    old-generic   new-core   libc-memcpy\n");
	for (size_t k = 0; k < sizeof(sizes) / sizeof(sizes[0]); k++) {
		static const int al[][2] = { { 0, 0 }, { 1, 0 }, { 0, 3 }, { 5, 2 } };
		for (int a = 0; a < 4; a++) {
			size_t n = sizes[k];
			unsigned char* s = src + al[a][0];
			unsigned char* d = dst + al[a][1];
			double o = bench_copy(old_memcpy, d, s, n);
			double nw = bench_copy(new_memcpy, d, s, n);
			double lc = bench_copy((copy_fn)memcpy, d, s, n);
			printf("memcpy %9zu   (%d,%d)      %10.0f %10.0f %10.0f\n", n,
				al[a][0], al[a][1], o, nw, lc);
		}
	}
	for (size_t k = 0; k < sizeof(sizes) / sizeof(sizes[0]); k++) {
		size_t n = sizes[k];
		size_t total = 0, target = 64u << 20;
		double t0 = now();
		while (total < target) {
			new_memset(dst + 3, 0x11, n);
			__asm__ __volatile__("" ::: "memory");
			total += n;
		}
		printf("memset %9zu   (-,3)      new-core %10.0f MB/s\n", n,
			total / (now() - t0) / 1e6);
	}
	free(src);
	free(dst);
}


int
main(int argc, char** argv)
{
	if (argc > 1 && strcmp(argv[1], "bench") == 0) {
		run_bench();
		return 0;
	}
	test_copy();
	printf("memcpy small (all alignments 0-15, sizes 0-%d): %s\n", MAXN,
		sFailures ? "FAIL" : "ok");
	test_copy_large();
	printf("memcpy large: %s\n", sFailures ? "FAIL" : "ok");
	test_move();
	printf("memmove overlap both directions: %s\n", sFailures ? "FAIL" : "ok");
	test_memset();
	printf("memset: %s\n", sFailures ? "FAIL" : "ok");
	test_memcmp();
	printf("memcmp: %s\n", sFailures ? "FAIL" : "ok");
	test_strcmp();
	printf("strcmp: %s\n", sFailures ? "FAIL" : "ok");
	test_page_end();
	printf("page-end (PROT_NONE guard): %s\n", sFailures ? "FAIL" : "ok");
	printf("%s (%d failures)\n", sFailures ? "FAILED" : "ALL PASSED",
		sFailures);
	return sFailures ? 1 : 0;
}
