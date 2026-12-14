/*
 * SPDX-License-Identifier: ISC AND MIT
 *
 * Copyright (c) 2019 Patrick Wildt <patrick@blueri.se>
 * Copyright (c) 2026 Mark Kettenis <kettenis@openbsd.org>
 * Transfer method after upstream OpenSBI lib/utils/i2c/fdt_i2c_spacemit.c,
 * Copyright (c) 2026 Aurelien Jarno (BSD-2-Clause); no code copied.
 * Copyright 2026, The Beacon Project (Haiku port and changes, MIT).
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 *
 * Beacon: restart / power-off on SpacemiT K1 boards with the SpacemiT P1
 * PMIC (spm8821; Orange Pi RV2, Milk-V Jupiter, Banana Pi F3).
 *
 * Seen on the RV2 (2026-12-08): shutdown reached "restarting", then nothing.
 * SBI SRST does nothing there: the vendor OpenSBI 1.3 on the RV2 SPI NOR has
 * no K1 system-reset device (lib/utils/reset has none for SpacemiT;
 * upstream OpenSBI only gained fdt_reset_spacemit_p1 in 2026). So the
 * kernel does what Linux (spacemit-p1-reboot.c), OpenBSD (smtpmic.c),
 * upstream OpenSBI (fdt_reset_spacemit_p1.c) and the RV2 vendor U-Boot
 * (ky_pmic_wdt.c expire_now) all do, right before SRST:
 *
 *   1. TWSI8 (0xd401d800, the "power" I2C, pads PWR_SCL/PWR_SDA) clock on:
 *      APBC_TWSI8_CLK_RST (APBC + 0x20) = bus + function clock, reset
 *      released. The register is write-only (reads 0, Linux ccu-k1.c).
 *   2. Polled TWSI transfers to the P1 at 0x41 (registers from OpenBSD
 *      smtiic.c; since 12-11 the transfer itself works like upstream
 *      OpenSBI fdt_i2c_spacemit.c: unit reset per transfer, byte done when
 *      ICR.TB clears, wait for unit + bus idle after the STOP, bounded bus
 *      recovery with up to 9 SCL pulses; see "polled TWSI master" below):
 *      read PWR_CTRL2 (0x7e), set bit 1 (SW reset) or bit 2 (SW shutdown).
 *      For a restart, first set bit 2 of the "alive" register 0xab
 *      (SYS_REBOOT_FLAG), as the vendor U-Boot does for "reset", so its SPL
 *      treats the next start as a reboot.
 *   3. If the board still runs 1 s later and this is a restart: SoC
 *      watchdog (0xd4080000, the RV2 U-Boot's own "reset" path via
 *      wdt-reboot): WDT clock on (MPMU_WDTPCR), match 1 tick, counter +
 *      reset enabled, MPMU_APRR.WDTR so the watchdog resets the chip.
 *      Register facts from RT-Thread watchdog-k1x.c (Apache-2.0) and vendor
 *      U-Boot ky_wdt.c (read only), no code copied.
 *   4. Otherwise return; the caller goes on with SBI SRST as before.
 *
 * Runs with interrupts off and no drivers: only spin() and MMIO through
 * pages mapped at boot (arch_k1_restart_init). Settings (kernel safemode
 * file): beacon_k1_no_pmic (skip the P1, watchdog only),
 * beacon_k1_no_wdt (skip the watchdog fallback).
 */


#include <KernelExport.h>

#include <boot/kernel_args.h>
#include <arch/riscv64/beacon_k1_board.h>
#include <safemode.h>
#include <string.h>
#include <vm/vm.h>


#define K1R_LOG(x...) dprintf("K1: restart: " x)


// Physical addresses
static const phys_addr_t kApbcBase = 0xd4015000;
static const phys_addr_t kTwsi8Page = 0xd401d000;
static const uint32 kTwsi8Offset = 0x800;			// TWSI8 = 0xd401d800
static const phys_addr_t kMpmuBase = 0xd4050000;	// WDTPCR page
static const phys_addr_t kMpmuAprrPage = 0xd4051000;
static const phys_addr_t kWdtBase = 0xd4080000;

// APBC / MPMU
static const uint32 kApbcTwsi8 = 0x20;			// write-only
static const uint32 kApbcTwsi8On = 0x3;			// bus + func clock, no reset
static const uint32 kMpmuWdtpcr = 0x200;
static const uint32 kWdtpcrClocks = 0x3;
static const uint32 kWdtpcrReset = 1u << 2;		// 1 = held in reset
static const uint32 kMpmuAprr = 0x20;			// in the 0xd4051000 page
static const uint32 kAprrWdtr = 1u << 4;		// watchdog resets the chip

// Watchdog
enum {
	kWdtWfar = 0xb0,
	kWdtWsar = 0xb4,
	kWdtWmer = 0xb8,
	kWdtWmr = 0xbc,
	kWdtWsr = 0xc0,
	kWdtWcr = 0xc8,
};

// TWSI (I2C) registers. Offsets and ICR/ISR bits: OpenBSD smtiic.c.
// RST_CYC, ICR.RSTREQ, ISR.UB/ALD/BED and IBMR are register facts read in
// the Ky/SpacemiT vendor Linux driver (i2c-x1.c, GPL, nothing copied).
enum {
	kTwsiIcr			= 0x00,
	kTwsiIsr			= 0x04,
	kTwsiIdbr			= 0x0c,
	kTwsiRstCyc			= 0x18,		// SCL pulses for a bus reset request
	kTwsiIbmr			= 0x1c,		// bus monitor: bit 0 SDA, bit 1 SCL

	kIcrGcd				= 1u << 21,
	kIcrUnitEnable		= 1u << 14,
	kIcrSclEnable		= 1u << 13,
	kIcrMasterAbort		= 1u << 12,
	kIcrBusResetRequest	= 1u << 11,
	kIcrUnitReset		= 1u << 10,
	kIcrTransferByte	= 1u << 3,
	kIcrAckNak			= 1u << 2,
	kIcrStop			= 1u << 1,
	kIcrStart			= 1u << 0,

	kIsrBusError		= 1u << 22,
	kIsrRxFull			= 1u << 20,
	kIsrTxEmpty			= 1u << 19,
	kIsrArbitrationLoss	= 1u << 18,
	kIsrBusBusy			= 1u << 16,
	kIsrUnitBusy		= 1u << 15,
	kIsrAckNak			= 1u << 14,

	kIbmrSda			= 1u << 0,
	kIbmrScl			= 1u << 1,
};
static const uint32 kIsrInit = 0xfdfc0000;	// write-1-to-clear all

// SpacemiT P1
static const uint8 kP1Address = 0x41;
static const uint8 kP1PwrCtrl2 = 0x7e;
static const uint8 kP1SwShutdown = 1u << 2;
static const uint8 kP1SwReset = 1u << 1;
static const uint8 kP1Alive = 0xab;
static const uint8 kP1AliveRebootFlag = 1u << 2;

static const int kByteLoops = 1000;		// x 10 us = 10 ms per byte
static const int kIdleLoops = 200;		// x 10 us = 2 ms for STOP + bus free
static const int kAttempts = 3;


static bool sIsK1 = false;
static bool sUsePmic = true;
static bool sUseWdt = true;
static volatile uint8* sApbc = NULL;
static volatile uint8* sTwsi = NULL;
static volatile uint8* sMpmu = NULL;
static volatile uint8* sMpmuAprr = NULL;
static volatile uint8* sWdt = NULL;

// Where the last TWSI transfer stopped, for the log.
static const char* sTwsiStep = "none";
static uint32 sTwsiIsr = 0;


static inline uint32
rd(volatile uint8* base, uint32 offset)
{
	return *(volatile uint32*)(base + offset);
}


static inline void
wr(volatile uint8* base, uint32 offset, uint32 value)
{
	*(volatile uint32*)(base + offset) = value;
}


static volatile uint8*
map_page(const char* name, phys_addr_t base)
{
	void* address = NULL;
	area_id area = map_physical_memory(name, base, B_PAGE_SIZE,
		B_ANY_KERNEL_ADDRESS, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA,
		&address);
	return area >= 0 ? (volatile uint8*)address : NULL;
}


// #pragma mark - polled TWSI master


/*	Beacon 12-11 (Jupiter): the first version (OpenBSD smtiic.c style)
	returned from a byte as soon as ISR said "TX empty" / "RX full" and then
	cleared ICR.IUE at once. Those ISR bits come before the controller has
	clocked the ACK/NAK bit and the STOP. The unit was switched off in the
	middle of a byte, ICR.TB/STOP stayed set, and the next transfer started
	on a bus that was still busy: on the Jupiter every transfer after the
	first one per unit reset timed out, and the P1 (sending the last bit of
	0x00/0xf0, a 0) was left holding SDA low.

	Now, like upstream OpenSBI's fdt_i2c_spacemit.c (Aurelien Jarno,
	BSD-2-Clause) and the vendor Linux PIO path: unit reset before every
	transfer, unit enabled for the whole transfer, a byte is done only when
	the hardware clears ICR.TB, and after the STOP we wait until the unit and
	the bus are idle (ISR.UB/IBB clear, SDA and SCL high) before switching the
	unit off. A stuck bus is recovered first (unit reset, then up to 9 SCL
	pulses through RST_CYC + ICR.RSTREQ).
*/


static void
twsi_clock_on()
{
	// Write-only register: always write the full value.
	wr(sApbc, kApbcTwsi8, kApbcTwsi8On);
	spin(10);
}


static inline bool
twsi_lines_high()
{
	return (rd(sTwsi, kTwsiIbmr) & (kIbmrSda | kIbmrScl))
		== (kIbmrSda | kIbmrScl);
}


static void
twsi_log(const char* when)
{
	uint32 ibmr = rd(sTwsi, kTwsiIbmr);
	K1R_LOG("twsi8 %s: ICR %#" B_PRIx32 " ISR %#" B_PRIx32 " (SDA %d SCL %d)\n",
		when, rd(sTwsi, kTwsiIcr), rd(sTwsi, kTwsiIsr), (int)(ibmr & 1),
		(int)((ibmr >> 1) & 1));
}


//! Unit reset, status cleared, then unit + SCL on (standard mode).
static void
twsi_unit_reset()
{
	wr(sTwsi, kTwsiIcr, 0);
	spin(10);
	wr(sTwsi, kTwsiIcr, kIcrUnitReset);
	spin(10);
	wr(sTwsi, kTwsiIcr, 0);
	wr(sTwsi, kTwsiIsr, kIsrInit);
	wr(sTwsi, kTwsiIcr, kIcrUnitEnable | kIcrSclEnable | kIcrGcd);
	spin(10);
}


/*!	Bounded bus recovery. A slave that lost clocks in the middle of a byte
	keeps SDA low until it gets the rest of them: reset the unit, then clock
	SCL once at a time (at most 9) until SDA is high again.
*/
static void
twsi_recover(const char* why)
{
	if (twsi_lines_high()
		&& (rd(sTwsi, kTwsiIsr) & (kIsrUnitBusy | kIsrBusBusy)) == 0)
		return;

	twsi_log(why);
	twsi_unit_reset();
	int pulses = 0;
	while (pulses < 9 && (rd(sTwsi, kTwsiIbmr) & kIbmrSda) == 0) {
		wr(sTwsi, kTwsiRstCyc, 1);
		wr(sTwsi, kTwsiIcr, kIcrBusResetRequest);
		spin(30);
		pulses++;
	}
	twsi_unit_reset();
	uint32 ibmr = rd(sTwsi, kTwsiIbmr);
	K1R_LOG("twsi8 bus recovery: unit reset + %d SCL pulse(s), now SDA %d "
		"SCL %d ISR %#" B_PRIx32 "%s\n", pulses, (int)(ibmr & 1),
		(int)((ibmr >> 1) & 1), rd(sTwsi, kTwsiIsr),
		(ibmr & kIbmrSda) == 0 ? " (SDA STILL LOW)" : "");
}


/*!	One byte. \a control is START and/or STOP|ACKNAK; the byte is done when
	the hardware clears ICR.TB (ACK/NAK clocked, STOP sent if asked).
*/
static status_t
twsi_xfer_byte(const char* step, uint32 control, uint8& data, bool read)
{
	sTwsiStep = step;
	if (!read)
		wr(sTwsi, kTwsiIdbr, data);
	wr(sTwsi, kTwsiIcr, (rd(sTwsi, kTwsiIcr)
			& ~(kIcrStart | kIcrStop | kIcrAckNak | kIcrMasterAbort))
		| control | kIcrUnitEnable | kIcrTransferByte);

	bool done = false;
	for (int i = 0; i < kByteLoops; i++) {
		if ((rd(sTwsi, kTwsiIcr) & kIcrTransferByte) == 0) {
			done = true;
			break;
		}
		spin(10);
	}
	uint32 isr = rd(sTwsi, kTwsiIsr);
	sTwsiIsr = isr;
	wr(sTwsi, kTwsiIsr, isr & kIsrInit);
	if (!done)
		return B_TIMED_OUT;
	if ((isr & kIsrArbitrationLoss) != 0)
		return B_BUSY;
	if (read) {
		data = (uint8)rd(sTwsi, kTwsiIdbr);
		return B_OK;
	}
	// We sent the byte: the slave must have ACKed it.
	if ((isr & (kIsrAckNak | kIsrBusError)) != 0)
		return B_DEV_NOT_READY;
	return B_OK;
}


//! After the STOP: wait for the unit and the bus to be idle.
static status_t
twsi_wait_idle()
{
	for (int i = 0; i < kIdleLoops; i++) {
		if ((rd(sTwsi, kTwsiIsr) & (kIsrUnitBusy | kIsrBusBusy)) == 0
			&& twsi_lines_high())
			return B_OK;
		spin(10);
	}
	return B_BUSY;
}


//! After an error: let the master send a STOP, then free the bus.
static void
twsi_abort()
{
	wr(sTwsi, kTwsiIcr, (rd(sTwsi, kTwsiIcr)
			& ~(kIcrStart | kIcrStop | kIcrAckNak | kIcrTransferByte))
		| kIcrMasterAbort);
	spin(100);
	wr(sTwsi, kTwsiIcr, rd(sTwsi, kTwsiIcr) & ~kIcrMasterAbort);
	twsi_wait_idle();
	twsi_recover("after abort");
}


/*!	One register transfer with the P1: START addr+W, reg, then either
	repeated START addr+R, read with NAK + STOP, or the value with STOP.
*/
static status_t
p1_transfer_once(uint8 reg, uint8& value, bool read)
{
	twsi_recover("bus not idle before transfer");
	twsi_unit_reset();

	uint8 byte = (uint8)(kP1Address << 1);
	status_t status = twsi_xfer_byte("address (write)", kIcrStart, byte,
		false);
	if (status == B_OK) {
		byte = reg;
		status = twsi_xfer_byte("register", 0, byte, false);
	}
	if (status == B_OK && read) {
		byte = (uint8)((kP1Address << 1) | 1);
		status = twsi_xfer_byte("address (read)", kIcrStart, byte, false);
		if (status == B_OK) {
			status = twsi_xfer_byte("data (read)", kIcrStop | kIcrAckNak,
				value, true);
		}
	} else if (status == B_OK) {
		byte = value;
		status = twsi_xfer_byte("data (write)", kIcrStop, byte, false);
	}

	if (status == B_OK) {
		sTwsiStep = "stop";
		if (twsi_wait_idle() != B_OK) {
			// The bytes were ACKed; only the STOP/bus-free is late.
			twsi_log("bus still busy after STOP");
			twsi_recover("after STOP");
		}
		wr(sTwsi, kTwsiIcr, kIcrSclEnable | kIcrGcd);	// unit off
	} else
		twsi_abort();
	return status;
}


static status_t
p1_transfer(uint8 reg, uint8& value, bool read)
{
	status_t status = B_ERROR;
	for (int attempt = 1; attempt <= kAttempts; attempt++) {
		status = p1_transfer_once(reg, value, read);
		if (status == B_OK) {
			if (attempt > 1) {
				K1R_LOG("P1 %s reg %#x OK on try %d\n",
					read ? "read" : "write", reg, attempt);
			}
			return B_OK;
		}
		uint32 ibmr = rd(sTwsi, kTwsiIbmr);
		K1R_LOG("P1 %s reg %#x try %d/%d failed: %s at %s (ISR %#" B_PRIx32
			", now SDA %d SCL %d)\n", read ? "read" : "write", reg, attempt,
			kAttempts, strerror(status), sTwsiStep, sTwsiIsr,
			(int)(ibmr & 1), (int)((ibmr >> 1) & 1));
		spin(1000);
	}
	return status;
}


static status_t
p1_read(uint8 reg, uint8& value)
{
	return p1_transfer(reg, value, true);
}


static status_t
p1_write(uint8 reg, uint8 value)
{
	return p1_transfer(reg, value, false);
}


// #pragma mark - paths


static bool
pmic_path(bool reboot)
{
	twsi_clock_on();
	twsi_log("before P1 path");

	uint8 bit = reboot ? kP1SwReset : kP1SwShutdown;
	uint8 value = 0;
	status_t status = p1_read(kP1PwrCtrl2, value);
	if (status != B_OK) {
		// Both known boards read 0 here; set only our bit (what Linux'
		// regmap_set_bits would write) rather than give up.
		K1R_LOG("P1 PWR_CTRL2 unreadable (%s): writing %#x blind\n",
			strerror(status), bit);
		value = 0;
	}

	if (reboot) {
		uint8 alive;
		status_t aliveStatus = p1_read(kP1Alive, alive);
		if (aliveStatus == B_OK) {
			aliveStatus = p1_write(kP1Alive, alive | kP1AliveRebootFlag);
			K1R_LOG("P1 alive reg %#x = %#x, reboot flag set: %s\n",
				kP1Alive, alive, strerror(aliveStatus));
		} else {
			K1R_LOG("P1 alive reg %#x unreadable (%s), reboot flag not "
				"set\n", kP1Alive, strerror(aliveStatus));
		}
	}

	uint8 newValue = value | bit;
	K1R_LOG("P1 PWR_CTRL2 = %#x, writing %#x (%s)\n", value, newValue,
		reboot ? "SW reset" : "SW shutdown");
	status = p1_write(kP1PwrCtrl2, newValue);
	if (status != B_OK) {
		K1R_LOG("P1 PWR_CTRL2 write failed: %s\n", strerror(status));
		return false;
	}
	K1R_LOG("P1 PWR_CTRL2 write ACKed; waiting for the P1\n");
	return true;
}

static void
watchdog_path()
{
	uint32 pcr = rd(sMpmu, kMpmuWdtpcr);
	wr(sMpmu, kMpmuWdtpcr, (pcr | kWdtpcrClocks) & ~kWdtpcrReset);
	spin(10);
	K1R_LOG("watchdog: WDTPCR %#" B_PRIx32 " -> %#" B_PRIx32 ", WMER %#"
		B_PRIx32 ", APRR %#" B_PRIx32 "\n", pcr, rd(sMpmu, kMpmuWdtpcr),
		rd(sWdt, kWdtWmer), rd(sMpmuAprr, kMpmuAprr));

	static const struct { uint32 reg; uint32 value; } kSteps[] = {
		{ kWdtWsr, 0 },		// clear status
		{ kWdtWmr, 1 },		// match after 1 tick (256 Hz)
		{ kWdtWmer, 3 },	// counter + reset enable
		{ kWdtWcr, 1 },		// restart the counter
	};
	for (size_t i = 0; i < sizeof(kSteps) / sizeof(kSteps[0]); i++) {
		// Every write needs the two-key unlock first.
		wr(sWdt, kWdtWfar, 0xbaba);
		wr(sWdt, kWdtWsar, 0xeb10);
		wr(sWdt, kSteps[i].reg, kSteps[i].value);
	}
	wr(sMpmuAprr, kMpmuAprr, rd(sMpmuAprr, kMpmuAprr) | kAprrWdtr);
}


void
arch_k1_restart_init(kernel_args* args)
{
	if (args->arch_args.socId != kRiscvSocK1)
		return;
	sUsePmic = !get_safemode_boolean_early(args, "beacon_k1_no_pmic", false);
	sUseWdt = !get_safemode_boolean_early(args, "beacon_k1_no_wdt", false);
	// Beacon M9: the P1 sits at TWSI8 0x41 on the boards we know (Orange Pi
	// RV2 and Milk-V Jupiter: mainline k1-orangepi-rv2.dts and
	// k1-milkv-jupiter.dts pmic@41 on i2c8; both vendor U-Boot DTs include
	// the spm8821 dtsi). On any other K1 board do not talk to whatever is at
	// that address: SoC watchdog + SBI SRST only.
	if (sUsePmic && beacon_k1_board() == kBeaconK1BoardUnknown) {
		K1R_LOG("unknown K1 board: P1 PMIC path skipped\n");
		sUsePmic = false;
	}
	sApbc = map_page("k1 restart apbc", kApbcBase);
	volatile uint8* twsiPage = map_page("k1 restart twsi8", kTwsi8Page);
	sMpmu = map_page("k1 restart mpmu", kMpmuBase);
	sMpmuAprr = map_page("k1 restart mpmu aprr", kMpmuAprrPage);
	sWdt = map_page("k1 restart wdt", kWdtBase);
	if (sApbc == NULL || twsiPage == NULL || sMpmu == NULL
		|| sMpmuAprr == NULL || sWdt == NULL) {
		K1R_LOG("could not map the registers; SBI SRST only\n");
		return;
	}
	sTwsi = twsiPage + kTwsi8Offset;
	sIsK1 = true;
	K1R_LOG("%s: P1 PMIC over TWSI8 (0x41, reg 0x7e) %s, SoC watchdog "
		"fallback %s, then SBI SRST\n", beacon_k1_board_name(),
		sUsePmic ? "on" : "OFF",
		sUseWdt ? "on" : "OFF (setting)");
}


/*!	Called right before SBI SRST with interrupts off. Returns only if the
	board is still running; the caller then goes on with SRST.
*/
void
arch_k1_restart_prepare(bool reboot)
{
	if (!sIsK1)
		return;

	K1R_LOG("%s\n", reboot ? "restart" : "power off");
	if (sUsePmic) {
		if (pmic_path(reboot)) {
			// The P1 acts within milliseconds; give it a full second.
			for (int i = 0; i < 1000; i++)
				spin(1000);
			K1R_LOG("P1 did not act within 1 s\n");
		} else
			K1R_LOG("P1 path failed\n");
		twsi_log("after P1 path");
	}

	if (reboot && sUseWdt) {
		// A SoC-only reset leaves every P1 rail up. The SD card's supply
		// (vmmc = P1 DCDC4, the always-on 3.3 V system rail) is not cycled,
		// so a card that U-Boot switched to 1.8 V UHS stays in 1.8 V mode
		// and the SPL (which sets LDO1/vqmmc back to 3.3 V) cannot read it.
		// Fine for SPI NOR firmware (RV2), not for SD boot (Jupiter).
		K1R_LOG("trying the SoC watchdog (SoC-only reset: an SD card left in "
			"1.8 V UHS mode may not boot until the board is power-cycled)\n");
		watchdog_path();
		for (int i = 0; i < 2000; i++)
			spin(1000);
		K1R_LOG("watchdog did not reset the SoC within 2 s\n");
	}

	K1R_LOG("handing over to SBI SRST\n");
}
