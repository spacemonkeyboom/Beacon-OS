/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright 2026, The Beacon Project.
 *
 * Device manager glue for the SpacemiT K1 SDHCI host driver: binds to the
 * K1 SD slot's FDT node, reads the device tree, and exports the
 * mmc_bus_interface that Haiku's MMC bus manager (bus_managers/mmc)
 * drives. The FDT attach pattern follows Beacon's dw_mmc driver.
 *
 * This file contains no third-party code, but it includes the GPL-2.0-only
 * SdhciK1.h, so the linked add-on is GPL-2.0-only.
 */


#include "SdhciK1.h"
#include "K1Board.h"

#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <bus/FDT.h>
#include <arch/riscv64/beacon_k1_board.h>
#include <driver_settings.h>


// Beacon M9: bring-up traces only with "verbose on" in
// ~/config/settings/kernel/drivers/sdhci_k1; K1_SUMMARY lines always.
extern "C" bool sdhci_k1_verbose(void);
#define K1_SUMMARY(x...)	dprintf("K1: sdhci: " x)
#define K1_INFO(x...)	do { if (sdhci_k1_verbose()) dprintf("K1: sdhci: " x); } while (false)
#define ERROR(x...)		dprintf("sdhci_k1: ERROR: " x)


device_manager_info* gDeviceManager;


extern "C" bool
sdhci_k1_verbose(void)
{
	static int32 sVerbose = -1;
	if (sVerbose < 0) {
		void* handle = load_driver_settings("sdhci_k1");
		sVerbose = 0;
		if (handle != NULL) {
			sVerbose = get_driver_boolean_parameter(handle, "verbose", false,
				true) ? 1 : 0;
			unload_driver_settings(handle);
		}
	}
	return sVerbose == 1;
}


/*!	Beacon (2026-12-11): bring-up traces of the SDIO (Wi-Fi) host only.
	Setting "k1_sdio_verbose on|off" in the same file; default on on the
	Milk-V Jupiter (RTL8852BS bring-up, the pad / 1.8 V / power-sequence
	lines are needed from a fresh card) and on the Orange Pi RV2 (AP6256
	CMD5 regression under spacemit's U-Boot, 12-11), off elsewhere.
*/
extern "C" bool
sdhci_k1_sdio_verbose(void)
{
	static int32 sVerbose = -1;
	if (sVerbose < 0) {
		uint32 board = beacon_k1_board();
		bool verbose = board == kBeaconK1BoardMilkvJupiter
			|| board == kBeaconK1BoardOrangePiRv2;
		void* handle = load_driver_settings("sdhci_k1");
		if (handle != NULL) {
			verbose = get_driver_boolean_parameter(handle, "k1_sdio_verbose",
				verbose, true);
			unload_driver_settings(handle);
		}
		sVerbose = verbose ? 1 : 0;
	}
	return sVerbose == 1;
}


// Compatibles of the K1 SDHCI: vendor U-Boot DT on the Orange Pi RV2
// ("ky,x1-sdhci"), vendor U-Boot/Linux 6.1 DT on the Milk-V Jupiter
// ("spacemit,k1-x-sdhci"), mainline Linux ("spacemit,k1-sdhci"). All are
// K1-only, so JH7110 boards never bind this driver.
static const char* const kCompatibles[] = {
	"ky,x1-sdhci",
	"spacemit,k1-x-sdhci",
	"spacemit,k1-sdhci",
	NULL
};

// U-Boot clk-src-freq of the RV2/Jupiter SD slot, used if the DT and the
// APMU say nothing usable.
static const uint32 kDefaultBaseHz = 204800000;

// Beacon M3: SDIO card interrupt poll period (settings k1_sdio_poll_us).
static const uint32 kDefaultSdioPollUs = 1000;


// #pragma mark - device tree helpers


static bool
get_fdt(device_node* fdtNode, fdt_device_module_info*& module,
	fdt_device*& device)
{
	return gDeviceManager->get_driver(fdtNode, (driver_module_info**)&module,
		(void**)&device) == B_OK;
}


static bool
read_u32(fdt_device_module_info* module, fdt_device* device, const char* name,
	uint32& value)
{
	int length = 0;
	const void* prop = module->get_prop(device, name, &length);
	if (prop == NULL || length < 4)
		return false;
	const uint8* bytes = (const uint8*)prop;
	value = ((uint32)bytes[0] << 24) | ((uint32)bytes[1] << 16)
		| ((uint32)bytes[2] << 8) | bytes[3];
	return true;
}


static bool
has_prop(fdt_device_module_info* module, fdt_device* device, const char* name)
{
	int length = 0;
	return module->get_prop(device, name, &length) != NULL;
}


static bool
has_compatible(fdt_device_module_info* module, fdt_device* device,
	const char* compatible)
{
	int length = 0;
	const char* list = (const char*)module->get_prop(device, "compatible",
		&length);
	if (list == NULL)
		return false;
	for (const char* it = list; it < list + length; it += strlen(it) + 1) {
		if (strcmp(it, compatible) == 0)
			return true;
	}
	return false;
}


static bool
is_emmc_node(fdt_device_module_info* module, fdt_device* device)
{
	uint32 width = 0;
	return has_prop(module, device, "non-removable")
		|| has_prop(module, device, "mmc-hs400-1_8v")
		|| has_prop(module, device, "mmc-hs200-1_8v")
		|| (read_u32(module, device, "bus-width", width) && width == 8);
}


// #pragma mark - SDIO slot detection (Beacon M3)


static bool
string_contains(const char* list, int length, const char* text)
{
	if (list == NULL || length <= 0)
		return false;
	size_t textLength = strlen(text);
	for (int i = 0; i + (int)textLength <= length; i++) {
		if (memcmp(list + i, text, textLength) == 0)
			return true;
	}
	return false;
}


/*!	Beacon M9: the board whose Wi-Fi slot facts we know (Orange Pi RV2,
	Milk-V Jupiter), from the kernel's K1 board identification
	(arch/riscv64/beacon_k1_board.h). kBeaconK1BoardUnknown elsewhere.
*/
static uint32
wifi_board(device_node* /*node*/)
{
	uint32 board = beacon_k1_board();
	if (board == kBeaconK1BoardOrangePiRv2
		|| board == kBeaconK1BoardMilkvJupiter)
		return board;
	return kBeaconK1BoardUnknown;
}


/*!	(0.6 tree, kept for reference; replaced by wifi_board() in M9.)
	True if the FDT root is an Orange Pi RV2: mainline compatible
	"xunlong,orangepi-rv2", or the vendor U-Boot DT (root "ky,x1", model
	"ky x1 orangepi-rv2 board").
*/
static bool __attribute__((unused))
root_is_rv2(device_node* node)
{
	device_node* root = NULL;
	device_node* current = gDeviceManager->get_parent_node(node);
	while (current != NULL) {
		const char* bus;
		if (gDeviceManager->get_attr_string(current, B_DEVICE_BUS, &bus,
				false) != B_OK || strcmp(bus, "fdt") != 0) {
			break;
		}
		if (root != NULL)
			gDeviceManager->put_node(root);
		root = current;
		current = gDeviceManager->get_parent_node(current);
	}
	if (current != NULL)
		gDeviceManager->put_node(current);
	if (root == NULL)
		return false;

	bool rv2 = false;
	fdt_device_module_info* module;
	fdt_device* device;
	if (get_fdt(root, module, device)) {
		int length = 0;
		const char* model = (const char*)module->get_prop(device, "model",
			&length);
		rv2 = has_compatible(module, device, "xunlong,orangepi-rv2")
			|| (has_compatible(module, device, "ky,x1")
				&& string_contains(model, length, "orangepi-rv2"));
	}
	gDeviceManager->put_node(root);
	return rv2;
}


static bool
sdio_disabled_by_settings()
{
	bool disabled = false;
	void* handle = load_driver_settings("sdhci_k1");
	if (handle != NULL) {
		disabled = !get_driver_boolean_parameter(handle, "k1_sdio", true,
			true);
		unload_driver_settings(handle);
	}
	return disabled;
}


/*!	The Wi-Fi slot of a board we know: sdhci1 at 0xd4280800 (disabled in
	both vendor U-Boot DTs) on the Orange Pi RV2 and the Milk-V Jupiter.
	On an unknown K1 board sdhci1 is only used if its DT node is enabled and
	says no-sd/no-mmc, and then without any board pins (no power sequence).
*/
static bool
is_rv2_wifi_node(device_node* node, fdt_device_module_info* module,
	fdt_device* device)
{
	uint64 base = 0;
	uint64 size = 0;
	if (!module->get_reg(device, 0, &base, &size) || base != kK1Sdh1Base)
		return false;
	return wifi_board(node) != kBeaconK1BoardUnknown;
}


/*!	An SDIO-only slot: an enabled node that says no-sd and no-mmc (Linux
	DTs of the Wi-Fi slot), or the RV2's sdhci1 whatever its status.
*/
static bool
is_sdio_node(device_node* node, fdt_device_module_info* module,
	fdt_device* device, bool* _rv2 = NULL)
{
	if (_rv2 != NULL)
		*_rv2 = false;
	if (is_rv2_wifi_node(node, module, device)) {
		if (_rv2 != NULL)
			*_rv2 = true;
		return true;
	}
	int length = 0;
	const char* okay = (const char*)module->get_prop(device, "status",
		&length);
	if (okay != NULL && strcmp(okay, "okay") != 0 && strcmp(okay, "ok") != 0)
		return false;
	return has_prop(module, device, "no-sd") && has_prop(module, device,
		"no-mmc");
}


static bool
matches_k1_sdhci(device_node* parent, fdt_device_module_info*& module,
	fdt_device*& device)
{
	const char* bus;
	if (gDeviceManager->get_attr_string(parent, B_DEVICE_BUS, &bus, false)
			!= B_OK || strcmp(bus, "fdt") != 0) {
		return false;
	}
	if (!get_fdt(parent, module, device))
		return false;
	for (int i = 0; kCompatibles[i] != NULL; i++) {
		if (has_compatible(module, device, kCompatibles[i]))
			return true;
	}
	return false;
}


// #pragma mark - K1 clock (diagnostics + base clock)


/*!	Decodes the APMU SDHx_CLK_RES_CTRL register U-Boot left behind (Linux
	ccu-k1.c sdh0/1/2_clk: div bits 10:8, rate = parent / (div + 1), mux
	bits 7:5, gate bit 4). Only the fixed PLL1 taps are decoded; PLL2
	parents give 0 (unknown).
*/
static uint32
k1_sdh_clock_hz(phys_addr_t base, uint32& raw)
{
	uint32 offset;
	switch (base) {
		case kK1Sdh0Base: offset = kK1ApmuSdh0ClkResCtrl; break;
		case kK1Sdh1Base: offset = kK1ApmuSdh1ClkResCtrl; break;
		case kK1Sdh2Base: offset = kK1ApmuSdh2ClkResCtrl; break;
		default: raw = 0; return 0;
	}

	void* apmu = NULL;
	area_id area = map_physical_memory("k1 apmu (sdhci)", kK1ApmuBase,
		kK1ApmuSize, B_ANY_KERNEL_ADDRESS, B_KERNEL_READ_AREA, &apmu);
	if (area < 0) {
		raw = 0;
		return 0;
	}
	raw = *(volatile uint32*)((uint8*)apmu + offset);
	delete_area(area);

	if ((raw & kK1SdhClkGate) == 0)
		return 0;

	// sdh01_parents / sdh2_parents, PLL1 = 2457.6 MHz.
	static const uint32 kSdh01[] = { 409600000, 614400000, 0, 0, 223418182,
		189046154, 106852174, 0 };
	static const uint32 kSdh2[] = { 409600000, 614400000, 0, 819200000,
		223418182, 189046154, 106852174, 0 };
	uint32 mux = (raw >> 5) & 0x7;
	uint32 div = ((raw >> 8) & 0x7) + 1;
	uint32 parent = base == kK1Sdh2Base ? kSdh2[mux] : kSdh01[mux];
	return parent / div;
}


// #pragma mark - driver hooks


static float
sdhci_k1_supports_device(device_node* parent)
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

	bool match = false;
	for (int i = 0; kCompatibles[i] != NULL && !match; i++)
		match = has_compatible(module, device, kCompatibles[i]);
	if (!match)
		return 0.0f;

	int length = 0;
	const char* okay = (const char*)module->get_prop(device, "status",
		&length);
	if (okay != NULL && strcmp(okay, "okay") != 0 && strcmp(okay, "ok") != 0)
		return 0.0f;

	// Beacon M3: SDIO slots belong to the sdio_v1 module of this add-on.
	if (is_sdio_node(parent, module, device))
		return 0.0f;

	// M1: SD card slot only. The eMMC (sdhci2, 8-bit, 1.8 V HS400) needs
	// signal-voltage handling we do not do yet. Opt in with "k1_emmc on" in
	// the settings file. (Wi-Fi SDIO, sdhci1: the sdio_v1 module, M3.)
	if (is_emmc_node(module, device)) {
		bool emmc = false;
		void* handle = load_driver_settings("sdhci_k1");
		if (handle != NULL) {
			emmc = get_driver_boolean_parameter(handle, "k1_emmc", false,
				true);
			unload_driver_settings(handle);
		}
		uint64 base = 0, size = 0;
		module->get_reg(device, 0, &base, &size);
		if (!emmc) {
			K1_INFO("mmc@%" B_PRIx64 ": eMMC slot skipped (M1 = SD slot "
				"only)\n", base);
			return 0.0f;
		}
	}

	return 0.8f;
}


static status_t
sdhci_k1_register_device(device_node* parent)
{
	device_attr attrs[] = {
		{ B_DEVICE_PRETTY_NAME, B_STRING_TYPE,
			{ .string = "SpacemiT K1 SD host controller" }},
		{ B_DEVICE_FIXED_CHILD, B_STRING_TYPE,
			{ .string = MMC_BUS_MODULE_NAME }},
		{ B_DEVICE_BUS, B_STRING_TYPE, { .string = "mmc" }},

		// Restrictions for the DMAResource of mmc_disk. PIO copies through
		// a bounce buffer, so any physical address and alignment works (no
		// 2 GiB DMA limit, no cache maintenance). Cap one operation at
		// 256 KiB to bound the time the bus is held.
		{ B_DMA_MAX_TRANSFER_BLOCKS, B_UINT32_TYPE, { .ui32 = 512 }},
		{ B_DMA_MAX_SEGMENT_COUNT, B_UINT32_TYPE, { .ui32 = 64 }},
		{}
	};

	return gDeviceManager->register_node(parent, SDHCI_K1_DRIVER_MODULE_NAME,
		attrs, NULL, NULL);
}


static status_t
read_config(device_node* fdtNode, SdhciK1Config& config, bool sdio)
{
	fdt_device_module_info* module;
	fdt_device* device;
	if (!get_fdt(fdtNode, module, device))
		return B_ERROR;

	memset(&config, 0, sizeof(config));

	uint64 base = 0;
	uint64 size = 0;
	if (!module->get_reg(device, 0, &base, &size) || size == 0) {
		ERROR("no reg property\n");
		return B_BAD_VALUE;
	}
	config.physBase = base;
	// The vendor registers go up to 0x178; the DT says 0x200.
	config.physSize = size < 0x200 ? 0x200 : size;
	snprintf(config.name, sizeof(config.name), "mmc@%" B_PRIx64, base);

	config.busWidth = 4;
	uint32 value = 0;
	if (read_u32(module, device, "bus-width", value)
		&& (value == 1 || value == 4 || value == 8)) {
		config.busWidth = value;
	}
	if (read_u32(module, device, "max-frequency", value))
		config.maxHz = value;
	config.nonRemovable = has_prop(module, device, "non-removable");
	config.sdSlot = !is_emmc_node(module, device);
	config.regOnGpio = -1;
	config.regOnPadValue = kRv2RegOnPadValue;
	config.wifiPowerGpio = -1;
	config.hostWakeGpio = -1;
	config.boardName = beacon_k1_board_name();

	bool rv2Wifi = false;
	if (sdio && is_sdio_node(fdtNode, module, device, &rv2Wifi)) {
		// Beacon M3: SDIO (Wi-Fi) slot. U-Boot never set it up (RV2: node
		// disabled, no properties), so: full reset + K1 quirks, our own
		// clock/pins, WL_REG_ON power sequence. Board facts from the
		// Orange Pi RV2 vendor Linux DT (x1_orangepi-rv2.dts).
		config.sdio = true;
		config.sdSlot = false;
		config.nonRemovable = true;
		// fullReset (SRST_ALL) is decided below, after the clock enable.
		config.signal18 = true;
		config.sdioPollUs = kDefaultSdioPollUs;
		config.rv2Wifi = rv2Wifi;
		uint32 board = rv2Wifi ? wifi_board(fdtNode) : kBeaconK1BoardUnknown;
		if (board == kBeaconK1BoardOrangePiRv2) {
			config.busWidth = 4;
			config.regOnGpio = kRv2WifiRegOnGpio;
			config.regOnActiveHigh = true;
			config.hostWakeGpio = kRv2WifiHostWakeGpio;
			// Beacon 12-11: GPIO116 high, as Orange Pi's U-Boot leaves it
			// (vcc3v3_pcie, always-on fixed regulator in its DT); spacemit's
			// U-Boot never drives it, and the AP6256 stopped answering CMD5
			// under it. Same pin as the Jupiter's WL_REG_ON (one reference
			// design). Settings "k1_sdio_power_gpio none" turns this off.
			config.wifiPowerGpio = kRv2WifiAuxPowerGpio;
			config.wifiPowerPadValue = kRv2WifiAuxPowerPadValue;
			config.setupPins = true;
		} else if (board == kBeaconK1BoardMilkvJupiter) {
			// Beacon M9 (untested): same pads, other power pins.
			config.busWidth = 4;
			config.wifiPowerGpio = kJupiterWifiPowerGpio;
			config.wifiPowerPadValue = kJupiterWifiPowerPadValue;
			config.regOnGpio = kJupiterWifiRegOnGpio;
			config.regOnPadValue = kJupiterWifiRegOnPadValue;
			config.regOnActiveHigh = true;
			config.hostWakeGpio = kJupiterWifiHostWakeGpio;
			config.setupPins = true;
		} else {
			K1_SUMMARY("%s: SDIO slot on %s: no board Wi-Fi facts, no pins or "
				"power GPIOs touched\n", config.name, config.boardName);
		}
	}

	if (read_u32(module, device, "clk-src-freq", value) && value != 0)
		config.dtClockHz = value;
	else if (read_u32(module, device, "clock-frequency", value) && value != 0)
		config.dtClockHz = value;

	if (config.sdio) {
		// Optional settings for the SDIO slot (same file):
		//   k1_sdio off               do not attach to the Wi-Fi slot
		//   k1_sdio_reg_on_gpio 67    WL_REG_ON (none = no power sequence)
		//   k1_sdio_power_gpio 116    module/rail enable set high first
		//                             (none = do not touch it)
		//   k1_sdio_pins off          do not touch the pad mux
		//   k1_sdio_1v8 off           keep host control 2 at 3.3 V
		//   k1_sdio_poll_us 1000      card interrupt poll period
		void* handle = load_driver_settings("sdhci_k1");
		if (handle != NULL) {
			const char* setting = get_driver_parameter(handle,
				"k1_sdio_reg_on_gpio", NULL, NULL);
			if (setting != NULL) {
				config.regOnGpio = strcmp(setting, "none") == 0 ? -1
					: (int32)strtol(setting, NULL, 0);
				config.regOnActiveHigh = true;
			}
			setting = get_driver_parameter(handle, "k1_sdio_power_gpio",
				NULL, NULL);
			if (setting != NULL) {
				config.wifiPowerGpio = strcmp(setting, "none") == 0 ? -1
					: (int32)strtol(setting, NULL, 0);
			}
			config.setupPins = get_driver_boolean_parameter(handle,
				"k1_sdio_pins", config.setupPins, true);
			config.signal18 = get_driver_boolean_parameter(handle,
				"k1_sdio_1v8", config.signal18, true);
			setting = get_driver_parameter(handle, "k1_sdio_poll_us", NULL,
				NULL);
			if (setting != NULL) {
				uint32 us = strtoul(setting, NULL, 0);
				if (us >= 100 && us <= 100000)
					config.sdioPollUs = us;
			}
			unload_driver_settings(handle);
		}

		// No SRST_ALL by default: U-Boot never used this controller (RV2:
		// node disabled), so it is in its power-on state, and SRST_ALL has
		// never been proven safe on the K1 (the first M1 run froze around
		// it). CMD+DAT reset + the K1 quirk writes instead. Settings
		// "k1_full_reset on" (shared with the SD slot) forces SRST_ALL.
		config.fullReset = false;
		// Clock enable, pads and base clock: sdhci_k1_sdio_board_bring_up(),
		// from the SDIO start thread.
	}

	config.ccuClockHz = k1_sdh_clock_hz(config.physBase, config.ccuRaw);

	// Never overclock the card: take the larger estimate as the base, so
	// the real SD clock is at most what the bus manager asks for.
	config.baseHz = config.ccuClockHz > config.dtClockHz
		? config.ccuClockHz : config.dtClockHz;
	if (config.baseHz == 0)
		config.baseHz = kDefaultBaseHz;

	// Optional ~/config/settings/kernel/drivers/sdhci_k1:
	//   max_clock_khz 12500     cap the SD clock
	//   k1_emmc on              also attach to the eMMC slot (untested)
	//   k1_full_reset on        Linux-style SRST_ALL + vendor quirk writes
	//                           (froze the RV2 on 2026-12-07, M1 image)
	//   k1_firmware_clock on    never change U-Boot's SD clock
	void* handle = load_driver_settings("sdhci_k1");
	if (handle != NULL) {
		const char* setting = get_driver_parameter(handle, "max_clock_khz",
			NULL, NULL);
		if (setting != NULL)
			config.maxKhzSetting = strtoul(setting, NULL, 0);
		config.fullReset = get_driver_boolean_parameter(handle,
			"k1_full_reset", config.fullReset, true);
		config.keepFirmwareClock = get_driver_boolean_parameter(handle,
			"k1_firmware_clock", false, true);
		unload_driver_settings(handle);
	}
	return B_OK;
}


/*!	Beacon M3: called from the SDIO start thread, before any register of
	the slot is touched: the controller clock must run first (a gated K1
	peripheral can hang the bus), then the pads, then the base clock is
	decoded from the (now running) APMU word.
*/
void
sdhci_k1_sdio_board_bring_up(SdhciK1Config& config)
{
	if (config.physBase == kK1Sdh1Base)
		k1_sdh1_clock_enable(config.clockRawBefore, config.clockRawAfter);
	if (config.setupPins) {
		static const char* const kNames[] = { "mmc2 data3", "mmc2 data2",
			"mmc2 data1", "mmc2 data0", "mmc2 cmd", "mmc2 clk" };
		for (uint32 i = 0; i < kRv2Mmc2PinCount; i++)
			k1_pad_set(kRv2Mmc2FirstPin + i, kRv2Mmc2PadValue, kNames[i]);
	}
	config.ccuClockHz = k1_sdh_clock_hz(config.physBase, config.ccuRaw);
	config.baseHz = config.ccuClockHz > config.dtClockHz
		? config.ccuClockHz : config.dtClockHz;
	if (config.baseHz == 0)
		config.baseHz = kDefaultBaseHz;
}


static status_t
init_host(device_node* node, void** cookie, bool sdio)
{
	device_node* fdtNode = gDeviceManager->get_parent_node(node);
	SdhciK1Config config;
	status_t status = read_config(fdtNode, config, sdio);
	gDeviceManager->put_node(fdtNode);
	if (status != B_OK)
		return status;

	SdhciK1Host* host = new(std::nothrow) SdhciK1Host();
	if (host == NULL)
		return B_NO_MEMORY;

	status = config.sdio ? host->InitDeferred(config) : host->Init(config);
	if (status != B_OK) {
		ERROR("%s: init FAILED: %s\n", config.name, strerror(status));
		delete host;
		return status;
	}

	*cookie = host;
	return B_OK;
}


static status_t
sdhci_k1_init_driver(device_node* node, void** cookie)
{
	return init_host(node, cookie, false);
}


static void
sdhci_k1_uninit_driver(void* cookie)
{
	delete (SdhciK1Host*)cookie;
}


// #pragma mark - mmc_bus_interface


static status_t
sdhci_k1_set_clock(void* controller, uint32_t kilohertz)
{
	return ((SdhciK1Host*)controller)->SetClock(kilohertz);
}


static status_t
sdhci_k1_execute_command(void* controller, uint8_t command, uint32_t argument,
	uint32_t* result)
{
	return ((SdhciK1Host*)controller)->ExecuteCommand(command, argument,
		result);
}


static status_t
sdhci_k1_do_io(void* controller, uint8_t command, IOOperation* operation,
	bool offsetAsSectors)
{
	return ((SdhciK1Host*)controller)->DoIO(command, operation,
		offsetAsSectors);
}


static void
sdhci_k1_set_scan_semaphore(void* controller, sem_id semaphore)
{
	((SdhciK1Host*)controller)->SetScanSemaphore(semaphore);
}


static void
sdhci_k1_set_bus_width(void* controller, int width)
{
	((SdhciK1Host*)controller)->SetBusWidth(width);
}


static void
sdhci_k1_terminate_bus(void* controller)
{
	((SdhciK1Host*)controller)->TerminateBus();
}


static void
sdhci_k1_set_card_type(void* controller, card_type type)
{
	((SdhciK1Host*)controller)->SetCardType(type);
}


mmc_bus_interface gSdhciK1BusModule = {
	.info = {
		.info = {
			.name = SDHCI_K1_DRIVER_MODULE_NAME,
		},
		.supports_device = sdhci_k1_supports_device,
		.register_device = sdhci_k1_register_device,
		.init_driver = sdhci_k1_init_driver,
		.uninit_driver = sdhci_k1_uninit_driver,
	},

	.set_clock = sdhci_k1_set_clock,
	.execute_command = sdhci_k1_execute_command,
	.do_io = sdhci_k1_do_io,
	.set_scan_semaphore = sdhci_k1_set_scan_semaphore,
	.set_bus_width = sdhci_k1_set_bus_width,
	.terminate_bus = sdhci_k1_terminate_bus,
	.set_card_type = sdhci_k1_set_card_type,

	// The SD slot keeps no SDIO hooks: the bus manager then skips the CMD5
	// probe, exactly as before M3. SDIO slots use gSdhciK1SdioModule.
	.execute_buffer_command = NULL,
	.set_sdio_irq_semaphore = NULL,
	.enable_sdio_irq = NULL,
	.power_cycle = NULL,
};


// #pragma mark - SDIO module (Beacon M3)


static float
sdhci_k1_sdio_supports_device(device_node* parent)
{
	// Beacon M3c: every decision on a K1 SDHCI node is traced (other nodes
	// are not K1 SDHCI and are refused silently: the device manager asks
	// every module under "busses" about every node).
	fdt_device_module_info* module;
	fdt_device* device;
	if (!matches_k1_sdhci(parent, module, device))
		return 0.0f;

	uint64 base = 0, size = 0;
	module->get_reg(device, 0, &base, &size);
	int length = 0;
	const char* status = (const char*)module->get_prop(device, "status",
		&length);
	bool atSdh1 = base == kK1Sdh1Base;
	bool rv2Root = atSdh1 && root_is_rv2(parent);
	bool noSd = has_prop(module, device, "no-sd");
	bool noMmc = has_prop(module, device, "no-mmc");

	bool rv2 = false;
	if (!is_sdio_node(parent, module, device, &rv2)) {
		K1_INFO("sdio_v1 probe mmc@%" B_PRIx64 ": 0.0 (not an SDIO slot: "
			"status %s, no-sd %d, no-mmc %d, sdh1 address %d, RV2 root %d)\n",
			base, status != NULL ? status : "(none)", noSd, noMmc, atSdh1,
			rv2Root);
		return 0.0f;
	}
	if (sdio_disabled_by_settings()) {
		K1_INFO("sdio_v1 probe mmc@%" B_PRIx64 ": 0.0 (k1_sdio off)\n", base);
		return 0.0f;
	}
	K1_INFO("sdio_v1 probe mmc@%" B_PRIx64 ": 0.8, SDIO slot%s (status %s, "
		"no-sd %d, no-mmc %d)\n", base,
		rv2 ? " (Orange Pi RV2 Wi-Fi, sdhci1; U-Boot DT leaves it disabled)"
			: "", status != NULL ? status : "(none)", noSd, noMmc);
	return 0.8f;
}


static status_t
sdhci_k1_sdio_register_device(device_node* parent)
{
	{
		fdt_device_module_info* module;
		fdt_device* device;
		uint64 base = 0, size = 0;
		if (get_fdt(parent, module, device))
			module->get_reg(device, 0, &base, &size);
		K1_INFO("sdio_v1 register_device mmc@%" B_PRIx64 " (%s)\n", base,
			SDHCI_K1_SDIO_MODULE_NAME);
	}
	device_attr attrs[] = {
		{ B_DEVICE_PRETTY_NAME, B_STRING_TYPE,
			{ .string = "SpacemiT K1 SDIO host controller" }},
		{ B_DEVICE_FIXED_CHILD, B_STRING_TYPE,
			{ .string = MMC_BUS_MODULE_NAME }},
		{ B_DEVICE_BUS, B_STRING_TYPE, { .string = "mmc" }},
		{ B_DMA_MAX_TRANSFER_BLOCKS, B_UINT32_TYPE, { .ui32 = 512 }},
		{ B_DMA_MAX_SEGMENT_COUNT, B_UINT32_TYPE, { .ui32 = 64 }},
		{}
	};

	return gDeviceManager->register_node(parent, SDHCI_K1_SDIO_MODULE_NAME,
		attrs, NULL, NULL);
}


static status_t
sdhci_k1_sdio_init_driver(device_node* node, void** cookie)
{
	return init_host(node, cookie, true);
}


static status_t
sdhci_k1_execute_buffer_command(void* controller, uint8_t command,
	uint32_t argument, uint32_t* result, const mmc_buffer_transfer* data)
{
	return ((SdhciK1Host*)controller)->ExecuteBufferCommand(command,
		argument, result, data);
}


static void
sdhci_k1_set_sdio_irq_semaphore(void* controller, sem_id semaphore)
{
	((SdhciK1Host*)controller)->SetSdioIrqSemaphore(semaphore);
}


static void
sdhci_k1_enable_sdio_irq(void* controller, bool enable)
{
	((SdhciK1Host*)controller)->EnableSdioIrq(enable);
}


static status_t
sdhci_k1_power_cycle(void* controller)
{
	return ((SdhciK1Host*)controller)->PowerCycle();
}


mmc_bus_interface gSdhciK1SdioModule = {
	.info = {
		.info = {
			.name = SDHCI_K1_SDIO_MODULE_NAME,
		},
		.supports_device = sdhci_k1_sdio_supports_device,
		.register_device = sdhci_k1_sdio_register_device,
		.init_driver = sdhci_k1_sdio_init_driver,
		.uninit_driver = sdhci_k1_uninit_driver,
	},

	.set_clock = sdhci_k1_set_clock,
	.execute_command = sdhci_k1_execute_command,
	.do_io = sdhci_k1_do_io,
	.set_scan_semaphore = sdhci_k1_set_scan_semaphore,
	.set_bus_width = sdhci_k1_set_bus_width,
	.terminate_bus = sdhci_k1_terminate_bus,
	.set_card_type = sdhci_k1_set_card_type,

	.execute_buffer_command = sdhci_k1_execute_buffer_command,
	.set_sdio_irq_semaphore = sdhci_k1_set_sdio_irq_semaphore,
	.enable_sdio_irq = sdhci_k1_enable_sdio_irq,
	.power_cycle = sdhci_k1_power_cycle,
};


_EXPORT module_dependency module_dependencies[] = {
	{ B_DEVICE_MANAGER_MODULE_NAME, (module_info**)&gDeviceManager },
	{}
};


_EXPORT module_info* modules[] = {
	(module_info*)&gSdhciK1BusModule,
	(module_info*)&gSdhciK1SdioModule,
	NULL
};
