/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright 2026, The Beacon Project.
 *
 * SpacemiT K1 audio driver for Beacon (M5): Orange Pi RV2 headphone jack =
 * SSPA0 I2S master -> Everest ES8323 codec (I2C2, address 0x11), fed by the
 * K1 PDMA engine (cyclic descriptor ring straight over the multi_audio
 * buffers) or, as a fallback, by a PIO thread. One multi_audio device,
 * stereo, 16-bit, 44.1/48 kHz, playback only.
 *
 * This header holds the device class and the interfaces between the parts.
 * New Beacon code; the hardware parts are in K1I2c.cpp (ISC), Es8323.cpp,
 * K1Sspa.cpp and K1Pdma.cpp (Apache-2.0), see THIRD_PARTY.md.
 */
#ifndef K1_AUDIO_H
#define K1_AUDIO_H


#include <KernelExport.h>
#include <OS.h>
#include <device_manager.h>

#include <hmulti_audio.h>

#include "K1AudioRegs.h"
#include "K1HdmiRegs.h"


#define K1_AUDIO_DRIVER_MODULE_NAME	"drivers/audio/hmulti/k1_audio/driver_v1"
#define K1_AUDIO_DEVICE_MODULE_NAME	"drivers/audio/hmulti/k1_audio/device_v1"
#define K1_AUDIO_DEVICE_ID_GENERATOR	"k1_audio/device_id"
// ~/config/settings/kernel/drivers/k1_audio
#define K1_AUDIO_SETTINGS			"k1_audio"

// Every line starts with "K1: audio:" so it is easy to grep in serial logs.
// Beacon M9: bring-up traces (every risky write, firmware state) only with
// "verbose on" in ~/config/settings/kernel/drivers/k1_audio; SUMMARY_K1
// and ERROR_K1 lines always.
extern "C" bool k1_audio_verbose(void);
#define SUMMARY_K1(x...)	dprintf("K1: audio: " x)
#define TRACE_K1(x...)		do { if (k1_audio_verbose()) dprintf("K1: audio: " x); } while (false)
#define ERROR_K1(x...)		dprintf("K1: audio: ERROR: " x)

#define AUDIO_MIN_BUFFERS			2
#define AUDIO_MAX_BUFFERS			4
#define AUDIO_DEFAULT_FRAMES		1024
#define AUDIO_MIN_FRAMES			256
#define AUDIO_MAX_FRAMES			8192
#define AUDIO_FRAME_ALIGN			16		// 64 bytes: whole DMA bursts
#define AUDIO_FRAME_BYTES			4		// S16 stereo, one FIFO word
#define AUDIO_DMA_CHUNK				4096	// bytes per PDMA descriptor
#define AUDIO_MAX_DESCS				\
	(AUDIO_MAX_BUFFERS * AUDIO_MAX_FRAMES * AUDIO_FRAME_BYTES / AUDIO_DMA_CHUNK)

#define ES8323_DEFAULT_ADDRESS		0x11
#define RV2_EARPHONE_SWITCH_GPIO	79		// es8323 earphone-sw-gpio (high)


// #pragma mark - low-level helpers (K1Board.cpp)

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
k1_read32(volatile uint8* base, uint32 offset)
{
	uint32 value = *(volatile uint32*)(base + offset);
	k1_io_fence();
	return value;
}


static inline void
k1_write32(volatile uint8* base, uint32 offset, uint32 value)
{
	k1_io_fence();
	*(volatile uint32*)(base + offset) = value;
	k1_io_fence();
}


area_id	k1_map_block(const char* name, phys_addr_t base, size_t size,
			volatile uint8*& regs);
bool	k1_pad_set(volatile uint8* pinctrl, uint32 pin, uint32 value,
			const char* what);
// Drives a GPIO high as an output unless it already is; logs before/after.
bool	k1_gpio_ensure_high(volatile uint8* gpio, uint32 pin, const char* what);


// #pragma mark - I2C master (K1I2c.cpp, ISC)

class K1I2c {
public:
							K1I2c() : fRegs(NULL) {}
			void			SetRegisters(volatile uint8* regs) { fRegs = regs; }
			void			Reset(bool setTiming);
			void			LogState(const char* when);
			status_t		Probe(uint8 address);
			status_t		WriteRegister(uint8 address, uint8 reg,
								uint8 value);
			status_t		ReadRegister(uint8 address, uint8 reg,
								uint8& value);

private:
			status_t		_WaitState(uint32 mask, uint32 value,
								const char* what);
			status_t		_Start(uint8 address, bool read);
			status_t		_WriteByte(uint8 value, bool stop);
			status_t		_ReadByte(uint8& value, bool last);
			void			_Stop();
			void			_Acquire();
			void			_Release();

			volatile uint8*	fRegs;
};


// #pragma mark - ES8323 codec (Es8323.cpp, Apache-2.0)

class Es8323 {
public:
							Es8323() : fI2c(NULL), fAddress(0),
								fVerbose(false) {}
			void			Setup(K1I2c* i2c, uint8 address, bool verbose)
								{ fI2c = i2c; fAddress = address;
								  fVerbose = verbose; }
			status_t		Probe();
			status_t		Init(uint32 attenuationHalfDb);
			status_t		ApplyOverride(uint8 reg, uint8 value);
			status_t		Start();	// power the outputs, unmute
			status_t		Stop();		// mute
			void			Dump(const char* when);

private:
			status_t		_Write(uint8 reg, uint8 value);
			status_t		_Read(uint8 reg, uint8& value);

			K1I2c*			fI2c;
			uint8			fAddress;
			bool			fVerbose;
};


// #pragma mark - SSPA0 I2S + clocks (K1Sspa.cpp, Apache-2.0)

struct k1_sspa_regs {
	volatile uint8*	apbc;
	volatile uint8*	mpmu;
	volatile uint8*	sspa;
};

status_t	k1_sspa_clock_enable(const k1_sspa_regs& regs);
status_t	k1_sspa_set_rate(const k1_sspa_regs& regs, uint32 hz,
				bool doubleDenominator);
void		k1_sspa_configure(const k1_sspa_regs& regs, bool dma, bool swapLR);
void		k1_sspa_enable(const k1_sspa_regs& regs, bool enable);
uint32		k1_sspa_push(const k1_sspa_regs& regs, const uint32* frames,
				uint32 count);
void		k1_sspa_log(const k1_sspa_regs& regs, const char* when);


// #pragma mark - PDMA (K1Pdma.cpp, Apache-2.0)

status_t	k1_pdma_clock_enable(volatile uint8* apmu, volatile uint8* pdma,
				uint32 channel);
uint32		k1_pdma_build_ring(k1_pdma_desc* descs, uint32 descsPhys,
				uint32 bufferPhys, uint32 bufferBytes, uint32 targetPhys);
status_t	k1_pdma_start(volatile uint8* pdma, uint32 channel,
				uint32 request, uint32 descsPhys);
void		k1_pdma_stop(volatile uint8* pdma, uint32 channel,
				uint32 request);
uint32		k1_pdma_source(volatile uint8* pdma, uint32 channel);
void		k1_pdma_log(volatile uint8* pdma, uint32 channel,
				uint32 request, const char* when);


// #pragma mark - HDMI audio (K1Hdmi.cpp, Apache-2.0)

struct k1_hdmi_regs {
	volatile uint8*	apmu;		// 0xd4282800 (shared with the jack path)
	volatile uint8*	apbs;		// 0xd4090000
	volatile uint8*	hdmiTx;		// 0xc0400500
	volatile uint8*	rcpuCcu;	// 0xc0882000
	volatile uint8*	adma;		// 0xc0883800
	volatile uint8*	sspa;		// 0xc0883900 (HDMI SSPA)
	volatile uint8*	audPmu;		// 0xc088c000
	volatile uint8*	sram;		// 0xc08d0000, 16 KiB
};

struct k1_hdmi_options {
	bool			power;		// may power the audio domain
	bool			aon;		// may set the AON peripheral clocks (0xff)
};

bool		k1_hdmi_display_clocked(const k1_hdmi_regs& regs, uint32* clock,
				uint32* power);
status_t	k1_hdmi_power_up(const k1_hdmi_regs& regs,
				const k1_hdmi_options& options);
void		k1_hdmi_log(const k1_hdmi_regs& regs, const char* when);
bool		k1_hdmi_hpd(const k1_hdmi_regs& regs);
void		k1_hdmi_audio_enable(const k1_hdmi_regs& regs, bool enable);
status_t	k1_hdmi_adma_start(const k1_hdmi_regs& regs, uint32 blocks,
				uint32 blockBytes);
void		k1_hdmi_adma_stop(const k1_hdmi_regs& regs);
uint32		k1_hdmi_adma_source(const k1_hdmi_regs& regs);
uint32		k1_hdmi_adma_current_desc(const k1_hdmi_regs& regs);
void		k1_hdmi_put_frame(const k1_hdmi_regs& regs, uint32 offset,
				uint32 frame, uint32& iec, bool validBit);
void		k1_hdmi_clear(const k1_hdmi_regs& regs);

// HDMI SRAM ring: 4 blocks of 480 frames (10 ms) x 2 words x 4 bytes
#define HDMI_BLOCKS					4
#define HDMI_BLOCK_FRAMES			480
#define HDMI_BLOCK_BYTES			(HDMI_BLOCK_FRAMES * 8)
#define HDMI_RING_FRAMES			(HDMI_BLOCKS * HDMI_BLOCK_FRAMES)
#define HDMI_DEFAULT_LEAD			480		// frames written ahead of the ADMA
#define HDMI_CHUNK_FRAMES			96		// 2 ms per write burst

enum {
	AUDIO_OUTPUT_HEADPHONES = 0,
	AUDIO_OUTPUT_HDMI,
	AUDIO_OUTPUT_COUNT
};


// #pragma mark - the device

struct K1AudioConfig {
	phys_addr_t		sspaBase;
	char			name[32];
	char			model[64];		// root "model" of the DT (may be empty)
	bool			dtDisabled;
	uint32			board;			// kBeaconK1Board* (M9): the ES8323 jack
									// path only runs on the Orange Pi RV2
};


class K1AudioDevice {
public:
							K1AudioDevice();
							~K1AudioDevice();

			status_t		Init(const K1AudioConfig& config);
			const char*		Name() const { return fConfig.name; }

			// Hardware bring-up runs once, on the first open (normally the
			// media server after login), never on the boot path.
			status_t		EnsureHardware();

			status_t		ClaimStream(void* cookie);
			void			ReleaseStream(void* cookie);
			void			FreeStream(void* cookie);

			// Output selector (Headphones / HDMI), as pwmdac_jh7110.
			uint32			Output() const { return fOutput; }
			const char*		OutputName(uint32 output) const;
			bool			OutputAvailable(uint32 output) const;
			status_t		SetOutput(uint32 output, bool persist);

			status_t		SetRate(uint32 rateCode);
			uint32			RateCode() const { return fRateCode; }
			uint32			SupportedRates() const;
			bigtime_t		LatencyUs() const;

			status_t		CreateBuffers(uint32 count, uint32 frames);
			uint32			BufferFrames() const { return fBufferFrames; }
			void*			UserBuffer(uint32 index) const;

			status_t		Start();
			void			Stop();
			status_t		WaitBuffer(bigtime_t& realTime, int64& frames,
								int32& cycle);

private:
			void			_LoadSettings();
			void			_SaveOutputSetting(uint32 output);
			status_t		_BringUp();
			status_t		_HdmiBringUp();
			status_t		_ActiveStatus() const;
			status_t		_EnsureLocked();
			status_t		_HdmiStartLocked();
			void			_HdmiStopLocked();
			static status_t	_HdmiThread(void* data);
			void			_HdmiWrite(uint64 slotFrame, uint32 frames);
			void			_UnmapAll();
			status_t		_StartLocked(bool resume = false);
			void			_StopLocked();
			void			_DeleteBuffersLocked();
			uint32			_PlayOffset();
			static status_t	_PioThread(void* data);
			void			_Lock() { acquire_sem(fLockSem); }
			void			_Unlock() { release_sem(fLockSem); }

			K1AudioConfig	fConfig;
			sem_id			fLockSem;

			// settings
			bool			fUseDma;
			bool			fSetPins;
			bool			fSetI2cTiming;
			bool			fDoubleDenominator;
			bool			fSwapLR;
			bool			fVerbose;
			uint32			fDmaChannel;
			uint8			fCodecAddress;
			int32			fEarphoneGpio;	// < 0 = leave alone
			uint32			fAttenuation;	// DAC attenuation, 0.5 dB steps
			bool			fJackAvailable;	// M9: ES8323 jack wired (RV2 only)
			uint32			fOutput;		// AUDIO_OUTPUT_*
			bool			fHdmiEnabled;	// settings "hdmi off" = unavailable
			bool			fHdmiPower;
			bool			fHdmiAon;
			bool			fHdmiValidBit;
			uint32			fHdmiLead;		// frames

			// hardware
			status_t		fHwStatus;		// 1 = not tried yet
			area_id			fAreas[8];
			int32			fAreaCount;
			k1_sspa_regs	fSspa;
			volatile uint8*	fApmu;
			volatile uint8*	fPdma;
			volatile uint8*	fPinctrl;
			volatile uint8*	fGpio;
			volatile uint8*	fTwsi;
			K1I2c			fI2c;
			Es8323			fCodec;

			// HDMI path
			status_t		fHdmiStatus;	// 1 = not tried yet
			area_id			fHdmiAreas[8];
			int32			fHdmiAreaCount;
			k1_hdmi_regs	fHdmi;
			thread_id		fHdmiThread;
			volatile bool	fHdmiRun;
			uint32			fHdmiIec;
			int64			fHdmiUnderruns;
			int32			fHdmiPosSource;	// 0 SAR, 1 CUR_DESC, 2 timer

			uint32			fRateCode;
			uint32			fRateHz;

			// buffers (one contiguous area < 2 GiB = the DMA ring)
			area_id			fBufferArea;
			area_id			fAliasArea;
			area_id			fDescArea;
			uint8*			fUserBase;
			uint8*			fKernelBase;
			phys_addr_t		fBufferPhys;
			k1_pdma_desc*	fDescs;
			phys_addr_t		fDescPhys;
			uint32			fBufferCount;
			uint32			fBufferFrames;
			uint32			fBufferBytes;

			void*			fOwner;
			void*			fLastOwner;

			// stream state
			bool			fRunning;
			volatile bool	fSwitching;
				// Beacon: SetOutput() is between stop and restart (and may
				// have dropped the lock to wait for a feeder thread):
				// WaitBuffer() must wait, not start a stream of its own.
			uint32			fPlayIndex;
			int32			fCycle;
			int64			fFramesDone;
			int64			fFramesAtStart;
			int64			fLateBuffers;
			bigtime_t		fStartTime;
			bool			fRateLogged;
			thread_id		fPioThread;
			volatile bool	fPioRun;
			volatile uint32	fPioOffset;
			int64			fPioUnderruns;
};


extern device_manager_info* gDeviceManager;

status_t k1_audio_multi_control(K1AudioDevice* device, void* cookie,
	uint32 op, void* arg, size_t length);


#endif	// K1_AUDIO_H
