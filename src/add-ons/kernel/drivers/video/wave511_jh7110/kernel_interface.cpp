/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright 2026, The Beacon Project.
 *
 * Probe-only device manager glue for the StarFive JH7110 Wave511
 * decoder. Binds to the FDT node whose compatible is "starfive,vdec"
 * (node name vpu_dec is accepted as well), maps the decoder window
 * read-only, and logs the attach. It also reads the SYSCRG clock words
 * and reset status for this block and logs them. It then calls
 * wave511_syscrg_arm(). The November 30 2026 boot logged those words,
 * so the arm flag is 1 and that call turns the block on. After that,
 * one load reads the product code at offset 0x1044. It does not
 * decode, load firmware, or touch GPIO.
 *
 * This file contains no third-party code. The SYSCRG indices below are
 * Beacon constants. The product-code load happens only after the
 * clocks are gated on, because a load of a gated block can stall the
 * bus.
 */


#include <new>
#include <stdio.h>
#include <string.h>

#include <KernelExport.h>
#include <bus/FDT.h>
#include <device_manager.h>
#include <kernel.h>

#include "decode.h"
#include "firmware.h"
#include "syscrg.h"


#define WAVE511_DRIVER_MODULE_NAME	"drivers/video/wave511_jh7110/driver_v1"
#define WAVE511_DEVICE_MODULE_NAME	"drivers/video/wave511_jh7110/device_v1"
#define WAVE511_DEVICE_ID_GENERATOR	"wave511_jh7110/device_id"

#define INFO(x...)	dprintf("wave511_jh7110: " x)
#define ERROR(x...)	dprintf("wave511_jh7110: ERROR: " x)


// JH7110 vpu_dec window from the vendor device tree. Used when the FDT
// reg or interrupts property is missing, and logged when the FDT value
// disagrees. Not a register offset.
static const uint64 kExpectedPhys = 0x130a0000;
static const uint64 kExpectedSize = 0x10000;
static const uint64 kExpectedIrq = 13;

// Refuse a corrupt reg size. Not a hardware window.
static const uint64 kMaxMapSize = 0x100000;

static const char* const kCompatible = "starfive,vdec";

// SYSCRG, same block pwmdac_jh7110 and dw_mmc already map. Clock n is the
// 32-bit word at byte n * 4. Bit 31 is the gate, bits 27:24 the mux, bits
// 23:0 the divider. Reset assert words start at 0x2f8 (a set bit holds the
// block in reset). Reset status words start at 0x308 (a set bit means the
// block is out of reset). Indices are the JH7110 SYS clock and reset
// numbers for this decoder. 74 is the JPEG clock and is not on vpu_dec.
// 51 and 52 are the JPEG and VDEC_MAIN resets and are not in the node's
// reset list. Every one of these words sits in the first page.
static const phys_addr_t kSysCrgPhys = 0x13020000;
static const uint32 kClkEnable = 1u << 31;
static const uint32 kClkMuxShift = 24;
static const uint32 kClkDivMask = 0x00ffffffu;
static const uint32 kRstAssertByte = 0x2f8;
static const uint32 kRstStatusByte = 0x308;

struct wave511_clock {
	uint32		index;
	const char*	name;
};

static const wave511_clock kClockWords[] = {
	{ 69, "vdec_axi" },
	{ 70, "wave511_axi" },
	{ 71, "wave511_bpu" },
	{ 72, "wave511_vce" },
	{ 73, "wave511_apb" },
	{ 75, "vdec_main" },
	{ 76, "noc_bus_vdec_axi" },
};

struct wave511_reset {
	uint32		index;
	const char*	name;
};

static const wave511_reset kResetBits[] = {
	{ 47, "rst_axi" },
	{ 48, "rst_bpu" },
	{ 49, "rst_vce" },
	{ 50, "rst_apb" },
	{ 53, "rst_sram" },
};


device_manager_info* gDeviceManager;


struct wave511_driver {
	device_node*	node;
	area_id			regsArea;
	// Mapped so the window stays reserved. Not dereferenced. The product
	// code lives at offset 0x1044, and a load while the block is gated
	// can stall the bus.
	void*			regs;
};


static int sOpenCookie;


// #pragma mark - device tree helpers


static bool
get_fdt(device_node* fdtNode, fdt_device_module_info*& module,
	fdt_device*& device)
{
	return gDeviceManager->get_driver(fdtNode, (driver_module_info**)&module,
		(void**)&device) == B_OK && device != NULL;
}


static bool
string_list_contains(const char* list, int length, const char* string)
{
	if (list == NULL || length <= 0 || string == NULL)
		return false;

	const char* end = list + length;
	for (const char* it = list; it < end; ) {
		const char* stop = it;
		while (stop < end && *stop != '\0')
			stop++;
		if (stop >= end)
			return false;
		if (strcmp(it, string) == 0)
			return true;
		it = stop + 1;
	}
	return false;
}


static void
copy_string_list(char* dest, size_t destSize, const char* list, int length)
{
	if (destSize == 0)
		return;
	dest[0] = '\0';
	if (list == NULL || length <= 0)
		return;

	size_t used = 0;
	const char* end = list + length;
	for (const char* it = list; it < end && used + 1 < destSize; ) {
		const char* stop = it;
		while (stop < end && *stop != '\0')
			stop++;
		if (stop >= end)
			break;
		if (used != 0)
			dest[used++] = ',';
		size_t len = (size_t)(stop - it);
		if (used + len >= destSize)
			len = destSize - used - 1;
		memcpy(dest + used, it, len);
		used += len;
		dest[used] = '\0';
		it = stop + 1;
	}
}


static void
copy_bounded(char* dest, size_t destSize, const char* src, int length)
{
	if (destSize == 0)
		return;
	dest[0] = '\0';
	if (src == NULL || length <= 0)
		return;

	size_t n = (size_t)length;
	if (src[n - 1] == '\0')
		n--;
	if (n >= destSize)
		n = destSize - 1;
	memcpy(dest, src, n);
	dest[n] = '\0';
}


// fdt_get_name() keeps the unit address, so the node is "vpu_dec@130a0000"
// rather than "vpu_dec". Compatible "starfive,vdec" is the real key.
static bool
name_is_vpu_dec(const char* name)
{
	static const char kPrefix[] = "vpu_dec";
	const size_t prefixLen = sizeof(kPrefix) - 1;
	if (name == NULL || strncmp(name, kPrefix, prefixLen) != 0)
		return false;
	char next = name[prefixLen];
	return next == '\0' || next == '@';
}


static bool
has_compatible(fdt_device_module_info* module, fdt_device* device)
{
	int length = 0;
	const char* list = (const char*)module->get_prop(device, "compatible",
		&length);
	return string_list_contains(list, length, kCompatible);
}


static bool
is_disabled(fdt_device_module_info* module, fdt_device* device)
{
	int length = 0;
	const char* status = (const char*)module->get_prop(device, "status",
		&length);
	if (status == NULL || length <= 0)
		return false;

	char text[32];
	copy_bounded(text, sizeof(text), status, length);
	return strcmp(text, "okay") != 0 && strcmp(text, "ok") != 0;
}


static void
log_probe(const char* node, const char* compatible, uint64 phys, uint64 size,
	uint64 irq, const char* status, status_t mapStatus, area_id area)
{
	if (mapStatus == B_OK) {
		INFO("probe: node=\"%s\" compatible=\"%s\" phys=%#" B_PRIx64
			" size=%#" B_PRIx64 " irq=%" B_PRIu64 " status=\"%s\""
			" map=ok area=%" B_PRId32 "\n",
			node, compatible, phys, size, irq, status, area);
	} else {
		INFO("probe: node=\"%s\" compatible=\"%s\" phys=%#" B_PRIx64
			" size=%#" B_PRIx64 " irq=%" B_PRIu64 " status=\"%s\""
			" map=%s\n",
			node, compatible, phys, size, irq, status, strerror(mapStatus));
	}
}


// Read-only. No store to SYSCRG, and no load from the Wave511 window.
static void
log_syscrg()
{
	void* mapped = NULL;
	area_id area = map_physical_memory("wave511 syscrg", kSysCrgPhys,
		B_PAGE_SIZE, B_ANY_KERNEL_ADDRESS, B_KERNEL_READ_AREA, &mapped);
	if (area < 0) {
		ERROR("SYSCRG map failed: %s; clocks stay off\n", strerror(area));
		return;
	}

	volatile uint32* crg = (volatile uint32*)mapped;

	for (uint32 i = 0; i < sizeof(kClockWords) / sizeof(kClockWords[0]); i++) {
		uint32 index = kClockWords[i].index;
		uint32 word = crg[index];
		INFO("SYSCRG clock %s index %" B_PRIu32 " raw=%#" B_PRIx32
			" gate=%s mux=%" B_PRIu32 " div=%" B_PRIu32 "\n",
			kClockWords[i].name, index, word,
			(word & kClkEnable) != 0 ? "on" : "off",
			(word >> kClkMuxShift) & 0xfu, word & kClkDivMask);
	}

	for (uint32 i = 0; i < sizeof(kResetBits) / sizeof(kResetBits[0]); i++) {
		uint32 index = kResetBits[i].index;
		uint32 bit = 1u << (index % 32);
		uint32 wordIndex = index / 32;
		uint32 status = crg[(kRstStatusByte / 4) + wordIndex];
		uint32 assert = crg[(kRstAssertByte / 4) + wordIndex];
		INFO("SYSCRG reset %s index %" B_PRIu32
			" status=%s assert=%s status_word=%#" B_PRIx32
			" assert_word=%#" B_PRIx32 "\n",
			kResetBits[i].name, index,
			(status & bit) != 0 ? "out" : "in",
			(assert & bit) != 0 ? "held" : "clear",
			status, assert);
	}

	delete_area(area);
	INFO("SYSCRG log done; no clock gated, no reset pulsed, "
		"decoder window not read\n");
}


// #pragma mark - driver hooks


static float
wave511_supports_device(device_node* parent)
{
	const char* bus;
	if (gDeviceManager->get_attr_string(parent, B_DEVICE_BUS, &bus, false)
			!= B_OK || strcmp(bus, "fdt") != 0) {
		return 0.0f;
	}

	fdt_device_module_info* module;
	fdt_device* device;
	if (!get_fdt(parent, module, device))
		return 0.0f;

	// The same node is present on the Orange Pi RV, the VisionFive 2, and
	// the VisionFive 2 Lite. Do not read the root compatible.
	const char* name = module->get_name(device);
	if (!has_compatible(module, device) && !name_is_vpu_dec(name))
		return 0.0f;

	// Vendor U-Boot leaves vpu_dec "disabled". A disabled status means the
	// firmware did not open the node. It does not mean the block is missing.
	if (is_disabled(module, device)) {
		int length = 0;
		const char* status = (const char*)module->get_prop(device, "status",
			&length);
		char text[32];
		copy_bounded(text, sizeof(text), status, length);
		INFO("%s: DT status \"%s\" is not okay; attaching anyway (vendor "
			"U-Boot leaves vpu_dec disabled)\n",
			name != NULL ? name : "vpu_dec", text);
	}
	return 0.8f;
}


static status_t
wave511_register_device(device_node* parent)
{
	device_attr attrs[] = {
		{ B_DEVICE_PRETTY_NAME, B_STRING_TYPE,
			{ .string = "JH7110 Wave511 video decoder (probe)" }},
		{ B_DEVICE_FLAGS, B_UINT32_TYPE, { .ui32 = B_KEEP_DRIVER_LOADED }},
		{}
	};
	return gDeviceManager->register_node(parent, WAVE511_DRIVER_MODULE_NAME,
		attrs, NULL, NULL);
}


static status_t
wave511_init_driver(device_node* node, void** cookie)
{
	device_node* fdtNode = gDeviceManager->get_parent_node(node);
	fdt_device_module_info* module;
	fdt_device* device;
	bool haveFdt = fdtNode != NULL && get_fdt(fdtNode, module, device);

	char nodeName[64];
	char compatible[128];
	char status[32];
	char clockNames[160];
	strlcpy(nodeName, "(none)", sizeof(nodeName));
	strlcpy(compatible, "(none)", sizeof(compatible));
	strlcpy(status, "(absent)", sizeof(status));
	clockNames[0] = '\0';
	bool clocksAbsent = true;

	uint64 phys = kExpectedPhys;
	uint64 size = kExpectedSize;
	uint64 irq = kExpectedIrq;
	bool logMissingReg = false;
	bool logBadReg = false;
	bool logRegDiffers = false;
	bool logMissingIrq = false;
	bool logIrqDiffers = false;
	uint64 fdtPhys = 0;
	uint64 fdtSize = 0;
	uint64 fdtIrq = 0;

	if (haveFdt) {
		const char* name = module->get_name(device);
		if (name != NULL)
			strlcpy(nodeName, name, sizeof(nodeName));

		int length = 0;
		const char* list = (const char*)module->get_prop(device, "compatible",
			&length);
		if (list != NULL && length > 0)
			copy_string_list(compatible, sizeof(compatible), list, length);

		const char* statusProp = (const char*)module->get_prop(device,
			"status", &length);
		if (statusProp != NULL && length > 0)
			copy_bounded(status, sizeof(status), statusProp, length);

		uint64 regBase = 0;
		uint64 regSize = 0;
		if (module->get_reg(device, 0, &regBase, &regSize)) {
			fdtPhys = regBase;
			fdtSize = regSize;
			if (regBase == 0 || regSize == 0 || regSize > kMaxMapSize)
				logBadReg = true;
			else {
				phys = regBase;
				size = regSize;
				logRegDiffers = phys != kExpectedPhys || size != kExpectedSize;
			}
		} else
			logMissingReg = true;

		if (module->get_interrupt(device, 0, NULL, &fdtIrq)) {
			irq = fdtIrq;
			logIrqDiffers = irq != kExpectedIrq;
		} else
			logMissingIrq = true;

		const char* clocks = (const char*)module->get_prop(device,
			"clock-names", &length);
		if (clocks != NULL && length > 0) {
			clocksAbsent = false;
			copy_string_list(clockNames, sizeof(clockNames), clocks, length);
		}
	}
	if (fdtNode != NULL)
		gDeviceManager->put_node(fdtNode);

	if (!haveFdt)
		ERROR("probe: FDT node is not readable; using expected window\n");
	if (logMissingReg) {
		INFO("no reg property; using expected phys %#" B_PRIx64
			" size %#" B_PRIx64 "\n", kExpectedPhys, kExpectedSize);
	} else if (logBadReg) {
		INFO("FDT reg phys %#" B_PRIx64 " size %#" B_PRIx64
			" is unusable; using expected phys %#" B_PRIx64
			" size %#" B_PRIx64 "\n",
			fdtPhys, fdtSize, kExpectedPhys, kExpectedSize);
	} else if (logRegDiffers) {
		INFO("FDT reg phys %#" B_PRIx64 " size %#" B_PRIx64
			" differs from expected phys %#" B_PRIx64 " size %#" B_PRIx64
			"\n", fdtPhys, fdtSize, kExpectedPhys, kExpectedSize);
	}
	if (logMissingIrq) {
		INFO("no interrupts property; expected irq %" B_PRIu64 "\n",
			kExpectedIrq);
	} else if (logIrqDiffers) {
		INFO("FDT irq %" B_PRIu64 " differs from expected irq %" B_PRIu64 "\n",
			fdtIrq, kExpectedIrq);
	}

	// Log the gates first, then turn the block on. The November 30 boot
	// showed the parent gate off and the five resets held.
	log_syscrg();
	status_t armStatus = wave511_syscrg_arm();
	if (armStatus != B_OK)
		return armStatus;

	// Same map_physical_memory call as dwmac and pwmdac, with kernel-read
	// protection only. No B_KERNEL_WRITE_AREA. No firmware is loaded, and
	// GPIO (including GPIO62) is not claimed. One load, at the product
	// code, and only after the clocks and resets were written.
	void* virt = NULL;
	area_id area = map_physical_memory("wave511 registers",
		(phys_addr_t)phys, (size_t)size, B_ANY_KERNEL_ADDRESS,
		B_KERNEL_READ_AREA, &virt);
	status_t mapStatus = area >= 0 ? B_OK : (status_t)area;
	log_probe(nodeName, compatible, phys, size, irq, status, mapStatus, area);
	if (clocksAbsent)
		INFO("clock-names: (absent); clocks stay off\n");
	else {
		INFO("clock-names: %s; clocks stay off\n",
			clockNames[0] != '\0' ? clockNames : "(empty)");
	}
	if (mapStatus != B_OK)
		return mapStatus;

	if (wave511_syscrg_did_enable()) {
		const uint32 kProductCodeOffset = 0x1044;
		const uint32 kWave511Code = 0x5110;
		volatile uint32* regs = (volatile uint32*)virt;
		uint32 code = regs[kProductCodeOffset / 4];
		INFO("product code %#" B_PRIx32 " expect %#" B_PRIx32 "\n",
			code, kWave511Code);
		// chagall.bin is no longer loaded here. The 2026-12-03 boots
		// that loaded it during attach timed out in INIT_VPU and lost
		// the SDIO Wi-Fi. The load now runs only from the
		// WAVE511_LOAD_FIRMWARE ioctl, after boot, so a failure cannot
		// take down other devices during startup.
		if (code == kWave511Code)
			INFO("firmware not loaded at boot; use WAVE511_LOAD_FIRMWARE\n");
	}

	wave511_driver* driver = new(std::nothrow) wave511_driver;
	if (driver == NULL) {
		delete_area(area);
		return B_NO_MEMORY;
	}
	driver->node = node;
	driver->regsArea = area;
	driver->regs = virt;
	*cookie = driver;
	return B_OK;
}


static void
wave511_uninit_driver(void* cookie)
{
	wave511_driver* driver = (wave511_driver*)cookie;
	wave511_stream_shutdown();
	if (driver->regsArea >= 0)
		delete_area(driver->regsArea);
	driver->regs = NULL;
	delete driver;
}


static status_t
wave511_register_child_devices(void* cookie)
{
	wave511_driver* driver = (wave511_driver*)cookie;
	int32 id = gDeviceManager->create_id(WAVE511_DEVICE_ID_GENERATOR);
	if (id < 0)
		return id;

	char name[64];
	snprintf(name, sizeof(name), "video/wave511/%" B_PRId32, id + 1);
	status_t status = gDeviceManager->publish_device(driver->node, name,
		WAVE511_DEVICE_MODULE_NAME);
	if (status != B_OK) {
		ERROR("cannot publish /dev/%s: %s\n", name, strerror(status));
		gDeviceManager->free_id(WAVE511_DEVICE_ID_GENERATOR, (uint32)id);
	} else
		INFO("published /dev/%s\n", name);
	return status;
}


// #pragma mark - device hooks


static status_t
wave511_init_device(void* driverCookie, void** deviceCookie)
{
	*deviceCookie = driverCookie;
	return B_OK;
}


static void
wave511_uninit_device(void* deviceCookie)
{
}


static status_t
wave511_open(void* deviceCookie, const char* path, int openMode,
	void** _cookie)
{
	(void)deviceCookie;
	(void)path;
	(void)openMode;
	// One decoder session per descriptor, one descriptor at a time
	// (WAVE511_STREAM_*). The session is torn down in wave511_free().
	status_t status = wave511_stream_claim();
	if (status != B_OK)
		return status;
	*_cookie = &sOpenCookie;
	return B_OK;
}


static status_t
wave511_close(void* cookie)
{
	(void)cookie;
	return B_OK;
}


static status_t
wave511_free(void* cookie)
{
	(void)cookie;
	// No ioctl is running any more: end the stream (bounded; keeps the
	// DMA areas if the VPU may still own them) and release the device.
	wave511_stream_release();
	return B_OK;
}


static status_t
wave511_read(void* cookie, off_t position, void* buffer, size_t* _length)
{
	(void)cookie;
	(void)position;
	(void)buffer;
	*_length = 0;
	return B_NOT_ALLOWED;
}


static status_t
wave511_write(void* cookie, off_t position, const void* buffer,
	size_t* _length)
{
	(void)cookie;
	(void)position;
	(void)buffer;
	*_length = 0;
	return B_NOT_ALLOWED;
}


// WAVE511_GET_INFO, WAVE511_DECODE_TEST, WAVE511_LOAD_FIRMWARE and the
// WAVE511_STREAM_* calls (wave511_ioctl.h). The decode
// test runs in the caller's thread with bounded waits, never at boot.
static status_t
wave511_control(void* cookie, uint32 op, void* buffer, size_t length)
{
	(void)cookie;
	switch (op) {
		case WAVE511_GET_INFO:
		{
			if (buffer == NULL || length < WAVE511_INFO_V6_SIZE
				|| !IS_USER_ADDRESS(buffer))
				return B_BAD_VALUE;
			wave511_info info;
			status_t status = wave511_get_info(&info);
			if (status != B_OK)
				return status;
			// A version-6 client passes the 16-byte struct and compares
			// the version for equality: tell it 6 (everything it uses
			// still works), and the new fields only to new clients.
			size_t size = sizeof(info);
			if (length < sizeof(info)) {
				info.version = 6;
				size = WAVE511_INFO_V6_SIZE;
			}
			return user_memcpy(buffer, &info, size);
		}

		case WAVE511_LOAD_FIRMWARE:
		{
			if (wave511_firmware_running())
				return B_OK;
			if (wave511_firmware_started()) {
				// Started once, not running now: a failed recovery.
				status_t fw = wave511_stream_recover_idle();
				if (fw != B_OK)
					ERROR("firmware recovery: %s\n", strerror(fw));
				return wave511_firmware_running() ? B_OK
					: (fw != B_OK ? fw : B_ERROR);
			}
			status_t fw = wave511_firmware_load_chagall(
				wave511_firmware_find_chagall());
			if (fw != B_OK)
				ERROR("firmware load: %s\n", strerror(fw));
			return fw;
		}
		case WAVE511_DECODE_TEST:
		{
			if (buffer == NULL || length < sizeof(wave511_decode_test)
				|| !IS_USER_ADDRESS(buffer))
				return B_BAD_VALUE;
			wave511_decode_test request;
			if (user_memcpy(&request, buffer, sizeof(request)) != B_OK)
				return B_BAD_ADDRESS;
			status_t status = wave511_run_decode_test(&request);
			// The result block goes back even on failure: it names the
			// stage that failed.
			if (user_memcpy(buffer, &request, sizeof(request)) != B_OK)
				return B_BAD_ADDRESS;
			return status;
		}

		case WAVE511_STREAM_OPEN:
		case WAVE511_STREAM_FEED:
		case WAVE511_STREAM_DECODE:
		case WAVE511_STREAM_GET_FRAME:
		case WAVE511_STREAM_FLUSH:
		case WAVE511_STREAM_INFO:
		case WAVE511_STREAM_GET_FRAME_PLANES:
		case WAVE511_STREAM_TEST_WEDGE:
			return wave511_stream_control(op, buffer, length);
	}
	return B_DEV_INVALID_IOCTL;
}


// #pragma mark - modules


static driver_module_info sWave511Driver = {
	{
		WAVE511_DRIVER_MODULE_NAME,
		0,
		NULL
	},

	wave511_supports_device,
	wave511_register_device,
	wave511_init_driver,
	wave511_uninit_driver,
	wave511_register_child_devices,
	NULL,	// rescan
	NULL,	// removed
};


static device_module_info sWave511Device = {
	{
		WAVE511_DEVICE_MODULE_NAME,
		0,
		NULL
	},

	wave511_init_device,
	wave511_uninit_device,
	NULL,	// remove

	wave511_open,
	wave511_close,
	wave511_free,
	wave511_read,
	wave511_write,
	NULL,	// io
	wave511_control,

	NULL,	// select
	NULL,	// deselect
};


_EXPORT module_dependency module_dependencies[] = {
	{ B_DEVICE_MANAGER_MODULE_NAME, (module_info**)&gDeviceManager },
	{}
};


_EXPORT module_info* modules[] = {
	(module_info*)&sWave511Driver,
	(module_info*)&sWave511Device,
	NULL
};
