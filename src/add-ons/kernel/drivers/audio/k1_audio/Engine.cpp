/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright 2026, The Beacon Project.
 *
 * k1_audio engine: settings, the one-time hardware bring-up (pads, clocks,
 * I2C, ES8323, PDMA), the multi_audio buffers and the stream.
 *
 * Data path (default): the multi_audio buffers are one physically
 * contiguous area below 2 GiB and the PDMA channel loops over it (one
 * descriptor per 4 KiB). The media node writes through a cached mapping,
 * so each exchange writes the buffer it just filled back to memory
 * (Zicbom flush by physical address) before the DMA reaches it. Position
 * = the channel's current source address (DSADR), polled; no interrupt.
 * Fallback ("dma off"): a kernel thread feeds the FIFO by PIO.
 *
 * New Beacon code; structure follows Beacon's pwmdac_jh7110 engine (MIT).
 */


#include "K1Audio.h"

#include <arch/riscv64/beacon_k1_board.h>

#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <FindDirectory.h>
#include <driver_settings.h>
#include <fcntl.h>
#include <kernel.h>
#include <strings.h>
#include <syscalls.h>

#include <arch/riscv64/arch_memory_attr.h>


static const phys_addr_t kDmaLimit = 0x80000000;	// K1 DMA window

static const char* const kOutputNames[AUDIO_OUTPUT_COUNT] = {
	"Headphones", "HDMI"
};
static const char* const kOutputKeys[AUDIO_OUTPUT_COUNT] = {
	"headphones", "hdmi"
};


static uint32
parse_output(const char* value)
{
	if (value == NULL)
		return AUDIO_OUTPUT_COUNT;
	if (strcasecmp(value, "hdmi") == 0)
		return AUDIO_OUTPUT_HDMI;
	if (strcasecmp(value, "headphones") == 0 || strcasecmp(value, "jack") == 0
		|| strcasecmp(value, "headphone") == 0)
		return AUDIO_OUTPUT_HEADPHONES;
	return AUDIO_OUTPUT_COUNT;
}


static uint32
parse_number(const char* value, uint32 fallback)
{
	if (value == NULL || value[0] == '\0')
		return fallback;
	char* end = NULL;
	unsigned long number = strtoul(value, &end, 0);
	return end != value ? (uint32)number : fallback;
}


K1AudioDevice::K1AudioDevice()
	:
	fLockSem(-1),
	fUseDma(true),
	fSetPins(true),
	fSetI2cTiming(true),
	fDoubleDenominator(false),
	fSwapLR(false),
	fVerbose(false),
	fDmaChannel(6),
	fCodecAddress(ES8323_DEFAULT_ADDRESS),
	fEarphoneGpio(RV2_EARPHONE_SWITCH_GPIO),
	fAttenuation(12),		// -6 dB: headphones, conservative first test
	fJackAvailable(true),
	fOutput(AUDIO_OUTPUT_HDMI),
		// RV2 default (user 2026-12-08); falls back to headphones if HDMI is
		// off ("hdmi off") or its bring-up fails, and a saved "output" wins.
	fHdmiEnabled(true),
	fHdmiPower(true),
	fHdmiAon(true),
	fHdmiValidBit(true),
	fHdmiLead(HDMI_DEFAULT_LEAD),
	fHwStatus(1),
	fAreaCount(0),
	fApmu(NULL),
	fPdma(NULL),
	fPinctrl(NULL),
	fGpio(NULL),
	fTwsi(NULL),
	fHdmiStatus(1),
	fHdmiAreaCount(0),
	fHdmiThread(-1),
	fHdmiRun(false),
	fHdmiIec(0),
	fHdmiUnderruns(0),
	fHdmiPosSource(0),
	fRateCode(B_SR_48000),
	fRateHz(48000),
	fBufferArea(-1),
	fAliasArea(-1),
	fDescArea(-1),
	fUserBase(NULL),
	fKernelBase(NULL),
	fBufferPhys(0),
	fDescs(NULL),
	fDescPhys(0),
	fBufferCount(0),
	fBufferFrames(0),
	fBufferBytes(0),
	fOwner(NULL),
	fLastOwner(NULL),
	fRunning(false),
	fSwitching(false),
	fPlayIndex(0),
	fCycle(0),
	fFramesDone(0),
	fFramesAtStart(0),
	fLateBuffers(0),
	fStartTime(0),
	fRateLogged(false),
	fPioThread(-1),
	fPioRun(false),
	fPioOffset(0),
	fPioUnderruns(0)
{
	memset(&fConfig, 0, sizeof(fConfig));
	memset(&fSspa, 0, sizeof(fSspa));
	memset(&fHdmi, 0, sizeof(fHdmi));
	for (int i = 0; i < 8; i++)
		fAreas[i] = fHdmiAreas[i] = -1;
}


K1AudioDevice::~K1AudioDevice()
{
	_Lock();
	_StopLocked();
	_DeleteBuffersLocked();
	_Unlock();
	_UnmapAll();
	if (fLockSem >= 0)
		delete_sem(fLockSem);
}


status_t
K1AudioDevice::Init(const K1AudioConfig& config)
{
	fConfig = config;
	fLockSem = create_sem(1, "k1 audio lock");
	if (fLockSem < 0)
		return fLockSem;
	_LoadSettings();
	// Beacon M9: the headphone path (ES8323 at TWSI2 0x10, I2C2/SSPA0 pads,
	// earphone switch GPIO79) is Orange Pi RV2 wiring. Other K1 boards
	// (Milk-V Jupiter: ES8316 at 0x11, not supported) get HDMI only, and
	// none of those pins are touched.
	fJackAvailable = fConfig.board == kBeaconK1BoardOrangePiRv2;
	if (!fJackAvailable) {
		fHwStatus = B_NOT_SUPPORTED;
		fOutput = AUDIO_OUTPUT_HDMI;
		SUMMARY_K1("%s: board \"%s\" is not an Orange Pi RV2: headphone jack "
			"path off (its codec is not supported), HDMI only\n", Name(),
			fConfig.model);
	}
	SUMMARY_K1("%s: driver attached (board \"%s\"%s); hardware bring-up "
		"deferred to the first open; data path %s, PDMA channel %" B_PRIu32
		"; output %s (HDMI %s)\n", Name(), fConfig.model, fConfig.dtDisabled
			? ", DT node disabled: attaching anyway" : "",
		fUseDma ? "DMA" : "PIO", fDmaChannel, kOutputKeys[fOutput],
		fHdmiEnabled ? "available" : "off in the settings file");
	return B_OK;
}


void
K1AudioDevice::_LoadSettings()
{
	void* handle = load_driver_settings(K1_AUDIO_SETTINGS);
	if (handle == NULL)
		return;
	fUseDma = get_driver_boolean_parameter(handle, "dma", true, true);
	fSetPins = get_driver_boolean_parameter(handle, "pins", true, true);
	fSetI2cTiming = get_driver_boolean_parameter(handle, "i2c_timing", true,
		true);
	fDoubleDenominator = get_driver_boolean_parameter(handle, "isccr_x2",
		false, true);
	fSwapLR = get_driver_boolean_parameter(handle, "swap_lr", false, true);
	fVerbose = get_driver_boolean_parameter(handle, "verbose", false, true);
	fDmaChannel = parse_number(get_driver_parameter(handle, "dma_channel",
		NULL, NULL), fDmaChannel);
	if (fDmaChannel >= kPdmaChannels || fDmaChannel == 15)
		fDmaChannel = 6;	// 15 is reserved for QSPI in the vendor DT
	fCodecAddress = (uint8)parse_number(get_driver_parameter(handle,
		"codec_addr", NULL, NULL), fCodecAddress);
	const char* gpio = get_driver_parameter(handle, "earphone_gpio", NULL,
		NULL);
	if (gpio != NULL && strcmp(gpio, "none") == 0)
		fEarphoneGpio = -1;
	else
		fEarphoneGpio = (int32)parse_number(gpio, fEarphoneGpio);
	fAttenuation = parse_number(get_driver_parameter(handle, "attenuation",
		NULL, NULL), fAttenuation);
	fHdmiEnabled = get_driver_boolean_parameter(handle, "hdmi", true, true);
	fHdmiPower = get_driver_boolean_parameter(handle, "hdmi_power", true,
		true);
	fHdmiAon = get_driver_boolean_parameter(handle, "hdmi_aon", true, true);
	fHdmiValidBit = get_driver_boolean_parameter(handle, "hdmi_vbit", true,
		true);
	fHdmiLead = parse_number(get_driver_parameter(handle, "hdmi_lead", NULL,
		NULL), fHdmiLead);
	if (fHdmiLead < HDMI_CHUNK_FRAMES)
		fHdmiLead = HDMI_CHUNK_FRAMES;
	if (fHdmiLead > HDMI_RING_FRAMES / 2)
		fHdmiLead = HDMI_RING_FRAMES / 2;
	uint32 output = parse_output(get_driver_parameter(handle, "output", NULL,
		NULL));
	if (output < AUDIO_OUTPUT_COUNT)
		fOutput = output;
	if (fOutput == AUDIO_OUTPUT_HDMI && !fHdmiEnabled)
		fOutput = AUDIO_OUTPUT_HEADPHONES;
	unload_driver_settings(handle);
}


// #pragma mark - bring-up


void
K1AudioDevice::_UnmapAll()
{
	for (int32 i = 0; i < fAreaCount; i++) {
		if (fAreas[i] >= 0)
			delete_area(fAreas[i]);
		fAreas[i] = -1;
	}
	fAreaCount = 0;
	for (int32 i = 0; i < fHdmiAreaCount; i++) {
		if (fHdmiAreas[i] >= 0)
			delete_area(fHdmiAreas[i]);
		fHdmiAreas[i] = -1;
	}
	fHdmiAreaCount = 0;
}


status_t
K1AudioDevice::_ActiveStatus() const
{
	return fOutput == AUDIO_OUTPUT_HDMI ? fHdmiStatus : fHwStatus;
}


status_t
K1AudioDevice::EnsureHardware()
{
	_Lock();
	status_t status = _EnsureLocked();
	_Unlock();
	return status;
}


/*!	Brings up the hardware of the selected output once. A failing HDMI
	path leaves the jack usable and vice versa.
*/
status_t
K1AudioDevice::_EnsureLocked()
{
	if (fOutput == AUDIO_OUTPUT_HDMI) {
		if (fHdmiStatus == 1) {
			fHdmiStatus = _HdmiBringUp();
			if (fHdmiStatus != B_OK) {
				ERROR_K1("%s: HDMI bring-up failed (%s); falling back to the "
					"headphone output (not saved). Settings file: "
					"kernel/drivers/%s\n", Name(), strerror(fHdmiStatus),
					K1_AUDIO_SETTINGS);
			}
		}
		if (fHdmiStatus == B_OK || fRunning || !fJackAvailable)
			return fHdmiStatus;
		// Keep the media node usable when HDMI cannot work (no display,
		// power domain stuck): play on the jack instead.
		fOutput = AUDIO_OUTPUT_HEADPHONES;
	}
	if (fHwStatus == 1) {
		fHwStatus = _BringUp();
		if (fHwStatus != B_OK) {
			ERROR_K1("%s: bring-up failed (%s); the device stays published "
				"but cannot play. Settings file: kernel/drivers/%s\n", Name(),
				strerror(fHwStatus), K1_AUDIO_SETTINGS);
		}
	}
	return fHwStatus;
}


status_t
K1AudioDevice::_BringUp()
{
	TRACE_K1("%s: bring-up start (settings: dma %s, pins %s, i2c_timing %s, "
		"codec %#04x, earphone GPIO %" B_PRId32 ", attenuation %" B_PRIu32
		"x0.5 dB%s%s)\n", Name(), fUseDma ? "on" : "off",
		fSetPins ? "on" : "off", fSetI2cTiming ? "on" : "off", fCodecAddress,
		fEarphoneGpio, fAttenuation, fDoubleDenominator ? ", isccr_x2" : "",
		fSwapLR ? ", swap_lr" : "");

	struct { const char* name; phys_addr_t base; size_t size;
		volatile uint8** regs; } blocks[] = {
		{ "k1 audio apbc", kK1ApbcBase, kK1BlockPage, &fSspa.apbc },
		{ "k1 audio mpmu", kK1MpmuBase, kK1BlockPage, &fSspa.mpmu },
		{ "k1 audio sspa0", fConfig.sspaBase, kK1BlockPage, &fSspa.sspa },
		{ "k1 audio apmu", kK1ApmuBase & ~(phys_addr_t)0xfff, kK1BlockPage,
			&fApmu },
		{ "k1 audio pdma", kK1PdmaBase, kK1PdmaSize, &fPdma },
		{ "k1 audio pinctrl", kK1PinctrlBase, kK1BlockPage, &fPinctrl },
		{ "k1 audio gpio", kK1GpioBase, kK1BlockPage, &fGpio },
		{ "k1 audio twsi2", kK1Twsi2Base, kK1BlockPage, &fTwsi },
	};
	for (size_t i = 0; i < B_COUNT_OF(blocks); i++) {
		area_id area = k1_map_block(blocks[i].name, blocks[i].base,
			blocks[i].size, *blocks[i].regs);
		if (area < 0) {
			ERROR_K1("cannot map %s at %#" B_PRIxPHYSADDR ": %s\n",
				blocks[i].name, blocks[i].base, strerror(area));
			_UnmapAll();
			return area;
		}
		fAreas[fAreaCount++] = area;
	}
	// The APMU block starts at 0xd4282800 (inside the page at 0xd4282000).
	fApmu += kK1ApmuBase & 0xfff;

	// Firmware state, read-only. The SSPA registers are only read once its
	// clock is known to run (an access to a gated block hangs the bus).
	uint32 apbcSspa = k1_read32(fSspa.apbc, kApbcSspa0);
	uint32 apbcTwsi = k1_read32(fSspa.apbc, kApbcTwsi2);
	TRACE_K1("firmware state: APBC SSPA0 %#" B_PRIx32 " TWSI2 %#" B_PRIx32
		" | ISCCR1 %#" B_PRIx32 " SYSCLK_PRE %#" B_PRIx32 " | APMU DMA %#"
		B_PRIx32 "\n", apbcSspa, apbcTwsi,
		k1_read32(fSspa.mpmu, kMpmuIsccr1),
		k1_read32(fSspa.mpmu, kMpmuSysclkPreCtrl), k1_read32(fApmu, kApmuDma));

	// 1. pads (Orange Pi RV2 vendor DT: pinctrl_i2c2_0, pinctrl_sspa0_0)
	if (fSetPins) {
		// MUX_MODE4 | EDGE_NONE | PULL_UP | PAD_1V8_DS2
		k1_pad_set(fPinctrl, 84, 0x4 | 0x40 | 0xc000 | 0x1000, "i2c2 scl");
		k1_pad_set(fPinctrl, 85, 0x4 | 0x40 | 0xc000 | 0x1000, "i2c2 sda");
		// MUX_MODE3 | EDGE_NONE | PULL_UP | PAD_1V8_DS0
		static const char* const kSspaPins[] = { "sspa0 clk", "sspa0 frm",
			"sspa0 txd", "sspa0 rxd", "sspa0 sysclk" };
		for (uint32 i = 0; i < 5; i++)
			k1_pad_set(fPinctrl, 118 + i, 0x3 | 0x40 | 0xc000, kSspaPins[i]);
	} else
		TRACE_K1("pads: left as firmware set them (pins off)\n");

	// 2. I2C2 clock, then the controller
	uint32 twsiTarget = (apbcTwsi & ~(uint32)(kApbcTwsiMuxMask
		| kApbcTwsiReset)) | kApbcTwsiGate;
	if (!fSetI2cTiming)
		twsiTarget = (apbcTwsi & ~(uint32)kApbcTwsiReset) | kApbcTwsiGate;
	TRACE_K1("clock: APBC TWSI2 %#" B_PRIx32 " -> %#" B_PRIx32 "\n", apbcTwsi,
		twsiTarget);
	if (twsiTarget != apbcTwsi) {
		k1_write32(fSspa.apbc, kApbcTwsi2, twsiTarget);
		spin(10);
	}
	TRACE_K1("clock: APBC TWSI2 now %#" B_PRIx32 "; touching TWSI2 next\n",
		k1_read32(fSspa.apbc, kApbcTwsi2));
	fI2c.SetRegisters(fTwsi);
	fI2c.LogState("before reset");
	fI2c.Reset(fSetI2cTiming);
	fI2c.LogState("after reset");

	// 3. codec
	fCodec.Setup(&fI2c, fCodecAddress, fVerbose);
	status_t status = fCodec.Probe();
	if (status != B_OK) {
		fI2c.LogState("after failed probe");
		return status;
	}
	if (fEarphoneGpio >= 0)
		k1_gpio_ensure_high(fGpio, (uint32)fEarphoneGpio, "earphone switch");

	// 4. I2S clocks + controller (MCLK must run before the codec starts
	// its state machines)
	status = k1_sspa_clock_enable(fSspa);
	if (status != B_OK)
		return status;
	status = k1_sspa_set_rate(fSspa, fRateHz, fDoubleDenominator);
	if (status != B_OK)
		ERROR_K1("clock: ISCCR1 read-back differs; continuing\n");
	TRACE_K1("i2s: clock on; reading SSPA0 registers next\n");
	k1_sspa_log(fSspa, "firmware state");
	k1_sspa_configure(fSspa, fUseDma, fSwapLR);

	status = fCodec.Init(fAttenuation);
	if (status != B_OK)
		return status;

	// settings overrides: "codec_reg <reg> <value>" lines
	void* handle = load_driver_settings(K1_AUDIO_SETTINGS);
	if (handle != NULL) {
		const driver_settings* settings = get_driver_settings(handle);
		for (int i = 0; settings != NULL && i < settings->parameter_count;
				i++) {
			const driver_parameter& parameter = settings->parameters[i];
			if (strcmp(parameter.name, "codec_reg") != 0
				|| parameter.value_count != 2)
				continue;
			fCodec.ApplyOverride((uint8)parse_number(parameter.values[0], 0),
				(uint8)parse_number(parameter.values[1], 0));
		}
		unload_driver_settings(handle);
	}

	// 5. DMA engine
	if (fUseDma) {
		status = k1_pdma_clock_enable(fApmu, fPdma, fDmaChannel);
		if (status != B_OK) {
			ERROR_K1("dma: PDMA not usable (%s); falling back to PIO\n",
				strerror(status));
			fUseDma = false;
			k1_sspa_configure(fSspa, false, fSwapLR);
		} else
			k1_pdma_log(fPdma, fDmaChannel, kPdmaI2s0TxRequest, "idle");
	}

	TRACE_K1("%s: bring-up done: ES8323 ready, SSPA0 %s, %" B_PRIu32 " Hz\n",
		Name(), fUseDma ? "DMA (PDMA)" : "PIO", fRateHz);
	return B_OK;
}


// #pragma mark - stream ownership


status_t
K1AudioDevice::ClaimStream(void* cookie)
{
	_Lock();
	status_t status = B_OK;
	if (fOwner == NULL) {
		fOwner = cookie;
		fLastOwner = cookie;
	} else if (fOwner != cookie)
		status = B_BUSY;
	_Unlock();
	return status;
}


void
K1AudioDevice::ReleaseStream(void* cookie)
{
	_Lock();
	if (fOwner == cookie) {
		_StopLocked();
		fOwner = NULL;
	}
	_Unlock();
}


void
K1AudioDevice::FreeStream(void* cookie)
{
	_Lock();
	if (fOwner == NULL && fLastOwner == cookie) {
		_DeleteBuffersLocked();
		fLastOwner = NULL;
	}
	_Unlock();
}


// #pragma mark - format


uint32
K1AudioDevice::SupportedRates() const
{
	// The HDMI audio clock is pll1_aud_24p5 / 512: 48 kHz only.
	if (fOutput == AUDIO_OUTPUT_HDMI)
		return B_SR_48000;
	return B_SR_44100 | B_SR_48000;
}


status_t
K1AudioDevice::SetRate(uint32 rateCode)
{
	uint32 hz;
	if (rateCode == B_SR_48000)
		hz = 48000;
	else if (rateCode == B_SR_44100)
		hz = 44100;
	else
		return B_BAD_VALUE;
	_Lock();
	status_t status = B_OK;
	if (hz != 48000 && fOutput == AUDIO_OUTPUT_HDMI) {
		_Unlock();
		TRACE_K1("%s: %" B_PRIu32 " Hz refused: HDMI audio runs at 48000 Hz "
			"only\n", Name(), hz);
		return B_BAD_VALUE;
	}
	if (hz != fRateHz) {
		if (fRunning)
			status = B_BUSY;
		else {
			fRateHz = hz;
			fRateCode = rateCode;
			if (fHwStatus == B_OK)
				k1_sspa_set_rate(fSspa, hz, fDoubleDenominator);
		}
	}
	_Unlock();
	return status;
}


bigtime_t
K1AudioDevice::LatencyUs() const
{
	if (fBufferFrames == 0)
		return 0;
	bigtime_t latency = (bigtime_t)fBufferFrames * 1000000 / fRateHz;
	if (fOutput == AUDIO_OUTPUT_HDMI)
		latency += (bigtime_t)fHdmiLead * 1000000 / 48000;
	return latency;
}


// #pragma mark - buffers


status_t
K1AudioDevice::CreateBuffers(uint32 count, uint32 frames)
{
	frames &= ~(uint32)(AUDIO_FRAME_ALIGN - 1);
	if (frames < AUDIO_MIN_FRAMES)
		frames = AUDIO_MIN_FRAMES;
	_Lock();
	if (fRunning) {
		_Unlock();
		return B_BUSY;
	}
	_DeleteBuffersLocked();

	fBufferBytes = frames * AUDIO_FRAME_BYTES;
	size_t size = (size_t)count * fBufferBytes;
	size = (size + B_PAGE_SIZE - 1) & ~((size_t)B_PAGE_SIZE - 1);

	// User-accessible (U-bit) pages for the media node, like every Haiku
	// audio driver; the kernel uses a second, kernel-only mapping.
	void* address = NULL;
	fBufferArea = create_area("k1 audio buffers", &address,
		B_ANY_KERNEL_ADDRESS, size, B_32_BIT_CONTIGUOUS,
		B_READ_AREA | B_WRITE_AREA | B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA);
	status_t status = fBufferArea < 0 ? fBufferArea : B_OK;
	physical_entry entry;
	if (status == B_OK)
		status = get_memory_map(address, size, &entry, 1);
	if (status == B_OK && (entry.size < size
			|| entry.address + size > kDmaLimit)) {
		ERROR_K1("buffers at %#" B_PRIxPHYSADDR " not usable for DMA\n",
			entry.address);
		status = B_NO_MEMORY;
	}
	void* alias = NULL;
	if (status == B_OK) {
		fBufferPhys = entry.address;
		fAliasArea = map_physical_memory("k1 audio buffers (kernel)",
			fBufferPhys, size, B_ANY_KERNEL_ADDRESS,
			B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, &alias);
		status = fAliasArea < 0 ? fAliasArea : B_OK;
	}
	// Descriptor page: non-cacheable (Svpbmt NC) so the DMA always sees
	// what the CPU wrote.
	void* descs = NULL;
	if (status == B_OK) {
		fDescArea = create_area("k1 audio dma descriptors", &descs,
			B_ANY_KERNEL_ADDRESS, B_PAGE_SIZE, B_32_BIT_CONTIGUOUS,
			B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA);
		status = fDescArea < 0 ? fDescArea : B_OK;
	}
	if (status == B_OK)
		status = get_memory_map(descs, B_PAGE_SIZE, &entry, 1);
	if (status == B_OK && entry.address + B_PAGE_SIZE > kDmaLimit)
		status = B_NO_MEMORY;
	if (status == B_OK && riscv_dma_non_coherent()) {
		status = riscv_dma_area_uncached(fDescArea, "k1 audio descriptors");
		if (status != B_OK) {
			ERROR_K1("cannot map the descriptor page non-cacheable: %s\n",
				strerror(status));
		}
	}
	if (status != B_OK) {
		ERROR_K1("cannot set up %" B_PRIu32 " x %" B_PRIu32 " frame buffers: "
			"%s\n", count, frames, strerror(status));
		_DeleteBuffersLocked();
		_Unlock();
		return status;
	}
	fDescs = (k1_pdma_desc*)descs;
	fDescPhys = entry.address;
	memset(alias, 0, size);
	memset(descs, 0, B_PAGE_SIZE);

	fUserBase = (uint8*)address;
	fKernelBase = (uint8*)alias;
	fBufferCount = count;
	fBufferFrames = frames;
	TRACE_K1("%" B_PRIu32 " buffers x %" B_PRIu32 " frames at phys %#"
		B_PRIxPHYSADDR ", descriptors at %#" B_PRIxPHYSADDR "\n", count, frames,
		fBufferPhys, fDescPhys);
	_Unlock();
	return B_OK;
}


void
K1AudioDevice::_DeleteBuffersLocked()
{
	if (fRunning)
		_StopLocked();
	if (fDescArea >= 0)
		delete_area(fDescArea);
	if (fAliasArea >= 0)
		delete_area(fAliasArea);
	if (fBufferArea >= 0)
		delete_area(fBufferArea);
	fDescArea = fAliasArea = fBufferArea = -1;
	fUserBase = fKernelBase = NULL;
	fDescs = NULL;
	fBufferCount = fBufferFrames = fBufferBytes = 0;
}


void*
K1AudioDevice::UserBuffer(uint32 index) const
{
	return fUserBase + (size_t)index * fBufferBytes;
}


// #pragma mark - stream


status_t
K1AudioDevice::Start()
{
	_Lock();
	if (fSwitching) {
		// SetOutput() restarts the stream itself (see WaitBuffer()).
		_Unlock();
		return B_BUSY;
	}
	status_t status = _StartLocked();
	_Unlock();
	return status;
}


void
K1AudioDevice::Stop()
{
	_Lock();
	_StopLocked();
	_Unlock();
}


/*!	\a resume: restart after an output switch; keeps the frame count (the
	media node's time base) and the buffer contents.
*/
status_t
K1AudioDevice::_StartLocked(bool resume)
{
	if (fRunning)
		return B_OK;
	status_t hwStatus = _ActiveStatus();
	if (hwStatus != B_OK)
		return hwStatus == 1 ? B_NO_INIT : hwStatus;
	if (fBufferCount == 0)
		return B_NO_INIT;

	uint32 ringBytes = fBufferCount * fBufferBytes;
	if (!resume)
		memset(fKernelBase, 0, ringBytes);
	riscv_cache_flush_physical_range(fBufferPhys, ringBytes);

	fPlayIndex = 0;
	fCycle = 0;
	if (!resume) {
		fFramesDone = 0;
		fLateBuffers = 0;
	}
	fFramesAtStart = fFramesDone;
	fRateLogged = false;
	fPioOffset = 0;
	fPioUnderruns = 0;

	if (fOutput == AUDIO_OUTPUT_HDMI) {
		status_t status = _HdmiStartLocked();
		if (status != B_OK) {
			ERROR_K1("cannot start the HDMI stream: %s\n", strerror(status));
			return status;
		}
		fStartTime = system_time();
		fRunning = true;
		TRACE_K1("stream started: HDMI, 48000 Hz, %" B_PRIu32 " x %" B_PRIu32
			" frames, lead %" B_PRIu32 " frames%s\n", fBufferCount,
			fBufferFrames, fHdmiLead, resume ? " (output switch)" : "");
		return B_OK;
	}

	k1_sspa_configure(fSspa, fUseDma, fSwapLR);
	status_t status = B_OK;
	if (fUseDma) {
		uint32 count = k1_pdma_build_ring(fDescs, (uint32)fDescPhys,
			(uint32)fBufferPhys, ringBytes,
			(uint32)(fConfig.sspaBase + kSspaData));
		TRACE_K1("dma: ring of %" B_PRIu32 " descriptors over %" B_PRIu32
			" bytes\n", count, ringBytes);
		status = k1_pdma_start(fPdma, fDmaChannel, kPdmaI2s0TxRequest,
			(uint32)fDescPhys);
	} else {
		fPioRun = true;
		fPioThread = spawn_kernel_thread(_PioThread, "k1 audio pio",
			B_REAL_TIME_PRIORITY, this);
		status = fPioThread < 0 ? fPioThread : resume_thread(fPioThread);
	}
	if (status != B_OK) {
		ERROR_K1("cannot start the %s feeder: %s\n", fUseDma ? "DMA" : "PIO",
			strerror(status));
		_StopLocked();
		return status;
	}
	TRACE_K1("i2s: enabling SSPA0 (SSE)\n");
	k1_sspa_enable(fSspa, true);
	fCodec.Start();
	fStartTime = system_time();
	fRunning = true;
	k1_sspa_log(fSspa, "running");
	TRACE_K1("stream started: %" B_PRIu32 " Hz, %" B_PRIu32 " x %" B_PRIu32
		" frames, %s\n", fRateHz, fBufferCount, fBufferFrames,
		fUseDma ? "DMA" : "PIO");
	return B_OK;
}


void
K1AudioDevice::_StopLocked()
{
	bool wasRunning = fRunning;
	fRunning = false;
	if (fOutput == AUDIO_OUTPUT_HDMI) {
		if (fHdmiStatus != B_OK || (!wasRunning && fHdmiThread < 0))
			return;
		_HdmiStopLocked();
		bigtime_t elapsed = system_time() - fStartTime;
		TRACE_K1("stream stopped after %" B_PRId64 " ms: %" B_PRId64
			" frames, %" B_PRId64 " late buffers, %" B_PRId64 " HDMI underruns\n",
			elapsed / 1000, fFramesDone - fFramesAtStart, fLateBuffers,
			fHdmiUnderruns);
		return;
	}
	if (fHwStatus != B_OK)
		return;
	if (wasRunning)
		fCodec.Stop();
	if (fPioThread >= 0) {
		fPioRun = false;
		status_t result;
		_Unlock();
		wait_for_thread(fPioThread, &result);
		_Lock();
		fPioThread = -1;
	}
	k1_sspa_enable(fSspa, false);
	if (fUseDma)
		k1_pdma_stop(fPdma, fDmaChannel, kPdmaI2s0TxRequest);
	if (wasRunning) {
		bigtime_t elapsed = system_time() - fStartTime;
		TRACE_K1("stream stopped after %" B_PRId64 " ms: %" B_PRId64
			" frames, %" B_PRId64 " late buffers, %" B_PRId64 " PIO underruns\n",
			elapsed / 1000, fFramesDone, fLateBuffers, fPioUnderruns);
	}
}


status_t
K1AudioDevice::_PioThread(void* data)
{
	K1AudioDevice* device = (K1AudioDevice*)data;
	uint32 ringBytes = device->fBufferCount * device->fBufferBytes;
	const uint32* ring = (const uint32*)device->fKernelBase;
	while (device->fPioRun) {
		uint32 offset = device->fPioOffset;
		uint32 words = (ringBytes - offset) / 4;
		if (words > 64)
			words = 64;
		uint32 pushed = k1_sspa_push(device->fSspa, ring + offset / 4, words);
		if ((k1_read32(device->fSspa.sspa, kSspaStatus)
				& kSspaStatusTxUnderrun) != 0) {
			device->fPioUnderruns++;
			k1_write32(device->fSspa.sspa, kSspaStatus, kSspaStatusTxUnderrun);
		}
		offset += pushed * 4;
		if (offset >= ringBytes)
			offset = 0;
		device->fPioOffset = offset;
		if (pushed < words)
			snooze(200);
	}
	return B_OK;
}


uint32
K1AudioDevice::_PlayOffset()
{
	if (!fUseDma || fOutput == AUDIO_OUTPUT_HDMI)
		return fPioOffset;
	uint32 source = k1_pdma_source(fPdma, fDmaChannel);
	uint32 ringBytes = fBufferCount * fBufferBytes;
	if (source < fBufferPhys || source >= fBufferPhys + ringBytes)
		return 0;
	return source - (uint32)fBufferPhys;
}


status_t
K1AudioDevice::WaitBuffer(bigtime_t& realTime, int64& frames, int32& cycle)
{
	if (!fRunning && fSwitching) {
		// Beacon: an output switch is in progress; it restarts the stream.
		bigtime_t until = system_time() + 2000000;
		while (fSwitching && system_time() < until)
			snooze(1000);
	}
	if (!fRunning) {
		status_t status = Start();
		if (status != B_OK)
			return status;
	} else if (fUseDma && fOutput == AUDIO_OUTPUT_HEADPHONES) {
		// The node has filled buffer (cycle - 1) since the last exchange:
		// write it back to memory before the DMA gets there.
		uint32 filled = (fCycle + fBufferCount - 1) % fBufferCount;
		riscv_cache_flush_physical_range(fBufferPhys
			+ (phys_addr_t)filled * fBufferBytes, fBufferBytes);
	}

	bigtime_t deadline = system_time() + 1000000;
	while (fRunning) {
		uint32 offset = _PlayOffset();
		uint32 index = offset / fBufferBytes;
		bigtime_t now = system_time();
		if (index != fPlayIndex) {
			uint32 advanced = (index + fBufferCount - fPlayIndex)
				% fBufferCount;
			if (advanced > 1)
				fLateBuffers += advanced - 1;
			fFramesDone += (int64)advanced * fBufferFrames;
			fPlayIndex = index;
			fCycle = index;
			uint32 framesIn = (offset % fBufferBytes) / AUDIO_FRAME_BYTES;
			realTime = now - (bigtime_t)framesIn * 1000000 / fRateHz;
			frames = fFramesDone;
			cycle = fCycle;
			if (!fRateLogged && now - fStartTime > 2000000) {
				fRateLogged = true;
				int64 rate = (fFramesDone - fFramesAtStart) * 1000000
					/ (now - fStartTime);
				TRACE_K1("measured rate %" B_PRId64 " Hz (nominal %" B_PRIu32
					")%s, %" B_PRId64 " late buffers\n", rate, fRateHz,
					rate > fRateHz * 3 / 2 || rate < fRateHz * 2 / 3
						? ": WRONG CLOCK, see isccr_x2 in the README" : "",
					fLateBuffers);
			}
			return B_OK;
		}
		if (now > deadline) {
			ERROR_K1("no buffer completed in 1 s (offset %" B_PRIu32 ")\n",
				offset);
			if (fOutput == AUDIO_OUTPUT_HDMI)
				k1_hdmi_log(fHdmi, "stalled");
			else {
				if (fUseDma) {
					k1_pdma_log(fPdma, fDmaChannel, kPdmaI2s0TxRequest,
						"stalled");
				}
				k1_sspa_log(fSspa, "stalled");
			}
			return B_TIMED_OUT;
		}
		uint32 left = (fBufferBytes - offset % fBufferBytes)
			/ AUDIO_FRAME_BYTES;
		bigtime_t wait = (bigtime_t)left * 1000000 / fRateHz + 100;
		if (wait > 5000)
			wait = 5000;
		if (wait < 250)
			wait = 250;
		snooze(wait);
	}
	return B_INTERRUPTED;
}


// #pragma mark - output selector (as pwmdac_jh7110)


const char*
K1AudioDevice::OutputName(uint32 output) const
{
	return output < AUDIO_OUTPUT_COUNT ? kOutputNames[output] : "?";
}


bool
K1AudioDevice::OutputAvailable(uint32 output) const
{
	if (output == AUDIO_OUTPUT_HEADPHONES)
		return fHwStatus == 1 || fHwStatus == B_OK;
	if (output == AUDIO_OUTPUT_HDMI)
		return fHdmiEnabled && (fHdmiStatus == 1 || fHdmiStatus == B_OK);
	return false;
}


status_t
K1AudioDevice::SetOutput(uint32 output, bool persist)
{
	if (output >= AUDIO_OUTPUT_COUNT)
		return B_BAD_VALUE;
	if (!OutputAvailable(output)) {
		TRACE_K1("%s: output switch to %s refused: unavailable\n", Name(),
			kOutputKeys[output]);
		return B_DEV_NOT_READY;
	}

	_Lock();
	uint32 old = fOutput;
	if (old == output) {
		_Unlock();
		return B_OK;
	}
	if (output == AUDIO_OUTPUT_HDMI && fRateHz != 48000) {
		_Unlock();
		TRACE_K1("%s: output switch to hdmi refused: the stream runs at %"
			B_PRIu32 " Hz, HDMI needs 48000 Hz\n", Name(), fRateHz);
		return B_NOT_ALLOWED;
	}
	bool running = fRunning;
	// Beacon: _StopLocked() drops the lock while it waits for the HDMI
	// feeder thread. Without this flag the media node's WaitBuffer() saw the
	// stream stopped in that gap and started it again on the old output: a
	// second HDMI feeder (2x speed), the jack never started, and the next
	// switch waited forever for a feeder told to keep running (Orange Pi
	// RV2, test-0.7.1-2026-12-10b).
	fSwitching = true;
	if (running)
		_StopLocked();
	fOutput = output;
	status_t status = _EnsureLocked();
	if (status == B_OK && fOutput != output)
		status = fHdmiStatus != B_OK ? fHdmiStatus : B_DEV_NOT_READY;
	if (status == B_OK && running)
		status = _StartLocked(true);
	if (status != B_OK) {
		ERROR_K1("%s: output switch %s -> %s failed: %s\n", Name(),
			kOutputKeys[old], kOutputKeys[output], strerror(status));
		fOutput = old;
		if (running)
			_StartLocked(true);
		fSwitching = false;
		_Unlock();
		return status;
	}
	fSwitching = false;
	_Unlock();

	TRACE_K1("%s: output switch: %s -> %s (%s)\n", Name(), kOutputKeys[old],
		kOutputKeys[output], running ? "while playing" : "idle");
	if (persist)
		_SaveOutputSetting(output);
	return B_OK;
}


/*!	Rewrites the "output" line of the driver settings file, keeping all
	other lines. Copied from Beacon's pwmdac_jh7110 Engine.cpp (MIT).
*/
void
K1AudioDevice::_SaveOutputSetting(uint32 output)
{
	char dir[B_PATH_NAME_LENGTH];
	if (find_directory(B_USER_SETTINGS_DIRECTORY, -1, true, dir,
			sizeof(dir)) != B_OK) {
		TRACE_K1("%s: cannot save output: no settings directory\n", Name());
		return;
	}
	strlcat(dir, "/kernel", sizeof(dir));
	_kern_create_dir(-1, dir, 0755);
	strlcat(dir, "/drivers", sizeof(dir));
	_kern_create_dir(-1, dir, 0755);

	char path[B_PATH_NAME_LENGTH];
	char tempPath[B_PATH_NAME_LENGTH];
	snprintf(path, sizeof(path), "%s/%s", dir, K1_AUDIO_SETTINGS);
	snprintf(tempPath, sizeof(tempPath), "%s.new", path);

	const size_t kMax = 4096;
	char* oldText = (char*)malloc(kMax + 1);
	char* newText = (char*)malloc(kMax + 64);
	if (oldText == NULL || newText == NULL) {
		free(oldText);
		free(newText);
		return;
	}
	ssize_t length = 0;
	int fd = _kern_open(-1, path, O_RDONLY, 0);
	if (fd >= 0) {
		length = _kern_read(fd, 0, oldText, kMax);
		_kern_close(fd);
		if (length < 0)
			length = 0;
	}
	oldText[length] = '\0';

	// Copy every line except "output ...".
	size_t out = 0;
	const char* line = oldText;
	while (*line != '\0') {
		const char* end = strchr(line, '\n');
		size_t lineLength = end != NULL ? (size_t)(end - line + 1)
			: strlen(line);
		const char* word = line;
		while (*word == ' ' || *word == '\t')
			word++;
		bool isOutput = strncmp(word, "output", 6) == 0
			&& (word[6] == ' ' || word[6] == '\t' || word[6] == '\n'
				|| word[6] == '\0');
		if (!isOutput && out + lineLength < kMax) {
			memcpy(newText + out, line, lineLength);
			out += lineLength;
			if (end == NULL)
				newText[out++] = '\n';
		}
		line += lineLength;
	}
	out += snprintf(newText + out, 64, "output %s\n", kOutputKeys[output]);

	status_t status = B_OK;
	fd = _kern_open(-1, tempPath, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0)
		status = fd;
	else {
		ssize_t written = _kern_write(fd, 0, newText, out);
		_kern_close(fd);
		if (written != (ssize_t)out)
			status = written < 0 ? (status_t)written : B_IO_ERROR;
		else
			status = _kern_rename(-1, tempPath, -1, path);
	}
	free(oldText);
	free(newText);
	if (status == B_OK) {
		TRACE_K1("%s: saved \"output %s\" in %s\n", Name(), kOutputKeys[output],
			path);
	} else {
		TRACE_K1("%s: cannot save output in %s: %s\n", Name(), path,
			strerror(status));
	}
}


// #pragma mark - HDMI path


status_t
K1AudioDevice::_HdmiBringUp()
{
	TRACE_K1("%s: HDMI bring-up start (settings: hdmi_power %s, hdmi_aon %s, "
		"hdmi_vbit %s, hdmi_lead %" B_PRIu32 "); RCPU firmware not used\n",
		Name(), fHdmiPower ? "on" : "off", fHdmiAon ? "on" : "off",
		fHdmiValidBit ? "on" : "off", fHdmiLead);

	volatile uint8* apmuPage = NULL;
	volatile uint8* txPage = NULL;
	volatile uint8* admaPage = NULL;
	struct { const char* name; phys_addr_t base; size_t size;
		volatile uint8** regs; } blocks[] = {
		{ "k1 hdmi audio apmu", kK1ApmuBase & ~(phys_addr_t)0xfff,
			kK1BlockPage, &apmuPage },
		{ "k1 hdmi audio apbs", kK1ApbsBase, kK1BlockPage, &fHdmi.apbs },
		{ "k1 hdmi tx", kK1HdmiTxPage, kK1BlockPage, &txPage },
		{ "k1 hdmi audio rcpu ccu", kK1RcpuCcuPage, kK1BlockPage,
			&fHdmi.rcpuCcu },
		{ "k1 hdmi adma", kK1AdmaPage, kK1BlockPage, &admaPage },
		{ "k1 hdmi audpmu", kK1AudPmuBase, kK1BlockPage, &fHdmi.audPmu },
		{ "k1 hdmi audio sram", kK1AudioSramBase, kK1AudioSramSize,
			&fHdmi.sram },
	};
	status_t status = B_OK;
	for (size_t i = 0; i < B_COUNT_OF(blocks); i++) {
		area_id area = k1_map_block(blocks[i].name, blocks[i].base,
			blocks[i].size, *blocks[i].regs);
		if (area < 0) {
			ERROR_K1("cannot map %s at %#" B_PRIxPHYSADDR ": %s\n",
				blocks[i].name, blocks[i].base, strerror(area));
			status = area;
			break;
		}
		fHdmiAreas[fHdmiAreaCount++] = area;
	}
	if (status == B_OK) {
		fHdmi.apmu = apmuPage + (kK1ApmuBase & 0xfff);
		fHdmi.hdmiTx = txPage + kK1HdmiTxOffset;
		fHdmi.adma = admaPage + kK1AdmaOffset;
		fHdmi.sspa = admaPage + kK1HdmiSspaOffset;
		k1_hdmi_options options = { fHdmiPower, fHdmiAon };
		status = k1_hdmi_power_up(fHdmi, options);
	}
	if (status != B_OK) {
		for (int32 i = 0; i < fHdmiAreaCount; i++)
			delete_area(fHdmiAreas[i]);
		for (int32 i = 0; i < 8; i++)
			fHdmiAreas[i] = -1;
		fHdmiAreaCount = 0;
		memset(&fHdmi, 0, sizeof(fHdmi));
		return status;
	}
	k1_hdmi_clear(fHdmi);
	TRACE_K1("%s: HDMI bring-up done: audio domain on, 48 kHz HDMI audio "
		"clock, ADMA idle, HPD %s\n", Name(),
		k1_hdmi_hpd(fHdmi) ? "connected" : "not connected");
	return B_OK;
}


/*!	Converts \a frames media frames from the multi_audio ring (at
	fPioOffset) into the HDMI SRAM ring, starting at absolute HDMI frame
	\a slotFrame.
*/
void
K1AudioDevice::_HdmiWrite(uint64 slotFrame, uint32 frames)
{
	uint32 ringBytes = fBufferCount * fBufferBytes;
	uint32 offset = fPioOffset;
	for (uint32 i = 0; i < frames; i++) {
		uint32 frame = *(const uint32*)(fKernelBase + offset);
		uint32 slot = (uint32)((slotFrame + i) % HDMI_RING_FRAMES);
		k1_hdmi_put_frame(fHdmi, slot * 8, frame, fHdmiIec, fHdmiValidBit);
		offset += AUDIO_FRAME_BYTES;
		if (offset >= ringBytes)
			offset = 0;
	}
	k1_io_fence();
	fPioOffset = offset;
}


status_t
K1AudioDevice::_HdmiStartLocked()
{
	if (fHdmiThread >= 0) {
		// Beacon: never two feeders on one ring (each would advance
		// fPioOffset: double speed).
		ERROR_K1("hdmi: feeder thread %" B_PRId32 " still running; not "
			"starting a second one\n", fHdmiThread);
		return B_BUSY;
	}
	if (!k1_hdmi_display_clocked(fHdmi, NULL, NULL)) {
		ERROR_K1("hdmi: the HDMI TX is no longer clocked\n");
		return B_DEV_NOT_READY;
	}
	if (!k1_hdmi_hpd(fHdmi))
		TRACE_K1("hdmi: WARNING: no HDMI sink detected (HPD low); playing "
			"anyway\n");
	k1_hdmi_clear(fHdmi);
	fHdmiIec = 0;
	fHdmiUnderruns = 0;
	fHdmiPosSource = 0;
	_HdmiWrite(0, fHdmiLead);

	k1_hdmi_audio_enable(fHdmi, true);
	status_t status = k1_hdmi_adma_start(fHdmi, HDMI_BLOCKS,
		HDMI_BLOCK_BYTES);
	if (status != B_OK) {
		k1_hdmi_audio_enable(fHdmi, false);
		return status;
	}
	fHdmiRun = true;
	fHdmiThread = spawn_kernel_thread(_HdmiThread, "k1 audio hdmi",
		B_REAL_TIME_PRIORITY, this);
	status = fHdmiThread < 0 ? fHdmiThread : resume_thread(fHdmiThread);
	if (status != B_OK) {
		fHdmiRun = false;
		fHdmiThread = -1;
		k1_hdmi_adma_stop(fHdmi);
		k1_hdmi_audio_enable(fHdmi, false);
	}
	return status;
}


void
K1AudioDevice::_HdmiStopLocked()
{
	if (fHdmiThread >= 0) {
		fHdmiRun = false;
		status_t result;
		thread_id thread = fHdmiThread;
		_Unlock();
		wait_for_thread(thread, &result);
		_Lock();
		fHdmiThread = -1;
	}
	k1_hdmi_adma_stop(fHdmi);
	k1_hdmi_audio_enable(fHdmi, false);
	k1_hdmi_clear(fHdmi);
}


/*!	HDMI feeder. The ADMA loops over the SRAM ring on its own; this thread
	keeps fHdmiLead frames written ahead of it. Position: the ADMA's live
	source address (SAR); if that does not move, the current descriptor
	pointer; if that does not move either, the clock (the stream then keeps
	time for the media node, and the trace says the ADMA is stuck).
*/
status_t
K1AudioDevice::_HdmiThread(void* data)
{
	K1AudioDevice* device = (K1AudioDevice*)data;
	const k1_hdmi_regs& regs = device->fHdmi;
	const uint32 dataPhys = kK1AudioSramBase + kK1AudioSramDataOffset;
	const uint32 ringBytes = HDMI_RING_FRAMES * 8;
	static const char* const kSources[] = { "SAR", "CUR_DESC", "clock" };

	uint64 written = device->fHdmiLead;
	uint64 played = 0;
	uint32 last = 0;
	bool haveLast = false;
	uint32 lastRaw = 0;
	bigtime_t start = system_time();
	bigtime_t lastMove = start;
	bigtime_t clockStart = start;
	uint64 clockBase = 0;
	bool reported = false;
	int32 source = 0;

	while (device->fHdmiRun) {
		bigtime_t now = system_time();
		int32 position = -1;
		uint32 raw = 0;
		if (source == 0) {
			raw = k1_hdmi_adma_source(regs);
			if (raw >= dataPhys && raw < dataPhys + ringBytes)
				position = (raw - dataPhys) / 8;
		} else if (source == 1) {
			raw = k1_hdmi_adma_current_desc(regs);
			if (raw >= kK1AudioSramBase
				&& raw < kK1AudioSramBase + kK1AudioSramDescBytes) {
				position = ((raw - kK1AudioSramBase) / kAdmaDescStride
					% HDMI_BLOCKS) * HDMI_BLOCK_FRAMES;
			}
		}
		if (source < 2) {
			if (raw != lastRaw) {
				lastMove = now;
				lastRaw = raw;
			}
			if (now - lastMove > 100000) {
				ERROR_K1("hdmi: ADMA %s %#" B_PRIx32 " not moving for 100 ms; "
					"position from %s now\n", kSources[source], raw,
					kSources[source + 1]);
				k1_hdmi_log(regs, "not moving");
				source++;
				device->fHdmiPosSource = source;
				haveLast = false;
				lastMove = now;
				clockStart = now;
				clockBase = played;
				continue;
			}
		}

		if (position >= 0) {
			if (haveLast) {
				played += ((uint32)position + HDMI_RING_FRAMES - last)
					% HDMI_RING_FRAMES;
			}
			last = (uint32)position;
			haveLast = true;
		} else if (source == 2)
			played = clockBase + (uint64)(now - clockStart) * 48 / 1000;

		if (written < played) {
			device->fHdmiUnderruns++;
			written = played + HDMI_CHUNK_FRAMES;
		}
		while (written < played + device->fHdmiLead) {
			device->_HdmiWrite(written, HDMI_CHUNK_FRAMES);
			written += HDMI_CHUNK_FRAMES;
		}

		if (!reported && now - start > 1000000) {
			reported = true;
			TRACE_K1("hdmi: first second: %" B_PRIu64 " frames played "
				"(position from %s, raw %#" B_PRIx32 "), %" B_PRId64
				" underruns\n", played, kSources[source], raw,
				device->fHdmiUnderruns);
		}
		snooze(1000);
	}
	return B_OK;
}
