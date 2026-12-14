/*
 * Copyright 2026, The Beacon Project.
 * Distributed under the terms of the MIT License.
 *
 * SPDX-License-Identifier: MIT
 *
 * SpacemiT K1 temperature sensor + CPU thermal guard (Beacon, own code).
 *
 * The boot loader (arch_k1_cpufreq.cpp) runs both K1 clusters at 1.6 GHz
 * with vdd_cpu (P1 BUCK1) at 1.05 V. This driver watches the CPU
 * temperature and steps the cluster clocks down when it gets hot:
 *
 *   >= 95 C  (vendor passive trip)   1.6 GHz -> 1228.8 MHz (pll1_d2)
 *   >= 110 C                         -> 614.4 MHz (pll1_d4), loud log
 *    < 85 C  (mainline passive trip) one step back up (614.4 -> 1228.8
 *                                    -> 1.6 GHz, at most one step a second)
 *   sensor unreadable                no step up; 1.6 GHz -> 1228.8 MHz
 *
 * The voltage stays at the loader's 1.05 V throughout (a lower clock at
 * that voltage is safe; the vendor OPP table runs 1.6 GHz at 1.05 V). The
 * guard only steps up to the clock each cluster had when the driver
 * started, so with the boost switched off it never raises anything.
 * One kernel thread does every change (serialized), each as in the vendor
 * SPL: core mux + bit 12 frequency-change request, bounded wait.
 *
 * Published as /dev/power/k1_thermal/0 with the text and ioctl interface
 * of pch_thermal / jh7110_thermal (drvOpGetThermalType), so ActivityMonitor
 * shows it. Other drivers read the temperature through
 * K1_THERMAL_TEMPERATURE_MODULE_NAME (<k1_thermal.h>).
 *
 * Binds to the sensor node ("spacemit,k1-tsensor" mainline,
 * "spacemit,k1x-tsensor" vendor Linux) or, since the vendor U-Boot device
 * trees the boards boot with have none, to the clock controller node
 * ("spacemit,k1x-ccu" Jupiter, "ky,x1-ccu" RV2) at the sensor's fixed
 * address 0xd4018000. K1 only (riscv_soc_is_k1()).
 *
 * Register facts (no code copied): mainline Linux
 * drivers/thermal/spacemit/k1_tsensor.c (GPL-2.0), vendor Linux 6.1
 * drivers/thermal/k1x-thermal.[ch] (GPL-2.0), clock/reset bits from
 * mainline drivers/clk/spacemit/ccu-k1.c and
 * drivers/reset/spacemit/reset-spacemit-k1.c, trips from vendor
 * k1-x_thermal_cooling.dtsi and mainline k1.dtsi, cluster clock register
 * from vendor U-Boot board/spacemit/k1-x/spl.c and vendor/mainline CCU
 * drivers. Sensors: 0 local, 1 top, 2 GPU, 3 cluster 0, 4 cluster 1;
 * temperature (C) = 16-bit field - 278.
 */


#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <KernelExport.h>
#include <bus/FDT.h>
#include <device_manager.h>
#include <k1_thermal.h>
#include <kernel.h>
#include <lock.h>
#include <util/AutoLock.h>

#include <arch/riscv64/arch_memory_attr.h>


#define THERMAL_DRIVER_MODULE_NAME	"drivers/power/k1_thermal/driver_v1"
#define THERMAL_DEVICE_MODULE_NAME	"drivers/power/k1_thermal/device_v1"
#define THERMAL_PATHID_GENERATOR	"k1_thermal/path_id"
#define THERMAL_BASENAME			"power/k1_thermal/%d"

#define LOG(x...)	dprintf("k1_thermal: " x)


// sensor block
static const phys_addr_t kTsensorPhys = 0xd4018000;
enum {
	kPctrl			= 0x00,
	kPctrl2			= 0x04,
	kEnable			= 0x08,
	kTime			= 0x0c,
	kIntEnable		= 0x14,		// 1 = masked
	kData			= 0x20,		// sensor n: 0x20 + (n / 2) * 4, n odd: 31:16
};
static const uint32 kPctrlEnable = 1u << 0;
static const uint32 kPctrlTempMode = 1u << 3;
static const uint32 kPctrlRawSel = 1u << 7;
static const uint32 kPctrlCtune = 0xfu << 8;
static const uint32 kPctrlSwCtrl = 0xfu << 18;
static const uint32 kPctrlHwAuto = 1u << 23;
static const uint32 kPctrl2SdmClkSel = 3u << 14;	// 0 = 24 MHz
static const uint32 kTimeMask = 0xffffff;
static const uint32 kTimeValue = (3u << 20) | (0xfu << 4) | 0xfu;
static const uint32 kSensorCount = 5;
static const int32 kTemperatureOffset = 278;

// APBC TSEN clock/reset: bit 0 bus clock, bit 1 core clock, bit 2 reset
static const phys_addr_t kApbcPhys = 0xd4015000;
static const uint32 kApbcTsen = 0x6c;

// APMU cluster clock control (see arch_k1_cpufreq.cpp)
static const phys_addr_t kApmuPagePhys = 0xd4282000;
static const uint32 kCpuClkCtrl[2] = { 0x800 + 0x38c, 0x800 + 0x390 };
static const uint32 kCpuMuxMask = 0x7;
static const uint32 kCpuFc = 1u << 12;
static const uint32 kCpuHiPll3D1 = 1u << 13;
enum {
	kMux614 = 0,		// pll1_d4
	kMux1228 = 4,		// pll1_d2
	kMuxHi = 7,			// pll3_d2 = 1.6 GHz with PLL3 at 3.2 GHz
};

// guard (tenths of a degree Celsius)
static const int32 kThrottleDeci = 950;
static const int32 kCriticalDeci = 1100;
static const int32 kResumeDeci = 850;
static const int32 kCriticalTripDeci = 1150;	// shown as "Critical"
static const bigtime_t kInterval = 1000000;

// same layout and opcode as pch_thermal and acpi_thermal
enum {
	drvOpGetThermalType = B_DEVICE_OP_CODES_END + 10001,
};

struct k1_thermal_type {
	uint32 critical_temp;	// in 1/10 C
	uint32 current_temp;
	uint32 hot_temp;
};


static const char* const kSensorCompatibles[] = {
	"spacemit,k1-tsensor",		// mainline
	"spacemit,k1x-tsensor",		// vendor Linux 6.1
	NULL
};
static const char* const kFallbackCompatibles[] = {
	"spacemit,k1x-ccu",			// Milk-V Jupiter vendor U-Boot DT
	"ky,x1-ccu",				// Orange Pi RV2 vendor U-Boot DT
	NULL
};


enum guard_level {
	kLevelFull = 0,		// the clock the loader left
	kLevelThrottled,	// 1228.8 MHz
	kLevelCritical,		// 614.4 MHz
};


struct thermal_info {
	device_node*		node;
	area_id				sensorArea;
	volatile uint8*		sensor;
	area_id				apmuArea;
	volatile uint8*		apmu;
	mutex				lock;		// clock changes + guard state

	thread_id			guardThread;
	sem_id				guardWake;
	volatile bool		guardQuit;
	uint32				fullMux[2];	// cluster muxes at driver start
	bool				fullIsHi;	// loader boost active at start
	int32				level;
	bool				clocksBroken;	// a change request timed out
	bool				sensorBad;		// last read failed
	int32				throttleCount;
	int32				lastDeci;
};


static device_manager_info* sDeviceManager;
static thermal_info* sSensor = NULL;
static spinlock sSensorLock = B_SPINLOCK_INITIALIZER;
static int32 sSensorReaders = 0;
static int32 sAttached = 0;


static inline uint32
rd(volatile uint8* base, uint32 offset)
{
	return *(volatile uint32*)(base + offset);
}


static inline void
wr(volatile uint8* base, uint32 offset, uint32 value)
{
	*(volatile uint32*)(base + offset) = value;
}


static void
format_deci(char* buffer, size_t size, int32 deci)
{
	snprintf(buffer, size, "%s%" B_PRId32 ".%" B_PRId32,
		deci < 0 && deci > -10 ? "-" : "", deci / 10,
		deci % 10 < 0 ? -(deci % 10) : deci % 10);
}


// #pragma mark - sensor


//! One sensor in tenths of a degree (whole degrees); false if implausible.
static bool
sensor_read(thermal_info* info, uint32 index, int32* _deci)
{
	uint32 value = rd(info->sensor, kData + (index / 2) * 4);
	uint32 raw = (index % 2) != 0 ? value >> 16 : value & 0xffff;
	int32 celsius = (int32)raw - kTemperatureOffset;
	if (raw == 0 || celsius < -40 || celsius > 150)
		return false;
	*_deci = celsius * 10;
	return true;
}


//! The CPU temperature: hottest of the two cluster sensors (3, 4).
static bool
cpu_temperature(thermal_info* info, int32* _deci)
{
	int32 c0, c1;
	bool ok0 = sensor_read(info, 3, &c0);
	bool ok1 = sensor_read(info, 4, &c1);
	if (!ok0 && !ok1)
		return false;
	if (ok0 && ok1)
		*_deci = c0 > c1 ? c0 : c1;
	else
		*_deci = ok0 ? c0 : c1;
	// one cluster sensor dead: do not trust the other alone for going up
	return ok0 && ok1;
}


static void
sensor_init(thermal_info* info, volatile uint8* apbc)
{
	// clocks on, reset released
	uint32 clock = rd(apbc, kApbcTsen);
	wr(apbc, kApbcTsen, (clock | 0x3) & ~0x4u);
	spin(10);

	wr(info->sensor, kIntEnable, 0xffffffff);	// no interrupts
	wr(info->sensor, kTime,
		(rd(info->sensor, kTime) & ~kTimeMask) | kTimeValue);
	uint32 pctrl = rd(info->sensor, kPctrl);
	pctrl &= ~(kPctrlSwCtrl | kPctrlCtune);
	pctrl |= kPctrlRawSel | kPctrlTempMode | kPctrlEnable;
	wr(info->sensor, kPctrl, pctrl);
	wr(info->sensor, kPctrl2, rd(info->sensor, kPctrl2) & ~kPctrl2SdmClkSel);
	wr(info->sensor, kEnable,
		rd(info->sensor, kEnable) | ((1u << kSensorCount) - 1));
	wr(info->sensor, kPctrl, rd(info->sensor, kPctrl) | kPctrlHwAuto);
	LOG("sensor clock/reset %#" B_PRIx32 " -> %#" B_PRIx32 "\n", clock,
		rd(apbc, kApbcTsen));
}


// #pragma mark - cluster clocks


static const char*
mux_name(uint32 mux)
{
	switch (mux) {
		case kMux614: return "614.4 MHz";
		case kMux1228: return "1228.8 MHz";
		case kMuxHi: return "1600 MHz";
	}
	return "other";
}


//! Caller holds info->lock. True when the change request completed.
static bool
cluster_set_mux(thermal_info* info, int cluster, uint32 mux)
{
	uint32 offset = kCpuClkCtrl[cluster];
	uint32 value = rd(info->apmu, offset);
	if ((value & kCpuFc) != 0) {
		LOG("cluster %d: earlier change request still pending (%#" B_PRIx32
			")\n", cluster, value);
		return false;
	}
	if ((value & kCpuMuxMask) == mux)
		return true;
	value &= ~(kCpuMuxMask | kCpuFc);
	if (mux == kMuxHi)
		value &= ~kCpuHiPll3D1;
	value |= mux;
	wr(info->apmu, offset, value);
	__sync_synchronize();
	wr(info->apmu, offset, value | kCpuFc);
	__sync_synchronize();
	for (int i = 0; i < 10000; i++) {		// ~100 ms
		if ((rd(info->apmu, offset) & kCpuFc) == 0)
			return true;
		spin(10);
	}
	LOG("cluster %d: change request to %s timed out (%#" B_PRIx32 ")\n",
		cluster, mux_name(mux), rd(info->apmu, offset));
	return false;
}


//! Caller holds info->lock.
static void
set_level(thermal_info* info, int32 level, int32 deci, const char* why)
{
	if (info->clocksBroken || level == info->level)
		return;
	bool ok = true;
	for (int c = 0; c < 2 && ok; c++) {
		uint32 mux = info->fullMux[c];
		if (level == kLevelCritical)
			mux = kMux614;
		else if (level == kLevelThrottled && info->fullMux[c] == kMuxHi)
			mux = kMux1228;
		ok = cluster_set_mux(info, c, mux);
	}
	char temp[16];
	format_deci(temp, sizeof(temp), deci);
	if (!ok) {
		info->clocksBroken = true;
		LOG("ERROR: cluster clock change failed at %s C; guard stops "
			"changing clocks (cluster0 ctrl %#" B_PRIx32 ", cluster1 ctrl %#"
			B_PRIx32 ")\n", temp, rd(info->apmu, kCpuClkCtrl[0]),
			rd(info->apmu, kCpuClkCtrl[1]));
		return;
	}
	if (level > info->level)
		info->throttleCount++;
	info->level = level;
	uint32 mux0 = rd(info->apmu, kCpuClkCtrl[0]) & kCpuMuxMask;
	uint32 mux1 = rd(info->apmu, kCpuClkCtrl[1]) & kCpuMuxMask;
	if (level == kLevelCritical) {
		LOG("CRITICAL: CPU at %s C (limit %" B_PRId32 " C): both clusters "
			"down to 614.4 MHz until below %" B_PRId32 " C. Check cooling!\n",
			temp, kCriticalDeci / 10, kResumeDeci / 10);
	} else {
		LOG("%s at %s C: cluster0 %s, cluster1 %s (%" B_PRId32
			" throttles since boot)\n", why, temp, mux_name(mux0),
			mux_name(mux1), info->throttleCount);
	}
}


// #pragma mark - guard


static status_t
guard_thread(void* _info)
{
	thermal_info* info = (thermal_info*)_info;
	while (!info->guardQuit) {
		acquire_sem_etc(info->guardWake, 1, B_RELATIVE_TIMEOUT, kInterval);
		if (info->guardQuit)
			break;

		int32 deci = 0;
		bool trusted = cpu_temperature(info, &deci);
		bool any = trusted || deci != 0;

		MutexLocker locker(info->lock);
		if (!trusted) {
			if (!info->sensorBad) {
				LOG("WARNING: cluster temperature sensor unreadable "
					"(data %#" B_PRIx32 " %#" B_PRIx32 "): no step up, CPU "
					"held at or below 1228.8 MHz\n",
					rd(info->sensor, kData + 4), rd(info->sensor, kData + 8));
			}
			info->sensorBad = true;
		} else if (info->sensorBad) {
			LOG("cluster temperature sensors readable again\n");
			info->sensorBad = false;
		}
		if (any)
			info->lastDeci = deci;

		if (any && deci >= kCriticalDeci)
			set_level(info, kLevelCritical, deci, "critical");
		else if (info->level == kLevelFull
			&& ((any && deci >= kThrottleDeci) || !trusted))
			set_level(info, kLevelThrottled, deci,
				trusted ? "throttle" : "throttle (sensor)");
		else if (trusted && deci < kResumeDeci && info->level != kLevelFull)
			set_level(info, info->level - 1, deci, "resume");
	}
	return B_OK;
}


static void
guard_start(thermal_info* info)
{
	for (int c = 0; c < 2; c++) {
		uint32 ctrl = rd(info->apmu, kCpuClkCtrl[c]);
		info->fullMux[c] = ctrl & kCpuMuxMask;
		if ((ctrl & kCpuFc) != 0)
			info->clocksBroken = true;
	}
	info->fullIsHi = info->fullMux[0] == kMuxHi || info->fullMux[1] == kMuxHi;
	if (info->clocksBroken) {
		LOG("WARNING: a cluster change request is pending at start: guard "
			"reads the temperature but does not change clocks\n");
	}

	info->guardWake = create_sem(0, "k1 thermal guard");
	info->guardThread = info->guardWake >= 0
		? spawn_kernel_thread(guard_thread, "k1 thermal guard",
			B_URGENT_DISPLAY_PRIORITY, info) : -1;
	if (info->guardThread < 0) {
		if (info->guardWake >= 0)
			delete_sem(info->guardWake);
		info->guardWake = -1;
		// no guard: do not leave the CPU boosted without protection
		MutexLocker locker(info->lock);
		set_level(info, kLevelThrottled, 0, "no guard thread: throttle");
		LOG("ERROR: no guard thread\n");
		return;
	}
	resume_thread(info->guardThread);
	LOG("CPU thermal guard on: cluster0 %s, cluster1 %s; >= %" B_PRId32
		" C -> 1228.8 MHz, >= %" B_PRId32 " C -> 614.4 MHz, back up below %"
		B_PRId32 " C; vdd_cpu unchanged\n", mux_name(info->fullMux[0]),
		mux_name(info->fullMux[1]), kThrottleDeci / 10, kCriticalDeci / 10,
		kResumeDeci / 10);
}


static void
guard_stop(thermal_info* info)
{
	if (info->guardThread < 0)
		return;
	info->guardQuit = true;
	release_sem(info->guardWake);
	status_t result;
	wait_for_thread(info->guardThread, &result);
	delete_sem(info->guardWake);
	info->guardThread = -1;
	info->guardWake = -1;
	// without the guard the CPU must not stay boosted
	MutexLocker locker(info->lock);
	if (info->level == kLevelFull)
		set_level(info, kLevelThrottled, info->lastDeci, "guard stopped");
}


// #pragma mark - device


static status_t
thermal_open(void* _info, const char* path, int openMode, void** _cookie)
{
	*_cookie = _info;
	return B_OK;
}


static status_t
thermal_close(void* cookie)
{
	return B_OK;
}


static status_t
thermal_free(void* cookie)
{
	return B_OK;
}


static status_t
thermal_control(void* cookie, uint32 op, void* buffer, size_t length)
{
	thermal_info* info = (thermal_info*)cookie;

	switch (op) {
		case drvOpGetThermalType:
		{
			int32 current = 0;
			cpu_temperature(info, &current);
			k1_thermal_type type;
			type.critical_temp = kCriticalTripDeci;
			type.current_temp = current > 0 ? current : 0;
			type.hot_temp = kThrottleDeci;
			if (!IS_USER_ADDRESS(buffer))
				memcpy(buffer, &type, sizeof(type));
			else if (user_memcpy(buffer, &type, sizeof(type)) != B_OK)
				return B_BAD_ADDRESS;
			return B_OK;
		}

		case B_GET_DEVICE_NAME:
		{
			static const char kName[] = "K1 CPU temperature";
			if (!IS_USER_ADDRESS(buffer))
				return strlcpy((char*)buffer, kName, length) < length
					? B_OK : B_NAME_TOO_LONG;
			return user_strlcpy((char*)buffer, kName, length) >= 0
				? B_OK : B_BAD_ADDRESS;
		}
	}

	return B_DEV_INVALID_IOCTL;
}


static status_t
thermal_read(void* cookie, off_t position, void* buffer, size_t* _length)
{
	thermal_info* info = (thermal_info*)cookie;
	if (position != 0) {
		*_length = 0;
		return B_OK;
	}

	static const char* const kNames[] = { "SoC", "top", "GPU", "cluster 0",
		"cluster 1" };
	char text[768];
	int32 current = 0;
	bool trusted = cpu_temperature(info, &current);
	char temp[16];
	format_deci(temp, sizeof(temp), current);
	int length = snprintf(text, sizeof(text),
		"  Critical Temperature: %" B_PRId32 ".0 C\n"
		"  Current Temperature: %s C%s\n",
		kCriticalTripDeci / 10, temp, trusted ? "" : " (sensor unreadable)");
	for (uint32 i = 0; i < kSensorCount && length < (int)sizeof(text); i++) {
		int32 deci;
		if (sensor_read(info, i, &deci)) {
			format_deci(temp, sizeof(temp), deci);
			length += snprintf(text + length, sizeof(text) - length,
				"  Sensor %" B_PRIu32 " (%s): %s C\n", i, kNames[i], temp);
		} else {
			length += snprintf(text + length, sizeof(text) - length,
				"  Sensor %" B_PRIu32 " (%s): unreadable\n", i, kNames[i]);
		}
	}
	if (length < (int)sizeof(text)) {
		static const char* const kLevels[] = { "full speed", "throttled",
			"CRITICAL" };
		length += snprintf(text + length, sizeof(text) - length,
			"  CPU thermal guard: %s (>= %" B_PRId32 " C: 1228.8 MHz, >= %"
			B_PRId32 " C: 614.4 MHz, back up below %" B_PRId32 " C)\n"
			"  CPU clock: cluster0 %s, cluster1 %s (%s), throttled %" B_PRId32
			" times since boot%s\n",
			info->guardThread >= 0 ? "on" : "OFF",
			kThrottleDeci / 10, kCriticalDeci / 10, kResumeDeci / 10,
			mux_name(rd(info->apmu, kCpuClkCtrl[0]) & kCpuMuxMask),
			mux_name(rd(info->apmu, kCpuClkCtrl[1]) & kCpuMuxMask),
			kLevels[info->level], info->throttleCount,
			info->clocksBroken ? ", CLOCK CHANGE FAILED" : "");
	}
	if (length > (int)sizeof(text) - 1)
		length = sizeof(text) - 1;

	size_t toCopy = min_c((size_t)length, *_length);
	if (user_memcpy(buffer, text, toCopy) != B_OK)
		return B_BAD_ADDRESS;
	*_length = toCopy;
	return B_OK;
}


static status_t
thermal_write(void* cookie, off_t position, const void* buffer,
	size_t* _length)
{
	*_length = 0;
	return B_NOT_ALLOWED;
}


static status_t
thermal_init_device(void* _cookie, void** _deviceCookie)
{
	*_deviceCookie = _cookie;
	return B_OK;
}


static void
thermal_uninit_device(void* cookie)
{
}


// #pragma mark - driver


static fdt_device_module_info*
get_fdt(device_node* node, fdt_device** _dev)
{
	fdt_device_module_info* module;
	if (sDeviceManager->get_driver(node, (driver_module_info**)&module,
			(void**)_dev) != B_OK) {
		return NULL;
	}
	return module;
}


static bool
has_compatible(fdt_device_module_info* module, fdt_device* dev,
	const char* const* compatibles)
{
	int length;
	const char* list = (const char*)module->get_prop(dev, "compatible",
		&length);
	if (list == NULL)
		return false;
	for (const char* it = list; it < list + length; it += strlen(it) + 1) {
		for (int i = 0; compatibles[i] != NULL; i++) {
			if (strcmp(it, compatibles[i]) == 0)
				return true;
		}
	}
	return false;
}


static float
thermal_supports_device(device_node* parent)
{
	const char* bus;
	if (sDeviceManager->get_attr_string(parent, B_DEVICE_BUS, &bus, false)
			!= B_OK || strcmp(bus, "fdt") != 0) {
		return 0.0f;
	}
	if (!riscv_soc_is_k1())
		return 0.0f;

	fdt_device* dev;
	fdt_device_module_info* module = get_fdt(parent, &dev);
	if (module == NULL)
		return 0.0f;
	int length;
	const char* status = (const char*)module->get_prop(dev, "status", &length);
	bool enabled = status == NULL || strcmp(status, "okay") == 0
		|| strcmp(status, "ok") == 0;
	if (has_compatible(module, dev, kSensorCompatibles))
		return 0.8f;	// sensor node, even if "disabled": we need it
	if (enabled && has_compatible(module, dev, kFallbackCompatibles))
		return 0.6f;
	return 0.0f;
}


static status_t
thermal_register_device(device_node* parent)
{
	device_attr attrs[] = {
		{ B_DEVICE_PRETTY_NAME, B_STRING_TYPE,
			{ .string = "K1 temperature sensor" }},
		// the CPU thermal guard runs while the driver is loaded
		{ B_DEVICE_FLAGS, B_UINT32_TYPE, { .ui32 = B_KEEP_DRIVER_LOADED }},
		{}
	};
	return sDeviceManager->register_node(parent, THERMAL_DRIVER_MODULE_NAME,
		attrs, NULL, NULL);
}


static status_t
thermal_init_driver(device_node* node, void** _cookie)
{
	// one sensor block, one guard (a DT could have the sensor node and the
	// clock controller node)
	if (atomic_test_and_set(&sAttached, 1, 0) != 0)
		return B_BUSY;

	thermal_info* info = new(std::nothrow) thermal_info;
	if (info == NULL) {
		atomic_set(&sAttached, 0);
		return B_NO_MEMORY;
	}
	memset((void*)info, 0, sizeof(*info));
	info->node = node;
	info->sensorArea = info->apmuArea = -1;
	info->guardThread = info->guardWake = -1;
	info->level = kLevelFull;
	mutex_init(&info->lock, "k1 thermal");

	volatile uint8* apbc = NULL;
	area_id apbcArea = map_physical_memory("k1 thermal apbc", kApbcPhys,
		B_PAGE_SIZE, B_ANY_KERNEL_ADDRESS,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, (void**)&apbc);
	info->sensorArea = map_physical_memory("k1 thermal sensor", kTsensorPhys,
		B_PAGE_SIZE, B_ANY_KERNEL_ADDRESS,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, (void**)&info->sensor);
	info->apmuArea = map_physical_memory("k1 thermal apmu", kApmuPagePhys,
		B_PAGE_SIZE, B_ANY_KERNEL_ADDRESS,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, (void**)&info->apmu);
	if (apbcArea < 0 || info->sensorArea < 0 || info->apmuArea < 0) {
		LOG("ERROR: could not map registers\n");
		if (apbcArea >= 0)
			delete_area(apbcArea);
		if (info->sensorArea >= 0)
			delete_area(info->sensorArea);
		if (info->apmuArea >= 0)
			delete_area(info->apmuArea);
		mutex_destroy(&info->lock);
		delete info;
		atomic_set(&sAttached, 0);
		return B_NO_MEMORY;
	}

	sensor_init(info, apbc);
	delete_area(apbcArea);

	// first conversions
	int32 deci = 0;
	bool trusted = false;
	for (int i = 0; i < 50 && !trusted; i++) {
		snooze(10000);
		trusted = cpu_temperature(info, &deci);
	}
	info->lastDeci = deci;
	char temp[16];
	format_deci(temp, sizeof(temp), deci);
	LOG("sensor at %#" B_PRIx64 ": CPU %s C%s (data %#" B_PRIx32 " %#"
		B_PRIx32 " %#" B_PRIx32 ")\n", (uint64)kTsensorPhys, temp,
		trusted ? "" : " UNREADABLE", rd(info->sensor, kData),
		rd(info->sensor, kData + 4), rd(info->sensor, kData + 8));

	guard_start(info);

	cpu_status state = disable_interrupts();
	acquire_spinlock(&sSensorLock);
	sSensor = info;
	release_spinlock(&sSensorLock);
	restore_interrupts(state);

	*_cookie = info;
	return B_OK;
}


static void
thermal_uninit_driver(void* _cookie)
{
	thermal_info* info = (thermal_info*)_cookie;
	cpu_status state = disable_interrupts();
	acquire_spinlock(&sSensorLock);
	if (sSensor == info)
		sSensor = NULL;
	release_spinlock(&sSensorLock);
	restore_interrupts(state);
	while (atomic_get(&sSensorReaders) > 0)
		snooze(1000);

	guard_stop(info);
	delete_area(info->sensorArea);
	delete_area(info->apmuArea);
	mutex_destroy(&info->lock);
	delete info;
	atomic_set(&sAttached, 0);
}


static status_t
thermal_register_child_devices(void* _cookie)
{
	thermal_info* info = (thermal_info*)_cookie;

	int pathId = sDeviceManager->create_id(THERMAL_PATHID_GENERATOR);
	if (pathId < 0)
		return pathId;

	char name[B_DEV_NAME_LENGTH];
	snprintf(name, sizeof(name), THERMAL_BASENAME, pathId);
	status_t status = sDeviceManager->publish_device(info->node, name,
		THERMAL_DEVICE_MODULE_NAME);
	if (status != B_OK)
		sDeviceManager->free_id(THERMAL_PATHID_GENERATOR, pathId);
	return status;
}


module_dependency module_dependencies[] = {
	{ B_DEVICE_MANAGER_MODULE_NAME, (module_info**)&sDeviceManager },
	{}
};


static struct device_module_info sThermalDevice = {
	{
		THERMAL_DEVICE_MODULE_NAME,
		0,
		NULL
	},

	thermal_init_device,
	thermal_uninit_device,
	NULL,	// remove

	thermal_open,
	thermal_close,
	thermal_free,
	thermal_read,
	thermal_write,
	NULL,	// io
	thermal_control,

	NULL,	// select
	NULL,	// deselect
};


static struct driver_module_info sThermalDriver = {
	{
		THERMAL_DRIVER_MODULE_NAME,
		0,
		NULL
	},

	thermal_supports_device,
	thermal_register_device,
	thermal_init_driver,
	thermal_uninit_driver,
	thermal_register_child_devices,
	NULL,	// rescan
	NULL,	// removed
};


// #pragma mark - temperature module


static status_t
temperature_read(int32* _deciCelsius)
{
	cpu_status state = disable_interrupts();
	acquire_spinlock(&sSensorLock);
	thermal_info* info = sSensor;
	if (info != NULL)
		atomic_add(&sSensorReaders, 1);
	release_spinlock(&sSensorLock);
	restore_interrupts(state);
	if (info == NULL)
		return B_DEV_NOT_READY;

	int32 deci;
	bool ok = cpu_temperature(info, &deci);
	atomic_add(&sSensorReaders, -1);
	if (!ok)
		return B_DEV_NOT_READY;
	*_deciCelsius = deci;
	return B_OK;
}


static status_t
temperature_std_ops(int32 op, ...)
{
	switch (op) {
		case B_MODULE_INIT:
		case B_MODULE_UNINIT:
			return B_OK;
	}
	return B_BAD_VALUE;
}


static k1_thermal_temperature_module_info sTemperatureModule = {
	{
		K1_THERMAL_TEMPERATURE_MODULE_NAME,
		0,
		temperature_std_ops
	},

	temperature_read
};


module_info* modules[] = {
	(module_info*)&sThermalDriver,
	(module_info*)&sThermalDevice,
	(module_info*)&sTemperatureModule,
	NULL
};
