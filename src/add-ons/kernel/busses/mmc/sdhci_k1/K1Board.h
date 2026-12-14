/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright 2026, The Beacon Project.
 *
 * SpacemiT K1 board helpers for the sdhci_k1 SDIO host (Beacon M3): the
 * SDH1 clock/reset in the APMU, pad multiplexing (MFPR) and plain GPIO
 * output for the Wi-Fi module's WL_REG_ON line.
 *
 * Register facts (no code) from the Linux K1 drivers and vendor device
 * trees, see THIRD_PARTY.md: pinctrl-k1.c (MFPR offset = (pin + 1) * 4 for
 * pins 0..85), gpio-spacemit-k1.c (bank offsets and register layout),
 * ccu-k1.c / reset-spacemit-k1.c (SDH1 gate, mux, divider, FC, reset bits),
 * Orange Pi RV2 vendor Linux DT x1_orangepi-rv2.dts (mmc2 pins, GPIO67/66).
 */
#ifndef _SDHCI_K1_BOARD_H_
#define _SDHCI_K1_BOARD_H_


#include <SupportDefs.h>


enum {
	// Pad control (MFPR), pinctrl@d401e000.
	kK1PinctrlBase		= 0xd401e000,
	kK1PinctrlSize		= 0x1000,
	kK1PadMuxMask		= 0x7,
	// pinctrl-single,function-mask of the vendor DT: bits 3 (strong pull)
	// and 7 (slew rate) are kept from the current value.
	kK1PadFunctionMask	= 0xff77,

	// GPIO controller, gpio@d4019000: 4 banks of 32.
	kK1GpioBase			= 0xd4019000,
	kK1GpioSize			= 0x800,

	// APMU SDH1 clock/reset control (0xd4282800 + 0x58).
	kK1Sdh1ResetDeassert	= 1 << 1,	// RESET_SDH1: 1 = out of reset
	kK1Sdh1Gate				= 1 << 4,
	kK1Sdh1MuxShift			= 5,		// 3 bits
	kK1Sdh1DivShift			= 8,		// 3 bits, rate = parent / (div + 1)
	kK1Sdh1FreqChange		= 1 << 11,	// FC, self-clearing
};


// Orange Pi RV2 Wi-Fi (AP6256 on sdhci1), vendor Linux DT
// x1_orangepi-rv2.dts (orange-pi-6.6-ky): pinctrl_mmc2 = GPIO15..20 in
// MUX_MODE1, pull-up, 1.8 V drive 2; wlan-pwrseq regon-gpios = GPIO67
// active high, hostwake-gpios = GPIO66.
enum {
	kRv2WifiRegOnGpio		= 67,
	kRv2WifiHostWakeGpio	= 66,
	kRv2BtResetGpio			= 63,
	kRv2Mmc2FirstPin		= 15,	// data3, data2, data1, data0, cmd, clk
	kRv2Mmc2PinCount		= 6,
	// MUX_MODE1 | EDGE_NONE | PULL_UP | PAD_1V8_DS2
	kRv2Mmc2PadValue		= 0x1 | 0x40 | 0xc000 | 0x1000,
	// MUX_MODE0 | EDGE_NONE | PULL_UP | PAD_3V_DS4 (vendor gpio-range)
	kRv2RegOnPadValue		= 0x0 | 0x40 | 0xc000 | 0x400,
	// Orange Pi U-Boot DT: vcc3v3_pcie = regulator-fixed, GPIO116 active
	// high, always-on + boot-on; vendor Linux DT pads it MUX_MODE0 |
	// PULL_UP | PAD_1V8_DS2 (PCIe1 x1,pwr_on). spacemit U-Boot leaves it.
	kRv2WifiAuxPowerGpio		= 116,
	kRv2WifiAuxPowerPadValue	= 0x0 | 0x40 | 0xc000 | 0x1000,
};


// Milk-V Jupiter Wi-Fi (Beacon M9, UNTESTED: no Jupiter has run Beacon),
// vendor Linux DT k1-x_milkv-jupiter.dts (milkv-jupiter bl-v1.0.y): the
// SDIO module also sits on sdhci1 with pinctrl_mmc2 = the same GPIO15..20
// pads (k1-x_pinctrl.dtsi); rf-pwrseq pwr-gpios = GPIO67 (module power,
// pad PAD_3V_DS4 in the gpio-range), wlan-pwrseq regon-gpios = GPIO116
// (pad MUX_MODE0 | PULL_UP | PAD_1V8_DS2), host wake GPIO66, BT reset
// GPIO63. The chip is not documented (the DT says "bcmdhd"); bwfm attaches
// only if it knows it.
enum {
	kJupiterWifiPowerGpio		= 67,
	kJupiterWifiPowerPadValue	= 0x0 | 0x40 | 0xc000 | 0x400,
	kJupiterWifiRegOnGpio		= 116,
	kJupiterWifiRegOnPadValue	= 0x0 | 0x40 | 0xc000 | 0x1000,
	kJupiterWifiHostWakeGpio	= 66,
};


uint32		k1_pad_offset(uint32 pin);
bool		k1_pad_read(uint32 pin, uint32& value);
bool		k1_pad_set(uint32 pin, uint32 value, const char* what);

bool		k1_gpio_set_output(uint32 gpio, bool high);
bool		k1_gpio_log(uint32 gpio, const char* what);

/*!	Makes sure the SDH1 controller clock is running and out of reset
	before anything touches its registers (U-Boot leaves sdhci1 disabled on
	the RV2; accessing a gated K1 peripheral can hang the bus). Keeps a
	running configuration; otherwise selects PLL1/6 = 409.6 MHz divided by
	2 = 204.8 MHz (the same rate U-Boot gives the SD slot). Returns the raw
	register value after the change in \a rawAfter.
*/
status_t	k1_sdh1_clock_enable(uint32& rawBefore, uint32& rawAfter);


#endif	// _SDHCI_K1_BOARD_H_
