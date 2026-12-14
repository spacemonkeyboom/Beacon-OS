/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Copyright 2026, The Beacon Project.
 *
 * K1 HDMI audio path for Beacon's k1_audio driver (M8): audio power
 * domain and clocks, the HDMI audio clock (48 kHz), the "ADMA" cyclic
 * descriptor ring from the audio SRAM to the HDMI SSPA FIFO, the HDMI TX
 * audio enable bit and the hdmi-sample word format. All of it is driven
 * from the application CPU; the RCPU firmware (esos.elf) is NOT booted:
 * its adma service only enables the ADMA interrupt, which is wired to the
 * RCPU, and forwards each period-done interrupt as an RPMsg "#" message
 * (read from the esos.elf disassembly, see README.md). Beacon polls the
 * ADMA's live source address instead.
 *
 * Adapted from (Apache-2.0, see THIRD_PARTY.md):
 *  - RT-Thread bsp/spacemit/dm/audio/spacemit-snd-sspa.c (RT-Thread
 *    Development Team, GuEe-GUI 2024): spacemit_hdmi_audio_start()/stop()
 *    (HDMI audio clock 48 kHz, reset, clock-ready check, TX audio enable
 *    read-modify-write), spacemit_adma_start()/abort_hw()/build_ring()
 *    (register order, control word, ABORT before CH_EN, descriptor ring).
 *  - RT-Thread pmdomain/pm-domain-k1x.c (same copyright):
 *    spacemit_pd_power_on() hardware-mode branch (auto_pwr_on + hw_mode,
 *    300 us, poll the status bit).
 *  - RT-Thread soc/k1x-rproc.c: spacemit_rproc_prepare()/start() (RCPU core
 *    held with BOOTUP = 0, AON peripheral clocks 0xff, audio APB 122.88 MHz).
 * Modified for Beacon: Haiku types, no RCPU/RPMsg, polled position,
 * traces before and after every risky access, settings-driven skips.
 * Sample word layout and parity range: facts from the vendor Linux
 * ky-snd-pcm-dma.c hdmi_reformat() (GPL-2.0, no code copied).
 */


#include "K1Audio.h"

#include <stdio.h>


static inline uint32
apmu_read(const k1_hdmi_regs& regs, uint32 offset)
{
	return k1_read32(regs.apmu, offset);
}


bool
k1_hdmi_display_clocked(const k1_hdmi_regs& regs, uint32* clock,
	uint32* power)
{
	uint32 value = apmu_read(regs, kApmuHdmiClkRes);
	uint32 status = apmu_read(regs, kApmuPowerStatus);
	if (clock != NULL)
		*clock = value;
	if (power != NULL)
		*power = status;
	return (value & kHdmiMclkGate) != 0 && (value & kHdmiTxReset) != 0;
}


static uint32
audio_clock_khz(uint32 clockRes)
{
	static const uint32 kParentsKhz[] = { 245760, 307200, 409600 };
	uint32 mux = (clockRes >> kAudioClkMuxShift) & 0x7;
	uint32 div = ((clockRes >> kAudioClkDivShift) & 0x7) + 1;
	if (mux >= B_COUNT_OF(kParentsKhz))
		return 0;
	return kParentsKhz[mux] / div;
}


void
k1_hdmi_log(const k1_hdmi_regs& regs, const char* when)
{
	if (regs.adma == NULL)
		return;
	volatile uint8* adma = regs.adma;
	TRACE_K1("hdmi: ADMA %s: BCR %#" B_PRIx32 " SAR %#" B_PRIx32 " DAR %#"
		B_PRIx32 " NDR %#" B_PRIx32 " DCR %#" B_PRIx32 " CUR %#" B_PRIx32
		" IER %#" B_PRIx32 " ISR %#" B_PRIx32 " | ctrl %#" B_PRIx32
		" clk %#" B_PRIx32 " | TX audio %#" B_PRIx32 " status %#" B_PRIx32
		"\n", when,
		k1_read32(adma, kAdmaByteCount), k1_read32(adma, kAdmaSource),
		k1_read32(adma, kAdmaDest), k1_read32(adma, kAdmaNextDesc),
		k1_read32(adma, kAdmaControl), k1_read32(adma, kAdmaCurrentDesc),
		k1_read32(adma, kAdmaIntEnable), k1_read32(adma, kAdmaIntStatus),
		k1_read32(regs.rcpuCcu, kRcpuHdmiAdmaCtrl),
		k1_read32(regs.rcpuCcu, kRcpuHdmiClkRst),
		k1_read32(regs.hdmiTx, kHdmiTxAudioEnable),
		k1_read32(regs.hdmiTx, kHdmiTxPhyStatus));
}


bool
k1_hdmi_hpd(const k1_hdmi_regs& regs)
{
	return (k1_read32(regs.hdmiTx, kHdmiTxPhyStatus) & kHdmiTxHpd) != 0;
}


/*!	Powers the audio subsystem and the HDMI audio clock without releasing
	the RCPU core. Every step reads first, writes only what is missing and
	traces before touching a block that hangs the bus when it is off.
*/
status_t
k1_hdmi_power_up(const k1_hdmi_regs& regs, const k1_hdmi_options& options)
{
	// 0. The HDMI TX itself must be clocked (U-Boot's display set-up),
	// otherwise even reading it hangs the bus.
	uint32 hdmiClock, power;
	bool displayOn = k1_hdmi_display_clocked(regs, &hdmiClock, &power);
	uint32 pwrCtrl = apmu_read(regs, kApmuAudioPwrCtrl);
	uint32 clockRes = apmu_read(regs, kApmuAudioClkRes);
	uint32 spare = k1_read32(regs.apbs, kApbsSpare2);
	TRACE_K1("hdmi: firmware state: APMU power status %#" B_PRIx32
		" (audio %s, HDMI %s) | AUDIO_PWR_CTRL %#" B_PRIx32 " | AUDIO_CLK_RES %#"
		B_PRIx32 " (%" B_PRIu32 " kHz) | HDMI_CLK_RES %#" B_PRIx32 " | SPARE2 %#"
		B_PRIx32 "\n", power, (power & (kAudioPwrStat | kAudioHwPwrStat)) != 0
			? "on" : "off", (power & kHdmiHwPwrStat) != 0 ? "on" : "off",
		pwrCtrl, clockRes, audio_clock_khz(clockRes), hdmiClock, spare);
	if (!displayOn) {
		ERROR_K1("hdmi: HDMI TX clock gated or held in reset (HDMI_CLK_RES %#"
			B_PRIx32 "): no display set up by the firmware; HDMI audio off\n",
			hdmiClock);
		return B_DEV_NOT_READY;
	}
	TRACE_K1("hdmi: HDMI TX clocked; reading it next\n");
	uint32 txStatus = k1_read32(regs.hdmiTx, kHdmiTxPhyStatus);
	TRACE_K1("hdmi: TX status %#" B_PRIx32 " (HPD %s), audio %#" B_PRIx32
		", mode %#" B_PRIx32 "\n", txStatus,
		(txStatus & kHdmiTxHpd) != 0 ? "connected" : "NOT connected",
		k1_read32(regs.hdmiTx, kHdmiTxAudioEnable),
		k1_read32(regs.hdmiTx, kHdmiTxMode));

	// 1. Audio power domain (hardware mode).
	if ((power & (kAudioPwrStat | kAudioHwPwrStat)) == 0) {
		if (!options.power) {
			ERROR_K1("hdmi: audio power domain is off and hdmi_power is off\n");
			return B_DEV_NOT_READY;
		}
		uint32 target = pwrCtrl | kAudioPwrAutoOn | kAudioPwrHwMode;
		TRACE_K1("hdmi: power: AUDIO_PWR_CTRL %#" B_PRIx32 " -> %#" B_PRIx32
			"\n", pwrCtrl, target);
		k1_write32(regs.apmu, kApmuAudioPwrCtrl, target);
		spin(300);
		bigtime_t start = system_time();
		do {
			power = apmu_read(regs, kApmuPowerStatus);
			if ((power & (kAudioPwrStat | kAudioHwPwrStat)) != 0)
				break;
			spin(5);
		} while (system_time() - start < 50000);
		TRACE_K1("hdmi: power: status now %#" B_PRIx32 ", AUDIO_PWR_CTRL %#"
			B_PRIx32 "\n", power, apmu_read(regs, kApmuAudioPwrCtrl));
		if ((power & (kAudioPwrStat | kAudioHwPwrStat)) == 0) {
			ERROR_K1("hdmi: audio power domain did not come up\n");
			return B_TIMED_OUT;
		}
	}

	// 2. PLL1 audio taps (245.76 MHz for the audio bus, 24.576 MHz for the
	// HDMI audio clock).
	uint32 spareTarget = spare | kSpare2Pll1Aud245p7 | kSpare2Pll1Aud24p5;
	if (spareTarget != spare) {
		TRACE_K1("hdmi: clock: SPARE2 %#" B_PRIx32 " -> %#" B_PRIx32 "\n",
			spare, spareTarget);
		k1_write32(regs.apbs, kApbsSpare2, spareTarget);
		spin(10);
	}

	// 3. audio_clk gate, then the audio subsystem out of reset. The RCPU
	// core stays held: ESOS_BOOTUP is 0 after reset and never written 1.
	uint32 clockTarget = clockRes | kAudioClkGate;
	if (clockTarget != clockRes) {
		TRACE_K1("hdmi: clock: AUDIO_CLK_RES %#" B_PRIx32 " -> %#" B_PRIx32
			" (gate)\n", clockRes, clockTarget);
		k1_write32(regs.apmu, kApmuAudioClkRes, clockTarget);
		spin(10);
	}
	if ((clockTarget & kAudioSysReset) != kAudioSysReset) {
		uint32 value = clockTarget | kAudioSysReset;
		TRACE_K1("hdmi: reset: AUDIO_CLK_RES %#" B_PRIx32 " -> %#" B_PRIx32
			" (audio subsystem out of reset)\n", clockTarget, value);
		k1_write32(regs.apmu, kApmuAudioClkRes, value);
		spin(50);
	}
	clockRes = apmu_read(regs, kApmuAudioClkRes);
	TRACE_K1("hdmi: clock: AUDIO_CLK_RES now %#" B_PRIx32 " (%" B_PRIu32
		" kHz); touching AUDPMU next\n", clockRes, audio_clock_khz(clockRes));

	// 4. AUDPMU: RCPU boot state, AON peripheral clocks, audio APB divider.
	uint32 aon = k1_read32(regs.audPmu, kAudPmuAonClkRst);
	uint32 boot = k1_read32(regs.audPmu, kAudPmuBootUp);
	uint32 bus = k1_read32(regs.audPmu, kAudPmuBusClk);
	TRACE_K1("hdmi: AUDPMU: AON %#" B_PRIx32 " BOOTUP %#" B_PRIx32 " BUS %#"
		B_PRIx32 "%s\n", aon, boot, bus, boot != 0
			? " (RCPU core released by firmware: left alone)" : " (RCPU held)");
	if (options.aon && (aon & 0xff) != 0xff) {
		TRACE_K1("hdmi: AUDPMU: AON %#" B_PRIx32 " -> %#" B_PRIx32 "\n", aon,
			aon | 0xff);
		k1_write32(regs.audPmu, kAudPmuAonClkRst, aon | 0xff);
		spin(10);
	}
	if ((bus & kAudBusApbDivMask) == 0 && audio_clock_khz(clockRes) > 200000) {
		uint32 value = (bus & ~(uint32)kAudBusApbDivMask)
			| (1 << kAudBusApbDivShift);
		TRACE_K1("hdmi: AUDPMU: BUS %#" B_PRIx32 " -> %#" B_PRIx32
			" (audio APB /2)\n", bus, value);
		k1_write32(regs.audPmu, kAudPmuBusClk, value);
		spin(10);
	}

	// 5. HDMI audio clock: pll1_aud_24p5 / 512 = 48 kHz, gates, reset.
	TRACE_K1("hdmi: touching the rcpu CCU next\n");
	uint32 hdmiAudio = k1_read32(regs.rcpuCcu, kRcpuHdmiClkRst);
	uint32 rate = (hdmiAudio & ~(uint32)(kHdmiClkDivMask | kHdmiClkMuxMask))
		| ((kHdmiClk48kDiv - 1) << kHdmiClkDivShift) | kHdmiClkGates;
	TRACE_K1("hdmi: clock: RCPU_HDMI_CLK_RST %#" B_PRIx32 " -> %#" B_PRIx32
		" -> %#" B_PRIx32 " (48 kHz, then out of reset)\n", hdmiAudio, rate,
		rate | kHdmiClkReset);
	if (rate != hdmiAudio) {
		k1_write32(regs.rcpuCcu, kRcpuHdmiClkRst, rate);
		spin(10);
	}
	k1_write32(regs.rcpuCcu, kRcpuHdmiClkRst, rate | kHdmiClkReset);
	spin(10);
	hdmiAudio = k1_read32(regs.rcpuCcu, kRcpuHdmiClkRst);
	TRACE_K1("hdmi: clock: RCPU_HDMI_CLK_RST now %#" B_PRIx32 "\n", hdmiAudio);
	if ((hdmiAudio & kHdmiClkReady) != kHdmiClkReady) {
		ERROR_K1("hdmi: HDMI audio clock not ready\n");
		return B_IO_ERROR;
	}

	// 6. ADMA and HDMI SSPA state (read-only), stop a left-over channel.
	TRACE_K1("hdmi: reading the ADMA and HDMI SSPA next\n");
	k1_hdmi_log(regs, "firmware state");
	TRACE_K1("hdmi: SSPA 84..9c: %#" B_PRIx32 " %#" B_PRIx32 " %#" B_PRIx32
		" %#" B_PRIx32 " %#" B_PRIx32 " %#" B_PRIx32 " %#" B_PRIx32 "\n",
		k1_read32(regs.sspa, 0x84), k1_read32(regs.sspa, 0x88),
		k1_read32(regs.sspa, 0x8c), k1_read32(regs.sspa, 0x90),
		k1_read32(regs.sspa, 0x94), k1_read32(regs.sspa, 0x98),
		k1_read32(regs.sspa, 0x9c));
	if ((k1_read32(regs.adma, kAdmaControl) & kAdmaEnable) != 0)
		k1_hdmi_adma_stop(regs);
	return B_OK;
}


void
k1_hdmi_audio_enable(const k1_hdmi_regs& regs, bool enable)
{
	uint32 value = k1_read32(regs.hdmiTx, kHdmiTxAudioEnable);
	uint32 target = enable ? value | kHdmiTxAudioEnableBit
		: value & ~(uint32)kHdmiTxAudioEnableBit;
	if (target != value)
		k1_write32(regs.hdmiTx, kHdmiTxAudioEnable, target);
	TRACE_K1("hdmi: TX audio %#" B_PRIx32 " -> %#" B_PRIx32 "\n", value,
		k1_read32(regs.hdmiTx, kHdmiTxAudioEnable));
}


/*!	Builds \a blocks descriptors (one per block of \a blockBytes) over the
	SRAM data area and starts the channel towards the HDMI SSPA FIFO.
*/
status_t
k1_hdmi_adma_start(const k1_hdmi_regs& regs, uint32 blocks, uint32 blockBytes)
{
	if (blocks == 0 || blocks * kAdmaDescStride > kK1AudioSramDescBytes
		|| blocks * blockBytes > kK1AudioSramDataBytes)
		return B_BAD_VALUE;

	volatile uint8* adma = regs.adma;
	uint32 control = k1_read32(adma, kAdmaControl);
	if ((control & kAdmaEnable) != 0) {
		k1_write32(adma, kAdmaControl, control | kAdmaAbort);
		spin(500);
		k1_write32(adma, kAdmaControl, control & ~(uint32)kAdmaEnable);
	}
	k1_write32(adma, kAdmaIntEnable, 0);
	k1_write32(adma, kAdmaIntStatus, 0);

	for (uint32 i = 0; i < blocks; i++) {
		uint32 desc = i * kAdmaDescStride;
		uint32 next = kK1AudioSramBase + ((i + 1) % blocks) * kAdmaDescStride;
		k1_write32(regs.sram, desc + kAdmaDescByteCount, blockBytes);
		k1_write32(regs.sram, desc + kAdmaDescSource,
			kK1AudioSramBase + kK1AudioSramDataOffset + i * blockBytes);
		k1_write32(regs.sram, desc + kAdmaDescDest, kK1HdmiSspaFifoPhys);
		k1_write32(regs.sram, desc + kAdmaDescNext, next);
	}
	TRACE_K1("hdmi: ADMA desc[0]: BCR %#" B_PRIx32 " SAR %#" B_PRIx32 " DAR %#"
		B_PRIx32 " NDR %#" B_PRIx32 " (%" B_PRIu32 " x %" B_PRIu32 " bytes)\n",
		k1_read32(regs.sram, kAdmaDescByteCount),
		k1_read32(regs.sram, kAdmaDescSource),
		k1_read32(regs.sram, kAdmaDescDest),
		k1_read32(regs.sram, kAdmaDescNext), blocks, blockBytes);

	control = kAdmaSampleBits32 | kAdmaAbort | kAdmaDestHold
		| kAdmaSourceIncrement;	// hdmi-sample: no unpack
	k1_write32(adma, kAdmaNextDesc, kK1AudioSramBase);
	k1_write32(adma, kAdmaControl, control);
	k1_write32(regs.rcpuCcu, kRcpuHdmiAdmaCtrl, kHdmiAdmaCtrlEnable);
	k1_write32(adma, kAdmaDest, kK1HdmiSspaFifoPhys);
	k1_write32(adma, kAdmaIntEnable, 1);

	// ABORT is a self-clearing command bit: read DCR back so it is not set
	// together with CH_EN.
	control = k1_read32(adma, kAdmaControl);
	TRACE_K1("hdmi: ADMA enabling channel (DCR %#" B_PRIx32 ")\n", control);
	k1_write32(adma, kAdmaControl,
		control | kAdmaFetchNextDesc | kAdmaEnable);
	k1_hdmi_log(regs, "started");
	return B_OK;
}


void
k1_hdmi_adma_stop(const k1_hdmi_regs& regs)
{
	volatile uint8* adma = regs.adma;
	uint32 control = k1_read32(adma, kAdmaControl);
	k1_write32(adma, kAdmaControl, control | kAdmaAbort);
	spin(500);
	control = k1_read32(adma, kAdmaControl);
	k1_write32(adma, kAdmaControl, control & ~(uint32)kAdmaEnable);
	k1_write32(adma, kAdmaIntEnable, 0);
	k1_write32(adma, kAdmaIntStatus, 0);
	k1_write32(regs.rcpuCcu, kRcpuHdmiAdmaCtrl, 0);
	k1_hdmi_log(regs, "stopped");
}


uint32
k1_hdmi_adma_source(const k1_hdmi_regs& regs)
{
	return k1_read32(regs.adma, kAdmaSource);
}


uint32
k1_hdmi_adma_current_desc(const k1_hdmi_regs& regs)
{
	return k1_read32(regs.adma, kAdmaCurrentDesc);
}


/*!	Converts one S16 stereo frame (\a frame = L | R << 16) into two
	hdmi-sample words at byte offset \a offset of the SRAM data area.
	\a iec counts frames in the 192-frame IEC-958 block.
*/
void
k1_hdmi_put_frame(const k1_hdmi_regs& regs, uint32 offset, uint32 frame,
	uint32& iec, bool validBit)
{
	for (int channel = 0; channel < 2; channel++) {
		uint32 word = (uint32)(uint16)(frame >> (16 * channel))
			<< kHdmiSampleShift;
		if (validBit)
			word |= kHdmiSampleValid;
		if (iec == kHdmiCsBitRate48k || iec == kHdmiCsBitMaxWord24)
			word |= kHdmiSampleChannelStatus;
		uint32 parity = word;
		parity ^= parity >> 16;
		parity ^= parity >> 8;
		parity ^= parity >> 4;
		parity ^= parity >> 2;
		parity ^= parity >> 1;
		if ((parity & 1) != 0)
			word |= kHdmiSampleParity;
		word |= kHdmiSamplePresent;
		if (iec == 0)
			word |= kHdmiSampleBlockStart;
		*(volatile uint32*)(regs.sram + kK1AudioSramDataOffset + offset
			+ 4 * channel) = word;
	}
	if (++iec >= kHdmiIecBlockFrames)
		iec = 0;
}


void
k1_hdmi_clear(const k1_hdmi_regs& regs)
{
	for (uint32 offset = 0; offset < kK1AudioSramDataBytes; offset += 4)
		*(volatile uint32*)(regs.sram + kK1AudioSramDataOffset + offset) = 0;
	k1_io_fence();
}
