/*
 * Copyright 2026, Beacon contributors.
 * Distributed under the terms of the MIT License.
 *
 * Beacon (own code, MIT): run the StarFive JH7110 CPU at its rated clock.
 *
 * The board firmware (StarFive / Orange Pi U-Boot 2021.10) leaves PLL0 at
 * its 1.0 GHz reset value and the U74 cores at PLL0 / 1, and Beacon never
 * changed it, so the cores ran at 1.0 GHz. Linux reaches 1.5 GHz: mainline
 * jh7110-common.dtsi asks for PLL0 = 1.5 GHz at boot (assigned-clock-rates),
 * and cpufreq-dt then picks the 1.5 GHz OPP after raising vdd_cpu (AXP15060
 * DCDC2) to the OPP voltage.
 *
 * This file does the same once, in the boot loader, while EFI boot services
 * still run on one hart (the others are parked in OpenSBI):
 *
 *   1. recognise the chip (DT "starfive,jh7110" / "starfive,jh7110s"), the
 *      AXP15060 on I2C5 and PLL0 at the expected 1.0 GHz integer setting;
 *   2. pick the target: JH7110 1.5 GHz, JH7110S (VisionFive 2 Lite) or a
 *      chip binned at 1.00 V 1.25 GHz; voltage from the chip's OTP binning
 *      word (vendor U-Boot cpu_vol_set), never below the DT OPP voltage;
 *   3. raise DCDC2 first and let it settle, read it back;
 *   4. scale up the dividers of other PLL0 children so their rate does not
 *      rise (Ethernet GTX, USB 125M, VPU VCE, QSPI, ...);
 *   5. move cpu_root to the 24 MHz oscillator, reprogram PLL0, wait for it
 *      to lock, move cpu_root back.
 *
 * Any error before step 5 leaves the clocks untouched (1.0 GHz). The result
 * goes to the loader log (copied into the syslog) and, as the CPU frequency,
 * to the kernel (kernel_args arch_args.cpuFrequency).
 *
 * Register facts used (no code copied) come from: Linux
 * drivers/clk/starfive/clk-starfive-jh7110-{pll,sys}.c,
 * include/dt-bindings/clock/starfive,jh7110-crg.h,
 * arch/riscv/boot/dts/starfive/jh7110.dtsi (OPP table) and
 * jh7110-starfive-visionfive-2-lite.dtsi (JH7110S OPPs), Linux
 * include/linux/mfd/axp20x.h + drivers/regulator/axp20x-regulator.c
 * (AXP15060 DCDC2), StarFive U-Boot board/starfive/visionfive2 (OTP binning
 * word at 0x7fc) and drivers/misc/starfive-otp.c (OTP read protocol), and
 * the Synopsys DesignWare I2C register map.
 *
 * Opt out: boot menu safe mode, or the boot option "beacon_no_cpu_boost"
 * (safe mode menu, or "beacon_no_cpu_boost true" in
 * ~/config/settings/kernel/drivers/kernel).
 *
 * Opt in (JH7110S / VisionFive 2 Lite, and JH7110 chips binned as 1.25 GHz
 * parts, OTP word 0x8f0): "beacon_jh7110s_allow_1500" (boot menu safe mode
 * options, or "beacon_jh7110s_allow_1500 true" in the same settings file)
 * runs them at the JH7110's 1.5 GHz at the JH7110 1.5 GHz voltage (1.04 V,
 * or the chip's own binned 1.02 / 1.06 V). Above the chip's rating: at the
 * user's own risk, it may be unstable and runs warmer. Off by default.
 */


#include <boot/platform.h>
#include <boot/stage2.h>
#include <boot/stdio.h>
#include <safemode.h>
#include <string.h>

extern "C" {
#include <libfdt.h>
}

#include "dtb.h"
#include "efi_platform.h"


#define CF_LOG(x...) dprintf("JH7110 cpufreq: " x)

static const char* kNoBoostOption = "beacon_no_cpu_boost";
static const char* kAllow1500Option = "beacon_jh7110s_allow_1500";


// #pragma mark - registers


static const addr_t kSysCrg = 0x13020000;
static const addr_t kSysSyscon = 0x13030000;
static const addr_t kAonCrg = 0x17000000;
static const addr_t kOtp = 0x17050000;
static const addr_t kI2c5 = 0x12050000;

// SYSCRG clock registers (index * 4): bit 31 gate, bits 24.. mux, 23:0 div
static const uint32 kClkGate = 1u << 31;
static const uint32 kClkMuxShift = 24;
static const uint32 kClkMuxMask = 0x3fu << kClkMuxShift;
static const uint32 kClkDivMask = 0xffffff;

enum {
	kSysClkCpuRoot		= 0,
	kSysClkCpuCore		= 1,
	kSysClkCpuBus		= 2,
	kSysClkPerhRoot		= 4,
	kSysClkPll0Div2		= 13,
	kSysClkGclk0		= 22,
	kSysClkWave511Vce	= 72,
	kSysClkQspiRefSrc	= 89,
	kSysClkUsb125m		= 95,
	kSysClkGmacSrc		= 99,
	kSysClkGmac1Gtx		= 100,
	kSysClkGmac0Gtx		= 108,
	kSysClkI2c5Apb		= 143,
};

// SYSCRG resets: assert 0x2f8 + 4 * (id / 32), status 0x308 + ... (1 = out)
static const uint32 kSysRstAssert = 0x2f8;
static const uint32 kSysRstStatus = 0x308;
static const uint32 kSysRstI2c5Apb = 81;

static const uint32 kAonClkOtpcApb = 9;

// SYS syscon PLL0 fields
static const uint32 kPll0Reg18 = 0x18;	// dacpd bit 24, dsmpd bit 25
static const uint32 kPll0Reg1c = 0x1c;	// fbdiv 11:0
static const uint32 kPll0Reg20 = 0x20;	// frac 23:0, pd bit 27, postdiv1 29:28
static const uint32 kPll0Reg24 = 0x24;	// prediv 5:0
static const uint32 kPllDacpd = 1u << 24;
static const uint32 kPllDsmpd = 1u << 25;
static const uint32 kPllPd = 1u << 27;
static const uint32 kPllPostdiv1Mask = 3u << 28;


static inline volatile uint32*
reg32(addr_t base, uint32 offset)
{
	return (volatile uint32*)(base + offset);
}


static inline volatile uint32*
sys_clk(uint32 index)
{
	return reg32(kSysCrg, index * 4);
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


// CPU clock measured with the cycle counter against the 4 MHz (DT
// timebase) timer, over about 20 ms.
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


// #pragma mark - PLL0


struct pll0_preset {
	uint64	hz;
	uint32	fbdiv;
	uint32	prediv;
};

// 24 MHz * fbdiv / prediv, integer mode, postdiv1 = 1 (Linux / U-Boot
// preset tables)
static const pll0_preset kPll0_1000 = {1000000000ULL, 125, 3};
static const pll0_preset kPll0_1250 = {1250000000ULL, 625, 12};
static const pll0_preset kPll0_1500 = {1500000000ULL, 125, 2};


static uint64
pll0_rate(bool* _integerMode)
{
	uint32 r18 = *reg32(kSysSyscon, kPll0Reg18);
	uint32 fbdiv = *reg32(kSysSyscon, kPll0Reg1c) & 0xfff;
	uint32 r20 = *reg32(kSysSyscon, kPll0Reg20);
	uint32 prediv = *reg32(kSysSyscon, kPll0Reg24) & 0x3f;
	uint32 postdiv1 = (r20 & kPllPostdiv1Mask) >> 28;
	bool integer = (r18 & kPllDacpd) != 0 && (r18 & kPllDsmpd) != 0;
	if (_integerMode != NULL)
		*_integerMode = integer;
	if (prediv == 0 || (r20 & kPllPd) != 0)
		return 0;
	uint64 hz = 24000000ULL * fbdiv;
	if (!integer)
		hz += (24000000ULL * (r20 & 0xffffff)) >> 24;
	return (hz / prediv) >> postdiv1;
}


static void
pll0_program(const pll0_preset& preset)
{
	volatile uint32* r18 = reg32(kSysSyscon, kPll0Reg18);
	volatile uint32* r1c = reg32(kSysSyscon, kPll0Reg1c);
	volatile uint32* r20 = reg32(kSysSyscon, kPll0Reg20);
	volatile uint32* r24 = reg32(kSysSyscon, kPll0Reg24);

	// Power down, set integer mode and dividers, power up (vendor U-Boot
	// arch/riscv/cpu/jh7110/pll.c order).
	*r20 = *r20 | kPllPd;
	*r18 = *r18 | kPllDacpd | kPllDsmpd;
	*r24 = (*r24 & ~0x3fu) | preset.prediv;
	*r1c = (*r1c & ~0xfffu) | preset.fbdiv;
	*r20 = *r20 & ~kPllPostdiv1Mask;
	*r20 = *r20 & ~kPllPd;
	__sync_synchronize();
}


// #pragma mark - DesignWare I2C (polled, I2C5)


enum {
	kIcCon			= 0x00,
	kIcTar			= 0x04,
	kIcDataCmd		= 0x10,
	kIcSsHcnt		= 0x14,
	kIcSsLcnt		= 0x18,
	kIcIntrMask		= 0x30,
	kIcRawIntrStat	= 0x34,
	kIcClrIntr		= 0x40,
	kIcClrTxAbrt	= 0x54,
	kIcClrStopDet	= 0x60,
	kIcEnable		= 0x6c,
	kIcStatus		= 0x70,
	kIcRxflr		= 0x78,
	kIcTxAbrtSource	= 0x80,
	kIcEnableStatus	= 0x9c,
};

static const uint32 kIcConMaster = 1u << 0;
static const uint32 kIcConSpeedStd = 1u << 1;
static const uint32 kIcConRestartEn = 1u << 5;
static const uint32 kIcConSlaveDisable = 1u << 6;
static const uint32 kIcStatusActivity = 1u << 0;
static const uint32 kIcStatusTfe = 1u << 2;
static const uint32 kIcStatusMstActivity = 1u << 5;
static const uint32 kIcCmdRead = 1u << 8;
// The JH7110 I2C5 block is built with IC_EMPTYFIFO_HOLD_MASTER_EN: when the
// TX FIFO runs empty the master holds the bus (IC_STATUS bit 7,
// MST_HOLD_TX_FIFO_EMPTY) until a command with STOP (bit 9) ends the
// transfer. Without it the first test image saw the byte arrive, then
// "read timed out (status 0xa7)". U-Boot's designware_i2c.c sets IC_STOP on
// the last command for the same reason.
static const uint32 kIcCmdStop = 1u << 9;
static const uint32 kIcIntrTxAbrt = 1u << 6;
static const uint32 kIcIntrStopDet = 1u << 9;
static const uint32 kIcEnableAbort = 1u << 1;


static bool
i2c_abort(const char* what)
{
	if ((*reg32(kI2c5, kIcRawIntrStat) & kIcIntrTxAbrt) == 0)
		return false;
	uint32 source = *reg32(kI2c5, kIcTxAbrtSource);
	(void)*reg32(kI2c5, kIcClrTxAbrt);
	CF_LOG("I2C5 %s aborted (source %#x)\n", what, (unsigned)source);
	return true;
}


static bool
i2c_wait_idle(const char* what)
{
	for (int i = 0; i < 2000; i++) {
		if (i2c_abort(what))
			return false;
		uint32 status = *reg32(kI2c5, kIcStatus);
		if ((status & kIcStatusTfe) != 0
			&& (status & kIcStatusMstActivity) == 0) {
			if ((*reg32(kI2c5, kIcRawIntrStat) & kIcIntrStopDet) != 0)
				(void)*reg32(kI2c5, kIcClrStopDet);
			return true;
		}
		spin(10);
	}
	CF_LOG("I2C5 %s timed out (status %#x)\n", what,
		(unsigned)*reg32(kI2c5, kIcStatus));
	return false;
}


// Beacon: OpenSBI's JH7110 reset driver ("pm-reset") restarts and powers
// off the board through the AXP15060 on I2C5. U-Boot gates the I2C5 clock
// after its own use ("clk u5_dw_i2c_clk_* already disabled"), and with the
// clock off OpenSBI prints "pmic_ops: cannot read pmic power register" and
// the board hangs instead of restarting (FINDINGS, "Restart hangs"). So turn
// the clock on and release the reset on every JH7110 boot, also when the CPU
// boost is switched off or gives up early. The controller itself stays
// disabled; OpenSBI programs it.
// NOTE (2026-12-04, restart test): this alone does not decide anything.
// U-Boot's ExitBootServices removes its I2C5 device and ASSERTS the I2C5
// reset (SYSCRG 0x300 bit 17, serial log "syscrg +0x300: 0xffe7efcc ->
// 0xffe5efcc"); the loader's display replay then releases it again, so the
// kernel always starts with a freshly reset I2C5 whatever happened here.
// The restart fix lives in the kernel: arch/riscv64/arch_jh7110_restart.cpp.
static void
i2c5_keep_usable_for_firmware()
{
	volatile uint32* gate = sys_clk(kSysClkI2c5Apb);
	*gate = *gate | kClkGate;
	volatile uint32* assert = reg32(kSysCrg,
		kSysRstAssert + 4 * (kSysRstI2c5Apb / 32));
	volatile uint32* status = reg32(kSysCrg,
		kSysRstStatus + 4 * (kSysRstI2c5Apb / 32));
	uint32 bit = 1u << (kSysRstI2c5Apb % 32);
	if ((*assert & bit) != 0) {
		*assert = *assert & ~bit;
		for (int i = 0; i < 1000 && (*status & bit) == 0; i++)
			spin(1);
	}
}


static bool
i2c_init(uint32 address)
{
	// clock gate on, reset released (U-Boot gates I2C5 after its own use)
	volatile uint32* gate = sys_clk(kSysClkI2c5Apb);
	*gate = *gate | kClkGate;
	volatile uint32* assert = reg32(kSysCrg,
		kSysRstAssert + 4 * (kSysRstI2c5Apb / 32));
	volatile uint32* status = reg32(kSysCrg,
		kSysRstStatus + 4 * (kSysRstI2c5Apb / 32));
	uint32 bit = 1u << (kSysRstI2c5Apb % 32);
	if ((*assert & bit) != 0) {
		*assert = *assert & ~bit;
		for (int i = 0; i < 1000 && (*status & bit) == 0; i++)
			spin(1);
		CF_LOG("I2C5 taken out of reset (status %s)\n",
			(*status & bit) != 0 ? "ok" : "still in reset");
	}
	spin(10);

	*reg32(kI2c5, kIcEnable) = 0;
	for (int i = 0; i < 1000; i++) {
		if ((*reg32(kI2c5, kIcEnableStatus) & 1) == 0)
			break;
		spin(10);
	}
	if ((*reg32(kI2c5, kIcEnableStatus) & 1) != 0) {
		CF_LOG("I2C5 does not disable\n");
		return false;
	}

	*reg32(kI2c5, kIcCon) = kIcConMaster | kIcConSpeedStd | kIcConRestartEn
		| kIcConSlaveDisable;
	*reg32(kI2c5, kIcTar) = address & 0x7f;
	// Standard mode. Keep firmware / reset timing when it looks sane; else
	// 0x200 + 0x200 APB cycles (about 50-100 kHz for the 50-100 MHz APB).
	uint32 hcnt = *reg32(kI2c5, kIcSsHcnt) & 0xffff;
	uint32 lcnt = *reg32(kI2c5, kIcSsLcnt) & 0xffff;
	if (hcnt < 0x40 || lcnt < 0x40) {
		*reg32(kI2c5, kIcSsHcnt) = 0x200;
		*reg32(kI2c5, kIcSsLcnt) = 0x200;
	}
	*reg32(kI2c5, kIcIntrMask) = 0;
	(void)*reg32(kI2c5, kIcClrIntr);
	*reg32(kI2c5, kIcEnable) = 1;
	spin(10);
	return true;
}


static bool
i2c_read_reg(uint8 reg, uint8* _value)
{
	*reg32(kI2c5, kIcDataCmd) = reg;
	*reg32(kI2c5, kIcDataCmd) = kIcCmdRead | kIcCmdStop;
	for (int i = 0; i < 2000; i++) {
		if (i2c_abort("read"))
			return false;
		if ((*reg32(kI2c5, kIcRxflr) & 0xff) != 0) {
			*_value = *reg32(kI2c5, kIcDataCmd) & 0xff;
			return i2c_wait_idle("read");
		}
		spin(10);
	}
	CF_LOG("I2C5 read of %#x timed out\n", reg);
	return false;
}


static bool
i2c_write_reg(uint8 reg, uint8 value)
{
	*reg32(kI2c5, kIcDataCmd) = reg;
	*reg32(kI2c5, kIcDataCmd) = value | kIcCmdStop;
	return i2c_wait_idle("write");
}


// After an error: abort any transfer still holding the bus and switch the
// controller off, so SCL/SDA are released for the firmware and OpenSBI.
static void
i2c_release()
{
	*reg32(kI2c5, kIcEnable) = *reg32(kI2c5, kIcEnable) | kIcEnableAbort;
	for (int i = 0; i < 100
			&& (*reg32(kI2c5, kIcEnable) & kIcEnableAbort) != 0; i++)
		spin(10);
	*reg32(kI2c5, kIcEnable) = 0;
	(void)*reg32(kI2c5, kIcClrIntr);
	CF_LOG("I2C5 released (status %#x)\n",
		(unsigned)*reg32(kI2c5, kIcStatus));
}


// #pragma mark - AXP15060 DCDC2 (vdd_cpu)


static const uint8 kAxpPwrOutCtrl1 = 0x10;
static const uint8 kAxpDcdc2Enable = 1u << 1;
static const uint8 kAxpDcdc2VCtrl = 0x14;
static const uint8 kAxpDcdc2Mask = 0x7f;


// 0..70: 500 mV + 10 mV steps; 71..87: 1220 mV + 20 mV steps
static uint32
dcdc2_code_to_uv(uint8 code)
{
	code &= kAxpDcdc2Mask;
	if (code <= 70)
		return 500000 + code * 10000;
	if (code <= 87)
		return 1220000 + (code - 71) * 20000;
	return 0;
}


static int
dcdc2_uv_to_code(uint32 uv)
{
	// round up, so the rail is never below the request
	if (uv < 500000 || uv > 1200000)
		return -1;
	return (int)((uv - 500000 + 9999) / 10000);
}


// #pragma mark - OTP voltage binning


static const uint32 kOtpCfg = 0x00;
static const uint32 kOtpStatus = 0x08;
static const uint32 kOtpMode = 0x0c;
static const uint32 kOtpMem = 0x800;
static const uint32 kOtpBusy = 1u << 31;
static const uint32 kOtpBinningOffset = 0x7fc;


static bool
otp_wait()
{
	for (int i = 0; i < 1000; i++) {
		if ((*reg32(kOtp, kOtpStatus) & kOtpBusy) == 0)
			return true;
		spin(10);
	}
	return false;
}


static bool
otp_read_binning(uint32* _word)
{
	volatile uint32* gate = reg32(kAonCrg, kAonClkOtpcApb * 4);
	*gate = *gate | kClkGate;
	spin(10);
	if (*reg32(kOtp, kOtpCfg) == 0) {
		// Not set up by firmware: slowest timing (read cycles 15, 24
		// clocks per us), which is safe for any APB clock up to 24 MHz.
		*reg32(kOtp, kOtpCfg) = 11 | (24u << 8) | (15u << 16);
		spin(200);
	}
	*reg32(kOtp, kOtpMode) = 1;		// read
	if (!otp_wait())
		return false;
	uint32 word = *reg32(kOtp, kOtpMem + kOtpBinningOffset);
	bool ok = otp_wait();
	*reg32(kOtp, kOtpMode) = 0;		// standby
	*_word = word;
	return ok;
}


// #pragma mark - device tree


static bool
fdt_find_pmic(const void* fdt, uint32* _address)
{
	static const char* kCompatibles[] = {
		"x-powers,axp15060",
		"stf,axp15060-regulator",
	};
	for (const char* compatible : kCompatibles) {
		int node = fdt_node_offset_by_compatible(fdt, -1, compatible);
		for (; node >= 0;
				node = fdt_node_offset_by_compatible(fdt, node, compatible)) {
			int parent = fdt_parent_offset(fdt, node);
			addr_range bus;
			if (parent < 0 || !dtb_get_reg(fdt, parent, 0, bus)
				|| bus.start != kI2c5)
				continue;
			int len;
			const uint32* reg = (const uint32*)fdt_getprop(fdt, node, "reg",
				&len);
			if (reg == NULL || len < 4)
				continue;
			*_address = fdt32_to_cpu(reg[0]);
			CF_LOG("PMIC \"%s\" at I2C5 %#x\n", compatible,
				(unsigned)*_address);
			return true;
		}
	}
	return false;
}


// OPP voltage for the given rate from an "operating-points-v2" table, 0 if
// the DT has none (the vendor U-Boot DT passed by bootefi has no OPPs).
static uint32
fdt_opp_microvolt(const void* fdt, uint64 hz)
{
	int table = fdt_node_offset_by_compatible(fdt, -1, "operating-points-v2");
	for (; table >= 0; table = fdt_node_offset_by_compatible(fdt, table,
			"operating-points-v2")) {
		int opp;
		fdt_for_each_subnode(opp, fdt, table) {
			int len;
			const uint32* rate = (const uint32*)fdt_getprop(fdt, opp,
				"opp-hz", &len);
			if (rate == NULL)
				continue;
			uint64 oppHz = len >= 8
				? ((uint64)fdt32_to_cpu(rate[0]) << 32) | fdt32_to_cpu(rate[1])
				: fdt32_to_cpu(rate[0]);
			if (oppHz != hz)
				continue;
			const uint32* uv = (const uint32*)fdt_getprop(fdt, opp,
				"opp-microvolt", &len);
			if (uv != NULL && len >= 4)
				return fdt32_to_cpu(uv[0]);
		}
	}
	return 0;
}


// #pragma mark - PLL0 children


struct pll0_child {
	uint32		index;
	const char*	name;
	uint32		maxDiv;
	bool		mustKeep;	// abort the boost if the rate cannot be kept
	uint32		newValue;
	bool		change;
};


static pll0_child sChildren[] = {
	{kSysClkPerhRoot, "perh_root", 2, true, 0, false},
	{kSysClkWave511Vce, "wave511_vce", 7, false, 0, false},
	{kSysClkQspiRefSrc, "qspi_ref_src", 16, false, 0, false},
	{kSysClkUsb125m, "usb_125m", 15, false, 0, false},
	{kSysClkGmacSrc, "gmac_src", 7, false, 0, false},
	{kSysClkGmac1Gtx, "gmac1_gtxclk", 15, false, 0, false},
	{kSysClkGmac0Gtx, "gmac0_gtxclk", 15, false, 0, false},
	{kSysClkGclk0, "gclk0", 62, false, 0, false},
};


// Work out new dividers so that no PLL0 child runs faster than now. gclk0
// hangs off pll0_div2 (a fixed /2 here, left as Linux leaves it).
static bool
plan_children(uint64 oldHz, uint64 newHz)
{
	for (pll0_child& child : sChildren) {
		child.change = false;
		uint32 value = *sys_clk(child.index);
		if (child.index == kSysClkPerhRoot
			&& ((value & kClkMuxMask) >> kClkMuxShift) != 0) {
			continue;	// parent is PLL2, not affected
		}
		uint32 div = value & kClkDivMask;
		if (div == 0)
			continue;	// clock stopped
		// gclk0 sits behind pll0_div2 (/2, left alone)
		uint64 parentOld = child.index == kSysClkGclk0 ? oldHz / 2 : oldHz;
		uint64 parentNew = child.index == kSysClkGclk0 ? newHz / 2 : newHz;
		uint64 oldRate = parentOld / div;
		uint64 newDiv = (parentNew + oldRate - 1) / oldRate;	// round up
		if (newDiv > child.maxDiv) {
			if (child.mustKeep) {
				CF_LOG("%s divider %u would need %u (max %u): no boost\n",
					child.name, (unsigned)div, (unsigned)newDiv,
					(unsigned)child.maxDiv);
				return false;
			}
			CF_LOG("WARNING: %s divider %u -> max %u, %u -> %u Hz\n",
				child.name, (unsigned)div, (unsigned)child.maxDiv,
				(unsigned)oldRate, (unsigned)(parentNew / child.maxDiv));
			newDiv = child.maxDiv;
		}
		if (newDiv != div) {
			child.newValue = (value & ~kClkDivMask) | (uint32)newDiv;
			child.change = true;
			CF_LOG("%s divider %u -> %u (%u -> %u Hz)\n", child.name,
				(unsigned)div, (unsigned)newDiv, (unsigned)oldRate,
				(unsigned)(parentNew / newDiv));
		}
	}
	return true;
}


// #pragma mark - main


extern "C" uint64
beacon_jh7110_cpu_boost(const void* fdt, bool isJh7110S,
	uint64 timerFrequency)
{
	uint64 startHz = measure_cpu_hz(timerFrequency);
	bool integer;
	uint64 pll0 = pll0_rate(&integer);
	uint32 cpuRoot = *sys_clk(kSysClkCpuRoot);
	uint32 cpuCore = *sys_clk(kSysClkCpuCore);
	uint32 cpuBus = *sys_clk(kSysClkCpuBus);
	uint32 coreDiv = cpuCore & kClkDivMask;
	bool rootOnPll0 = ((cpuRoot & kClkMuxMask) >> kClkMuxShift) == 1;
	uint64 nominal = rootOnPll0 && coreDiv != 0 ? pll0 / coreDiv : 24000000;

	CF_LOG("before: PLL0 %u Hz (%s), cpu_root %s, cpu_core /%u, cpu_bus /%u,"
		" measured %u Hz\n", (unsigned)pll0, integer ? "integer" : "fraction",
		rootOnPll0 ? "PLL0" : "osc", (unsigned)coreDiv,
		(unsigned)(cpuBus & kClkDivMask), (unsigned)startHz);

	// for OpenSBI's restart/power-off, whatever happens below
	i2c5_keep_usable_for_firmware();

	if (get_safemode_boolean(B_SAFEMODE_SAFE_MODE, false)
		|| get_safemode_boolean(kNoBoostOption, false)) {
		CF_LOG("disabled (safe mode / %s), CPU stays at %u Hz\n",
			kNoBoostOption, (unsigned)nominal);
		return nominal;
	}

	if (!integer || pll0 != kPll0_1000.hz || !rootOnPll0 || coreDiv != 1) {
		CF_LOG("clock tree not in the expected firmware state (PLL0 1 GHz "
			"integer, cpu_root = PLL0, cpu_core /1): left alone\n");
		return nominal;
	}

	uint32 pmicAddress;
	if (!fdt_find_pmic(fdt, &pmicAddress)) {
		CF_LOG("no AXP15060 on I2C5 in the device tree: left at 1 GHz\n");
		return nominal;
	}

	// Target and voltage
	const pll0_preset* target = &kPll0_1500;
	uint32 microvolt = 1040000;
	uint32 binning = 0;
	bool haveBinning = otp_read_binning(&binning);
	bool part1250 = isJh7110S;
	const char* binText = "unreadable, vendor default 1.04 V";
	if (haveBinning) {
		switch (binning & 0xfff) {
			case 0x8f0: microvolt = 1000000; binText = "1.00 V (1.25 GHz part)";
				part1250 = true; break;
			case 0xef0: microvolt = 1020000; binText = "1.02 V"; break;
			case 0xff0: microvolt = 1060000; binText = "1.06 V"; break;
			default: microvolt = 1040000; binText = "1.04 V (default)"; break;
		}
	}
	if (part1250) {
		if (get_safemode_boolean(kAllow1500Option, false)) {
			// User opt-in: the JH7110's 1.5 GHz at the JH7110 1.5 GHz
			// voltage (1.04 V, or the chip's binned 1.02 / 1.06 V; a
			// 1.00 V binning is for 1.25 GHz, so 1.04 V then).
			target = &kPll0_1500;
			if (microvolt < 1040000
				&& (!haveBinning || (binning & 0xfff) != 0xef0))
				microvolt = 1040000;
			CF_LOG("%s running above its 1.25 GHz rating by user opt-in "
				"(%s): 1.5 GHz, may be unstable and runs warmer\n",
				isJh7110S ? "JH7110S" : "JH7110 (1.25 GHz binning)",
				kAllow1500Option);
		} else {
			// VisionFive 2 Lite: Linux jh7110-starfive-visionfive-2-lite.dtsi
			// rates it 1.25 GHz at 1.0 V; StarFive U-Boot treats the 0x8f0
			// binning as a 1.25 GHz part.
			target = &kPll0_1250;
			if (microvolt < 1000000)
				microvolt = 1000000;
		}
	}
	uint32 dtMicrovolt = fdt_opp_microvolt(fdt, target->hz);
	if (dtMicrovolt > microvolt)
		microvolt = dtMicrovolt;
	CF_LOG("chip %s, OTP binning %#x: %s, DT OPP %u uV -> target %u Hz at %u"
		" uV\n", isJh7110S ? "JH7110S" : "JH7110", (unsigned)binning, binText,
		(unsigned)dtMicrovolt, (unsigned)target->hz, (unsigned)microvolt);
	if (microvolt < 900000 || microvolt > 1100000) {
		CF_LOG("voltage out of the sane range: left at 1 GHz\n");
		return nominal;
	}

	// PMIC
	if (!i2c_init(pmicAddress))
		return nominal;
	uint8 enable, oldCode;
	if (!i2c_read_reg(kAxpPwrOutCtrl1, &enable)
		|| !i2c_read_reg(kAxpDcdc2VCtrl, &oldCode)) {
		CF_LOG("PMIC not readable: left at 1 GHz\n");
		i2c_release();
		return nominal;
	}
	CF_LOG("AXP15060 PWR_OUT_CTRL1 %#x, DCDC2_V_CTRL %#x\n", enable, oldCode);
	oldCode &= kAxpDcdc2Mask;
	uint32 oldMicrovolt = dcdc2_code_to_uv(oldCode);
	if ((enable & kAxpDcdc2Enable) == 0 || oldMicrovolt == 0) {
		CF_LOG("DCDC2 off or odd (ctrl %#x, code %#x): left at 1 GHz\n",
			enable, oldCode);
		return nominal;
	}
	int newCode = dcdc2_uv_to_code(microvolt);
	if (newCode < 0) {
		CF_LOG("no DCDC2 code for %u uV\n", (unsigned)microvolt);
		return nominal;
	}
	if ((uint32)newCode > oldCode) {
		if (!i2c_write_reg(kAxpDcdc2VCtrl, (uint8)newCode)) {
			CF_LOG("DCDC2 write failed: left at 1 GHz\n");
			i2c_release();
			return nominal;
		}
		spin(5000);	// ramp + settle (140 mV takes well under 1 ms)
		uint8 check;
		if (!i2c_read_reg(kAxpDcdc2VCtrl, &check)
			|| (check & kAxpDcdc2Mask) != (uint8)newCode) {
			CF_LOG("DCDC2 read back %#x, wanted %#x: restoring, 1 GHz\n",
				check, newCode);
			i2c_write_reg(kAxpDcdc2VCtrl, oldCode);
			return nominal;
		}
	} else
		newCode = oldCode;
	CF_LOG("vdd_cpu (DCDC2) %u uV -> %u uV\n", (unsigned)oldMicrovolt,
		(unsigned)dcdc2_code_to_uv((uint8)newCode));

	// Other PLL0 consumers
	if (!plan_children(pll0, target->hz)) {
		if ((uint32)newCode != oldCode)
			i2c_write_reg(kAxpDcdc2VCtrl, oldCode);
		return nominal;
	}
	for (pll0_child& child : sChildren) {
		if (child.change)
			*sys_clk(child.index) = child.newValue;
	}
	__sync_synchronize();

	// CPU onto the oscillator, PLL0 to the new rate, CPU back to PLL0
	volatile uint32* root = sys_clk(kSysClkCpuRoot);
	*root = cpuRoot & ~kClkMuxMask;
	__sync_synchronize();
	(void)*root;
	pll0_program(*target);
	spin(1000);		// PLL lock (no lock flag; vendor code waits less)
	*root = cpuRoot;
	__sync_synchronize();
	(void)*root;

	uint64 newPll0 = pll0_rate(NULL);
	uint64 endHz = measure_cpu_hz(timerFrequency);
	CF_LOG("after: PLL0 %u Hz, CPU %u Hz (measured %u Hz), vdd_cpu %u uV\n",
		(unsigned)newPll0, (unsigned)(newPll0 / coreDiv), (unsigned)endHz,
		(unsigned)dcdc2_code_to_uv((uint8)newCode));
	return newPll0 / coreDiv;
}
