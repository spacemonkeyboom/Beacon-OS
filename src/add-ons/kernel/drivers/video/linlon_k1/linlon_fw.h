/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Copyright 2026, The Beacon Project.
 * Ported from the Linux mvx driver, if/mvx_firmware.c,
 * if/mvx_firmware_cache.{c,h}, if/mvx_firmware_v2.c, if/mvx_firmware_v3.c:
 *   (C) COPYRIGHT 2021-2021 Arm Technology (China) Co., Ltd.
 *   SPDX-License-Identifier: GPL-2.0-only
 * See THIRD_PARTY.md.
 *
 * Host-independent half of the firmware interface: the .fwb header, the
 * per-session firmware image in VPU memory (text shared by all cores,
 * private and shared BSS pages per core), the protocol v3 memory regions
 * and the message-queue reader/writer. Like linlon_mmu.cpp it builds on
 * the host for tools/linlon_host_test.cpp.
 */
#ifndef LINLON_FW_H
#define LINLON_FW_H


#include "linlon_mmu.h"


// mvx_firmware_cache.h struct mvx_fw_header, the start of every .fwb file
struct linlon_fw_header {
	uint32_t	rasc_jmp;
	uint8_t		protocol_minor;
	uint8_t		protocol_major;
	uint8_t		reserved[2];
	uint8_t		info_string[56];
	uint8_t		part_number[8];
	uint8_t		svn_revision[8];
	uint8_t		version_string[16];
	uint32_t	text_length;
	uint32_t	bss_start_address;
	uint32_t	bss_bitmap_size;
	uint32_t	bss_bitmap[16];
	uint32_t	master_rw_start_address;
	uint32_t	master_rw_size;
};

#define LINLON_FW_TEXT_BASE		0x1000		// FW_TEXT_BASE_ADDR
#define LINLON_FW_MAX_CORES		8

//! A validated firmware file in kernel memory (mvx_fw_bin, non-secure).
struct linlon_fw_bin {
	const uint8_t*				data;
	size_t						size;
	const linlon_fw_header*		header;
	uint32_t					text_cnt;	// pages
	uint32_t					bss_cnt;	// private BSS pages per core
	uint32_t					sbss_cnt;	// shared BSS pages
};

//! Checks the header (fw_bin_validate() plus bounds the Linux code
//! trusts) and counts the pages (fw_bin_ready()).
int		linlon_fw_bin_parse(linlon_fw_bin* bin, const void* data, size_t size);


// protocol v3 regions (mvx_firmware_v3.c get_region_v3())
enum linlon_fw_region {
	LINLON_REGION_CORE_0 = 0,		// .. CORE_7
	LINLON_REGION_PROTECTED = 8,
	LINLON_REGION_FRAMEBUF,
	LINLON_REGION_MSG_HOST,
	LINLON_REGION_MSG_MVE,
	LINLON_REGION_BUF_IN_HOST,
	LINLON_REGION_BUF_IN_MVE,
	LINLON_REGION_BUF_OUT_HOST,
	LINLON_REGION_BUF_OUT_MVE,
	LINLON_REGION_RPC,
	LINLON_REGION_COUNT
};

int		linlon_fw_get_region(linlon_fw_region region, linlon_va* begin,
			linlon_va* end);


//! The firmware image of one session (fw_map()).
struct linlon_fw_image {
	linlon_pages*	text;
	linlon_pages*	bss;
	linlon_pages*	bss_shared;
	uint32_t		ncores;
};

int		linlon_fw_image_map(linlon_fw_image* image, linlon_mmu* mmu,
			const linlon_page_ops* ops, const linlon_fw_bin* bin,
			uint32_t ncores);
void	linlon_fw_image_unmap(linlon_fw_image* image, linlon_mmu* mmu);


//	#pragma mark - message queues (mvx_firmware_v2.c read/write_message)


struct mve_comm_area_host;
struct mve_comm_area_mve;

//! Reads one message from the firmware's out-queue. Returns 1 with
//! *code/*size/data filled, 0 when the queue is empty (or holds an
//! unknown code, which the Linux driver also leaves in place), or
//! LINLON_EFAULT/LINLON_ENOMEM for a broken queue/too-large message.
int		linlon_fw_read_message(volatile mve_comm_area_host* host,
			volatile mve_comm_area_mve* mve, uint32_t* code, void* data,
			size_t* size);
//! Writes one message to the host's in-queue; LINLON_EAGAIN when full.
int		linlon_fw_write_message(volatile mve_comm_area_host* host,
			volatile mve_comm_area_mve* mve, uint32_t code, const void* data,
			size_t size);


#endif	// LINLON_FW_H
