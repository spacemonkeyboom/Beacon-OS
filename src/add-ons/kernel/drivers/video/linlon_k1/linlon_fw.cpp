/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Copyright 2026, The Beacon Project.
 * Ported from the Linux mvx driver (if/mvx_firmware.c fw_map(),
 * fw_map_core(); if/mvx_firmware_cache.c fw_bin_validate(),
 * fw_bin_ready(); if/mvx_firmware_v2.c read32n(), read_message(),
 * write32n(), write_message(); if/mvx_firmware_v3.c get_region_v3()):
 *   (C) COPYRIGHT 2021-2021 Arm Technology (China) Co., Ltd.
 *   SPDX-License-Identifier: GPL-2.0-only
 * See linlon_fw.h and THIRD_PARTY.md.
 */


#include "linlon_fw.h"

#include <string.h>

#include "mve_protocol_def.h"


#if defined(__riscv)
#	define LINLON_WMB()	__asm__ __volatile__("fence w, w" ::: "memory")
#	define LINLON_RMB()	__asm__ __volatile__("fence r, r" ::: "memory")
#else
#	define LINLON_WMB()	__sync_synchronize()
#	define LINLON_RMB()	__sync_synchronize()
#endif

#define QUEUE_WORDS		MVE_COMM_QUEUE_SIZE_IN_WORDS


static inline bool
test_bit_32(uint32_t bit, const uint32_t* bitmap)
{
	return (bitmap[bit >> 5] & (1u << (bit & 0x1f))) != 0;
}


static inline bool
in_master_rw(const linlon_fw_header* header, uint32_t va)
{
	return va >= header->master_rw_start_address
		&& va < header->master_rw_start_address + header->master_rw_size;
}


int
linlon_fw_bin_parse(linlon_fw_bin* bin, const void* data, size_t size)
{
	memset(bin, 0, sizeof(*bin));
	if (data == NULL || size < sizeof(linlon_fw_header))
		return LINLON_EFAULT;
	const linlon_fw_header* header = (const linlon_fw_header*)data;
	if (header->text_length == 0 || header->text_length > size)
		return LINLON_EFAULT;
	// the bitmap has room for 512 pages; Linux trusts the size field
	if (header->bss_bitmap_size > sizeof(header->bss_bitmap) * 8)
		return LINLON_EFAULT;
	if (header->protocol_major != 2 && header->protocol_major != 3)
		return LINLON_EINVAL;
	// the text is mapped at 0x1000 of a 1 MiB core region
	if (header->text_length > 0x100000 - LINLON_FW_TEXT_BASE)
		return LINLON_EFAULT;

	bin->data = (const uint8_t*)data;
	bin->size = size;
	bin->header = header;
	bin->text_cnt = (header->text_length + LINLON_PAGE_SIZE - 1)
		>> LINLON_PAGE_SHIFT;

	uint32_t va = header->bss_start_address;
	for (uint32_t i = 0; i < header->bss_bitmap_size; i++) {
		if (in_master_rw(header, va))
			bin->sbss_cnt++;
		else if (test_bit_32(i, header->bss_bitmap))
			bin->bss_cnt++;
		va += LINLON_PAGE_SIZE;
	}
	return LINLON_OK;
}


int
linlon_fw_get_region(linlon_fw_region region, linlon_va* begin, linlon_va* end)
{
	switch (region) {
		case LINLON_REGION_PROTECTED:
			*begin = MVE_MEM_REGION_PROTECTED_ADDR_BEGIN;
			*end = MVE_MEM_REGION_PROTECTED_ADDR_END;
			return LINLON_OK;
		case LINLON_REGION_FRAMEBUF:
			*begin = MVE_MEM_REGION_FRAMEBUF_ADDR_BEGIN;
			*end = MVE_MEM_REGION_FRAMEBUF_ADDR_END;
			return LINLON_OK;
		case LINLON_REGION_MSG_HOST:
			*begin = MVE_COMM_MSG_INQ_ADDR;
			break;
		case LINLON_REGION_MSG_MVE:
			*begin = MVE_COMM_MSG_OUTQ_ADDR;
			break;
		case LINLON_REGION_BUF_IN_HOST:
			*begin = MVE_COMM_BUF_INQ_ADDR;
			break;
		case LINLON_REGION_BUF_IN_MVE:
			*begin = MVE_COMM_BUF_INRQ_ADDR;
			break;
		case LINLON_REGION_BUF_OUT_HOST:
			*begin = MVE_COMM_BUF_OUTQ_ADDR;
			break;
		case LINLON_REGION_BUF_OUT_MVE:
			*begin = MVE_COMM_BUF_OUTRQ_ADDR;
			break;
		case LINLON_REGION_RPC:
			*begin = MVE_COMM_RPC_ADDR;
			break;
		default:
			if (region >= LINLON_REGION_CORE_0
				&& region < LINLON_REGION_CORE_0 + LINLON_FW_MAX_CORES) {
				// MVE_MEM_REGION_FW_INSTANCEn: n * 16 MiB, 1 MiB long
				*begin = (uint32_t)(region - LINLON_REGION_CORE_0)
					* MVE_MEM_REGION_FW_INSTANCE1_ADDR_BEGIN;
				*end = *begin + (MVE_MEM_REGION_FW_INSTANCE0_ADDR_END
					- MVE_MEM_REGION_FW_INSTANCE0_ADDR_BEGIN);
				return LINLON_OK;
			}
			return LINLON_EINVAL;
	}
	*end = *begin + LINLON_PAGE_SIZE;
	return LINLON_OK;
}


//	#pragma mark - firmware image


//!	fw_map_core(): text at core base + 0x1000 (executable), then one BSS
//!	page per bitmap bit: shared pages inside the master RW range, private
//!	per-core pages for set bits elsewhere.
static int
map_core(linlon_fw_image* image, linlon_mmu* mmu, const linlon_fw_bin* bin,
	uint32_t core)
{
	const linlon_fw_header* header = bin->header;
	linlon_va base, end;
	int ret = linlon_fw_get_region((linlon_fw_region)(LINLON_REGION_CORE_0 + core),
		&base, &end);
	if (ret != LINLON_OK)
		return ret;

	ret = linlon_pages_map(mmu, base + LINLON_FW_TEXT_BASE, image->text,
		LINLON_ATTR_PRIVATE, LINLON_ACCESS_EXECUTABLE);
	if (ret != LINLON_OK)
		return ret;
	// one pages object, mapped once per core: forget the mapping so that
	// freeing it does not unmap only the last core (fw_unmap() unmaps the
	// core regions by VA instead)
	image->text->mmu = NULL;

	uint32_t bssIndex = core * bin->bss_cnt;
	uint32_t sharedIndex = 0;
	linlon_va va = header->bss_start_address;
	for (uint32_t i = 0; i < header->bss_bitmap_size; i++) {
		ret = LINLON_OK;
		if (in_master_rw(header, va)) {
			ret = linlon_mmu_map_pa(mmu, base + va,
				image->bss_shared->page[sharedIndex++].bus, LINLON_PAGE_SIZE,
				LINLON_ATTR_PRIVATE, LINLON_ACCESS_READ_WRITE);
		} else if (test_bit_32(i, header->bss_bitmap)) {
			ret = linlon_mmu_map_pa(mmu, base + va,
				image->bss->page[bssIndex++].bus, LINLON_PAGE_SIZE,
				LINLON_ATTR_PRIVATE, LINLON_ACCESS_READ_WRITE);
		}
		if (ret != LINLON_OK)
			return ret;
		va += LINLON_PAGE_SIZE;
	}
	return LINLON_OK;
}


int
linlon_fw_image_map(linlon_fw_image* image, linlon_mmu* mmu,
	const linlon_page_ops* ops, const linlon_fw_bin* bin, uint32_t ncores)
{
	memset(image, 0, sizeof(*image));
	if (ncores == 0 || ncores > LINLON_FW_MAX_CORES)
		return LINLON_EINVAL;
	image->ncores = ncores;

	int ret = LINLON_ENOMEM;
	image->text = linlon_pages_alloc(ops, bin->text_cnt, 0);
	image->bss = linlon_pages_alloc(ops, (size_t)bin->bss_cnt * ncores, 0);
	image->bss_shared = linlon_pages_alloc(ops, bin->sbss_cnt, 0);
	if (image->text == NULL || image->bss == NULL || image->bss_shared == NULL)
		goto fail;

	// the Linux driver copies the whole text, header included, to VA
	// 0x1000 (mvx_mmu_write(FW_TEXT_BASE_ADDR, fw->data, text_length))
	ret = linlon_pages_write(image->text, 0, bin->data,
		bin->header->text_length);
	if (ret != LINLON_OK)
		goto fail;

	for (uint32_t core = 0; core < ncores; core++) {
		ret = map_core(image, mmu, bin, core);
		if (ret != LINLON_OK)
			goto fail;
	}
	return LINLON_OK;

fail:
	linlon_fw_image_unmap(image, mmu);
	return ret;
}


void
linlon_fw_image_unmap(linlon_fw_image* image, linlon_mmu* mmu)
{
	// fw_unmap(): 4 MiB per core region by VA, then the pages
	for (uint32_t core = 0; core < image->ncores; core++) {
		linlon_va base, end;
		if (linlon_fw_get_region((linlon_fw_region)(LINLON_REGION_CORE_0 + core),
				&base, &end) == LINLON_OK) {
			linlon_mmu_unmap_va(mmu, base, 4 * 1024 * 1024);
		}
	}
	if (image->text != NULL)
		image->text->mmu = NULL;
	if (image->bss != NULL)
		image->bss->mmu = NULL;
	if (image->bss_shared != NULL)
		image->bss_shared->mmu = NULL;
	linlon_pages_free(image->text);
	linlon_pages_free(image->bss);
	linlon_pages_free(image->bss_shared);
	image->text = image->bss = image->bss_shared = NULL;
	image->ncores = 0;
}


//	#pragma mark - message queues


static uint32_t
read32n(volatile uint32_t* src, uint32_t offset, uint32_t* dst, size_t size)
{
	for (; size >= sizeof(uint32_t); size -= sizeof(uint32_t)) {
		*dst++ = src[offset];
		offset = (offset + 1) % QUEUE_WORDS;
	}
	if (size != 0) {
		uint32_t word = src[offset];
		memcpy(dst, &word, size);
		offset = (offset + 1) % QUEUE_WORDS;
	}
	return offset;
}


static uint32_t
write32n(volatile uint32_t* dst, uint32_t offset, const uint32_t* src,
	size_t size)
{
	for (; size >= sizeof(uint32_t); size -= sizeof(uint32_t)) {
		dst[offset] = *src++;
		offset = (offset + 1) % QUEUE_WORDS;
	}
	if (size != 0) {
		uint32_t word = 0;
		memcpy(&word, src, size);
		dst[offset] = word;
		offset = (offset + 1) % QUEUE_WORDS;
	}
	return offset;
}


static inline bool
known_code(uint32_t code)
{
	return (code >= 1001 && code <= 1013) || (code >= 2001 && code <= 2019)
		|| (code >= 3001 && code <= 3004);
}


int
linlon_fw_read_message(volatile mve_comm_area_host* host,
	volatile mve_comm_area_mve* mve, uint32_t* code, void* data, size_t* size)
{
	uint32_t rpos = host->out_rpos;
	int32_t capacity = (int32_t)mve->out_wpos - (int32_t)rpos;
	if (capacity < 0)
		capacity += QUEUE_WORDS;
	if (capacity <= 0)
		return 0;
	if (rpos >= QUEUE_WORDS)
		return LINLON_EFAULT;

	// the write pointer was read before the data
	LINLON_RMB();

	struct mve_msg_header header;
	rpos = read32n(mve->out_data, rpos, (uint32_t*)&header, sizeof(header));
	if (!known_code(header.code))
		return 0;

	capacity -= (int32_t)((sizeof(header) + header.size + 3) / 4);
	if (capacity < 0)
		return LINLON_EFAULT;
	if (header.size > *size)
		return LINLON_ENOMEM;

	rpos = read32n(mve->out_data, rpos, (uint32_t*)data, header.size);
	// data read before the slots are handed back
	LINLON_RMB();
	LINLON_WMB();
	host->out_rpos = (uint16_t)rpos;

	*code = header.code;
	*size = header.size;
	return 1;
}


int
linlon_fw_write_message(volatile mve_comm_area_host* host,
	volatile mve_comm_area_mve* mve, uint32_t code, const void* data,
	size_t size)
{
	struct mve_msg_header header;
	header.code = (uint16_t)code;
	header.size = (uint16_t)size;

	uint32_t wpos = host->in_wpos;
	if (wpos >= QUEUE_WORDS)
		return LINLON_EFAULT;
	int32_t capacity = (int32_t)mve->in_rpos - (int32_t)wpos;
	if (capacity <= 0)
		capacity += QUEUE_WORDS;
	capacity -= (int32_t)((sizeof(header) + size + 3) / 4);
	if (capacity <= 0)
		return LINLON_EAGAIN;

	// `data` may be unaligned or not a multiple of 4: bounce it
	uint32_t words[MVE_RPC_DATA_SIZE_IN_WORDS + 3];
	if (size > sizeof(words))
		return LINLON_EINVAL;
	memset(words, 0, sizeof(words));
	if (size > 0)
		memcpy(words, data, size);

	wpos = write32n(host->in_data, wpos, (const uint32_t*)&header,
		sizeof(header));
	if (size > 0)
		wpos = write32n(host->in_data, wpos, words, size);
	// message before the write pointer
	LINLON_WMB();
	host->in_wpos = (uint16_t)wpos;
	return LINLON_OK;
}
