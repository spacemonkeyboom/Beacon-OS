/*
 * SPDX-License-Identifier: Apache-2.0 AND ISC
 *
 * Copyright 2026, The Beacon Project.
 *
 * SpacemiT K1 (Ky X1) audio register facts for Beacon's k1_audio driver:
 * the SSPA0 I2S controller, its clocks (APBC SSPA0, MPMU ISCCR1), the
 * peripheral DMA engine (PDMA, mmp_pdma style) and the TWSI I2C master.
 *
 * Derived from (see THIRD_PARTY.md):
 *  - RT-Thread bsp/spacemit/dm/audio/spacemit-snd-i2s.[ch] and
 *    bsp/spacemit/dm/dma/dma-mmp-pdma.c (Apache-2.0, Copyright (c)
 *    2006-2024, RT-Thread Development Team): SSPA register offsets and
 *    bits, APBC/MPMU audio clock bits, PDMA register layout, DCSR/DCMD/
 *    DRCMR bits and the descriptor format.
 *  - OpenBSD sys/arch/riscv64/dev/smtiic.c (ISC, Copyright (c) 2019 Patrick
 *    Wildt, (c) 2026 Mark Kettenis): TWSI ICR/ISR/IDBR offsets and bits.
 *    Permission to use, copy, modify, and distribute this software for any
 *    purpose with or without fee is hereby granted, provided that the above
 *    copyright notice and this permission notice appear in all copies.
 *  - Hardware facts (addresses, DMA request lines, clock mux values) from
 *    the Orange Pi RV2 vendor device trees (x1.dtsi, x1_orangepi-rv2.dts;
 *    dual GPL-2.0 OR MIT) and the vendor clock driver (facts only).
 *
 * Licensed under the Apache License, Version 2.0 (the "License"); you may
 * not use this file except in compliance with the License. You may obtain
 * a copy of the License at http://www.apache.org/licenses/LICENSE-2.0
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * Modified for Beacon: C++ enums, Haiku types, only the parts in use.
 */
#ifndef K1_AUDIO_REGS_H
#define K1_AUDIO_REGS_H


#include <SupportDefs.h>


// #pragma mark - fixed blocks (K1 memory map)

enum {
	kK1ApbcBase			= 0xd4015000,	// APB clock/reset unit
	kK1MpmuBase			= 0xd4050000,	// main PMU
	kK1ApmuBase			= 0xd4282800,	// application PMU
	kK1PinctrlBase		= 0xd401e000,
	kK1GpioBase			= 0xd4019000,
	kK1PdmaBase			= 0xd4000000,	// pdma0, 0x4000 bytes, PLIC 72
	kK1PdmaSize			= 0x4000,
	kK1Sspa0Base		= 0xd4026000,	// i2s0 (U-Boot DT: spi0, same block)
	kK1Twsi2Base		= 0xd4012000,	// i2c2 (ES8323 at 0x11 on the RV2)
	kK1BlockPage		= 0x1000,
};


// #pragma mark - clocks

enum {
	// APBC SSPA0/1 clock/reset (RT-Thread K1_APBC_SSPA0/1; vendor ccu
	// sspa0_clk = mux bits 6:4 + gate bits 1:0, RESET_SSPA0 = bit 2).
	kApbcSspa0			= 0x80,
	kApbcSspaGate		= 0x3,
	kApbcSspaReset		= 1 << 2,		// 1 = held in reset
	kApbcSspaAudioMode	= 1 << 3,		// K1_APBC_SSPA_AUDIO_MODE
	kApbcSspaMuxShift	= 4,
	kApbcSspaMuxMask	= 0x7 << 4,
	kApbcSspaMuxI2sBclk	= 7,			// parent 7 = i2s_bclk

	// APBC TWSI2 (vendor ccu twsi2_clk: mux bits 6:4, gate 1:0, reset 2).
	kApbcTwsi2			= 0x38,
	kApbcTwsiGate		= 0x3,
	kApbcTwsiReset		= 1 << 2,
	kApbcTwsiMuxMask	= 0x7 << 4,		// 0 = pll1_d78_31p5

	// MPMU ISCCR1: I2S sysclk (MCLK) fractional divider + bit clock.
	kMpmuIsccr1			= 0x44,
	kIsccrSysclkEnable	= 1u << 31,
	kIsccrSysclkBase156M = 1u << 30,	// K1_MPMU_SYSCLK_BASE_156M
	kIsccrBclkEnable	= 1u << 29,
	kIsccrBclkDivShift	= 27,			// 2 bits: /2, /4, /6, /8
	kIsccrNomShift		= 15,			// 12 bits
	kIsccrDenomMask		= 0x7fff,		// 15 bits
	kIsccrKeepMask		= 0xa0000000,	// bits 31 and 29 survive a rate set
	kMpmuSysclkPreCtrl	= 0x08,			// RT-Thread K1_MPMU_SYSCLK_PRE_CTRL

	// APMU DMA clock/reset (vendor ccu dma_clk = bit 3; RESET_DMA = bit 0,
	// 1 = out of reset).
	kApmuDma			= 0x64,
	kApmuDmaClock		= 1 << 3,
	kApmuDmaResetRelease = 1 << 0,
};


// #pragma mark - SSPA (PXA SSP in PSP mode) registers

enum {
	kSspaTopCtrl		= 0x00,
	kSspaFifoCtrl		= 0x04,
	kSspaIntEn			= 0x08,
	kSspaTimeout		= 0x0c,
	kSspaData			= 0x10,
	kSspaStatus			= 0x14,
	kSspaPspCtrl		= 0x18,
	kSspaNetworkCtrl	= 0x1c,

	kSspaTopTrailDma	= 1 << 13,
	kSspaTopDataWidth32	= 0x1f << 5,
	kSspaTopFramePsp	= 0x3 << 1,
	kSspaTopEnable		= 1 << 0,

	kSspaFifoRxDmaReq	= 1 << 11,
	kSspaFifoTxDmaReq	= 1 << 10,
	kSspaFifoRxThreshold15 = 15 << 5,
	kSspaFifoTxThreshold15 = 15,

	kSspaPspFrameWidth16 = 16 << 12,
	kSspaPspFramePolarity = 1 << 4,
	kSspaPspFrameSyncRelative = 1 << 3,

	kSspaStatusTxUnderrun = 1 << 12,	// TUR
	kSspaStatusTxNotFull = 1 << 6,		// TNF
	kSspaStatusBusy		= 1 << 0,
};


// #pragma mark - PDMA (mmp_pdma) registers, 32-bit descriptor mode

enum {
	kPdmaChannels		= 16,			// "#dma-channels" of pdma0
	kPdmaI2s0TxRequest	= 21,			// i2s0_dma: dmas = <22 rx, 21 tx>

	kPdmaDalgn			= 0x00a0,
	kPdmaDint			= 0x00f0,

	kDcsrRun			= 1u << 31,
	kDcsrNoDesc			= 1u << 30,
	kDcsrStopIrqEnable	= 1u << 29,
	kDcsrLpaeEnable		= 1u << 21,
	kDcsrRequestPending	= 1u << 8,
	kDcsrStopState		= 1u << 3,
	kDcsrEndInterrupt	= 1u << 2,
	kDcsrStartInterrupt	= 1u << 1,
	kDcsrBusError		= 1u << 0,

	kDrcmrMapValid		= 1 << 7,
	kDrcmrChannelMask	= 0x1f,

	kDdadrStop			= 1 << 0,

	kDcmdIncSrcAddr		= 1u << 31,
	kDcmdIncTrgAddr		= 1u << 30,
	kDcmdFlowSrc		= 1u << 29,
	kDcmdFlowTrg		= 1u << 28,
	kDcmdEndIrqEnable	= 1u << 21,
	kDcmdBurst32		= 3 << 16,
	kDcmdWidth4			= 3 << 14,
	kDcmdLengthMask		= 0x1fff,		// max 8191 bytes per descriptor
};


static inline uint32 k1_pdma_dcsr(uint32 channel) { return channel << 2; }
static inline uint32 k1_pdma_ddadr(uint32 channel) { return 0x200 + (channel << 4); }
static inline uint32 k1_pdma_dsadr(uint32 channel) { return 0x204 + (channel << 4); }
static inline uint32 k1_pdma_dtadr(uint32 channel) { return 0x208 + (channel << 4); }
static inline uint32 k1_pdma_dcmd(uint32 channel) { return 0x20c + (channel << 4); }
static inline uint32
k1_pdma_drcmr(uint32 request)
{
	return (request < 64 ? 0x0100 : 0x1100) + ((request & 0x3f) << 2);
}


// 32-bit PDMA descriptor (struct mmp_pdma_desc_hw without LPAE), 16-byte
// aligned (the next-descriptor field masks the low 4 bits).
struct k1_pdma_desc {
	uint32	ddadr;		// next descriptor (bit 0 = stop)
	uint32	dsadr;		// source
	uint32	dtadr;		// target
	uint32	dcmd;		// command + length
};


// #pragma mark - TWSI (I2C) registers

enum {
	kTwsiIcr			= 0x00,
	kTwsiIsr			= 0x04,
	kTwsiIdbr			= 0x0c,
	kTwsiIlcr			= 0x10,			// load count (bus timing)
	kTwsiIwcr			= 0x14,			// wait count
	kTwsiIbmr			= 0x1c,			// bus monitor: bit 0 SDA, bit 1 SCL

	kIcrGcd				= 1u << 21,		// general call disable
	kIcrUnitEnable		= 1u << 14,
	kIcrSclEnable		= 1u << 13,
	kIcrMasterAbort		= 1u << 12,		// RT-Thread CR_MA: send STOP now
	kIcrUnitReset		= 1u << 10,
	kIcrModeMask		= 0x3 << 8,
	kIcrTransferByte	= 1u << 3,
	kIcrAckNak			= 1u << 2,
	kIcrStop			= 1u << 1,
	kIcrStart			= 1u << 0,

	kIsrInit			= (int32)0xfdfc0000,	// write-1-to-clear all
	kIsrBusError		= 1u << 22,
	kIsrRxFull			= 1u << 20,
	kIsrTxEmpty			= 1u << 19,
	kIsrBusBusy			= 1u << 16,
	kIsrUnitBusy		= 1u << 15,
	kIsrAckNak			= 1u << 14,

	// Orange Pi RV2 vendor Linux DT, i2c2: ky,i2c-lcr / ky,i2c-wcr (bus
	// timing for the 31.5 MHz TWSI clock, ~100 kHz standard mode).
	kRv2Twsi2Lcr		= 0x082c469f,
	kRv2Twsi2Wcr		= 0x0000142a,
};


#endif	// K1_AUDIO_REGS_H
