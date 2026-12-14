/*
 * SPDX-License-Identifier: ISC
 *
 * SpacemiT K1 (Ky X1) Ethernet MAC ("emac") driver for Beacon, a
 * Haiku-derived operating system. First target: the Orange Pi RV2.
 *
 * Register map, bit definitions, descriptor layout and the init sequence
 * follow OpenBSD sys/arch/riscv64/dev/if_smte.c (ISC licence):
 *   Copyright (c) 2017 Patrick Wildt <patrick@blueri.se>
 *   Copyright (c) 2026 Mark Kettenis <kettenis@openbsd.org>
 *
 *   Permission to use, copy, modify, and distribute this software for any
 *   purpose with or without fee is hereby granted, provided that the above
 *   copyright notice and this permission notice appear in all copies.
 *
 *   THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 *   WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 *   MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 *   ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 *   WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 *   ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 *   OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 *
 * Hardware facts checked against (no code copied from them): Linux
 * drivers/net/ethernet/spacemit/k1_emac.[ch], the K1 clock/reset drivers
 * (APMU clock gate bit 0, reset bit 1, PTP clock bit 15), the vendor U-Boot
 * and Linux "ky,x1-emac" drivers and RT-Thread eth-k1x-emac.c (vendor DT
 * properties: ctrl-reg, dline-reg, tx-phase/rx-phase delay-line codes,
 * ref-clock-from-phy, phy-reset-pin).
 *
 * Beacon/Haiku parts: Copyright 2026, The Beacon Project, MIT licence.
 * See THIRD_PARTY.md in this directory.
 */
#ifndef _K1_EMAC_H_
#define _K1_EMAC_H_


#include <KernelExport.h>
#include <device_manager.h>

#include <lock.h>

#include <ether_driver.h>


#define K1_EMAC_DRIVER_MODULE_NAME	"drivers/network/k1_emac/driver_v1"
#define K1_EMAC_DEVICE_MODULE_NAME	"drivers/network/k1_emac/device_v1"
#define K1_EMAC_DEVICE_ID_GENERATOR	"k1_emac/device_id"

struct net_buffer;
struct net_buffer_module_info;

extern device_manager_info* gDeviceManager;
extern net_buffer_module_info* gBufferModule;


// #pragma mark - SoC facts (K1 / Ky X1)

enum {
	kK1ApmuPhys				= 0xd4282800,	// x1,apmu-base-reg / syscon_apmu
	kK1ApmuPagePhys			= 0xd4282000,
	kK1ApmuPageOffset		= 0x800,
	kK1GpioPhys				= 0xd4019000,
	kK1PinctrlPhys			= 0xd401e000,	// MFPR pad control (pinctrl-single)
	kK1PinctrlSize			= 0x1000,

	kK1Emac0Phys			= 0xcac80000,
	kK1Emac1Phys			= 0xcac81000,
	kK1Emac0Irq				= 131,		// vendor Linux + mainline k1.dtsi
	kK1Emac1Irq				= 133,
	kK1Emac0ApmuCtrl		= 0x3e4,	// APMU_EMAC0_CLK_RES_CTRL (ctrl-reg)
	kK1Emac1ApmuCtrl		= 0x3ec,	// APMU_EMAC1_CLK_RES_CTRL
	// the delay-line register follows the control register (dline-reg)
	kK1ApmuDlineDelta		= 0x4,

	kK1DmaLimit				= 0x80000000,	// k1.dtsi dma-ranges: low 2 GiB
};

// APMU_EMACx_CLK_RES_CTRL: the clock gate and reset share the register with
// the interface control bits (ccu-k1.c emac0_bus_clk BIT(0), emac0_ptp_clk
// BIT(15); reset-spacemit-k1.c RESET_EMAC0 deassert BIT(1); k1_emac.h).
enum {
	kApmuEmacBusClk			= 1u << 0,
	kApmuEmacRstn			= 1u << 1,	// 1 = out of reset
	kApmuPhyIntfRgmii		= 1u << 2,
	kApmuRefClkSel			= 1u << 3,	// RMII only: 1 = ref clock from SoC
	kApmuFuncClkSel			= 1u << 4,	// 0 = 208 MHz, 1 = 312 MHz
	kApmuRmiiTxClkSel		= 1u << 6,
	kApmuRmiiRxClkSel		= 1u << 7,
	kApmuRgmiiTxClkSel		= 1u << 8,	// 0 = TX clk from RX clk, 1 = SoC
	kApmuPhyIrqEn			= 1u << 12,
	kApmuAxiSingleId		= 1u << 13,
	kApmuEmacPtpClk			= 1u << 15,
};

// APMU delay line (APMU_EMAC_DLINE_REG)
enum {
	kDlineRxEn				= 1u << 0,
	kDlineRxStepShift		= 4,
	kDlineRxStepMask		= 0x3u << 4,
	kDlineRxCodeShift		= 8,
	kDlineRxCodeMask		= 0xffu << 8,
	kDlineTxEn				= 1u << 16,
	kDlineTxStepShift		= 20,
	kDlineTxStepMask		= 0x3u << 20,
	kDlineTxCodeShift		= 24,
	kDlineTxCodeMask		= 0xffu << 24,
	kDlineStep15p6			= 0,		// 15.6 ps per step
};


// #pragma mark - DMA registers

enum {
	kDmaConfiguration		= 0x0000,
	kDmaControl				= 0x0004,
	kDmaStatusIrq			= 0x0008,
	kDmaInterruptEnable		= 0x000c,
	kDmaTxAutoPollCounter	= 0x0010,
	kDmaTxPollDemand		= 0x0014,
	kDmaRxPollDemand		= 0x0018,
	kDmaTxBaseAddress		= 0x001c,
	kDmaRxBaseAddress		= 0x0020,
	kDmaMissedFrameCounter	= 0x0024,
	kDmaStopFlushCounter	= 0x0028,
	kDmaRxIrqMitigation		= 0x002c,
	kDmaCurTxDesc			= 0x0030,
	kDmaCurTxBuffer			= 0x0034,
	kDmaCurRxDesc			= 0x0038,
	kDmaCurRxBuffer			= 0x003c,
};

// DMA_CONFIGURATION
enum {
	kDmaSoftwareReset		= 1u << 0,
	kDmaBurst16Word			= 1u << 5,
	kDmaWaitForDone			= 1u << 16,
	kDmaStrictBurst			= 1u << 17,
	kDma64BitMode			= 1u << 18,
};

// DMA_CONTROL
enum {
	kDmaStartTx				= 1u << 0,
	kDmaStartRx				= 1u << 1,
};

// DMA_STATUS_IRQ / DMA_INTERRUPT_ENABLE
enum {
	kDmaIrqTxDone			= 1u << 0,
	kDmaIrqTxDescUnavail	= 1u << 1,
	kDmaIrqTxStopped		= 1u << 2,
	kDmaIrqRxDone			= 1u << 4,
	kDmaIrqRxDescUnavail	= 1u << 5,
	kDmaIrqRxStopped		= 1u << 6,
	kDmaIrqRxMissed			= 1u << 7,
	kDmaIrqMac				= 1u << 8,
	kDmaIrqAll				= 0x1f7,
	kDmaTxStateShift		= 16,		// bits 18:16
	kDmaTxStateMask			= 0x7,
	kDmaRxStateShift		= 20,		// bits 23:20
	kDmaRxStateMask			= 0xf,
};

// DMA_RECEIVE_IRQ_MITIGATION_CTRL
enum {
	kRxIrqFrameCountShift	= 0,		// 7:0
	kRxIrqTimeoutShift		= 8,		// 27:8
	kRxIrqTimeoutMask		= 0xfffff,
	kRxIrqMitigationEnable	= 1u << 31,
};


// #pragma mark - MAC registers

enum {
	kMacGlobalControl		= 0x0100,
	kMacTransmitControl		= 0x0104,
	kMacReceiveControl		= 0x0108,
	kMacMaximumFrameSize	= 0x010c,
	kMacTxJabberSize		= 0x0110,
	kMacRxJabberSize		= 0x0114,
	kMacAddressControl		= 0x0118,
	kMacMdioClkDiv			= 0x011c,
	kMacAddress1High		= 0x0120,
	kMacAddress1Med			= 0x0124,
	kMacAddress1Low			= 0x0128,
	kMacMulticastHash1		= 0x0150,
	kMacMulticastHash2		= 0x0154,
	kMacMulticastHash3		= 0x0158,
	kMacMulticastHash4		= 0x015c,
	kMacFcControl			= 0x0160,
	kMacMdioControl			= 0x01a0,
	kMacMdioData			= 0x01a4,
	kMacTxFifoAlmostFull	= 0x01c0,
	kMacTxPacketStartThreshold = 0x01c4,
	kMacRxPacketStartThreshold = 0x01c8,
	kMacStatusIrq			= 0x01e0,
	kMacInterruptEnable		= 0x01e4,
};

// MAC_GLOBAL_CONTROL
enum {
	kMacSpeedMask			= 0x3,
	kMacSpeed10				= 0x0,
	kMacSpeed100			= 0x1,
	kMacSpeed1000			= 0x2,
	kMacFullDuplex			= 1u << 2,
	kMacResetRxStats		= 1u << 3,
	kMacResetTxStats		= 1u << 4,
};

// MAC_TRANSMIT_CONTROL
enum {
	kMacTxEnable			= 1u << 0,
	kMacTxAutoRetry			= 1u << 3,
	kMacTxIfgMask			= 0x7u << 4,
};

// MAC_RECEIVE_CONTROL
enum {
	kMacRxEnable			= 1u << 0,
	kMacRxStripFcs			= 1u << 2,
	kMacRxStoreForward		= 1u << 3,
};

// MAC_ADDRESS_CONTROL
enum {
	kMacAddress1Enable		= 1u << 0,
	kMacPromiscuous			= 1u << 8,
};

// MAC_MDIO_CONTROL
enum {
	kMdioPhyAddrMask		= 0x1f,
	kMdioRegShift			= 5,
	kMdioRegMask			= 0x1f,
	kMdioRead				= 1u << 10,
	kMdioStart				= 1u << 15,
	kMdioDataMask			= 0xffff,
};

// Values from Linux k1_emac.c ("Tuning parameters from SpacemiT")
enum {
	kDefaultTxAlmostFull	= 0x1f8,
	kDefaultTxThreshold		= 1518,
	kDefaultRxThreshold		= 12,
	kRxCoalFrames			= 64,
	kRxCoalTimeout			= 600 * 312,
};


// #pragma mark - descriptors (k1_emac.h struct emac_desc)

struct k1_emac_desc {
	uint32	desc0;
	uint32	desc1;
	uint32	buffer1;
	uint32	buffer2;
};

enum {
	// RX desc0 (write-back)
	kRxDesc0LengthMask		= 0x3fff,
	kRxDesc0AlignErr		= 1u << 14,
	kRxDesc0Runt			= 1u << 15,
	kRxDesc0CrcErr			= 1u << 20,
	kRxDesc0MaxLenErr		= 1u << 21,
	kRxDesc0JabberErr		= 1u << 22,
	kRxDesc0LengthErr		= 1u << 23,
	kRxDesc0Last			= 1u << 29,
	kRxDesc0First			= 1u << 30,
	kRxDesc0Own				= 1u << 31,
	kRxDesc0Errors			= kRxDesc0Runt | kRxDesc0CrcErr
		| kRxDesc0MaxLenErr | kRxDesc0JabberErr | kRxDesc0LengthErr,

	// RX desc1
	kRxDesc1Size1Mask		= 0xfff,
	kRxDesc1EndRing			= 1u << 26,

	// TX desc0
	kTxDesc0Own				= 1u << 31,

	// TX desc1
	kTxDesc1Size1Mask		= 0xfff,
	kTxDesc1EndRing			= 1u << 26,
	kTxDesc1FirstSegment	= 1u << 29,
	kTxDesc1LastSegment		= 1u << 30,
	kTxDesc1Ioc				= 1u << 31,
};


// #pragma mark - standard MII registers (IEEE 802.3 clause 22)

enum {
	kMiiBmcr		= 0x00,
	kMiiBmsr		= 0x01,
	kMiiPhyId1		= 0x02,
	kMiiPhyId2		= 0x03,
	kMiiAnar		= 0x04,
	kMiiAnlpar		= 0x05,
	kMiiCtrl1000	= 0x09,
	kMiiStat1000	= 0x0a,

	kBmcrAnRestart	= 1u << 9,
	kBmcrIsolate	= 1u << 10,
	kBmcrPowerDown	= 1u << 11,
	kBmcrAnEnable	= 1u << 12,
	kBmcrReset		= 1u << 15,
	kBmsrLink		= 1u << 2,
	kBmsrAnComplete	= 1u << 5,
	kAnarCsma		= 0x0001,
	kAnar10Hd		= 0x0020,
	kAnar10Fd		= 0x0040,
	kAnar100Hd		= 0x0080,
	kAnar100Fd		= 0x0100,
	kAnarPause		= 0x0400,
	kAnarAsymPause	= 0x0800,
	kCtrl1000Hd		= 0x0100,
	kCtrl1000Fd		= 0x0200,
	kStat1000Hd		= 0x0400,
	kStat1000Fd		= 0x0800,
};


// #pragma mark - configuration from the device tree and settings


enum K1PhyMode {
	kPhyModeRgmii = 0,		// no delay from the PHY
	kPhyModeRgmiiId,		// PHY adds RX and TX delay
	kPhyModeRgmiiRxid,
	kPhyModeRgmiiTxid,
	kPhyModeRmii,
};

enum K1DelaySource {
	kDelayNone = 0,			// delay line left as firmware set it
	kDelayVendor,			// vendor tx-phase/rx-phase codes, step kept
	kDelayMainline,			// mainline *-internal-delay-ps, 15.6 ps step
};

struct K1EmacConfig {
	char		name[32];
	phys_addr_t	physBase;
	size_t		physSize;
	uint64		irq;
	bool		irqFromDt;
	int32		index;				// 0 = emac0, 1 = emac1, -1 = other
	bool		vendorDt;			// ky,x1-emac / spacemit,k1x-emac
	uint32		apmuCtrl;			// APMU offset of the control register
	uint32		apmuDline;			// APMU offset of the delay line register

	char		phyModeName[24];
	K1PhyMode	phyMode;
	bool		refClockFromPhy;	// vendor "ref-clock-from-phy"

	K1DelaySource delaySource;
	int32		txDelayCode;		// delay line code (0-255), -1 = keep
	int32		rxDelayCode;
	bool		phyDelayFromDt;		// PHY node had *-internal-delay-ps
	int32		phyRxDelayPs;
	int32		phyTxDelayPs;

	int32		phyAddress;			// -1 = scan
	bool		phyNodeFound;
	char		phyNodeName[32];
	char		phyCompatible[48];
	bool		phyAutoSleepDisabled;

	int32		resetGpio;			// -1 = none
	bool		resetActiveLow;
	uint32		resetAssertUs;
	uint32		resetPostUs;

	bool		hasMac;
	uint8		mac[6];
	const char*	macSource;
	uint32		boardHash;			// from the DT root, for a fallback MAC

	// settings (~/config/settings/kernel/drivers/k1_emac)
	bool		noPhyReset;
	bool		noPadSetup;
	bool		noPhyDelayChange;
};


// #pragma mark - device


class K1EmacDevice {
public:
								K1EmacDevice();
								~K1EmacDevice();

			status_t			Init(const K1EmacConfig& config);

			status_t			Open(bool nonblocking);
			void				Close();
			void				Free();

			status_t			Control(uint32 op, void* buffer,
									size_t length);
			status_t			Read(void* buffer, size_t* _length);
			status_t			Write(const void* buffer, size_t* _length);

			const char*			Name() const { return fConfig.name; }

	// MDIO, used by the PHY code (K1EmacPhy.cpp)
			int32				MdioRead(int32 phy, int32 reg);
			status_t			MdioWrite(int32 phy, int32 reg, uint16 value);

private:
	inline	uint32				_Read(uint32 offset)
									{ return fRegs[offset / 4]; }
	inline	void				_Write(uint32 offset, uint32 value)
									{ fRegs[offset / 4] = value; }
	inline	uint32				_ApmuRead(uint32 offset)
									{ return fApmu[offset / 4]; }
	inline	void				_ApmuWrite(uint32 offset, uint32 value)
									{ fApmu[offset / 4] = value; }

			status_t			_MapBlocks();
			status_t			_ClockAndReset();
			void				_SetDelayLine();
			void				_SetupPads();
			void				_PhyHardwareReset(bigtime_t assertUs,
									bigtime_t postUs, const char* why);
			void				_LogGpio(int32 pin, const char* when);
			void				_LogMdioScan(const char* when);
			void				_GpioSet(int32 pin, bool high);
			void				_PowerDown(const char* why);

			void				_ResetHw();
			void				_InitHw();
			status_t			_FindPhy(bool final);
			void				_ConfigurePhy();
			void				_ChooseMacAddress(const uint8* firmwareMac);
			void				_WriteMacAddress();
			status_t			_AllocateRings();

			status_t			_Start();
			void				_Stop();
			void				_SetupRings();

			void				_UpdateLink(bool log);
			void				_ApplyLink();
			bool				_ReadPhyLink(bool& up, uint32& speed,
									bool& fullDuplex);

	static	status_t			_WatchdogThread(void* data);
			void				_WatchdogTick(uint32 tick);
			void				_CheckStall();
			void				_Restart(const char* why);
			void				_LogStats();

	inline	phys_addr_t			_Phys(const void* address) const
									{ return fDmaPhys
										+ ((addr_t)address - (addr_t)fDmaBase); }
			volatile k1_emac_desc* _TxDesc(uint32 index) const;
			volatile k1_emac_desc* _RxDesc(uint32 index) const;
			uint8*				_TxBuffer(uint32 index) const;
			uint8*				_RxBuffer(uint32 index) const;
			void				_SyncForCpu(const void* address, size_t size);
			void				_SyncForDevice(const void* address,
									size_t size);

			status_t			_WaitForRxFrame(uint32& index,
									uint32& length);
			void				_RecycleRx(uint32 index);
			status_t			_WaitForTxSlot(uint32& index);
			void				_ReclaimTx();
			void				_QueueTx(uint32 index, uint32 length);
			status_t			_Wait(sem_id sem);

			status_t			_Receive(net_buffer** _buffer);
			status_t			_Send(net_buffer* buffer);

	static	int32				_InterruptHandler(void* data);
			int32				_Interrupt();

private:
			K1EmacConfig		fConfig;

			area_id				fRegsArea;
			volatile uint32*	fRegs;
			area_id				fApmuArea;
			volatile uint32*	fApmu;
			area_id				fGpioArea;
			volatile uint32*	fGpio;
			area_id				fPinctrlArea;
			volatile uint32*	fPinctrl;

			area_id				fDmaArea;
			uint8*				fDmaBase;
			phys_addr_t			fDmaPhys;
			size_t				fDmaSize;
			bool				fDmaUncached;	// PBMT NC: no cache ops
			bool				fDmaNonCoherent;

			uint32				fApmuCtrlAtEntry;
			uint32				fApmuDlineAtEntry;
			bool				fClockEnabledByUs;
			bool				fResetReleased;

			mutex				fPhyLock;
			int32				fPhyAddress;
			uint32				fPhyId;
			int32				fPhyKind;		// see K1EmacPhy.cpp
			bool				fLinkUp;
			uint32				fLinkSpeed;		// Mbit/s
			bool				fLinkFullDuplex;
			sem_id				fLinkStateSem;
			uint32				fLinkPolls;

			uint8				fMac[6];

			mutex				fRxLock;
			sem_id				fRxSem;
			uint32				fRxNext;
			bool				fRxStalled;

			mutex				fTxLock;
			sem_id				fTxSem;
			uint32				fTxNext;		// next free slot
			uint32				fTxDirty;		// oldest in-flight slot

			bool				fInterruptInstalled;
			int32				fOpenCount;
			bool				fStarted;
			bool				fNonblocking;
			bool				fPromiscuous;
			volatile bool		fClosing;

			// statistics and diagnostics
			uint32				fRxPackets;
			uint32				fTxPackets;
			uint32				fRxErrors;
			uint32				fTxErrors;
			int32				fIrqCount;
			int32				fRxIrqs;
			int32				fTxIrqs;
			int32				fRxUnavail;
			int32				fDmaStoppedIrqs;
			int32				fSpuriousIrqs;
			uint32				fMissedFrames;
			bool				fPollWarned;

			// watchdog
			thread_id			fWatchdog;
			volatile bool		fWatchdogQuit;
			uint32				fTxStallIndex;
			uint32				fTxStallTicks;
			uint32				fStalls;
			uint32				fRestarts;
			uint32				fLastRxPackets;
			uint32				fLastTxPackets;
			bigtime_t			fLastRestart;
};


// K1EmacPhy.cpp: PHY specifics (Motorcomm YT8531 from Linux motorcomm.c,
// Realtek RTL8211F from Linux realtek_main.c / vendor U-Boot realtek.c)
enum {
	kPhyGeneric = 0,
	kPhyYt8531,
	kPhyRtl8211f,
};

int32 k1_phy_kind(uint32 phyId);
const char* k1_phy_kind_name(int32 kind);
void k1_phy_configure(K1EmacDevice* device, int32 phy, int32 kind,
	const K1EmacConfig& config);
void k1_phy_log_state(K1EmacDevice* device, int32 phy, int32 kind,
	const char* when);
bool k1_phy_read_status(K1EmacDevice* device, int32 phy, int32 kind,
	bool& up, uint32& speed, bool& fullDuplex);


#endif	// _K1_EMAC_H_
