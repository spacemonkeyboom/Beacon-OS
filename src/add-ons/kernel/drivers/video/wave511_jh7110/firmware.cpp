/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright 2026, The Beacon Project.
 *
 * Beacon firmware load for the JH7110 Wave511. No third-party code and
 * no firmware bytes. chagall.bin is read from the path the caller
 * passes. wave511_dec_fw.bin is a different file and is not opened.
 *
 * wave511_firmware_load() does not call the load. Clocks, resets, and
 * the VDEC power domain stay in syscrg.cpp. This file does not arm
 * them and does not touch GPIO.
 */


#include "firmware.h"

#include "syscrg.h"

#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>

#include <KernelExport.h>
#include <syscalls.h>


#define INFO(x...)	dprintf("wave511_jh7110: " x)
#define ERROR(x...)	dprintf("wave511_jh7110: ERROR: " x)


// Decoder window. The product id is one 32-bit word at byte 0x1044.
// A load from this window while the clocks are gated can stall the bus,
// so the load below refuses to map until syscrg has enabled the block.
static const phys_addr_t kDecoderPhys = 0x130a0000;
static const size_t kDecoderSize = 0x10000;
static const uint32 kProductOffset = 0x1044;
static const uint32 kCurPcOffset = 0x0004;
static const uint32 kWave511Code = 0x5110;
static const uint32 kWave515Code = 0x5150;

static const uint32 kPoConf = 0x0000;
static const uint32 kRemapCtrl = 0x0060;
static const uint32 kRemapVaddr = 0x0064;
static const uint32 kRemapPaddr = 0x0068;
static const uint32 kRemapCoreStart = 0x006c;
static const uint32 kBusyStatus = 0x0070;
static const uint32 kCommand = 0x0100;
static const uint32 kCodeBase = 0x0110;
static const uint32 kCodeSizeReg = 0x0114;
static const uint32 kCommandLast = 0x01fc;
static const uint32 kInitCommand = 0x0001;

// Init registers the November 30 image did not write. Offsets and values
// are from the wave5 init (wave5-regdefine.h, wave5-hw.c wave5_vpu_init,
// StarFive 6.12 tree, BSD-3-Clause option; see THIRD_PARTY.md).
static const uint32 kRetSuccess = 0x0108;
static const uint32 kRetFailReason = 0x010c;
static const uint32 kCodeParam = 0x0118;
static const uint32 kTempBase = 0x011c;
static const uint32 kTempSize = 0x0120;
static const uint32 kHwOption = 0x012c;
static const uint32 kSecAxiParam = 0x0180;
static const uint32 kFioCtrl = 0x0020;
static const uint32 kFioData = 0x0024;
static const uint32 kFioReady = 1u << 31;
static const uint32 kFioWrite = 1u << 16;
static const uint32 kVpuConfig0 = 0x0098;
static const uint32 kConfig0Backbone = 1u << 16;
static const uint32 kBackboneProgAxiId = 0xfe00 + 0x00c;
static const uint32 kBackboneProcExtAddr = 0xfe00 + 0x0c0;
static const uint32 kBackboneAxiParam = 0xfe00 + 0x0e0;

// SiFive L2 Flush64, same page and offset dwmac maps. One store writes
// a line back and drops it. There is no second register.
static const phys_addr_t kCcachePhys = 0x02010000;
static const uint32 kFlush64Offset = 0x200;
static const uint32 kCacheLine = 64;

// Display scanout alias. Not added to a Wave511 address and not written
// to Flush64. get_memory_map's address is the memory-port address.
static const phys_addr_t kDisplayAlias = 0x400000000ULL;
static const phys_addr_t kFourGiB = 0x100000000ULL;

static const size_t kChagallBytes = 949120;
static const off_t kOtherFirmwareBytes = 952768;
static const size_t kCodeBytes = 2 * 1024 * 1024;
static const size_t kTempBytes = 1024 * 1024;
static const size_t kCommonBytes = kCodeBytes + kTempBytes;
static const size_t kCodeAlign = 4096;
static const size_t kCodeSize = kCodeBytes & ~(kCodeAlign - 1);
static const size_t kRemapPage = 1024 * 1024;

// The notes say to wait until the busy word clears and do not give a
// bound. One second, then B_TIMED_OUT. The DMA area is kept either way
// once the code base has been stored.
static const int kInitWaitMs = 1000;

static_assert(kWave511Code != kWave515Code, "511 does not use the 515 size");
static_assert(kCodeSize == kCodeBytes, "2 MiB is already 4 KiB aligned");
static_assert(kCodeSize >= kChagallBytes * 2, "code area holds two copies");
static_assert(kChagallBytes < kCodeBytes, "file fits in the code area");
static_assert(kCommonBytes == (2 * 1024 * 1024) + (1024 * 1024),
	"non-515 common buffer");
static_assert(kCommonBytes % 4096 == 0, "common buffer is page sized");
static_assert(kProductOffset + sizeof(uint32) <= kDecoderSize,
	"product id inside the decoder window");
static_assert(kFlush64Offset + sizeof(uint64) <= 4096,
	"Flush64 inside the ccache page");


// Kept after a successful handoff so the device still has the buffer.
// Not deleted. A second load is refused.
static area_id sFirmwareArea = -1;
static phys_addr_t sFirmwarePhys = 0;
static bool sHandedToDevice = false;
// Set once INIT_VPU finished and the firmware reported success.
static bool sFirmwareRunning = false;


static void
io_fence()
{
	__asm__ __volatile__("fence iorw, iorw" ::: "memory");
}


static void
unmap(area_id& area)
{
	if (area >= 0)
		delete_area(area);
	area = -1;
}


// Address spec only. B_UNCACHED_MEMORY is not passed: on this CPU the
// memory-type hook returns B_OK and does not change the page.
static status_t
map_rw(const char* name, phys_addr_t phys, size_t size, area_id& area,
	volatile uint32*& regs)
{
	void* mapped = NULL;
	area = map_physical_memory(name, phys, size, B_ANY_KERNEL_ADDRESS,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, &mapped);
	if (area < 0) {
		regs = NULL;
		return (status_t)area;
	}
	regs = (volatile uint32*)mapped;
	return B_OK;
}


static uint32
read_reg(volatile uint32* regs, uint32 offset)
{
	io_fence();
	return regs[offset / 4];
}


static void
write_reg(volatile uint32* regs, uint32 offset, uint32 value)
{
	regs[offset / 4] = value;
	io_fence();
}


static const char*
leaf_name(const char* path)
{
	if (path == NULL || path[0] == '\0')
		return NULL;
	const char* slash = strrchr(path, '/');
	if (slash == NULL)
		return path;
	if (slash[1] == '\0')
		return NULL;
	return slash + 1;
}


// The leaf must be chagall.bin. The other decoder name is not this file,
// even when a tree symlinks one onto the other. monet.bin and the CODA
// and WAVE521C blobs are not playback firmware for this block.
static status_t
reject_other_firmware(const char* path)
{
	const char* leaf = leaf_name(path);
	if (leaf == NULL)
		return B_BAD_VALUE;
	if (strcmp(leaf, "wave511_dec_fw.bin") == 0) {
		ERROR("wave511_dec_fw.bin is not chagall.bin\n");
		return B_BAD_VALUE;
	}
	if (strcmp(leaf, "chagall.bin") != 0) {
		ERROR("firmware file %s is not chagall.bin\n", leaf);
		return B_BAD_VALUE;
	}
	return B_OK;
}


static bool
memory_port_address(phys_addr_t address, size_t size)
{
	if (size == 0 || address >= kFourGiB || address >= kDisplayAlias)
		return false;
	if ((address & kDisplayAlias) != 0)
		return false;
	if (address > kFourGiB - size)
		return false;
	return true;
}


// Same stores as DwmacDevice::_FlushPhys. That method is private and is
// not called. The address is the get_memory_map address, not the alias.
static status_t
flush_phys(volatile uint64* flush64, phys_addr_t address, size_t size)
{
	if (flush64 == NULL || size == 0)
		return B_BAD_VALUE;
	if (!memory_port_address(address, size))
		return B_BAD_ADDRESS;

	io_fence();
	phys_addr_t line = address & ~(phys_addr_t)(kCacheLine - 1);
	phys_addr_t end = address + size;
	for (; line < end; line += kCacheLine) {
		*flush64 = line;
		io_fence();
	}
	return B_OK;
}


static status_t
alloc_firmware_area(area_id& area, uint8*& base, phys_addr_t& phys)
{
	void* mapped = NULL;
	// One run, below 4 GiB. Not B_UNCACHED_MEMORY, and not a DMAResource.
	area = create_area("wave511 firmware", &mapped, B_ANY_KERNEL_ADDRESS,
		kCommonBytes, B_32_BIT_CONTIGUOUS,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA);
	if (area < 0) {
		base = NULL;
		return (status_t)area;
	}
	base = (uint8*)mapped;

	physical_entry entry;
	int32 mapStatus = get_memory_map(base, kCommonBytes, &entry, 1);
	if (mapStatus != B_OK || entry.size < kCommonBytes
		|| !memory_port_address(entry.address, kCommonBytes)
		|| (entry.address & (kCodeAlign - 1)) != 0) {
		unmap(area);
		base = NULL;
		if (mapStatus != B_OK)
			return (status_t)mapStatus;
		return B_BAD_ADDRESS;
	}

	// Programmed as returned. The display alias is not added.
	phys = entry.address;
	return B_OK;
}


static status_t
read_exact(int fd, uint8* dest, size_t size)
{
	size_t got = 0;
	while (got < size) {
		ssize_t n = _kern_read(fd, (off_t)got, dest + got, size - got);
		if (n < 0)
			return (status_t)n;
		if (n == 0)
			return B_IO_ERROR;
		got += (size_t)n;
	}
	return B_OK;
}


static void
zero_command(volatile uint32* regs)
{
	write_reg(regs, kPoConf, 0);
	for (uint32 offset = kCommand; offset <= kCommandLast; offset += 4)
		write_reg(regs, offset, 0);
}


// index 0 and index 1. Virtual and physical pages are index * 1 MiB
// from their bases. The enable bit is written last.
static status_t
remap_pages(volatile uint32* regs, phys_addr_t codePhys)
{
	uint32 sizeBits = (uint32)(kRemapPage >> 12) & 0x1ff;
	for (uint32 index = 0; index < 2; index++) {
		phys_addr_t page = codePhys + (phys_addr_t)index * kRemapPage;
		if (!memory_port_address(page, kRemapPage))
			return B_BAD_ADDRESS;
		// Control word first, then the addresses, in the order the
		// wave5 remap_page() writes them. The November 30 image wrote
		// control last; that order was never seen to work anywhere.
		write_reg(regs, kRemapCtrl,
			(1u << 31) | (index << 12) | (1u << 11) | sizeBits);
		write_reg(regs, kRemapVaddr, index * (uint32)kRemapPage);
		write_reg(regs, kRemapPaddr, (uint32)page);
	}
	return B_OK;
}


// FIO write into the backbone block, bounded. A timeout is logged and
// the load goes on, as wave5_fio_writel does.
static void
fio_write(volatile uint32* regs, uint32 address, uint32 value)
{
	write_reg(regs, kFioData, value);
	write_reg(regs, kFioCtrl, (address & 0xffff) | kFioWrite);
	for (int i = 0; i < 1000; i++) {
		if ((read_reg(regs, kFioCtrl) & kFioReady) != 0)
			return;
		spin(10);
	}
	ERROR("FIO write %#" B_PRIx32 " timed out\n", address);
}


static void
write_init_params(volatile uint32* regs, phys_addr_t codePhys)
{
	write_reg(regs, kCodeParam, 0);
	write_reg(regs, kTempBase, (uint32)(codePhys + kCodeSize));
	write_reg(regs, kTempSize, (uint32)kTempBytes);
	write_reg(regs, kHwOption, 0);
	fio_write(regs, kBackboneProcExtAddr, 0);
	fio_write(regs, kBackboneAxiParam, 0);
	write_reg(regs, kSecAxiParam, 0);
	if ((read_reg(regs, kVpuConfig0) & kConfig0Backbone) != 0)
		fio_write(regs, kBackboneProgAxiId, 0);
}


static void
issue_init(volatile uint32* regs)
{
	write_reg(regs, kBusyStatus, 1);
	write_reg(regs, kCommand, kInitCommand);
	write_reg(regs, kRemapCoreStart, 1);
}


static status_t
wait_init(volatile uint32* regs)
{
	for (int i = 0; i < kInitWaitMs; i++) {
		if (read_reg(regs, kBusyStatus) == 0)
			return B_OK;
		snooze(1000);
	}
	ERROR("init still busy after %d ms\n", kInitWaitMs);
	return B_TIMED_OUT;
}


// Where chagall.bin may be, in order (see firmware.h).
static const char* const kChagallPaths[] = {
	"/boot/system/data/firmware/wave511/chagall.bin",
	"/boot/system/non-packaged/data/firmware/wave511/chagall.bin",
	"/boot/home/chagall.bin",
};


const char*
wave511_firmware_find_chagall()
{
	for (size_t i = 0; i < B_COUNT_OF(kChagallPaths); i++) {
		struct stat st;
		if (_kern_read_stat(-1, kChagallPaths[i], true, &st, sizeof(st))
				== B_OK && S_ISREG(st.st_mode)) {
			return kChagallPaths[i];
		}
	}
	return kChagallPaths[0];
}


status_t
wave511_firmware_load_chagall(const char* path)
{
	// Name first, so the other blob is never opened and the decoder is
	// not mapped for a path this driver will not use.
	status_t status = reject_other_firmware(path);
	if (status != B_OK)
		return status;
	if (sHandedToDevice)
		return B_BUSY;
	if (!wave511_syscrg_did_enable()) {
		ERROR("clocks are not on; not reading the decoder\n");
		return B_NOT_ALLOWED;
	}

	area_id regsArea = -1;
	volatile uint32* regs = NULL;
	status = map_rw("wave511 registers rw", kDecoderPhys, kDecoderSize,
		regsArea, regs);
	if (status != B_OK)
		return status;

	int fd = -1;
	area_id dmaArea = -1;
	uint8* dma = NULL;
	phys_addr_t dmaPhys = 0;
	area_id ccacheArea = -1;
	volatile uint32* ccache = NULL;
	volatile uint64* flush64 = NULL;
	struct stat st;
	uint32 code = 0;
	uint32 pc = 0;

	code = read_reg(regs, kProductOffset);
	if (code != kWave511Code) {
		ERROR("product code %#" B_PRIx32 " is not %#" B_PRIx32 "\n",
			code, kWave511Code);
		status = B_BAD_VALUE;
		goto fail;
	}
	INFO("product code %#" B_PRIx32 "\n", code);

	// Already running. Do not copy over it.
	pc = read_reg(regs, kCurPcOffset);
	if (pc != 0) {
		ERROR("vcpu pc %#" B_PRIx32 " is running; not copying firmware\n",
			pc);
		status = B_BUSY;
		goto fail;
	}

	fd = _kern_open(-1, path, O_RDONLY, 0);
	if (fd < 0) {
		status = (status_t)fd;
		ERROR("open %s: %s\n", path, strerror(status));
		goto fail;
	}

	status = _kern_read_stat(fd, NULL, false, &st, sizeof(st));
	if (status != B_OK)
		goto fail;
	if (!S_ISREG(st.st_mode)) {
		ERROR("chagall.bin is not a regular file\n");
		status = B_BAD_VALUE;
		goto fail;
	}
	if (st.st_size == kOtherFirmwareBytes) {
		ERROR("refusing %" B_PRIdOFF
			"-byte firmware; that size is not chagall.bin\n",
			(int64)st.st_size);
		status = B_BAD_VALUE;
		goto fail;
	}
	if (st.st_size != (off_t)kChagallBytes) {
		ERROR("chagall.bin is %" B_PRIdOFF " bytes, not %" B_PRIuSIZE "\n",
			(int64)st.st_size, kChagallBytes);
		status = B_BAD_VALUE;
		goto fail;
	}

	status = alloc_firmware_area(dmaArea, dma, dmaPhys);
	if (status != B_OK)
		goto fail;

	status = map_rw("wave511 ccache", kCcachePhys, B_PAGE_SIZE, ccacheArea,
		ccache);
	if (status != B_OK)
		goto fail;
	flush64 = (volatile uint64*)((addr_t)ccache + kFlush64Offset);

	// File lands at offset 0. The 0x2D000 secondary-AXI window is not
	// a copy destination. The rest of the common buffer stays zero and
	// is flushed with the file, before the device is pointed at it.
	memset(dma, 0, kCommonBytes);
	status = read_exact(fd, dma, kChagallBytes);
	_kern_close(fd);
	fd = -1;
	if (status != B_OK)
		goto fail;

	status = flush_phys(flush64, dmaPhys, kCommonBytes);
	if (status != B_OK)
		goto fail;

	// From here the device may read the buffer. Do not delete it.
	sHandedToDevice = true;
	sFirmwareArea = dmaArea;
	sFirmwarePhys = dmaPhys;
	dmaArea = -1;

	zero_command(regs);
	write_reg(regs, kCodeBase, (uint32)dmaPhys);
	write_reg(regs, kCodeSizeReg, (uint32)kCodeSize);
	status = remap_pages(regs, dmaPhys);
	if (status != B_OK)
		goto out;
	write_init_params(regs, dmaPhys);

	issue_init(regs);
	status = wait_init(regs);
	if (status == B_OK && read_reg(regs, kRetSuccess) == 0) {
		ERROR("init refused, fail reason %#" B_PRIx32 "\n",
			read_reg(regs, kRetFailReason));
		status = B_ERROR;
	}
	if (status == B_OK) {
		sFirmwareRunning = true;
		INFO("chagall.bin (%" B_PRIuSIZE " bytes) area %" B_PRId32
			" at %#" B_PRIxPHYSADDR "\n",
			kChagallBytes, sFirmwareArea, sFirmwarePhys);
	}

	if (status != B_OK) {
		// The VCPU has the buffer and did not report success. Stop it
		// before it can touch anything else. The DMA area stays
		// allocated (sFirmwareArea) because the VCPU may have used it.
		ERROR("init failed (%s); holding the decoder in reset\n",
			strerror(status));
		wave511_syscrg_hold_resets();
	}

out:
	unmap(ccacheArea);
	unmap(regsArea);
	return status;

fail:
	if (fd >= 0)
		_kern_close(fd);
	unmap(dmaArea);
	unmap(ccacheArea);
	unmap(regsArea);
	return status;
}


// #pragma mark - recovery (2026-12-06)


// Bus quiesce and soft reset, from wave5_vpu_reset() (wave5-hw.c,
// BSD-3-Clause option): the offsets, the bit values and the order.
static const uint32 kVpuResetReq = 0x0050;
static const uint32 kVpuResetStatus = 0x0054;
static const uint32 kRstBlockAll = 0x3fffffff;
static const uint32 kConfig0VcoreBackbone = 1u << 22;
static const uint32 kConfig0VcpuBackbone = 1u << 28;
static const uint32 kGdiBusCtrl = 0x8800 + 0x0f0;
static const uint32 kGdiBusStatus = 0x8800 + 0x0f4;
static const uint32 kBackboneBusCtrlVcpu = 0xfe00 + 0x010;
static const uint32 kBackboneBusStatusVcpu = 0xfe00 + 0x014;
static const uint32 kBackboneBusCtrlVcore0 = 0x8e00 + 0x010;
static const uint32 kBackboneBusStatusVcore0 = 0x8e00 + 0x014;
static const uint32 kCombinedBusCtrl = 0xfe00 + 0x010;
static const uint32 kCombinedBusStatus = 0xfe00 + 0x014;
static const uint32 kBusIdleWave511 = 0x3f;
static const int kQuiesceWaitMs = 100;
static const int kResetWaitMs = 100;


static bool
fio_read(volatile uint32* regs, uint32 address, uint32& value)
{
	write_reg(regs, kFioCtrl, address & 0xffff);
	for (int i = 0; i < 1000; i++) {
		if ((read_reg(regs, kFioCtrl) & kFioReady) != 0) {
			value = read_reg(regs, kFioData);
			return true;
		}
		spin(10);
	}
	return false;
}


// Disables new bus requests and waits until the outstanding ones are done.
static bool
fio_wait_value(volatile uint32* regs, uint32 address, uint32 want)
{
	uint32 value = 0;
	for (int ms = 0; ms < kQuiesceWaitMs; ms++) {
		if (fio_read(regs, address, value) && value == want)
			return true;
		snooze(1000);
	}
	ERROR("recover: bus status %#" B_PRIx32 " = %#" B_PRIx32 ", want %#"
		B_PRIx32 "\n", address, value, want);
	return false;
}


static bool
quiesce_bus(volatile uint32* regs, uint32 config0)
{
	bool quiet = true;
	if ((config0 & kConfig0Backbone) != 0) {
		if ((config0 & kConfig0VcoreBackbone) != 0) {
			if ((config0 & kConfig0VcpuBackbone) != 0) {
				fio_write(regs, kBackboneBusCtrlVcpu, 0xff);
				quiet = fio_wait_value(regs, kBackboneBusStatusVcpu, 0)
					&& quiet;
			}
			fio_write(regs, kBackboneBusCtrlVcore0, 0x7);
			quiet = fio_wait_value(regs, kBackboneBusStatusVcore0,
				kBusIdleWave511) && quiet;
		} else {
			fio_write(regs, kCombinedBusCtrl, 0x7);
			quiet = fio_wait_value(regs, kCombinedBusStatus, kBusIdleWave511)
				&& quiet;
		}
	} else {
		fio_write(regs, kGdiBusCtrl, 0x100);
		quiet = fio_wait_value(regs, kGdiBusStatus, kBusIdleWave511);
	}
	return quiet;
}


static void
release_bus(volatile uint32* regs, uint32 config0)
{
	if ((config0 & kConfig0Backbone) != 0) {
		if ((config0 & kConfig0VcoreBackbone) != 0) {
			if ((config0 & kConfig0VcpuBackbone) != 0)
				fio_write(regs, kBackboneBusCtrlVcpu, 0);
			fio_write(regs, kBackboneBusCtrlVcore0, 0);
		} else
			fio_write(regs, kCombinedBusCtrl, 0);
	} else
		fio_write(regs, kGdiBusCtrl, 0);
}


static bool
soft_reset(volatile uint32* regs)
{
	write_reg(regs, kVpuResetReq, kRstBlockAll);
	bool done = false;
	for (int ms = 0; ms < kResetWaitMs; ms++) {
		if (read_reg(regs, kVpuResetStatus) == 0) {
			done = true;
			break;
		}
		snooze(1000);
	}
	write_reg(regs, kVpuResetReq, 0);
	if (!done) {
		ERROR("recover: reset status still %#" B_PRIx32 "\n",
			read_reg(regs, kVpuResetStatus));
	}
	return done;
}


// Stops a wedged VPU and starts chagall.bin again in the firmware area
// it already owns (wave5_vpu_init() order: firmware into the buffer,
// PO_CONF 0, reset, remap, init registers, INIT_VPU). `stopped` is true
// once the VPU can no longer master the bus (bus quiesced and reset, or
// the SYSCRG reset lines asserted and released), so the caller may free
// the DMA areas of the stream that wedged.
status_t
wave511_firmware_recover(bool& stopped)
{
	stopped = false;
	if (!sHandedToDevice || sFirmwareArea < 0)
		return B_NOT_ALLOWED;
	// Held after an earlier failed recovery: release the block first.
	if (!wave511_syscrg_did_enable() && wave511_syscrg_reset_cycle() != B_OK)
		return B_NOT_ALLOWED;
	bigtime_t start = system_time();

	area_id regsArea = -1;
	volatile uint32* regs = NULL;
	status_t status = map_rw("wave511 recover regs", kDecoderPhys,
		kDecoderSize, regsArea, regs);
	if (status != B_OK)
		return status;
	area_id ccacheArea = -1;
	volatile uint32* ccache = NULL;
	status = map_rw("wave511 recover ccache", kCcachePhys, B_PAGE_SIZE,
		ccacheArea, ccache);
	if (status != B_OK) {
		unmap(regsArea);
		return status;
	}
	volatile uint64* flush64 = (volatile uint64*)((addr_t)ccache
		+ kFlush64Offset);
	uint32 pcBefore = read_reg(regs, kCurPcOffset);
	sFirmwareRunning = false;

	// The VPU does not answer: clear BUSY by hand (as wave5_vpu_reset).
	write_reg(regs, kBusyStatus, 0);
	uint32 config0 = read_reg(regs, kVpuConfig0);
	bool quiet = quiesce_bus(regs, config0);
	bool reset = soft_reset(regs);
	release_bus(regs, config0);
	if (quiet && reset)
		stopped = true;
	else {
		// Last resort: the SYSCRG reset lines (clocks stay on).
		ERROR("recover: soft reset incomplete (bus quiet %d, reset %d); "
			"cycling the vpu_dec reset lines\n", quiet, reset);
		if (wave511_syscrg_reset_cycle() == B_OK)
			stopped = true;
	}

	// Firmware again: the old image may have been overwritten by the
	// VCPU's data, so copy the file into the area once more.
	area_info info;
	uint8* dma = NULL;
	if (get_area_info(sFirmwareArea, &info) == B_OK)
		dma = (uint8*)info.address;
	int fd = -1;
	if (dma == NULL) {
		status = B_ERROR;
		goto out;
	}
	if (!stopped) {
		status = B_BUSY;
		goto out;
	}
	fd = _kern_open(-1, wave511_firmware_find_chagall(), O_RDONLY, 0);
	if (fd < 0) {
		status = (status_t)fd;
		goto out;
	}
	memset(dma, 0, kCommonBytes);
	status = read_exact(fd, dma, kChagallBytes);
	_kern_close(fd);
	if (status != B_OK)
		goto out;
	status = flush_phys(flush64, sFirmwarePhys, kCommonBytes);
	if (status != B_OK)
		goto out;

	zero_command(regs);
	// Reset once more with the new image in place, as wave5_vpu_init()
	// does before it programs the remap.
	write_reg(regs, kBusyStatus, 0);
	if (!quiesce_bus(regs, config0) || !soft_reset(regs)) {
		release_bus(regs, config0);
		status = B_TIMED_OUT;
		goto out;
	}
	release_bus(regs, config0);
	write_reg(regs, kCodeBase, (uint32)sFirmwarePhys);
	write_reg(regs, kCodeSizeReg, (uint32)kCodeSize);
	status = remap_pages(regs, sFirmwarePhys);
	if (status != B_OK)
		goto out;
	write_init_params(regs, sFirmwarePhys);
	issue_init(regs);
	status = wait_init(regs);
	if (status == B_OK && read_reg(regs, kRetSuccess) == 0) {
		ERROR("recover: init refused, fail reason %#" B_PRIx32 "\n",
			read_reg(regs, kRetFailReason));
		status = B_ERROR;
	}
	if (status == B_OK)
		sFirmwareRunning = true;

out:
	INFO("recover: %s in %" B_PRId64 " ms (pc before %#" B_PRIx32 ", after %#"
		B_PRIx32 ", bus quiet %d, VPU stopped %d)\n",
		status == B_OK ? "firmware running again" : strerror(status),
		(system_time() - start) / 1000, pcBefore,
		read_reg(regs, kCurPcOffset), quiet, stopped);
	if (status != B_OK && stopped) {
		// Keep a half-started VCPU off the bus (as the boot-time load).
		wave511_syscrg_hold_resets();
	}
	unmap(ccacheArea);
	unmap(regsArea);
	return status;
}


bool
wave511_firmware_started()
{
	return sHandedToDevice;
}


bool
wave511_firmware_running()
{
	return sFirmwareRunning;
}


status_t
wave511_firmware_load()
{
	// Does not call wave511_firmware_load_chagall(). No decoder map,
	// no DMA area, no file. GPIO is not used.
	return B_NOT_ALLOWED;
}
