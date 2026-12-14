/*
 * SPDX-License-Identifier: ISC
 *
 * SpacemiT K1 (Ky X1) Ethernet MAC driver for Beacon.
 *
 * Based on OpenBSD sys/arch/riscv64/dev/if_smte.c, v1.2 (ISC licence,
 * full notice in K1Emac.h):
 *   Copyright (c) 2017 Patrick Wildt <patrick@blueri.se>
 *   Copyright (c) 2026 Mark Kettenis <kettenis@openbsd.org>
 * Taken from there: the init sequence (smte_init: AXI master id bit,
 * RGMII delay line in 15.6 ps steps, address filter, FIFO thresholds,
 * frame/jabber sizes, RX interrupt mitigation 64 frames / 600*312, DMA
 * soft reset and configuration), TX/RX start (smte_up), MDIO access
 * (smte_mii_readreg/writereg), link adjustment (smte_mii_statchg),
 * interrupt handling and descriptor processing (smte_intr, smte_rx_proc,
 * smte_tx_proc, smte_encap: END_RING, OWN hand-over, FCS stripping, error
 * bits). Linux k1_emac.c (GPL-2.0) does the same; it was only read to
 * cross-check facts, nothing was copied from it.
 *
 * Beacon/Haiku parts (Copyright 2026, The Beacon Project, MIT licence):
 * device manager + net_buffer interface, explicit APMU clock/reset/
 * interface-select handling for firmware that removed the device (vendor
 * U-Boot), the vendor DT mapping (tx-phase/rx-phase codes), the PHY reset
 * pulse, descriptor rings and buffers in one non-cacheable (Svpbmt NC)
 * area below 2 GiB because K1 DMA does not snoop the caches, a watchdog
 * thread for link polling and TX stall recovery, and "K1: eth:" traces.
 */


#include "K1Emac.h"

#include <new>
#include <stdio.h>
#include <string.h>

#include <net/if_media.h>

#include <arch/riscv64/arch_memory_attr.h>
#include <kernel.h>
#include <net_buffer.h>
#include <util/AutoLock.h>


// Beacon M9: bring-up traces only with "verbose on" in
// ~/config/settings/kernel/drivers/k1_emac; SUMMARY and ERROR lines always.
extern "C" bool k1_emac_verbose(void);
#define SUMMARY(x...)	dprintf("K1: eth: " x)
#define INFO(x...)	do { if (k1_emac_verbose()) dprintf("K1: eth: " x); } while (false)
#define ERROR(x...)	dprintf("K1: eth: ERROR: " x)


// Ring geometry. The whole DMA area is mapped non-cacheable on the K1, so
// descriptors may be packed (16 bytes each, as if_smte.c does).
static const uint32 kTxCount = 64;
static const uint32 kRxCount = 128;
static const uint32 kBufferSlot = 2048;		// per packet buffer
static const uint32 kRxBufferSize = 1536;	// EMAC_DEFAULT_BUFSIZE
static const uint32 kFrameSize = 1518;		// if_smte.c: ETHER_MAX_LEN
static const uint32 kJabberSize = 1536;		// if_smte.c: ETHER_MAX_DIX_LEN
static const uint32 kMaxFrameSize = 1514;	// what the stack may send
static const uint32 kFcsLength = 4;
static const uint32 kLogPackets = 8;
static const uint32 kLogErrors = 16;
static const bigtime_t kWaitTimeout = 100000;	// poll fallback, 100 ms
static const uint32 kStatsTicks = 60;
static const uint32 kTxStallTicks = 3;
static const bigtime_t kRestartBackoff = 5000000;

// if_smte.c smte_up(): TX/RX done, RX missed frame (to refill the ring);
// Beacon adds RX descriptor unavailable (re-arms the RX DMA).
static const uint32 kDmaIrqEnable = kDmaIrqTxDone | kDmaIrqRxDone
	| kDmaIrqRxMissed | kDmaIrqRxDescUnavail;

// K1 GPIO register layout (Linux gpio-spacemit-k1.c, GPL-2.0 OR MIT), as
// in Beacon's dwc3_k1
enum {
	kGpioPlr = 0x00,
	kGpioPdr = 0x0c,
	kGpioPsr = 0x18,
	kGpioPcr = 0x24,
	kGpioSdr = 0x54,
};
static const uint32 kGpioBankOffsets[4] = { 0x0, 0x4, 0x8, 0x100 };


static inline void
io_fence()
{
	asm volatile("fence iorw, iorw" ::: "memory");
}


static void
format_mac(char* out, size_t size, const uint8* mac)
{
	snprintf(out, size, "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1],
		mac[2], mac[3], mac[4], mac[5]);
}


static bool
mac_is_usable(const uint8* mac)
{
	bool allZero = true;
	bool allOnes = true;
	for (int i = 0; i < 6; i++) {
		if (mac[i] != 0)
			allZero = false;
		if (mac[i] != 0xff)
			allOnes = false;
	}
	return !allZero && !allOnes && (mac[0] & 1) == 0;
}


K1EmacDevice::K1EmacDevice()
	:
	fRegsArea(-1),
	fRegs(NULL),
	fApmuArea(-1),
	fApmu(NULL),
	fGpioArea(-1),
	fGpio(NULL),
	fPinctrlArea(-1),
	fPinctrl(NULL),
	fDmaArea(-1),
	fDmaBase(NULL),
	fDmaPhys(0),
	fDmaSize(0),
	fDmaUncached(false),
	fDmaNonCoherent(false),
	fApmuCtrlAtEntry(0),
	fApmuDlineAtEntry(0),
	fClockEnabledByUs(false),
	fResetReleased(false),
	fPhyAddress(-1),
	fPhyId(0),
	fPhyKind(kPhyGeneric),
	fLinkUp(false),
	fLinkSpeed(0),
	fLinkFullDuplex(false),
	fLinkStateSem(-1),
	fLinkPolls(0),
	fRxSem(-1),
	fRxNext(0),
	fRxStalled(false),
	fTxSem(-1),
	fTxNext(0),
	fTxDirty(0),
	fInterruptInstalled(false),
	fOpenCount(0),
	fStarted(false),
	fNonblocking(false),
	fPromiscuous(false),
	fClosing(false),
	fRxPackets(0),
	fTxPackets(0),
	fRxErrors(0),
	fTxErrors(0),
	fIrqCount(0),
	fRxIrqs(0),
	fTxIrqs(0),
	fRxUnavail(0),
	fDmaStoppedIrqs(0),
	fSpuriousIrqs(0),
	fMissedFrames(0),
	fPollWarned(false),
	fWatchdog(-1),
	fWatchdogQuit(false),
	fTxStallIndex(0),
	fTxStallTicks(0),
	fStalls(0),
	fRestarts(0),
	fLastRxPackets(0),
	fLastTxPackets(0),
	fLastRestart(0)
{
	memset(&fConfig, 0, sizeof(fConfig));
	memset(fMac, 0, sizeof(fMac));
	mutex_init(&fPhyLock, "k1_emac phy");
	mutex_init(&fRxLock, "k1_emac rx");
	mutex_init(&fTxLock, "k1_emac tx");
}


K1EmacDevice::~K1EmacDevice()
{
	// No thread may touch the rings, then the controller is stopped and
	// held in reset, and only then is the DMA memory freed.
	if (fWatchdog >= 0) {
		fWatchdogQuit = true;
		status_t result;
		wait_for_thread(fWatchdog, &result);
		fWatchdog = -1;
	}
	if (fStarted) {
		MutexLocker _(fPhyLock);
		MutexLocker rx(fRxLock);
		MutexLocker tx(fTxLock);
		_Stop();
	}
	if (fInterruptInstalled) {
		if (fRegs != NULL && fResetReleased)
			_Write(kDmaInterruptEnable, 0);
		remove_io_interrupt_handler(fConfig.irq, _InterruptHandler, this);
		fInterruptInstalled = false;
	}
	_PowerDown(fDmaArea >= 0 ? "uninit" : "attach failed");
	if (fRxSem >= 0)
		delete_sem(fRxSem);
	if (fTxSem >= 0)
		delete_sem(fTxSem);

	area_id areas[] = { fDmaArea, fRegsArea, fApmuArea, fGpioArea,
		fPinctrlArea };
	for (size_t i = 0; i < sizeof(areas) / sizeof(areas[0]); i++) {
		if (areas[i] >= 0)
			delete_area(areas[i]);
	}

	mutex_destroy(&fPhyLock);
	mutex_destroy(&fRxLock);
	mutex_destroy(&fTxLock);
}


// #pragma mark - APMU clock/reset, delay line, PHY reset GPIO


static area_id
map_block(const char* name, phys_addr_t address, size_t size,
	volatile uint32*& regs)
{
	void* virt = NULL;
	area_id area = map_physical_memory(name, address, size,
		B_ANY_KERNEL_ADDRESS, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, &virt);
	regs = area >= 0 ? (volatile uint32*)virt : NULL;
	return area;
}


status_t
K1EmacDevice::_MapBlocks()
{
	volatile uint32* apmuPage = NULL;
	fApmuArea = map_block("k1_emac apmu", kK1ApmuPagePhys, B_PAGE_SIZE,
		apmuPage);
	fGpioArea = map_block("k1_emac gpio", kK1GpioPhys, B_PAGE_SIZE, fGpio);
	fPinctrlArea = map_block("k1_emac pinctrl", kK1PinctrlPhys,
		kK1PinctrlSize, fPinctrl);
	if (apmuPage == NULL) {
		ERROR("%s: cannot map the APMU at %#x\n", fConfig.name,
			(unsigned)kK1ApmuPhys);
		return B_NO_MEMORY;
	}
	fApmu = apmuPage + kK1ApmuPageOffset / 4;
	if (fGpio == NULL) {
		ERROR("%s: cannot map the GPIO block; no PHY reset pulse\n",
			fConfig.name);
	}
	INFO("%s: step 1: APMU %#x mapped, ctrl +%#" B_PRIx32 " dline +%#"
		B_PRIx32 "\n", fConfig.name, (unsigned)kK1ApmuPhys, fConfig.apmuCtrl,
		fConfig.apmuDline);
	return B_OK;
}


status_t
K1EmacDevice::_ClockAndReset()
{
	// if_smte.c smte_init(): clock_enable + reset_deassert, then the AXI
	// master id bit. On the K1 the bus clock gate (bit 0), the reset (bit 1,
	// 1 = released) and the interface bits share one APMU register.
	// The vendor U-Boot removes the device before the OS starts (clock off,
	// reset asserted), so nothing of its state is relied on.
	uint32 ctrl = _ApmuRead(fConfig.apmuCtrl);
	fApmuCtrlAtEntry = ctrl;
	fApmuDlineAtEntry = _ApmuRead(fConfig.apmuDline);
	INFO("%s: step 2: clock/reset at entry: APMU ctrl %#010" B_PRIx32
		" (bus clk %s, %s, %s, tx clk from %s, ptp clk %s, axi single id %s),"
		" dline %#010" B_PRIx32 "\n", fConfig.name, ctrl,
		(ctrl & kApmuEmacBusClk) != 0 ? "on" : "off",
		(ctrl & kApmuEmacRstn) != 0 ? "out of reset" : "in reset",
		(ctrl & kApmuPhyIntfRgmii) != 0 ? "RGMII" : "RMII",
		(ctrl & kApmuRgmiiTxClkSel) != 0 ? "SoC" : "RX clk",
		(ctrl & kApmuEmacPtpClk) != 0 ? "on" : "off",
		(ctrl & kApmuAxiSingleId) != 0 ? "on" : "off", fApmuDlineAtEntry);

	// If firmware left the MAC clocked and out of reset, stop its DMA first
	// (it may still own descriptors in memory that now belongs to Beacon).
	if ((ctrl & (kApmuEmacBusClk | kApmuEmacRstn))
			== (kApmuEmacBusClk | kApmuEmacRstn)) {
		_ResetHw();
		INFO("%s: firmware left the MAC running; interrupts, MAC and DMA "
			"stopped before the reset\n", fConfig.name);
	}

	// Hold in reset, clock on, interface bits: RGMII select on, TX clock
	// from the PHY's RX clock and no SoC reference clock (if_smte.c leaves
	// these to firmware/defaults; vendor "ref-clock-from-phy" = same).
	uint32 want = ctrl & ~(kApmuEmacRstn | kApmuRefClkSel
		| kApmuRgmiiTxClkSel | kApmuPhyIntfRgmii);
	want |= kApmuEmacBusClk;
	if (fConfig.phyMode != kPhyModeRmii)
		want |= kApmuPhyIntfRgmii;
	if (!fConfig.refClockFromPhy && fConfig.vendorDt) {
		// vendor driver: ref clock from the SoC
		want |= fConfig.phyMode == kPhyModeRmii
			? kApmuRefClkSel : kApmuRgmiiTxClkSel;
	}
	fClockEnabledByUs = (ctrl & kApmuEmacBusClk) == 0;
	_ApmuWrite(fConfig.apmuCtrl, want);
	io_fence();
	spin(10);
	_ApmuWrite(fConfig.apmuCtrl, want | kApmuEmacRstn);
	io_fence();
	fResetReleased = true;
	spin(100);

	uint32 after = _ApmuRead(fConfig.apmuCtrl);
	INFO("%s: step 3: clock on, reset pulsed: APMU ctrl %#010" B_PRIx32
		" -> %#010" B_PRIx32 " (%s, tx clk from %s)\n", fConfig.name, ctrl,
		after, (after & kApmuPhyIntfRgmii) != 0 ? "RGMII" : "RMII",
		(after & kApmuRgmiiTxClkSel) != 0 ? "SoC" : "RX clk");
	if ((after & (kApmuEmacBusClk | kApmuEmacRstn))
			!= (kApmuEmacBusClk | kApmuEmacRstn)) {
		ERROR("%s: clock/reset bits did not stick (%#010" B_PRIx32 "); not "
			"touching the MAC registers\n", fConfig.name, after);
		fResetReleased = false;
		return B_IO_ERROR;
	}
	return B_OK;
}


void
K1EmacDevice::_SetDelayLine()
{
	uint32 before = _ApmuRead(fConfig.apmuDline);
	uint32 value = before;
	const char* how;

	switch (fConfig.delaySource) {
		case kDelayVendor:
			// vendor U-Boot clk_phase_rgmii_set(CLK_TUNING_BY_DLINE): code +
			// enable per direction, step bits left as they are
			how = "vendor tx-phase/rx-phase codes";
			if (fConfig.txDelayCode >= 0) {
				value = (value & ~kDlineTxCodeMask)
					| ((uint32)fConfig.txDelayCode << kDlineTxCodeShift)
					| kDlineTxEn;
			}
			if (fConfig.rxDelayCode >= 0) {
				value = (value & ~kDlineRxCodeMask)
					| ((uint32)fConfig.rxDelayCode << kDlineRxCodeShift)
					| kDlineRxEn;
			}
			break;

		case kDelayMainline:
			// if_smte.c smte_init(): both lines enabled, 15.6 ps step,
			// code from *-internal-delay-ps (0 if absent), rounded
			how = "mainline internal-delay-ps, 15.6 ps steps";
			value &= ~(kDlineRxEn | kDlineRxStepMask | kDlineRxCodeMask
				| kDlineTxEn | kDlineTxStepMask | kDlineTxCodeMask);
			if (fConfig.phyMode != kPhyModeRmii) {
				value |= kDlineRxEn | (kDlineStep15p6 << kDlineRxStepShift)
					| ((uint32)(fConfig.rxDelayCode < 0 ? 0
						: fConfig.rxDelayCode) << kDlineRxCodeShift);
				value |= kDlineTxEn | (kDlineStep15p6 << kDlineTxStepShift)
					| ((uint32)(fConfig.txDelayCode < 0 ? 0
						: fConfig.txDelayCode) << kDlineTxCodeShift);
			}
			break;

		default:
			how = "left as firmware set it";
			break;
	}

	if (value != before) {
		_ApmuWrite(fConfig.apmuDline, value);
		io_fence();
	}
	uint32 after = _ApmuRead(fConfig.apmuDline);
	INFO("%s: step 4: RGMII delay line (%s): %#010" B_PRIx32 " -> %#010"
		B_PRIx32 " (tx %s code %" B_PRIu32 " step %" B_PRIu32 ", rx %s code %"
		B_PRIu32 " step %" B_PRIu32 ")\n", fConfig.name, how, before, after,
		(after & kDlineTxEn) != 0 ? "on" : "off",
		(after & kDlineTxCodeMask) >> kDlineTxCodeShift,
		(after & kDlineTxStepMask) >> kDlineTxStepShift,
		(after & kDlineRxEn) != 0 ? "on" : "off",
		(after & kDlineRxCodeMask) >> kDlineRxCodeShift,
		(after & kDlineRxStepMask) >> kDlineRxStepShift);
}


void
K1EmacDevice::_GpioSet(int32 pin, bool high)
{
	if (pin < 0 || pin >= 128 || fGpio == NULL)
		return;
	volatile uint32* bank = fGpio + kGpioBankOffsets[pin / 32] / 4;
	uint32 bit = 1u << (pin % 32);
	// level first, then direction, so the pin never glitches the other way
	bank[(high ? kGpioPsr : kGpioPcr) / 4] = bit;
	bank[kGpioSdr / 4] = bit;
	io_fence();
}


// K1 pad control (MFPR) facts: Linux pinctrl-k1.c
// spacemit_k1_pin_to_offset() order (as in Beacon's sdhci_k1 K1Board.cpp)
// and the vendor pinctrl macros (x1-pinctrl.h): mux bits 2:0, EDGE_NONE
// bit 6, drive strength 12:10 (PAD_1V8_DS2 = 2 << 11), pull 15:13. The
// vendor DT's pinctrl-single,function-mask 0xff77 keeps bits 3 and 7.
static uint32
k1_pad_offset(uint32 pin)
{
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


enum {
	kPadFunctionMask	= 0xff77,
	kPadMuxMask			= 0x7,
	// pinctrl_gmac0/1 of the RV2 vendor U-Boot/Linux DTs:
	// MUX_MODE1 | EDGE_NONE | PULL_DIS | PAD_1V8_DS2
	kPadGmac			= 0x1 | 0x40 | 0x1000,
};


void
K1EmacDevice::_SetupPads()
{
	// The RGMII/MDIO pads (eth0: GPIO0-14 = rxdv, rxd0-1, rx_clk, rxd2-3,
	// txd0-1, tx_clk, txd2-3, tx_en, mdc, mdio, int_n; eth1: GPIO29-43)
	// must be in function 1 and the PHY reset pad in function 0 (GPIO).
	// Firmware is not relied on for this: the DT's pinctrl-0 is only
	// applied by U-Boot when its driver probes.
	if (fPinctrl == NULL) {
		ERROR("%s: step 4b: cannot map the pad controller; pads left as "
			"they are\n", fConfig.name);
		return;
	}
	uint32 first = fConfig.index == 1 ? 29 : 0;
	const uint32 count = 15;
	if (fConfig.index < 0) {
		INFO("%s: step 4b: unknown EMAC, RGMII pads left as they are\n",
			fConfig.name);
		return;
	}

	uint32 before[count];
	uint32 after[count];
	int changed = 0;
	for (uint32 i = 0; i < count; i++) {
		uint32 offset = k1_pad_offset(first + i);
		before[i] = fPinctrl[offset / 4];
		uint32 want = (before[i] & ~(uint32)kPadFunctionMask) | kPadGmac;
		if (!fConfig.noPadSetup && want != before[i]) {
			io_fence();
			fPinctrl[offset / 4] = want;
			io_fence();
			changed++;
		}
		after[i] = fPinctrl[offset / 4];
	}
	INFO("%s: step 4b: RGMII pads GPIO%" B_PRIu32 "-%" B_PRIu32 " before: "
		"%04" B_PRIx32 " %04" B_PRIx32 " %04" B_PRIx32 " %04" B_PRIx32 " %04"
		B_PRIx32 " %04" B_PRIx32 " %04" B_PRIx32 " %04" B_PRIx32 " %04"
		B_PRIx32 " %04" B_PRIx32 " %04" B_PRIx32 " %04" B_PRIx32 "\n",
		fConfig.name, first, first + count - 1, before[0], before[1],
		before[2], before[3], before[4], before[5], before[6], before[7],
		before[8], before[9], before[10], before[11]);
	INFO("%s: step 4b: MDC pad %04" B_PRIx32 " MDIO pad %04" B_PRIx32
		" INT pad %04" B_PRIx32 " (before); %d of %" B_PRIu32 " pads %s, now "
		"mux %" B_PRIu32 "/%" B_PRIu32 "/%" B_PRIu32 " (want 1)\n",
		fConfig.name, before[12], before[13], before[14], changed, count,
		fConfig.noPadSetup ? "would change (k1_eth_pads keep)" : "changed",
		after[0] & kPadMuxMask, after[12] & kPadMuxMask,
		after[13] & kPadMuxMask);

	if (fConfig.index == 0 && fConfig.vendorDt && !fConfig.refClockFromPhy) {
		// the reference clock comes from the SoC: gmac0_clk_ref pad
		uint32 offset = k1_pad_offset(45);
		uint32 old = fPinctrl[offset / 4];
		if (!fConfig.noPadSetup) {
			fPinctrl[offset / 4] = (old & ~(uint32)kPadFunctionMask)
				| kPadGmac;
		}
		INFO("%s: step 4b: clk_ref pad GPIO45 %04" B_PRIx32 " -> %04"
			B_PRIx32 "\n", fConfig.name, old, fPinctrl[offset / 4]);
	}

	if (fConfig.resetGpio >= 0 && fConfig.resetGpio < 128) {
		uint32 offset = k1_pad_offset(fConfig.resetGpio);
		uint32 old = fPinctrl[offset / 4];
		if (!fConfig.noPadSetup && (old & kPadMuxMask) != 0) {
			io_fence();
			fPinctrl[offset / 4] = old & ~(uint32)kPadMuxMask;
			io_fence();
		}
		INFO("%s: step 4b: PHY reset pad GPIO%" B_PRId32 " (MFPR +%#" B_PRIx32
			") %04" B_PRIx32 " -> %04" B_PRIx32 " (want mux 0 = GPIO)\n",
			fConfig.name, fConfig.resetGpio, offset, old,
			fPinctrl[offset / 4]);
	}
}


void
K1EmacDevice::_LogGpio(int32 pin, const char* when)
{
	if (pin < 0 || pin >= 128 || fGpio == NULL)
		return;
	volatile uint32* bank = fGpio + kGpioBankOffsets[pin / 32] / 4;
	uint32 bit = 1u << (pin % 32);
	uint32 pad = 0;
	if (fPinctrl != NULL)
		pad = fPinctrl[k1_pad_offset(pin) / 4];
	INFO("%s: GPIO%" B_PRId32 " %s: %s, level %s, pad %04" B_PRIx32 " (mux %"
		B_PRIu32 ")\n", fConfig.name, pin, when,
		(bank[kGpioPdr / 4] & bit) != 0 ? "output" : "input",
		(bank[kGpioPlr / 4] & bit) != 0 ? "high" : "low", pad,
		pad & kPadMuxMask);
}


void
K1EmacDevice::_LogMdioScan(const char* when)
{
	// Raw PHYSID1 of all 32 addresses, 8 per line: ffff = nobody drives
	// MDIO (pull-up), 0000 = MDIO stuck low / pad not connected, -1 = the
	// MDIO engine never finished.
	int32 id[32];
	for (int32 i = 0; i < 32; i++)
		id[i] = MdioRead(i, kMiiPhyId1);
	for (int32 row = 0; row < 32; row += 8) {
		INFO("%s: MDIO %s: PHYSID1 @%" B_PRId32 "-%" B_PRId32 ": %" B_PRIx32
			" %" B_PRIx32 " %" B_PRIx32 " %" B_PRIx32 " %" B_PRIx32 " %" B_PRIx32
			" %" B_PRIx32 " %" B_PRIx32 "\n", fConfig.name, when, row, row + 7,
			id[row], id[row + 1], id[row + 2], id[row + 3], id[row + 4],
			id[row + 5], id[row + 6], id[row + 7]);
	}
	INFO("%s: MDIO %s: control %#010" B_PRIx32 " data %#010" B_PRIx32
		" clk div %#010" B_PRIx32 "\n", fConfig.name, when,
		_Read(kMacMdioControl), _Read(kMacMdioData), _Read(kMacMdioClkDiv));
}


void
K1EmacDevice::_PhyHardwareReset(bigtime_t assertUs, bigtime_t postUs,
	const char* why)
{
	// mdio-bus reset-gpios (mainline RV2 DT: GPIO110/115 active low,
	// reset-delay-us 10000, reset-post-delay-us 100000); the vendor U-Boot
	// emac_phy_reset() pulses phy-reset-pin the same way before every use.
	if (fConfig.resetGpio < 0) {
		INFO("%s: step 5: no PHY reset GPIO in the DT, PHY not pulsed\n",
			fConfig.name);
		return;
	}
	if (fConfig.noPhyReset || fGpio == NULL) {
		INFO("%s: step 5: PHY reset GPIO%" B_PRId32 " NOT pulsed (%s)\n",
			fConfig.name, fConfig.resetGpio,
			fGpio == NULL ? "GPIO block not mapped" : "settings");
		return;
	}
	int32 pin = fConfig.resetGpio;
	_LogGpio(pin, "before reset");

	bool assertHigh = !fConfig.resetActiveLow;
	_GpioSet(pin, assertHigh);
	spin(5);
	_LogGpio(pin, "reset asserted");
	snooze(assertUs);
	_GpioSet(pin, !assertHigh);
	snooze(postUs);

	INFO("%s: step 5: PHY reset GPIO%" B_PRId32 " (active %s, %s) pulsed %"
		B_PRId64 " us + %" B_PRId64 " us settle\n", fConfig.name, pin,
		fConfig.resetActiveLow ? "low" : "high", why, assertUs, postUs);
	_LogGpio(pin, "after reset");
}


void
K1EmacDevice::_PowerDown(const char* why)
{
	// Stop the DMA, hold the MAC in reset and (if this driver opened it)
	// gate the bus clock again. A MAC held in reset cannot master the bus,
	// so its DMA memory may be freed afterwards.
	if (fApmu == NULL || !fResetReleased)
		return;
	if (fRegs != NULL)
		_ResetHw();
	io_fence();
	spin(100);
	uint32 ctrl = _ApmuRead(fConfig.apmuCtrl) & ~kApmuEmacRstn;
	_ApmuWrite(fConfig.apmuCtrl, ctrl);
	if (fClockEnabledByUs) {
		ctrl &= ~kApmuEmacBusClk;
		_ApmuWrite(fConfig.apmuCtrl, ctrl);
	}
	io_fence();
	fResetReleased = false;
	INFO("%s: %s: MAC held in reset%s (APMU ctrl %#010" B_PRIx32 ")\n",
		fConfig.name, why, fClockEnabledByUs ? ", bus clock gated" : "",
		_ApmuRead(fConfig.apmuCtrl));
}


// #pragma mark - MAC init (if_smte.c)


void
K1EmacDevice::_ResetHw()
{
	// if_smte.c smte_stop_dma() plus interrupt masks
	_Write(kMacInterruptEnable, 0);
	_Write(kDmaInterruptEnable, 0);
	_Write(kMacReceiveControl, 0);
	_Write(kMacTransmitControl, 0);
	_Write(kDmaControl, 0);
	io_fence();
}


void
K1EmacDevice::_InitHw()
{
	// if_smte.c smte_init()
	uint32 ctrl = _ApmuRead(fConfig.apmuCtrl);
	_ApmuWrite(fConfig.apmuCtrl, ctrl | kApmuAxiSingleId);

	_Write(kMacReceiveControl, 0);
	_Write(kMacTransmitControl, 0);
	_Write(kMacAddressControl, kMacAddress1Enable
		| (fPromiscuous ? (uint32)kMacPromiscuous : 0u));

	// if_smte.c zeroes the hash table and programs it in smte_iff();
	// Beacon accepts all multicast (IPv6 neighbour discovery, mDNS).
	_Write(kMacMulticastHash1, 0xffff);
	_Write(kMacMulticastHash2, 0xffff);
	_Write(kMacMulticastHash3, 0xffff);
	_Write(kMacMulticastHash4, 0xffff);

	_Write(kMacTxFifoAlmostFull, kDefaultTxAlmostFull);
	_Write(kMacTxPacketStartThreshold, kDefaultTxThreshold);
	_Write(kMacRxPacketStartThreshold, kDefaultRxThreshold);

	_Write(kMacMaximumFrameSize, kFrameSize);
	_Write(kMacTxJabberSize, kJabberSize);
	_Write(kMacRxJabberSize, kJabberSize);

	uint32 rxirq = (kRxCoalFrames << kRxIrqFrameCountShift)
		| (((uint32)kRxCoalTimeout & kRxIrqTimeoutMask) << kRxIrqTimeoutShift)
		| kRxIrqMitigationEnable;
	_Write(kDmaRxIrqMitigation, rxirq);

	_Write(kDmaControl, 0);
	_Write(kDmaConfiguration, kDmaSoftwareReset);
	io_fence();
	snooze(10000);
	_Write(kDmaConfiguration, 0);
	io_fence();
	snooze(10000);
	_Write(kDmaConfiguration, kDmaStrictBurst | kDma64BitMode
		| kDmaBurst16Word);
	io_fence();
}


int32
K1EmacDevice::MdioRead(int32 phy, int32 reg)
{
	// if_smte.c smte_mii_readreg(): 100 polls, 100 us apart
	uint32 cmd = ((uint32)phy & kMdioPhyAddrMask)
		| (((uint32)reg & kMdioRegMask) << kMdioRegShift)
		| kMdioStart | kMdioRead;
	_Write(kMacMdioData, 0);
	_Write(kMacMdioControl, cmd);
	io_fence();
	for (int i = 0; i < 100; i++) {
		spin(100);
		if ((_Read(kMacMdioControl) & kMdioStart) == 0)
			return _Read(kMacMdioData) & kMdioDataMask;
	}
	return -1;
}


status_t
K1EmacDevice::MdioWrite(int32 phy, int32 reg, uint16 value)
{
	// if_smte.c smte_mii_writereg()
	_Write(kMacMdioData, value);
	uint32 cmd = ((uint32)phy & kMdioPhyAddrMask)
		| (((uint32)reg & kMdioRegMask) << kMdioRegShift) | kMdioStart;
	_Write(kMacMdioControl, cmd);
	io_fence();
	for (int i = 0; i < 100; i++) {
		spin(100);
		if ((_Read(kMacMdioControl) & kMdioStart) == 0)
			return B_OK;
	}
	return B_TIMED_OUT;
}


status_t
K1EmacDevice::_FindPhy(bool final)
{
	int32 order[33];
	int32 count = 0;
	if (fConfig.phyAddress >= 0 && fConfig.phyAddress < 32)
		order[count++] = fConfig.phyAddress;
	for (int32 i = 0; i < 32; i++) {
		if (i != fConfig.phyAddress)
			order[count++] = i;
	}

	for (int32 i = 0; i < count; i++) {
		int32 id1 = MdioRead(order[i], kMiiPhyId1);
		if (id1 < 0) {
			ERROR("%s: MDIO does not respond (START bit stuck, control %#010"
				B_PRIx32 ")\n", fConfig.name, _Read(kMacMdioControl));
			return B_IO_ERROR;
		}
		int32 id2 = MdioRead(order[i], kMiiPhyId2);
		if (id1 == 0xffff || id1 == 0 || id2 < 0)
			continue;
		fPhyAddress = order[i];
		fPhyId = ((uint32)id1 << 16) | (uint32)id2;
		fPhyKind = k1_phy_kind(fPhyId);
		INFO("%s: step 7: PHY at MDIO address %" B_PRId32 "%s: ID %#010"
			B_PRIx32 " (%s)%s%s\n", fConfig.name, fPhyAddress,
			fPhyAddress == fConfig.phyAddress ? " (from DT)" : " (scan)",
			fPhyId, k1_phy_kind_name(fPhyKind),
			fConfig.phyCompatible[0] != '\0' ? ", DT says " : "",
			fConfig.phyCompatible);
		return B_OK;
	}
	if (final)
		ERROR("%s: no PHY answers on MDIO (addresses 0-31)\n", fConfig.name);
	else
		INFO("%s: no PHY answers on MDIO yet; resetting it again\n",
			fConfig.name);
	return B_DEVICE_NOT_FOUND;
}


void
K1EmacDevice::_ConfigurePhy()
{
	int32 phy = fPhyAddress;
	INFO("%s: PHY before config: BMCR %#06" B_PRIx32 " BMSR %#06" B_PRIx32
		" ANAR %#06" B_PRIx32 " CTRL1000 %#06" B_PRIx32 "\n", fConfig.name,
		MdioRead(phy, kMiiBmcr), MdioRead(phy, kMiiBmsr),
		MdioRead(phy, kMiiAnar), MdioRead(phy, kMiiCtrl1000));

	k1_phy_log_state(this, phy, fPhyKind, "before");
	k1_phy_configure(this, phy, fPhyKind, fConfig);
	k1_phy_log_state(this, phy, fPhyKind, "after");

	// Generic clause-22 autonegotiation: 10/100/1000 full, no pause (the
	// MAC's flow control is not used; Linux removed it as broken).
	int32 anar = MdioRead(phy, kMiiAnar);
	if (anar >= 0) {
		anar &= ~(kAnar10Hd | kAnar10Fd | kAnar100Hd | kAnar100Fd | kAnarPause
			| kAnarAsymPause);
		anar |= kAnarCsma | kAnar10Hd | kAnar10Fd | kAnar100Hd | kAnar100Fd;
		MdioWrite(phy, kMiiAnar, (uint16)anar);
	}
	int32 ctrl1000 = MdioRead(phy, kMiiCtrl1000);
	if (ctrl1000 >= 0) {
		ctrl1000 |= kCtrl1000Fd;
		ctrl1000 &= ~kCtrl1000Hd;	// the MAC has no 1000 half duplex
		MdioWrite(phy, kMiiCtrl1000, (uint16)ctrl1000);
	}
	int32 bmcr = MdioRead(phy, kMiiBmcr);
	if (bmcr >= 0) {
		bmcr |= kBmcrAnEnable | kBmcrAnRestart;
		bmcr &= ~(kBmcrReset | kBmcrPowerDown | kBmcrIsolate);
		MdioWrite(phy, kMiiBmcr, (uint16)bmcr);
	}
	INFO("%s: step 8: PHY autonegotiation restarted: ANAR %#06" B_PRIx32
		" CTRL1000 %#06" B_PRIx32 " BMCR %#06" B_PRIx32 "\n", fConfig.name,
		MdioRead(phy, kMiiAnar), MdioRead(phy, kMiiCtrl1000),
		MdioRead(phy, kMiiBmcr));
}


void
K1EmacDevice::_ChooseMacAddress(const uint8* firmwareMac)
{
	char text[24];
	if (fConfig.hasMac && mac_is_usable(fConfig.mac)) {
		memcpy(fMac, fConfig.mac, 6);
		format_mac(text, sizeof(text), fMac);
		INFO("%s: MAC address %s (from %s)\n", fConfig.name, text,
			fConfig.macSource);
		return;
	}
	if (mac_is_usable(firmwareMac)) {
		memcpy(fMac, firmwareMac, 6);
		format_mac(text, sizeof(text), fMac);
		INFO("%s: MAC address %s (left in MAC_ADDRESS1 by firmware)\n",
			fConfig.name, text);
		return;
	}

	// Locally administered, derived from the DT root (serial number, model)
	// so it stays the same across boots of one board.
	uint32 hash = fConfig.boardHash;
	uint8 fallback[6] = { 0x02, 0xbe, (uint8)(hash >> 24), (uint8)(hash >> 16),
		(uint8)(hash >> 8), (uint8)((hash & 0xfe)
			| (fConfig.index > 0 ? 1 : 0)) };
	memcpy(fMac, fallback, 6);
	format_mac(text, sizeof(text), fMac);
	INFO("%s: no MAC address in the DT or the MAC; using locally "
		"administered %s (from the DT root; set k1_eth_mac in the k1_emac "
		"settings to choose one)\n", fConfig.name, text);
}


void
K1EmacDevice::_WriteMacAddress()
{
	// if_smte.c smte_lladdr_write(): HI, ME, LO = bytes 1:0, 3:2, 5:4
	_Write(kMacAddress1High, ((uint32)fMac[1] << 8) | fMac[0]);
	_Write(kMacAddress1Med, ((uint32)fMac[3] << 8) | fMac[2]);
	_Write(kMacAddress1Low, ((uint32)fMac[5] << 8) | fMac[4]);
}


status_t
K1EmacDevice::_AllocateRings()
{
	size_t descBytes = (kTxCount + kRxCount) * sizeof(k1_emac_desc);
	descBytes = (descBytes + kBufferSlot - 1) & ~(size_t)(kBufferSlot - 1);
	fDmaSize = descBytes + (kTxCount + kRxCount) * kBufferSlot;
	fDmaSize = (fDmaSize + B_PAGE_SIZE - 1) & ~(size_t)(B_PAGE_SIZE - 1);

	char name[64];
	snprintf(name, sizeof(name), "k1_emac %s dma", fConfig.name);
	void* base = NULL;
	fDmaArea = create_area(name, &base, B_ANY_KERNEL_ADDRESS, fDmaSize,
		B_32_BIT_CONTIGUOUS, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA);
	if (fDmaArea < 0) {
		ERROR("%s: cannot allocate %" B_PRIuSIZE " bytes of DMA memory: %s\n",
			fConfig.name, fDmaSize, strerror(fDmaArea));
		return fDmaArea;
	}
	fDmaBase = (uint8*)base;

	physical_entry entry;
	status_t status = get_memory_map(base, fDmaSize, &entry, 1);
	if (status != B_OK) {
		ERROR("%s: get_memory_map failed: %s\n", fConfig.name,
			strerror(status));
		return status;
	}
	fDmaPhys = entry.address;
	// 32-bit descriptor/buffer addresses; K1 bus masters see the low 2 GiB
	if (fDmaPhys + fDmaSize > kK1DmaLimit) {
		ERROR("%s: DMA memory %#" B_PRIxPHYSADDR " is above the 2 GiB DMA "
			"window\n", fConfig.name, fDmaPhys);
		return B_NO_MEMORY;
	}

	// The K1 DMA does not snoop the caches: map the whole area
	// non-cacheable (Beacon K1 M2 helper, Svpbmt NC). Packed 16-byte
	// descriptors share cache lines, so cache maintenance alone would not
	// be safe here.
	fDmaNonCoherent = riscv_dma_non_coherent();
	if (fDmaNonCoherent) {
		status = riscv_dma_area_uncached(fDmaArea, "K1 EMAC rings+buffers");
		if (status != B_OK) {
			ERROR("%s: cannot map the DMA area non-cacheable (%s); refusing "
				"to run DMA on non-coherent memory\n", fConfig.name,
				strerror(status));
			return status;
		}
		fDmaUncached = true;
	}
	memset(fDmaBase, 0, fDmaSize);
	io_fence();

	INFO("%s: step 9: DMA area %#" B_PRIxPHYSADDR "-%#" B_PRIxPHYSADDR " (%"
		B_PRIu32 " TX + %" B_PRIu32 " RX descriptors, %" B_PRIu32 "-byte "
		"buffers), %s\n", fConfig.name, fDmaPhys, fDmaPhys + fDmaSize - 1,
		kTxCount, kRxCount, kBufferSlot, fDmaUncached
			? "non-cacheable (Svpbmt NC)" : "cached (DMA coherent)");
	return B_OK;
}


status_t
K1EmacDevice::Init(const K1EmacConfig& config)
{
	fConfig = config;

	INFO("%s: controller found: regs %#" B_PRIxPHYSADDR " (%#" B_PRIxSIZE
		" bytes), PLIC irq %" B_PRIu64 "%s, %s DT, phy-mode \"%s\", PHY node "
		"%s, reset GPIO %" B_PRId32 "\n", fConfig.name, fConfig.physBase,
		fConfig.physSize, fConfig.irq,
		fConfig.irqFromDt ? "" : " (no DT interrupts: K1 default)",
		fConfig.vendorDt ? "vendor" : "mainline", fConfig.phyModeName,
		fConfig.phyNodeFound ? fConfig.phyNodeName : "none",
		fConfig.resetGpio);

	status_t status = _MapBlocks();
	if (status != B_OK)
		return status;

	// Map the MAC registers before _ClockAndReset(): when firmware left the
	// MAC clocked and out of reset it calls _ResetHw(), which writes them.
	// The Milk-V Jupiter's U-Boot leaves ethernet@cac80000 running (the
	// Orange Pi RV2's does not); before this the write went through a NULL
	// fRegs (kernel panic, 2026-12-11). Mapping touches no hardware.
	fRegsArea = map_block("k1_emac registers", fConfig.physBase,
		fConfig.physSize < B_PAGE_SIZE ? B_PAGE_SIZE : fConfig.physSize, fRegs);
	if (fRegsArea < 0) {
		ERROR("%s: cannot map registers\n", fConfig.name);
		return fRegsArea;
	}

	status = _ClockAndReset();
	if (status != B_OK)
		return status;
	_SetDelayLine();
	_SetupPads();

	uint32 high = _Read(kMacAddress1High);
	uint32 med = _Read(kMacAddress1Med);
	uint32 low = _Read(kMacAddress1Low);
	uint8 firmwareMac[6] = { (uint8)high, (uint8)(high >> 8), (uint8)med,
		(uint8)(med >> 8), (uint8)low, (uint8)(low >> 8) };
	char text[24];
	format_mac(text, sizeof(text), firmwareMac);
	INFO("%s: step 6: MAC registers readable: DMA config %#010" B_PRIx32
		" control %#010" B_PRIx32 " status %#010" B_PRIx32 ", MAC global %#010"
		B_PRIx32 ", MDIO clk div %#010" B_PRIx32 ", MAC_ADDRESS1 %s\n",
		fConfig.name, _Read(kDmaConfiguration), _Read(kDmaControl),
		_Read(kDmaStatusIrq), _Read(kMacGlobalControl), _Read(kMacMdioClkDiv),
		text);

	_ResetHw();
	_ChooseMacAddress(firmwareMac);

	if (fConfig.resetGpio >= 0)
		_LogMdioScan("before PHY reset");
	// YT8531 / RTL8211F need well over the vendor U-Boot's 15 ms after
	// reset before MDIO works (mainline DT: 100 ms).
	bigtime_t postUs = fConfig.resetPostUs < 100000 ? 100000
		: fConfig.resetPostUs;
	_PhyHardwareReset(fConfig.resetAssertUs, postUs, "first");
	status = _FindPhy(false);
	if (status != B_OK) {
		_LogMdioScan("after PHY reset");
		_PhyHardwareReset(50000, 300000, "retry, long");
		status = _FindPhy(true);
		if (status != B_OK) {
			_LogMdioScan("after 2nd reset");
			return status;
		}
	}
	_ConfigurePhy();

	status = _AllocateRings();
	if (status != B_OK)
		return status;

	fRxSem = create_sem(0, "k1_emac rx");
	fTxSem = create_sem(0, "k1_emac tx");
	if (fRxSem < 0 || fTxSem < 0)
		return B_NO_MORE_SEMS;

	status = install_io_interrupt_handler(fConfig.irq, _InterruptHandler,
		this, 0);
	if (status == B_OK)
		fInterruptInstalled = true;
	else {
		ERROR("%s: cannot install handler for PLIC irq %" B_PRIu64 " (%s); "
			"running on %d ms polling\n", fConfig.name, fConfig.irq,
			strerror(status), (int)(kWaitTimeout / 1000));
	}

	{
		MutexLocker _(fPhyLock);
		_UpdateLink(true);
	}

	format_mac(text, sizeof(text), fMac);
	SUMMARY("%s: step 10: ready: MAC %s, PHY %" B_PRId32 " id %#010" B_PRIx32
		" (%s), irq %" B_PRIu64 "%s, link %s (autonegotiation may still be "
		"running); /dev/net/k1_emac follows\n", fConfig.name, text,
		fPhyAddress, fPhyId, k1_phy_kind_name(fPhyKind), fConfig.irq,
		fInterruptInstalled ? "" : " (not installed)",
		fLinkUp ? "up" : "down");

	// The network stack only asks for the link after the link-state
	// semaphore is released, so the PHY is polled here.
	char threadName[B_OS_NAME_LENGTH];
	snprintf(threadName, sizeof(threadName), "k1_emac %s watchdog",
		fConfig.name);
	fWatchdog = spawn_kernel_thread(_WatchdogThread, threadName,
		B_LOW_PRIORITY, this);
	if (fWatchdog < 0 || resume_thread(fWatchdog) != B_OK) {
		ERROR("%s: cannot start the watchdog thread; link changes will not "
			"be seen\n", fConfig.name);
		fWatchdog = -1;
	}
	return B_OK;
}


// #pragma mark - start / stop


volatile k1_emac_desc*
K1EmacDevice::_TxDesc(uint32 index) const
{
	return (volatile k1_emac_desc*)fDmaBase + index;
}


volatile k1_emac_desc*
K1EmacDevice::_RxDesc(uint32 index) const
{
	return (volatile k1_emac_desc*)fDmaBase + kTxCount + index;
}


uint8*
K1EmacDevice::_TxBuffer(uint32 index) const
{
	size_t descBytes = (kTxCount + kRxCount) * sizeof(k1_emac_desc);
	descBytes = (descBytes + kBufferSlot - 1) & ~(size_t)(kBufferSlot - 1);
	return fDmaBase + descBytes + index * kBufferSlot;
}


uint8*
K1EmacDevice::_RxBuffer(uint32 index) const
{
	return _TxBuffer(kTxCount + index);
}


void
K1EmacDevice::_SyncForCpu(const void* address, size_t size)
{
	// NC mapping (K1) or coherent DMA: ordering only
	io_fence();
}


void
K1EmacDevice::_SyncForDevice(const void* address, size_t size)
{
	io_fence();
}


void
K1EmacDevice::_SetupRings()
{
	// if_smte.c smte_fill_rx_ring(): buffer + size first, END_RING
	// on the last descriptor, OWN last after a write barrier.
	memset(fDmaBase, 0, (kTxCount + kRxCount) * sizeof(k1_emac_desc));
	for (uint32 i = 0; i < kTxCount; i++) {
		volatile k1_emac_desc* desc = _TxDesc(i);
		desc->desc1 = i == kTxCount - 1 ? (uint32)kTxDesc1EndRing : 0u;
	}
	for (uint32 i = 0; i < kRxCount; i++) {
		volatile k1_emac_desc* desc = _RxDesc(i);
		desc->buffer1 = (uint32)_Phys(_RxBuffer(i));
		desc->buffer2 = 0;
		desc->desc1 = (kRxBufferSize & kRxDesc1Size1Mask)
			| (i == kRxCount - 1 ? (uint32)kRxDesc1EndRing : 0u);
	}
	io_fence();
	for (uint32 i = 0; i < kRxCount; i++)
		_RxDesc(i)->desc0 = kRxDesc0Own;
	_SyncForDevice(fDmaBase, (kTxCount + kRxCount) * sizeof(k1_emac_desc));
	fRxNext = 0;
	fTxNext = 0;
	fTxDirty = 0;
	fRxStalled = false;
}


status_t
K1EmacDevice::_Start()
{
	// if_smte.c smte_init() + smte_up(): init, MAC address, rings, TX/RX
	// buffers, interrupts (DMA only, no MAC interrupts).
	fClosing = false;
	fTxStallTicks = 0;
	_SetupRings();
	_InitHw();
	_WriteMacAddress();

	// emac_configure_tx()
	_Write(kDmaTxBaseAddress, (uint32)_Phys((const void*)_TxDesc(0)));
	uint32 tx = _Read(kMacTransmitControl);
	tx &= ~kMacTxIfgMask;
	tx |= kMacTxEnable | kMacTxAutoRetry;
	_Write(kMacTransmitControl, tx);
	_Write(kDmaTxAutoPollCounter, 0);
	_Write(kDmaControl, _Read(kDmaControl) | kDmaStartTx);

	// emac_configure_rx()
	_Write(kDmaRxBaseAddress, (uint32)_Phys((const void*)_RxDesc(0)));
	uint32 rx = _Read(kMacReceiveControl);
	rx |= kMacRxEnable | kMacRxStoreForward;
	_Write(kMacReceiveControl, rx);
	_Write(kDmaControl, _Read(kDmaControl) | kDmaStartRx);

	_Write(kMacInterruptEnable, 0);
	_Write(kDmaStatusIrq, kDmaIrqAll);
	_Write(kDmaInterruptEnable, kDmaIrqEnable);
	io_fence();

	fStarted = true;
	INFO("%s: started: DMA config %#010" B_PRIx32 " control %#010" B_PRIx32
		" status %#010" B_PRIx32 ", TX ring %#010" B_PRIx32 " RX ring %#010"
		B_PRIx32 ", MAC tx %#010" B_PRIx32 " rx %#010" B_PRIx32 "\n",
		fConfig.name, _Read(kDmaConfiguration), _Read(kDmaControl),
		_Read(kDmaStatusIrq), _Read(kDmaTxBaseAddress),
		_Read(kDmaRxBaseAddress), _Read(kMacTransmitControl),
		_Read(kMacReceiveControl));

	// Force the speed/duplex setup for the current link.
	fLinkUp = false;
	fLinkSpeed = 0;
	_UpdateLink(true);
	return B_OK;
}


void
K1EmacDevice::_Stop()
{
	// if_smte.c smte_down() -> smte_stop_dma()
	if (!fStarted)
		return;
	fStarted = false;
	_ResetHw();
	spin(100);
	INFO("%s: stopped (rx %" B_PRIu32 " tx %" B_PRIu32 " packets, rx errors %"
		B_PRIu32 ", tx errors %" B_PRIu32 ", irqs %" B_PRId32 ")\n",
		fConfig.name, fRxPackets, fTxPackets, fRxErrors, fTxErrors, fIrqCount);
}


// #pragma mark - link


bool
K1EmacDevice::_ReadPhyLink(bool& up, uint32& speed, bool& fullDuplex)
{
	int32 phy = fPhyAddress;
	if (phy < 0)
		return false;
	if (fPhyKind != kPhyGeneric)
		return k1_phy_read_status(this, phy, fPhyKind, up, speed, fullDuplex);

	// Generic: BMSR link is latched low, read twice.
	MdioRead(phy, kMiiBmsr);
	int32 bmsr = MdioRead(phy, kMiiBmsr);
	if (bmsr < 0)
		return false;
	up = (bmsr & kBmsrLink) != 0 && (bmsr & kBmsrAnComplete) != 0;
	speed = 10;
	fullDuplex = false;
	if (!up)
		return true;
	int32 ctrl1000 = MdioRead(phy, kMiiCtrl1000);
	int32 stat1000 = MdioRead(phy, kMiiStat1000);
	int32 anar = MdioRead(phy, kMiiAnar);
	int32 anlpar = MdioRead(phy, kMiiAnlpar);
	if (ctrl1000 < 0 || stat1000 < 0 || anar < 0 || anlpar < 0)
		return false;
	int32 common = anar & anlpar;
	if ((ctrl1000 & kCtrl1000Fd) != 0 && (stat1000 & kStat1000Fd) != 0) {
		speed = 1000;
		fullDuplex = true;
	} else if ((common & kAnar100Fd) != 0) {
		speed = 100;
		fullDuplex = true;
	} else if ((common & kAnar100Hd) != 0) {
		speed = 100;
	} else if ((common & kAnar10Fd) != 0) {
		fullDuplex = true;
	}
	return true;
}


void
K1EmacDevice::_ApplyLink()
{
	// if_smte.c smte_mii_statchg(); called with fPhyLock held. TX and RX
	// stay enabled; with RGMII_TX_CLK_SEL = 0 the TX clock follows the RX
	// clock from the PHY, so no clock rate changes are needed.
	if (!fStarted || !fLinkUp)
		return;
	uint32 ctrl = _Read(kMacGlobalControl);
	ctrl &= ~(kMacSpeedMask | kMacFullDuplex);
	if (fLinkFullDuplex)
		ctrl |= kMacFullDuplex;
	ctrl |= fLinkSpeed == 1000 ? kMacSpeed1000
		: fLinkSpeed == 100 ? kMacSpeed100 : kMacSpeed10;
	_Write(kMacGlobalControl, ctrl);
	io_fence();
}


void
K1EmacDevice::_UpdateLink(bool log)
{
	// called with fPhyLock held
	bool up = false;
	uint32 speed = 0;
	bool fullDuplex = false;
	fLinkPolls++;
	if (!_ReadPhyLink(up, speed, fullDuplex)) {
		if (log && fLinkPolls < 4)
			ERROR("%s: cannot read PHY status\n", fConfig.name);
		return;
	}
	if (!up) {
		speed = 0;
		fullDuplex = false;
	}
	bool changed = up != fLinkUp || speed != fLinkSpeed
		|| fullDuplex != fLinkFullDuplex;
	if (!changed)
		return;

	fLinkUp = up;
	fLinkSpeed = speed;
	fLinkFullDuplex = fullDuplex;
	_ApplyLink();

	if (up) {
		SUMMARY("%s: link up, %" B_PRIu32 " Mbit/s %s duplex (MAC global %#010"
			B_PRIx32 ", APMU ctrl %#010" B_PRIx32 " dline %#010" B_PRIx32 ")\n",
			fConfig.name, speed, fullDuplex ? "full" : "half",
			_Read(kMacGlobalControl), _ApmuRead(fConfig.apmuCtrl),
			_ApmuRead(fConfig.apmuDline));
	} else {
		SUMMARY("%s: link down (BMSR %#06" B_PRIx32 ")\n", fConfig.name,
			MdioRead(fPhyAddress, kMiiBmsr));
	}
	if (fLinkStateSem >= 0)
		release_sem_etc(fLinkStateSem, 1, B_DO_NOT_RESCHEDULE);
}


// #pragma mark - watchdog


status_t
K1EmacDevice::_WatchdogThread(void* data)
{
	K1EmacDevice* device = (K1EmacDevice*)data;
	uint32 tick = 0;
	while (!device->fWatchdogQuit) {
		for (int i = 0; i < 10 && !device->fWatchdogQuit; i++)
			snooze(100000);
		if (device->fWatchdogQuit)
			break;
		device->_WatchdogTick(++tick);
	}
	return B_OK;
}


void
K1EmacDevice::_WatchdogTick(uint32 tick)
{
	MutexLocker phy(fPhyLock);
	_UpdateLink(true);

	if (fOpenCount > 0 && !fClosing) {
		MutexLocker rx(fRxLock);
		MutexLocker tx(fTxLock);
		if (fStarted)
			_CheckStall();
		if (tick % kStatsTicks == 0)
			_LogStats();
	}
}


void
K1EmacDevice::_CheckStall()
{
	// called with fPhyLock, fRxLock and fTxLock held, DMA started
	const char* why = NULL;

	uint32 status = _Read(kDmaStatusIrq);
	uint32 rxState = (status >> kDmaRxStateShift) & kDmaRxStateMask;
	uint32 txState = (status >> kDmaTxStateShift) & kDmaTxStateMask;

	_ReclaimTx();
	if (fTxDirty != fTxNext && fLinkUp) {
		if (fTxDirty == fTxStallIndex)
			fTxStallTicks++;
		else {
			fTxStallIndex = fTxDirty;
			fTxStallTicks = 0;
		}
		if (fTxStallTicks >= kTxStallTicks)
			why = "TX descriptor stall (DMA keeps OWN)";
	} else
		fTxStallTicks = 0;

	// RX descriptors were unavailable: they are owned by the DMA again
	// after _RecycleRx, so poke the RX DMA.
	if (why == NULL && fRxStalled) {
		fRxStalled = false;
		_Write(kDmaRxPollDemand, 1);
	}

	fMissedFrames += _Read(kDmaMissedFrameCounter) & 0xffff;

	if (why == NULL)
		return;
	fStalls++;
	if (system_time() - fLastRestart < kRestartBackoff)
		return;
	ERROR("%s: %s (DMA status %#010" B_PRIx32 ", rx state %" B_PRIu32
		", tx state %" B_PRIu32 ", cur tx %#010" B_PRIx32 " rx %#010"
		B_PRIx32 ")\n", fConfig.name, why, status, rxState, txState,
		_Read(kDmaCurTxDesc), _Read(kDmaCurRxDesc));
	_Restart(why);
}


void
K1EmacDevice::_Restart(const char* why)
{
	// called with all locks held; frames in the rings are lost
	// (a full stop + start, like a TX timeout reset)
	fRestarts++;
	fLastRestart = system_time();
	_Stop();
	status_t status = _Start();
	if (status != B_OK || fRestarts <= 16) {
		INFO("%s: reset #%" B_PRIu32 " (%s): %s\n", fConfig.name, fRestarts,
			why, strerror(status));
	}
	release_sem_etc(fRxSem, 1, B_DO_NOT_RESCHEDULE);
	release_sem_etc(fTxSem, 1, B_DO_NOT_RESCHEDULE);
}


void
K1EmacDevice::_LogStats()
{
	INFO("%s: stats: link %s %" B_PRIu32 "%s, rx %" B_PRIu32 " (+%" B_PRIu32
		") errors %" B_PRIu32 " missed %" B_PRIu32 ", tx %" B_PRIu32 " (+%"
		B_PRIu32 ") errors %" B_PRIu32 ", irqs %" B_PRId32 " (rx %" B_PRId32
		" tx %" B_PRId32 " rx-unavail %" B_PRId32 " dma-stopped %" B_PRId32
		" spurious %" B_PRId32 "), stalls %" B_PRIu32 ", resets %" B_PRIu32
		"\n", fConfig.name, fLinkUp ? "up" : "down", fLinkSpeed,
		fLinkFullDuplex ? "FD" : "HD", fRxPackets, fRxPackets - fLastRxPackets,
		fRxErrors, fMissedFrames, fTxPackets, fTxPackets - fLastTxPackets,
		fTxErrors, fIrqCount, fRxIrqs, fTxIrqs, fRxUnavail, fDmaStoppedIrqs,
		fSpuriousIrqs, fStalls, fRestarts);
	fLastRxPackets = fRxPackets;
	fLastTxPackets = fTxPackets;
}


// #pragma mark - interrupt


int32
K1EmacDevice::_InterruptHandler(void* data)
{
	return ((K1EmacDevice*)data)->_Interrupt();
}


int32
K1EmacDevice::_Interrupt()
{
	// if_smte.c smte_intr(): read, act, write the handled
	// status bits back to clear them.
	if (!fResetReleased)
		return B_UNHANDLED_INTERRUPT;
	uint32 status = _Read(kDmaStatusIrq) & kDmaIrqAll;
	if (status == 0) {
		atomic_add(&fSpuriousIrqs, 1);
		return B_UNHANDLED_INTERRUPT;
	}
	atomic_add(&fIrqCount, 1);
	_Write(kDmaStatusIrq, status);

	bool reschedule = false;
	if ((status & (kDmaIrqRxDone | kDmaIrqRxDescUnavail | kDmaIrqRxMissed))
			!= 0) {
		if ((status & kDmaIrqRxDone) != 0)
			atomic_add(&fRxIrqs, 1);
		if ((status & kDmaIrqRxDescUnavail) != 0) {
			atomic_add(&fRxUnavail, 1);
			fRxStalled = true;
		}
		release_sem_etc(fRxSem, 1, B_DO_NOT_RESCHEDULE);
		reschedule = true;
	}
	if ((status & kDmaIrqTxDone) != 0) {
		atomic_add(&fTxIrqs, 1);
		release_sem_etc(fTxSem, 1, B_DO_NOT_RESCHEDULE);
		reschedule = true;
	}
	if ((status & (kDmaIrqRxStopped | kDmaIrqTxStopped)) != 0)
		atomic_add(&fDmaStoppedIrqs, 1);
	return reschedule ? B_INVOKE_SCHEDULER : B_HANDLED_INTERRUPT;
}


// #pragma mark - data path


status_t
K1EmacDevice::_Wait(sem_id sem)
{
	status_t status = acquire_sem_etc(sem, 1,
		B_CAN_INTERRUPT | B_RELATIVE_TIMEOUT, kWaitTimeout);
	if (status == B_TIMED_OUT)
		return B_OK;		// poll the ring anyway
	if (status != B_OK)
		return status;
	int32 count = 0;
	if (get_sem_count(sem, &count) == B_OK && count > 0)
		acquire_sem_etc(sem, count, B_RELATIVE_TIMEOUT, 0);
	return B_OK;
}


void
K1EmacDevice::_RecycleRx(uint32 index)
{
	volatile k1_emac_desc* desc = _RxDesc(index);
	desc->buffer1 = (uint32)_Phys(_RxBuffer(index));
	desc->buffer2 = 0;
	desc->desc1 = (kRxBufferSize & kRxDesc1Size1Mask)
		| (index == kRxCount - 1 ? (uint32)kRxDesc1EndRing : 0u);
	io_fence();
	desc->desc0 = kRxDesc0Own;
	_SyncForDevice((const void*)desc, sizeof(*desc));
	if (fRxStalled) {
		fRxStalled = false;
		_Write(kDmaRxPollDemand, 1);
	}
	fRxNext = (index + 1) % kRxCount;
}


status_t
K1EmacDevice::_WaitForRxFrame(uint32& index, uint32& length)
{
	// called with fRxLock held; returns with it held
	while (true) {
		if (fClosing || fOpenCount == 0)
			return B_INTERRUPTED;
		if (fStarted) {
			volatile k1_emac_desc* desc = _RxDesc(fRxNext);
			_SyncForCpu((const void*)desc, sizeof(*desc));
			uint32 desc0 = desc->desc0;
			if ((desc0 & kRxDesc0Own) == 0) {
				io_fence();
				index = fRxNext;
				uint32 frame = desc0 & kRxDesc0LengthMask;
				// if_smte.c smte_rx_proc() error checks
				bool bad = (desc0 & kRxDesc0Last) == 0
					|| (desc0 & kRxDesc0Errors) != 0
					|| frame <= kFcsLength || frame > kRxBufferSize;
				if (bad) {
					fRxErrors++;
					if (fRxErrors <= kLogErrors) {
						ERROR("%s: rx drop, desc %" B_PRIu32 " desc0 %#010"
							B_PRIx32 "\n", fConfig.name, index, desc0);
					}
					_RecycleRx(index);
					continue;
				}
				length = frame - kFcsLength;
				_SyncForCpu(_RxBuffer(index), length);
				if (!fPollWarned && fInterruptInstalled && fRxPackets >= 16
					&& fIrqCount == 0) {
					fPollWarned = true;
					INFO("%s: packets arrive but no interrupt from PLIC irq %"
						B_PRIu64 " yet; running on %d ms polling\n",
						fConfig.name, fConfig.irq,
						(int)(kWaitTimeout / 1000));
				}
				return B_OK;
			}
		}

		if (fNonblocking)
			return B_WOULD_BLOCK;
		mutex_unlock(&fRxLock);
		status_t status = _Wait(fRxSem);
		mutex_lock(&fRxLock);
		if (status != B_OK)
			return status;
	}
}


void
K1EmacDevice::_ReclaimTx()
{
	// called with fTxLock held (if_smte.c smte_tx_proc)
	while (fTxDirty != fTxNext) {
		volatile k1_emac_desc* desc = _TxDesc(fTxDirty);
		_SyncForCpu((const void*)desc, sizeof(*desc));
		if ((desc->desc0 & kTxDesc0Own) != 0)
			break;
		desc->buffer1 = 0;
		desc->desc1 = fTxDirty == kTxCount - 1 ? (uint32)kTxDesc1EndRing : 0u;
		fTxDirty = (fTxDirty + 1) % kTxCount;
	}
}


status_t
K1EmacDevice::_WaitForTxSlot(uint32& index)
{
	// called with fTxLock held; returns with it held
	while (true) {
		if (fClosing || fOpenCount == 0)
			return B_INTERRUPTED;
		if (fStarted) {
			_ReclaimTx();
			if ((fTxNext + 1) % kTxCount != fTxDirty) {
				index = fTxNext;
				return B_OK;
			}
		}
		// Ring full. Without link nothing drains: drop instead of blocking.
		if (!fLinkUp)
			return ENETDOWN;
		if (fNonblocking)
			return B_WOULD_BLOCK;
		mutex_unlock(&fTxLock);
		status_t status = _Wait(fTxSem);
		mutex_lock(&fTxLock);
		if (status != B_OK)
			return status;
	}
}


void
K1EmacDevice::_QueueTx(uint32 index, uint32 length)
{
	// if_smte.c smte_encap() for a single segment: buffer 1, FIRST +
	// LAST, END_RING on the last slot, OWN after a barrier, poll demand.
	uint8* data = _TxBuffer(index);
	_SyncForDevice(data, length);

	volatile k1_emac_desc* desc = _TxDesc(index);
	desc->buffer1 = (uint32)_Phys(data);
	desc->buffer2 = 0;
	desc->desc1 = (length & kTxDesc1Size1Mask) | kTxDesc1FirstSegment
		| kTxDesc1LastSegment | kTxDesc1Ioc
		| (index == kTxCount - 1 ? (uint32)kTxDesc1EndRing : 0u);
	io_fence();
	desc->desc0 = kTxDesc0Own;
	_SyncForDevice((const void*)desc, sizeof(*desc));

	fTxNext = (index + 1) % kTxCount;
	_Write(kDmaTxPollDemand, 1);

	fTxPackets++;
	if (fTxPackets <= kLogPackets) {
		INFO("%s: tx #%" B_PRIu32 ": %" B_PRIu32 " bytes, type %02x%02x to "
			"%02x:%02x:%02x:%02x:%02x:%02x\n", fConfig.name, fTxPackets,
			length, data[12], data[13], data[0], data[1], data[2], data[3],
			data[4], data[5]);
	}
}


status_t
K1EmacDevice::_Receive(net_buffer** _buffer)
{
	MutexLocker locker(fRxLock);
	uint32 index, length;
	status_t status = _WaitForRxFrame(index, length);
	if (status != B_OK)
		return status;

	uint8* data = _RxBuffer(index);
	fRxPackets++;
	if (fRxPackets <= kLogPackets) {
		INFO("%s: rx #%" B_PRIu32 ": %" B_PRIu32 " bytes, type %02x%02x from "
			"%02x:%02x:%02x:%02x:%02x:%02x (irqs %" B_PRId32 ")\n",
			fConfig.name, fRxPackets, length, data[12], data[13], data[6],
			data[7], data[8], data[9], data[10], data[11], fIrqCount);
	}

	net_buffer* buffer = gBufferModule->create(0);
	if (buffer != NULL
		&& gBufferModule->append(buffer, data, length) != B_OK) {
		gBufferModule->free(buffer);
		buffer = NULL;
	}
	_RecycleRx(index);
	if (buffer == NULL)
		return B_NO_MEMORY;
	*_buffer = buffer;
	return B_OK;
}


status_t
K1EmacDevice::_Send(net_buffer* buffer)
{
	size_t size = buffer->size;
	if (size < 14 || size > kMaxFrameSize + 4)
		return B_BAD_VALUE;

	MutexLocker locker(fTxLock);
	uint32 index;
	status_t status = _WaitForTxSlot(index);
	if (status != B_OK)
		return status;
	status = gBufferModule->read(buffer, 0, _TxBuffer(index), size);
	if (status != B_OK)
		return B_BAD_DATA;
	_QueueTx(index, size);
	locker.Unlock();

	gBufferModule->free(buffer);
	return B_OK;
}


status_t
K1EmacDevice::Read(void* buffer, size_t* _length)
{
	MutexLocker locker(fRxLock);
	uint32 index, length;
	status_t status = _WaitForRxFrame(index, length);
	if (status != B_OK) {
		*_length = 0;
		return status;
	}
	if (length > *_length)
		length = *_length;
	status = user_memcpy(buffer, _RxBuffer(index), length);
	fRxPackets++;
	_RecycleRx(index);
	*_length = status == B_OK ? length : 0;
	return status;
}


status_t
K1EmacDevice::Write(const void* buffer, size_t* _length)
{
	size_t size = *_length;
	if (size < 14 || size > kMaxFrameSize + 4) {
		*_length = 0;
		return B_BAD_VALUE;
	}
	MutexLocker locker(fTxLock);
	uint32 index;
	status_t status = _WaitForTxSlot(index);
	if (status == B_OK)
		status = user_memcpy(_TxBuffer(index), buffer, size);
	if (status != B_OK) {
		*_length = 0;
		return status;
	}
	_QueueTx(index, size);
	return B_OK;
}


// #pragma mark - open / close / control


status_t
K1EmacDevice::Open(bool nonblocking)
{
	MutexLocker _(fPhyLock);
	fNonblocking = nonblocking;
	if (fOpenCount++ > 0)
		return B_OK;
	INFO("%s: open (network stack)\n", fConfig.name);
	MutexLocker rx(fRxLock);
	MutexLocker tx(fTxLock);
	if (fStarted)
		_Stop();
	status_t status = _Start();
	if (status != B_OK)
		fOpenCount--;
	return status;
}


void
K1EmacDevice::Close()
{
	MutexLocker _(fPhyLock);
	if (--fOpenCount > 0)
		return;
	fClosing = true;
	release_sem_etc(fRxSem, 1, 0);
	release_sem_etc(fTxSem, 1, 0);
}


void
K1EmacDevice::Free()
{
	MutexLocker _(fPhyLock);
	if (fOpenCount > 0 || !fStarted)
		return;
	MutexLocker rx(fRxLock);
	MutexLocker tx(fTxLock);
	_Stop();
}


status_t
K1EmacDevice::Control(uint32 op, void* buffer, size_t length)
{
	switch (op) {
		case ETHER_INIT:
			return B_OK;

		case ETHER_GETADDR:
			return user_memcpy(buffer, fMac, sizeof(fMac));

		case ETHER_GETFRAMESIZE:
		{
			uint32 size = kMaxFrameSize;
			if (length != sizeof(size))
				return B_BAD_VALUE;
			return user_memcpy(buffer, &size, sizeof(size));
		}

		case ETHER_NONBLOCK:
		{
			int32 value;
			if (length != sizeof(value))
				return B_BAD_VALUE;
			if (user_memcpy(&value, buffer, sizeof(value)) != B_OK)
				return B_BAD_ADDRESS;
			fNonblocking = value != 0;
			return B_OK;
		}

		case ETHER_SETPROMISC:
		{
			int32 value;
			if (length != sizeof(value))
				return B_BAD_VALUE;
			if (user_memcpy(&value, buffer, sizeof(value)) != B_OK)
				return B_BAD_ADDRESS;
			MutexLocker _(fPhyLock);
			fPromiscuous = value != 0;
			if (fStarted) {
				// if_smte.c smte_iff()
				uint32 control = _Read(kMacAddressControl);
				if (fPromiscuous)
					control |= kMacPromiscuous;
				else
					control &= ~kMacPromiscuous;
				_Write(kMacAddressControl, control);
			}
			INFO("%s: promiscuous mode %s\n", fConfig.name,
				fPromiscuous ? "on" : "off");
			return B_OK;
		}

		case ETHER_ADDMULTI:
		case ETHER_REMMULTI:
			// All multicast is accepted (hash table all ones).
			return B_OK;

		case ETHER_SET_LINK_STATE_SEM:
		{
			sem_id sem;
			if (length != sizeof(sem))
				return B_BAD_VALUE;
			if (user_memcpy(&sem, buffer, sizeof(sem)) != B_OK)
				return B_BAD_ADDRESS;
			MutexLocker _(fPhyLock);
			fLinkStateSem = sem;
			return B_OK;
		}

		case ETHER_GET_LINK_STATE:
		{
			ether_link_state_t state;
			{
				MutexLocker _(fPhyLock);
				_UpdateLink(false);
				state.media = IFM_ETHER;
				if (fLinkUp) {
					state.media |= IFM_ACTIVE
						| (fLinkFullDuplex ? IFM_FULL_DUPLEX : IFM_HALF_DUPLEX)
						| (fLinkSpeed == 1000 ? IFM_1000_T
							: fLinkSpeed == 100 ? IFM_100_TX : IFM_10_T);
				}
				state.speed = (uint64)fLinkSpeed * 1000000;
				state.quality = fLinkUp ? 1000 : 0;
			}
			return user_memcpy(buffer, &state, sizeof(state));
		}

		case ETHER_SEND_NET_BUFFER:
			if (buffer == NULL || length == 0)
				return B_BAD_DATA;
			if (!IS_KERNEL_ADDRESS(buffer))
				return B_BAD_ADDRESS;
			return _Send((net_buffer*)buffer);

		case ETHER_RECEIVE_NET_BUFFER:
			if (buffer == NULL || length == 0)
				return B_BAD_DATA;
			if (!IS_KERNEL_ADDRESS(buffer))
				return B_BAD_ADDRESS;
			return _Receive((net_buffer**)buffer);
	}

	return B_DEV_INVALID_IOCTL;
}
