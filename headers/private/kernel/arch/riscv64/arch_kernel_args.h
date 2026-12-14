/*
** Copyright 2003, Axel Dörfler, axeld@pinc-software.de. All rights reserved.
** Distributed under the terms of the MIT License.
*/
#ifndef KERNEL_ARCH_RISCV64_KERNEL_ARGS_H
#define KERNEL_ARCH_RISCV64_KERNEL_ARGS_H

#ifndef KERNEL_BOOT_KERNEL_ARGS_H
#	error This file is included from <boot/kernel_args.h> only
#endif


#include <util/FixedWidthPointer.h>
#include <boot/uart.h>


#define _PACKED __attribute__((packed))

#define MAX_VIRTUAL_RANGES_TO_KEEP      32


enum {
	kPlatformNone,
	kPlatformMNative,
	kPlatformSbi,
};


// kernel args
typedef struct {
	// Virtual address range of RAM physical memory mapping region
	addr_range physMap;

	// The virtual ranges we want to keep in the kernel.
	uint32		num_virtual_ranges_to_keep;
	addr_range	virtual_ranges_to_keep[MAX_VIRTUAL_RANGES_TO_KEEP];

	// MNative hooks, or SBI
	uint32 machine_platform;

	uint64 timerFrequency; // in Hz

	// All following address are virtual
	FixedWidthPointer<void> acpi_root;
	FixedWidthPointer<void> fdt;

	addr_range	htif;
	addr_range	plic;
	addr_range	clint;

	uart_info	uart;

	uint32 hartIds[SMP_MAX_CPUS];
	uint32 plicContexts[SMP_MAX_CPUS];

	// Beacon: SiFive L2 cache controller (physical), set only on SoCs whose
	// display engine is not cache coherent (StarFive JH7110). The kernel then
	// flushes the boot frame buffer to RAM periodically. size 0 = unused.
	addr_range	ccache;

	// Beacon: CPU clock set or found by the boot loader (Hz), 0 = unknown.
	uint64		cpuFrequency;

	// Beacon: SoC family found by the boot loader (kRiscvSoc*), and what it
	// knows about the memory system. SoC-neutral: the kernel acts on the
	// back ends below, not on the SoC id.
	uint32		socId;
	// how page table entries carry memory types (kRiscvMemAttr*)
	uint32		memAttrBackend;
	// how to clean/invalidate data cache lines by address (kRiscvCacheOps*)
	uint32		cacheOpsBackend;
	// cache block size for cacheOpsBackend, in bytes (0 = unknown)
	uint32		cacheBlockSize;
	// bus masters (DMA) do not snoop the CPU caches (the K1 soc bus is
	// "dma-noncoherent")
	uint32		dmaNonCoherent;
	// physical RAM at or above this address is kept away from the kernel's
	// page allocator so that every DMA buffer is reachable (K1 low-2-GiB
	// mode). 0 = no limit.
	uint64		dmaLimit;
} _PACKED arch_kernel_args;


// Beacon: arch_kernel_args.socId
enum {
	kRiscvSocUnknown	= 0,
	kRiscvSocJh7110		= 1,	// StarFive JH7110 / JH7110S
	kRiscvSocK1			= 2,	// SpacemiT K1 / M1, Ky X1
	kRiscvSocD1			= 3,	// Allwinner D1 (reserved, not detected yet)
};

// Beacon: arch_kernel_args.memAttrBackend
enum {
	kRiscvMemAttrNone		= 0,	// PTE bits 59-63 stay 0 (PMA decides)
	kRiscvMemAttrSvpbmt		= 1,	// Svpbmt: PBMT field, bits 61-62
	kRiscvMemAttrXTheadMae	= 2,	// T-Head MAE: bits 59-63 (not done yet)
};

// Beacon: arch_kernel_args.cacheOpsBackend
enum {
	kRiscvCacheOpsNone		= 0,
	kRiscvCacheOpsZicbom	= 1,	// cbo.clean / cbo.inval / cbo.flush
	kRiscvCacheOpsXTheadCmo	= 2,	// th.dcache.* (not done yet)
};

#endif	/* KERNEL_ARCH_RISCV64_KERNEL_ARGS_H */
