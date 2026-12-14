/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * SpacemiT K1 SDHCI host driver for Beacon (a Haiku-derived operating
 * system): the SD card slot of the Orange Pi RV2 / Milk-V Jupiter and
 * (Beacon M3) the RV2's SDIO Wi-Fi slot, attached on the FDT bus, PIO only
 * (no DMA, so nothing to do for the K1's non-coherent DMA).
 *
 * The K1 vendor register block (0x108..0x178) and the reset/clock quirks
 * are taken from Linux drivers/mmc/host/sdhci-of-k1.c (GPL-2.0):
 *   Copyright (C) 2023-2025 SpacemiT (Hangzhou) Technology Co. Ltd
 *   Copyright (c) 2025 Yixun Lan <dlan@gentoo.org>
 * Standard SDHCI registers follow the SD Host Controller Simplified
 * Specification v4.20 and Haiku's MIT sdhci.h.
 *
 * Modified for Beacon/Haiku, 2026 (The Beacon Project).
 * See THIRD_PARTY.md in this directory for the exact upstream version.
 */
#ifndef _SDHCI_K1_H_
#define _SDHCI_K1_H_


#include <KernelExport.h>
#include <device_manager.h>
#include <lock.h>

#include "mmc.h"


#define SDHCI_K1_DRIVER_MODULE_NAME "busses/mmc/sdhci_k1/driver_v1"
	// Beacon M3: a second module of the same add-on for SDIO slots (the
	// RV2's AP6256 Wi-Fi on sdhci1). The SD slot keeps the first module,
	// whose SDIO hooks stay NULL, so its behaviour is unchanged.
	// The name MUST end in "/driver_v1": the device manager only offers
	// nodes to modules found with open_module_list_etc(path, "driver_v1")
	// (m3b used ".../sdio_v1" and was never asked, RV2 2026-12-08).
#define SDHCI_K1_SDIO_MODULE_NAME "busses/mmc/sdhci_k1/sdio/driver_v1"

struct IOOperation;
struct generic_io_vec;

extern device_manager_info* gDeviceManager;
extern struct mmc_bus_interface gSdhciK1BusModule;
extern struct mmc_bus_interface gSdhciK1SdioModule;

struct SdhciK1Config;
// Beacon M3 (kernel_interface.cpp): SDH1 clock, pad mux and the base clock
// of an SDIO slot; called from the SDIO start thread.
void sdhci_k1_sdio_board_bring_up(SdhciK1Config& config);
struct mmc_buffer_transfer;


// #pragma mark - standard SDHCI registers (SD Host Controller spec v4.20)


enum {
	kSdBlockSize		= 0x04,		// 16 bit
	kSdBlockCount		= 0x06,		// 16 bit
	kSdArgument			= 0x08,
	kSdTransferMode		= 0x0c,		// 16 bit, written with kSdCommand
	kSdCommand			= 0x0e,		// 16 bit
	kSdResponse0		= 0x10,
	kSdResponse1		= 0x14,
	kSdResponse2		= 0x18,
	kSdResponse3		= 0x1c,
	kSdBufferData		= 0x20,
	kSdPresentState		= 0x24,
	kSdHostControl		= 0x28,		// 8 bit
	kSdPowerControl		= 0x29,		// 8 bit
	kSdClockControl		= 0x2c,		// 16 bit
	kSdTimeoutControl	= 0x2e,		// 8 bit
	kSdSoftwareReset	= 0x2f,		// 8 bit
	kSdIntStatus		= 0x30,
	kSdIntStatusEnable	= 0x34,
	kSdIntSignalEnable	= 0x38,
	kSdAutoCmdError		= 0x3c,		// 16 bit
	kSdHostControl2		= 0x3e,		// 16 bit
	kSdCapabilities		= 0x40,
	kSdCapabilities1	= 0x44,
	kSdHostVersion		= 0xfe,		// 16 bit
};

// Transfer mode
enum {
	kSdModeBlockCountEnable	= 1 << 1,
	kSdModeAutoCmd12		= 1 << 2,
	kSdModeRead				= 1 << 4,
	kSdModeMulti			= 1 << 5,
};

// Block size register: transfer block size bits 11:0
enum {
	kSdBlockSizeMask		= 0xfff,
};

// Command register, low byte
enum {
	kSdCmdRespNone		= 0x00,
	kSdCmdResp136		= 0x01,
	kSdCmdResp48		= 0x02,
	kSdCmdResp48Busy	= 0x03,
	kSdCmdCrc			= 0x08,
	kSdCmdIndex			= 0x10,
	kSdCmdData			= 0x20,
	kSdCmdTypeAbort		= 0xc0,		// bits 7:6 = 11b: CMD12, CMD52 I/O abort
};

// Present state
enum {
	kSdPresentCmdInhibit	= 1 << 0,
	kSdPresentDatInhibit	= 1 << 1,
	kSdPresentCardInserted	= 1 << 16,
	kSdPresentCardStable	= 1 << 17,
	kSdPresentDat0			= 1 << 20,
};

// Host control 1
enum {
	kSdHost4Bit				= 1 << 1,
	kSdHostHighSpeed		= 1 << 2,
	kSdHostDmaMask			= 3 << 3,
	kSdHost8Bit				= 1 << 5,
	kSdHostCdTestLevel		= 1 << 6,
	kSdHostCdSignalSelect	= 1 << 7,
};

// Power control
enum {
	kSdPowerOn		= 1 << 0,
	kSdPower330		= 7 << 1,
};

// Clock control
enum {
	kSdClockInternalEnable	= 1 << 0,
	kSdClockInternalStable	= 1 << 1,
	kSdClockCardEnable		= 1 << 2,
	kSdClockPllEnable		= 1 << 3,
};

// Software reset
enum {
	kSdResetAll		= 1 << 0,
	kSdResetCmd		= 1 << 1,
	kSdResetData	= 1 << 2,
};

// Interrupt status / enable
enum {
	kSdIntCmdComplete		= 1 << 0,
	kSdIntTransferComplete	= 1 << 1,
	kSdIntBufferWriteReady	= 1 << 4,
	kSdIntBufferReadReady	= 1 << 5,
	kSdIntCardInt			= 1 << 8,	// SDIO card interrupt (RO, level)
	kSdIntError				= 1 << 15,
	kSdIntCmdTimeout		= 1 << 16,
	kSdIntCmdCrc			= 1 << 17,
	kSdIntCmdEndBit			= 1 << 18,
	kSdIntCmdIndex			= 1 << 19,
	kSdIntDataTimeout		= 1 << 20,
	kSdIntDataCrc			= 1 << 21,
	kSdIntDataEndBit		= 1 << 22,
	kSdIntCurrentLimit		= 1 << 23,
	kSdIntAutoCmd			= 1 << 24,
	kSdIntAdma				= 1 << 25,

	kSdIntCmdErrors			= kSdIntCmdTimeout | kSdIntCmdCrc
		| kSdIntCmdEndBit | kSdIntCmdIndex,
	kSdIntDataErrors		= kSdIntDataTimeout | kSdIntDataCrc
		| kSdIntDataEndBit | kSdIntAutoCmd | kSdIntAdma,
	kSdIntAllErrors			= 0xffff0000,
	// Beacon M1c: the only bits ever written to 0x30. Normal status bits
	// 7:0 and the spec-defined error bits 26:16. Not bit 8 (card interrupt,
	// read-only), 14:9, 15 (error summary, read-only) or 31:27 (vendor);
	// a store of 0xffffffff to 0x30 froze the RV2 (M1b).
	kSdIntW1CMask			= 0x07ff00ff,
	// Status bits we want latched. No card insert/remove (the K1 card
	// detect is a GPIO, the SDHCI CD line is not used), no card interrupt.
	kSdIntPolled			= kSdIntCmdComplete | kSdIntTransferComplete
		| kSdIntBufferWriteReady | kSdIntBufferReadReady
		| kSdIntCmdErrors | kSdIntDataTimeout | kSdIntDataCrc
		| kSdIntDataEndBit | kSdIntCurrentLimit | kSdIntAutoCmd,
};

// Host control 2
enum {
	kSdHost2Signal180		= 1 << 3,
	kSdHost2PresetEnable	= 1 << 15,
};

// Host version (low byte)
enum {
	kSdSpec300	= 2,
	kSdSpec410	= 4,
};


// #pragma mark - SpacemiT K1 vendor registers (Linux sdhci-of-k1.c)


enum {
	kK1OpExtReg			= 0x108,
	kK1OvrrdClkOen		= 1 << 11,
	kK1ForceClkOn		= 1 << 12,

	kK1LegacyCtrlReg	= 0x10c,
	kK1GenPadClkOn		= 1 << 6,

	kK1MmcCtrlReg		= 0x114,
	kK1MmcCardMode		= 1 << 12,

	kK1TxCfgReg			= 0x11c,
	kK1TxIntClkSel		= 1 << 30,

	kK1PhyCtrlReg		= 0x160,
	kK1PhyFuncEn		= 1 << 0,
	kK1PhyPllLock		= 1 << 1,

	kK1PhyPadCfgReg		= 0x178,
	kK1PhyDriveSelMask	= 0x7,
	kK1RxBiasCtrl		= 1 << 5,
	kK1PhyDriveSel4		= 4,
};


// #pragma mark - K1 clock unit (Linux ccu-k1.c, k1-syscon.h), diagnostics


enum {
	kK1ApmuBase				= 0xd4282800,
	kK1ApmuSize				= 0x400,
	kK1ApmuSdh0ClkResCtrl	= 0x054,
	kK1ApmuSdh1ClkResCtrl	= 0x058,
	kK1ApmuSdh2ClkResCtrl	= 0x0e0,
	// sdh0/1/2_clk: divider bits 10:8 (rate = parent / (div + 1)), mux
	// bits 7:5, gate bit 4.
	kK1SdhClkGate			= 1 << 4,

	kK1Sdh0Base				= 0xd4280000,
	kK1Sdh1Base				= 0xd4280800,
	kK1Sdh2Base				= 0xd4281000,
};


// #pragma mark - configuration read from the device tree


struct SdhciK1Config {
	phys_addr_t		physBase;
	size_t			physSize;
	uint32			busWidth;		// DT bus-width (1, 4, 8)
	uint32			maxHz;			// DT max-frequency, 0 = none
	uint32			dtClockHz;		// DT clk-src-freq / clock-frequency
	uint32			ccuClockHz;		// decoded from the APMU, 0 = unknown
	uint32			ccuRaw;			// raw APMU SDHx_CLK_RES_CTRL
	uint32			baseHz;			// SDHCI base clock used for dividers
	uint32			maxKhzSetting;	// driver settings max_clock_khz
	bool			sdSlot;			// SD card slot (Linux no-mmc)
	bool			nonRemovable;
	// Beacon M1b (first RV2 run froze right after the full reset was
	// started): by default keep U-Boot's controller set-up. Settings
	// "k1_full_reset on" restores the Linux-style SRST_ALL + vendor quirk
	// writes, "k1_firmware_clock on" keeps U-Boot's SD clock for good.
	bool			fullReset;
	bool			keepFirmwareClock;
	// Beacon M3: SDIO slot (Wi-Fi). Set for nodes with no-sd + no-mmc and
	// for the Orange Pi RV2's sdhci1, which its U-Boot DT leaves disabled
	// and empty.
	bool			sdio;
	bool			rv2Wifi;		// board Wi-Fi defaults applied (RV2 or
									// Jupiter, see boardName; M9)
	const char*		boardName;		// beacon_k1_board_name(), M9
	int32			wifiPowerGpio;	// module power enable, -1 = none (M9:
									// Jupiter rf-pwrseq GPIO67)
	uint32			wifiPowerPadValue;
	int32			regOnGpio;		// WL_REG_ON, -1 = none
	uint32			regOnPadValue;	// MFPR value for the WL_REG_ON pad
	bool			regOnActiveHigh;
	int32			hostWakeGpio;	// logged only, -1 = none
	bool			setupPins;		// mux the SDIO pads (RV2: GPIO15..20)
	bool			signal18;		// set host control 2 1.8 V signalling
	uint32			sdioPollUs;		// card interrupt poll period
	uint32			clockRawBefore;	// APMU SDH1 before/after the enable
	uint32			clockRawAfter;
	char			name[32];
};


// #pragma mark - host controller


class SdhciK1Host {
public:
								SdhciK1Host();
								~SdhciK1Host();

			status_t			Init(const SdhciK1Config& config);
	// Beacon M3: SDIO slots keep only the configuration here; clock, pins
	// and every register access happen later in a thread started by
	// SetScanSemaphore(), so a K1 bus hang cannot stop the device manager
	// (the SD boot volume probe).
			status_t			InitDeferred(const SdhciK1Config& config);

			status_t			SetClock(uint32 kilohertz);
			status_t			ExecuteCommand(uint8_t command,
									uint32_t argument, uint32_t* response);
			status_t			DoIO(uint8_t command, IOOperation* operation,
									bool offsetAsSectors);
			void				SetScanSemaphore(sem_id semaphore);
			void				SetBusWidth(int width);
			void				SetCardType(card_type type);
			void				TerminateBus();

	// Beacon M3: SDIO hooks (SDIO module only).
			status_t			ExecuteBufferCommand(uint8_t command,
									uint32_t argument, uint32_t* response,
									const mmc_buffer_transfer* transfer);
			void				SetSdioIrqSemaphore(sem_id semaphore);
			void				EnableSdioIrq(bool enable);
			status_t			PowerCycle();

private:
	enum ReplyType {
		kReplyNone,
		kReplyR1,
		kReplyR1b,
		kReplyR2,
		kReplyR3,
		kReplyR6,
		kReplyR7,
		kReplyInvalid,
	};

	struct DataPhase {
		bool			isWrite;
		generic_io_vec*	vecs;
		size_t			vecCount;
		size_t			vecIndex;
		size_t			vecOffset;
		uint32			blockCount;
		// Beacon M3: SDIO CMD53 moves blockSize bytes per block to or
		// from a kernel virtual buffer (vecs == NULL then).
		uint32			blockSize;
		uint8*			buffer;
	};

			uint8				_Read8(uint32 reg) const;
			uint16				_Read16(uint32 reg) const;
			uint32				_Read32(uint32 reg) const;
			void				_Write8(uint32 reg, uint8 value);
			void				_Write16(uint32 reg, uint16 value);
			void				_Write32(uint32 reg, uint32 value);

			bool				_Reset(uint8 mask, const char* what);
			void				_Heartbeat(const char* after);
			uint32				_ClearStatus(uint32 bits,
									const char* trace = NULL);
			void				_TraceWrite(const char* what, uint32 reg,
									uint32 value);
			uint32				_ClockHzFromRegister(uint16 clock) const;
			void				_K1ResetQuirks();
			bool				_PowerOn();
			status_t			_SetClockHz(uint32 hz);
			status_t			_WaitInt(uint32 mask, bigtime_t deadline,
									uint32& status);
			status_t			_WaitPresentClear(uint32 mask,
									bigtime_t timeout);
			ReplyType			_ReplyTypeFor(uint8_t command,
									uint32_t argument) const;
			status_t			_ExecuteCommandLocked(uint8_t command,
									uint32_t argument, uint32_t* response,
									DataPhase* data);
			status_t			_TransferPio(DataPhase& data,
									bigtime_t deadline);
			status_t			_CopyToVecs(DataPhase& data,
									const uint8* from, size_t length);
			status_t			_CopyFromVecs(DataPhase& data, uint8* to,
									size_t length);
			void				_RecoverFromError(uint32 status);
			void				_NoteResponse(uint8_t command,
									const uint32_t* response);
			void				_DumpState(const char* why);

	// Beacon M3: SDIO
			void				_SdioPowerSequence(const char* why,
									bigtime_t offTime);
			bool				_ProbeSdio(int tries, bigtime_t gap);
			void				_SetCardIntEnable(bool enable);
			void				_SetSignal18(bool enable, const char* why);
	static	status_t			_SdioPollThread(void* data);
	static	status_t			_SdioStartThread(void* data);
			void				_SdioStart();
			void				_SdioProbe();
			void				_SdioPollLoop();

private:
			SdhciK1Config		fConfig;
			area_id				fRegsArea;
			volatile uint8*		fRegs;
			mutex				fLock;
			sem_id				fScanSemaphore;
			card_type			fCardType;
			uint8				fSpecVersion;
			uint32				fCurrentHz;
			uint32				fBusWidth;
			int32				fTraceCommands;
			int32				fTraceIo;
			int32				fErrorReports;
			int32				fTraceClears;
			bool				fForcedCardDetect;
			bool				fReportedCard;
			bool				fClockNoted;
			char				fCardName[8];
			uint32				fMaxBlockSize;	// from capabilities
			// Beacon M3: SDIO card interrupt, polled by a host thread.
			sem_id				fSdioIrqSemaphore;
			int32				fSdioIrqEnabled;
			int32				fSdioIrqCount;
			thread_id			fSdioPollThread;
			volatile bool		fSdioQuit;
			thread_id			fSdioStartThread;
			volatile bool		fReady;		// Init() done (SDIO: in the thread)
			uint32				fBounce[512];	// one block, up to 2048 bytes
};


#endif	// _SDHCI_K1_H_
