/*
 * Copyright 2026, The RenkuOS authors.
 * Distributed under the terms of the MIT License.
 *
 * SPDX-License-Identifier: MIT
 *
 * Temperature sensor of the StarFive JH7110 ("starfive,jh7110-temp"),
 * published as /dev/power/jh7110_thermal/0 with the text and ioctl
 * interface of the pch_thermal driver.
 *
 * The sensor has a single register: reset (bit 0), power down (bit 1), run
 * (bit 2) and the 12 bit conversion result in bits 27-16. The power-up
 * sequence and the conversion formula (from the sensor's datasheet values)
 * were checked against Linux's drivers/hwmon/sfctemp.c.
 *
 * Beacon changes (MIT, 2026; marked "Beacon" below, see THIRD_PARTY.md):
 * - vendor device trees: the StarFive / Orange Pi U-Boot 2021.10 device
 *   trees the Beacon boards boot with have no "starfive,jh7110-temp" node
 *   and describe the clocks with the old "starfive,jh7110-clkgen" node.
 *   There the driver attaches to that clkgen node instead and uses the
 *   sensor's fixed address and hardware clock/reset indices (through
 *   jh7110_clock_reset, so under its lock).
 * - CPU thermal guard: Beacon's boot loader runs the cores at 1.5 GHz with
 *   no thermal limit (RenkuOS saw a Milk-V Mars hang at 75 C at 1.5 GHz).
 *   A thread reads the sensor once a second; at or above 70 C it halves
 *   the cpu_core divider (PLL0 and every other PLL0 clock untouched), below
 *   65 C it restores it. Settings file "jh7110_thermal": cpu_guard false,
 *   throttle_c <n>, resume_c <n>. Throttle events go to the syslog, at
 *   most one line a minute.
 * - the text read also reports the guard and the CPU clock.
 * - temperature module (JH7110_THERMAL_TEMPERATURE_MODULE_NAME,
 *   <jh7110_thermal.h>): other drivers read the temperature through it;
 *   powervr_jh7110 limits the GPU clock with it (2026-12-07).
 */


#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <KernelExport.h>
#include <bus/FDT.h>
#include <driver_settings.h>
#include <device_manager.h>
#include <fdt_clock_reset.h>
#include <jh7110_thermal.h>
#include <kernel.h>
#include <lock.h>
#include <util/AutoLock.h>


#define THERMAL_DRIVER_MODULE_NAME	"drivers/power/jh7110_thermal/driver_v1"
#define THERMAL_DEVICE_MODULE_NAME	"drivers/power/jh7110_thermal/device_v1"
#define THERMAL_PATHID_GENERATOR	"jh7110_thermal/path_id"
#define THERMAL_BASENAME			"power/jh7110_thermal/%d"
#define THERMAL_SETTINGS			"jh7110_thermal"

#define INFO(x...)	dprintf("jh7110_thermal: " x)
#define ERROR(x...)	dprintf("jh7110_thermal: " x)


// the register
#define SFCTEMP_RSTN			(1u << 0)
#define SFCTEMP_PD				(1u << 1)
#define SFCTEMP_RUN				(1u << 2)
#define SFCTEMP_DOUT_SHIFT		16
#define SFCTEMP_DOUT_MASK		0xfffu

// millidegrees Celsius = dout * Y / Z - K
#define SFCTEMP_Y1000			237500
#define SFCTEMP_Z				4094
#define SFCTEMP_K1000			81100

// the junction temperature limit of the JH7110 (TRM: 125 C)
#define CRITICAL_TEMP_DECI		1250

// Beacon: vendor device tree fallback (hardware indices, as in the mainline
// dt-bindings starfive,jh7110-crg.h: SYS CRG clock 129/130, resets 123/124)
#define VENDOR_CLKGEN_COMPATIBLE	"starfive,jh7110-clkgen"
#define SFCTEMP_PHYS				0x120e0000
#define SYSCLK_CPU_CORE				1
#define SYSCLK_TEMP_APB				129
#define SYSCLK_TEMP_CORE			130
#define SYSRST_TEMP_APB				123
#define SYSRST_TEMP_CORE			124

// Beacon: CPU thermal guard defaults (tenths of a degree Celsius)
#define GUARD_THROTTLE_DECI			700
#define GUARD_RESUME_DECI			650
#define GUARD_INTERVAL				1000000		// 1 s
#define GUARD_LOG_INTERVAL			60000000	// at most a line a minute


// same layout and opcode as pch_thermal and acpi_thermal
enum {
	drvOpGetThermalType = B_DEVICE_OP_CODES_END + 10001,
};

struct jh7110_thermal_type {
	uint32 critical_temp;	// in 1/10 C
	uint32 current_temp;
	uint32 hot_temp;
};


static const char* const kCompatible = "starfive,jh7110-temp";


struct thermal_info {
	device_node*		node;
	area_id				area;
	volatile uint32*	reg;
	mutex				lock;

	// Beacon: CPU thermal guard
	fdt_clock_reset_module_info* clocks;	// held while the guard runs
	thread_id			guardThread;
	sem_id				guardWake;
	volatile bool		guardQuit;
	volatile bool		throttled;
	int32				throttleDeci;
	int32				resumeDeci;
	int64				fullRate;		// cpu_core in Hz as the loader left it
	int64				throttledRate;
	int32				throttleCount;
	int32				unloggedEvents;
	bigtime_t			lastLog;
};


static device_manager_info* sDeviceManager;

// Beacon: the sensor the temperature module reads (the first one)
static thermal_info* sSensor = NULL;
static spinlock sSensorLock = B_SPINLOCK_INITIALIZER;
static int32 sSensorReaders = 0;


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


/*!	Temperature in tenths of a degree Celsius, may be negative.
*/
static int32
thermal_read_deci(thermal_info* info)
{
	MutexLocker locker(info->lock);
	uint32 dout = (*info->reg >> SFCTEMP_DOUT_SHIFT) & SFCTEMP_DOUT_MASK;
	int64 milli = (int64)dout * SFCTEMP_Y1000 / SFCTEMP_Z - SFCTEMP_K1000;
	return (int32)(milli / 100);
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
			int32 current = thermal_read_deci(info);
			jh7110_thermal_type type;
			type.critical_temp = CRITICAL_TEMP_DECI;
			type.current_temp = current > 0 ? current : 0;
			type.hot_temp = 0;
			if (!IS_USER_ADDRESS(buffer))
				memcpy(buffer, &type, sizeof(type));
			else if (user_memcpy(buffer, &type, sizeof(type)) != B_OK)
				return B_BAD_ADDRESS;
			return B_OK;
		}

		case B_GET_DEVICE_NAME:
		{
			static const char kName[] = "JH7110 SoC temperature";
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

	int32 current = thermal_read_deci(info);
	int32 whole = current / 10;
	int32 tenths = current % 10;
	if (tenths < 0)
		tenths = -tenths;

	char text[512];
	int length = snprintf(text, sizeof(text),
		"  Critical Temperature: %d.%d C\n"
		"  Current Temperature: %s%" B_PRId32 ".%" B_PRId32 " C\n",
		CRITICAL_TEMP_DECI / 10, CRITICAL_TEMP_DECI % 10,
		current < 0 && whole == 0 ? "-" : "", whole, tenths);

	// Beacon: the CPU thermal guard
	if (length > 0 && length < (int)sizeof(text)) {
		if (info->guardThread >= 0) {
			length += snprintf(text + length, sizeof(text) - length,
				"  CPU thermal guard: on (above %" B_PRId32 ".%" B_PRId32
				" C: %" B_PRId64 " MHz, back below %" B_PRId32 ".%" B_PRId32
				" C)\n"
				"  CPU clock: %" B_PRId64 " MHz (%s), throttled %" B_PRId32
				" times since boot\n",
				info->throttleDeci / 10, info->throttleDeci % 10,
				info->throttledRate / 1000000,
				info->resumeDeci / 10, info->resumeDeci % 10,
				(info->throttled ? info->throttledRate : info->fullRate)
					/ 1000000,
				info->throttled ? "throttled" : "full speed",
				info->throttleCount);
		} else {
			length += snprintf(text + length, sizeof(text) - length,
				"  CPU thermal guard: off\n");
		}
		if (length > (int)sizeof(text) - 1)
			length = sizeof(text) - 1;
	}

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


static float
thermal_supports_device(device_node* parent)
{
	const char* bus;
	if (sDeviceManager->get_attr_string(parent, B_DEVICE_BUS, &bus, false)
			!= B_OK || strcmp(bus, "fdt") != 0) {
		return 0.0f;
	}

	const char* compatible;
	if (sDeviceManager->get_attr_string(parent, "fdt/compatible", &compatible,
			false) != B_OK) {
		return 0.0f;
	}
	// Beacon: the vendor device trees have no sensor node; attach to their
	// clock generator node (only these device trees have one) instead
	bool vendor = strcmp(compatible, VENDOR_CLKGEN_COMPATIBLE) == 0;
	if (!vendor && strcmp(compatible, kCompatible) != 0)
		return 0.0f;

	fdt_device* dev;
	fdt_device_module_info* module = get_fdt(parent, &dev);
	if (module == NULL)
		return 0.0f;
	int length;
	const char* status = (const char*)module->get_prop(dev, "status", &length);
	if (status != NULL && strcmp(status, "okay") != 0
		&& strcmp(status, "ok") != 0) {
		return 0.0f;
	}
	return vendor ? 0.6f : 0.8f;
}


static status_t
thermal_register_device(device_node* parent)
{
	device_attr attrs[] = {
		{ B_DEVICE_PRETTY_NAME, B_STRING_TYPE,
			{ .string = "JH7110 temperature sensor" }},
		// Beacon: the CPU thermal guard runs while the driver is loaded
		{ B_DEVICE_FLAGS, B_UINT32_TYPE, { .ui32 = B_KEEP_DRIVER_LOADED }},
		{}
	};
	return sDeviceManager->register_node(parent, THERMAL_DRIVER_MODULE_NAME,
		attrs, NULL, NULL);
}


/*!	Clocks on and resets released through the clock/reset driver, as Linux
	does: resets asserted, clocks enabled, resets released.
*/
static status_t
thermal_enable(device_node* fdtNode, bool vendor)
{
	fdt_clock_reset_module_info* clocks;
	if (get_module(JH7110_CLOCK_RESET_MODULE_NAME, (module_info**)&clocks)
			!= B_OK) {
		ERROR("no clock/reset driver\n");
		return B_NOT_SUPPORTED;
	}

	static const char* const kNames[] = { "sense", "bus" };
	fdt_clock clockHandles[2];
	fdt_reset resetHandles[2];
	status_t status = B_OK;
	if (vendor) {
		// Beacon: the vendor device tree's clkgen node cannot be resolved
		// by the clock/reset driver; use the hardware indices
		clockHandles[0] = JH7110_CLOCK_RESET_HANDLE(
			JH7110_CLOCK_RESET_CONTROLLER_SYS, SYSCLK_TEMP_CORE);
		clockHandles[1] = JH7110_CLOCK_RESET_HANDLE(
			JH7110_CLOCK_RESET_CONTROLLER_SYS, SYSCLK_TEMP_APB);
		resetHandles[0] = JH7110_CLOCK_RESET_HANDLE(
			JH7110_CLOCK_RESET_CONTROLLER_SYS, SYSRST_TEMP_CORE);
		resetHandles[1] = JH7110_CLOCK_RESET_HANDLE(
			JH7110_CLOCK_RESET_CONTROLLER_SYS, SYSRST_TEMP_APB);
	}
	for (int i = 0; i < 2 && status == B_OK && !vendor; i++) {
		status = clocks->get_clock(fdtNode, kNames[i], 0, &clockHandles[i]);
		if (status == B_OK)
			status = clocks->get_reset(fdtNode, kNames[i], 0, &resetHandles[i]);
		if (status != B_OK)
			ERROR("%s clock or reset not found\n", kNames[i]);
	}

	if (status == B_OK) {
		for (int i = 0; i < 2; i++)
			clocks->set_reset(resetHandles[i], true);
		for (int i = 0; i < 2 && status == B_OK; i++)
			status = clocks->enable_clock(clockHandles[i], true);
		if (status == B_OK) {
			for (int i = 0; i < 2; i++)
				clocks->set_reset(resetHandles[i], false);
			INFO("sense clock %" B_PRId64 " Hz\n",
				clocks->get_clock_rate(clockHandles[0]));
		} else
			ERROR("could not enable the clocks\n");
	}

	put_module(JH7110_CLOCK_RESET_MODULE_NAME);
	return status;
}


// #pragma mark - Beacon: CPU thermal guard


static int32 sGuardRunning = 0;
	// one guard, even if a device tree had two sensor nodes

static void
guard_log(thermal_info* info, const char* what, int32 deci, int64 rate)
{
	bigtime_t now = system_time();
	if (info->lastLog != 0 && now - info->lastLog < GUARD_LOG_INTERVAL) {
		info->unloggedEvents++;
		return;
	}
	INFO("%s at %" B_PRId32 ".%" B_PRId32 " C: CPU %" B_PRId64 " MHz (%"
		B_PRId32 " throttles since boot, %" B_PRId32 " events not logged)\n",
		what, deci / 10, deci % 10 < 0 ? -(deci % 10) : deci % 10,
		rate / 1000000, info->throttleCount, info->unloggedEvents);
	info->unloggedEvents = 0;
	info->lastLog = now;
}


static status_t
guard_thread(void* _info)
{
	thermal_info* info = (thermal_info*)_info;
	const fdt_clock cpuCore = JH7110_CLOCK_RESET_HANDLE(
		JH7110_CLOCK_RESET_CONTROLLER_SYS, SYSCLK_CPU_CORE);

	while (!info->guardQuit) {
		acquire_sem_etc(info->guardWake, 1, B_RELATIVE_TIMEOUT,
			GUARD_INTERVAL);
		if (info->guardQuit)
			break;

		int32 deci = thermal_read_deci(info);
		if (!info->throttled && deci >= info->throttleDeci) {
			// divider only: cpu_core = cpu_root / 2 (cpu_bus follows, as
			// with Linux's cpufreq), PLL0 and its other children unchanged
			int64 rate = info->clocks->set_clock_rate(cpuCore,
				info->throttledRate);
			if (rate > 0) {
				info->throttled = true;
				atomic_add(&info->throttleCount, 1);
				guard_log(info, "throttle", deci, rate);
			}
		} else if (info->throttled && deci < info->resumeDeci) {
			int64 rate = info->clocks->set_clock_rate(cpuCore,
				info->fullRate);
			if (rate > 0) {
				info->throttled = false;
				guard_log(info, "resume", deci, rate);
			}
		}
	}
	return B_OK;
}


static void
guard_start(thermal_info* info)
{
	bool enabled = true;
	int32 throttle = GUARD_THROTTLE_DECI;
	int32 resume = GUARD_RESUME_DECI;
	void* settings = load_driver_settings(THERMAL_SETTINGS);
	if (settings != NULL) {
		enabled = get_driver_boolean_parameter(settings, "cpu_guard", true,
			true);
		const char* value = get_driver_parameter(settings, "throttle_c", NULL,
			NULL);
		if (value != NULL)
			throttle = strtol(value, NULL, 10) * 10;
		value = get_driver_parameter(settings, "resume_c", NULL, NULL);
		if (value != NULL)
			resume = strtol(value, NULL, 10) * 10;
		unload_driver_settings(settings);
	}
	if (throttle < 500 || throttle > 1000 || resume < 400
		|| resume >= throttle) {
		ERROR("guard: throttle_c/resume_c out of range, using 70/65\n");
		throttle = GUARD_THROTTLE_DECI;
		resume = GUARD_RESUME_DECI;
	}
	if (!enabled) {
		INFO("CPU thermal guard off (settings: cpu_guard false)\n");
		return;
	}
	if (atomic_test_and_set(&sGuardRunning, 1, 0) != 0)
		return;

	if (get_module(JH7110_CLOCK_RESET_MODULE_NAME,
			(module_info**)&info->clocks) != B_OK) {
		info->clocks = NULL;
		ERROR("guard: no clock/reset driver, CPU thermal guard off\n");
		atomic_set(&sGuardRunning, 0);
		return;
	}
	const fdt_clock cpuCore = JH7110_CLOCK_RESET_HANDLE(
		JH7110_CLOCK_RESET_CONTROLLER_SYS, SYSCLK_CPU_CORE);
	info->fullRate = info->clocks->get_clock_rate(cpuCore);
	info->throttledRate = info->fullRate / 2;
	info->throttleDeci = throttle;
	info->resumeDeci = resume;
	if (info->fullRate < 200000000) {
		ERROR("guard: cpu_core rate %" B_PRId64 " Hz unexpected, CPU thermal "
			"guard off\n", info->fullRate);
		put_module(JH7110_CLOCK_RESET_MODULE_NAME);
		info->clocks = NULL;
		atomic_set(&sGuardRunning, 0);
		return;
	}

	info->guardWake = create_sem(0, "jh7110 thermal guard");
	info->guardThread = info->guardWake >= 0
		? spawn_kernel_thread(guard_thread, "jh7110 thermal guard",
			B_LOW_PRIORITY, info) : -1;
	if (info->guardThread < 0) {
		if (info->guardWake >= 0)
			delete_sem(info->guardWake);
		info->guardWake = -1;
		put_module(JH7110_CLOCK_RESET_MODULE_NAME);
		info->clocks = NULL;
		atomic_set(&sGuardRunning, 0);
		return;
	}
	resume_thread(info->guardThread);
	INFO("CPU thermal guard on: cpu_core %" B_PRId64 " MHz, at or above %"
		B_PRId32 " C -> %" B_PRId64 " MHz, back below %" B_PRId32 " C\n",
		info->fullRate / 1000000, throttle / 10,
		info->throttledRate / 1000000, resume / 10);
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
	if (info->throttled) {
		info->clocks->set_clock_rate(JH7110_CLOCK_RESET_HANDLE(
			JH7110_CLOCK_RESET_CONTROLLER_SYS, SYSCLK_CPU_CORE),
			info->fullRate);
		info->throttled = false;
	}
	put_module(JH7110_CLOCK_RESET_MODULE_NAME);
	info->clocks = NULL;
	atomic_set(&sGuardRunning, 0);
}


// #pragma mark - driver init


static status_t
thermal_init_driver(device_node* node, void** _cookie)
{
	thermal_info* info = new(std::nothrow) thermal_info;
	if (info == NULL)
		return B_NO_MEMORY;
	info->node = node;
	info->area = -1;
	mutex_init(&info->lock, "jh7110 thermal");
	// Beacon: guard state
	info->clocks = NULL;
	info->guardThread = -1;
	info->guardWake = -1;
	info->guardQuit = false;
	info->throttled = false;
	info->throttleDeci = GUARD_THROTTLE_DECI;
	info->resumeDeci = GUARD_RESUME_DECI;
	info->fullRate = 0;
	info->throttledRate = 0;
	info->throttleCount = 0;
	info->unloggedEvents = 0;
	info->lastLog = 0;

	device_node* fdtNode = sDeviceManager->get_parent_node(node);
	fdt_device* dev;
	fdt_device_module_info* module = get_fdt(fdtNode, &dev);
	uint64 regs, regsLength;
	status_t status = B_BAD_DATA;
	// Beacon: vendor device tree (clkgen node): fixed sensor address
	const char* compatible = NULL;
	bool vendor = sDeviceManager->get_attr_string(fdtNode, "fdt/compatible",
			&compatible, false) == B_OK
		&& strcmp(compatible, VENDOR_CLKGEN_COMPATIBLE) == 0;
	if (vendor) {
		regs = SFCTEMP_PHYS;
		status = thermal_enable(fdtNode, true);
	} else if (module != NULL && module->get_reg(dev, 0, &regs, &regsLength))
		status = thermal_enable(fdtNode, false);
	sDeviceManager->put_node(fdtNode);
	if (status != B_OK) {
		mutex_destroy(&info->lock);
		delete info;
		return status;
	}

	info->area = map_physical_memory("jh7110 thermal", regs, B_PAGE_SIZE,
		B_ANY_KERNEL_ADDRESS, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA,
		(void**)&info->reg);
	if (info->area < 0) {
		status = info->area;
		mutex_destroy(&info->lock);
		delete info;
		return status;
	}

	// power up, release the sensor reset, then convert continuously
	*info->reg = SFCTEMP_PD;
	spin(1);
	*info->reg = 0;
	spin(100);
	*info->reg = SFCTEMP_RSTN;
	spin(1);
	*info->reg = SFCTEMP_RSTN | SFCTEMP_RUN;
	snooze(10000);

	INFO("at %#" B_PRIx64 ", %" B_PRId32 " deci-C%s\n", regs,
		thermal_read_deci(info), vendor ? " (vendor device tree)" : "");

	guard_start(info);

	// Beacon: the temperature module reads this sensor
	cpu_status state = disable_interrupts();
	acquire_spinlock(&sSensorLock);
	if (sSensor == NULL)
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
	// Beacon: no more temperature module reads of this sensor
	cpu_status state = disable_interrupts();
	acquire_spinlock(&sSensorLock);
	if (sSensor == info)
		sSensor = NULL;
	release_spinlock(&sSensorLock);
	restore_interrupts(state);
	while (atomic_get(&sSensorReaders) > 0)
		snooze(1000);

	guard_stop(info);
	*info->reg = SFCTEMP_PD;
	delete_area(info->area);
	mutex_destroy(&info->lock);
	delete info;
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


// #pragma mark - Beacon: temperature module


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

	*_deciCelsius = thermal_read_deci(info);
	atomic_add(&sSensorReaders, -1);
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


static jh7110_thermal_temperature_module_info sTemperatureModule = {
	{
		JH7110_THERMAL_TEMPERATURE_MODULE_NAME,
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
