/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * SpacemiT K1 SDHCI host driver for Beacon: controller logic.
 *
 * K1 reset/clock quirks adapted from Linux drivers/mmc/host/sdhci-of-k1.c
 * (GPL-2.0):
 *   Copyright (C) 2023-2025 SpacemiT (Hangzhou) Technology Co. Ltd
 *   Copyright (c) 2025 Yixun Lan <dlan@gentoo.org>
 * Generic SDHCI sequences follow the SD Host Controller Simplified
 * Specification v4.20 (sections 3.2 clock, 3.3 power, 3.7 commands and PIO
 * transfers, 3.10 error recovery) and Haiku's MIT sdhci.cpp (reply types).
 * The PIO bounce/copy structure follows Beacon's dw_mmc driver.
 *
 * Modified for Beacon/Haiku, 2026 (The Beacon Project).
 */


#include "SdhciK1.h"

#include <algorithm>
#include <new>
#include <stdio.h>
#include <string.h>

#include <AutoDeleter.h>
#include <kernel.h>
#include <util/AutoLock.h>
#include <vm/vm.h>

#include "IORequest.h"
#include "K1Board.h"
#include "mmc.h"


// "K1: sdhci:" lines are plain ASCII so a garbled serial log still shows
// them. This add-on only ever binds to K1 nodes, so they are K1-only.
// Beacon M9: bring-up traces only with "verbose on" in
// ~/config/settings/kernel/drivers/sdhci_k1; K1_SUMMARY lines always.
// Beacon (2026-12-11): the SDIO (Wi-Fi) host also logs them with
// "k1_sdio_verbose on" (default on on the Milk-V Jupiter until its Wi-Fi
// works), without making the SD/eMMC hosts verbose. Member functions only.
extern "C" bool sdhci_k1_verbose(void);
extern "C" bool sdhci_k1_sdio_verbose(void);
#define K1_HOST_VERBOSE()	(sdhci_k1_verbose() \
	|| (fConfig.sdio && sdhci_k1_sdio_verbose()))
#define K1_SUMMARY(x...)	dprintf("K1: sdhci: " x)
#define K1_INFO(x...)	do { if (K1_HOST_VERBOSE()) dprintf("K1: sdhci: " x); } while (false)
#define INFO(x...)		dprintf("sdhci_k1: " x)
#define ERROR(x...)		dprintf("sdhci_k1: ERROR: " x)
#define SDIO_INFO(x...)	do { if (K1_HOST_VERBOSE()) dprintf("K1: sdio: " x); } while (false)


static const uint32 kBlockSize = 512;
static const uint32 kMaxBlocksPerCommand = 512;
	// matches B_DMA_MAX_TRANSFER_BLOCKS in kernel_interface.cpp
static const bigtime_t kSpinBeforeSleep = 50;

// Beacon M3: SDIO (SDIO Simplified Specification v3.00).
static const uint32 kSdioCccrAbort = 0x06;
static const uint32 kSdioAbortRes = 1 << 3;
// WL_REG_ON timing: BCM4345x data sheets ask for >= 2 SDIO-clock-cycles
// of low and the SDIO core is ready ~ 100-150 ms after the rising edge;
// Linux pwrseq-simple users on AP6256 boards wait 100-200 ms.
static const bigtime_t kSdioRegOnLowTime = 50000;
static const bigtime_t kSdioRecoveryLowTime = 500000;
static const bigtime_t kSdioReadyDelay = 200000;


// #pragma mark - MMIO access


static inline void
io_barrier_before_write()
{
#if defined(__riscv)
	__asm__ __volatile__("fence w,o" ::: "memory");
#else
	__sync_synchronize();
#endif
}


static inline void
io_barrier_after_read()
{
#if defined(__riscv)
	__asm__ __volatile__("fence i,ir" ::: "memory");
#else
	__sync_synchronize();
#endif
}


// Beacon M1b: every access is an aligned 32-bit load or store. The first
// RV2 run froze on the first register write after init started, which was
// an 8-bit store (SRST_ALL at 0x2f). 8/16-bit registers are read by shifting
// and written by read-modify-write of their 32-bit word; no word that holds
// a narrow register we write also holds write-1-to-clear bits (0x30 status
// is only written whole; 0x3c's low half, auto CMD error status, is
// read-only).


uint32
SdhciK1Host::_Read32(uint32 reg) const
{
	uint32 value = *(volatile uint32*)(fRegs + reg);
	io_barrier_after_read();
	return value;
}


uint8
SdhciK1Host::_Read8(uint32 reg) const
{
	return (uint8)(_Read32(reg & ~3u) >> ((reg & 3) * 8));
}


uint16
SdhciK1Host::_Read16(uint32 reg) const
{
	return (uint16)(_Read32(reg & ~3u) >> ((reg & 2) * 8));
}


void
SdhciK1Host::_Write32(uint32 reg, uint32 value)
{
	io_barrier_before_write();
	*(volatile uint32*)(fRegs + reg) = value;
}


void
SdhciK1Host::_Write8(uint32 reg, uint8 value)
{
	uint32 shift = (reg & 3) * 8;
	uint32 word = _Read32(reg & ~3u);
	word = (word & ~(0xffu << shift)) | ((uint32)value << shift);
	_Write32(reg & ~3u, word);
}


void
SdhciK1Host::_Write16(uint32 reg, uint16 value)
{
	uint32 shift = (reg & 2) * 8;
	uint32 word = _Read32(reg & ~3u);
	word = (word & ~(0xffffu << shift)) | ((uint32)value << shift);
	_Write32(reg & ~3u, word);
}


void
SdhciK1Host::_Heartbeat(const char* after)
{
	// Beacon M1d: three short lines ~1 ms apart. If the log stops inside
	// these, something asynchronous (interrupt, DMA master, bus) stopped the
	// hart, not the register access that came before.
	for (int i = 1; i <= 3; i++) {
		spin(1000);
		K1_INFO("%s: alive %d/3 after %s\n", fConfig.name, i, after);
	}
}


uint32
SdhciK1Host::_ClearStatus(uint32 bits, const char* trace)
{
	// Beacon M1c: write back only bits that are set right now, limited to
	// the defined write-1-to-clear bits; never store 0 or all ones.
	uint32 status = _Read32(kSdIntStatus);
	uint32 clear = status & bits & kSdIntW1CMask;
	if (trace == NULL && clear != 0 && fTraceClears > 0) {
		// The first few run-time clears are traced too (M1c bring-up).
		fTraceClears--;
		trace = "clear";
	}
	if (trace != NULL) {
		K1_INFO("%s: %s: 0x30 reads %#" B_PRIx32 ", %s%#" B_PRIx32 "\n",
			fConfig.name, trace, status,
			clear != 0 ? "write back " : "nothing to clear, skip ", clear);
	}
	if (clear == 0)
		return status;
	_Write32(kSdIntStatus, clear);
	if (trace != NULL) {
		K1_INFO("%s: %s: done (now %#" B_PRIx32 ")\n", fConfig.name, trace,
			_Read32(kSdIntStatus));
	}
	return status;
}


void
SdhciK1Host::_TraceWrite(const char* what, uint32 reg, uint32 value)
{
	// Bring-up: name the register before the store, confirm after, so a
	// frozen log ends on the exact register.
	K1_INFO("%s: %s: write %#" B_PRIx32 " <- %#" B_PRIx32 "\n", fConfig.name,
		what, reg, value);
	_Write32(reg, value);
	K1_INFO("%s: %s: done (now %#" B_PRIx32 ")\n", fConfig.name, what,
		_Read32(reg));
}


// #pragma mark - construction


SdhciK1Host::SdhciK1Host()
	:
	fRegsArea(-1),
	fRegs(NULL),
	fScanSemaphore(-1),
	fCardType(CARD_TYPE_UNKNOWN),
	fSpecVersion(0),
	fCurrentHz(0),
	fBusWidth(1),
	fTraceCommands(24),
	fTraceIo(4),
	fErrorReports(16),
	fTraceClears(12),
	fForcedCardDetect(false),
	fReportedCard(false),
	fClockNoted(false),
	fMaxBlockSize(512),
	fSdioIrqSemaphore(-1),
	fSdioIrqEnabled(0),
	fSdioIrqCount(0),
	fSdioPollThread(-1),
	fSdioQuit(false),
	fSdioStartThread(-1),
	fReady(false)
{
	memset(&fConfig, 0, sizeof(fConfig));
	memset(fCardName, 0, sizeof(fCardName));
	mutex_init(&fLock, "sdhci_k1");
}


SdhciK1Host::~SdhciK1Host()
{
	if (fSdioStartThread >= 0) {
		status_t result;
		wait_for_thread(fSdioStartThread, &result);
		fSdioStartThread = -1;
	}
	if (fSdioPollThread >= 0) {
		fSdioQuit = true;
		status_t result;
		wait_for_thread(fSdioPollThread, &result);
		fSdioPollThread = -1;
	}
	if (fRegs != NULL && fReady)
		TerminateBus();
	if (fRegsArea >= 0)
		delete_area(fRegsArea);
	mutex_destroy(&fLock);
}


bool
SdhciK1Host::_Reset(uint8 mask, const char* what)
{
	// Spec 3.10 / Linux sdhci_reset(): set the bits, wait up to 100 ms for
	// the controller to clear them. 32-bit read-modify-write of 0x2c (clock
	// control and timeout are written back unchanged).
	if (what != NULL) {
		K1_INFO("%s: reset %s (SRST %#x at 0x2f via 32-bit 0x2c)\n",
			fConfig.name, what, mask);
	}
	_Write8(kSdSoftwareReset, mask);
	bigtime_t start = system_time();
	bigtime_t deadline = start + 100000;
	while ((_Read8(kSdSoftwareReset) & mask) != 0) {
		if (system_time() > deadline) {
			K1_INFO("%s: reset %#x TIMED OUT (0x2c = %#" B_PRIx32 ")\n",
				fConfig.name, mask, _Read32(kSdClockControl));
			return false;
		}
		spin(10);
	}
	if (what != NULL) {
		K1_INFO("%s: reset %s done in %" B_PRId64 " us\n", fConfig.name, what,
			system_time() - start);
	}
	return true;
}


void
SdhciK1Host::_K1ResetQuirks()
{
	// Linux spacemit_sdhci_reset() after SDHCI_RESET_ALL. Only run with
	// "k1_full_reset on"; each store is traced with its offset.
	uint32 value = _Read32(kK1PhyCtrlReg);
	_TraceWrite("quirk PHY_CTRL", kK1PhyCtrlReg,
		value | kK1PhyFuncEn | kK1PhyPllLock);

	value = _Read32(kK1PhyPadCfgReg);
	value = (value & ~(uint32)kK1PhyDriveSelMask) | kK1RxBiasCtrl
		| kK1PhyDriveSel4;
	_TraceWrite("quirk PHY_PADCFG", kK1PhyPadCfgReg, value);

	// Linux: MMC card mode unless the host has no-mmc; forced clock for
	// no-mmc hosts. Beacon M3: SDIO slots are no-mmc too (vendor DT sdhci1).
	bool noMmc = fConfig.sdSlot || fConfig.sdio;
	if (!noMmc) {
		_TraceWrite("quirk MMC_CTRL", kK1MmcCtrlReg,
			_Read32(kK1MmcCtrlReg) | kK1MmcCardMode);
	}

	_TraceWrite("quirk LEGACY_CTRL", kK1LegacyCtrlReg,
		_Read32(kK1LegacyCtrlReg) | kK1GenPadClkOn);

	if (noMmc) {
		_TraceWrite("quirk OP_EXT", kK1OpExtReg,
			_Read32(kK1OpExtReg) | kK1OvrrdClkOen | kK1ForceClkOn);
	}

	_TraceWrite("quirk TX_CFG", kK1TxCfgReg,
		_Read32(kK1TxCfgReg) | kK1TxIntClkSel);
}


bool
SdhciK1Host::_PowerOn()
{
	// The card supply itself (vmmc, PMIC buck4 on the RV2) was switched on
	// by U-Boot and stays on. 3.3 V signalling only, no UHS.
	uint16 host2 = _Read16(kSdHostControl2);
	if (fConfig.sdio) {
		// Beacon M3: Linux spacemit_sdhci_set_uhs_signaling() sets
		// SDHCI_CTRL_VDD_180 on every host that may take SDIO cards; the
		// RV2's Wi-Fi pads and module I/O run from the 1.8 V DCDC3 rail
		// (vendor DT vqmmc-supply). Preset values stay off.
		uint16 want = host2 & ~(uint16)kSdHost2PresetEnable;
		if (fConfig.signal18)
			want |= kSdHost2Signal180;
		else
			want &= ~(uint16)kSdHost2Signal180;
		if (want != host2)
			_Write16(kSdHostControl2, want);
		K1_INFO("%s: step: host control 2 %#x -> %#x (1.8 V signalling %s)"
			"\n", fConfig.name, host2, _Read16(kSdHostControl2),
			fConfig.signal18 ? "on" : "off");
	} else if ((host2 & (kSdHost2Signal180 | kSdHost2PresetEnable)) != 0) {
		K1_INFO("%s: step: host control 2 %#x -> 1.8 V/preset off\n",
			fConfig.name, host2);
		_Write16(kSdHostControl2, host2
			& ~(uint16)(kSdHost2Signal180 | kSdHost2PresetEnable));
	}

	uint8 power = _Read8(kSdPowerControl);
	if ((power & kSdPowerOn) != 0 && (power & 0x0e) == kSdPower330) {
		K1_INFO("%s: step: bus power already on at 3.3 V (%#x), kept\n",
			fConfig.name, power);
		return true;
	}

	K1_INFO("%s: step: bus power %#x -> 3.3 V on (0x29 via 32-bit 0x28)\n",
		fConfig.name, power);
	_Write8(kSdPowerControl, kSdPower330);
	_Write8(kSdPowerControl, kSdPower330 | kSdPowerOn);
	snooze(10000);
	K1_INFO("%s: step: bus power now %#x\n", fConfig.name,
		_Read8(kSdPowerControl));
	return (_Read8(kSdPowerControl) & kSdPowerOn) != 0;
}


uint32
SdhciK1Host::_ClockHzFromRegister(uint16 clock) const
{
	if ((clock & kSdClockCardEnable) == 0)
		return 0;
	uint32 n = ((clock >> 8) & 0xff);
	if (fSpecVersion >= kSdSpec300)
		n |= ((clock >> 6) & 0x3) << 8;
	else
		n &= 0xff;
	return n == 0 ? fConfig.baseHz : fConfig.baseHz / (2 * n);
}


status_t
SdhciK1Host::Init(const SdhciK1Config& config)
{
	fConfig = config;

	fRegsArea = map_physical_memory("sdhci_k1 regs", fConfig.physBase,
		fConfig.physSize, B_ANY_KERNEL_ADDRESS,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, (void**)&fRegs);
	if (fRegsArea < 0) {
		ERROR("%s: cannot map registers: %s\n", fConfig.name,
			strerror(fRegsArea));
		fRegs = NULL;
		return fRegsArea;
	}

	uint16 version = _Read16(kSdHostVersion);
	fSpecVersion = version & 0xff;
	uint32 caps = _Read32(kSdCapabilities);
	uint32 caps1 = _Read32(kSdCapabilities1);
	uint32 present = _Read32(kSdPresentState);
	uint16 clock = _Read16(kSdClockControl);
	K1_INFO("controller %s found: version %#" B_PRIx16 " (spec %u), caps %#"
		B_PRIx32 "/%#" B_PRIx32 ", present %#" B_PRIx32 ", firmware clock "
		"ctrl %#" B_PRIx16 "\n", fConfig.name, version, fSpecVersion + 1,
		caps, caps1, present, clock);

	uint32 capsBaseHz = ((caps >> 8) & 0xff) * 1000000;
	// Capabilities bits 17:16: max block length 512 << n (3 = reserved).
	uint32 blockCode = (caps >> 16) & 0x3;
	fMaxBlockSize = blockCode == 3 ? 512 : 512u << blockCode;
	if (fConfig.sdio) {
		SDIO_INFO("%s: SDIO host found (Wi-Fi slot%s): version %#" B_PRIx16
			", caps %#" B_PRIx32 "/%#" B_PRIx32 ", max block %" B_PRIu32
			", APMU SDH1 %#" B_PRIx32 " -> %#" B_PRIx32 ", WL_REG_ON GPIO%"
			B_PRId32 " (active %s), host wake GPIO%" B_PRId32 " (unused), "
			"%" B_PRIu32 "-bit, card interrupt polled every %" B_PRIu32
			" us\n", fConfig.name,
			fConfig.rv2Wifi ? (fConfig.boardName != NULL
				&& strstr(fConfig.boardName, "Jupiter") != NULL
					? ", Milk-V Jupiter defaults (untested)"
					: ", Orange Pi RV2 defaults") : "", version, caps,
			caps1, fMaxBlockSize, fConfig.clockRawBefore,
			fConfig.clockRawAfter, fConfig.regOnGpio,
			fConfig.regOnActiveHigh ? "high" : "low", fConfig.hostWakeGpio,
			fConfig.busWidth, fConfig.sdioPollUs);
	}
	K1_SUMMARY("%s: base clock %" B_PRIu32 " Hz (APMU %" B_PRIu32 " Hz raw %#"
		B_PRIx32 ", DT %" B_PRIu32 " Hz, caps %" B_PRIu32 " Hz); PIO, no "
		"DMA\n", fConfig.name, fConfig.baseHz, fConfig.ccuClockHz,
		fConfig.ccuRaw, fConfig.dtClockHz, capsBaseHz);

	// Everything U-Boot left, before any store.
	K1_INFO("%s: firmware state: host %#" B_PRIx32 " (0x28 word), clock %#"
		B_PRIx32 " (0x2c word), int %#" B_PRIx32 " en %#" B_PRIx32 " sig %#"
		B_PRIx32 ", hc2 %#" B_PRIx32 " (0x3c word); mode: %s reset, %s "
		"clock\n", fConfig.name, _Read32(kSdHostControl),
		_Read32(kSdClockControl), _Read32(kSdIntStatus),
		_Read32(kSdIntStatusEnable), _Read32(kSdIntSignalEnable),
		_Read32(kSdAutoCmdError),
		fConfig.fullReset ? "full (SRST_ALL + quirks)" : "CMD/DAT line",
		fConfig.keepFirmwareClock ? "firmware" : "settable");

	// Beacon M1d: DMA/transfer state U-Boot left (it selected ADMA2): a
	// transfer still active (present bits 8/9) or a live ADMA address would
	// point at a DMA master as the cause of the freezes.
	K1_INFO("%s: dma state: sdma %#" B_PRIx32 " blk %#" B_PRIx32 " mode/cmd %#"
		B_PRIx32 " present %#" B_PRIx32 " (xfer active w%d r%d) adma err %#"
		B_PRIx32 " adma addr %#" B_PRIx32 "%08" B_PRIx32 "\n", fConfig.name,
		_Read32(0x00), _Read32(kSdBlockSize), _Read32(kSdTransferMode),
		_Read32(kSdPresentState), (_Read32(kSdPresentState) >> 8) & 1,
		(_Read32(kSdPresentState) >> 9) & 1, _Read32(0x54), _Read32(0x5c),
		_Read32(0x58));

	// Step 1: no interrupt signals (polling only, PLIC source stays
	// masked anyway).
	_TraceWrite("step 1 signal enable off", kSdIntSignalEnable, 0);

	// Step 2: reset.
	if (fConfig.fullReset) {
		if (!_Reset(kSdResetAll, "step 2 ALL"))
			return B_IO_ERROR;
		_K1ResetQuirks();
	} else {
		// U-Boot initialised the controller and loaded our loader through
		// it; keep its set-up (vendor registers, pad/PHY, clock) and only
		// clear the command and data state machines.
		if (!_Reset(kSdResetCmd | kSdResetData, "step 2 CMD+DAT lines"))
			return B_IO_ERROR;
		if (fConfig.sdio) {
			// Beacon M3: the SDIO controller is in its power-on state
			// (U-Boot never used it; SRST_ALL is untested on the K1), but
			// it still needs the K1 PHY/pad/clock set-up.
			_K1ResetQuirks();
		}
	}
	_Heartbeat("step 2");

	// Step 3: latch the status bits we poll, clear stale ones.
	_TraceWrite("step 3 status enable", kSdIntStatusEnable, kSdIntPolled);
	_Heartbeat("step 3 status enable");
	_ClearStatus(kSdIntW1CMask, "step 3 clear status");

	// Step 4: largest data timeout (Linux SDHCI_QUIRK_BROKEN_TIMEOUT_VAL).
	K1_INFO("%s: step 4 timeout 0xe (0x2e via 32-bit 0x2c)\n", fConfig.name);
	_Write8(kSdTimeoutControl, 0x0e);

	// Step 5: host control: no DMA, 1 bit, normal speed. The card detect
	// is a GPIO (cd-gpios GPIO80, Linux BROKEN_CARD_DETECTION): if the
	// SDHCI sees no card, force "inserted" with the test level.
	present = _Read32(kSdPresentState);
	uint8 host = 0;
	if ((present & kSdPresentCardInserted) == 0) {
		host |= kSdHostCdTestLevel | kSdHostCdSignalSelect;
		fForcedCardDetect = true;
	}
	K1_INFO("%s: step 5 host control %#x -> %#x (0x28 via 32-bit)\n",
		fConfig.name, _Read8(kSdHostControl), host);
	_Write8(kSdHostControl, host);
	snooze(1000);
	present = _Read32(kSdPresentState);

	// Step 6: power.
	if (!_PowerOn()) {
		ERROR("%s: bus power did not stay on (present %#" B_PRIx32 ")\n",
			fConfig.name, present);
	}

	// Step 7: clock. Keep U-Boot's running SD clock here; the bus manager
	// asks for 400 kHz right before enumeration.
	clock = _Read16(kSdClockControl);
	fCurrentHz = _ClockHzFromRegister(clock);
	K1_INFO("%s: step 7 SD clock kept from firmware: ctrl %#x = %" B_PRIu32
		" kHz\n", fConfig.name, clock, fCurrentHz / 1000);
	if ((clock & kSdClockCardEnable) == 0) {
		K1_INFO("%s: firmware clock is off, setting 400 kHz\n", fConfig.name);
		status_t status = _SetClockHz(400000);
		if (status != B_OK)
			return status;
	}
	snooze(5000);

	K1_INFO("%s: card %s (present %#" B_PRIx32 "%s), bus power %s, %s slot,"
		" %" B_PRIu32 "-bit; init done\n", fConfig.name,
		(present & kSdPresentCardInserted) != 0 ? "detected" : "not seen",
		present, fForcedCardDetect ? ", detect forced: GPIO card detect"
			: "",
		(_Read8(kSdPowerControl) & kSdPowerOn) != 0 ? "on" : "OFF",
		fConfig.sdio ? "SDIO" : fConfig.sdSlot ? "SD" : "eMMC",
		fConfig.busWidth);
	fReady = true;
	return B_OK;
}


status_t
SdhciK1Host::InitDeferred(const SdhciK1Config& config)
{
	fConfig = config;
	return B_OK;
}


// #pragma mark - clock


status_t
SdhciK1Host::_SetClockHz(uint32 hz)
{
	uint32 base = fConfig.baseHz;
	if (fConfig.maxHz != 0)
		hz = std::min(hz, fConfig.maxHz);
	if (fConfig.maxKhzSetting != 0)
		hz = std::min(hz, fConfig.maxKhzSetting * 1000);

	if (fConfig.keepFirmwareClock && fCurrentHz != 0) {
		if (!fClockNoted) {
			K1_INFO("%s: clock request %" B_PRIu32 " kHz ignored, firmware "
				"clock %" B_PRIu32 " kHz kept (k1_firmware_clock)\n",
				fConfig.name, hz / 1000, fCurrentHz / 1000);
			fClockNoted = true;
		}
		return B_OK;
	}

	// Divider, never above the requested rate.
	uint32 divider;		// SDCLK = base / divider
	uint16 bits = 0;
	if (hz >= base) {
		divider = 1;
	} else if (fSpecVersion >= kSdSpec300) {
		// 10-bit divided clock mode: SDCLK = base / (2N), N = 1..1023.
		uint32 n = (base + 2 * hz - 1) / (2 * hz);
		if (n > 1023)
			n = 1023;
		divider = 2 * n;
		bits = ((n & 0xff) << 8) | (((n >> 8) & 0x3) << 6);
	} else {
		// 8-bit power-of-two divider, 2..256.
		uint32 d = 2;
		while (d < 256 && base / d > hz)
			d <<= 1;
		divider = d;
		bits = (d / 2) << 8;
	}
	uint32 newHz = base / divider;
	if (newHz == fCurrentHz)
		return B_OK;

	K1_INFO("%s: clock: %" B_PRIu32 " -> %" B_PRIu32 " kHz (asked %" B_PRIu32
		" kHz, base %" B_PRIu32 " kHz / %" B_PRIu32 "), ctrl was %#x\n",
		fConfig.name, fCurrentHz / 1000, newHz / 1000, hz / 1000, base / 1000,
		divider, _Read16(kSdClockControl));

	// Spec 3.2.3: card clock off, new divider with the internal clock on,
	// wait for stable, card clock on. 0x2c is written as a 32-bit word
	// (timeout byte kept, reset byte 0).
	uint16 clock = _Read16(kSdClockControl) & ~(uint16)kSdClockCardEnable;
	_Write16(kSdClockControl, clock);
	K1_INFO("%s: clock: card clock off (%#x)\n", fConfig.name,
		_Read16(kSdClockControl));

	clock = bits | kSdClockInternalEnable;
	_Write16(kSdClockControl, clock);
	bigtime_t start = system_time();
	bigtime_t deadline = start + 150000;
	while ((_Read16(kSdClockControl) & kSdClockInternalStable) == 0) {
		if (system_time() > deadline) {
			K1_INFO("%s: clock: internal clock NOT STABLE after 150 ms (ctrl "
				"%#x)\n", fConfig.name, _Read16(kSdClockControl));
			return B_TIMED_OUT;
		}
		spin(10);
	}
	K1_INFO("%s: clock: divider set, stable after %" B_PRId64 " us (%#x)\n",
		fConfig.name, system_time() - start, _Read16(kSdClockControl));

	if (fSpecVersion >= kSdSpec410) {
		clock |= kSdClockPllEnable;
		_Write16(kSdClockControl, clock);
		deadline = system_time() + 150000;
		while ((_Read16(kSdClockControl) & kSdClockInternalStable) == 0) {
			if (system_time() > deadline) {
				K1_INFO("%s: clock: PLL NOT STABLE\n", fConfig.name);
				return B_TIMED_OUT;
			}
			spin(10);
		}
	}

	clock |= kSdClockCardEnable;
	_Write16(kSdClockControl, clock);
	K1_INFO("%s: SD clock %" B_PRIu32 " kHz (ctrl %#x)\n", fConfig.name,
		newHz / 1000, _Read16(kSdClockControl));
	fCurrentHz = newHz;
	return B_OK;
}


status_t
SdhciK1Host::SetClock(uint32 kilohertz)
{
	MutexLocker locker(fLock);
	if (!fReady)
		return B_NO_INIT;
	return _SetClockHz(kilohertz * 1000);
}


// #pragma mark - waiting


status_t
SdhciK1Host::_WaitInt(uint32 mask, bigtime_t deadline, uint32& status)
{
	// Polling: spin briefly (most commands answer within microseconds),
	// then sleep in short steps.
	bigtime_t start = system_time();
	while (true) {
		status = _Read32(kSdIntStatus);
		if ((status & (mask | kSdIntError)) != 0)
			return B_OK;
		bigtime_t now = system_time();
		if (now > deadline)
			return B_TIMED_OUT;
		if (now - start < kSpinBeforeSleep)
			spin(2);
		else
			snooze(now - start < 2000 ? 20 : 200);
	}
}


status_t
SdhciK1Host::_WaitPresentClear(uint32 mask, bigtime_t timeout)
{
	bigtime_t start = system_time();
	bigtime_t deadline = start + timeout;
	while ((_Read32(kSdPresentState) & mask) != 0) {
		bigtime_t now = system_time();
		if (now > deadline)
			return B_TIMED_OUT;
		if (now - start < kSpinBeforeSleep)
			spin(2);
		else
			snooze(100);
	}
	return B_OK;
}


// #pragma mark - commands


SdhciK1Host::ReplyType
SdhciK1Host::_ReplyTypeFor(uint8_t command, uint32_t argument) const
{
	// Same mapping as Haiku's SdhciBus::ExecuteCommand() and Beacon dw_mmc.
	bool mmc = fCardType == CARD_TYPE_MMC
		|| fCardType == CARD_TYPE_MMC_EXTENDED_CAPACITY;

	switch (command) {
		case GO_IDLE_STATE:
			return kReplyNone;
		case SD_APP_CMD:
		case SD_ERASE_WR_BLK_START:
		case SD_ERASE_WR_BLK_END:
		case 13:	// SEND_STATUS
		case 16:	// SET_BLOCKLEN
			return kReplyR1;
		case SELECT_DESELECT_CARD:
			return (argument >> 16) == 0 ? kReplyNone : kReplyR1b;
		case SD_ERASE:
		case SD_STOP_TRANSMISSION:
			return kReplyR1b;
		case ALL_SEND_CID:
		case SEND_CSD:
			return kReplyR2;
		case MMC_SEND_OP_COND:
		case SD_SEND_OP_COND:
		case SD_IO_SEND_OP_COND:
			return kReplyR3;
		case SD_SET_BUS_WIDTH:	// also MMC_SWITCH
			return mmc ? kReplyR1b : kReplyR1;
		case SD_SEND_RELATIVE_ADDR:	// also MMC_SET_RELATIVE_ADDR
			return mmc ? kReplyR1 : kReplyR6;
		case SD_SEND_IF_COND:	// also MMC_SEND_EXT_CSD
			return mmc ? kReplyR1 : kReplyR7;
		case SD_READ_SINGLE_BLOCK:
		case SD_READ_MULTIPLE_BLOCKS:
		case SD_WRITE_SINGLE_BLOCK:
		case SD_WRITE_MULTIPLE_BLOCKS:
		case SD_IO_RW_DIRECT:
		case SD_IO_RW_EXTENDED:		// Beacon M3: R5 has the R1 shape
			return kReplyR1;
		default:
			return kReplyInvalid;
	}
}


void
SdhciK1Host::_RecoverFromError(uint32 status)
{
	// Spec 3.10.1: reset the CMD line on command errors, the DAT line on
	// data errors (and after any failed data command).
	uint8 mask = kSdResetCmd;
	if ((status & (kSdIntDataErrors | kSdIntTransferComplete)) != 0
		|| (_Read32(kSdPresentState) & kSdPresentDatInhibit) != 0)
		mask |= kSdResetData;
	_Reset(mask, NULL);
	_ClearStatus(kSdIntW1CMask);
}


void
SdhciK1Host::_DumpState(const char* why)
{
	if (fErrorReports <= 0)
		return;
	fErrorReports--;
	ERROR("%s: %s: int %#" B_PRIx32 " present %#" B_PRIx32 " host %#x "
		"power %#x clock %#x autocmd %#x\n", fConfig.name, why,
		_Read32(kSdIntStatus), _Read32(kSdPresentState),
		_Read8(kSdHostControl), _Read8(kSdPowerControl),
		_Read16(kSdClockControl), _Read16(kSdAutoCmdError));
}


status_t
SdhciK1Host::_ExecuteCommandLocked(uint8_t command, uint32_t argument,
	uint32_t* response, DataPhase* data)
{
	ReplyType reply = _ReplyTypeFor(command, argument);
	if (reply == kReplyInvalid) {
		ERROR("%s: unknown command %u\n", fConfig.name, command);
		return B_BAD_DATA;
	}

	uint16 cmdBits = 0;
	switch (reply) {
		case kReplyNone:
			cmdBits = kSdCmdRespNone;
			break;
		case kReplyR2:
			cmdBits = kSdCmdResp136 | kSdCmdCrc;
			break;
		case kReplyR3:
			cmdBits = kSdCmdResp48;
			break;
		case kReplyR1b:
			cmdBits = kSdCmdResp48Busy | kSdCmdCrc | kSdCmdIndex;
			break;
		default:
			cmdBits = kSdCmdResp48 | kSdCmdCrc | kSdCmdIndex;
			break;
	}

	// Beacon M3 (SDHCI spec 2.2.7): a CMD52 write to the CCCR I/O abort
	// register (fn0, 0x06) is an abort command, like CMD12.
	if (command == SD_IO_RW_DIRECT && (argument >> 31) != 0
		&& ((argument >> 28) & 0x7) == 0
		&& ((argument >> 9) & 0x1ffff) == kSdioCccrAbort)
		cmdBits |= kSdCmdTypeAbort;

	// Spec 3.7.1.1: wait for the CMD line, and for DAT if the command uses
	// it (data or busy), except for CMD12 which is the way out of a busy
	// data line.
	uint32 inhibit = kSdPresentCmdInhibit;
	if ((data != NULL || reply == kReplyR1b)
		&& command != SD_STOP_TRANSMISSION)
		inhibit |= kSdPresentDatInhibit;
	if (_WaitPresentClear(inhibit, 500000) != B_OK) {
		_DumpState("command/data line busy before command");
		_RecoverFromError(0);
		if (_WaitPresentClear(inhibit, 100000) != B_OK)
			return B_BUSY;
	}

	_ClearStatus(kSdIntW1CMask);

	uint16 mode = 0;
	if (data != NULL) {
		cmdBits |= kSdCmdData;
		// Block size and count in one 32-bit store (0x04/0x06). SDMA
		// boundary bits 14:12 stay 0 (no DMA).
		uint32 blockSize = data->blockSize != 0 ? data->blockSize : kBlockSize;
		_Write32(kSdBlockSize, (blockSize & kSdBlockSizeMask)
			| ((uint32)data->blockCount << 16));
		mode = kSdModeBlockCountEnable;
		if (!data->isWrite)
			mode |= kSdModeRead;
		if (command == SD_READ_MULTIPLE_BLOCKS
			|| command == SD_WRITE_MULTIPLE_BLOCKS)
			mode |= kSdModeMulti | kSdModeAutoCmd12;
		else if (command == SD_IO_RW_EXTENDED && data->blockCount > 1) {
			// Beacon M3: CMD53 block mode with a count; it ends by itself
			// (no CMD12, the bus manager aborts through CCCR on errors).
			mode |= kSdModeMulti;
		}
	}

	_Write32(kSdArgument, argument);
	// Transfer mode and command in one 32-bit write; the command half
	// starts the command.
	_Write32(kSdTransferMode, mode | ((uint32)((command << 8) | cmdBits)
		<< 16));

	uint32 status = 0;
	status_t result = _WaitInt(kSdIntCmdComplete, system_time() + 1000000,
		status);
	if (result != B_OK) {
		_DumpState("no command complete");
		result = B_TIMED_OUT;
	} else if ((status & kSdIntCmdTimeout) != 0)
		result = B_TIMED_OUT;
	else if ((status & kSdIntCmdCrc) != 0 && (cmdBits & kSdCmdCrc) != 0)
		result = B_BAD_VALUE;
	else if ((status & (kSdIntCmdEndBit | kSdIntCmdIndex)) != 0)
		result = B_IO_ERROR;
	else if ((status & kSdIntCmdComplete) == 0) {
		// Error summary without a command error: a data error already.
		result = B_IO_ERROR;
	}

	if (result == B_OK && response != NULL) {
		if (reply == kReplyR2) {
			// SDHCI keeps R[127:8] in RESPONSE bits 119:0, which is the
			// layout Haiku's SDCid/mmc_disk_csd expect.
			response[0] = _Read32(kSdResponse0);
			response[1] = _Read32(kSdResponse1);
			response[2] = _Read32(kSdResponse2);
			response[3] = _Read32(kSdResponse3);
		} else if (reply != kReplyNone)
			response[0] = _Read32(kSdResponse0);
	}

	if (fTraceCommands > 0) {
		fTraceCommands--;
		INFO("%s: cmd%u arg %#" B_PRIx32 " -> %s (int %#" B_PRIx32 ", resp0 %#"
			B_PRIx32 ")\n", fConfig.name, command, argument, strerror(result),
			status, _Read32(kSdResponse0));
	}

	if (result != B_OK) {
		_RecoverFromError(status);
		return result;
	}
	_ClearStatus(kSdIntCmdComplete);

	if (response != NULL)
		_NoteResponse(command, response);

	if (reply == kReplyR1b && data == NULL) {
		// Busy ends with transfer complete (spec 3.7.1.2), or the DAT line
		// is released.
		bigtime_t timeout = command == SD_ERASE ? 60000000 : 5000000;
		bigtime_t deadline = system_time() + timeout;
		while (true) {
			uint32 s = _Read32(kSdIntStatus);
			if ((s & kSdIntTransferComplete) != 0
				|| (_Read32(kSdPresentState) & kSdPresentDatInhibit) == 0)
				break;
			if ((s & kSdIntDataTimeout) != 0 || system_time() > deadline) {
				ERROR("%s: card still busy after cmd%u (int %#" B_PRIx32
					")\n", fConfig.name, command, s);
				_RecoverFromError(s);
				return B_TIMED_OUT;
			}
			snooze(50);
		}
		_ClearStatus(kSdIntTransferComplete);
	}

	return B_OK;
}


static uint32
csd_bits(const uint32_t* response, int hi, int lo)
{
	uint64 value = 0;
	for (int b = hi; b >= lo; b--)
		value = (value << 1) | ((response[b / 32] >> (b % 32)) & 1);
	return (uint32)value;
}


void
SdhciK1Host::_NoteResponse(uint8_t command, const uint32_t* response)
{
	// Bring-up trace: card name from the CID, size from the CSD. Both are in
	// SDHCI layout (R[127:8] in bits 119:0, so spec bit b is at b - 8).
	if (command == ALL_SEND_CID) {
		bool mmc = fCardType == CARD_TYPE_MMC
			|| fCardType == CARD_TYPE_MMC_EXTENDED_CAPACITY;
		// SD PNM = CID[103:64] (5 chars), MMC PNM = CID[103:56] (6 chars).
		int count = mmc ? 6 : 5;
		int top = 103 - 8;
		for (int i = 0; i < count; i++) {
			int bit = top - 8 * i - 7;		// lowest bit of this byte
			uint32 word = response[bit / 32];
			char c = (char)((word >> (bit % 32)) & 0xff);
			fCardName[i] = (c >= 0x20 && c < 0x7f) ? c : '?';
		}
		fCardName[count] = '\0';
		return;
	}

	if (command != SEND_CSD || fReportedCard)
		return;
	fReportedCard = true;

	#define CSD_BITS(hi, lo) csd_bits(response, (hi) - 8, (lo) - 8)

	uint32 structure = CSD_BITS(127, 126);
	uint64 bytes = 0;
	if (structure == 1 && fCardType != CARD_TYPE_MMC
		&& fCardType != CARD_TYPE_MMC_EXTENDED_CAPACITY) {
		uint64 cSize = CSD_BITS(69, 48);
		bytes = (cSize + 1) * 512 * 1024;
	} else {
		uint64 cSize = CSD_BITS(73, 62);
		uint32 mult = CSD_BITS(49, 47);
		uint32 readBlLen = CSD_BITS(83, 80);
		bytes = (cSize + 1) << (mult + 2 + readBlLen);
	}
	#undef CSD_BITS

	const char* type = "unknown";
	switch (fCardType) {
		case CARD_TYPE_MMC: type = "MMC"; break;
		case CARD_TYPE_MMC_EXTENDED_CAPACITY: type = "MMC (high capacity)";
			break;
		case CARD_TYPE_SD: type = "SDSC"; break;
		case CARD_TYPE_SDHC: type = "SDHC/SDXC"; break;
		case CARD_TYPE_UHS1: type = "UHS-I"; break;
		case CARD_TYPE_UHS2: type = "UHS-II"; break;
		case CARD_TYPE_SDIO: type = "SDIO"; break;
		default: break;
	}
	K1_INFO("%s: card type %s, name \"%s\", CSD v%" B_PRIu32 ", size %"
		B_PRIu64 " MiB\n", fConfig.name, type, fCardName, structure + 1,
		bytes / (1024 * 1024));
}


status_t
SdhciK1Host::ExecuteCommand(uint8_t command, uint32_t argument,
	uint32_t* response)
{
	MutexLocker locker(fLock);
	if (!fReady)
		return B_NO_INIT;
	return _ExecuteCommandLocked(command, argument, response, NULL);
}


// #pragma mark - data transfer


status_t
SdhciK1Host::_CopyToVecs(DataPhase& data, const uint8* from, size_t length)
{
	while (length > 0) {
		if (data.vecIndex >= data.vecCount) {
			ERROR("%s: I/O vectors shorter than the transfer\n",
				fConfig.name);
			return B_BAD_VALUE;
		}
		const generic_io_vec& vec = data.vecs[data.vecIndex];
		size_t chunk = std::min(length, (size_t)(vec.length - data.vecOffset));
		if (chunk > 0) {
			status_t status = vm_memcpy_to_physical(
				(phys_addr_t)(vec.base + data.vecOffset), from, chunk, false);
			if (status != B_OK)
				return status;
			from += chunk;
			length -= chunk;
			data.vecOffset += chunk;
		}
		if (data.vecOffset >= vec.length) {
			data.vecIndex++;
			data.vecOffset = 0;
		}
	}
	return B_OK;
}


status_t
SdhciK1Host::_CopyFromVecs(DataPhase& data, uint8* to, size_t length)
{
	while (length > 0) {
		if (data.vecIndex >= data.vecCount) {
			ERROR("%s: I/O vectors shorter than the transfer\n",
				fConfig.name);
			return B_BAD_VALUE;
		}
		const generic_io_vec& vec = data.vecs[data.vecIndex];
		size_t chunk = std::min(length, (size_t)(vec.length - data.vecOffset));
		if (chunk > 0) {
			status_t status = vm_memcpy_from_physical(to,
				(phys_addr_t)(vec.base + data.vecOffset), chunk, false);
			if (status != B_OK)
				return status;
			to += chunk;
			length -= chunk;
			data.vecOffset += chunk;
		}
		if (data.vecOffset >= vec.length) {
			data.vecIndex++;
			data.vecOffset = 0;
		}
	}
	return B_OK;
}


static status_t
data_error_to_status(uint32 status)
{
	if ((status & kSdIntDataTimeout) != 0)
		return B_TIMED_OUT;
	return B_IO_ERROR;
}


status_t
SdhciK1Host::_TransferPio(DataPhase& data, bigtime_t deadline)
{
	// Spec 3.7.2.1 (transfer without DMA): per block, wait for buffer
	// read/write ready, clear it, move one block through the buffer data
	// port; then wait for transfer complete (after auto CMD12 for
	// multi-block transfers).
	const uint32 ready = data.isWrite ? kSdIntBufferWriteReady
		: kSdIntBufferReadReady;
	// Beacon M3: SDIO blocks can be any size (byte mode 1..512, block mode
	// up to the max block length); the data port is read/written in whole
	// 32-bit words, the tail bytes of the last word are ignored/zero.
	const uint32 blockSize = data.blockSize != 0 ? data.blockSize : kBlockSize;
	const uint32 words = (blockSize + 3) / 4;
	uint8* bounce = (uint8*)fBounce;
	if (words > B_COUNT_OF(fBounce))
		return B_BAD_VALUE;

	for (uint32 block = 0; block < data.blockCount; block++) {
		uint32 status = 0;
		if (_WaitInt(ready, deadline, status) != B_OK) {
			ERROR("%s: buffer %s timeout at block %" B_PRIu32 " of %" B_PRIu32
				" (int %#" B_PRIx32 ", present %#" B_PRIx32 ")\n",
				fConfig.name, data.isWrite ? "write" : "read", block,
				data.blockCount, status, _Read32(kSdPresentState));
			return B_TIMED_OUT;
		}
		if ((status & kSdIntAllErrors) != 0) {
			ERROR("%s: data error at block %" B_PRIu32 " of %" B_PRIu32
				", int %#" B_PRIx32 "\n", fConfig.name, block,
				data.blockCount, status);
			return data_error_to_status(status);
		}
		_ClearStatus(ready);

		if (data.isWrite) {
			if (data.buffer != NULL) {
				if ((blockSize & 3) != 0)
					fBounce[words - 1] = 0;
				memcpy(bounce, data.buffer + (size_t)block * blockSize,
					blockSize);
			} else {
				status_t error = _CopyFromVecs(data, bounce, kBlockSize);
				if (error != B_OK)
					return error;
			}
			io_barrier_before_write();
			for (uint32 i = 0; i < words; i++)
				*(volatile uint32*)(fRegs + kSdBufferData) = fBounce[i];
		} else {
			for (uint32 i = 0; i < words; i++)
				fBounce[i] = *(volatile uint32*)(fRegs + kSdBufferData);
			io_barrier_after_read();
			if (data.buffer != NULL) {
				memcpy(data.buffer + (size_t)block * blockSize, bounce,
					blockSize);
			} else {
				status_t error = _CopyToVecs(data, bounce, kBlockSize);
				if (error != B_OK)
					return error;
			}
		}
	}

	uint32 status = 0;
	if (_WaitInt(kSdIntTransferComplete, deadline, status) != B_OK) {
		ERROR("%s: no transfer complete (int %#" B_PRIx32 ", present %#"
			B_PRIx32 ")\n", fConfig.name, status, _Read32(kSdPresentState));
		return B_TIMED_OUT;
	}
	if ((status & kSdIntAllErrors) != 0) {
		ERROR("%s: data error at end, int %#" B_PRIx32 " autocmd %#x\n",
			fConfig.name, status, _Read16(kSdAutoCmdError));
		return data_error_to_status(status);
	}
	_ClearStatus(kSdIntTransferComplete);
	return B_OK;
}


status_t
SdhciK1Host::DoIO(uint8_t command, IOOperation* operation,
	bool offsetAsSectors)
{
	MutexLocker locker(fLock);
	if (!fReady)
		return B_NO_INIT;

	off_t offset = operation->Offset();
	generic_size_t length = operation->Length();
	bool isWrite = operation->IsWrite();

	if (offset < 0 || offset % kBlockSize != 0 || length == 0
		|| length % kBlockSize != 0) {
		ERROR("%s: bad I/O %s %" B_PRIuGENADDR " bytes at %" B_PRIdOFF "\n",
			fConfig.name, isWrite ? "write" : "read", length, offset);
		return B_BAD_VALUE;
	}

	if (fTraceIo > 0) {
		fTraceIo--;
		K1_INFO("%s: %s %" B_PRIuGENADDR " bytes at %" B_PRIdOFF " (cmd%u, %"
			B_PRIu32 " vecs)\n", fConfig.name, isWrite ? "write" : "read",
			length, offset, command, (uint32)operation->VecCount());
	}

	DataPhase data;
	data.isWrite = isWrite;
	data.vecs = operation->Vecs();
	data.vecCount = operation->VecCount();
	data.vecIndex = 0;
	data.vecOffset = 0;
	data.blockSize = kBlockSize;
	data.buffer = NULL;

	uint64 block = (uint64)offset / kBlockSize;
	uint64 blocksLeft = length / kBlockSize;
	while (blocksLeft > 0) {
		uint32 count = (uint32)std::min(blocksLeft,
			(uint64)kMaxBlocksPerCommand);
		uint8_t cmd = command;
		// Single-block commands move one block each.
		if (command == SD_READ_SINGLE_BLOCK
			|| command == SD_WRITE_SINGLE_BLOCK)
			count = 1;
		else if (count == 1) {
			cmd = isWrite ? SD_WRITE_SINGLE_BLOCK : SD_READ_SINGLE_BLOCK;
		}
		data.blockCount = count;

		uint64 address = offsetAsSectors ? block : block * kBlockSize;
		if (address > 0xffffffffULL) {
			ERROR("%s: I/O address %#" B_PRIx64 " out of range\n",
				fConfig.name, address);
			return B_BAD_VALUE;
		}

		// Generous deadline: 10x the wire time plus 2 s.
		uint64 hz = fCurrentHz != 0 ? fCurrentHz : 400000;
		bigtime_t wireTime = (bigtime_t)((uint64)count * kBlockSize * 8
			* 1000000 / (hz * fBusWidth));
		bigtime_t deadline = system_time() + 2000000 + wireTime * 10;

		uint32 response = 0;
		status_t status = _ExecuteCommandLocked(cmd, (uint32)address,
			&response, &data);
		if (status == B_OK)
			status = _TransferPio(data, deadline);
		if (status != B_OK) {
			uint32 intStatus = _Read32(kSdIntStatus);
			_DumpState("data transfer failed");
			_RecoverFromError(intStatus | kSdIntTransferComplete);
			if (cmd == SD_READ_MULTIPLE_BLOCKS
				|| cmd == SD_WRITE_MULTIPLE_BLOCKS) {
				uint32 stopResponse = 0;
				_ExecuteCommandLocked(SD_STOP_TRANSMISSION, 0, &stopResponse,
					NULL);
			}
			return status;
		}

		if (isWrite) {
			// Wait for the card to finish programming (DAT0 busy).
			if (_WaitPresentClear(kSdPresentDatInhibit, 5000000) != B_OK) {
				ERROR("%s: card still busy after write\n", fConfig.name);
				return B_TIMED_OUT;
			}
		}

		block += count;
		blocksLeft -= count;
	}

	return B_OK;
}


// #pragma mark - bus control


void
SdhciK1Host::SetScanSemaphore(sem_id semaphore)
{
	fScanSemaphore = semaphore;
	if (fConfig.sdio) {
		// Beacon M3: probe in a thread. This hook runs inside the MMC bus
		// constructor, i.e. inside the device manager's probe, and a chip
		// that does not answer would hold the boot up for seconds. The bus
		// worker waits for the scan semaphore, released when we are done.
		fSdioStartThread = spawn_kernel_thread(_SdioStartThread,
			"sdhci_k1 sdio start", B_NORMAL_PRIORITY, this);
		if (fSdioStartThread >= 0 && resume_thread(fSdioStartThread) == B_OK)
			return;
		fSdioStartThread = -1;
		_SdioStart();
	}
	// Card detect is a GPIO we do not read yet: always scan once. The bus
	// manager's CMD0/CMD8/ACMD41 sequence finds out whether a card is there.
	release_sem(fScanSemaphore);
}


status_t
SdhciK1Host::_SdioStartThread(void* data)
{
	SdhciK1Host* host = (SdhciK1Host*)data;
	host->_SdioStart();
	release_sem(host->fScanSemaphore);
	return B_OK;
}


void
SdhciK1Host::_SdioStart()
{
	// Clock, pins, controller init, then the Wi-Fi power-up and probe. If
	// anything fails the hooks answer B_NO_INIT and the bus finds no card.
	SdhciK1Config config = fConfig;
	sdhci_k1_sdio_board_bring_up(config);
	status_t status = Init(config);
	if (status != B_OK) {
		SDIO_INFO("%s: controller init FAILED: %s; Wi-Fi slot left alone\n",
			config.name, strerror(status));
		return;
	}
	_SdioProbe();
}


void
SdhciK1Host::_SdioProbe()
{
	{
		// See whether the Wi-Fi chip answers CMD5 before the bus manager
		// scans (it tries CMD5 only 3 times, 10 ms apart). If it does not,
		// power-cycle it once with a long off time and retry.
		MutexLocker locker(fLock);
		// The card clock runs (400 kHz, OP_EXT forced clock): power the
		// Wi-Fi module up through WL_REG_ON.
		_SdioPowerSequence("init", kSdioRegOnLowTime);
		bool found = _ProbeSdio(25, 20000);
		if (!found && fConfig.regOnGpio >= 0) {
			_SdioPowerSequence("no answer to CMD5", kSdioRecoveryLowTime);
			found = _ProbeSdio(25, 20000);
		}
		if (!found) {
			// Untested on the K1: whether host control 2's 1.8 V bit matters
			// for this controller. Try the other setting once, then keep
			// whichever worked (or the Linux default if neither did).
			_SetSignal18(!fConfig.signal18, "no answer to CMD5");
			found = _ProbeSdio(10, 20000);
			if (found)
				fConfig.signal18 = !fConfig.signal18;
			else
				_SetSignal18(fConfig.signal18, "neither setting worked");
		}
	}
}


void
SdhciK1Host::SetBusWidth(int width)
{
	MutexLocker locker(fLock);
	if (!fReady)
		return;
	uint8 host = _Read8(kSdHostControl) & ~(uint8)(kSdHost4Bit | kSdHost8Bit);
	switch (width) {
		case 1:
			break;
		case 4:
			host |= kSdHost4Bit;
			break;
		case 8:
			host |= kSdHost8Bit;
			break;
		default:
			ERROR("%s: bad bus width %d\n", fConfig.name, width);
			return;
	}
	if ((uint32)width > fConfig.busWidth) {
		ERROR("%s: bus width %d asked, slot is %" B_PRIu32 "-bit\n",
			fConfig.name, width, fConfig.busWidth);
	}
	_Write8(kSdHostControl, host);
	if ((uint32)width != fBusWidth)
		K1_INFO("%s: bus width %d\n", fConfig.name, width);
	fBusWidth = width;
}


void
SdhciK1Host::SetCardType(card_type type)
{
	MutexLocker locker(fLock);
	fCardType = type;
}


void
SdhciK1Host::TerminateBus()
{
	// Leave power and clock as they are: the firmware supply stays on, and
	// a K1 board may reboot into U-Boot, which expects a working slot.
	if (!fReady)
		return;
	_Write32(kSdIntSignalEnable, 0);
}


// #pragma mark - SDIO (Beacon M3)


void
SdhciK1Host::_SdioPowerSequence(const char* why, bigtime_t offTime)
{
	// Linux pwrseq (ky,wlan-pwrseq / mmc-pwrseq-simple) + mmc_power_up():
	// WL_REG_ON low, then high with the card clock running, then wait for
	// the chip's SDIO core. The module supply (VBAT, VDDIO = DCDC3 1.8 V)
	// is always on on the RV2. 32 kHz LPO: provided on the board (the
	// vendor DT configures no 32k_out pad).
	if (fConfig.regOnGpio < 0)
		return;
	uint32 gpio = (uint32)fConfig.regOnGpio;
	bool on = fConfig.regOnActiveHigh;

	// Beacon M9: boards with a separate module power enable (Milk-V Jupiter
	// rf-pwrseq GPIO67; Orange Pi RV2 GPIO116 since 12-11) switch it on first
	// and leave it on.
	if (fConfig.wifiPowerGpio >= 0) {
		uint32 power = (uint32)fConfig.wifiPowerGpio;
		k1_gpio_log(power, "Wi-Fi power, before");
		if (fConfig.setupPins)
			k1_pad_set(power, fConfig.wifiPowerPadValue, "Wi-Fi power as GPIO");
		if (!k1_gpio_set_output(power, true)) {
			SDIO_INFO("%s: Wi-Fi power GPIO%" B_PRIu32 " did not become an "
				"output\n", fConfig.name, power);
		}
		snooze(10000);
		k1_gpio_log(power, "Wi-Fi power, after");
	}

	SDIO_INFO("%s: power sequence (%s): WL_REG_ON GPIO%" B_PRIu32 " %s for %"
		B_PRId64 " ms, then %s, then %" B_PRId64 " ms\n", fConfig.name, why,
		gpio, on ? "LOW" : "HIGH", offTime / 1000, on ? "HIGH" : "LOW",
		kSdioReadyDelay / 1000);
	k1_gpio_log(gpio, "WL_REG_ON, before");
	if (fConfig.setupPins)
		k1_pad_set(gpio, fConfig.regOnPadValue, "WL_REG_ON as GPIO");

	if (!k1_gpio_set_output(gpio, !on))
		SDIO_INFO("%s: GPIO%" B_PRIu32 " did not become an output\n",
			fConfig.name, gpio);
	snooze(offTime);
	k1_gpio_set_output(gpio, on);
	snooze(kSdioReadyDelay);

	k1_gpio_log(gpio, "WL_REG_ON, after power sequence");
	if (fConfig.hostWakeGpio >= 0)
		k1_gpio_log((uint32)fConfig.hostWakeGpio, "WL_HOST_WAKE (unused)");
}


void
SdhciK1Host::_SetSignal18(bool enable, const char* why)
{
	// Spec 3.6.1: change the signalling bit with the SD clock stopped.
	uint16 clock = _Read16(kSdClockControl);
	_Write16(kSdClockControl, clock & ~(uint16)kSdClockCardEnable);
	uint16 host2 = _Read16(kSdHostControl2);
	host2 = enable ? (host2 | kSdHost2Signal180)
		: (host2 & ~(uint16)kSdHost2Signal180);
	_Write16(kSdHostControl2, host2);
	snooze(5000);
	_Write16(kSdClockControl, clock);
	SDIO_INFO("%s: host control 2 1.8 V signalling %s (%s): hc2 %#x\n",
		fConfig.name, enable ? "on" : "off", why, _Read16(kSdHostControl2));
}


bool
SdhciK1Host::_ProbeSdio(int tries, bigtime_t gap)
{
	// Linux mmc_rescan_try_freq() order, as in Beacon dw_mmc: CMD52 I/O
	// reset (no answer from an unselected card is normal), CMD0, CMD8,
	// then CMD5 with argument 0 until the card answers. Lock held.
	if (fCurrentHz == 0 || fCurrentHz > 400000)
		_SetClockHz(400000);

	uint32_t response[4] = {};
	_ExecuteCommandLocked(SD_IO_RW_DIRECT, (1u << 31) | (kSdioCccrAbort << 9)
		| kSdioAbortRes, response, NULL);
	_ExecuteCommandLocked(GO_IDLE_STATE, 0, NULL, NULL);
	snooze(2000);
	_ExecuteCommandLocked(SD_SEND_IF_COND, 0x1aa, response, NULL);

	status_t status = B_ERROR;
	for (int i = 0; i < tries; i++) {
		status = _ExecuteCommandLocked(SD_IO_SEND_OP_COND, 0, response, NULL);
		if (status == B_OK) {
			uint32 ocr = response[0];
			SDIO_INFO("%s: CMD5 OCR %#" B_PRIx32 " (try %d): %" B_PRIu32
				" I/O function(s), memory %s, voltage window %#" B_PRIx32 "\n",
				fConfig.name, ocr, i + 1, (ocr >> 28) & 7,
				(ocr & (1u << 27)) != 0 ? "present" : "absent",
				ocr & 0xffffff);
			// Leave the card idle for the bus manager's own CMD0/CMD5.
			return true;
		}
		if (i + 1 < tries)
			snooze(gap);
	}
	SDIO_INFO("%s: no answer to CMD5 after %d tries (%s; int %#" B_PRIx32
		", present %#" B_PRIx32 ")\n", fConfig.name, tries, strerror(status),
		_Read32(kSdIntStatus), _Read32(kSdPresentState));
	return false;
}


status_t
SdhciK1Host::ExecuteBufferCommand(uint8_t command, uint32_t argument,
	uint32_t* response, const mmc_buffer_transfer* transfer)
{
	if (transfer == NULL || transfer->buffer == NULL
		|| transfer->block_size == 0 || transfer->block_size > fMaxBlockSize
		|| transfer->block_size > sizeof(fBounce)
		|| transfer->block_count == 0 || transfer->block_count > 511) {
		return B_BAD_VALUE;
	}

	MutexLocker locker(fLock);
	if (!fReady)
		return B_NO_INIT;

	DataPhase data;
	data.isWrite = transfer->is_write;
	data.vecs = NULL;
	data.vecCount = 0;
	data.vecIndex = 0;
	data.vecOffset = 0;
	data.blockCount = transfer->block_count;
	data.blockSize = transfer->block_size;
	data.buffer = (uint8*)transfer->buffer;

	size_t length = (size_t)transfer->block_size * transfer->block_count;
	if (fTraceIo > 0) {
		fTraceIo--;
		SDIO_INFO("%s: cmd%u arg %#" B_PRIx32 " %s %" B_PRIuSIZE " bytes (%"
			B_PRIu32 " x %" B_PRIu32 ")\n", fConfig.name, command, argument,
			data.isWrite ? "write" : "read", length, transfer->block_count,
			transfer->block_size);
	}

	uint64 hz = fCurrentHz != 0 ? fCurrentHz : 400000;
	bigtime_t wireTime = (bigtime_t)((uint64)length * 8 * 1000000
		/ (hz * fBusWidth));
	bigtime_t deadline = system_time() + 1000000 + wireTime * 10;

	uint32_t localResponse = 0;
	status_t status = _ExecuteCommandLocked(command, argument,
		response != NULL ? response : &localResponse, &data);
	if (status == B_OK)
		status = _TransferPio(data, deadline);
	if (status != B_OK) {
		// No CMD12 for SDIO: the bus manager aborts through CCCR ABORT.
		uint32 intStatus = _Read32(kSdIntStatus);
		_DumpState("SDIO data transfer failed");
		_RecoverFromError(intStatus | kSdIntTransferComplete);
		return status;
	}

	if (data.isWrite
		&& _WaitPresentClear(kSdPresentDatInhibit, 1000000) != B_OK) {
		ERROR("%s: card still busy after cmd%u write\n", fConfig.name,
			command);
		return B_TIMED_OUT;
	}
	return B_OK;
}


void
SdhciK1Host::_SetCardIntEnable(bool enable)
{
	// Status enable is only ever written whole (no read-modify-write), so
	// the poll thread and the command path cannot undo each other.
	_Write32(kSdIntStatusEnable, kSdIntPolled
		| (enable ? (uint32)kSdIntCardInt : 0));
}


void
SdhciK1Host::SetSdioIrqSemaphore(sem_id semaphore)
{
	fSdioIrqSemaphore = semaphore;
	if (!fReady)
		return;
	if (semaphore < 0) {
		atomic_set(&fSdioIrqEnabled, 0);
		_SetCardIntEnable(false);
		return;
	}
	if (fSdioPollThread < 0) {
		// Polling first (as on the VF2 Lite and as allowed for M3): the
		// SDHCI signal enable and PLIC 100 stay off. The bus manager also
		// polls CCCR INT_PENDING itself after 100 ms of silence.
		fSdioQuit = false;
		fSdioPollThread = spawn_kernel_thread(_SdioPollThread,
			"sdhci_k1 sdio irq poll", B_URGENT_DISPLAY_PRIORITY, this);
		if (fSdioPollThread >= 0)
			resume_thread(fSdioPollThread);
		SDIO_INFO("%s: card interrupt: polling SDHCI status bit 8 every %"
			B_PRIu32 " us (thread %" B_PRId32 ")\n", fConfig.name,
			fConfig.sdioPollUs, fSdioPollThread);
	}
}


void
SdhciK1Host::EnableSdioIrq(bool enable)
{
	static int32 sTrace = 8;
	if (atomic_add(&sTrace, -1) > 0) {
		SDIO_INFO("%s: card interrupt %s (%" B_PRId32 " seen so far)\n",
			fConfig.name, enable ? "armed" : "masked",
			atomic_get(&fSdioIrqCount));
	}
	atomic_set(&fSdioIrqEnabled, enable ? 1 : 0);
	if (fReady)
		_SetCardIntEnable(enable);
}


status_t
SdhciK1Host::_SdioPollThread(void* data)
{
	((SdhciK1Host*)data)->_SdioPollLoop();
	return B_OK;
}


void
SdhciK1Host::_SdioPollLoop()
{
	while (!fSdioQuit) {
		if (atomic_get(&fSdioIrqEnabled) == 0 || fSdioIrqSemaphore < 0) {
			snooze(5000);
			continue;
		}
		if ((_Read32(kSdIntStatus) & kSdIntCardInt) != 0
			&& atomic_test_and_set(&fSdioIrqEnabled, 0, 1) == 1) {
			// Same contract as an interrupt handler: mask, then wake the bus
			// manager's SDIO thread, which re-arms after the handlers ran.
			_SetCardIntEnable(false);
			if (atomic_add(&fSdioIrqCount, 1) < 3) {
				SDIO_INFO("%s: card interrupt seen (poll)\n", fConfig.name);
			}
			release_sem_etc(fSdioIrqSemaphore, 1, 0);
		}
		snooze(fConfig.sdioPollUs);
	}
}


status_t
SdhciK1Host::PowerCycle()
{
	// Beacon: revive a Wi-Fi chip that stopped answering (all commands time
	// out): WL_REG_ON off/on, controller CMD/DAT reset, back to 400 kHz and
	// 1-bit so the bus manager can enumerate it again.
	if (!fConfig.sdio || fConfig.regOnGpio < 0)
		return B_NOT_SUPPORTED;

	MutexLocker locker(fLock);
	if (!fReady)
		return B_NO_INIT;
	SDIO_INFO("%s: power cycle requested (int %#" B_PRIx32 " present %#"
		B_PRIx32 " host %#x clock %#x)\n", fConfig.name,
		_Read32(kSdIntStatus), _Read32(kSdPresentState),
		_Read8(kSdHostControl), _Read16(kSdClockControl));
	if (fTraceCommands < 24)
		fTraceCommands = 24;

	atomic_set(&fSdioIrqEnabled, 0);
	_SetCardIntEnable(false);

	uint8 host = _Read8(kSdHostControl)
		& ~(uint8)(kSdHost4Bit | kSdHost8Bit | kSdHostHighSpeed);
	_Write8(kSdHostControl, host);
	fBusWidth = 1;
	_SetClockHz(400000);

	_SdioPowerSequence("recovery", kSdioRecoveryLowTime);
	if (!_Reset(kSdResetCmd | kSdResetData, "power cycle CMD+DAT lines"))
		return B_IO_ERROR;
	_ClearStatus(kSdIntW1CMask);
	return B_OK;
}
