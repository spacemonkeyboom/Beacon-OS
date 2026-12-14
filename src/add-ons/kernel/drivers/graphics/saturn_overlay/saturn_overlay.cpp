/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Copyright 2026, The Beacon Project.
 *
 * saturn_overlay: hardware video layer on the SpacemiT K1 "Saturn" display
 * processor, HDMI pipeline (Orange Pi RV2, Milk-V Jupiter). The K1
 * counterpart of dc8200_overlay: same ioctl contract
 * (headers/private/drivers/video_overlay_ioctl.h, version 4), published as
 * /dev/misc/video_overlay and /dev/misc/video_overlay_capture.
 *
 * What it does with the hardware
 *  - Leaves U-Boot's desktop alone: RDMA3 keeps scanning the EFI GOP frame
 *    buffer (0x7f700000, 1080p60) on composer layer 0. Its address, format,
 *    stride and the output timing are never written.
 *  - Shows pictures through RDMA1 (the Saturn-LE channel that reads raw
 *    YUV): NV12, I420, YUY2 or XRGB, cropped in hardware (bounding box),
 *    scaled by the one online scaler, YUV converted by the RDMA's CSC.
 *  - Composer layer 0 is the top of the z order (layer 7 the bottom; found
 *    on the RV2: video on layer 1 under U-Boot's opaque desktop on layer 0
 *    was invisible). On top: layer 0 = RDMA1, layer 1 = the desktop (U-Boot's
 *    layer-0 words). Keyed (Haiku's overlay model): layer 0 = the desktop
 *    with the layer processor's R/G/B colour-key range, so desktop pixels
 *    inside the range are transparent, layer 1 = RDMA1; holes outside the
 *    picture show the composer background.
 *  - Every change is written to the shadow registers and committed with
 *    CFG_READY, which the hardware latches (and clears) at the next vsync;
 *    a new commit waits for the previous one to be latched, so a frame
 *    never mixes two configurations. The ONLINE interrupt (PLIC 139) is
 *    enabled for vsync while a picture is shown: it measures the frame
 *    period and wakes WAIT_FLIP; without it (setting "irq off", or no
 *    interrupt arriving) the CFG_READY bit is polled.
 *  - Closing the device restores every register it changed.
 *
 * Memory: one contiguous pool below 2 GiB (bus address = CPU address; the
 * K1's display bus sees RAM above 4 GiB 2 GiB lower), mapped
 * B_WRITE_COMBINING_MEMORY, which is Svpbmt NC on the K1, so pictures
 * written by the CPU need no cache maintenance. Never B_UNCACHED_MEMORY: on
 * the K1 that is plain cached RAM (FINDINGS "Svpbmt: B_UNCACHED_MEMORY is
 * not uncached RAM on the K1"). Without Svpbmt (setting beacon_no_pbmt)
 * the pool is cached and the shown buffer is flushed at every FLIP.
 *
 * Attach: K1 only (riscv_soc_is_k1()). The DPU node of the vendor U-Boot
 * DT ("spacemit,dpu" on the Jupiter, "ky,dpu" on the RV2, reg-names
 * "hdmi") or a Linux-style "spacemit,saturn-hdmi" node supplies the base;
 * without one, known boards (beacon_k1_board()) use the K1 SoC table. The
 * HDMI clock must be on and out of reset (APMU 0x1b8) before a register is
 * read, and the DPU must show the boot frame buffer on RDMA3 with RDMA1 and
 * composer layer 1 unused, or nothing is published. Settings file
 * kernel/drivers/saturn_overlay: "enabled false" (kill switch), "verbose
 * on", "irq off", "key_lp <n>", "key_bits <8|10|12>", "fbc_mem <raw>".
 *
 * Register facts come from the SpacemiT Linux 6.6 Saturn DRM driver
 * (GPL-2.0), checked against RT-Thread's Apache-2.0 fb-spacemit.c and the
 * vendor U-Boot: this file is GPL-2.0, the ioctl header is MIT. See
 * saturn_regs.h and THIRD_PARTY.md.
 */


#include <Drivers.h>
#include <KernelExport.h>
#include <OS.h>
#include <SupportDefs.h>

#include <ByteOrder.h>
#include <boot_item.h>
#include <condition_variable.h>
#include <driver_settings.h>
#include <frame_buffer_console.h>
#include <kernel.h>
#include <lock.h>
#include <util/AutoLock.h>

#include <arch/riscv64/arch_memory_attr.h>
#include <arch/riscv64/beacon_k1_board.h>
#include <beacon_dma_pool.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <video_overlay_ioctl.h>

#include "saturn_overlay_debug.h"
#include "saturn_regs.h"


#define DEVICE_NAME			"misc/video_overlay"
#define CAPTURE_DEVICE_NAME	"misc/video_overlay_capture"
#define INFO(x...)			dprintf("saturn_overlay: " x)
#define ERROR(x...)			dprintf("saturn_overlay: ERROR: " x)
#define TRACE(x...)			do { if (sVerbose) INFO(x); } while (0)


int32 api_version = B_CUR_DRIVER_API_VERSION;

extern void* gFDT;


static const uint32 kMaxWidth = 1920;
static const uint32 kMaxHeight = 1088;
static const phys_addr_t kDmaLimit = 0x80000000ULL;	// 2 GiB
static const phys_addr_t kFourGiB = 0x100000000ULL;
static const size_t kPoolSize = 4 * (1920 * 1088 * 3 / 2);
static const bigtime_t kDefaultFramePeriod = 16667;
static const bigtime_t kScanoutDrain = 50000;


static const char* sDeviceNames[] = { DEVICE_NAME, CAPTURE_DEVICE_NAME,
	NULL };

static mutex sLock = MUTEX_INITIALIZER("saturn_overlay");
static int32 sOpenCount = 0;

// settings
static bool sVerbose = false;
static bool sUseIrq = true;
static uint32 sKeyLp = kRdmaDesktop;
static uint32 sKeyBits = 12;
static uint32 sFbcMem = 0;			// 0 = fixed partition
static bool sDebugWrites = false;

// hardware
static phys_addr_t sBase = kSaturnHdmiBase;
static const char* sBaseSource = "K1 SoC table";
static area_id sRegArea = -1;
static volatile uint32* sRegs = NULL;
static uint64 sBootFrameBuffer = 0;
static uint32 sActiveW = 0, sActiveH = 0, sTotalW = 0, sTotalH = 0;
static bool sNonCached = false;		// pool is Svpbmt NC

// interrupt
static bool sIrqInstalled = false;
static bool sIrqEnabled = false;
static uint32 sSavedIntMask = 0;
static ConditionVariable sVsyncCondition;
static int32 sVsyncCount = 0;
static int32 sUnderflowCount = 0;
static bigtime_t sLastVsync = 0;
static bigtime_t sFramePeriod = kDefaultFramePeriod;
static bigtime_t sStormStart = 0;
static int32 sStormCount = 0;
static bool sIrqStorm = false;

// watchdog
static thread_id sWatchdogThread = -1;
static volatile bool sWatchdogQuit = false;


struct buffer_pool {
	size_t		size;
	area_id		area;			// contiguous, cached kernel map
	phys_addr_t	physical;
	area_id		nc;				// B_WRITE_COMBINING_MEMORY, cloneable
	uint8*		ncVirt;
	bool		handedOut;
	bool		pooled;			// a Beacon DMA pool block (area is kPooledArea)
};

static buffer_pool sPool = { kPoolSize, -1, 0, -1, NULL, false, false };

// Beacon DMA pool (docs/beacon/DMA-POOL.md), as in dc8200_overlay. Seen on
// the Orange Pi RV2 (image 09e): with Netfarer already running, the first
// open failed with "pool: create_area failed: Out of memory" while 6 GiB
// were free: no 12 MiB run below 2 GiB was left. The kernel now reserves
// the pool at boot on the K1 too; without it, create_area() as before.
static const area_id kPooledArea = 0x7fffffff;	// not a real area id
static beacon_dma_pool_module_info* sDmaPool = NULL;
static bool sDmaPoolTried = false;


struct overlay_state {
	bool		visible;
	bool		keyed;
	bool		scaled;
	// saved at the first show, put back by hide
	uint32		ctl2Normal;
	uint32		scl0LayerId;
	uint32		tbuCtrl;
	uint32		layer0[kLayerWords];
	uint32		layer1[kLayerWords];
	uint32		bg[4];
	uint32		lp[5];
};

static overlay_state sState;


struct stream_state {
	bool		allocated;
	uint32		format;
	uint32		width;
	uint32		height;
	uint32		count;
	uint32		bufferSize;
	uint32		bpr;
	uint32		chromaOffset;
	uint32		chromaBpr;
	uint32		crOffset;
	bool		configured;
	video_overlay_config config;
	bigtime_t	lastFlip;
	bool		watchdog;
	bool		watchdogHidden;
	bigtime_t	lastActivity;
	uint32		flipCount;
};

static stream_state sStream;


static void start_watchdog();


// #pragma mark - io


static inline void
io_fence()
{
	__asm__ __volatile__("fence iorw, iorw" ::: "memory");
}


static inline uint32
rd(uint32 offset)
{
	io_fence();
	return sRegs[offset / 4];
}


static inline void
wr(uint32 offset, uint32 value)
{
	sRegs[offset / 4] = value;
	io_fence();
}


// K1 display/video bus: RAM at CPU 4 GiB and up appears 2 GiB lower
// (dram_range1; FINDINGS "K1 GPU sees high RAM 2 GiB lower").
static inline uint64
bus_address(phys_addr_t physical)
{
	return physical >= kFourGiB ? physical - kDmaLimit : physical;
}


static inline uint32
scale_component(uint32 value8, bool high)
{
	switch (sKeyBits) {
		case 8:
			return value8;
		case 10:
			return (value8 << 2) | (high ? 0x3 : 0);
		default:
			return (value8 << 4) | (high ? 0xf : 0);
	}
}


// #pragma mark - settings


static void
read_settings(bool& enabled)
{
	enabled = true;
	void* handle = load_driver_settings("saturn_overlay");
	if (handle == NULL)
		return;
	enabled = get_driver_boolean_parameter(handle, "enabled", true, true);
	sVerbose = get_driver_boolean_parameter(handle, "verbose", false, true);
	sUseIrq = get_driver_boolean_parameter(handle, "irq", true, true);
	const char* value = get_driver_parameter(handle, "key_lp", NULL, NULL);
	if (value != NULL) {
		uint32 lp = strtoul(value, NULL, 0);
		if (lp < 12)
			sKeyLp = lp;
	}
	value = get_driver_parameter(handle, "key_bits", NULL, NULL);
	if (value != NULL) {
		uint32 bits = strtoul(value, NULL, 0);
		if (bits == 8 || bits == 10 || bits == 12)
			sKeyBits = bits;
	}
	sDebugWrites = get_driver_boolean_parameter(handle, "debug_writes", false,
		true);
	value = get_driver_parameter(handle, "fbc_mem", NULL, NULL);
	if (value != NULL)
		sFbcMem = strtoul(value, NULL, 0);
	unload_driver_settings(handle);
}


// #pragma mark - device tree


/*!	Looks for the HDMI DPU in the flattened device tree: the vendor U-Boot
	node ("spacemit,dpu" / "ky,dpu", reg entry named "hdmi") or a Linux-style
	"spacemit,saturn-hdmi" / "spacemit,dpu-online2" node. Returns true and
	the base when found; `disabled` is set for a node with status other
	than "okay". The kernel does not link libfdt; this is a plain walk.
*/
static bool
find_dpu_node(phys_addr_t& base, bool& disabled)
{
	const uint8* fdt = (const uint8*)gFDT;
	if (fdt == NULL)
		return false;
	const uint32* header = (const uint32*)fdt;
	if (B_BENDIAN_TO_HOST_INT32(header[0]) != 0xd00dfeed)
		return false;
	uint32 totalSize = B_BENDIAN_TO_HOST_INT32(header[1]);
	uint32 structOffset = B_BENDIAN_TO_HOST_INT32(header[2]);
	uint32 stringsOffset = B_BENDIAN_TO_HOST_INT32(header[3]);
	if (structOffset >= totalSize || stringsOffset >= totalSize)
		return false;

	enum { kMaxDepth = 16 };
	uint32 addressCells[kMaxDepth];
	uint32 sizeCells[kMaxDepth];
	int depth = -1;

	// properties of the node being read (depth = its level)
	const char* compatible = NULL;
	int compatibleLength = 0;
	const uint8* reg = NULL;
	uint32 regLength = 0;
	const char* regNames = NULL;
	int regNamesLength = 0;
	const char* status = NULL;

	uint32 pos = structOffset;
	while (pos + 4 <= totalSize) {
		uint32 token = B_BENDIAN_TO_HOST_INT32(*(const uint32*)(fdt + pos));
		pos += 4;
		if (token == 1) {			// FDT_BEGIN_NODE
			if (depth + 1 >= kMaxDepth)
				return false;
			depth++;
			// children inherit nothing; defaults per the DT spec
			addressCells[depth] = 2;
			sizeCells[depth] = 1;
			compatible = regNames = status = NULL;
			reg = NULL;
			compatibleLength = regNamesLength = 0;
			regLength = 0;
			while (pos < totalSize && fdt[pos] != '\0')
				pos++;
			pos = (pos + 1 + 3) & ~3u;
		} else if (token == 2) {	// FDT_END_NODE
			if (depth < 0)
				return false;
			bool vendor = beacon_k1_list_has(compatible, compatibleLength,
					"spacemit,dpu")
				|| beacon_k1_list_has(compatible, compatibleLength, "ky,dpu");
			bool linux = beacon_k1_list_has(compatible, compatibleLength,
					"spacemit,saturn-hdmi")
				|| beacon_k1_list_has(compatible, compatibleLength,
					"spacemit,dpu-online2");
			if ((vendor || linux) && reg != NULL && depth >= 1) {
				uint32 ac = addressCells[depth - 1];
				uint32 sc = sizeCells[depth - 1];
				uint32 entry = (ac + sc) * 4;
				if (entry > 0 && ac >= 1 && ac <= 2) {
					uint32 count = regLength / entry;
					// reg-names index of "hdmi" (vendor node: "dsi", "hdmi")
					int wanted = -1;
					int index = 0;
					for (int i = 0; regNames != NULL && i < regNamesLength;
							index++) {
						const char* name = regNames + i;
						if (strcmp(name, "hdmi") == 0)
							wanted = index;
						i += strnlen(name, regNamesLength - i) + 1;
					}
					for (uint32 e = 0; e < count; e++) {
						const uint32* cells = (const uint32*)(reg + e * entry);
						uint64 address = B_BENDIAN_TO_HOST_INT32(cells[0]);
						if (ac == 2) {
							address = (address << 32)
								| B_BENDIAN_TO_HOST_INT32(cells[1]);
						}
						if ((wanted >= 0 && (int)e == wanted)
							|| (wanted < 0 && address == kSaturnHdmiBase)) {
							base = address;
							disabled = status != NULL
								&& strcmp(status, "okay") != 0
								&& strcmp(status, "ok") != 0;
							return true;
						}
					}
				}
			}
			depth--;
			compatible = regNames = status = NULL;
			reg = NULL;
		} else if (token == 3) {	// FDT_PROP
			if (pos + 8 > totalSize)
				return false;
			uint32 length
				= B_BENDIAN_TO_HOST_INT32(*(const uint32*)(fdt + pos));
			uint32 nameOffset
				= B_BENDIAN_TO_HOST_INT32(*(const uint32*)(fdt + pos + 4));
			pos += 8;
			if (length > totalSize - pos
				|| nameOffset >= totalSize - stringsOffset || depth < 0)
				return false;
			const char* name = (const char*)fdt + stringsOffset + nameOffset;
			const uint8* value = fdt + pos;
			if (strcmp(name, "compatible") == 0) {
				compatible = (const char*)value;
				compatibleLength = length;
			} else if (strcmp(name, "reg") == 0) {
				reg = value;
				regLength = length;
			} else if (strcmp(name, "reg-names") == 0) {
				regNames = (const char*)value;
				regNamesLength = length;
			} else if (strcmp(name, "status") == 0 && length > 0) {
				status = (const char*)value;
			} else if (strcmp(name, "#address-cells") == 0 && length == 4) {
				addressCells[depth]
					= B_BENDIAN_TO_HOST_INT32(*(const uint32*)value);
			} else if (strcmp(name, "#size-cells") == 0 && length == 4) {
				sizeCells[depth]
					= B_BENDIAN_TO_HOST_INT32(*(const uint32*)value);
			}
			pos = (pos + length + 3) & ~3u;
		} else if (token == 4) {	// FDT_NOP
			continue;
		} else
			break;					// FDT_END or garbage
	}
	return false;
}


// #pragma mark - commit


static inline bool
commit_pending()
{
	return (rd(kCtl2CfgReady) & 1) != 0;
}


/*!	Waits until the hardware has latched the last commit (CFG_READY clear),
	at most `timeout`. Returns true when latched. Caller may hold sLock.
*/
static bool
wait_latched(bigtime_t timeout)
{
	bigtime_t end = system_time() + timeout;
	while (commit_pending()) {
		if (system_time() >= end)
			return false;
		if (sIrqEnabled) {
			ConditionVariableEntry entry;
			sVsyncCondition.Add(&entry);
			if (!commit_pending()) {
				entry.Wait(B_RELATIVE_TIMEOUT, 0);
				break;
			}
			entry.Wait(B_RELATIVE_TIMEOUT, 2000);
		} else
			snooze(250);
	}
	return true;
}


// Before writing shadow registers: the previous commit must be latched, or
// the next vsync could take half of the new values.
static void
commit_begin()
{
	if (!wait_latched(3 * sFramePeriod)) {
		static int32 sReported = 0;
		if (atomic_add(&sReported, 1) < 3) {
			ERROR("CFG_READY still set after %" B_PRIdBIGTIME " us (display "
				"stopped?); writing anyway\n", 3 * sFramePeriod);
		}
	}
}


static void
commit_end()
{
	io_fence();
	wr(kCtl2CfgReady, 1);
}


// #pragma mark - interrupt


static int32
dpu_interrupt(void*)
{
	if (sRegs == NULL)
		return B_UNHANDLED_INTERRUPT;
	uint32 raw = sRegs[kIntOnl2Raw / 4];
	uint32 mine = raw & (kIntVsync | kIntUnderflow);
	if ((mine & kIntVsync) == 0 || !sIrqEnabled)
		return B_UNHANDLED_INTERRUPT;
	sRegs[kIntOnl2Status / 4] = mine;
	io_fence();

	bigtime_t now = system_time();
	if (sLastVsync != 0) {
		bigtime_t period = now - sLastVsync;
		if (period > 10000 && period < 45000)
			sFramePeriod = (sFramePeriod * 7 + period) / 8;
	}
	sLastVsync = now;
	atomic_add(&sVsyncCount, 1);
	if ((mine & kIntUnderflow) != 0)
		atomic_add(&sUnderflowCount, 1);

	// A status bit that does not clear would call us forever: past 400
	// interrupts in one second (60 Hz expected) mask it and poll instead.
	if (now - sStormStart > 1000000) {
		sStormStart = now;
		sStormCount = 0;
	}
	if (++sStormCount > 400) {
		sRegs[kIntOnl2Mask / 4] = sSavedIntMask;
		io_fence();
		sIrqEnabled = false;
		sIrqStorm = true;
	}

	sVsyncCondition.NotifyAll();
	return B_HANDLED_INTERRUPT;
}


// Caller holds sLock.
static void
enable_vsync_irq()
{
	if (!sUseIrq || sIrqStorm || sIrqEnabled)
		return;
	if (!sIrqInstalled) {
		status_t status = install_io_interrupt_handler(kSaturnOnlineIrq,
			dpu_interrupt, NULL, 0);
		if (status != B_OK) {
			ERROR("cannot install the handler for PLIC irq %" B_PRIu32
				" (%s); polling CFG_READY\n", kSaturnOnlineIrq,
				strerror(status));
			sUseIrq = false;
			return;
		}
		sIrqInstalled = true;
	}
	sSavedIntMask = rd(kIntOnl2Mask);
	sLastVsync = 0;
	sStormStart = system_time();
	sStormCount = 0;
	sIrqEnabled = true;
	wr(kIntOnl2Status, kIntVsync | kIntUnderflow);
	wr(kIntOnl2Mask, sSavedIntMask | kIntVsync);
}


// Caller holds sLock.
static void
disable_vsync_irq()
{
	if (!sIrqEnabled)
		return;
	wr(kIntOnl2Mask, sSavedIntMask);
	sIrqEnabled = false;
	if (sIrqStorm)
		ERROR("vsync interrupt did not clear; polling from now on\n");
}


// #pragma mark - pool


static void
release_pool_memory(area_id area, phys_addr_t physical, size_t size,
	bool pooled)
{
	if (pooled) {
		beacon_dma_block block = { physical, NULL, size };
		if (sDmaPool != NULL)
			sDmaPool->free(&block);
	} else if (area >= 0)
		delete_area(area);
}


static status_t
ensure_pool()
{
	if (sPool.area >= 0)
		return B_OK;

	size_t size = (sPool.size + B_PAGE_SIZE - 1) & ~(size_t)(B_PAGE_SIZE - 1);
	void* virt = NULL;
	area_id area = -1;
	physical_entry entry = {};
	bool pooled = false;

	if (!sDmaPoolTried) {
		sDmaPoolTried = true;
		if (get_module(BEACON_DMA_POOL_MODULE_NAME,
				(module_info**)&sDmaPool) != B_OK) {
			sDmaPool = NULL;
			INFO("no Beacon DMA pool; using a contiguous area\n");
		}
	}
	if (sDmaPool != NULL) {
		// Long-lived (kept until unload): the top of the DMA pool.
		beacon_dma_block block;
		if (sDmaPool->alloc(size, BEACON_DMA_LONG_LIVED, "saturn_overlay",
				&block) == B_OK) {
			if (block.phys + block.size <= kDmaLimit) {
				area = kPooledArea;
				virt = block.virt;
				entry.address = block.phys;
				entry.size = block.size;
				pooled = true;
			} else
				sDmaPool->free(&block);
		}
		if (!pooled) {
			INFO("pool: %zu KiB not in the DMA pool, trying a contiguous "
				"area\n", size / 1024);
		}
	}

	if (!pooled) {
		area = create_area("saturn overlay pool", &virt,
			B_ANY_KERNEL_ADDRESS, size, B_32_BIT_CONTIGUOUS,
			B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA);
		if (area < 0) {
			ERROR("pool: create_area failed: %s\n", strerror(area));
			return area;
		}
		status_t status = get_memory_map(virt, size, &entry, 1);
		if (status != B_OK || entry.size < size
			|| entry.address + size > kDmaLimit) {
			// K1: RAM is 0-2 GiB and 4 GiB up, so 32-bit memory is below
			// 2 GiB; anything else would need the bus offset and is refused.
			ERROR("pool: not contiguous below 2 GiB (%#" B_PRIxPHYSADDR
				")\n", entry.address);
			delete_area(area);
			return status != B_OK ? status : B_BAD_ADDRESS;
		}
	}
	// A clone must not see what an earlier owner of these pages left.
	memset(virt, 0, size);
	// From now on the pages are written through the NC map only: no dirty
	// line may be left to be written back over those stores later.
	riscv_cache_flush_physical_range(entry.address, size);

	sNonCached = riscv_memory_types_available();
	void* ncVirt = NULL;
	area_id nc = map_physical_memory("saturn overlay buffers",
		entry.address, size, B_ANY_KERNEL_ADDRESS | B_WRITE_COMBINING_MEMORY,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA | B_CLONEABLE_AREA, &ncVirt);
	if (nc < 0) {
		ERROR("pool: map failed: %s\n", strerror(nc));
		release_pool_memory(area, entry.address, size, pooled);
		return nc;
	}
	sPool.size = size;
	sPool.area = area;
	sPool.physical = entry.address;
	sPool.nc = nc;
	sPool.ncVirt = (uint8*)ncVirt;
	sPool.pooled = pooled;
	INFO("pool: %zu bytes at %#" B_PRIxPHYSADDR " (%s, %s)\n", size,
		entry.address, pooled ? "Beacon DMA pool" : "contiguous area",
		sNonCached ? "Svpbmt NC" : "cached: no Svpbmt, flushed at every flip");
	return B_OK;
}


// Without Svpbmt the pool (and the client's clone) is cached memory.
static void
flush_buffer(uint32 index)
{
	if (sNonCached || !sStream.allocated)
		return;
	riscv_cache_flush_physical_range(sPool.physical
		+ (phys_addr_t)index * sStream.bufferSize, sStream.bufferSize);
}


static bool
format_geometry(uint32 format, uint32 width, uint32 height, uint32& bpr,
	uint32& chromaOffset, uint32& chromaBpr, uint32& crOffset, size_t& size)
{
	chromaOffset = chromaBpr = crOffset = 0;
	switch (format) {
		case VIDEO_OVERLAY_FMT_NV12:
			bpr = (width + 63) & ~63u;
			chromaOffset = bpr * height;
			chromaBpr = bpr;
			size = (size_t)bpr * height * 3 / 2;
			return true;
		case VIDEO_OVERLAY_FMT_I420:
			bpr = (width + 63) & ~63u;
			chromaOffset = bpr * height;
			chromaBpr = bpr / 2;
			crOffset = chromaOffset + chromaBpr * (height / 2);
			size = (size_t)bpr * height * 3 / 2;
			return true;
		case VIDEO_OVERLAY_FMT_YUY2:
			bpr = (width * 2 + 63) & ~63u;
			size = (size_t)bpr * height;
			return true;
		case VIDEO_OVERLAY_FMT_XRGB:
			bpr = (width * 4 + 63) & ~63u;
			size = (size_t)bpr * height;
			return true;
	}
	return false;
}


static void
fill_black(uint32 index)
{
	volatile uint64* p = (volatile uint64*)(sPool.ncVirt
		+ (size_t)index * sStream.bufferSize);
	size_t lumaWords;
	uint64 luma, chroma = 0x8080808080808080ULL;
	switch (sStream.format) {
		case VIDEO_OVERLAY_FMT_NV12:
		case VIDEO_OVERLAY_FMT_I420:
			luma = 0x1010101010101010ULL;
			lumaWords = (size_t)sStream.chromaOffset / 8;
			break;
		case VIDEO_OVERLAY_FMT_YUY2:
			luma = chroma = 0x8010801080108010ULL;
			lumaWords = (size_t)sStream.bufferSize / 8;
			break;
		default:
			luma = chroma = 0;
			lumaWords = (size_t)sStream.bufferSize / 8;
			break;
	}
	size_t words = (size_t)sStream.bufferSize / 8;
	for (size_t i = 0; i < words; i++)
		p[i] = i < lumaWords ? luma : chroma;
	io_fence();
	flush_buffer(index);
}


// #pragma mark - layer


static void
read_layer(uint32 slot, uint32* words)
{
	for (uint32 i = 0; i < kLayerWords; i++)
		words[i] = rd(saturn_cmp_layer(slot) + i * 4);
}


static void
write_layer(uint32 slot, const uint32* words)
{
	// source word last, so the layer is enabled with its rectangle set
	for (uint32 i = 1; i < kLayerWords; i++)
		wr(saturn_cmp_layer(slot) + i * 4, words[i]);
	wr(saturn_cmp_layer(slot) + kLayerSource, words[0]);
}


static void
video_layer_words(const video_overlay_config& c, uint32* words)
{
	uint32 right = (uint32)c.dst_x + c.dst_width - 1;
	uint32 bottom = (uint32)c.dst_y + c.dst_height - 1;
	words[0] = 1u | (kRdmaVideo << 1);			// enabled, RDMA1, not solid
	words[1] = words[2] = words[3] = 0;
	words[4] = (uint32)c.dst_x << 8;				// no key on the video
	words[5] = (uint32)c.dst_y | (right << 16);
	words[6] = bottom;							// blend 0, layer alpha
	words[7] = 0xffu << 16;						// opaque
}


static void
plane_addresses(uint32 index, uint64& y, uint64& u, uint64& v)
{
	uint64 base = bus_address(sPool.physical
		+ (phys_addr_t)index * sStream.bufferSize);
	y = base;
	u = v = 0;
	switch (sStream.format) {
		case VIDEO_OVERLAY_FMT_NV12:
			u = base + sStream.chromaOffset;
			break;
		case VIDEO_OVERLAY_FMT_I420:
			u = base + sStream.chromaOffset;
			v = base + sStream.crOffset;
			break;
	}
}


static void
write_addresses(uint32 index)
{
	uint64 y, u, v;
	plane_addresses(index, y, u, v);
	uint32 rdma = saturn_rdma(kRdmaVideo);
	wr(rdma + kRdmaAddr0Low, (uint32)y);
	wr(rdma + kRdmaAddr0High, (uint32)(y >> 32) & 0x3);
	wr(rdma + kRdmaAddr1Low, (uint32)u);
	wr(rdma + kRdmaAddr1High, (uint32)(u >> 32) & 0x3);
	wr(rdma + kRdmaAddr2Low, (uint32)v);
	wr(rdma + kRdmaAddr2High, (uint32)(v >> 32) & 0x3);
}


static uint32
hw_format()
{
	switch (sStream.format) {
		case VIDEO_OVERLAY_FMT_NV12:
			return kSaturnFmtNV12;
		case VIDEO_OVERLAY_FMT_I420:
			return kSaturnFmtI420;
		case VIDEO_OVERLAY_FMT_YUY2:
			return kSaturnFmtYUYV;
		default:
			return kSaturnFmtXRGB8888;
	}
}


static void
write_csc(bool bt601)
{
	const int16* t = bt601 ? kSaturnYuv601Limited : kSaturnYuv709Limited;
	uint32 rdma = saturn_rdma(kRdmaVideo);
	for (uint32 i = 0; i < 6; i++) {
		wr(rdma + kRdmaCsc0 + i * 4, ((uint32)t[i * 2] & 0x3fff)
			| (((uint32)t[i * 2 + 1] & 0x3fff) << 14));
	}
}


// 33-bit two's complement initial phase (Linux saturn_conf_scaler_x()).
static void
split_phase(int64 phase, uint32& low, uint32& high)
{
	if (phase < 0)
		phase += 8589934592LL;		// 2^33
	low = (uint32)(phase & 0xffffffffLL);
	high = (uint32)((phase >> 32) & 1);
}


/*!	RDMA1, scaler and composer layers for configuration `c`. Shadow
	registers only; the caller brackets with commit_begin()/commit_end().
*/
static void
program(const video_overlay_config& c, bool keyed, bool first)
{
	uint32 rdma = saturn_rdma(kRdmaVideo);
	bool yuv = sStream.format != VIDEO_OVERLAY_FMT_XRGB;
	bool scaled = c.dst_width != c.src_width || c.dst_height != c.src_height;

	// RDMA1 (Linux spacemit_plane_update_hw_channel / spacemit_dmmu_map)
	wr(saturn_tbu_ctrl(kRdmaVideo), 0);		// contiguous: no translation
	wr(rdma + kRdmaLayerCtrl, saturn_rdma_layer_ctrl(kSaturnComposerOnline2));
	wr(rdma + kRdmaCompsrYOffset, (uint32)c.dst_y);
	wr(rdma + kRdmaImageSize, sStream.width | (sStream.height << 16));
	wr(rdma + kRdmaCropStart, (uint32)c.src_x | ((uint32)c.src_y << 16));
	wr(rdma + kRdmaCropEnd, ((uint32)c.src_x + c.src_width - 1)
		| (((uint32)c.src_y + c.src_height - 1) << 16));
	wr(rdma + kRdmaAlpha01, 0);
	wr(rdma + kRdmaAlpha23, 0);
	wr(rdma + kRdmaFbcMem, sFbcMem != 0 ? sFbcMem
		: saturn_fbc_mem(kFbcMemRdma1Start, kFbcMemRdma1Size, false));
	wr(rdma + kRdmaRotMode, hw_format());	// no rotation, no uv swap
	wr(rdma + kRdmaAfbcCfg, 0);
	wr(rdma + kRdmaStride, sStream.bpr | (sStream.chromaBpr << 16));
	if (yuv)
		write_csc((c.flags & VIDEO_OVERLAY_CONFIG_BT601) != 0);
	write_addresses(c.buffer);

	// Scaler 0 (Linux saturn_conf_scaler_x)
	uint32 sclEn = 0;
	if (scaled) {
		uint32 inW = c.src_width, inH = c.src_height;
		uint32 outW = c.dst_width, outH = c.dst_height;
		uint32 hDelta = (uint32)((uint64)inW * 65536 / outW);
		uint32 vDelta = (uint32)((uint64)inH * 65536 / outH);
		uint32 low, high;
		wr(kScaler0 + kSclHorDelta, hDelta);
		wr(kScaler0 + kSclVerDelta, vDelta);
		split_phase(((int64)hDelta - 65536) >> 1, low, high);
		wr(kScaler0 + kSclHorPhaseLow, low);
		wr(kScaler0 + kSclHorPhaseHi, high);
		split_phase(((int64)vDelta - 65536) >> 1, low, high);
		wr(kScaler0 + kSclVerPhaseLow, low);
		wr(kScaler0 + kSclVerPhaseHi, high);
		wr(kScaler0 + kSclCtrl, (inW << 8) | (1u << 1) | 1u);
		wr(kScaler0 + kSclSize, (outW << 16) | inH);
		wr(kScaler0 + kSclOutHeight, outH);
		split_phase(((int64)vDelta - 65536) / 2, low, high);
		wr(rdma + kRdmaInitPhaseVLow, low);
		wr(rdma + kRdmaInitPhaseVHigh, high);
		wr(rdma + kRdmaSclRatioV, (1u << 20) | vDelta);
		wr(kCtlScl0LayerId, kRdmaVideo);
		sclEn = 1;							// scaler 0 -> value 1
	} else
		wr(rdma + kRdmaSclRatioV, 0);
	sState.scaled = scaled;

	// Composer
	uint32 video[kLayerWords];
	video_layer_words(c, video);
	if (keyed) {
		// desktop above the picture, keyed out on the range
		uint32 lp = saturn_lp(sKeyLp);
		uint32 lo = c.key_low, hi = c.key_high;
		uint32 rLo = scale_component((lo >> 16) & 0xff, false);
		uint32 gLo = scale_component((lo >> 8) & 0xff, false);
		uint32 bLo = scale_component(lo & 0xff, false);
		uint32 rHi = scale_component((hi >> 16) & 0xff, true);
		uint32 gHi = scale_component((hi >> 8) & 0xff, true);
		uint32 bHi = scale_component(hi & 0xff, true);
		wr(lp + kLpKeyR0, (sState.lp[1] & 0xffff) | (rLo << 16));
		wr(lp + kLpKeyR1G0, rHi | (gLo << 16));
		wr(lp + kLpKeyG1B0, gHi | (bLo << 16));
		wr(lp + kLpKeyB1, bHi);
		wr(lp + kLpCtrl, (sState.lp[0] & ~(uint32)0xdf) | kLpProcEnable
			| kLpColorKeyEnable);
		uint32 bg = c.background;
		wr(kCmp2 + kCmpBgR, scale_component((bg >> 16) & 0xff, false));
		wr(kCmp2 + kCmpBgG, scale_component((bg >> 8) & 0xff, false));
		wr(kCmp2 + kCmpBgB, scale_component(bg & 0xff, false));
		wr(kCmp2 + kCmpBgA, 0xff);
	}
	// Composer layer 0 is the TOP of the z order (Linux: hw_pid = 7 - zpos;
	// the primary plane, zpos 0, uses layer 7). U-Boot's desktop is opaque
	// on layer 0, so it moves down one layer for "on top" and stays on top,
	// keyed, for "under". Both layers change in the same commit.
	uint32 desktop[kLayerWords];
	memcpy(desktop, sState.layer0, sizeof(desktop));
	if (keyed) {
		desktop[4] |= 1;						// color_key_en
		write_layer(1, video);
		write_layer(0, desktop);
	} else {
		write_layer(1, desktop);
		write_layer(0, video);
	}

	uint32 ctl = rd(kCtl2Normal);
	ctl |= 1u << (kCtlRchEnShift + kRdmaVideo);
	ctl &= ~(0xfu << kCtlSclEnShift);
	ctl |= ((sState.ctl2Normal >> kCtlSclEnShift) & 0xf) << kCtlSclEnShift;
	if (sclEn != 0)
		ctl |= sclEn << kCtlSclEnShift;
	wr(kCtl2Normal, ctl);
}


// #pragma mark - show / hide


// Caller holds sLock. Waits for the hardware to have left the picture.
static void
hide_overlay()
{
	if (!sState.visible)
		return;
	commit_begin();
	write_layer(1, sState.layer1);
	write_layer(0, sState.layer0);
	if (sState.keyed) {
		uint32 lp = saturn_lp(sKeyLp);
		wr(lp + kLpKeyR0, sState.lp[1]);
		wr(lp + kLpKeyR1G0, sState.lp[2]);
		wr(lp + kLpKeyG1B0, sState.lp[3]);
		wr(lp + kLpKeyB1, sState.lp[4]);
		wr(lp + kLpCtrl, sState.lp[0]);
		wr(kCmp2 + kCmpBgR, sState.bg[0]);
		wr(kCmp2 + kCmpBgG, sState.bg[1]);
		wr(kCmp2 + kCmpBgB, sState.bg[2]);
		wr(kCmp2 + kCmpBgA, sState.bg[3]);
	}
	wr(kCtl2Normal, sState.ctl2Normal);
	wr(kCtlScl0LayerId, sState.scl0LayerId);
	wr(saturn_tbu_ctrl(kRdmaVideo), sState.tbuCtrl);
	commit_end();
	if (!wait_latched(3 * sFramePeriod))
		ERROR("hide: commit not latched\n");
	disable_vsync_irq();
	sState.visible = false;
	sState.keyed = false;
	INFO("overlay hidden, registers restored\n");
}


/*!	The desktop must still be what init_driver() found: RDMA3 on composer
	layer 0, layer 1 free, RDMA1 off.
*/
static bool
desktop_as_expected()
{
	uint32 ctl = rd(kCtl2Normal);
	uint32 layer0 = rd(saturn_cmp_layer(0) + kLayerSource);
	uint32 layer1 = rd(saturn_cmp_layer(1) + kLayerSource);
	uint32 address = rd(saturn_rdma(kRdmaDesktop) + kRdmaAddr0Low);
	bool ok = (ctl & (1u << kRdmaDesktop)) != 0
		&& (ctl & (1u << kRdmaVideo)) == 0
		&& (layer0 & 0x3f) == (1u | (kRdmaDesktop << 1))
		&& (layer1 & 1) == 0
		&& address == (uint32)bus_address(sBootFrameBuffer);
	if (!ok) {
		ERROR("unexpected display setup: ctl2 %#" B_PRIx32 " layer0 %#"
			B_PRIx32 " layer1 %#" B_PRIx32 " rdma3 %#" B_PRIx32 "\n", ctl,
			layer0, layer1, address);
	}
	return ok;
}


static status_t
check_config(video_overlay_config& c)
{
	if (c.buffer >= sStream.count)
		return B_BAD_VALUE;
	if (c.src_width == 0 || c.src_height == 0) {
		c.src_x = c.src_y = 0;
		c.src_width = sStream.width;
		c.src_height = sStream.height;
	}
	bool xrgb = sStream.format == VIDEO_OVERLAY_FMT_XRGB;
	bool yuv420 = sStream.format == VIDEO_OVERLAY_FMT_NV12
		|| sStream.format == VIDEO_OVERLAY_FMT_I420;
	if ((!xrgb && (c.src_x & 1) != 0) || (c.src_y & 1) != 0
		|| c.src_width < 16 || c.src_height < 16
		|| (uint32)c.src_x + c.src_width > sStream.width
		|| (uint32)c.src_y + c.src_height > sStream.height
		|| (!xrgb && (c.src_width & 1) != 0)
		|| (yuv420 && (c.src_height & 1) != 0))
		return B_BAD_VALUE;
	if (c.dst_x < 0 || c.dst_y < 0 || c.dst_width < 16 || c.dst_height < 16
		|| (uint32)c.dst_x + c.dst_width > sActiveW
		|| (uint32)c.dst_y + c.dst_height > sActiveH)
		return B_BAD_VALUE;
	if ((uint32)c.dst_width * 3 < c.src_width
		|| (uint32)c.dst_height * 3 < c.src_height
		|| c.dst_width > (uint32)c.src_width * 10
		|| c.dst_height > (uint32)c.src_height * 10)
		return B_BAD_VALUE;
	return B_OK;
}


// Caller holds sLock.
static status_t
stream_configure(video_overlay_config c)
{
	if (!sStream.allocated)
		return B_NO_INIT;
	if ((c.flags & VIDEO_OVERLAY_CONFIG_VISIBLE) == 0) {
		hide_overlay();
		sStream.configured = false;
		sStream.watchdogHidden = false;
		return B_OK;
	}
	status_t status = check_config(c);
	if (status != B_OK)
		return status;

	bool keyed = (c.flags & VIDEO_OVERLAY_CONFIG_KEYED) != 0;
	if (sState.visible && sState.keyed != keyed)
		hide_overlay();

	bool first = !sState.visible;
	if (first) {
		if (!desktop_as_expected())
			return B_BUSY;
		sState.ctl2Normal = rd(kCtl2Normal);
		sState.scl0LayerId = rd(kCtlScl0LayerId);
		sState.tbuCtrl = rd(saturn_tbu_ctrl(kRdmaVideo));
		read_layer(0, sState.layer0);
		read_layer(1, sState.layer1);
		sState.bg[0] = rd(kCmp2 + kCmpBgR);
		sState.bg[1] = rd(kCmp2 + kCmpBgG);
		sState.bg[2] = rd(kCmp2 + kCmpBgB);
		sState.bg[3] = rd(kCmp2 + kCmpBgA);
		uint32 lp = saturn_lp(sKeyLp);
		sState.lp[0] = rd(lp + kLpCtrl);
		sState.lp[1] = rd(lp + kLpKeyR0);
		sState.lp[2] = rd(lp + kLpKeyR1G0);
		sState.lp[3] = rd(lp + kLpKeyG1B0);
		sState.lp[4] = rd(lp + kLpKeyB1);
		enable_vsync_irq();
	}

	flush_buffer(c.buffer);
	commit_begin();
	program(c, keyed, first);
	commit_end();

	sState.visible = true;
	sState.keyed = keyed;
	sStream.configured = true;
	sStream.config = c;
	sStream.watchdog = (c.flags & VIDEO_OVERLAY_CONFIG_WATCHDOG) != 0;
	sStream.watchdogHidden = false;
	sStream.lastActivity = system_time();
	if (sStream.watchdog)
		start_watchdog();
	if (first) {
		INFO("stream shown: fmt %" B_PRIu32 " %" B_PRIu32 "x%" B_PRIu32
			" src %u,%u %ux%u -> %" B_PRId32 ",%" B_PRId32 " %ux%u%s%s%s\n",
			sStream.format, sStream.width, sStream.height, c.src_x, c.src_y,
			c.src_width, c.src_height, c.dst_x, c.dst_y, c.dst_width,
			c.dst_height, sState.scaled ? " scaled" : "",
			keyed ? " keyed" : " on top",
			sIrqEnabled ? "" : " (no vsync irq)");
	}
	return B_OK;
}


// Caller holds sLock.
static status_t
stream_alloc(video_overlay_alloc& a)
{
	uint32 bpr, chromaOffset, chromaBpr, crOffset;
	size_t size;
	if (a.width < 16 || a.height < 16 || a.width > kMaxWidth
		|| a.height > kMaxHeight || (a.width & 1) || (a.height & 1)
		|| !format_geometry(a.format, a.width, a.height, bpr, chromaOffset,
			chromaBpr, crOffset, size))
		return B_BAD_VALUE;
	if ((a.flags & ~(uint32)VIDEO_OVERLAY_ALLOC_SCANOUT) != 0)
		return B_BAD_VALUE;
	if ((a.flags & VIDEO_OVERLAY_ALLOC_SCANOUT) != 0)
		return B_NOT_SUPPORTED;		// K1 GPU scan-out: later (b3)
	size_t bufferSize = (size + B_PAGE_SIZE - 1) & ~(size_t)(B_PAGE_SIZE - 1);
	uint32 count = a.count < 1 ? 1 : (a.count > 4 ? 4 : a.count);

	hide_overlay();
	status_t status = ensure_pool();
	if (status != B_OK)
		return status;
	if (bufferSize > sPool.size)
		return B_BAD_VALUE;
	while ((size_t)count * bufferSize > sPool.size)
		count--;

	memset(&sStream, 0, sizeof(sStream));
	sStream.allocated = true;
	sStream.format = a.format;
	sStream.width = a.width;
	sStream.height = a.height;
	sStream.count = count;
	sStream.bufferSize = (uint32)bufferSize;
	sStream.bpr = bpr;
	sStream.chromaOffset = chromaOffset;
	sStream.chromaBpr = chromaBpr;
	sStream.crOffset = crOffset;
	for (uint32 i = 0; i < count; i++)
		fill_black(i);
	sPool.handedOut = true;

	a.count = count;
	a.area = sPool.nc;
	a.area_size = (uint32)sPool.size;
	a.buffer_size = (uint32)bufferSize;
	a.bytes_per_row = bpr;
	a.chroma_offset = chromaOffset;
	a.chroma_bytes_per_row = chromaBpr;
	a.cr_offset = crOffset;
	TRACE("alloc: fmt %" B_PRIu32 " %ux%u bpr %" B_PRIu32 ", %" B_PRIu32
		" buffers of %zu bytes\n", a.format, a.width, a.height, bpr, count,
		bufferSize);
	return B_OK;
}


// Caller holds sLock.
static status_t
stream_flip(video_overlay_flip& f)
{
	if (!sStream.allocated)
		return B_NO_INIT;
	if (f.buffer >= sStream.count)
		return B_BAD_VALUE;
	f.last_flip = sStream.lastFlip;
	sStream.lastFlip = system_time();
	sStream.flipCount++;
	sStream.lastActivity = sStream.lastFlip;
	sStream.config.buffer = f.buffer;
	if (sStream.watchdogHidden && sStream.configured) {
		sStream.watchdogHidden = false;
		video_overlay_config c = sStream.config;
		return stream_configure(c);
	}
	if (!sState.visible || !sStream.configured)
		return B_OK;

	flush_buffer(f.buffer);
	// One flip per frame: wait for the last one to be latched, so all
	// three plane addresses change at the same vsync.
	commit_begin();
	write_addresses(f.buffer);
	commit_end();
	return B_OK;
}


// Caller holds sLock; released while waiting.
static status_t
stream_wait_flip(video_overlay_wait_flip& w)
{
	if (!sStream.allocated)
		return B_NO_INIT;
	w.frame_period = sFramePeriod;
	bigtime_t deadline = system_time() + (w.timeout > 0 ? w.timeout : 0);
	bigtime_t flipTime = sStream.lastFlip;
	bool visible = sState.visible;
	status_t status = B_OK;

	mutex_unlock(&sLock);
	if (!visible) {
		w.method = VIDEO_OVERLAY_LATCH_TIMED;
		bigtime_t until = flipTime + sFramePeriod + 1000;
		if (until > deadline) {
			until = deadline;
			status = B_TIMED_OUT;
		}
		if (until > system_time())
			snooze_until(until, B_SYSTEM_TIMEBASE);
	} else {
		w.method = VIDEO_OVERLAY_LATCH_SCANLINE;
		bigtime_t limit = deadline - system_time();
		if (limit < 0)
			limit = 0;
		// a stopped display never clears the bit: never past 3 frames
		if (limit > 3 * sFramePeriod)
			limit = 3 * sFramePeriod;
		if (!wait_latched(limit)) {
			status = system_time() >= deadline ? B_TIMED_OUT : B_OK;
			if (status == B_OK)
				w.method = VIDEO_OVERLAY_LATCH_TIMED;
		}
	}
	w.latched = system_time();
	mutex_lock(&sLock);
	return status;
}


static status_t
watchdog_thread(void*)
{
	while (!sWatchdogQuit) {
		snooze(250000);
		MutexLocker _(sLock);
		if (sStream.allocated && sStream.watchdog && sState.visible
			&& system_time() - sStream.lastActivity
				> VIDEO_OVERLAY_WATCHDOG_TIMEOUT) {
			hide_overlay();
			sStream.watchdogHidden = true;
			INFO("watchdog: no flip for %d ms, overlay hidden\n",
				VIDEO_OVERLAY_WATCHDOG_TIMEOUT / 1000);
		}
	}
	return B_OK;
}


static void
start_watchdog()
{
	if (sWatchdogThread >= 0)
		return;
	sWatchdogQuit = false;
	sWatchdogThread = spawn_kernel_thread(watchdog_thread,
		"saturn overlay watchdog", B_LOW_PRIORITY, NULL);
	if (sWatchdogThread >= 0)
		resume_thread(sWatchdogThread);
}


// SHOW (version 1, test tools): one picture through the streaming path.
// Caller holds sLock.
static status_t
show_picture(video_overlay_show& s)
{
	if (s.data == NULL || !IS_USER_ADDRESS(s.data))
		return B_BAD_ADDRESS;
	video_overlay_alloc a;
	memset(&a, 0, sizeof(a));
	a.format = s.format;
	a.width = s.width;
	a.height = s.height;
	a.count = 1;
	status_t status = stream_alloc(a);
	if (status != B_OK)
		return status;

	uint32 rows = s.height, rowBytes;
	uint32 chromaRows = 0, chromaBytes = 0;
	switch (s.format) {
		case VIDEO_OVERLAY_FMT_NV12:
			rowBytes = s.width;
			chromaRows = s.height / 2;
			chromaBytes = s.width;
			break;
		case VIDEO_OVERLAY_FMT_I420:
			rowBytes = s.width;
			chromaRows = s.height / 2;
			chromaBytes = s.width / 2;
			break;
		case VIDEO_OVERLAY_FMT_YUY2:
			rowBytes = s.width * 2;
			break;
		default:
			rowBytes = s.width * 4;
			break;
	}
	uint32 srcBpr = s.bytes_per_row;
	if (srcBpr < rowBytes)
		return B_BAD_VALUE;
	uint32 srcChromaBpr = s.format == VIDEO_OVERLAY_FMT_I420
		? srcBpr / 2 : srcBpr;
	size_t needed = (size_t)srcBpr * rows + (size_t)srcChromaBpr * chromaRows
		* (s.format == VIDEO_OVERLAY_FMT_I420 ? 2 : 1);
	if (s.data_size < needed)
		return B_BAD_VALUE;

	const uint8* src = (const uint8*)s.data;
	uint8* dst = sPool.ncVirt;
	for (uint32 y = 0; y < rows; y++) {
		status = user_memcpy(dst + (size_t)y * sStream.bpr,
			src + (size_t)y * srcBpr, rowBytes);
		if (status != B_OK)
			return status;
	}
	const uint8* srcChroma = src + (size_t)srcBpr * rows;
	for (uint32 y = 0; y < chromaRows; y++) {
		status = user_memcpy(dst + sStream.chromaOffset
				+ (size_t)y * sStream.chromaBpr,
			srcChroma + (size_t)y * srcChromaBpr, chromaBytes);
		if (status == B_OK && s.format == VIDEO_OVERLAY_FMT_I420) {
			status = user_memcpy(dst + sStream.crOffset
					+ (size_t)y * sStream.chromaBpr,
				srcChroma + (size_t)srcChromaBpr * chromaRows
					+ (size_t)y * srcChromaBpr, chromaBytes);
		}
		if (status != B_OK)
			return status;
	}
	io_fence();

	video_overlay_config c;
	memset(&c, 0, sizeof(c));
	c.flags = VIDEO_OVERLAY_CONFIG_VISIBLE
		| ((s.flags & VIDEO_OVERLAY_SHOW_KEYED) != 0
			? VIDEO_OVERLAY_CONFIG_KEYED : 0)
		| ((s.flags & VIDEO_OVERLAY_SHOW_BT601) != 0
			? VIDEO_OVERLAY_CONFIG_BT601 : 0);
	c.dst_x = s.dst_x;
	c.dst_y = s.dst_y;
	c.dst_width = s.dst_width;
	c.dst_height = s.dst_height;
	c.key_low = c.key_high = s.key_color & 0x00ffffff;
	status = stream_configure(c);
	if (status == B_OK)
		s.buffer_physical = sPool.physical;
	return status;
}


// #pragma mark - info, capture


// Caller holds sLock.
static void
get_info(video_overlay_info& info)
{
	memset(&info, 0, sizeof(info));
	info.version = VIDEO_OVERLAY_VERSION;
	info.hw_revision = 0;
	info.hw_chip_id = 0;
	info.hw_power = sRegs != NULL ? rd(kCtl2Normal) : 0;
	info.boot_frame_buffer = sBootFrameBuffer;
	uint32 desktop = saturn_rdma(kRdmaDesktop);
	info.hw_primary_address = rd(desktop + kRdmaAddr0Low);
	info.hw_primary_stride = rd(desktop + kRdmaStride);
	info.hw_primary_config = rd(desktop + kRdmaRotMode);
	info.hw_primary_config_ex = rd(saturn_cmp_layer(0) + kLayerSource);
	info.display_h = sActiveW | (sTotalW << 16);
	info.display_v = sActiveH | (sTotalH << 16);
	uint32 video = saturn_rdma(kRdmaVideo);
	info.hw_overlay_config = rd(video + kRdmaRotMode);
	info.hw_overlay_config_ex = rd(saturn_cmp_layer(sState.keyed ? 1 : 0)
		+ kLayerSource);
	info.hw_overlay_top_left = rd(video + kRdmaCropStart);
	info.hw_overlay_bottom_right = rd(video + kRdmaCropEnd);
	info.hw_overlay_address = rd(video + kRdmaAddr0Low);
	info.hw_panel_config_ex = rd(kCtl2CfgReady);
	info.hw_underflow = (uint32)sUnderflowCount
		| ((rd(kIntOnl2Raw) & kIntUnderflow) != 0 ? 0x80000000u : 0);
	info.overlay_visible = sState.visible ? 1 : 0;
	info.driver = VIDEO_OVERLAY_DRIVER_SATURN;
	info.caps = VIDEO_OVERLAY_CAP_KEY_RANGE | VIDEO_OVERLAY_CAP_CAPTURE
		| VIDEO_OVERLAY_CAP_WAIT_FLIP;
	info.max_width = kMaxWidth;
	info.max_height = kMaxHeight;
	info.max_downscale = 3;
	info.max_upscale = 10;
	info.src_x_align_yuv420 = 2;
	info.src_x_align_packed = 2;
	info.frame_period = (uint32)sFramePeriod;
	info.reserved[0] = (uint32)sVsyncCount;
}


// Caller holds sLock. Driver state only; never touches a register.
static void
get_capture(video_overlay_capture& c)
{
	memset(&c, 0, sizeof(c));
	c.area = -1;
	if (!sStream.allocated || !sStream.configured || !sState.visible
		|| sStream.watchdogHidden || sPool.nc < 0)
		return;
	const video_overlay_config& config = sStream.config;
	c.flags = VIDEO_OVERLAY_CAPTURE_VISIBLE;
	if (sState.keyed)
		c.flags |= VIDEO_OVERLAY_CAPTURE_KEYED;
	if ((config.flags & VIDEO_OVERLAY_CONFIG_BT601) != 0)
		c.flags |= VIDEO_OVERLAY_CAPTURE_BT601;
	c.format = sStream.format;
	c.area = sPool.nc;
	c.area_size = (uint32)sPool.size;
	c.buffer_offset = config.buffer * sStream.bufferSize;
	c.bytes_per_row = sStream.bpr;
	c.chroma_offset = sStream.chromaOffset;
	c.chroma_bytes_per_row = sStream.chromaBpr;
	c.cr_offset = sStream.crOffset;
	c.width = (uint16)sStream.width;
	c.height = (uint16)sStream.height;
	c.src_x = config.src_x;
	c.src_y = config.src_y;
	c.src_width = config.src_width;
	c.src_height = config.src_height;
	c.dst_x = config.dst_x;
	c.dst_y = config.dst_y;
	c.dst_width = config.dst_width;
	c.dst_height = config.dst_height;
	c.key_low = config.key_low & 0x00ffffff;
	c.key_high = config.key_high & 0x00ffffff;
	c.background = config.background & 0x00ffffff;
	c.flip_count = sStream.flipCount;
}


static status_t
user_get_capture(void* buffer, size_t length)
{
	if (buffer == NULL || length < sizeof(video_overlay_capture))
		return B_BAD_VALUE;
	video_overlay_capture capture;
	get_capture(capture);
	return user_memcpy(buffer, &capture, sizeof(capture));
}


// #pragma mark - developer register access


static status_t
user_debug_regs(void* buffer, size_t length)
{
	if (buffer == NULL || length < sizeof(saturn_overlay_regs))
		return B_BAD_VALUE;
	saturn_overlay_regs regs;
	if (user_memcpy(&regs, buffer, sizeof(regs)) != B_OK)
		return B_BAD_ADDRESS;
	if (regs.magic != SATURN_OVERLAY_REGS_MAGIC || regs.count < 1
		|| regs.count > SATURN_OVERLAY_REGS_MAX || (regs.offset & 3) != 0
		|| regs.offset >= kSaturnSize
		|| regs.count * 4 > kSaturnSize - regs.offset)
		return B_BAD_VALUE;
	if (regs.op == SATURN_OVERLAY_REGS_WRITE) {
		// only this flag: key_lp etc. must not change under a shown layer
		void* handle = load_driver_settings("saturn_overlay");
		sDebugWrites = handle != NULL && get_driver_boolean_parameter(handle,
			"debug_writes", false, true);
		if (handle != NULL)
			unload_driver_settings(handle);
		if (!sDebugWrites)
			return B_NOT_ALLOWED;
		for (uint32 i = 0; i < regs.count; i++)
			wr(regs.offset + i * 4, regs.values[i]);
		INFO("debug: wrote %" B_PRIu32 " word(s) at %#" B_PRIx32 "\n",
			regs.count, regs.offset);
		return B_OK;
	}
	if (regs.op != SATURN_OVERLAY_REGS_READ)
		return B_BAD_VALUE;
	for (uint32 i = 0; i < regs.count; i++)
		regs.values[i] = rd(regs.offset + i * 4);
	return user_memcpy(buffer, &regs, sizeof(regs));
}


// #pragma mark - device hooks


static status_t
dev_open(const char* name, uint32 flags, void** cookie)
{
	if (atomic_add(&sOpenCount, 1) != 0) {
		atomic_add(&sOpenCount, -1);
		return B_BUSY;
	}
	// key parameters may be changed between runs (colour-key bring-up)
	bool enabled;
	read_settings(enabled);
	*cookie = NULL;
	return B_OK;
}


static status_t
dev_close(void* cookie)
{
	MutexLocker _(sLock);
	hide_overlay();
	sStream.allocated = false;
	sStream.configured = false;
	sStream.watchdog = false;
	sStream.watchdogHidden = false;
	return B_OK;
}


static status_t
dev_free(void* cookie)
{
	atomic_add(&sOpenCount, -1);
	return B_OK;
}


static status_t
dev_read(void*, off_t, void*, size_t* length)
{
	*length = 0;
	return B_NOT_ALLOWED;
}


static status_t
dev_write(void*, off_t, const void*, size_t* length)
{
	*length = 0;
	return B_NOT_ALLOWED;
}


static status_t
dev_control(void* cookie, uint32 op, void* buffer, size_t length)
{
	if (!IS_USER_ADDRESS(buffer) && buffer != NULL)
		return B_BAD_ADDRESS;

	MutexLocker _(sLock);
	switch (op) {
		case VIDEO_OVERLAY_GET_INFO:
		{
			video_overlay_info info;
			get_info(info);
			return user_memcpy(buffer, &info, min_c(length, sizeof(info)));
		}

		case VIDEO_OVERLAY_SHOW:
		{
			if (length < sizeof(video_overlay_show))
				return B_BAD_VALUE;
			video_overlay_show show;
			if (user_memcpy(&show, buffer, sizeof(show)) != B_OK)
				return B_BAD_ADDRESS;
			status_t status = show_picture(show);
			if (status != B_OK)
				return status;
			return user_memcpy(buffer, &show, sizeof(show));
		}

		case VIDEO_OVERLAY_HIDE:
			hide_overlay();
			sStream.configured = false;
			return B_OK;

		case VIDEO_OVERLAY_ALLOC:
		{
			if (length < sizeof(video_overlay_alloc))
				return B_BAD_VALUE;
			video_overlay_alloc alloc;
			if (user_memcpy(&alloc, buffer, sizeof(alloc)) != B_OK)
				return B_BAD_ADDRESS;
			status_t status = stream_alloc(alloc);
			if (status != B_OK)
				return status;
			return user_memcpy(buffer, &alloc, sizeof(alloc));
		}

		case VIDEO_OVERLAY_CONFIGURE:
		{
			if (length < sizeof(video_overlay_config))
				return B_BAD_VALUE;
			video_overlay_config config;
			if (user_memcpy(&config, buffer, sizeof(config)) != B_OK)
				return B_BAD_ADDRESS;
			return stream_configure(config);
		}

		case VIDEO_OVERLAY_FLIP:
		{
			if (length < sizeof(video_overlay_flip))
				return B_BAD_VALUE;
			video_overlay_flip flip;
			if (user_memcpy(&flip, buffer, sizeof(flip)) != B_OK)
				return B_BAD_ADDRESS;
			status_t status = stream_flip(flip);
			if (status != B_OK)
				return status;
			return user_memcpy(buffer, &flip, sizeof(flip));
		}

		case VIDEO_OVERLAY_WAIT_FLIP:
		{
			if (length < sizeof(video_overlay_wait_flip))
				return B_BAD_VALUE;
			video_overlay_wait_flip wait;
			if (user_memcpy(&wait, buffer, sizeof(wait)) != B_OK)
				return B_BAD_ADDRESS;
			status_t status = stream_wait_flip(wait);
			if (status != B_OK && status != B_TIMED_OUT)
				return status;
			status_t copied = user_memcpy(buffer, &wait, sizeof(wait));
			return copied != B_OK ? copied : status;
		}

		case VIDEO_OVERLAY_GET_CAPTURE:
			return user_get_capture(buffer, length);

		case VIDEO_OVERLAY_DRIVER_PRIVATE:
			return user_debug_regs(buffer, length);
	}
	return B_DEV_INVALID_IOCTL;
}


static device_hooks sHooks = {
	dev_open, dev_close, dev_free, dev_control, dev_read, dev_write,
	NULL, NULL, NULL, NULL
};


// Read-only observer (app_server's screen reads): any number of opens;
// cannot show, hide or allocate; closing it never touches the layer.
static status_t
capture_open(const char*, uint32, void** cookie)
{
	*cookie = NULL;
	return B_OK;
}


static status_t
capture_close(void*)
{
	return B_OK;
}


static status_t
capture_free(void*)
{
	return B_OK;
}


static status_t
capture_control(void*, uint32 op, void* buffer, size_t length)
{
	if (!IS_USER_ADDRESS(buffer) && buffer != NULL)
		return B_BAD_ADDRESS;
	if (op == VIDEO_OVERLAY_DRIVER_PRIVATE) {
		MutexLocker _(sLock);
		return user_debug_regs(buffer, length);
	}
	if (op != VIDEO_OVERLAY_GET_CAPTURE)
		return B_DEV_INVALID_IOCTL;
	MutexLocker _(sLock);
	return user_get_capture(buffer, length);
}


static device_hooks sCaptureHooks = {
	capture_open, capture_close, capture_free, capture_control, dev_read,
	dev_write, NULL, NULL, NULL, NULL
};


// #pragma mark - driver hooks


extern "C" status_t
init_hardware(void)
{
	// Never touch anything off the K1 (JH7110 boards use dc8200_overlay).
	if (!riscv_soc_is_k1())
		return B_ERROR;
	bool enabled;
	read_settings(enabled);
	if (!enabled) {
		INFO("disabled in the settings file\n");
		return B_ERROR;
	}
	return B_OK;
}


static void
unmap_regs()
{
	if (sRegArea >= 0)
		delete_area(sRegArea);
	sRegArea = -1;
	sRegs = NULL;
}


extern "C" status_t
init_driver(void)
{
	if (init_hardware() != B_OK)
		return B_ERROR;

	frame_buffer_boot_info* fb = (frame_buffer_boot_info*)get_boot_item(
		FRAME_BUFFER_BOOT_INFO, NULL);
	if (fb == NULL || fb->physical_frame_buffer == 0) {
		ERROR("no boot frame buffer\n");
		return B_ERROR;
	}
	sBootFrameBuffer = fb->physical_frame_buffer;

	// Where: the DT node, else the SoC table on boards we know.
	phys_addr_t base = kSaturnHdmiBase;
	bool disabled = false;
	if (find_dpu_node(base, disabled)) {
		sBaseSource = "DT";
		if (disabled) {
			ERROR("DPU node is disabled in the DT; not publishing\n");
			return B_ERROR;
		}
	} else if (beacon_k1_board() == kBeaconK1BoardUnknown) {
		ERROR("no DPU node and an unknown K1 board (%s); not publishing\n",
			beacon_k1_board_name());
		return B_ERROR;
	}
	if (base != kSaturnHdmiBase) {
		ERROR("HDMI DPU at %#" B_PRIxPHYSADDR ", expected %#" B_PRIxPHYSADDR
			"; not publishing\n", base, kSaturnHdmiBase);
		return B_ERROR;
	}
	sBase = base;

	// A register read in a gated or reset block hangs the K1 bus.
	void* address;
	area_id apmu = map_physical_memory("saturn_overlay apmu", kK1ApmuBase,
		B_PAGE_SIZE, B_ANY_KERNEL_ADDRESS, B_KERNEL_READ_AREA, &address);
	if (apmu < 0)
		return apmu;
	io_fence();
	uint32 hdmiClock = ((volatile uint32*)address)[kApmuHdmiClkRes / 4];
	delete_area(apmu);
	if ((hdmiClock & (kApmuHdmiMclkGate | kApmuHdmiReset))
			!= (kApmuHdmiMclkGate | kApmuHdmiReset)) {
		ERROR("HDMI clock off or in reset (APMU 0x1b8 = %#" B_PRIx32 "); "
			"not publishing\n", hdmiClock);
		return B_ERROR;
	}

	sRegArea = map_physical_memory("saturn_overlay regs", sBase, kSaturnSize,
		B_ANY_KERNEL_ADDRESS, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA,
		&address);
	if (sRegArea < 0)
		return sRegArea;
	sRegs = (volatile uint32*)address;

	uint32 active = rd(kOut2Active);
	sActiveW = active & 0xffff;
	sActiveH = active >> 16;
	uint32 hPorch = rd(kOut2HPorch);
	uint32 vPorch = rd(kOut2VPorch);
	uint32 sync = rd(kOut2Sync);
	sTotalW = sActiveW + (hPorch & 0xffff) + (hPorch >> 16) + (sync & 0xfff);
	sTotalH = sActiveH + (vPorch & 0xffff) + (vPorch >> 16)
		+ ((sync >> 16) & 0xfff);

	uint32 ctl = rd(kCtl2Normal);
	uint32 layer0 = rd(saturn_cmp_layer(0) + kLayerSource);
	uint32 layer1 = rd(saturn_cmp_layer(1) + kLayerSource);
	uint32 desktop = saturn_rdma(kRdmaDesktop);
	uint32 desktopAddress = rd(desktop + kRdmaAddr0Low);
	uint32 desktopHigh = rd(desktop + kRdmaAddr0High) & 0x3;
	uint64 expected = bus_address(sBootFrameBuffer);

	INFO("Saturn HDMI DPU at %#" B_PRIxPHYSADDR " (%s, %s): %" B_PRIu32 "x%"
		B_PRIu32 " (total %" B_PRIu32 "x%" B_PRIu32 "), ctl2 %#" B_PRIx32
		", layer0 %#" B_PRIx32 ", layer1 %#" B_PRIx32 ", rdma3 %#" B_PRIx32
		"%08" B_PRIx32 " fmt %" B_PRIu32 " fbc %#" B_PRIx32 ", rdma1 fbc %#"
		B_PRIx32 " tbu %#" B_PRIx32 ", lp%" B_PRIu32 " %#" B_PRIx32
		", int mask %#" B_PRIx32 ", boot fb %#" B_PRIx64 "\n", sBase,
		sBaseSource, beacon_k1_board_name(), sActiveW, sActiveH, sTotalW,
		sTotalH, ctl, layer0, layer1, desktopHigh, desktopAddress,
		rd(desktop + kRdmaRotMode) & 0x3f, rd(desktop + kRdmaFbcMem),
		rd(saturn_rdma(kRdmaVideo) + kRdmaFbcMem),
		rd(saturn_tbu_ctrl(kRdmaVideo)), sKeyLp, rd(saturn_lp(sKeyLp)),
		rd(kIntOnl2Mask), sBootFrameBuffer);

	if (sActiveW < 640 || sActiveH < 480 || sActiveW > 4096
		|| sActiveH > 4096
		|| (ctl & (1u << kRdmaDesktop)) == 0
		|| (ctl & (1u << kRdmaVideo)) != 0
		|| (layer0 & 0x3f) != (1u | (kRdmaDesktop << 1))
		|| (layer1 & 1) != 0
		|| desktopAddress != (uint32)expected
		|| desktopHigh != (uint32)(expected >> 32)) {
		ERROR("not the U-Boot display setup this driver knows; not "
			"publishing\n");
		unmap_regs();
		return B_ERROR;
	}
	if (sActiveW == 1920 && sActiveH == 1080 && sTotalW == 2200
		&& sTotalH == 1125)
		sFramePeriod = 16667;		// 148.5 MHz, U-Boot's fixed mode

	sVsyncCondition.Init(&sVsyncCondition, "saturn vsync");
	memset(&sState, 0, sizeof(sState));
	memset(&sStream, 0, sizeof(sStream));
	return B_OK;
}


extern "C" void
uninit_driver(void)
{
	if (sWatchdogThread >= 0) {
		sWatchdogQuit = true;
		status_t result;
		wait_for_thread(sWatchdogThread, &result);
		sWatchdogThread = -1;
	}
	{
		MutexLocker _(sLock);
		hide_overlay();
		if (sPool.handedOut) {
			// A client may still hold a clone: keep the pages for good.
			INFO("pool kept allocated at unload (%zu bytes)\n", sPool.size);
		} else if (sPool.area >= 0) {
			delete_area(sPool.nc);
			release_pool_memory(sPool.area, sPool.physical, sPool.size,
				sPool.pooled);
			sPool.area = sPool.nc = -1;
			sPool.ncVirt = NULL;
			sPool.pooled = false;
		}
		if (sDmaPool != NULL && !sPool.pooled) {
			put_module(BEACON_DMA_POOL_MODULE_NAME);
			sDmaPool = NULL;
			sDmaPoolTried = false;
		}
		if (sIrqInstalled) {
			remove_io_interrupt_handler(kSaturnOnlineIrq, dpu_interrupt,
				NULL);
			sIrqInstalled = false;
		}
	}
	unmap_regs();
}


extern "C" const char**
publish_devices(void)
{
	return sDeviceNames;
}


extern "C" device_hooks*
find_device(const char* name)
{
	if (strcmp(name, DEVICE_NAME) == 0)
		return &sHooks;
	if (strcmp(name, CAPTURE_DEVICE_NAME) == 0)
		return &sCaptureHooks;
	return NULL;
}
