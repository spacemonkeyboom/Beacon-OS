/*
 * Copyright 2026, Beacon contributors.
 * Distributed under the terms of the MIT License.
 *
 * Beacon (own code, MIT): reliable restart / power-off on StarFive JH7110
 * boards with an AXP15060 PMIC (Orange Pi RV, VisionFive 2).
 *
 * On these boards SBI SRST goes to the board firmware's OpenSBI v1.2
 * ("pm-reset", StarFive platform/generic/starfive/jh7110.c). It powers off
 * the device power domains, then reads AXP15060 register 0x32 over I2C5
 * (DesignWare, 0x12050000, address 0x36) and writes it back with bit 7
 * (power off) and, for a restart, bit 6. Its I2C driver (lib/utils/i2c/
 * dw_i2c.c) is minimal: it disables and re-enables the controller without
 * waiting, never aborts a held transfer, never clears TX_ABRT, never
 * reprograms IC_CON or the SCL counts, only turns on the I2C5 APB clock when
 * the whole clock register reads 0 and never touches the reset. Any failure
 * ends in "pmic_ops: cannot read pmic power register" and sbi_hart_hang():
 * the board hangs until it is power-cycled (FINDINGS, "Restart hangs").
 *
 * On Beacon it never worked: U-Boot's ExitBootServices asserts the I2C5
 * reset and the loader's display replay releases it, so I2C5 sits at its
 * hardware reset defaults (IC_CON addressing mode / speed, SCL counts) and
 * nothing programs it again, while OpenSBI's driver relies on an earlier
 * user (Linux's i2c-designware) having programmed it.
 *
 * So, just before SRST, the kernel:
 *   1. logs the I2C5 / clock / reset / PMU state it finds (evidence if the
 *      hang ever comes back);
 *   2. puts I2C5 into a known state: clock on, reset released, any transfer
 *      aborted, controller disabled and idle, interrupts cleared, master /
 *      standard speed / target 0x36 (with retries);
 *   3. does the same PMIC write as OpenSBI itself (read 0x32, write it back
 *      with bit 7, plus bit 6 for a restart) and waits up to 1 s for the
 *      PMIC to cut the power;
 *   4. if anything failed or the board is still running, leaves I2C5
 *      disabled and idle (the state Linux leaves it in) and calls SBI SRST
 *      as before, so OpenSBI gets a clean controller for its own try.
 *
 * Register facts (no code copied): Synopsys DesignWare I2C register map,
 * Linux drivers/clk/starfive/clk-starfive-jh7110-sys.c and
 * include/dt-bindings/clock/starfive,jh7110-crg.h and
 * include/dt-bindings/reset/starfive,jh7110-crg.h (I2C5 APB clock 143,
 * reset 81), OpenSBI v1.2 platform/generic/starfive/jh7110.c (AXP15060
 * register 0x32 bits 7/6, BSD-2-Clause, read as reference only).
 */


#include <KernelExport.h>

#include <boot/kernel_args.h>
#include <vm/vm.h>

#include <string.h>


#define RS_LOG(x...) dprintf("jh7110 restart: " x)


static const phys_addr_t kSysCrg = 0x13020000;
static const phys_addr_t kSysIomux = 0x13040000;
static const phys_addr_t kI2c5 = 0x12050000;
static const phys_addr_t kPmu = 0x17030000;

static const uint32 kClkI2c5Apb = 143 * 4;		// SYSCRG clock register
static const uint32 kClkGate = 1u << 31;
static const uint32 kRstI2c5Apb = 81;
static const uint32 kRstAssert = 0x2f8 + 4 * (kRstI2c5Apb / 32);
static const uint32 kRstStatus = 0x308 + 4 * (kRstI2c5Apb / 32);
static const uint32 kRstBit = 1u << (kRstI2c5Apb % 32);
static const uint32 kPmuCurrentMode = 0x80;
static const uint32 kIomuxGpioIn = 0x118;		// GPIO0-31 input levels

static const uint32 kPmicAddress = 0x36;		// AXP15060 on I2C5
static const uint8 kAxpPowerReg = 0x32;
static const uint8 kAxpPowerOff = 1u << 7;
static const uint8 kAxpReset = 1u << 6;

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
	kIcEnable		= 0x6c,
	kIcStatus		= 0x70,
	kIcTxflr		= 0x74,
	kIcRxflr		= 0x78,
	kIcTxAbrtSource	= 0x80,
	kIcEnableStatus	= 0x9c,
	kIcCompType		= 0xfc,
};

static const uint32 kIcCompTypeDw = 0x44570140;
static const uint32 kIcConValue = (1u << 0) | (1u << 1) | (1u << 5)
	| (1u << 6);	// master, standard speed, restart enable, slave disable
static const uint32 kIcStatusActivity = 1u << 0;
static const uint32 kIcStatusTfe = 1u << 2;
static const uint32 kIcStatusMstActivity = 1u << 5;
static const uint32 kIcCmdRead = 1u << 8;
static const uint32 kIcCmdStop = 1u << 9;	// needed: IC_EMPTYFIFO_HOLD_MASTER_EN
static const uint32 kIcIntrTxAbrt = 1u << 6;
static const uint32 kIcEnableAbort = 1u << 1;


static bool sIsJh7110 = false;
static volatile uint8* sCrg = NULL;
static volatile uint8* sIomux = NULL;
static volatile uint8* sI2c = NULL;
static volatile uint8* sPmu = NULL;


static inline volatile uint32&
reg(volatile uint8* base, uint32 offset)
{
	return *(volatile uint32*)(base + offset);
}


static inline volatile uint32&
ic(uint32 offset)
{
	return reg(sI2c, offset);
}


// Read a clear-on-read register (the value itself is not needed).
static inline void
ic_clear(uint32 offset)
{
	uint32 value = ic(offset);
	(void)value;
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


static void
dump_state(const char* when)
{
	// Only registers without read side effects.
	RS_LOG("%s: clk %#" B_PRIx32 " rst assert %#" B_PRIx32 " status %#"
		B_PRIx32 " (I2C5 %s), PMU mode %#" B_PRIx32 ", GPIO19/20 in %d/%d\n",
		when, reg(sCrg, kClkI2c5Apb), reg(sCrg, kRstAssert),
		reg(sCrg, kRstStatus),
		(reg(sCrg, kRstStatus) & kRstBit) != 0 ? "out of reset" : "IN RESET",
		sPmu != NULL ? reg(sPmu, kPmuCurrentMode) : 0,
		sIomux != NULL ? (int)((reg(sIomux, kIomuxGpioIn) >> 19) & 1) : -1,
		sIomux != NULL ? (int)((reg(sIomux, kIomuxGpioIn) >> 20) & 1) : -1);
	if ((reg(sCrg, kClkI2c5Apb) & kClkGate) == 0
		|| (reg(sCrg, kRstStatus) & kRstBit) == 0)
		return;		// controller registers not readable
	RS_LOG("%s: IC_CON %#" B_PRIx32 " TAR %#" B_PRIx32 " ENABLE %#" B_PRIx32
		" EN_STATUS %#" B_PRIx32 " STATUS %#" B_PRIx32 " RAW_INTR %#" B_PRIx32
		" ABRT_SRC %#" B_PRIx32 " TXFLR %" B_PRIu32 " RXFLR %" B_PRIu32
		" SS %#" B_PRIx32 "/%#" B_PRIx32 "\n", when,
		ic(kIcCon), ic(kIcTar), ic(kIcEnable), ic(kIcEnableStatus),
		ic(kIcStatus), ic(kIcRawIntrStat), ic(kIcTxAbrtSource),
		ic(kIcTxflr), ic(kIcRxflr), ic(kIcSsHcnt), ic(kIcSsLcnt));
}


static bool
clock_and_reset_on()
{
	volatile uint32& clock = reg(sCrg, kClkI2c5Apb);
	if ((clock & kClkGate) == 0) {
		clock = clock | kClkGate;
		RS_LOG("I2C5 clock was gated: turned on\n");
	}
	volatile uint32& assert = reg(sCrg, kRstAssert);
	if ((assert & kRstBit) != 0) {
		assert = assert & ~kRstBit;
		RS_LOG("I2C5 reset was asserted: released\n");
	}
	for (int i = 0; i < 1000; i++) {
		if ((reg(sCrg, kRstStatus) & kRstBit) != 0)
			break;
		spin(1);
	}
	spin(10);
	return (reg(sCrg, kRstStatus) & kRstBit) != 0
		&& (clock & kClkGate) != 0;
}


// Abort anything in flight, disable and wait until the controller says it
// is disabled, clear all interrupt status (including TX_ABRT, which
// otherwise keeps the TX FIFO flushed). Leaves the controller disabled.
static bool
controller_quiesce()
{
	if ((ic(kIcEnableStatus) & 1) != 0) {
		if ((ic(kIcStatus) & (kIcStatusActivity | kIcStatusMstActivity))
				!= 0 || (ic(kIcStatus) & kIcStatusTfe) == 0) {
			ic(kIcEnable) = ic(kIcEnable) | kIcEnableAbort;
			for (int i = 0; i < 2000
					&& (ic(kIcEnable) & kIcEnableAbort) != 0; i++)
				spin(10);
		}
	}
	ic(kIcEnable) = 0;
	// Disabling waits for the current byte; at 100 kHz that is < 1 ms.
	for (int i = 0; i < 2500 && (ic(kIcEnableStatus) & 1) != 0; i++)
		spin(10);
	ic_clear(kIcClrTxAbrt);
	ic_clear(kIcClrIntr);
	return (ic(kIcEnableStatus) & 1) == 0;
}


static bool
controller_setup()
{
	if (!clock_and_reset_on() || !controller_quiesce())
		return false;
	ic(kIcCon) = kIcConValue;
	ic(kIcTar) = kPmicAddress;
	// Under Beacon the SCL counts are the hardware reset defaults (U-Boot
	// resets I2C5 at ExitBootServices), which need not suit the APB clock:
	// always use 0x200 + 0x200 APB cycles, about 50-100 kHz for a 50-100 MHz
	// APB, slow and safe for the AXP15060 (OpenSBI then uses them too).
	ic(kIcSsHcnt) = 0x200;
	ic(kIcSsLcnt) = 0x200;
	ic(kIcIntrMask) = 0;
	ic(kIcEnable) = 1;
	for (int i = 0; i < 1000 && (ic(kIcEnableStatus) & 1) == 0; i++)
		spin(1);
	return (ic(kIcEnableStatus) & 1) != 0;
}


static bool
transfer_aborted(const char* what)
{
	if ((ic(kIcRawIntrStat) & kIcIntrTxAbrt) == 0)
		return false;
	RS_LOG("%s aborted, TX_ABRT_SOURCE %#" B_PRIx32 "\n", what,
		ic(kIcTxAbrtSource));
	ic_clear(kIcClrTxAbrt);
	return true;
}


static bool
wait_idle(const char* what)
{
	for (int i = 0; i < 5000; i++) {
		if (transfer_aborted(what))
			return false;
		uint32 status = ic(kIcStatus);
		if ((status & kIcStatusTfe) != 0
			&& (status & kIcStatusMstActivity) == 0)
			return true;
		spin(10);
	}
	RS_LOG("%s: bus not idle (STATUS %#" B_PRIx32 ")\n", what, ic(kIcStatus));
	return false;
}


static bool
pmic_read(uint8 regNumber, uint8* _value)
{
	ic(kIcDataCmd) = regNumber;
	ic(kIcDataCmd) = kIcCmdRead | kIcCmdStop;
	for (int i = 0; i < 5000; i++) {
		if (transfer_aborted("read"))
			return false;
		if ((ic(kIcRxflr) & 0xff) != 0) {
			*_value = ic(kIcDataCmd) & 0xff;
			return wait_idle("read");
		}
		spin(10);
	}
	RS_LOG("read: no data (STATUS %#" B_PRIx32 ")\n", ic(kIcStatus));
	return false;
}


static bool
pmic_write(uint8 regNumber, uint8 value)
{
	ic(kIcDataCmd) = regNumber;
	ic(kIcDataCmd) = value | kIcCmdStop;
	return wait_idle("write");
}


void
arch_jh7110_restart_init(kernel_args* args)
{
	// arch_args.cpuFrequency is set by the loader's JH7110 code
	// (arch_jh7110_cpufreq.cpp) and, since 0.7.1, also by its K1 code
	// (arch_k1_cpufreq.cpp), so check the SoC as well: never touch the
	// JH7110 I2C5/SYSCRG addresses on a K1.
	if (args->arch_args.cpuFrequency == 0
		|| args->arch_args.socId != kRiscvSocJh7110)
		return;
	sCrg = map_page("jh7110 restart syscrg", kSysCrg);
	sI2c = map_page("jh7110 restart i2c5", kI2c5);
	sIomux = map_page("jh7110 restart iomux", kSysIomux);
	sPmu = map_page("jh7110 restart pmu", kPmu);
	if (sCrg == NULL || sI2c == NULL)
		return;
	sIsJh7110 = true;
	dump_state("boot");
}


/*!	Called right before SBI SRST. Returns only if the PMIC did not cut the
	power; the caller then goes on with SRST.
*/
void
arch_jh7110_restart_prepare(bool reboot)
{
	if (!sIsJh7110)
		return;

	dump_state("before restart");

	if (!clock_and_reset_on()) {
		RS_LOG("I2C5 clock/reset did not come up\n");
		return;
	}
	if (ic(kIcCompType) != kIcCompTypeDw) {
		RS_LOG("I2C5 IC_COMP_TYPE %#" B_PRIx32 " is not DesignWare: leaving "
			"it to the firmware\n", ic(kIcCompType));
		return;
	}

	bool written = false;
	for (int attempt = 1; attempt <= 3 && !written; attempt++) {
		if (!controller_setup()) {
			RS_LOG("attempt %d: I2C5 does not enable\n", attempt);
			dump_state("setup failed");
			continue;
		}
		uint8 value;
		if (!pmic_read(kAxpPowerReg, &value)) {
			RS_LOG("attempt %d: PMIC register %#x not readable\n", attempt,
				kAxpPowerReg);
			dump_state("read failed");
			controller_quiesce();
			spin(2000);
			continue;
		}
		uint8 newValue = value | kAxpPowerOff | (reboot ? kAxpReset : 0);
		RS_LOG("AXP15060 reg %#x = %#x, writing %#x (%s)\n", kAxpPowerReg,
			value, newValue, reboot ? "restart" : "power off");
		if (!pmic_write(kAxpPowerReg, newValue)) {
			RS_LOG("attempt %d: PMIC write failed\n", attempt);
			dump_state("write failed");
			controller_quiesce();
			spin(2000);
			continue;
		}
		written = true;
	}

	if (written) {
		// The PMIC acts within milliseconds; give it a full second.
		for (int i = 0; i < 1000; i++)
			spin(1000);
		RS_LOG("PMIC did not cut the power within 1 s\n");
	}

	// Leave the controller disabled and idle for OpenSBI's own attempt.
	controller_quiesce();
	dump_state("handing over to SBI");
}
