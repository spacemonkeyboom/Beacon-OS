/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Copyright 2026, The Beacon Project.
 *
 * Host-side check of the linlon_k1 MMU and firmware-image code against
 * the rules of the Linux mvx driver, with the real firmware files. Links
 * linlon_mmu.cpp and linlon_fw.cpp (GPL-2.0 ports), so it is GPL-2.0 too.
 *
 * Build and run on any Linux/Haiku host (no board needed):
 *   g++ -O1 -g -Wall -I.. -o /tmp/linlon_host_test linlon_host_test.cpp \
 *       ../linlon_mmu.cpp ../linlon_fw.cpp
 *   /tmp/linlon_host_test /path/to/linlon-v52_v76-80-2
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <set>
#include <string>
#include <vector>

#include "linlon_fw.h"
#include "linlon_mmu.h"
#include "mve_protocol_def.h"


static int sFailures;
static int sChecks;

#define CHECK(cond, ...) do { sChecks++; if (!(cond)) { sFailures++; \
	printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); \
	printf("\n"); } } while (0)


// fake page supplier: bus addresses from 0x1_0000_0000 - 2 GiB upwards,
// as the K1 would hand out for RAM above 4 GiB
static uint64_t sNextBus = 0x80000000ull;
static std::set<void*> sLive;

static int
host_alloc(void*, linlon_page* page)
{
	void* p = aligned_alloc(4096, 4096);
	if (p == NULL)
		return LINLON_ENOMEM;
	memset(p, 0, 4096);
	page->kva = p;
	page->bus = sNextBus;
	sNextBus += 4096;
	sLive.insert(p);
	return LINLON_OK;
}

static void
host_free(void*, const linlon_page* page)
{
	if (sLive.erase(page->kva) != 1)
		printf("FAIL: double/unknown free %p\n", page->kva);
	free(page->kva);
}

static const linlon_page_ops sOps = { host_alloc, host_free, NULL };


static std::vector<uint8_t>
read_file(const std::string& path)
{
	std::vector<uint8_t> data;
	FILE* f = fopen(path.c_str(), "rb");
	if (f == NULL)
		return data;
	fseek(f, 0, SEEK_END);
	data.resize(ftell(f));
	fseek(f, 0, SEEK_SET);
	if (fread(data.data(), 1, data.size(), f) != data.size())
		data.clear();
	fclose(f);
	return data;
}


static void
test_pte()
{
	// mvx_mmu_set_pte(): attr << 30 | (pa >> 12) << 2 | ap
	CHECK(linlon_mmu_set_pte(LINLON_ATTR_SHARED_RW, 0x123456000ull,
		LINLON_ACCESS_READ_WRITE) == ((3u << 30) | (0x123456u << 2) | 3u),
		"pte encoding");
	CHECK(linlon_mmu_set_pte(LINLON_ATTR_PRIVATE, 0xfffffff000ull,
		LINLON_ACCESS_NO) == (0xfffffffu << 2), "40-bit pa");
}


static void
test_pages()
{
	linlon_mmu mmu;
	CHECK(linlon_mmu_init(&mmu, &sOps) == LINLON_OK, "mmu init");
	linlon_pages* pages = linlon_pages_alloc(&sOps, 3, 8);
	CHECK(pages != NULL && pages->count == 3 && pages->capacity == 8,
		"pages alloc");
	const linlon_va va = MVE_MEM_REGION_PROTECTED_ADDR_BEGIN;
	CHECK(linlon_pages_map(&mmu, va, pages, LINLON_ATTR_SHARED_RW,
		LINLON_ACCESS_READ_WRITE) == LINLON_OK, "map");
	for (int i = 0; i < 8; i++) {
		linlon_pte pte = linlon_mmu_lookup(&mmu, va + i * 4096);
		if (i < 3) {
			CHECK(pte == linlon_mmu_set_pte(LINLON_ATTR_SHARED_RW,
				pages->page[i].bus, LINLON_ACCESS_READ_WRITE), "page %d", i);
		} else {
			CHECK(pte == linlon_mmu_set_pte(LINLON_ATTR_PRIVATE, 0x1000,
				LINLON_ACCESS_NO), "reserved page %d = dummy, got %#x", i,
				pte);
		}
	}
	// L1 entry points at an L2 table, private/read-only
	CHECK(mmu.l1_table[va >> 22] == linlon_mmu_set_pte(LINLON_ATTR_PRIVATE,
		mmu.l2_bus[va >> 22], LINLON_ACCESS_READ_ONLY), "l1 entry");
	// overlapping map refused with EAGAIN (rpc_mem_alloc moves on)
	linlon_pages* other = linlon_pages_alloc(&sOps, 1, 1);
	CHECK(linlon_pages_map(&mmu, va + 7 * 4096, other, LINLON_ATTR_SHARED_RW,
		LINLON_ACCESS_READ_WRITE) == LINLON_EAGAIN, "overlap -> EAGAIN");
	CHECK(linlon_pages_map(&mmu, va + 8 * 4096, other, LINLON_ATTR_SHARED_RW,
		LINLON_ACCESS_READ_WRITE) == LINLON_OK, "adjacent ok");
	// resize up and down remaps
	CHECK(linlon_pages_resize(pages, 6) == LINLON_OK, "grow");
	CHECK(linlon_mmu_lookup(&mmu, va + 5 * 4096) == linlon_mmu_set_pte(
		LINLON_ATTR_SHARED_RW, pages->page[5].bus, LINLON_ACCESS_READ_WRITE),
		"grown page mapped");
	CHECK(linlon_pages_resize(pages, 9) == LINLON_ENOMEM, "over capacity");
	CHECK(linlon_pages_resize(pages, 2) == LINLON_OK, "shrink");
	CHECK(linlon_mmu_lookup(&mmu, va + 2 * 4096) == linlon_mmu_set_pte(
		LINLON_ATTR_PRIVATE, 0x1000, LINLON_ACCESS_NO), "shrunk -> dummy");
	linlon_pages_free(pages);
	CHECK(linlon_mmu_lookup(&mmu, va) == 0, "freed pages unmapped");
	linlon_pages_free(other);
	linlon_mmu_destroy(&mmu);
	CHECK(sLive.empty(), "no leaked pages (%zu)", sLive.size());
}


static void
test_firmware(const std::string& dir, const char* name, uint32_t ncores)
{
	std::vector<uint8_t> file = read_file(dir + "/" + name);
	if (file.empty()) {
		printf("skip %s (not found)\n", name);
		return;
	}
	linlon_fw_bin bin;
	int ret = linlon_fw_bin_parse(&bin, file.data(), file.size());
	CHECK(ret == LINLON_OK, "%s parse %d", name, ret);
	if (ret != LINLON_OK)
		return;
	const linlon_fw_header* h = bin.header;
	if (ncores == 1) {
		printf("%-12s protocol %u.%u text %u B (%u pages) bss@%#x bits %u "
			"private %u shared %u mrw %#x+%#x version \"%.16s\"\n", name,
			h->protocol_major, h->protocol_minor, h->text_length,
			bin.text_cnt, h->bss_start_address, h->bss_bitmap_size,
			bin.bss_cnt, bin.sbss_cnt, h->master_rw_start_address,
			h->master_rw_size, (const char*)h->version_string);
	}

	linlon_mmu mmu;
	linlon_mmu_init(&mmu, &sOps);
	linlon_fw_image image;
	ret = linlon_fw_image_map(&image, &mmu, &sOps, &bin, ncores);
	CHECK(ret == LINLON_OK, "%s map %u cores: %d", name, ncores, ret);
	if (ret == LINLON_OK) {
		std::set<uint64_t> privateSeen;
		for (uint32_t core = 0; core < ncores; core++) {
			linlon_va base = core * 0x01000000u;
			for (uint32_t i = 0; i < bin.text_cnt; i++) {
				linlon_pte pte = linlon_mmu_lookup(&mmu, base + 0x1000
					+ i * 4096);
				CHECK(pte == linlon_mmu_set_pte(LINLON_ATTR_PRIVATE,
					image.text->page[i].bus, LINLON_ACCESS_EXECUTABLE),
					"%s core %u text page %u", name, core, i);
			}
			uint32_t va = h->bss_start_address;
			uint32_t mapped = 0;
			for (uint32_t i = 0; i < h->bss_bitmap_size; i++, va += 4096) {
				linlon_pte pte = linlon_mmu_lookup(&mmu, base + va);
				bool shared = va >= h->master_rw_start_address
					&& va < h->master_rw_start_address + h->master_rw_size;
				bool bit = (h->bss_bitmap[i >> 5] >> (i & 31)) & 1;
				if (shared || bit) {
					mapped++;
					CHECK((pte & 3) == LINLON_ACCESS_READ_WRITE
						&& (pte >> 30) == LINLON_ATTR_PRIVATE,
						"%s bss %u attr %#x", name, i, pte);
					uint64_t bus = (uint64_t)((pte >> 2) & 0xfffffff) << 12;
					if (!shared) {
						CHECK(privateSeen.insert(bus).second,
							"%s private page shared across cores", name);
					}
				} else {
					CHECK(pte == 0, "%s bss %u unmapped bit mapped", name, i);
				}
			}
			CHECK(mapped == bin.bss_cnt + bin.sbss_cnt, "%s mapped count",
				name);
		}
		// text bytes = file bytes [0, text_length)
		bool same = true;
		for (uint32_t off = 0; off < h->text_length; off += 4096) {
			uint32_t n = h->text_length - off < 4096 ? h->text_length - off
				: 4096;
			if (memcmp(image.text->page[off / 4096].kva, file.data() + off, n))
				same = false;
		}
		CHECK(same, "%s text copy", name);
		linlon_fw_image_unmap(&image, &mmu);
		CHECK(linlon_mmu_lookup(&mmu, 0x1000) == 0, "%s unmapped", name);
	}
	linlon_mmu_destroy(&mmu);
	CHECK(sLive.empty(), "%s leaked %zu pages", name, sLive.size());
}


static void
test_queues()
{
	static mve_comm_area_host host;
	static mve_comm_area_mve mve;
	memset((void*)&host, 0, sizeof(host));
	memset((void*)&mve, 0, sizeof(mve));

	// host -> firmware, many messages to force wrap-around
	uint32_t fwRead = 0;
	for (int n = 0; n < 3000; n++) {
		uint8_t payload[13];
		for (int i = 0; i < 13; i++)
			payload[i] = (uint8_t)(n + i);
		size_t size = n % 14;
		int ret = linlon_fw_write_message(&host, &mve, 1001 + n % 12, payload,
			size);
		CHECK(ret == LINLON_OK, "write %d: %d", n, ret);
		// firmware side consumes
		uint32_t word = host.in_data[fwRead];
		fwRead = (fwRead + 1) % MVE_COMM_QUEUE_SIZE_IN_WORDS;
		CHECK((word & 0xffff) == 1001u + n % 12 && (word >> 16) == size,
			"header %d %#x", n, word);
		uint8_t got[16];
		for (size_t i = 0; i < (size + 3) / 4; i++) {
			uint32_t w = host.in_data[fwRead];
			memcpy(got + i * 4, &w, 4);
			fwRead = (fwRead + 1) % MVE_COMM_QUEUE_SIZE_IN_WORDS;
		}
		CHECK(memcmp(got, payload, size) == 0, "payload %d", n);
		mve.in_rpos = fwRead;
		CHECK(host.in_wpos == fwRead, "wpos %d", n);
	}
	// queue full -> EAGAIN
	mve.in_rpos = host.in_wpos;
	int writes = 0;
	while (linlon_fw_write_message(&host, &mve, 1006, NULL, 0) == LINLON_OK)
		writes++;
	CHECK(writes == MVE_COMM_QUEUE_SIZE_IN_WORDS - 1, "capacity %d", writes);

	// firmware -> host
	uint32_t fwWrite = 0;
	for (int n = 0; n < 3000; n++) {
		uint32_t size = 4 * (n % 5) + 2;
		uint32_t header = (2001 + n % 19) | (size << 16);
		mve.out_data[fwWrite] = header;
		fwWrite = (fwWrite + 1) % MVE_COMM_QUEUE_SIZE_IN_WORDS;
		for (uint32_t i = 0; i < (size + 3) / 4; i++) {
			mve.out_data[fwWrite] = n * 100 + i;
			fwWrite = (fwWrite + 1) % MVE_COMM_QUEUE_SIZE_IN_WORDS;
		}
		mve.out_wpos = fwWrite;
		uint32_t code;
		uint32_t data[8];
		size_t got = sizeof(data);
		int ret = linlon_fw_read_message(&host, &mve, &code, data, &got);
		CHECK(ret == 1 && code == 2001u + n % 19 && got == size,
			"read %d ret %d code %u size %zu", n, ret, code, got);
		CHECK(data[0] == (uint32_t)n * 100, "read data %d", n);
		got = sizeof(data);
		CHECK(linlon_fw_read_message(&host, &mve, &code, data, &got) == 0,
			"empty after %d", n);
	}
}


int
main(int argc, char** argv)
{
	std::string dir = argc > 1 ? argv[1]
		: "/home/nelahi/beacon/firmware-local/k1x_vpu_v1";
	test_pte();
	test_pages();
	static const char* kFiles[] = { "h264dec.fwb", "hevcdec.fwb",
		"vp9dec.fwb", "vp8dec.fwb", "mpeg2dec.fwb", "mpeg4dec.fwb",
		"jpegdec.fwb", "h264enc.fwb", "hevcenc.fwb", "vp9enc.fwb",
		"vp8enc.fwb", "jpegenc.fwb" };
	for (const char* name : kFiles)
		for (uint32_t cores = 1; cores <= 4; cores++)
			test_firmware(dir, name, cores);
	test_queues();
	printf("%d checks, %d failures: %s\n", sChecks, sFailures,
		sFailures == 0 ? "PASS" : "FAIL");
	return sFailures == 0 ? 0 : 1;
}
