/*
 * SPDX-License-Identifier: MIT
 * Copyright 2026, The Beacon Project.
 *
 * Beacon (0.7.1, M9): which SpacemiT K1 board this is, for the K1 drivers'
 * small per-board fact tables (Wi-Fi power pins, audio codec, PMIC).
 *
 * Read once from the device tree root the loader handed over (the vendor
 * U-Boot control DT, or a mainline DT):
 *
 *   Orange Pi RV2   mainline "xunlong,orangepi-rv2"; vendor U-Boot root
 *                   "ky,x1" with "orangepi-rv2" in model
 *                   ("ky x1 orangepi-rv2 board")
 *   Milk-V Jupiter  mainline "milkv,jupiter"; vendor U-Boot/Linux root
 *                   "spacemit,k1x" / "spacemit,k1-x" with "Jupiter" in
 *                   model ("Milk-V Jupiter")
 *
 * Any other K1 board is kBeaconK1BoardUnknown: drivers then skip every
 * board-specific step (pins, GPIOs, codecs) with a log line instead of
 * poking another board's pins. Non-K1 machines (JH7110) also get
 * kBeaconK1BoardUnknown; callers check riscv_soc_is_k1() first.
 */
#ifndef _BEACON_K1_BOARD_H
#define _BEACON_K1_BOARD_H


#include <SupportDefs.h>

#include <string.h>


enum {
	kBeaconK1BoardUnknown		= 0,
	kBeaconK1BoardOrangePiRv2	= 1,
	kBeaconK1BoardMilkvJupiter	= 2,
};


#ifdef __cplusplus
extern "C" {
#endif

//! The K1 board (kBeaconK1Board*), kBeaconK1BoardUnknown off the K1.
uint32		beacon_k1_board(void);
//! "Orange Pi RV2", "Milk-V Jupiter", "unknown K1 board" or "not a K1".
const char*	beacon_k1_board_name(void);

#ifdef __cplusplus
}
#endif


// Pure helpers (no kernel state): usable by the kernel and by drivers that
// read the root node themselves.

static inline bool
beacon_k1_list_has(const char* list, int length, const char* string)
{
	if (list == NULL)
		return false;
	int i = 0;
	while (i < length) {
		const char* entry = list + i;
		size_t entryLength = strnlen(entry, length - i);
		if (strcmp(entry, string) == 0)
			return true;
		i += entryLength + 1;
	}
	return false;
}


static inline bool
beacon_k1_text_has(const char* text, int length, const char* needle)
{
	if (text == NULL)
		return false;
	size_t needleLength = strlen(needle);
	for (int i = 0; i + (int)needleLength <= length; i++) {
		if (memcmp(text + i, needle, needleLength) == 0)
			return true;
	}
	return false;
}


static inline uint32
beacon_k1_board_identify(const char* compatible, int compatibleLength,
	const char* model, int modelLength)
{
	if (beacon_k1_list_has(compatible, compatibleLength,
			"xunlong,orangepi-rv2")
		|| (beacon_k1_list_has(compatible, compatibleLength, "ky,x1")
			&& beacon_k1_text_has(model, modelLength, "orangepi-rv2"))) {
		return kBeaconK1BoardOrangePiRv2;
	}
	if (beacon_k1_list_has(compatible, compatibleLength, "milkv,jupiter")
		|| ((beacon_k1_list_has(compatible, compatibleLength, "spacemit,k1x")
				|| beacon_k1_list_has(compatible, compatibleLength,
					"spacemit,k1-x")
				|| beacon_k1_list_has(compatible, compatibleLength,
					"spacemit,k1"))
			&& beacon_k1_text_has(model, modelLength, "Jupiter"))) {
		return kBeaconK1BoardMilkvJupiter;
	}
	return kBeaconK1BoardUnknown;
}


#endif	// _BEACON_K1_BOARD_H
