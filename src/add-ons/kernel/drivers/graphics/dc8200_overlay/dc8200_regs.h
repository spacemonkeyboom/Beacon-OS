/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * DC8200 (Verisilicon, StarFive JH7110 "dc8200") register facts used by
 * Beacon's dc8200_overlay driver.
 *
 * Derived from the VeriSilicon DRM driver in the StarFive Linux tree:
 *   https://github.com/starfive-tech/linux
 *   branch JH7110_VisionFive2_6.12.y_devel,
 *   commit 4cecf169f38eb94b40e307f5f870055e4d9d64f1,
 *   drivers/gpu/drm/verisilicon/vs_dc_hw.h and vs_dc_hw.c
 *   Copyright (C) 2020 VeriSilicon Holdings Co., Ltd.  (GPL-2.0)
 * Offsets, bit positions, the YUV->RGB coefficient tables and the
 * default scaler filter tables are taken from those files; the names
 * are Beacon's. This file therefore stays GPL-2.0. See THIRD_PARTY.md.
 *
 * All offsets are from the DC block base 0x29400000 (the Linux driver
 * maps 0x29400800 and subtracts DC_REG_BASE 0x800, which is the same).
 */
#ifndef DC8200_REGS_H
#define DC8200_REGS_H

#include <SupportDefs.h>


static const phys_addr_t kDc8200Base = 0x29400000;
static const size_t kDc8200Size = 0x3000;

// Global ("hi") registers.
static const uint32 kDcIntrAck = 0x0010;
static const uint32 kDcIntrEnable = 0x0014;
static const uint32 kDcHwRevision = 0x0024;		// 0x5720 on JH7110 (DC_REV_0)
static const uint32 kDcHwChipId = 0x0030;

// Primary plane 0 (display 0). Plane 1 of display 1 is at +4.
static const uint32 kDcFbAddress = 0x1400;
static const uint32 kDcFbStride = 0x1408;
static const uint32 kDcFbColorKey = 0x1508;
static const uint32 kDcFbColorKeyHigh = 0x1510;
static const uint32 kDcFbConfig = 0x1518;
static const uint32 kDcFbConfigEx = 0x1cc0;
static const uint32 kDcFbBlendConfig = 0x2510;
static const uint32 kDcFbBgColor = 0x1528;

// kDcFbConfig fields.
static const uint32 kFbCfgFormatShift = 26;		// 5 bits
static const uint32 kFbCfgFormatMask = 0x1fu << 26;
static const uint32 kFbCfgTransparencyShift = 9;	// 2 bits
static const uint32 kFbCfgTransparencyMask = 0x3u << 9;
static const uint32 kFbCfgUnderflow = 1u << 5;		// read only

// kDcFbConfigEx fields.
static const uint32 kFbCfgExShadow = 1u << 12;		// "valid": latch at vsync
static const uint32 kFbCfgExEnable = 1u << 13;
static const uint32 kFbCfgExZposShift = 16;			// 3 bits
static const uint32 kFbCfgExZposMask = 0x7u << 16;

// Overlay plane 0 (display 0, scaler capable). Overlay 1 is at +4 and
// cannot scale; overlays 2/3 (+8/+0xc) belong to display 1.
static const uint32 kDcOvConfig = 0x1540;
static const uint32 kDcOvBlendConfig = 0x1580;
static const uint32 kDcOvAddress = 0x15c0;
static const uint32 kDcOvStride = 0x1600;
static const uint32 kDcOvTopLeft = 0x1640;
static const uint32 kDcOvBottomRight = 0x1680;
static const uint32 kDcOvSrcGlobalColor = 0x16c0;
static const uint32 kDcOvDstGlobalColor = 0x1700;
static const uint32 kDcOvColorKey = 0x1740;
static const uint32 kDcOvColorKeyHigh = 0x1780;
static const uint32 kDcOvSize = 0x17c0;
static const uint32 kDcOvUAddress = 0x1840;
static const uint32 kDcOvVAddress = 0x1880;
static const uint32 kDcOvUStride = 0x18c0;
static const uint32 kDcOvVStride = 0x1900;
static const uint32 kDcOvScaleFactorX = 0x1a40;
static const uint32 kDcOvScaleFactorY = 0x1a80;
static const uint32 kDcOvHFilterIndex = 0x1ac0;
static const uint32 kDcOvHFilterData = 0x1b00;
static const uint32 kDcOvVFilterIndex = 0x1b40;
static const uint32 kDcOvVFilterData = 0x1b80;
static const uint32 kDcOvInitOffset = 0x1bc0;
static const uint32 kDcOvScaleConfig = 0x1c00;
static const uint32 kDcOvWaterMark = 0x1dc0;
static const uint32 kDcOvYuvToRgbCoef0 = 0x1ec0;	// C0 | C1 << 16
static const uint32 kDcOvYuvToRgbCoef1 = 0x1f00;	// C2 | C3 << 16
static const uint32 kDcOvYuvToRgbCoef2 = 0x1f40;	// C4 | C5 << 16
static const uint32 kDcOvYuvToRgbCoef3 = 0x1f80;	// C6 | C7 << 16
static const uint32 kDcOvYuvToRgbCoef4 = 0x1fc0;	// C8
static const uint32 kDcOvYuvToRgbCoefD0 = 0x2000;
static const uint32 kDcOvYuvToRgbCoefD1 = 0x2040;
static const uint32 kDcOvYuvToRgbCoefD2 = 0x2080;
static const uint32 kDcOvYClampBound = 0x22c0;		// min | max << 16
static const uint32 kDcOvUvClampBound = 0x2300;
static const uint32 kDcOvConfigEx = 0x2540;

// kDcOvConfig fields.
static const uint32 kOvCfgShadow = 1u << 31;		// "valid": latch at vsync
static const uint32 kOvCfgYuvConvert = 1u << 30;	// set for YUV formats
static const uint32 kOvCfgRgbConvert = 1u << 29;	// Linux sets for RGB
static const uint32 kOvCfgDegamma = 1u << 28;
static const uint32 kOvCfgDecompress = 1u << 27;
static const uint32 kOvCfgClear = 1u << 25;
static const uint32 kOvCfgEnable = 1u << 24;
static const uint32 kOvCfgRoi = 1u << 22;
static const uint32 kOvCfgFormatShift = 16;			// 5 bits
static const uint32 kOvCfgUvSwizzle = 1u << 15;
static const uint32 kOvCfgSwizzleShift = 13;		// 2 bits
static const uint32 kOvCfgTileShift = 8;			// 5 bits, 0 = linear
static const uint32 kOvCfgColorSpaceShift = 5;		// 3 bits
static const uint32 kOvCfgRotationShift = 2;		// 3 bits
static const uint32 kOvCfgTransparencyMask = 0x3;

// kDcOvConfigEx fields.
static const uint32 kOvCfgExZposMask = 0x7;
static const uint32 kOvCfgExDisplay1 = 1u << 3;

// kDcOvScaleConfig: bit 8 enables the scaler (0x33 = Linux default taps).
static const uint32 kOvScaleEnable = 1u << 8;
static const uint32 kOvScaleDefaultTaps = 0x33;
static const uint32 kOvInitOffsetDefault = 0x80008000;

// Display 0 / panel registers.
static const uint32 kDcDisplayH = 0x1430;			// active | total << 16
static const uint32 kDcDisplayV = 0x1440;
static const uint32 kDcPanelConfig = 0x1418;
static const uint32 kDcPanelStart = 0x1ccc;
static const uint32 kDcPanelConfigEx = 0x2518;
static const uint32 kPanelCfgExHold = 1u << 0;		// set: shadows held

// Pixel format codes (dc_hw_color_format).
static const uint32 kDcFormatX8R8G8B8 = 5;
static const uint32 kDcFormatA8R8G8B8 = 6;
static const uint32 kDcFormatYUY2 = 7;
static const uint32 kDcFormatUYVY = 8;
static const uint32 kDcFormatYV12 = 0xf;			// 3 planes (I420 / YV12)
static const uint32 kDcFormatNV12 = 17;
static const uint32 kDcFormatNV16 = 18;

static const uint32 kDcColorSpace601 = 0;
static const uint32 kDcColorSpace709 = 1;

static const uint32 kDcTransparencyOpaque = 0;
static const uint32 kDcTransparencyKey = 2;

// Blend config values per blend mode (vs_dc_hw.c plane_commit).
static const uint32 kDcBlendPixelNone = 0x3548;	// out = a*fg + (1-a)*bg
static const uint32 kDcBlendPremulti = 0x3450;
static const uint32 kDcBlendCoverage = 0x3950;

// The DC needs 32-byte aligned strides (vs_dc_info.pitch_alignment) and
// takes 32-bit (memory-port) addresses only.
static const uint32 kDcPitchAlignment = 32;

// YUV -> RGB tables: C0..C8, D0..D2, Y clamp min/max, UV clamp min/max.
static const int32 kDcYuv601ToRgb[16] = {
	1196, 0, 1640, 1196,
	-404, -836, 1196, 2076,
	0, -916224, 558336, -1202944,
	64, 940, 64, 960
};

static const int32 kDcYuv709ToRgb[16] = {
	1196, 0, 1844, 1196,
	-220, -548, 1196, 2172,
	0, -1020672, 316672, -1188608,
	64, 940, 64, 960
};

// Default polyphase scaler filters (load_default_filter). The vertical
// table's tail is copied exactly as Linux ships it.
static const uint32 kDc8200HorizontalFilter[128] = {
	0x00000000, 0x20000000, 0x00002000, 0x00000000,
	0x00000000, 0x00000000, 0x23fd1c03, 0x00000000,
	0x00000000, 0x00000000, 0x181f0000, 0x000027e1,
	0x00000000, 0x00000000, 0x00000000, 0x2b981468,
	0x00000000, 0x00000000, 0x00000000, 0x10f00000,
	0x00002f10, 0x00000000, 0x00000000, 0x00000000,
	0x32390dc7, 0x00000000, 0x00000000, 0x00000000,
	0x0af50000, 0x0000350b, 0x00000000, 0x00000000,
	0x00000000, 0x3781087f, 0x00000000, 0x00000000,
	0x00000000, 0x06660000, 0x0000399a, 0x00000000,
	0x00000000, 0x00000000, 0x3b5904a7, 0x00000000,
	0x00000000, 0x00000000, 0x033c0000, 0x00003cc4,
	0x00000000, 0x00000000, 0x00000000, 0x3de1021f,
	0x00000000, 0x00000000, 0x00000000, 0x01470000,
	0x00003eb9, 0x00000000, 0x00000000, 0x00000000,
	0x3f5300ad, 0x00000000, 0x00000000, 0x00000000,
	0x00480000, 0x00003fb8, 0x00000000, 0x00000000,
	0x00000000, 0x3fef0011, 0x00000000, 0x00000000,
	0x00000000, 0x00000000, 0x00004000, 0x00000000,
	0x00000000, 0x00000000, 0x20002000, 0x00000000,
	0x00000000, 0x00000000, 0x1c030000, 0x000023fd,
	0x00000000, 0x00000000, 0x00000000, 0x27e1181f,
	0x00000000, 0x00000000, 0x00000000, 0x14680000,
	0x00002b98, 0x00000000, 0x00000000, 0x00000000,
	0x2f1010f0, 0x00000000, 0x00000000, 0x00000000,
	0x0dc70000, 0x00003239, 0x00000000, 0x00000000,
	0x00000000, 0x350b0af5, 0x00000000, 0x00000000,
	0x00000000, 0x087f0000, 0x00003781, 0x00000000,
	0x00000000, 0x00000000, 0x399a0666, 0x00000000,
	0x00000000, 0x00000000, 0x04a70000, 0x00003b59,
	0x00000000, 0x00000000, 0x00000000, 0x3cc4033c,
	0x00000000, 0x00000000, 0x00000000, 0x021f0000,
};

static const uint32 kDc8200VerticalFilter[128] = {
	0x00000000, 0x20000000, 0x00002000, 0x00000000,
	0x00000000, 0x00000000, 0x23fd1c03, 0x00000000,
	0x00000000, 0x00000000, 0x181f0000, 0x000027e1,
	0x00000000, 0x00000000, 0x00000000, 0x2b981468,
	0x00000000, 0x00000000, 0x00000000, 0x10f00000,
	0x00002f10, 0x00000000, 0x00000000, 0x00000000,
	0x32390dc7, 0x00000000, 0x00000000, 0x00000000,
	0x0af50000, 0x0000350b, 0x00000000, 0x00000000,
	0x00000000, 0x3781087f, 0x00000000, 0x00000000,
	0x00000000, 0x06660000, 0x0000399a, 0x00000000,
	0x00000000, 0x00000000, 0x3b5904a7, 0x00000000,
	0x00000000, 0x00000000, 0x033c0000, 0x00003cc4,
	0x00000000, 0x00000000, 0x00000000, 0x3de1021f,
	0x00000000, 0x00000000, 0x00000000, 0x01470000,
	0x00003eb9, 0x00000000, 0x00000000, 0x00000000,
	0x3f5300ad, 0x00000000, 0x00000000, 0x00000000,
	0x00480000, 0x00003fb8, 0x00000000, 0x00000000,
	0x00000000, 0x3fef0011, 0x00000000, 0x00000000,
	0x00000000, 0x00000000, 0x00004000, 0x00000000,
	0xcdcd0000, 0xfdfdfdfd, 0xabababab, 0xabababab,
	0x00000000, 0x00000000, 0x5ff5f456, 0x000f5f58,
	0x02cc6c78, 0x02cc0c28, 0xfeeefeee, 0xfeeefeee,
	0xfeeefeee, 0xfeeefeee, 0xfeeefeee, 0xfeeefeee,
	0xfeeefeee, 0xfeeefeee, 0xfeeefeee, 0xfeeefeee,
	0xfeeefeee, 0xfeeefeee, 0xfeeefeee, 0xfeeefeee,
	0xfeeefeee, 0xfeeefeee, 0xfeeefeee, 0xfeeefeee,
	0xfeeefeee, 0xfeeefeee, 0xfeeefeee, 0xfeeefeee,
	0xfeeefeee, 0xfeeefeee, 0xfeeefeee, 0xfeeefeee,
	0xfeeefeee, 0xfeeefeee, 0xfeeefeee, 0xfeeefeee,
	0xfeeefeee, 0xfeeefeee, 0xfeeefeee, 0xfeeefeee,
	0xfeeefeee, 0xfeeefeee, 0xfeeefeee, 0xfeeefeee,
	0xfeeefeee, 0xfeeefeee, 0xfeeefeee, 0xfeeefeee,
};

#endif	// DC8200_REGS_H
