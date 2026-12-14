/*
 * SPDX-License-Identifier: ISC AND MIT
 *
 * Copyright (c) 2019 Patrick Wildt <patrick@blueri.se>
 * Copyright (c) 2026 Mark Kettenis <kettenis@openbsd.org>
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
 * Beacon: run the SpacemiT K1 CPU clusters at their rated 1.6 GHz
 * (Milk-V Jupiter, Orange Pi RV2). Same idea as arch_jh7110_cpufreq.cpp:
 * done once in the boot loader, on one hart, while EFI boot services run
 * (the other harts are parked in OpenSBI).
 *
 * Measured on the Jupiter (2026-12-11): 1229 MHz = the board SPL left
 * cluster 0 on pll1_d2 (2457.6 MHz / 2). The vendor SPL's own default for
 * cluster 1 is 614.4 MHz (pll1_d4).
 *
 * What the vendor stack does for 1.6 GHz (sources below):
 *   - OPP table 0 (every K1; table 1/2 only for "M1" parts at 1.8 GHz):
 *     614.4 / 819 / 1000 / 1228.8 MHz at 0.95 V, 1600 MHz at 1.05 V,
 *     both clusters, one supply: P1 (spm8821) BUCK1 = DCDC_REG1. Mainline
 *     k1-opp.dtsi has the same values; mainline k1-milkv-jupiter.dts and
 *     k1-orangepi-rv2.dts cap buck1 at 1.05 V.
 *   - P1 BUCK1: enable reg 0x47 bit 0, VSEL reg 0x48, 500 mV + 5 mV steps
 *     for codes 0..0xaa (1.05 V = 0x6e), ramp 5 mV/us.
 *   - 1.6 GHz = PLL3 (3.2 GHz) / 2 through the cluster "hi" mux:
 *     APMU (0xd4282800) CPU_C0_CLK_CTRL 0x38c / CPU_C1_CLK_CTRL 0x390:
 *     bits 2:0 core mux (0 pll1_d4 614.4, 1 pll1_d3 819.2, 2 pll1_d6,
 *     3 pll1_d5, 4 pll1_d2 1228.8, 5 pll3_d3, 6 pll2_d3, 7 hi), bits 8:6
 *     ACE divider - 1, bits 11:9 TCM divider - 1, bit 12 frequency change
 *     request (hardware clears it when done), bit 13 hi mux (0 pll3_d2,
 *     1 pll3_d1).
 *   - PLL3: APBS (0xd4090000) SWCR1 0x124 (0x0050dd67 for 3.2 GHz),
 *     SWCR2 0x128 (bit n-1 = pll3_dn output gate), SWCR3 0x12c (bit 31
 *     enable, 30:24 int, 23:0 frac; 0x43eaaaab for 3.2 GHz), lock flag
 *     MPMU (0xd4050000) POSR 0x10 bit 29.
 *   - The vendor SPL (raise_cpu_frequency) sets PLL3 enable + the pll3_d2
 *     gate, then per cluster writes mux 7 with bit 13 clear and sets bit 12,
 *     waiting for it to clear. The vendor Linux cpufreq notifier keeps
 *     ACE/TCM at core / 2 (800 MHz at 1.6 GHz) and raises the voltage
 *     (OPP core) before the clock.
 *
 * This file, in that order, and only if every check passes:
 *   1. K1 board we know (Jupiter / RV2, beacon_k1_board_identify) with the
 *      P1 at TWSI8 0x41 in the device tree; clusters on a known mux;
 *      PLL3 already holding the 3.2 GHz setting (the reset value the vendor
 *      SPL relies on; never reprogrammed here).
 *   2. P1 BUCK1 enabled and between 0.80 and 1.10 V. If below 1.05 V:
 *      write 0x6e, wait, read back; any error -> old value written back,
 *      clocks untouched.
 *   3. PLL3 on and locked, pll3_d2 gate on.
 *   4. Per cluster: ACE/TCM to core / 2 if they were / 1, then core mux 7
 *      (hi = pll3_d2) + frequency change request, bounded wait.
 * The voltage is never lowered once a cluster clock was touched. Nothing
 * here ever lowers a clock.
 *
 * Sources (read only, register facts, no code copied except Beacon's own
 * TWSI routines from arch_k1_restart.cpp, which came from OpenBSD smtiic.c
 * under ISC): Milk-V Jupiter vendor Linux 6.1 (GPL-2.0)
 * drivers/cpufreq/spacemit-cpufreq.c, drivers/clk/spacemit/
 * ccu-spacemit-k1x.c, ccu_pll.c, ccu_mix.c, k1-x_opp_table.dtsi
 * (GPL-2.0 OR MIT); vendor U-Boot 2022.10 (GPL-2.0+)
 * board/spacemit/k1-x/spl.c, k1-x_spl.dts, k1-x_spm8821.dtsi; vendor
 * spm8821.h; mainline Linux drivers/clk/spacemit/ccu-k1.c,
 * drivers/regulator/spacemit-p1.c, arch/riscv/boot/dts/spacemit/
 * k1-opp.dtsi, k1-milkv-jupiter.dts, k1-orangepi-rv2.dts.
 *
 * Opt out: boot menu safe mode, "Keep CPU at firmware clock"
 * (beacon_no_cpu_boost, also JH7110), or the K1-only
 * "beacon_k1_no_cpu_boost true" in ~/config/settings/kernel/drivers/kernel.
 */


#include <boot/platform.h>
#include <boot/stage2.h>
#include <boot/stdio.h>
#include <safemode.h>
#include <string.h>

#include <arch/riscv64/beacon_k1_board.h>

extern "C" {
#include <libfdt.h>
}

#include "dtb.h"


#define CF_LOG(x...) dprintf("K1 cpufreq: " x)

static const char* kNoBoostOption = "beacon_no_cpu_boost";
static const char* kK1NoBoostOption = "beacon_k1_no_cpu_boost";


// #pragma mark - registers


static const addr_t kMpmu = 0xd4050000;
static const addr_t kApbc = 0xd4015000;
static const addr_t kApbs = 0xd4090000;
static const addr_t kApmu = 0xd4282800;
static const addr_t kTwsi8 = 0xd401d800;

static const uint32 kMpmuPosr = 0x10;
static const uint32 kPosrPll3Lock = 1u << 29;

static const uint32 kApbcTwsi8 = 0x20;			// write-only
static const uint32 kApbcTwsi8On = 0x3;			// bus + func clock, no reset

static const uint32 kPll3Swcr1 = 0x124;
static const uint32 kPll3Swcr2 = 0x128;
static const uint32 kPll3Swcr3 = 0x12c;
static const uint32 kPll3Swcr1_3200 = 0x0050dd67;
static const uint32 kPll3Swcr3_3200 = 0x43eaaaab;	// without enable bit
static const uint32 kPllEnable = 1u << 31;
static const uint32 kPll3D2Gate = 1u << 1;

static const uint32 kApmuCpuClkCtrl[2] = { 0x38c, 0x390 };
static const uint32 kApmuVpuClk = 0xa4;			// mux bits 12:10
static const uint32 kApmuGpuClk = 0xcc;			// mux bits 14:12
static const uint32 kMuxPll3D6 = 4;				// GPU/VPU mux: pll3_d6

static const uint32 kCpuMuxMask = 0x7;
static const uint32 kCpuMuxHi = 7;
static const uint32 kCpuMuxPll3D3 = 5;
static const uint32 kCpuAceShift = 6;
static const uint32 kCpuTcmShift = 9;
static const uint32 kCpuDivMask = 0x7;
static const uint32 kCpuFc = 1u << 12;
static const uint32 kCpuHiPll3D1 = 1u << 13;

static const uint64 kTargetHz = 1600000000ULL;


static inline volatile uint32*
reg32(addr_t base, uint32 offset)
{
	return (volatile uint32*)(base + offset);
}


// Core clock of a cluster from its control register, 0 if unknown.
static uint64
cluster_hz(uint32 ctrl, bool pll3At3200)
{
	switch (ctrl & kCpuMuxMask) {
		case 0: return 614400000ULL;
		case 1: return 819200000ULL;
		case 2: return 409600000ULL;
		case 3: return 491520000ULL;
		case 4: return 1228800000ULL;
		case 5: return pll3At3200 ? 1066666666ULL : 0;
		case 6: return 0;	// pll2_d3, PLL2 rate not read here
		case 7:
			if (!pll3At3200)
				return 0;
			return (ctrl & kCpuHiPll3D1) != 0 ? 3200000000ULL
				: 1600000000ULL;
	}
	return 0;
}


// #pragma mark - time and cycles


static inline uint64
read_cycle()
{
	uint64 value;
	asm volatile("rdcycle %0" : "=r"(value));
	return value;
}


static inline uint64
read_time()
{
	uint64 value;
	asm volatile("rdtime %0" : "=r"(value));
	return value;
}


static uint64
measure_cpu_hz(uint64 timerFrequency)
{
	if (timerFrequency == 0)
		return 0;
	uint64 ticks = timerFrequency / 50;
	uint64 t0 = read_time();
	uint64 c0 = read_cycle();
	uint64 t1;
	do {
		t1 = read_time();
	} while (t1 - t0 < ticks);
	uint64 c1 = read_cycle();
	return (c1 - c0) * timerFrequency / (t1 - t0);
}


// #pragma mark - polled TWSI8 master (arch_k1_restart.cpp / OpenBSD smtiic.c)


enum {
	kTwsiIcr			= 0x00,
	kTwsiIsr			= 0x04,
	kTwsiIdbr			= 0x0c,

	kIcrGcd				= 1u << 21,
	kIcrUnitEnable		= 1u << 14,
	kIcrSclEnable		= 1u << 13,
	kIcrMasterAbort		= 1u << 12,
	kIcrUnitReset		= 1u << 10,
	kIcrTransferByte	= 1u << 3,
	kIcrAckNak			= 1u << 2,
	kIcrStop			= 1u << 1,
	kIcrStart			= 1u << 0,

	kIsrRxFull			= 1u << 20,
	kIsrTxEmpty			= 1u << 19,
	kIsrBusBusy			= 1u << 16,
	kIsrAckNak			= 1u << 14,
};
static const uint32 kIsrInit = 0xfdfc0000;
static const int kWaitLoops = 1000;		// x 10 us

static const uint8 kP1Address = 0x41;
static const uint8 kP1Buck1Ctrl = 0x47;
static const uint8 kP1Buck1Enable = 1u << 0;
static const uint8 kP1Buck1Vsel = 0x48;


static inline uint32
twsi_rd(uint32 offset)
{
	return *reg32(kTwsi8, offset);
}


static inline void
twsi_wr(uint32 offset, uint32 value)
{
	*reg32(kTwsi8, offset) = value;
}


static void
twsi_init()
{
	*reg32(kApbc, kApbcTwsi8) = kApbcTwsi8On;
	spin(10);
	twsi_wr(kTwsiIcr, kIcrUnitReset);
	spin(5);
	twsi_wr(kTwsiIcr, 0);
	twsi_wr(kTwsiIsr, kIsrInit);
	twsi_wr(kTwsiIcr, kIcrSclEnable | kIcrGcd);
}


static inline void
icr_set(uint32 bits)
{
	twsi_wr(kTwsiIcr, twsi_rd(kTwsiIcr) | bits);
}


static inline void
icr_clear(uint32 bits)
{
	twsi_wr(kTwsiIcr, twsi_rd(kTwsiIcr) & ~bits);
}


static bool
twsi_wait(uint32 mask, uint32 value)
{
	for (int i = 0; i < kWaitLoops; i++) {
		if ((twsi_rd(kTwsiIsr) & mask) == value)
			return true;
		spin(10);
	}
	return false;
}


static bool
twsi_start(uint8 address, bool read)
{
	if (!twsi_wait(kIsrBusBusy, 0))
		return false;
	icr_clear(kIcrStart | kIcrStop | kIcrAckNak);
	twsi_wr(kTwsiIdbr, (uint32)(address << 1) | (read ? 1 : 0));
	icr_set(kIcrStart);
	icr_set(kIcrTransferByte);
	if (!twsi_wait(kIsrTxEmpty, kIsrTxEmpty))
		return false;
	twsi_wr(kTwsiIsr, kIsrTxEmpty);
	return (twsi_rd(kTwsiIsr) & kIsrAckNak) == 0;
}


static bool
twsi_write_byte(uint8 value, bool stop)
{
	icr_clear(kIcrStart | kIcrStop | kIcrAckNak);
	twsi_wr(kTwsiIdbr, value);
	if (stop)
		icr_set(kIcrStop);
	icr_set(kIcrTransferByte);
	if (!twsi_wait(kIsrTxEmpty, kIsrTxEmpty))
		return false;
	twsi_wr(kTwsiIsr, kIsrTxEmpty);
	return (twsi_rd(kTwsiIsr) & kIsrAckNak) == 0;
}


static bool
twsi_read_byte(uint8* _value)
{
	if (!twsi_wait(kIsrBusBusy, 0))
		return false;
	icr_clear(kIcrStart | kIcrStop | kIcrAckNak);
	icr_set(kIcrStop | kIcrAckNak);		// last byte: NAK + STOP
	icr_set(kIcrTransferByte);
	if (!twsi_wait(kIsrRxFull, kIsrRxFull))
		return false;
	*_value = (uint8)twsi_rd(kTwsiIdbr);
	twsi_wr(kTwsiIsr, kIsrRxFull);
	return true;
}


static void
twsi_stop()
{
	icr_clear(kIcrStart | kIcrTransferByte);
	icr_set(kIcrMasterAbort);
	spin(100);
	icr_clear(kIcrMasterAbort | kIcrStop | kIcrAckNak);
	twsi_wr(kTwsiIsr, kIsrInit);
}


static bool
p1_read(uint8 reg, uint8* _value)
{
	icr_set(kIcrUnitEnable);
	spin(10);
	bool ok = twsi_start(kP1Address, false)
		&& twsi_write_byte(reg, false)
		&& twsi_start(kP1Address, true)
		&& twsi_read_byte(_value);
	if (!ok)
		twsi_stop();
	icr_clear(kIcrUnitEnable);
	return ok;
}


static bool
p1_write(uint8 reg, uint8 value)
{
	icr_set(kIcrUnitEnable);
	spin(10);
	bool ok = twsi_start(kP1Address, false)
		&& twsi_write_byte(reg, false)
		&& twsi_write_byte(value, true);
	if (!ok)
		twsi_stop();
	icr_clear(kIcrUnitEnable);
	return ok;
}


static bool
p1_read_retry(uint8 reg, uint8* _value)
{
	for (int attempt = 0; attempt < 3; attempt++) {
		if (p1_read(reg, _value))
			return true;
		twsi_init();
		spin(1000);
	}
	CF_LOG("P1 read of reg %#x failed\n", reg);
	return false;
}


// #pragma mark - BUCK1 (vdd_cpu)


static const uint8 kBuck1Code1050 = 0x6e;	// 500 mV + 110 * 5 mV
static const uint32 kBuck1Uv1050 = 1050000;


static uint32
buck_code_to_uv(uint8 code)
{
	if (code <= 0xaa)
		return 500000 + code * 5000;
	return 1375000 + (code - 0xab) * 25000;
}


// #pragma mark - Wi-Fi rails (diagnostic, read-only)


/*!	Beacon (2026-12-11, SDIO Wi-Fi bring-up on the Jupiter RTL8852BS and the
	Orange Pi RV2 AP6256): log every P1 (spm8821) rail as the firmware left
	it, read-only, before the kernel starts. Beacon has no PMIC regulator
	driver, so these are the rails the OS runs with. Of interest: BUCK3 =
	DCDC3 (Wi-Fi IO / vqmmc, 1.8 V on both boards), BUCK4 (3.3 V), and
	SWITCH1, which Orange Pi's U-Boot marks boot-on (x1_spm8821.dtsi) and
	spacemit's U-Boot does not (k1-x_spm8821.dtsi). Registers and the
	code-to-voltage mapping are from the vendor spm8821.h: BUCKn ctrl
	0x47 + 3(n-1), vsel + 1; LDO1-4 = ALDO1-4 ctrl 0x5b + 3(n-1), LDO5-11 =
	DLDO1-7 ctrl 0x67 + 3(n-5), volt reg = ctrl + 1 (7 bits, 0.5 V +
	25 mV per step from code 0x0b); SWITCH1 enable = 0x59 bit 0. Enable is
	bit 0 of every ctrl register. Nothing is written.
*/
static const uint8 kP1Switch1Ctrl = 0x59;

static uint32
ldo_code_to_mv(uint8 code)
{
	code &= 0x7f;
	return code < 0x0b ? 0 : 500 + (code - 0x0b) * 25;
}

static void
log_wifi_rails()
{
	char line[256];
	int length;
	uint8 ctrl, vsel;

	twsi_init();

	length = snprintf(line, sizeof(line), "P1 bucks:");
	for (int n = 1; n <= 6 && length < (int)sizeof(line); n++) {
		uint8 reg = 0x47 + 3 * (n - 1);
		if (!p1_read_retry(reg, &ctrl) || !p1_read_retry(reg + 1, &vsel)) {
			length += snprintf(line + length, sizeof(line) - length,
				" %d ?", n);
			continue;
		}
		length += snprintf(line + length, sizeof(line) - length,
			" %d %s %umV", n, (ctrl & 1) != 0 ? "on" : "OFF",
			(unsigned)(buck_code_to_uv(vsel) / 1000));
	}
	CF_LOG("%s (BUCK3 = DCDC3, Wi-Fi IO)\n", line);

	length = snprintf(line, sizeof(line), "P1 LDOs:");
	for (int n = 1; n <= 11 && length < (int)sizeof(line); n++) {
		uint8 reg = n <= 4 ? 0x5b + 3 * (n - 1) : 0x67 + 3 * (n - 5);
		if (!p1_read_retry(reg, &ctrl) || !p1_read_retry(reg + 1, &vsel)) {
			length += snprintf(line + length, sizeof(line) - length,
				" %d ?", n);
			continue;
		}
		length += snprintf(line + length, sizeof(line) - length,
			" %d %s %umV", n, (ctrl & 1) != 0 ? "on" : "OFF",
			(unsigned)ldo_code_to_mv(vsel));
	}
	CF_LOG("%s\n", line);

	if (p1_read_retry(kP1Switch1Ctrl, &ctrl)) {
		CF_LOG("P1 SWITCH1: %s (reg 0x59 = %#x; Orange Pi U-Boot turns it "
			"on, spacemit U-Boot does not)\n",
			(ctrl & 1) != 0 ? "on" : "OFF", ctrl);
	} else
		CF_LOG("P1 SWITCH1: not readable\n");

	// Read-only (12-11): the other SWITCH_REG2-8 registers Orange Pi's
	// U-Boot lists as "enabling" (pwrkey event/int, RTC tick ctrl/event/irq,
	// PWR_CTRL2, alive flag; spm8821 regulator table), to compare the two
	// U-Boots. RTC_CTRL 0x1d also holds the RTC enable (bit 2).
	static const uint8 kOther[] = { 0x97, 0x9e, 0x1d, 0x92, 0x99, 0x7e, 0xab };
	length = snprintf(line, sizeof(line), "P1 other:");
	for (size_t i = 0; i < sizeof(kOther) && length < (int)sizeof(line); i++) {
		if (p1_read_retry(kOther[i], &ctrl)) {
			length += snprintf(line + length, sizeof(line) - length,
				" %#x=%#x", kOther[i], ctrl);
		} else {
			length += snprintf(line + length, sizeof(line) - length,
				" %#x=?", kOther[i]);
		}
	}
	CF_LOG("%s\n", line);
}


/*!	Beacon (2026-12-11, PROPOSED): Orange Pi RV2 only. Its own U-Boot turns
	P1 SWITCH1 on (boot-on in x1_spm8821.dtsi), and Linux keeps it on
	(always-on in x1_orangepi-rv2.dts); spacemit's U-Boot (k1-x_deb1 DT on
	the RV2) leaves it as it was. Under that U-Boot the AP6256 stopped
	answering CMD5. Do what Orange Pi's U-Boot does: set bit 0 of 0x59 if it
	is clear, read back, log. Nothing else is touched.
*/
static void
rv2_switch1_on(uint32 board)
{
	uint8 ctrl, check;
	if (board != kBeaconK1BoardOrangePiRv2)
		return;
	twsi_init();
	if (!p1_read_retry(kP1Switch1Ctrl, &ctrl)) {
		CF_LOG("RV2: P1 SWITCH1 not readable, left alone\n");
		return;
	}
	if ((ctrl & 1) != 0)
		return;
	if (!p1_write(kP1Switch1Ctrl, ctrl | 1)
		|| !p1_read_retry(kP1Switch1Ctrl, &check) || (check & 1) == 0) {
		CF_LOG("RV2: could not turn P1 SWITCH1 on (%#x)\n", ctrl);
		return;
	}
	CF_LOG("RV2: P1 SWITCH1 was off, now on (%#x -> %#x), as Orange Pi's "
		"U-Boot does\n", ctrl, check);
}


// #pragma mark - device tree


static bool
fdt_has_p1_on_twsi8(const void* fdt)
{
	static const char* kCompatibles[] = {
		"spacemit,p1",			// mainline
		"spacemit,spm8821",		// Milk-V / SpacemiT vendor DTs
		"ky,spm8821",			// Orange Pi RV2 vendor DTs
	};
	for (const char* compatible : kCompatibles) {
		int node = fdt_node_offset_by_compatible(fdt, -1, compatible);
		for (; node >= 0;
				node = fdt_node_offset_by_compatible(fdt, node, compatible)) {
			int parent = fdt_parent_offset(fdt, node);
			addr_range bus;
			if (parent < 0 || !dtb_get_reg(fdt, parent, 0, bus)
				|| bus.start != kTwsi8)
				continue;
			int len;
			const uint32* reg = (const uint32*)fdt_getprop(fdt, node, "reg",
				&len);
			if (reg == NULL || len < 4 || fdt32_to_cpu(reg[0]) != kP1Address)
				continue;
			CF_LOG("P1 PMIC \"%s\" at TWSI8 %#x\n", compatible, kP1Address);
			return true;
		}
	}
	return false;
}


static uint32
fdt_root_board(const void* fdt)
{
	int compatibleLength = 0;
	int modelLength = 0;
	const char* compatible = (const char*)fdt_getprop(fdt, 0, "compatible",
		&compatibleLength);
	const char* model = (const char*)fdt_getprop(fdt, 0, "model",
		&modelLength);
	if (compatible == NULL)
		compatibleLength = 0;
	if (model == NULL)
		modelLength = 0;
	return beacon_k1_board_identify(compatible, compatibleLength, model,
		modelLength);
}


// #pragma mark - clusters


static bool
cluster_switch_to_hi(int cluster)
{
	volatile uint32* ctrl = reg32(kApmu, kApmuCpuClkCtrl[cluster]);
	uint32 value = *ctrl;

	// ACE / TCM at most core / 2 before the core clock goes up (vendor
	// Linux PRECHANGE halves them; they end at 800 MHz for 1.6 GHz).
	uint32 newValue = value;
	if (((value >> kCpuAceShift) & kCpuDivMask) == 0)
		newValue |= 1u << kCpuAceShift;
	if (((value >> kCpuTcmShift) & kCpuDivMask) == 0)
		newValue |= 1u << kCpuTcmShift;
	newValue &= ~kCpuFc;
	if (newValue != value) {
		*ctrl = newValue;
		__sync_synchronize();
		CF_LOG("cluster %d: ACE/TCM dividers %#x -> %#x\n", cluster,
			(unsigned)value, (unsigned)*ctrl);
	}

	// Core mux 7 (hi), hi mux = pll3_d2, then the change request
	// (vendor SPL adjust_cpu_freq order).
	value = *ctrl;
	value &= ~(kCpuMuxMask | kCpuHiPll3D1 | kCpuFc);
	value |= kCpuMuxHi;
	*ctrl = value;
	__sync_synchronize();
	*ctrl = value | kCpuFc;
	__sync_synchronize();
	for (int i = 0; i < 10000; i++) {	// up to ~100 ms
		if ((*ctrl & kCpuFc) == 0)
			return true;
		spin(10);
	}
	CF_LOG("cluster %d: frequency change request still pending after "
		"100 ms (ctrl %#x)\n", cluster, (unsigned)*ctrl);
	return false;
}


// #pragma mark - main


extern "C" uint64
beacon_k1_cpu_boost(const void* fdt, uint32 bootHart, uint64 timerFrequency)
{
	int bootCluster = bootHart >= 4 ? 1 : 0;
	uint32 swcr1 = *reg32(kApbs, kPll3Swcr1);
	uint32 swcr2 = *reg32(kApbs, kPll3Swcr2);
	uint32 swcr3 = *reg32(kApbs, kPll3Swcr3);
	uint32 posr = *reg32(kMpmu, kMpmuPosr);
	bool pll3At3200 = swcr1 == kPll3Swcr1_3200
		&& (swcr3 & ~kPllEnable) == kPll3Swcr3_3200;
	bool pll3On = (swcr3 & kPllEnable) != 0;
	uint32 ctrl[2];
	uint64 hz[2];
	for (int c = 0; c < 2; c++) {
		ctrl[c] = *reg32(kApmu, kApmuCpuClkCtrl[c]);
		hz[c] = cluster_hz(ctrl[c], pll3At3200 && pll3On);
	}
	uint64 startHz = measure_cpu_hz(timerFrequency);
	uint64 nominal = hz[bootCluster] != 0 ? hz[bootCluster] : startHz;

	CF_LOG("before: cluster0 ctrl %#x (%u Hz), cluster1 ctrl %#x (%u Hz), "
		"boot hart %u measured %u Hz\n", (unsigned)ctrl[0], (unsigned)hz[0],
		(unsigned)ctrl[1], (unsigned)hz[1], (unsigned)bootHart,
		(unsigned)startHz);
	CF_LOG("PLL3 swcr1 %#x swcr2 %#x swcr3 %#x (%s, %s, %s)\n",
		(unsigned)swcr1, (unsigned)swcr2, (unsigned)swcr3,
		pll3At3200 ? "3.2 GHz setting" : "other setting",
		pll3On ? "on" : "off",
		(posr & kPosrPll3Lock) != 0 ? "locked" : "not locked");

	if (get_safemode_boolean(B_SAFEMODE_SAFE_MODE, false)
		|| get_safemode_boolean(kNoBoostOption, false)
		|| get_safemode_boolean(kK1NoBoostOption, false)) {
		CF_LOG("disabled (safe mode / %s / %s), firmware clocks kept\n",
			kNoBoostOption, kK1NoBoostOption);
		return nominal;
	}

	uint32 board = fdt != NULL ? fdt_root_board(fdt)
		: (uint32)kBeaconK1BoardUnknown;
	if (board == kBeaconK1BoardUnknown) {
		CF_LOG("unknown K1 board: firmware clocks kept\n");
		return nominal;
	}
	if (!fdt_has_p1_on_twsi8(fdt)) {
		CF_LOG("no P1 PMIC at TWSI8 0x41 in the device tree: firmware "
			"clocks kept\n");
		return nominal;
	}
	log_wifi_rails();
	rv2_switch1_on(board);

	if (hz[0] == kTargetHz && hz[1] == kTargetHz) {
		CF_LOG("both clusters already at 1.6 GHz: nothing to do\n");
		return kTargetHz;
	}
	for (int c = 0; c < 2; c++) {
		uint32 mux = ctrl[c] & kCpuMuxMask;
		if ((ctrl[c] & kCpuFc) != 0 || mux > 4) {
			CF_LOG("cluster %d not in an expected state (ctrl %#x): "
				"firmware clocks kept\n", c, (unsigned)ctrl[c]);
			return nominal;
		}
	}
	if (!pll3At3200) {
		CF_LOG("PLL3 not at the 3.2 GHz setting: firmware clocks kept\n");
		return nominal;
	}
	if (!pll3On) {
		// PLL3 is off: make sure nothing else runs from it (it is off, so
		// nothing can, but a GPU/VPU mux pointing at it would start
		// ticking at pll3_d6 = 533 MHz once it is on).
		uint32 gpuMux = (*reg32(kApmu, kApmuGpuClk) >> 12) & 0x7;
		uint32 vpuMux = (*reg32(kApmu, kApmuVpuClk) >> 10) & 0x7;
		if (gpuMux == kMuxPll3D6 || vpuMux == kMuxPll3D6) {
			CF_LOG("GPU/VPU mux on pll3_d6 while PLL3 is off (gpu %u vpu "
				"%u): firmware clocks kept\n", (unsigned)gpuMux,
				(unsigned)vpuMux);
			return nominal;
		}
	}

	// Voltage first
	twsi_init();
	uint8 enable, oldCode;
	if (!p1_read_retry(kP1Buck1Ctrl, &enable)
		|| !p1_read_retry(kP1Buck1Vsel, &oldCode)) {
		CF_LOG("P1 not readable: firmware clocks kept\n");
		return nominal;
	}
	uint32 oldUv = buck_code_to_uv(oldCode);
	CF_LOG("P1 BUCK1 ctrl %#x vsel %#x (%u uV)\n", enable, oldCode,
		(unsigned)oldUv);
	if ((enable & kP1Buck1Enable) == 0 || oldUv < 800000 || oldUv > 1100000) {
		CF_LOG("BUCK1 off or outside 0.80-1.10 V: firmware clocks kept\n");
		return nominal;
	}
	uint8 newCode = oldCode;
	if (oldCode < kBuck1Code1050) {
		if (!p1_write(kP1Buck1Vsel, kBuck1Code1050)) {
			CF_LOG("BUCK1 write failed: firmware clocks kept\n");
			twsi_init();
			p1_write(kP1Buck1Vsel, oldCode);
			return nominal;
		}
		spin(2000);		// 5 mV/us ramp: 100 mV in 20 us; settle
		uint8 check = 0;
		if (!p1_read_retry(kP1Buck1Vsel, &check) || check != kBuck1Code1050) {
			CF_LOG("BUCK1 read back %#x, wanted %#x: restoring %#x, "
				"firmware clocks kept\n", check, kBuck1Code1050, oldCode);
			twsi_init();
			p1_write(kP1Buck1Vsel, oldCode);
			return nominal;
		}
		newCode = kBuck1Code1050;
	}
	CF_LOG("vdd_cpu (P1 BUCK1) %u uV -> %u uV\n", (unsigned)oldUv,
		(unsigned)buck_code_to_uv(newCode));

	// PLL3 on (it already holds the 3.2 GHz setting), pll3_d2 gate on
	if (!pll3On) {
		*reg32(kApbs, kPll3Swcr3) = swcr3 | kPllEnable;
		__sync_synchronize();
		spin(50);
		bool locked = false;
		for (int i = 0; i < 600; i++) {		// vendor waits up to ~3 ms
			if ((*reg32(kMpmu, kMpmuPosr) & kPosrPll3Lock) != 0) {
				locked = true;
				break;
			}
			spin(5);
		}
		if (!locked) {
			CF_LOG("PLL3 did not lock: switched off again, restoring "
				"BUCK1 %#x, firmware clocks kept\n", oldCode);
			*reg32(kApbs, kPll3Swcr3) = swcr3;
			if (newCode != oldCode) {
				twsi_init();
				p1_write(kP1Buck1Vsel, oldCode);
			}
			return nominal;
		}
		CF_LOG("PLL3 switched on and locked\n");
	}
	if ((*reg32(kApbs, kPll3Swcr2) & kPll3D2Gate) == 0) {
		*reg32(kApbs, kPll3Swcr2) = *reg32(kApbs, kPll3Swcr2) | kPll3D2Gate;
		__sync_synchronize();
		spin(10);
	}

	// Clusters: the other cluster first, the one running this code last.
	bool switched[2] = { false, false };
	for (int i = 0; i < 2; i++) {
		int c = i == 0 ? 1 - bootCluster : bootCluster;
		switched[c] = cluster_switch_to_hi(c);
		if (!switched[c]) {
			CF_LOG("stopping here; vdd_cpu stays at %u uV\n",
				(unsigned)buck_code_to_uv(newCode));
			break;
		}
	}

	uint64 endHz = measure_cpu_hz(timerFrequency);
	for (int c = 0; c < 2; c++) {
		ctrl[c] = *reg32(kApmu, kApmuCpuClkCtrl[c]);
		hz[c] = cluster_hz(ctrl[c], true);
	}
	CF_LOG("after: cluster0 ctrl %#x (%u Hz), cluster1 ctrl %#x (%u Hz), "
		"boot hart measured %u Hz, vdd_cpu %u uV\n", (unsigned)ctrl[0],
		(unsigned)hz[0], (unsigned)ctrl[1], (unsigned)hz[1],
		(unsigned)endHz, (unsigned)buck_code_to_uv(newCode));
	return switched[bootCluster] ? kTargetHz : nominal;
}
