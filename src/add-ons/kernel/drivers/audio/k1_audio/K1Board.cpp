/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright 2026, The Beacon Project.
 *
 * SpacemiT K1 board helpers for k1_audio: register block mapping, pad
 * multiplexing (MFPR) and GPIO output. Adapted from Beacon's own
 * busses/mmc/sdhci_k1/K1Board.cpp (M3, MIT); register layouts are facts
 * from the Linux K1 pinctrl/GPIO drivers (pinctrl-k1.c pin-to-MFPR order,
 * gpio-spacemit-k1.c bank offsets). Every access is an aligned 32-bit load
 * or store.
 */


#include "K1Audio.h"

#include <stdio.h>


// gpio-spacemit-k1.c: bank offsets and K1 register offsets.
static const uint32 kGpioBankOffset[4] = { 0x000, 0x004, 0x008, 0x100 };
enum {
	kGpioLevel		= 0x00,		// GPLR
	kGpioDirection	= 0x0c,		// GPDR, 1 = output
	kGpioSet		= 0x18,		// GPSR, write 1 to drive high
	kGpioSetDir		= 0x54,		// GSDR, write 1 to make output

	kPadMuxMask		= 0x7,
	// pinctrl-single,function-mask of the vendor DT: bits 3 (strong pull)
	// and 7 (slew rate) are kept from the current value.
	kPadFunctionMask = 0xff77,
};


area_id
k1_map_block(const char* name, phys_addr_t base, size_t size,
	volatile uint8*& regs)
{
	void* address = NULL;
	area_id area = map_physical_memory(name, base, size, B_ANY_KERNEL_ADDRESS,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, &address);
	regs = area >= 0 ? (volatile uint8*)address : NULL;
	return area;
}


static uint32
k1_pad_offset(uint32 pin)
{
	// pinctrl-k1.c spacemit_k1_pin_to_offset() (MFPR order).
	uint32 offset = 0;
	if (pin <= 85)
		offset = pin + 1;
	else if (pin <= 92)
		offset = pin + 37;
	else if (pin <= 97)
		offset = pin + 24;
	else if (pin == 98)
		offset = 93;
	else if (pin == 99)
		offset = 92;
	else if (pin == 100)
		offset = 91;
	else if (pin == 101)
		offset = 90;
	else if (pin == 102)
		offset = 95;
	else if (pin == 103)
		offset = 94;
	else if (pin <= 110)
		offset = pin + 6;
	else if (pin <= 127)
		offset = pin + 20;
	return offset << 2;
}


bool
k1_pad_set(volatile uint8* pinctrl, uint32 pin, uint32 value, const char* what)
{
	uint32 offset = k1_pad_offset(pin);
	if (offset == 0 || pinctrl == NULL)
		return false;
	uint32 before = k1_read32(pinctrl, offset);
	uint32 after = (before & ~(uint32)kPadFunctionMask)
		| (value & kPadFunctionMask);
	if (after != before)
		k1_write32(pinctrl, offset, after);
	uint32 now = k1_read32(pinctrl, offset);
	TRACE_K1("pad GPIO%" B_PRIu32 " (%s, MFPR +%#" B_PRIx32 "): %#" B_PRIx32
		" -> %#" B_PRIx32 "%s (mux %" B_PRIu32 ")\n", pin, what, offset, before,
		now, after == before ? " (already set)" : "", now & kPadMuxMask);
	return now == after;
}


bool
k1_gpio_ensure_high(volatile uint8* gpio, uint32 pin, const char* what)
{
	if (pin >= 128 || gpio == NULL)
		return false;
	uint32 bank = kGpioBankOffset[pin / 32];
	uint32 bit = 1u << (pin % 32);
	uint32 direction = k1_read32(gpio, bank + kGpioDirection);
	uint32 level = k1_read32(gpio, bank + kGpioLevel);
	bool wasHigh = (direction & bit) != 0 && (level & bit) != 0;
	if (!wasHigh) {
		// Level first, then direction (no glitch). GPSR/GSDR are
		// write-1-to-act, so other pins of the bank are untouched.
		k1_write32(gpio, bank + kGpioSet, bit);
		k1_write32(gpio, bank + kGpioSetDir, bit);
	}
	uint32 directionNow = k1_read32(gpio, bank + kGpioDirection);
	uint32 levelNow = k1_read32(gpio, bank + kGpioLevel);
	TRACE_K1("GPIO%" B_PRIu32 " (%s): %s/%d -> %s/%d%s\n", pin, what,
		(direction & bit) != 0 ? "output" : "input", (level & bit) != 0 ? 1 : 0,
		(directionNow & bit) != 0 ? "output" : "input",
		(levelNow & bit) != 0 ? 1 : 0, wasHigh ? " (already high, untouched)"
			: "");
	return (directionNow & bit) != 0 && (levelNow & bit) != 0;
}
