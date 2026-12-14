/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Copyright 2026, The Beacon Project.
 *
 * SpacemiT K1 (Ky X1) HDMI audio register facts for Beacon's k1_audio
 * driver (M8): the audio power domain, the audio subsystem clocks, the
 * HDMI audio "ADMA" (Marvell TDMA style), the HDMI SSPA FIFO, the audio
 * SRAM and the two HDMI TX audio bits.
 *
 * Derived from (see THIRD_PARTY.md):
 *  - RT-Thread bsp/spacemit/dm/audio/spacemit-snd-sspa.[ch] (Apache-2.0,
 *    Copyright (c) 2006-2024, RT-Thread Development Team): HDMI TX status/
 *    HPD/audio-enable offsets, HDMI SSPA TX data offset and clock-ready
 *    bits, ADMA register offsets, control bits and descriptor layout.
 *  - RT-Thread bsp/spacemit/dm/include/k1-cru.h, clk/ccu-spacemit-k1x.c,
 *    reset/reset-spacemit-k1x.c, pmdomain/pm-domain-k1x.c and
 *    soc/k1x-rproc.c (Apache-2.0, same copyright): APB_SPARE2 PLL1 audio
 *    gates, APMU_AUDIO_CLK_RES_CTRL gate/reset bits, RCPU_HDMI_CLK_RST
 *    divider/mux/gate/reset, AUDPMU audio bus divider, APMU power status
 *    register, ESOS boot-hold and AON clock registers.
 *  - Hardware facts (addresses, power-domain bits, sample-word layout)
 *    from the vendor device trees (x1.dtsi, x1-hdmi.dtsi, k1-x.dtsi;
 *    GPL-2.0 OR MIT) and the vendor Linux drivers (facts only, no code).
 *
 * Licensed under the Apache License, Version 2.0 (the "License"); you may
 * not use this file except in compliance with the License. You may obtain
 * a copy of the License at http://www.apache.org/licenses/LICENSE-2.0
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * Modified for Beacon: C++ enums, Haiku types, only the parts in use.
 */
#ifndef K1_HDMI_REGS_H
#define K1_HDMI_REGS_H


#include <SupportDefs.h>


// #pragma mark - blocks (all mapped as single pages unless noted)

enum {
	kK1ApbsBase				= 0xd4090000,	// APB spare regs (PLL1 gates)
	kK1HdmiTxPage			= 0xc0400000,	// HDMI TX regs at +0x500
	kK1HdmiTxOffset			= 0x500,
	kK1RcpuCcuPage			= 0xc0882000,	// "rcpu" CCU + 0x2000
	kK1AdmaPage				= 0xc0883000,	// ADMA +0x800, HDMI SSPA +0x900
	kK1AdmaOffset			= 0x800,
	kK1HdmiSspaOffset		= 0x900,
	kK1AudPmuBase			= 0xc088c000,	// AUDPMU (RCPU boot control)
	kK1AudioSramBase		= 0xc08d0000,	// descriptors 0x400 + 0x3c00 data
	kK1AudioSramSize		= 0x4000,
	kK1AudioSramDescBytes	= 0x400,
	kK1AudioSramDataOffset	= 0x400,
	kK1AudioSramDataBytes	= 0x3c00,

	// physical addresses the ADMA is given
	kK1AdmaPhys				= kK1AdmaPage + kK1AdmaOffset,	// 0xc0883800
	kK1HdmiSspaFifoPhys		= kK1AdmaPage + kK1HdmiSspaOffset + 0x80,
};


// #pragma mark - power domain + clocks (APMU 0xd4282800, APBS, AUDPMU)

enum {
	// APMU (offsets from 0xd4282800)
	kApmuPowerStatus		= 0xf0,		// APMU_POWER_STATUS_REG
	kApmuAudioPwrCtrl		= 0x378,	// SPT_PD_AUDIO reg_pwr_ctrl
	kAudioPwrAutoOn			= 1 << 0,	// bit_auto_pwr_on
	kAudioPwrIsolation		= 1 << 1,
	kAudioPwrSleep1			= 1 << 2,
	kAudioPwrSleep2			= 1 << 3,
	kAudioPwrHwMode			= 1 << 4,	// bit_hw_mode (use_hw = 1)
	kAudioPwrStat			= 1 << 3,	// in kApmuPowerStatus (bit_pwr_stat)
	kAudioHwPwrStat			= 1 << 11,	// in kApmuPowerStatus (bit_hw_pwr_stat)

	kApmuAudioClkRes		= 0x14c,	// APMU_AUDIO_CLK_RES_CTRL
	kAudioClkGate			= 1 << 12,	// audio_clk gate
	kAudioClkFc				= 1 << 15,
	kAudioClkMuxShift		= 7,		// 3 bits: 245.76 / 307.2 / 409.6 MHz
	kAudioClkDivShift		= 4,		// 3 bits, rate = parent / (div + 1)
	kAudioSysReset			= (1 << 0) | (1 << 2) | (1 << 3),	// 1 = run

	kApmuHdmiClkRes			= 0x1b8,	// APMU_HDMI_CLK_RES_CTRL (display)
	kHdmiMclkGate			= 1 << 0,	// hdmi_mclk gate
	kHdmiTxReset			= 1 << 9,	// RESET_HDMI, 1 = out of reset
	kHdmiHwPwrStat			= 1 << 15,	// SPT_PD_HDMI bit_hw_pwr_stat (traced)

	// APBS (offsets from 0xd4090000)
	kApbsSpare2				= 0x104,	// APB_SPARE2_REG
	kSpare2Pll1Aud245p7		= 1 << 10,	// pll1_aud_245p7 gate
	kSpare2Pll1Aud24p5		= 1 << 11,	// pll1_aud_24p5 gate (HDMI audio)

	// AUDPMU (offsets from 0xc088c000; RCPU boot control)
	kAudPmuAonClkRst		= 0x2c,		// ESOS_AON_PER_CLK_RST_CTL (0xff = on)
	kAudPmuBootUp			= 0x30,		// ESOS_BOOTUP: 0 = RCPU core held
	kAudPmuBusClk			= 0x38,		// AUDPMU_AUDIO_BUS_CLK_CTRL
	kAudBusApbDivShift		= 4,		// 3 bits, power of two (0 = /1)
	kAudBusApbDivMask		= 0x7 << 4,

	// "rcpu" CCU page 0xc0882000
	kRcpuHdmiClkRst			= 0x44,		// RCPU_HDMI_CLK_RST (0x2044)
	kHdmiClkReset			= 1 << 0,	// 1 = out of reset
	kHdmiClkGates			= 0x6,
	kHdmiClkReady			= 0x7,		// reset + gates
	kHdmiClkDivShift		= 4,		// 11 bits, rate = parent / (div + 1)
	kHdmiClkDivMask			= 0x7ff << 4,
	kHdmiClkMuxShift		= 16,		// 2 bits: 0 = pll1_aud_24p5 (24.576 MHz)
	kHdmiClkMuxMask			= 0x3 << 16,
	kHdmiClk48kDiv			= 512,		// 24.576 MHz / 512 = 48 kHz
	kRcpuHdmiAdmaCtrl		= 0x50,		// "ctrl_reg" 0xc0882050
	kHdmiAdmaCtrlEnable		= 1 << 0,	// HDMI sample mode on
};


// #pragma mark - ADMA (0xc0883800; Marvell TDMA layout)

enum {
	kAdmaByteCount			= 0x00,
	kAdmaSource				= 0x10,		// current source address (live)
	kAdmaDest				= 0x20,
	kAdmaNextDesc			= 0x30,
	kAdmaControl			= 0x40,
	kAdmaCurrentDesc		= 0x70,
	kAdmaIntEnable			= 0x80,
	kAdmaIntStatus			= 0xa0,

	kAdmaSampleBits32		= 5 << 22,
	kAdmaAbort				= 1 << 20,
	kAdmaUnpack				= 1 << 16,
	kAdmaActive				= 1 << 14,
	kAdmaFetchNextDesc		= 1 << 13,
	kAdmaEnable				= 1 << 12,
	kAdmaDestHold			= 0x2 << 4,
	kAdmaSourceIncrement	= 0x0 << 2,
	kAdmaIntDone			= 1 << 0,

	// descriptor: byte count, source, destination, next (stride as in
	// RT-Thread: 0x100, so the 0x400-byte descriptor area holds four)
	kAdmaDescByteCount		= 0x00,
	kAdmaDescSource			= 0x04,
	kAdmaDescDest			= 0x08,
	kAdmaDescNext			= 0x0c,
	kAdmaDescStride			= 0x100,
};


// #pragma mark - HDMI TX (0xc0400500)

enum {
	kHdmiTxPhyStatus		= 0x0c,
	kHdmiTxHpd				= 1 << 12,
	kHdmiTxAudioEnable		= 0x30,
	kHdmiTxAudioEnableBit	= 1 << 0,
	kHdmiTxMode				= 0x34,		// traced only (video/colour setup)
};


// #pragma mark - HDMI sample word (hdmi-sample mode, 32 bits per channel)

enum {
	kHdmiSampleShift		= 8,		// S16 in bits 23..8 (24-bit slot)
	kHdmiSampleValid		= 1u << 24,
	kHdmiSampleChannelStatus = 1u << 26,
	kHdmiSampleParity		= 1u << 27,	// even parity over bits 26..0
	kHdmiSampleBlockStart	= 1u << 30,	// first frame of a 192-frame block
	kHdmiSamplePresent		= 1u << 31,
	kHdmiIecBlockFrames		= 192,
	// channel status bits set for 48 kHz: 25 (fs = 48 kHz) and 32 (max
	// word length 24 bits)
	kHdmiCsBitRate48k		= 25,
	kHdmiCsBitMaxWord24		= 32,
};


#endif	// K1_HDMI_REGS_H
