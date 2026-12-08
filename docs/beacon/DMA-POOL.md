<!-- SPDX-License-Identifier: MIT -->
# Beacon DMA pool: boot-reserved contiguous memory below 4 GiB

Status: pending (compile-tested 2026-12-05, not yet run on a board).

## Why

Haiku never moves physical pages. A driver that asks for a long physically
contiguous run (`create_area(..., B_32_BIT_CONTIGUOUS, ...)`) gets one only
if a free run that long still exists below 4 GiB. After hours of Netfarer on
the Orange Pi RV (8 GiB, of which only 3 GiB is below 4 GiB) it did not:

```
vm_page_allocate_page_run(): Failed to allocate run of length 3060 (0 785920) in second iteration
dc8200_overlay: ERROR: pool: create_area failed: Out of memory
```

3060 pages is the overlay's 12 MiB buffer pool; the Wave511 decoder needs a
23 MiB task buffer plus ~7 MiB per frame (about 100 MiB at 1080p). Wired
slab areas and user pages end up scattered over low memory, and no long run
comes back until reboot. Linux solves this with CMA. Beacon now does the
simple, dedicated variant.

## Design

* **Reservation.** `beacon_dma_pool_init()` (`src/system/kernel/vm/beacon_dma_pool.cpp`)
  runs at the start of `main2()` (`src/system/kernel/main.cpp`), after the
  VM, driver settings and threads are up and before any driver, file system
  or userland runs. It takes one `B_CONTIGUOUS` kernel area below 4 GiB,
  1 MiB aligned, not cleared (`CREATE_AREA_DONT_CLEAR`). It shows in
  `listarea 1` as `beacon dma pool`.
* **Dedicated.** Pages in the pool are used only by pool clients. Haiku has
  no movable-page allocation, so lending them to the page cache would
  bring back exactly the problem the pool solves.
* **Interface.** A private module built into the kernel,
  `generic/beacon_dma_pool/v1` (`headers/private/drivers/beacon_dma_pool.h`):
  `alloc(size, flags, owner, &block)`, `free(&block)`, `get_stats(&stats)`.
  A block has `phys`, `virt` (a cached kernel mapping, like `create_area`)
  and `size` (whole pages). `BEACON_DMA_CLEAR` zeroes it (through the cached
  mapping: flush before a non-coherent device reads).
  `BEACON_DMA_LONG_LIVED` puts it at the top of the pool. No public header
  or ABI changes; Haiku binary compatibility is untouched.
* **Allocator.** Best fit from the bottom for per-session buffers, top of the
  highest fitting gap for long-lived ones (the overlay pool), so a buffer
  kept until driver unload never splits the space where stream buffers come
  and go. Page granularity, up to 128 blocks, a sorted array; free checks
  address and size.
* **Clients.** `dc8200_overlay` (its 12 MiB streaming pool, long-lived and
  cleared; the stage-1 picture), `wave511_jh7110` (every DMA buffer:
  ring+work, task, frames, self-test) and `powervr_jh7110` (its 8 MiB
  firmware memory, long-lived, taken on the first GPU start and kept until
  the driver unloads; zeroed by the driver at every start). All take the
  module on first use. Later: the JPEG unit, camera.
* **Fallback.** No pool (other machine, `size_mib 0`, reservation failed):
  `get_module()` fails and the drivers use `create_area(B_32_BIT_CONTIGUOUS)`
  exactly as before. Pool full: that one allocation falls back to
  `create_area()` too (logged).
* **Wave511 parking.** Pool blocks go straight back to the pool when a stream
  closes; only fallback areas are still parked (`dma_put()` in `decode.cpp`).
  Parking pool blocks would only hide them from the overlay.

## Size

Driver settings file `beacon_dma_pool`
(`/boot/home/config/settings/kernel/drivers/beacon_dma_pool`, read by the
boot loader, so it works this early):

```
size_mib 256
```

`size_mib 0` turns the pool off. Without the file: on a StarFive JH7110 or
JH7110S (FDT root `compatible` starts with `starfive,jh7110`; the SoC, not the
board name) 256 MiB with >= 3.5 GiB RAM (Orange Pi RV, VisionFive 2 4/8 GB),
160 MiB with >= 1.5 GiB (2 GB boards, e.g. a 2 GB VisionFive 2 Lite), 96 MiB
with >= 768 MiB; off on every other machine. Never more than a quarter of
the RAM below 4 GiB, never more than 1 GiB.

Budget at 256 MiB: Wave511 1080p stream ~100 MiB, overlay 12 MiB (12.5
rounded), the stage-1 picture up to 8 MiB, PowerVR firmware memory 8 MiB:
about 128 MiB, leaving ~128 MiB for a second user (JPEG, video wallpaper's
own buffers) and for fragmentation inside the pool. The 160 MiB default of
2 GB boards still fits the same set (~32 MiB spare); at 96 MiB a 1080p
stream does not fit beside the others, and Wave511 falls back to
`create_area()` as before.

## Log lines

* Boot: `beacon_dma_pool: 256 MiB at 0x... (default; RAM 7xxx MiB, 3xxx MiB below 4 GiB)`
  or `beacon_dma_pool: off (...)`.
* Each new 32 MiB step of peak use: `beacon_dma_pool: high water 128 MiB of 256 MiB (...)`.
* A failed allocation: `beacon_dma_pool: <owner>: N KiB failed: used/total, largest free ...`
  followed by one `block` line per allocated block (owner and size).
* `dc8200_overlay: pool: 12533760 bytes at 0x... (Beacon DMA pool)`
  (or `(contiguous area)` when it fell back).
* `wave511_jh7110: dma: <name>: N KiB not in the DMA pool, trying a contiguous area`
  only when the pool could not serve it.
* `powervr_jh7110: firmware memory: 8192 KiB at 0x... (Beacon DMA pool), kept until the driver unloads`
  once per driver load (or `(contiguous area)`, after a
  `firmware memory: 8192 KiB not in the DMA pool` line).
* KDL: `dmapool` lists the pool and every block.

## Verify on the board

1. Boot; `grep beacon_dma_pool /var/log/syslog` shows the reservation, and
   `listarea 1 | grep "beacon dma pool"` shows the area.
2. Play a video in Netfarer (Wave511 + overlay):
   `dc8200_overlay: pool: ... (Beacon DMA pool)`, no
   `not in the DMA pool` lines, no `vm_page_allocate_page_run` failures.
3. Stress: leave Netfarer running with several heavy tabs for hours; every
   few minutes open and close a hardware video (also `kill -9` a Netfarer
   with a stream open) and run `dc8200_overlay_test stream` a few times.
   Pass: every stream still starts in hardware, the overlay still
   allocates, the syslog has no pool failure and no fallback lines, and the
   `wave511_jh7110: stream: closed; driver DMA ...` lines go back to the
   same small number after each stream (no growth = no leak in the pool).
