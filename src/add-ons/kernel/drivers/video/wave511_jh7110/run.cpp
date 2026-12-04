/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright 2026, The Beacon Project.
 *
 * Not linked and not called. This file is not in the Jamfile.
 * wave511_run_disabled() returns B_NOT_ALLOWED and does not touch
 * hardware. wave511_firmware_run() is the remap sequence and is not
 * called from wave511_run_disabled().
 *
 * Register facts are the VPU window offsets recorded in
 * docs/beacon/WAVE511-LINUX.md. Nothing here is copied from a Linux
 * driver or a vendor header. No firmware bytes. No GPIO.
 */


#include "run.h"


status_t
wave511_run_disabled()
{
	// Does not call wave511_firmware_run(). A load or store in the
	// decoder window can stall the bus while the block is gated, so
	// this entry does not map it, does not write remap, and does not
	// read the VCPU program counter.
	return B_NOT_ALLOWED;
}


// Byte offsets from the VPU window at physical 0x130a0000. The names
// in the comments are the register names for those offsets. None of
// these constants is a GPIO number.

// W5_PRODUCT_NUMBER, also the product-code register. Not a value read
// from a board.
static const uint32 kProductOffset = 0x1044;
// Expected product code. Compared with the word at offset 0x1044.
// Not itself an offset.
static const uint32 kWave511ProductCode = 0x5110;

// W5_VPU_REMAP_CTRL
static const uint32 kRemapCtrlOffset = 0x60;
// W5_VPU_REMAP_VADDR
static const uint32 kRemapVaddrOffset = 0x64;
// W5_VPU_REMAP_PADDR
static const uint32 kRemapPaddrOffset = 0x68;
// W5_VPU_REMAP_CORE_START
static const uint32 kRemapCoreStartOffset = 0x6c;
// W5_VCPU_CUR_PC. A non-zero word means the firmware is running.
static const uint32 kVcpuCurPcOffset = 0x4;

// Value stored at offset 0x6c after both remap pages. Not an offset.
static const uint32 kRemapCoreStart = 1;

// Two pages, index 0 and index 1. Each page is 1 MiB. Not an offset.
// The control word at offset 0x60 is bit 31, the page index shifted
// up by 12, bit 11, and the page length in 4 KiB units masked to 9 bits.
static const uint32 kRemapPageBytes = 1024u * 1024u;
static const uint32 kRemapPageCount = 2;
static const uint32 kRemapEnableBit = 1u << 31;
static const uint32 kRemapIndexShift = 12;
static const uint32 kRemapSizeBit = 1u << 11;
static const uint32 kRemapSizeShift = 12;
static const uint32 kRemapSizeMask = 0x1ffu;

// Code base is programmed on a 4 KiB boundary. Not an offset.
static const uint32 kCodeAlign = 0x1000;


static_assert(kProductOffset % 4 == 0, "product code is a 32-bit word");
static_assert(kRemapCtrlOffset % 4 == 0, "remap ctrl is a 32-bit word");
static_assert(kRemapVaddrOffset % 4 == 0, "remap vaddr is a 32-bit word");
static_assert(kRemapPaddrOffset % 4 == 0, "remap paddr is a 32-bit word");
static_assert(kRemapCoreStartOffset % 4 == 0, "remap core start is a 32-bit word");
static_assert(kVcpuCurPcOffset % 4 == 0, "vcpu pc is a 32-bit word");
static_assert(kRemapPageCount == 2, "two remap pages");


static void
io_fence()
{
	__asm__ __volatile__("fence iorw, iorw" ::: "memory");
}


static uint32
read_word(volatile uint32* regs, uint32 byteOffset)
{
	uint32 value = regs[byteOffset / 4];
	io_fence();
	return value;
}


static void
write_word(volatile uint32* regs, uint32 byteOffset, uint32 value)
{
	regs[byteOffset / 4] = value;
	io_fence();
}


static uint32
remap_control(uint32 index)
{
	uint32 sizeField = (kRemapPageBytes >> kRemapSizeShift) & kRemapSizeMask;
	return kRemapEnableBit | (index << kRemapIndexShift) | kRemapSizeBit
		| sizeField;
}


// Not called. wave511_run_disabled() does not call this. The Jamfile
// does not compile this file. A later caller would already have seen
// product code 0x5110 and would already have the firmware bytes in one
// DMA buffer. codeBase is that buffer's memory-port address from
// get_memory_map. Do not add the display alias 0x400000000. This
// function does not open a file, copy bytes, map the window, or touch
// GPIO. It does not write the command word at offset 0x100.
static status_t
wave511_firmware_run(volatile uint32* regs, phys_addr_t codeBase,
	size_t firmwareBytes, uint32* programCounter)
{
	if (regs == NULL || programCounter == NULL || firmwareBytes == 0)
		return B_BAD_VALUE;
	if (codeBase == 0 || codeBase > 0xffffffffu)
		return B_BAD_VALUE;
	if ((codeBase & (kCodeAlign - 1)) != 0)
		return B_BAD_VALUE;

	uint64 end = (uint64)codeBase + (uint64)kRemapPageBytes * kRemapPageCount;
	if (end > 0x100000000ull)
		return B_BAD_VALUE;

	// Offset 0x1044. Refuse every product other than 0x5110 before
	// any remap store.
	if (read_word(regs, kProductOffset) != kWave511ProductCode)
		return B_BAD_VALUE;

	uint32 base = (uint32)codeBase;
	for (uint32 index = 0; index < kRemapPageCount; index++) {
		uint32 page = index * kRemapPageBytes;
		// Offsets 0x60, 0x64, 0x68, in that order, for this page.
		// Virtual address is index * 1 MiB. Physical address is the
		// DMA buffer plus the same distance.
		write_word(regs, kRemapCtrlOffset, remap_control(index));
		write_word(regs, kRemapVaddrOffset, page);
		write_word(regs, kRemapPaddrOffset, base + page);
	}

	// Offset 0x6c, once, after both pages. Then offset 0x4.
	write_word(regs, kRemapCoreStartOffset, kRemapCoreStart);
	*programCounter = read_word(regs, kVcpuCurPcOffset);
	return B_OK;
}
