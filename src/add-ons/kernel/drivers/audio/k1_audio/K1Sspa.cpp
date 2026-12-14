/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * SpacemiT K1 SSPA0 (PXA SSP in PSP/I2S mode) and its audio clocks for
 * Beacon's k1_audio.
 *
 * Adapted from RT-Thread bsp/spacemit/dm/audio/spacemit-snd-i2s.c
 * (Apache-2.0, Copyright (c) 2006-2024, RT-Thread Development Team;
 * 2024-5-1 GuEe-GUI): APBC SSPA audio-mode bit, MPMU ISCCR1 programming
 * (keep bits 31/29, base select, bit clock ratio, fractional divider),
 * the I2S register setup of spacemit_i2s_configure() (trailing bytes by
 * DMA, 32-bit frame word, PSP format, TX/RX DMA requests at threshold 15,
 * PSP frame width 16 + frame sync relative timing + polarity) and the
 * enable/disable of spacemit_i2s_start()/stop().
 *
 * Copyright 2026, The Beacon Project (Haiku port and changes).
 *
 * Licensed under the Apache License, Version 2.0 (the "License"); you may
 * not use this file except in compliance with the License. You may obtain
 * a copy of the License at http://www.apache.org/licenses/LICENSE-2.0
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *
 * Beacon changes: plain functions on mapped blocks, 44.1 kHz, PIO push,
 * trace lines before and after every risky write. The clock numbers are
 * facts: SSPA0 mux 7 = i2s_bclk and the 256 fs MCLK (vendor clock driver
 * and the Orange Pi RV2 card's mclk-fs = 256); the ISCCR1 fraction for
 * 256 fs (nominator 16 / denominator 200 at 48 kHz on the 153.6 MHz base,
 * bit clock / 8 = 32 fs) matches the vendor Linux I2S driver's values.
 * RT-Thread programs half that MCLK (64 fs, 1.536 MHz); the
 * "isccr_x2" setting reproduces it if the board plays at double speed.
 */


#include "K1Audio.h"


status_t
k1_sspa_clock_enable(const k1_sspa_regs& regs)
{
	uint32 before = k1_read32(regs.apbc, kApbcSspa0);
	uint32 target = (before & ~(uint32)(kApbcSspaMuxMask | kApbcSspaGate
			| kApbcSspaReset))
		| (kApbcSspaMuxI2sBclk << kApbcSspaMuxShift) | kApbcSspaGate
		| kApbcSspaAudioMode;
	TRACE_K1("clock: APBC SSPA0 %#" B_PRIx32 " -> writing %#" B_PRIx32
		" (mux i2s_bclk, gate on, reset off, audio mode)\n", before, target);
	if (target != before)
		k1_write32(regs.apbc, kApbcSspa0, target);
	uint32 after = k1_read32(regs.apbc, kApbcSspa0);
	TRACE_K1("clock: APBC SSPA0 now %#" B_PRIx32 "%s\n", after,
		after == target ? "" : " (DID NOT STICK)");
	return (after & (kApbcSspaGate | kApbcSspaReset)) == kApbcSspaGate
		? B_OK : B_ERROR;
}


status_t
k1_sspa_set_rate(const k1_sspa_regs& regs, uint32 hz, bool doubleDenominator)
{
	// MCLK = 256 fs = base * nom / denom, base 153.6 MHz (bit 30);
	// bit clock = MCLK / 8 = 32 fs (2 x 16-bit slots).
	uint32 nom, denom;
	switch (hz) {
		case 48000:
			nom = 16;
			denom = 200;
			break;
		case 44100:
			nom = 147;
			denom = 2000;
			break;
		default:
			return B_BAD_VALUE;
	}
	if (doubleDenominator)
		denom *= 2;
	uint32 before = k1_read32(regs.mpmu, kMpmuIsccr1);
	uint32 value = (before & kIsccrKeepMask) | kIsccrSysclkBase156M
		| (3u << kIsccrBclkDivShift) | (nom << kIsccrNomShift)
		| (denom & kIsccrDenomMask);
	TRACE_K1("clock: ISCCR1 %#" B_PRIx32 " -> %#" B_PRIx32 " (%" B_PRIu32
		" Hz: MCLK 153.6 MHz x %" B_PRIu32 "/%" B_PRIu32 ", BCLK = MCLK/8)\n",
		before, value, hz, nom, denom);
	k1_write32(regs.mpmu, kMpmuIsccr1, value);
	value |= kIsccrSysclkEnable | kIsccrBclkEnable;
	k1_write32(regs.mpmu, kMpmuIsccr1, value);
	uint32 after = k1_read32(regs.mpmu, kMpmuIsccr1);
	TRACE_K1("clock: ISCCR1 now %#" B_PRIx32 " (sysclk %s, bclk %s)\n", after,
		(after & kIsccrSysclkEnable) != 0 ? "on" : "OFF",
		(after & kIsccrBclkEnable) != 0 ? "on" : "OFF");
	return after == value ? B_OK : B_ERROR;
}


void
k1_sspa_configure(const k1_sspa_regs& regs, bool dma, bool swapLR)
{
	k1_sspa_enable(regs, false);

	uint32 top = kSspaTopDataWidth32 | kSspaTopFramePsp
		| (dma ? kSspaTopTrailDma : 0);
	uint32 fifo = kSspaFifoRxThreshold15 | kSspaFifoTxThreshold15
		| (dma ? (kSspaFifoRxDmaReq | kSspaFifoTxDmaReq) : 0)
		| (swapLR ? (1u << 14) : 0);	// TX FIFO write endian: swap halves
	uint32 psp = kSspaPspFrameWidth16 | kSspaPspFrameSyncRelative
		| kSspaPspFramePolarity;

	TRACE_K1("i2s: configure: TOP %#" B_PRIx32 " FIFO %#" B_PRIx32 " PSP %#"
		B_PRIx32 " (%s%s)\n", top, fifo, psp, dma ? "DMA" : "PIO",
		swapLR ? ", L/R swapped" : "");
	k1_write32(regs.sspa, kSspaTopCtrl, top);
	k1_write32(regs.sspa, kSspaFifoCtrl, fifo);
	k1_write32(regs.sspa, kSspaIntEn, 0);
	k1_write32(regs.sspa, kSspaTimeout, 0);
	k1_write32(regs.sspa, kSspaPspCtrl, psp);
	k1_write32(regs.sspa, kSspaNetworkCtrl, 0);
	k1_sspa_log(regs, "configured");
}


void
k1_sspa_enable(const k1_sspa_regs& regs, bool enable)
{
	uint32 value = k1_read32(regs.sspa, kSspaTopCtrl);
	if (enable)
		value |= kSspaTopEnable;
	else
		value &= ~(uint32)kSspaTopEnable;
	k1_write32(regs.sspa, kSspaTopCtrl, value);
}


uint32
k1_sspa_push(const k1_sspa_regs& regs, const uint32* frames, uint32 count)
{
	uint32 pushed = 0;
	while (pushed < count
		&& (k1_read32(regs.sspa, kSspaStatus) & kSspaStatusTxNotFull) != 0) {
		k1_write32(regs.sspa, kSspaData, frames[pushed]);
		pushed++;
	}
	return pushed;
}


void
k1_sspa_log(const k1_sspa_regs& regs, const char* when)
{
	TRACE_K1("i2s: %s: TOP %#" B_PRIx32 " FIFO %#" B_PRIx32 " PSP %#" B_PRIx32
		" STATUS %#" B_PRIx32 " | APBC SSPA0 %#" B_PRIx32 " ISCCR1 %#" B_PRIx32
		" SYSCLK_PRE %#" B_PRIx32 "\n", when,
		k1_read32(regs.sspa, kSspaTopCtrl), k1_read32(regs.sspa, kSspaFifoCtrl),
		k1_read32(regs.sspa, kSspaPspCtrl), k1_read32(regs.sspa, kSspaStatus),
		k1_read32(regs.apbc, kApbcSspa0), k1_read32(regs.mpmu, kMpmuIsccr1),
		k1_read32(regs.mpmu, kMpmuSysclkPreCtrl));
}
