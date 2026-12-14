/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * SpacemiT K1 peripheral DMA (pdma0, mmp_pdma style) for Beacon's
 * k1_audio: one channel, cyclic memory -> SSPA0 FIFO ring.
 *
 * Adapted from RT-Thread bsp/spacemit/dm/dma/dma-mmp-pdma.c (Apache-2.0,
 * Copyright (c) 2006-2024, RT-Thread Development Team; 2024-5-1 GuEe-GUI):
 * enable_chan() (DRCMR map, DALGN, DCSR RUN), disable_chan() (clear RUN,
 * wait for STOPSTATE), mmp_pdma_stop() (clear DRCMR), mmp_pdma_start()
 * (DDADR = first descriptor), mmp_pdma_config_write() for MEM_TO_DEV
 * (increment source, flow control by target, 4-byte width, 32-byte burst)
 * and mmp_pdma_prep_cyclic() (one descriptor per period, the last
 * descriptor links back to the first). 32-bit descriptors (no LPAE): the
 * K1 DMA masters see the low 2 GiB 1:1 (vendor DT dram_range4), which is
 * all the memory Beacon uses on the K1.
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
 * Beacon changes: plain functions, no interrupt (the engine polls the
 * current source address DSADR), clock/reset enable from the vendor clock
 * facts (APMU 0x64: bit 3 clock, bit 0 reset release), K1 trace lines.
 */


#include "K1Audio.h"


status_t
k1_pdma_clock_enable(volatile uint8* apmu, volatile uint8* pdma,
	uint32 channel)
{
	uint32 before = k1_read32(apmu, kApmuDma);
	uint32 target = before | kApmuDmaClock | kApmuDmaResetRelease;
	TRACE_K1("dma: APMU DMA %#" B_PRIx32 "%s\n", before,
		target == before ? " (clock on, out of reset: untouched)"
			: " -> enabling clock, releasing reset");
	if (target != before) {
		k1_write32(apmu, kApmuDma, target);
		spin(10);
	}
	uint32 after = k1_read32(apmu, kApmuDma);
	if ((after & (kApmuDmaClock | kApmuDmaResetRelease))
			!= (kApmuDmaClock | kApmuDmaResetRelease)) {
		ERROR_K1("dma: APMU DMA bits did not stick (%#" B_PRIx32 ")\n", after);
		return B_ERROR;
	}
	TRACE_K1("dma: APMU DMA now %#" B_PRIx32 "; reading channel %" B_PRIu32
		" DCSR next\n", after, channel);
	uint32 dcsr = k1_read32(pdma, k1_pdma_dcsr(channel));
	TRACE_K1("dma: channel %" B_PRIu32 " DCSR %#" B_PRIx32 " (%s), DINT %#"
		B_PRIx32 "\n", channel, dcsr, (dcsr & kDcsrRun) != 0 ? "RUNNING, "
			"someone else uses it" : "idle", k1_read32(pdma, kPdmaDint));
	if ((dcsr & kDcsrRun) != 0)
		return B_BUSY;
	return B_OK;
}


uint32
k1_pdma_build_ring(k1_pdma_desc* descs, uint32 descsPhys, uint32 bufferPhys,
	uint32 bufferBytes, uint32 targetPhys)
{
	// mmp_pdma_prep_cyclic(): one descriptor per chunk; the chunks of all
	// buffers form one ring.
	uint32 count = 0;
	for (uint32 offset = 0; offset < bufferBytes; count++) {
		uint32 length = bufferBytes - offset;
		if (length > AUDIO_DMA_CHUNK)
			length = AUDIO_DMA_CHUNK;
		k1_pdma_desc& desc = descs[count];
		desc.dsadr = bufferPhys + offset;
		desc.dtadr = targetPhys;
		desc.dcmd = kDcmdIncSrcAddr | kDcmdFlowTrg | kDcmdWidth4
			| kDcmdBurst32 | (length & kDcmdLengthMask);
			// no ENDIRQEN: nothing listens to PLIC 72, the engine polls DSADR
		desc.ddadr = descsPhys + (count + 1) * sizeof(k1_pdma_desc);
		offset += length;
	}
	if (count > 0)
		descs[count - 1].ddadr = descsPhys;		// cyclic link
	return count;
}


status_t
k1_pdma_start(volatile uint8* pdma, uint32 channel, uint32 request,
	uint32 descsPhys)
{
	k1_pdma_stop(pdma, channel, request);

	// mmp_pdma_start() + enable_chan()
	k1_write32(pdma, k1_pdma_ddadr(channel), descsPhys);
	k1_write32(pdma, k1_pdma_drcmr(request), kDrcmrMapValid
		| (channel & kDrcmrChannelMask));
	uint32 dalgn = k1_read32(pdma, kPdmaDalgn);
	k1_write32(pdma, kPdmaDalgn, dalgn & ~(1u << channel));
	TRACE_K1("dma: starting channel %" B_PRIu32 " (request %" B_PRIu32
		", descriptors at %#" B_PRIx32 ")\n", channel, request, descsPhys);
	k1_write32(pdma, k1_pdma_dcsr(channel), kDcsrRun);
	k1_pdma_log(pdma, channel, request, "started");
	uint32 dcsr = k1_read32(pdma, k1_pdma_dcsr(channel));
	if ((dcsr & kDcsrBusError) != 0) {
		ERROR_K1("dma: bus error right after start\n");
		return B_IO_ERROR;
	}
	return B_OK;
}


void
k1_pdma_stop(volatile uint8* pdma, uint32 channel, uint32 request)
{
	// disable_chan() + mmp_pdma_stop()
	uint32 dcsr = k1_read32(pdma, k1_pdma_dcsr(channel));
	k1_write32(pdma, k1_pdma_dcsr(channel),
		dcsr & ~(kDcsrRun | kDcsrStopIrqEnable));
	for (int i = 0; i < 1000; i++) {
		if ((k1_read32(pdma, k1_pdma_dcsr(channel)) & kDcsrStopState) != 0)
			break;
		spin(10);
	}
	// clear the latched status bits (write 1 to clear)
	k1_write32(pdma, k1_pdma_dcsr(channel),
		kDcsrEndInterrupt | kDcsrStartInterrupt | kDcsrBusError);
	k1_write32(pdma, k1_pdma_drcmr(request), 0);
}


uint32
k1_pdma_source(volatile uint8* pdma, uint32 channel)
{
	return k1_read32(pdma, k1_pdma_dsadr(channel));
}


void
k1_pdma_log(volatile uint8* pdma, uint32 channel, uint32 request,
	const char* when)
{
	TRACE_K1("dma: %s: ch %" B_PRIu32 " DCSR %#" B_PRIx32 " DDADR %#" B_PRIx32
		" DSADR %#" B_PRIx32 " DTADR %#" B_PRIx32 " DCMD %#" B_PRIx32
		" DRCMR%" B_PRIu32 " %#" B_PRIx32 " DINT %#" B_PRIx32 "\n", when,
		channel, k1_read32(pdma, k1_pdma_dcsr(channel)),
		k1_read32(pdma, k1_pdma_ddadr(channel)),
		k1_read32(pdma, k1_pdma_dsadr(channel)),
		k1_read32(pdma, k1_pdma_dtadr(channel)),
		k1_read32(pdma, k1_pdma_dcmd(channel)), request,
		k1_read32(pdma, k1_pdma_drcmr(request)), k1_read32(pdma, kPdmaDint));
}
