/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright 2026, The Beacon Project.
 *
 * SpacemiT K1 board helpers for the sdhci_k1 SDIO host (Beacon M3). New
 * code; register layouts are facts from the Linux K1 drivers (see
 * K1Board.h and THIRD_PARTY.md). Every access is an aligned 32-bit load or
 * store, like the rest of this driver.
 */


#include "K1Board.h"

#include <KernelExport.h>
#include <OS.h>
#include <stdio.h>


// Beacon M9: bring-up traces only with "verbose on" in
// ~/config/settings/kernel/drivers/sdhci_k1; K1_SUMMARY lines always.
// This file is the SDIO (Wi-Fi) slot's board bring-up only, so
// "k1_sdio_verbose" turns its traces on too.
extern "C" bool sdhci_k1_verbose(void);
extern "C" bool sdhci_k1_sdio_verbose(void);
#define K1_SUMMARY(x...)	dprintf("K1: sdhci: " x)
#define K1_INFO(x...)	do { if (sdhci_k1_verbose() || sdhci_k1_sdio_verbose()) dprintf("K1: sdhci: " x); } while (false)


static const uint32 kApmuBase = 0xd4282800;
static const uint32 kApmuSize = 0x400;
static const uint32 kApmuSdh1ClkResCtrl = 0x058;

// gpio-spacemit-k1.c: bank offsets and K1 register offsets.
static const uint32 kGpioBankOffset[4] = { 0x000, 0x004, 0x008, 0x100 };
enum {
	kGpioLevel		= 0x00,		// GPLR
	kGpioDirection	= 0x0c,		// GPDR, 1 = output
	kGpioSet		= 0x18,		// GPSR, write 1 to drive high
	kGpioClear		= 0x24,		// GPCR, write 1 to drive low
	kGpioSetDir		= 0x54,		// GSDR, write 1 to make output
};


static inline void
k1_io_fence()
{
#if defined(__riscv)
	__asm__ __volatile__("fence iorw,iorw" ::: "memory");
#else
	__sync_synchronize();
#endif
}


static inline uint32
read32(volatile uint8* base, uint32 offset)
{
	uint32 value = *(volatile uint32*)(base + offset);
	k1_io_fence();
	return value;
}


static inline void
write32(volatile uint8* base, uint32 offset, uint32 value)
{
	k1_io_fence();
	*(volatile uint32*)(base + offset) = value;
	k1_io_fence();
}


//! Maps a K1 register block; returns the area (or < 0).
static area_id
map_block(const char* name, phys_addr_t base, size_t size, bool write,
	volatile uint8*& regs)
{
	void* address = NULL;
	area_id area = map_physical_memory(name, base, size, B_ANY_KERNEL_ADDRESS,
		B_KERNEL_READ_AREA | (write ? B_KERNEL_WRITE_AREA : 0), &address);
	regs = area >= 0 ? (volatile uint8*)address : NULL;
	return area;
}


// #pragma mark - pads


uint32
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
k1_pad_read(uint32 pin, uint32& value)
{
	uint32 offset = k1_pad_offset(pin);
	if (offset == 0)
		return false;
	volatile uint8* regs;
	area_id area = map_block("k1 pinctrl (sdhci)", kK1PinctrlBase,
		kK1PinctrlSize, false, regs);
	if (area < 0)
		return false;
	value = read32(regs, offset);
	delete_area(area);
	return true;
}


bool
k1_pad_set(uint32 pin, uint32 value, const char* what)
{
	uint32 offset = k1_pad_offset(pin);
	if (offset == 0)
		return false;
	volatile uint8* regs;
	area_id area = map_block("k1 pinctrl (sdhci)", kK1PinctrlBase,
		kK1PinctrlSize, true, regs);
	if (area < 0) {
		K1_INFO("pad GPIO%" B_PRIu32 ": cannot map pinctrl\n", pin);
		return false;
	}
	uint32 before = read32(regs, offset);
	uint32 after = (before & ~(uint32)kK1PadFunctionMask)
		| (value & kK1PadFunctionMask);
	if (after != before)
		write32(regs, offset, after);
	uint32 now = read32(regs, offset);
	K1_INFO("pad GPIO%" B_PRIu32 " (%s, MFPR +%#" B_PRIx32 "): %#" B_PRIx32
		" -> %#" B_PRIx32 "%s (mux %" B_PRIu32 ")\n", pin, what, offset,
		before, now, after == before ? " (already set)" : "",
		now & kK1PadMuxMask);
	delete_area(area);
	return now == after;
}


// #pragma mark - GPIO


bool
k1_gpio_set_output(uint32 gpio, bool high)
{
	if (gpio >= 128)
		return false;
	volatile uint8* regs;
	area_id area = map_block("k1 gpio (sdhci)", kK1GpioBase, kK1GpioSize,
		true, regs);
	if (area < 0) {
		K1_INFO("GPIO%" B_PRIu32 ": cannot map the GPIO controller\n", gpio);
		return false;
	}
	uint32 bank = kGpioBankOffset[gpio / 32];
	uint32 bit = 1u << (gpio % 32);
	// Level first, then direction (no glitch). GPSR/GPCR/GSDR are
	// write-1-to-act, so other pins of the bank (USB, LEDs) are untouched.
	write32(regs, bank + (high ? kGpioSet : kGpioClear), bit);
	write32(regs, bank + kGpioSetDir, bit);
	bool ok = ((read32(regs, bank + kGpioDirection) & bit) != 0);
	delete_area(area);
	return ok;
}


bool
k1_gpio_log(uint32 gpio, const char* what)
{
	if (gpio >= 128)
		return false;
	volatile uint8* regs;
	area_id area = map_block("k1 gpio (sdhci)", kK1GpioBase, kK1GpioSize,
		false, regs);
	if (area < 0)
		return false;
	uint32 bank = kGpioBankOffset[gpio / 32];
	uint32 bit = 1u << (gpio % 32);
	uint32 direction = read32(regs, bank + kGpioDirection);
	uint32 level = read32(regs, bank + kGpioLevel);
	delete_area(area);

	uint32 pad = 0;
	bool havePad = k1_pad_read(gpio, pad);
	char padText[48] = "?";
	if (havePad) {
		snprintf(padText, sizeof(padText), "%#" B_PRIx32 " (mux %" B_PRIu32
			")", pad, pad & kK1PadMuxMask);
	}
	K1_INFO("GPIO%" B_PRIu32 " (%s): %s, level %d, pad %s\n", gpio, what,
		(direction & bit) != 0 ? "output" : "input", (level & bit) != 0 ? 1 : 0,
		padText);
	return true;
}


// #pragma mark - SDH1 clock


status_t
k1_sdh1_clock_enable(uint32& rawBefore, uint32& rawAfter)
{
	volatile uint8* apmu;
	area_id area = map_block("k1 apmu (sdhci sdh1)", kApmuBase, kApmuSize,
		true, apmu);
	if (area < 0) {
		rawBefore = rawAfter = 0;
		return area;
	}

	uint32 value = read32(apmu, kApmuSdh1ClkResCtrl);
	rawBefore = value;
	uint32 mux = (value >> kK1Sdh1MuxShift) & 0x7;
	bool running = (value & kK1Sdh1Gate) != 0
		&& (value & kK1Sdh1ResetDeassert) != 0
		&& (mux == 0 || mux == 1 || mux == 4 || mux == 5 || mux == 6);
	if (running) {
		rawAfter = value;
		K1_INFO("sdh1 clock: APMU 0x58 = %#" B_PRIx32 " (running, kept)\n",
			value);
		delete_area(area);
		return B_OK;
	}

	K1_INFO("sdh1 clock: APMU 0x58 = %#" B_PRIx32 " (gate %d, reset %s, mux %"
		B_PRIu32 ", div %" B_PRIu32 "): enabling at 204.8 MHz\n", value,
		(value & kK1Sdh1Gate) != 0 ? 1 : 0,
		(value & kK1Sdh1ResetDeassert) != 0 ? "released" : "ASSERTED", mux,
		((value >> kK1Sdh1DivShift) & 0x7) + 1);

	// Linux order: clock enabled (gate), rate set (mux/div, then FC, wait
	// for FC to clear, <= 10 ms), reset released.
	value |= kK1Sdh1Gate;
	write32(apmu, kApmuSdh1ClkResCtrl, value);
	spin(10);

	value &= ~((0x7u << kK1Sdh1MuxShift) | (0x7u << kK1Sdh1DivShift)
		| kK1Sdh1FreqChange);
	value |= (0u << kK1Sdh1MuxShift) | (1u << kK1Sdh1DivShift);
	write32(apmu, kApmuSdh1ClkResCtrl, value);
	write32(apmu, kApmuSdh1ClkResCtrl, value | kK1Sdh1FreqChange);
	bigtime_t deadline = system_time() + 10000;
	bool fcDone = false;
	while (system_time() < deadline) {
		if ((read32(apmu, kApmuSdh1ClkResCtrl) & kK1Sdh1FreqChange) == 0) {
			fcDone = true;
			break;
		}
		spin(5);
	}
	if (!fcDone) {
		K1_INFO("sdh1 clock: frequency change did not complete in 10 ms (%#"
			B_PRIx32 ")\n", read32(apmu, kApmuSdh1ClkResCtrl));
	}

	value = read32(apmu, kApmuSdh1ClkResCtrl) | kK1Sdh1ResetDeassert;
	write32(apmu, kApmuSdh1ClkResCtrl, value);
	spin(100);

	rawAfter = read32(apmu, kApmuSdh1ClkResCtrl);
	K1_INFO("sdh1 clock: APMU 0x58 now %#" B_PRIx32 "\n", rawAfter);
	delete_area(area);
	return B_OK;
}
