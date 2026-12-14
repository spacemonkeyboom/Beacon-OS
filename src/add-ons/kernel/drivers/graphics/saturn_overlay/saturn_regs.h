/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Copyright 2026, The Beacon Project.
 *
 * SpacemiT K1 "Saturn" (Saturn-LE) display processor, HDMI pipeline
 * ("online2", 0xc0440000): the register facts saturn_overlay needs.
 *
 * Offsets and bit fields were computed from the bitfield register headers
 * of the SpacemiT Linux 6.6 DRM driver (drivers/gpu/drm/spacemit/dpu/
 * saturn_regs/ headers, GPL-2.0, "Copyright (C) 2023 Spacemit Co., Ltd.") with
 * gcc on the host (every named field: byte offset, shift, width), and
 * checked against the absolute offsets RT-Thread's Apache-2.0
 * fb-spacemit.c and the vendor U-Boot spacemit_dpu.c write. Format codes,
 * the YUV->RGB coefficient table, the RDMA control word, the scaler phase
 * formula, the fbc-memory partition and the TBU bypass come from Linux
 * dpu_saturn.c / saturn_fbcmem.c / spacemit_dmmu.c. The names are
 * Beacon's. See THIRD_PARTY.md.
 */
#ifndef SATURN_REGS_H
#define SATURN_REGS_H


#include <SupportDefs.h>


// #pragma mark - SoC facts (K1 SoC table; the U-Boot DT has no interrupts)


static const phys_addr_t kSaturnHdmiBase	= 0xc0440000;	// dpu "hdmi" reg
static const size_t kSaturnSize				= 0x2a000;
static const uint32 kSaturnOnlineIrq		= 139;	// PLIC: ONLINE_IRQ
static const phys_addr_t kK1ApmuBase		= 0xd4282800;
static const uint32 kApmuHdmiClkRes			= 0x1b8;	// APMU_HDMI_CLK_RES_CTRL
static const uint32 kApmuHdmiMclkGate		= 1u << 0;
static const uint32 kApmuHdmiReset			= 1u << 9;	// 1 = out of reset


// #pragma mark - DPU control (DPU_CTRL_BASE 0x500), pipeline "ctl2" = online2


static const uint32 kCtl2Normal			= 0x560;
static const uint32 kCtlRchEnShift		= 0;		// [11:0] one bit per RDMA
static const uint32 kCtlSclEnShift		= 12;		// [15:12] scaler i -> i + 1
static const uint32 kCtlOutctlEn		= 1u << 18;
static const uint32 kCtl2CfgReady		= 0x56c;	// bit 0: latch at vsync,
													// hardware clears it
static const uint32 kCtl2Timing			= 0x588;
static const uint32 kCtl2SwStart		= 0x58c;
static const uint32 kCtlScl0LayerId		= 0x5c0;	// [3:0] RDMA id
static const uint32 kCtlRdShadow		= 0x5e4;	// bit 0 (debug, not used)


// #pragma mark - interrupts (DPU_INT_BASE 0x900), online2 normal


static const uint32 kIntOnl2Mask		= 0x910;
static const uint32 kIntOnl2Status		= 0x938;	// write 1 to clear
static const uint32 kIntOnl2Raw			= 0x960;
static const uint32 kIntVsync			= 1u << 0;	// frm_timing_vsync
static const uint32 kIntEof				= 1u << 1;
static const uint32 kIntCfgReadyClear	= 1u << 4;	// cfg_rdy_clr
static const uint32 kIntUnderflow		= 1u << 9;	// frm_timing_unflow


// #pragma mark - RDMA n = 0xa80 + n * 0x100 (rdma_path_x.h)


static inline uint32
saturn_rdma(uint32 n)
{
	return 0xa80 + n * 0x100;
}

static const uint32 kRdmaVideo			= 1;	// RGB + raw YUV on Saturn-LE
static const uint32 kRdmaDesktop		= 3;	// U-Boot's frame buffer

enum {
	kRdmaLayerCtrl		= 0x00,	// layer_mode[1:0] outstanding[6:2]
								// req_conti[11:7] cmpsr_id[14:12]
								// axi_port[16:15] burst_len[24:17]
	kRdmaCompsrYOffset	= 0x04,	// composer y of the layer
	kRdmaSclRatioV		= 0x08,	// bit 20 = vertical scaling, [19:0] delta
	kRdmaInitPhaseVLow	= 0x0c,
	kRdmaInitPhaseVHigh	= 0x10,
	kRdmaAddr0Low		= 0x20,	// Y / packed
	kRdmaAddr0High		= 0x24,	// [1:0] (34-bit bus addresses)
	kRdmaAddr1Low		= 0x28,	// CbCr (NV12) / Cb (I420)
	kRdmaAddr1High		= 0x2c,
	kRdmaAddr2Low		= 0x30,	// Cr (I420)
	kRdmaAddr2High		= 0x34,
	kRdmaStride			= 0x38,	// plane 0 [15:0], plane 1/2 [31:16]
	kRdmaImageSize		= 0x3c,	// width [15:0], height [31:16]
	kRdmaCropStart		= 0x40,	// x [15:0], y [31:16]
	kRdmaCropEnd		= 0x44,	// inclusive
	kRdmaRotMode		= 0x70,	// format [5:0], uv_swap 6, rotation [9:7]
	kRdmaAfbcCfg		= 0x74,
	kRdmaFbcMem			= 0x78,	// size [15:0], start [27:16], map 28
								// (32-byte units)
	kRdmaCsc0			= 0x80,	// six words, two 14-bit coefficients each
	kRdmaAlpha01		= 0x98,
	kRdmaAlpha23		= 0x9c,
};

// Linux spacemit_plane_update_hw_channel(): burst 0xf, cmpsr = channel,
// outstanding 0xf, raw (not AFBC).
static inline uint32
saturn_rdma_layer_ctrl(uint32 composer)
{
	return (0xfu << 17) | ((composer & 7) << 12) | (0xfu << 2);
}

static const uint32 kSaturnComposerOnline2	= 2;

// RDMA pixel formats (Linux primary_fmts / RDMA_FMT_*)
enum {
	kSaturnFmtARGB8888	= 4,	// U-Boot's desktop
	kSaturnFmtXRGB8888	= 8,	// DRM XRGB8888 = Haiku B_RGB32 in memory
	kSaturnFmtYUYV		= 34,	// RDMA_FMT_VYUY_422_P1_8 (DRM YUYV)
	kSaturnFmtNV12		= 37,	// RDMA_FMT_YUV_420_P2_8
	kSaturnFmtI420		= 38,	// RDMA_FMT_YUV_420_P3_8 (DRM YUV420)
};

// fbc (line) memory of Saturn-LE, 32-byte units: bank 0 (RDMA0 + RDMA1)
// 44544 bytes, bank 1 (RDMA2 + RDMA3) 35712 (saturn_le_fbcmem_sizes).
// Linux saturn_adjust_rdma_fbcmem(): an odd RDMA whose even partner is
// idle gets the whole bank from 0, unshared: RDMA1 = start 0, size 1392,
// map 0 (RDMA0 is never used here). Reset value on the RV2: 0x440 for
// RDMA1 and RDMA3.
static const uint32 kFbcMemUnit			= 32;
static const uint32 kFbcMemRdma1Start	= 0;
static const uint32 kFbcMemRdma1Size	= 44544 / 32;	// 1392

static inline uint32
saturn_fbc_mem(uint32 start, uint32 size, bool map)
{
	return (size & 0xffff) | ((start & 0xfff) << 16) | (map ? 1u << 28 : 0);
}

// YUV -> RGB, 12 coefficients (3 rows of 3 + offset), Linux
// spacemit_yuv2rgb_coefs[][]: limited range.
static const int16 kSaturnYuv601Limited[12] = {
	1192,    0, 1635, -223,
	1192, -403, -833,  136,
	1192, 2065,    0, -277,
};
static const int16 kSaturnYuv709Limited[12] = {
	1192,    0, 1836, -248,
	1192, -218, -546,   77,
	1192, 2163,    0, -289,
};


// #pragma mark - MMU: TBU n control (MMU base 0x1680 + 0x100 + n * 0x40)


static inline uint32
saturn_tbu_ctrl(uint32 rdma)
{
	return 0x1680 + 0x100 + rdma * 2 * 0x40;	// TBU id = rdma * 2
}
// 0 = translation off: RDMA addresses are bus addresses
// (spacemit_dmmu_map(), contiguous buffers).


// #pragma mark - layer processor n = 0x2000 + n * 0x300 (prepipe_layer_proc_x.h)


static inline uint32
saturn_lp(uint32 n)
{
	return 0x2000 + n * 0x300;
}

enum {
	kLpCtrl			= 0x000,	// bit 0 layer_pro_en, 5 color_key_en
	kLpKeyR0		= 0x134,	// R thr0 [27:16] (gain_to_full [15:0])
	kLpKeyR1G0		= 0x138,	// R thr1 [11:0], G thr0 [27:16]
	kLpKeyG1B0		= 0x13c,	// G thr1 [11:0], B thr0 [27:16]
	kLpKeyB1		= 0x140,	// B thr1 [11:0]
};
static const uint32 kLpProcEnable		= 1u << 0;
static const uint32 kLpColorKeyEnable	= 1u << 5;


// #pragma mark - composer 2 = 0x4600 + 2 * 0x300 = 0x4c00 (cmps_x.h)


static const uint32 kCmp2 = 0x4c00;

enum {
	kCmpCtrl		= 0x00,	// bit 0 enable, output width [23:8]
	kCmpHeight		= 0x04,
	kCmpBgR			= 0x08,	// 12 bits each
	kCmpBgG			= 0x0c,
	kCmpBgB			= 0x10,
	kCmpBgA			= 0x14,	// 8 bits
};

// Layer k: 8 words at 0x38 + k * 0x20. Layer 0 is the TOP of the z order,
// layer 7 the bottom (Linux spacemit_planes.c: hw_pid = n_planes - 1 - i,
// zpos = 7 - hw_pid; confirmed on the RV2).
static inline uint32
saturn_cmp_layer(uint32 k)
{
	return kCmp2 + 0x38 + k * 0x20;
}

enum {
	kLayerSource	= 0x00,	// bit 0 en, [4:1] RDMA id, bit 5 solid
	kLayerSolidR	= 0x04,
	kLayerSolidG	= 0x08,
	kLayerSolidB	= 0x0c,
	kLayerKeyLeft	= 0x10,	// bit 0 color_key_en, left x [23:8]
	kLayerTopRight	= 0x14,	// top y [15:0], right x [31:16] (inclusive)
	kLayerBottom	= 0x18,	// bottom y [15:0], blend [17:16], alpha_sel 18
	kLayerAlpha		= 0x1c,	// alpha_factor [7:0], layer_alpha [23:16]
	kLayerWords		= 8,
};


// #pragma mark - online scaler 0 = 0x6000 (scaler_x.h)


static const uint32 kScaler0 = 0x6000;

enum {
	kSclCtrl		= 0x00,	// bit 0 hor, bit 1 ver, input width [23:8]
	kSclSize		= 0x04,	// input height [15:0], output width [31:16]
	kSclOutHeight	= 0x08,
	kSclHorPhaseLow	= 0x0c,	// 33-bit two's complement init phases
	kSclHorPhaseHi	= 0x10,
	kSclVerPhaseLow	= 0x14,
	kSclVerPhaseHi	= 0x18,
	kSclHorDelta	= 0x1c,	// in * 65536 / out, 20 bits
	kSclVerDelta	= 0x20,
};


// #pragma mark - output control 2 = 0x7000 + 2 * 0x8800 = 0x18000


static const uint32 kOut2Size		= 0x18000;	// width [12:0], height [29:16]
static const uint32 kOut2HPorch		= 0x18080;	// back [31:16], front [15:0]
static const uint32 kOut2VPorch		= 0x18084;
static const uint32 kOut2Sync		= 0x18088;	// vsync [25:16], hsync [9:0]
static const uint32 kOut2Active		= 0x1808c;	// width [15:0], height [31:16]


#endif	// SATURN_REGS_H
