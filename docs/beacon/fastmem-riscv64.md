<!-- SPDX-License-Identifier: MIT -->
# riscv64 memcpy / memmove / memset / memcmp / strcmp without misaligned accesses

Status: **pending** (built; tested on x86_64 and under qemu-riscv64; board
benchmark not yet run). Replaces the Netfarer `mmapfix_fastmem.so` preload.

## The problem

The SiFive U74 cores in the JH7110 (VisionFive 2, VF2 Lite, Orange Pi RV)
have no misaligned access in hardware. A misaligned `lw`/`ld`/`sw`/`sd` traps
to OpenSBI, which emulates it in about 500-700 ns. Portable C cannot assume
misaligned access, so Haiku's generic string code copied **byte by byte**
whenever source and destination alignment differed:

| function | old code | slow case |
|---|---|---|
| `memcpy` | `arch/generic/generic_memcpy.c` | src/dst alignment differ mod 8: ~220-230 MB/s on the board |
| `memmove` | musl `memmove.c` | alignment differs: bytes |
| `memcmp` | `posix/string/memcmp.c` | not both 8-aligned: bytes |
| `strcmp` | `posix/string/strcmp.c` | not both 4-aligned: bytes |
| `memset` | `generic_memset.c` | fine, but not unrolled |

The kernel (including `user_memcpy()`/`user_memset()`, which are setjmp +
`memcpy` on riscv64), the EFI boot loader and `runtime_loader` used the same
files.

## Design

All cores are in one header,
`src/system/libroot/posix/string/arch/riscv64/beacon_string_riscv64.h`
(plain C, RV64GC only, no V/Zb*, little-endian, MIT). Thin wrappers
`riscv64_{memcpy,memmove,memset,memcmp,strcmp}.c` export the usual symbols.

* **Copy:** below 16 bytes, one aligned word if both pointers allow it, then
  bytes. Otherwise align the destination with up to 7 byte copies; if the
  source is now aligned too, copy 64 bytes per iteration with 8 loads then 8
  stores. If not, read the source with aligned 8-byte loads and build each
  destination word as `(prev >> 8k) | (next << (64 - 8k))` (k = source
  misalignment), 8 words per iteration. The tail is bytes.
* **memmove:** forward copy when `dst` is below `src` or the buffers do not
  overlap, otherwise the mirror-image backward copy (align the destination
  end, shifted loads going down).
* **memcpy = memmove:** overlapping `memcpy` is undefined, but the old
  `memcpy` copied forward and some programs may depend on it. One unsigned
  compare (`dst - src < n`) picks the direction, so overlap just works.
* **memset:** align, then 8 aligned 8-byte stores per iteration.
* **memcmp:** align `a`; compare words, with shifted loads for `b` if its
  alignment differs; on a mismatch the byte loop finds the first different
  byte (returns the byte difference, like before).
* **strcmp:** same alignment: aligned words with the "has zero byte" test.
  Different alignment: align `a`, shifted loads for `b`; the next `b` word is
  loaded only after the `b` bytes already held were checked for the NUL.
* **No over-reading into other pages:** every word load contains at least one
  byte the function must look at, so it can never touch a page the caller did
  not name. That keeps `user_memcpy()` fault handling exact and strings that
  end just before an unmapped page safe.
* GCC's loop-to-`memcpy` pattern pass is turned off in the header
  (`no-tree-loop-distribute-patterns`), so the byte loops cannot recurse.

Not changed: musl `strlen`, `memchr`, `strchr`, `strchrnul`, `strcpy`/`stpcpy`
already read whole words only from aligned addresses (or bytes), so they
never trap. `strcpy` with mismatched alignment stays a byte loop.

Linux `arch/riscv/lib/memcpy.S` and musl's `memcpy.c` use the same
shifted-copy idea; this code is written from scratch (no copied code).

## Wiring

* libroot: `src/system/libroot/posix/string/arch/riscv64/Jamfile`; generic
  `memcmp.c`/`strcmp.c` (`posix/string/Jamfile`) and musl `memmove.c`
  (`posix/musl/string/Jamfile`) are left out for riscv64.
* kernel: `src/system/kernel/lib/arch/riscv64/Jamfile`,
  `src/system/kernel/lib/Jamfile`.
* runtime_loader: `src/system/runtime_loader/Jamfile` (takes them from
  `posix_string_arch_riscv64.o`).
* EFI boot loader: `src/system/boot/Jamfile`.
* libroot exported symbols, versions and signatures: unchanged (diff of
  `readelf --dyn-syms` before/after is empty).

Build note: jam does not re-merge a merged object when a file is only
removed from its list. After this change, delete the old `posix_string.o`,
`posix_musl.o`, `posix_musl_string.o`, `kernel_lib_posix.o`,
`kernel_lib_posix_arch_riscv64.o`, `boot_libroot_*.o` and
`libruntime_loader*.a` under `generated.riscv64/objects` once.

## Tests

`src/tests/system/libroot/posix/string/riscv64_fastmem_test.c` compiles the
header into the test, so the same code runs on the host and on the board:
every src/dst alignment 0-15, sizes 0-1024 plus 4095-1 MiB, guard bytes
around the destination, memmove overlaps in both directions (small and
100 KB, deltas -67..67), memset with high bits in the value, memcmp/strcmp
against byte references (sign and unsigned bytes), and data ending right
before a `PROT_NONE` page.

Host: `cc -O2 -I src/system/libroot/posix/string/arch/riscv64
src/tests/system/libroot/posix/string/riscv64_fastmem_test.c -o t && ./t`

Board: `fastmem_test` (correctness), `fastmem_test bench` (MB/s for the old
generic memcpy, the new core and the `memcpy` of the libroot in use, for
aligned and mismatched pairs, 16 B to 1 MiB, plus memset).
