/*
 * SPDX-License-Identifier: MIT
 * Copyright 2026, The Beacon Project.
 *
 * Beacon (0.7.1, M9): SpacemiT K1 board identification for the K1 drivers'
 * per-board tables (headers/private/kernel/arch/riscv64/beacon_k1_board.h).
 * Reads the device tree root's "compatible" and "model" once. The kernel
 * does not link libfdt; like vm/beacon_dma_pool.cpp this walks the root
 * node's properties only (they come before its first child node).
 */


#include <arch/riscv64/beacon_k1_board.h>
#include <arch/riscv64/beacon_k1_diag.h>

#include <ByteOrder.h>
#include <KernelExport.h>

#include <arch/riscv64/arch_memory_attr.h>


extern void* gFDT;


static int32 sBoard = -1;	// -1 = not read yet


static void
read_root(const char*& compatible, int& compatibleLength, const char*& model,
	int& modelLength)
{
	compatible = model = NULL;
	compatibleLength = modelLength = 0;

	const uint8* fdt = (const uint8*)gFDT;
	if (fdt == NULL)
		return;
	const uint32* header = (const uint32*)fdt;
	if (B_BENDIAN_TO_HOST_INT32(header[0]) != 0xd00dfeed)
		return;
	uint32 totalSize = B_BENDIAN_TO_HOST_INT32(header[1]);
	uint32 structOffset = B_BENDIAN_TO_HOST_INT32(header[2]);
	uint32 stringsOffset = B_BENDIAN_TO_HOST_INT32(header[3]);
	if (structOffset >= totalSize || stringsOffset >= totalSize)
		return;

	uint32 pos = structOffset;
	bool inRoot = false;
	while (pos + 4 <= totalSize) {
		uint32 token = B_BENDIAN_TO_HOST_INT32(*(const uint32*)(fdt + pos));
		pos += 4;
		if (token == 1) {			// FDT_BEGIN_NODE
			if (inRoot)
				return;				// first child: root properties done
			inRoot = true;
			while (pos < totalSize && fdt[pos] != '\0')
				pos++;
			pos = (pos + 1 + 3) & ~3u;
		} else if (token == 3) {	// FDT_PROP
			if (pos + 8 > totalSize)
				return;
			uint32 length
				= B_BENDIAN_TO_HOST_INT32(*(const uint32*)(fdt + pos));
			uint32 nameOffset
				= B_BENDIAN_TO_HOST_INT32(*(const uint32*)(fdt + pos + 4));
			pos += 8;
			if (length > totalSize - pos
				|| nameOffset >= totalSize - stringsOffset)
				return;
			const char* name = (const char*)fdt + stringsOffset + nameOffset;
			if (strcmp(name, "compatible") == 0) {
				compatible = (const char*)fdt + pos;
				compatibleLength = length;
			} else if (strcmp(name, "model") == 0) {
				model = (const char*)fdt + pos;
				modelLength = length;
			}
			pos = (pos + length + 3) & ~3u;
		} else if (token == 4) {	// FDT_NOP
			continue;
		} else
			return;
	}
}


extern "C" uint32
beacon_k1_board(void)
{
	if (sBoard >= 0)
		return (uint32)sBoard;
	if (!riscv_soc_is_k1())
		return kBeaconK1BoardUnknown;	// not cached: may be called early

	const char* compatible;
	const char* model;
	int compatibleLength;
	int modelLength;
	read_root(compatible, compatibleLength, model, modelLength);
	if (compatible == NULL && gFDT == NULL)
		return kBeaconK1BoardUnknown;	// too early: try again later

	sBoard = beacon_k1_board_identify(compatible, compatibleLength, model,
		modelLength);
	char modelText[64] = "";
	if (model != NULL && modelLength > 0) {
		strlcpy(modelText, model, modelLength + 1 < (int)sizeof(modelText)
			? modelLength + 1 : sizeof(modelText));
	}
	dprintf("K1: board: %s (DT model \"%s\", first compatible \"%s\")\n",
		beacon_k1_board_name(), modelText,
		compatible != NULL ? compatible : "");
	return (uint32)sBoard;
}


extern "C" const char*
beacon_k1_board_name(void)
{
	if (!riscv_soc_is_k1())
		return "not a K1";
	switch (beacon_k1_board()) {
		case kBeaconK1BoardOrangePiRv2:
			return "Orange Pi RV2";
		case kBeaconK1BoardMilkvJupiter:
			return "Milk-V Jupiter";
	}
	return "unknown K1 board";
}


//! Beacon M9: run-time trace switch (safe mode setting "beacon_trace",
//! set in main.cpp; see beacon_k1_diag.h). Exported for xhci/usb_hid.
bool gBeaconK1Trace = false;
