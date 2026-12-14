/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Copyright 2026, The Beacon Project.
 *
 * linlon_k1: driver for the Arm China Linlon v52_v76 video codec (VPU)
 * of the SpacemiT K1 (Orange Pi RV2, Milk-V Jupiter): registers at
 * 0xc0500000 (64 KiB), PLIC source 74.
 *
 * Attach: the vendor U-Boot device trees Beacon boots with have no VPU
 * node, so this is a legacy driver that attaches from the K1 SoC check
 * (riscv_soc_is_k1(), set by the loader), like powervr_jh7110's K1 path.
 * On every other SoC init_hardware() refuses and nothing is published,
 * so one image serves all boards. Off switch: "k1_vpu false" in
 * ~/config/settings/kernel/drivers/linlon_k1 ("verbose true" traces every
 * APMU write; "k1_vpu_clock_mhz <n>" caps the clock, default 819).
 *
 * Bring-up is never on the boot path: the first open() powers the VPU
 * domain, sets the clock, releases the reset, reads the hardware id,
 * runs the core reset of the Linux driver (mvx_dev.c reset_hw()) and
 * installs the PLIC 74 handler ("k1_vpu_irq false" polls instead); the
 * last close() puts the VPU back into reset.
 *
 * Decoding (linlon_ioctl.h version 2) is one stream on the whole device
 * at a time, run by linlon_session.cpp, the port of the Linux mvx session,
 * firmware interface, MMU and scheduler code.
 *
 * This file is Beacon code. The register offsets and the reset sequence
 * are facts from the GPL-2.0 Linux mvx driver (dev/mvx_hwreg.c,
 * dev/mvx_dev.c); with the ported files the add-on as a whole is
 * GPL-2.0; see THIRD_PARTY.md. The ioctl header linlon_ioctl.h is MIT.
 */


#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <fcntl.h>
#include <sys/stat.h>

#include <Drivers.h>
#include <KernelExport.h>
#include <driver_settings.h>
#include <kernel.h>
#include <lock.h>
#include <syscalls.h>
#include <util/AutoLock.h>

#include <arch/riscv64/arch_memory_attr.h>

#include "k1_vpu_power.h"
#include "linlon_hw.h"
#include "linlon_ioctl.h"
#include "linlon_session.h"


#define DEVICE_NAME			"video/linlon/1"
#define SETTINGS_NAME		"linlon_k1"

#define VPU_REGISTERS		0xc0500000
#define VPU_REGISTERS_SIZE	0x10000

#define FIRMWARE_DIR		"/boot/system/data/firmware/linlon-v52_v76-80-2"

#define CORE_RESET_TIMEOUT	100000	// us

#define INFO(x...)	dprintf("linlon_k1: " x)


int32 api_version = B_CUR_DRIVER_API_VERSION;

static const char* sDeviceNames[] = { DEVICE_NAME, NULL };

struct linlon_cookie {
	mutex				lock;		// serialises the calls of one descriptor
	linlon_session*		session;
};

static mutex sLock = MUTEX_INITIALIZER("linlon_k1");
static k1_vpu_power sPower;
static area_id sRegsArea = -1;
static linlon_hw sHw;
static uint32 sOpenCount;
static linlon_info sInfo;
static linlon_cookie* sStreamOwner;		// descriptor with the stream


static inline uint32
reg_read(uint32 offset)
{
	return linlon_read(&sHw, offset);
}


static bool
settings_enabled()
{
	bool enabled = true;
	void* handle = load_driver_settings(SETTINGS_NAME);
	if (handle != NULL) {
		enabled = get_driver_boolean_parameter(handle, "k1_vpu", true, true);
		unload_driver_settings(handle);
	}
	return enabled;
}


static bool
settings_bool(const char* name, bool defaultValue)
{
	bool value = defaultValue;
	void* handle = load_driver_settings(SETTINGS_NAME);
	if (handle != NULL) {
		value = get_driver_boolean_parameter(handle, name, defaultValue,
			true);
		unload_driver_settings(handle);
	}
	return value;
}


static uint32
settings_clock_limit()
{
	uint32 limit = 819200000;
	void* handle = load_driver_settings(SETTINGS_NAME);
	if (handle != NULL) {
		const char* value = get_driver_parameter(handle, "k1_vpu_clock_mhz",
			NULL, NULL);
		if (value != NULL) {
			uint32 mhz = strtoul(value, NULL, 10);
			if (mhz >= 50 && mhz <= 819)
				limit = mhz * 1000000 + 999999;
		}
		unload_driver_settings(handle);
	}
	return limit;
}


static void
scan_firmware()
{
	static const struct {
		const char*	name;
		uint32		codec;
		bool		encoder;
	} kFiles[] = {
		{ "h264dec.fwb", LINLON_CODEC_H264, false },
		{ "hevcdec.fwb", LINLON_CODEC_HEVC, false },
		{ "vp9dec.fwb", LINLON_CODEC_VP9, false },
		{ "vp8dec.fwb", LINLON_CODEC_VP8, false },
		{ "mpeg2dec.fwb", LINLON_CODEC_MPEG2, false },
		{ "mpeg4dec.fwb", LINLON_CODEC_MPEG4, false },
		{ "jpegdec.fwb", LINLON_CODEC_JPEG, false },
		{ "h264enc.fwb", LINLON_CODEC_H264, true },
		{ "hevcenc.fwb", LINLON_CODEC_HEVC, true },
		{ "vp9enc.fwb", LINLON_CODEC_VP9, true },
		{ "vp8enc.fwb", LINLON_CODEC_VP8, true },
		{ "jpegenc.fwb", LINLON_CODEC_JPEG, true },
	};
	sInfo.codecs_decode = sInfo.codecs_encode = 0;
	strlcpy(sInfo.firmware_dir, FIRMWARE_DIR, sizeof(sInfo.firmware_dir));
	for (size_t i = 0; i < B_COUNT_OF(kFiles); i++) {
		char path[B_PATH_NAME_LENGTH];
		snprintf(path, sizeof(path), "%s/%s", FIRMWARE_DIR, kFiles[i].name);
		struct stat st;
		if (_kern_read_stat(-1, path, true, &st, sizeof(st)) != B_OK
			|| st.st_size <= 0) {
			continue;
		}
		if (kFiles[i].encoder)
			sInfo.codecs_encode |= 1u << kFiles[i].codec;
		else
			sInfo.codecs_decode |= 1u << kFiles[i].codec;
	}
}


//!	The core reset of mvx_dev.c reset_hw() (linlon_core_reset()).
static status_t
core_reset()
{
	uint32 corelsid = 0;
	uint32 usecs = 0;
	status_t status = linlon_core_reset(&sHw, CORE_RESET_TIMEOUT, &corelsid,
		&usecs);
	sInfo.corelsid = corelsid;
	sInfo.reset_usecs = usecs;
	return status;
}


static status_t
bring_up()
{
	status_t status = k1_vpu_power_map(&sPower);
	if (status != B_OK) {
		INFO("cannot map APMU/MPMU: %s\n", strerror(status));
		return status;
	}

	void* address;
	sRegsArea = map_physical_memory("linlon_k1 registers", VPU_REGISTERS,
		VPU_REGISTERS_SIZE, B_ANY_KERNEL_ADDRESS,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, &address);
	if (sRegsArea < 0) {
		status = sRegsArea;
		INFO("cannot map VPU registers: %s\n", strerror(status));
		return status;
	}
	sHw.regs = (volatile uint8*)address;

	status = k1_vpu_power_up(&sPower, settings_clock_limit());
	sInfo.apmu_pwr_status = k1_vpu_power_status(&sPower);
	sInfo.apmu_vpu_pwr_ctrl = k1_vpu_power_control(&sPower);
	sInfo.apmu_vpu_clk_res = k1_vpu_clock_control(&sPower);
	sInfo.clock_khz = sPower.clockHz / 1000;
	if (status != B_OK)
		return status;

	// the domain is on (k1_vpu_power_up() checked APMU+0xf0 bit 1), so a
	// VPU register read cannot hang the bus
	uint32 id = reg_read(REG_HARDWARE_ID);
	sInfo.hw_id_raw = id;
	sInfo.product = id >> 16;
	sInfo.revision = (id >> 8) & 0xff;
	sInfo.patch = id & 0xff;
	INFO("hardware id %#" B_PRIx32 " (product %#" B_PRIx32 ", revision %"
		B_PRIu32 ", patch %" B_PRIu32 ")\n", id, sInfo.product,
		sInfo.revision, sInfo.patch);
	if (sInfo.product != 0x5662 && sInfo.product != 0x5663) {
		INFO("not a Linlon v52_v76 (want 0x5662/0x5663)\n");
		return B_DEVICE_NOT_FOUND;
	}
	if (sInfo.revision != 80 || sInfo.patch != 2) {
		INFO("revision %" B_PRIu32 " patch %" B_PRIu32 " differs from the "
			"firmware folder (80-2); continuing\n", sInfo.revision,
			sInfo.patch);
	}

	status = core_reset();
	sInfo.ncores = reg_read(REG_NCORES);
	sInfo.nlsid = reg_read(REG_NLSID);
	sInfo.fuse = reg_read(REG_FUSE);
	sInfo.config = reg_read(REG_CONFIG);
	sInfo.protctrl = reg_read(REG_PROTCTRL);
	INFO("cores %" B_PRIu32 ", lsids %" B_PRIu32 ", corelsid %#" B_PRIx32
		", fuse %#" B_PRIx32 ", config %#" B_PRIx32 ", protctrl %#" B_PRIx32
		", core reset %s in %" B_PRIu32 " us\n", sInfo.ncores, sInfo.nlsid,
		sInfo.corelsid, sInfo.fuse, sInfo.config, sInfo.protctrl,
		strerror(status), sInfo.reset_usecs);
	if (status != B_OK)
		return status;
	if (sInfo.ncores == 0 || sInfo.ncores > 8 || sInfo.nlsid == 0) {
		INFO("implausible core/LSID counts, no decoding\n");
		return B_DEVICE_NOT_FOUND;
	}
	sHw.ncores = sInfo.ncores;
	sHw.nlsid = sInfo.nlsid;
	sHw.trace = k1_vpu_verbose();

	sHw.irq_sem = create_sem(0, "linlon_k1 irq");
	if (sHw.irq_sem < 0)
		return sHw.irq_sem;
	if (settings_bool("k1_vpu_irq", true)) {
		status_t irqStatus = install_io_interrupt_handler(LINLON_INTERRUPT,
			linlon_interrupt, &sHw, 0);
		sHw.irq_installed = irqStatus == B_OK;
		if (irqStatus != B_OK) {
			INFO("cannot install PLIC %d handler (%s): polling\n",
				LINLON_INTERRUPT, strerror(irqStatus));
		}
	} else
		INFO("k1_vpu_irq false: polling\n");
	return B_OK;
}


static void
power_down()
{
	if (sHw.irq_installed) {
		remove_io_interrupt_handler(LINLON_INTERRUPT, linlon_interrupt, &sHw);
		sHw.irq_installed = false;
	}
	if (sHw.irq_sem >= 0)
		delete_sem(sHw.irq_sem);
	k1_vpu_power_down(&sPower);
	if (sRegsArea >= 0)
		delete_area(sRegsArea);
	sRegsArea = -1;
	memset(&sHw, 0, sizeof(sHw));
	sHw.irq_sem = -1;
	k1_vpu_power_unmap(&sPower);
}


//!	Ends the stream of a descriptor (cookie lock held).
static void
end_stream(linlon_cookie* cookie)
{
	if (cookie->session == NULL)
		return;
	linlon_session_close(cookie->session);
	cookie->session = NULL;
	MutexLocker locker(sLock);
	if (sStreamOwner == cookie)
		sStreamOwner = NULL;
}


static status_t
start_stream(linlon_cookie* cookie, const linlon_stream_open* params)
{
	end_stream(cookie);
	{
		MutexLocker locker(sLock);
		if (sInfo.state != LINLON_STATE_READY)
			return sInfo.bringup_status != B_OK ? sInfo.bringup_status
				: B_NO_INIT;
		if (sStreamOwner != NULL)
			return B_BUSY;
		sStreamOwner = cookie;
	}
	status_t status = linlon_session_open(&cookie->session, &sHw, params);
	if (status != B_OK) {
		cookie->session = NULL;
		MutexLocker locker(sLock);
		sStreamOwner = NULL;
	}
	return status;
}


//	#pragma mark - device hooks


static status_t
linlon_open(const char* name, uint32 flags, void** cookie)
{
	MutexLocker locker(sLock);
	if (sOpenCount == 0) {
		memset(&sInfo, 0, sizeof(sInfo));
		sInfo.bringup_status = bring_up();
		sInfo.state = sInfo.bringup_status == B_OK
			? LINLON_STATE_READY : LINLON_STATE_FAILED;
		scan_firmware();
		INFO("open: bring-up %s; firmware decoders %#" B_PRIx32
			", encoders %#" B_PRIx32 "\n", strerror(sInfo.bringup_status),
			sInfo.codecs_decode, sInfo.codecs_encode);
	}
	linlon_cookie* data = (linlon_cookie*)calloc(1, sizeof(linlon_cookie));
	if (data == NULL) {
		if (sOpenCount == 0) {
			power_down();
			sInfo.state = LINLON_STATE_OFF;
		}
		return B_NO_MEMORY;
	}
	mutex_init(&data->lock, "linlon_k1 descriptor");
	// a failed bring-up still opens, so linlon_test can read the reason
	sOpenCount++;
	*cookie = data;
	return B_OK;
}


static status_t
linlon_close(void* cookie)
{
	return B_OK;
}


static status_t
linlon_free(void* _cookie)
{
	linlon_cookie* cookie = (linlon_cookie*)_cookie;
	if (cookie != NULL) {
		mutex_lock(&cookie->lock);
		end_stream(cookie);
		mutex_destroy(&cookie->lock);
		free(cookie);
	}

	MutexLocker locker(sLock);
	if (sOpenCount > 0 && --sOpenCount == 0) {
		power_down();
		sInfo.state = LINLON_STATE_OFF;
		INFO("last close: VPU in reset\n");
	}
	return B_OK;
}


template<typename T>
static status_t
copy_in(T* value, const void* buffer, size_t length)
{
	if (buffer == NULL || !IS_USER_ADDRESS(buffer) || length < sizeof(T))
		return B_BAD_VALUE;
	return user_memcpy(value, buffer, sizeof(T));
}


template<typename T>
static status_t
copy_out(void* buffer, const T* value)
{
	return user_memcpy(buffer, value, sizeof(T));
}


static status_t
linlon_control(void* _cookie, uint32 op, void* buffer, size_t length)
{
	linlon_cookie* cookie = (linlon_cookie*)_cookie;

	if (op == LINLON_GET_INFO) {
		if (buffer == NULL || !IS_USER_ADDRESS(buffer))
			return B_BAD_ADDRESS;
		MutexLocker locker(sLock);
		linlon_info info = sInfo;
		info.version = LINLON_IOCTL_VERSION;
		info.min_version = LINLON_IOCTL_MIN_VERSION;
		info.features = 0;
		if (sInfo.state == LINLON_STATE_READY
			&& sInfo.codecs_decode != 0) {
			info.features = LINLON_FEATURE_DECODE
				| LINLON_FEATURE_FRAME_PLANES | LINLON_FEATURE_SEEK
				| LINLON_FEATURE_PTS | LINLON_FEATURE_RECOVER;
			if (sHw.irq_installed)
				info.features |= LINLON_FEATURE_IRQ;
		}
		info.open_count = sOpenCount;
		if (sHw.regs != NULL && sInfo.state == LINLON_STATE_READY)
			info.corelsid = reg_read(REG_CORELSID);
		info.irq_count = (uint32)atomic_get(&sHw.irq_count);
		info.stream_active = sStreamOwner != NULL ? 1 : 0;
		info.core_resets = (uint32)atomic_get(&sHw.core_resets);
		locker.Unlock();
		size_t size = min_c(length, sizeof(info));
		if (size == 0)
			size = sizeof(info);
		return user_memcpy(buffer, &info, size);
	}

	MutexLocker cookieLocker(cookie->lock);
	switch (op) {
		case LINLON_STREAM_OPEN:
		{
			linlon_stream_open params;
			status_t status = copy_in(&params, buffer, length);
			if (status != B_OK)
				return status;
			if (params.version < 2 || params.version > LINLON_IOCTL_VERSION)
				return B_BAD_VALUE;
			return start_stream(cookie, &params);
		}
		case LINLON_STREAM_CLOSE:
			end_stream(cookie);
			return B_OK;
	}

	if (cookie->session == NULL)
		return B_NO_INIT;

	switch (op) {
		case LINLON_STREAM_FEED:
		{
			linlon_stream_feed feed;
			status_t status = copy_in(&feed, buffer, length);
			if (status != B_OK)
				return status;
			status = linlon_session_feed(cookie->session, &feed);
			status_t copyStatus = copy_out(buffer, &feed);
			return status != B_OK ? status : copyStatus;
		}
		case LINLON_STREAM_DECODE:
		{
			linlon_stream_decode decode;
			status_t status = copy_in(&decode, buffer, length);
			if (status != B_OK)
				return status;
			status = linlon_session_decode(cookie->session, &decode);
			status_t copyStatus = copy_out(buffer, &decode);
			return status != B_OK ? status : copyStatus;
		}
		case LINLON_STREAM_GET_FRAME:
		{
			linlon_stream_frame frame;
			status_t status = copy_in(&frame, buffer, length);
			if (status != B_OK)
				return status;
			status = linlon_session_get_frame(cookie->session, &frame);
			status_t copyStatus = copy_out(buffer, &frame);
			return status != B_OK ? status : copyStatus;
		}
		case LINLON_STREAM_GET_FRAME_PLANES:
		{
			linlon_stream_frame_planes planes;
			status_t status = copy_in(&planes, buffer, length);
			if (status != B_OK)
				return status;
			status = linlon_session_get_frame_planes(cookie->session, &planes);
			status_t copyStatus = copy_out(buffer, &planes);
			return status != B_OK ? status : copyStatus;
		}
		case LINLON_STREAM_FLUSH:
			return linlon_session_flush(cookie->session);
		case LINLON_STREAM_INFO:
		{
			if (buffer == NULL || !IS_USER_ADDRESS(buffer)
				|| length < sizeof(linlon_stream_info)) {
				return B_BAD_VALUE;
			}
			linlon_stream_info* info
				= (linlon_stream_info*)malloc(sizeof(linlon_stream_info));
			if (info == NULL)
				return B_NO_MEMORY;
			linlon_session_info(cookie->session, info);
			status_t status = copy_out(buffer, info);
			free(info);
			return status;
		}
	}
	return B_DEV_INVALID_IOCTL;
}


static status_t
linlon_read(void*, off_t, void*, size_t* numBytes)
{
	*numBytes = 0;
	return B_NOT_ALLOWED;
}


static status_t
linlon_write(void*, off_t, const void*, size_t* numBytes)
{
	*numBytes = 0;
	return B_NOT_ALLOWED;
}


static device_hooks sHooks = {
	linlon_open,
	linlon_close,
	linlon_free,
	linlon_control,
	linlon_read,
	linlon_write,
};


//	#pragma mark - driver API


status_t
init_hardware()
{
	if (!riscv_soc_is_k1())
		return B_DEVICE_NOT_FOUND;
	if (!settings_enabled()) {
		INFO("off (k1_vpu false in the settings)\n");
		return B_DEVICE_NOT_FOUND;
	}
	// nothing touched here: bring-up happens at the first open()
	return B_OK;
}


status_t
init_driver()
{
	if (!riscv_soc_is_k1() || !settings_enabled())
		return B_DEVICE_NOT_FOUND;
	memset(&sInfo, 0, sizeof(sInfo));
	memset(&sHw, 0, sizeof(sHw));
	sHw.irq_sem = -1;
	return B_OK;
}


void
uninit_driver()
{
	if (sOpenCount > 0)
		power_down();
}


const char**
publish_devices()
{
	return sDeviceNames;
}


device_hooks*
find_device(const char* name)
{
	return &sHooks;
}
