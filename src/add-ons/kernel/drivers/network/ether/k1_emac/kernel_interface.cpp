/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright 2026, The Beacon Project.
 *
 * Device manager glue for the SpacemiT K1 EMAC driver: binds to FDT nodes
 * (mainline "spacemit,k1-emac" and the vendor "ky,x1-emac" /
 * "spacemit,k1x-emac"), maps both device tree dialects onto one
 * configuration, reads the optional driver settings, publishes
 * net/k1_emac/<n> and forwards the device hooks. The pattern follows
 * Beacon's dwmac glue (the FDT proxy for child nodes) and Haiku's
 * virtio_net (MIT).
 *
 * This file contains no third-party code. The add-on as a whole is ISC +
 * MIT (see THIRD_PARTY.md).
 */


#include "K1Emac.h"

#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <arch/riscv64/beacon_k1_board.h>
#include <bus/FDT.h>
#include <driver_settings.h>
#include <fcntl.h>
#include <net_buffer.h>


// Beacon M9: bring-up traces only with "verbose on" in
// ~/config/settings/kernel/drivers/k1_emac; SUMMARY and ERROR lines always.
extern "C" bool k1_emac_verbose(void);
#define SUMMARY(x...)	dprintf("K1: eth: " x)
#define INFO(x...)	do { if (k1_emac_verbose()) dprintf("K1: eth: " x); } while (false)
#define ERROR(x...)	dprintf("K1: eth: ERROR: " x)


device_manager_info* gDeviceManager;


extern "C" bool
k1_emac_verbose(void)
{
	static int32 sVerbose = -1;
	if (sVerbose < 0) {
		void* handle = load_driver_settings("k1_emac");
		sVerbose = 0;
		if (handle != NULL) {
			sVerbose = get_driver_boolean_parameter(handle, "verbose", false,
				true) ? 1 : 0;
			unload_driver_settings(handle);
		}
	}
	return sVerbose == 1;
}
net_buffer_module_info* gBufferModule;


static const char* const kCompatibles[] = {
	"spacemit,k1-emac",		// mainline Linux
	"ky,x1-emac",			// Orange Pi RV2 vendor U-Boot/Linux DT
	"spacemit,k1x-emac",	// SpacemiT/Milk-V vendor DT
	"spacemit,k1-x-emac",
	NULL
};


// Driver node attribute: which EMAC this node drives. 0 = the FDT node
// itself; 1 = the Orange Pi RV2's second jack described by the built-in
// table below, registered next to eth0 when the DT has no eth1 node.
#define K1_EMAC_PORT_ATTR	"k1_emac/port"
enum {
	kPortFromDt		= 0,
	kPortRv2Eth1	= 1,
};


struct k1_emac_handle {
	K1EmacDevice*	device;
};


// #pragma mark - device tree helpers


// Same layout as struct fdt_device in bus_managers/fdt/fdt_module.cpp; the
// FDT module's get_prop()/get_name() only look at ->node, which lets us
// read properties of other DT nodes (PHY child, root).
struct fdt_device_proxy {
	device_node*	node;
	device_node*	bus;
};


static bool
get_fdt(device_node* fdtNode, fdt_device_module_info*& module,
	fdt_device*& device)
{
	return gDeviceManager->get_driver(fdtNode, (driver_module_info**)&module,
		(void**)&device) == B_OK && device != NULL;
}


static uint32
cell(const void* prop, int index)
{
	// DT cells are big-endian; assembled by hand (no libgcc bswap).
	const uint8* bytes = (const uint8*)prop + index * 4;
	return ((uint32)bytes[0] << 24) | ((uint32)bytes[1] << 16)
		| ((uint32)bytes[2] << 8) | bytes[3];
}


static bool
read_u32(fdt_device_module_info* module, fdt_device* device, const char* name,
	uint32& value)
{
	int length = 0;
	const void* prop = module->get_prop(device, name, &length);
	if (prop == NULL || length < 4)
		return false;
	value = cell(prop, 0);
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


static uint32
fnv1a(uint32 hash, const void* data, int length)
{
	const uint8* bytes = (const uint8*)data;
	for (int i = 0; i < length; i++) {
		hash ^= bytes[i];
		hash *= 16777619u;
	}
	return hash;
}


static bool
parse_gpio(const void* prop, int length, int32& pin, bool& activeLow)
{
	// Vendor Linux: <&gpio pin flags> (#gpio-cells = 2); mainline K1:
	// <&gpio bank pin flags> (#gpio-cells = 3, K1_GPIO(x) = x/32 x%32).
	if (prop == NULL)
		return false;
	if (length == 12) {
		pin = (int32)cell(prop, 1);
		activeLow = (cell(prop, 2) & 1) != 0;
		return true;
	}
	if (length == 16) {
		pin = (int32)(cell(prop, 1) * 32 + cell(prop, 2));
		activeLow = (cell(prop, 3) & 1) != 0;
		return true;
	}
	return false;
}


static void
read_phy_node(fdt_device_module_info* module, device_node* child,
	const char* name, K1EmacConfig& config)
{
	fdt_device_proxy proxy = { child, NULL };
	fdt_device* phy = (fdt_device*)&proxy;

	config.phyNodeFound = true;
	strlcpy(config.phyNodeName, name, sizeof(config.phyNodeName));

	uint32 reg;
	if (read_u32(module, phy, "reg", reg) && reg < 32)
		config.phyAddress = (int32)reg;

	int length = 0;
	const char* compatible = (const char*)module->get_prop(phy, "compatible",
		&length);
	if (compatible != NULL && length > 0)
		strlcpy(config.phyCompatible, compatible,
			sizeof(config.phyCompatible));

	uint32 value;
	if (read_u32(module, phy, "rx-internal-delay-ps", value)) {
		config.phyRxDelayPs = (int32)value;
		config.phyDelayFromDt = true;
	}
	if (read_u32(module, phy, "tx-internal-delay-ps", value)) {
		config.phyTxDelayPs = (int32)value;
		config.phyDelayFromDt = true;
	}
	config.phyAutoSleepDisabled = has_prop(module, phy,
		"motorcomm,auto-sleep-disabled");
}


static void
read_mdio_node(fdt_device_module_info* module, device_node* mdio,
	K1EmacConfig& config)
{
	// mainline: mdio-bus { reset-gpios; reset-delay-us;
	// reset-post-delay-us; phy@1 { ... } }
	fdt_device_proxy proxy = { mdio, NULL };
	fdt_device* bus = (fdt_device*)&proxy;
	int length = 0;
	const void* gpio = module->get_prop(bus, "reset-gpios", &length);
	int32 pin;
	bool activeLow;
	if (config.resetGpio < 0 && parse_gpio(gpio, length, pin, activeLow)) {
		config.resetGpio = pin;
		config.resetActiveLow = activeLow;
		uint32 value;
		if (read_u32(module, bus, "reset-delay-us", value))
			config.resetAssertUs = value;
		if (read_u32(module, bus, "reset-post-delay-us", value))
			config.resetPostUs = value;
	}

	device_attr attrs[] = {
		{ B_DEVICE_BUS, B_STRING_TYPE, { .string = "fdt" }},
		{}
	};
	device_node* child = NULL;
	while (!config.phyNodeFound
		&& gDeviceManager->get_next_child_node(mdio, attrs, &child) == B_OK) {
		const char* name = NULL;
		if (gDeviceManager->get_attr_string(child, "fdt/name", &name, false)
				== B_OK && name != NULL
			&& (strncmp(name, "phy@", 4) == 0
				|| strncmp(name, "ethernet-phy", 12) == 0)) {
			read_phy_node(module, child, name, config);
		}
	}
	if (config.phyNodeFound && child != NULL)
		gDeviceManager->put_node(child);
}


static void
find_mdio(fdt_device_module_info* module, device_node* parent,
	K1EmacConfig& config)
{
	device_attr attrs[] = {
		{ B_DEVICE_BUS, B_STRING_TYPE, { .string = "fdt" }},
		{}
	};
	device_node* child = NULL;
	bool found = false;
	while (!found
		&& gDeviceManager->get_next_child_node(parent, attrs, &child)
			== B_OK) {
		const char* name = NULL;
		if (gDeviceManager->get_attr_string(child, "fdt/name", &name, false)
				!= B_OK || name == NULL) {
			continue;
		}
		if (strncmp(name, "mdio", 4) == 0) {
			read_mdio_node(module, child, config);
			found = true;
		} else if (strncmp(name, "phy@", 4) == 0
			|| strncmp(name, "ethernet-phy", 12) == 0) {
			read_phy_node(module, child, name, config);
			found = true;
		}
	}
	if (found && child != NULL)
		gDeviceManager->put_node(child);
}


static uint32
board_hash(fdt_device_module_info* module, device_node* fdtNode)
{
	// Walk up to the DT root (fdt/node offset 0) and hash serial-number,
	// model and compatible, for a stable per-board fallback MAC.
	uint32 hash = 2166136261u;
	device_node* current = fdtNode;	// borrowed; parents are referenced
	for (int depth = 0; depth < 8 && current != NULL; depth++) {
		uint32 offset = 0xffffffff;
		if (gDeviceManager->get_attr_uint32(current, "fdt/node", &offset,
				false) == B_OK && offset == 0) {
			fdt_device_proxy proxy = { current, NULL };
			fdt_device* root = (fdt_device*)&proxy;
			const char* props[] = { "serial-number", "model", "compatible" };
			for (int i = 0; i < 3; i++) {
				int length = 0;
				const void* value = module->get_prop(root, props[i], &length);
				if (value != NULL && length > 0)
					hash = fnv1a(hash, value, length);
			}
			break;
		}
		device_node* parent = gDeviceManager->get_parent_node(current);
		if (current != fdtNode)
			gDeviceManager->put_node(current);
		current = parent;
	}
	if (current != NULL && current != fdtNode)
		gDeviceManager->put_node(current);
	return hash;
}


static bool
parse_mac(const char* text, uint8* mac)
{
	if (text == NULL)
		return false;
	for (int i = 0; i < 6; i++) {
		char* end;
		unsigned long byte = strtoul(text, &end, 16);
		if (end == text || byte > 0xff)
			return false;
		mac[i] = (uint8)byte;
		if (i < 5) {
			if (*end != ':' && *end != '-')
				return false;
			text = end + 1;
		}
	}
	return true;
}


static bool
setting_is_off(const char* value)
{
	return value != NULL && (strcmp(value, "off") == 0
		|| strcmp(value, "no") == 0 || strcmp(value, "false") == 0
		|| strcmp(value, "0") == 0);
}


static bool
driver_disabled()
{
	void* handle = load_driver_settings("k1_emac");
	if (handle == NULL)
		return false;
	bool off = setting_is_off(get_driver_parameter(handle, "k1_eth", "on",
		"on"));
	unload_driver_settings(handle);
	return off;
}


static const char*
port_setting(const K1EmacConfig& config, char* buffer, size_t size,
	const char* name)
{
	// eth1 (index 1) reads "k1_eth1_<x>" instead of "k1_eth_<x>", so a MAC
	// address or delay set for one jack never lands on the other.
	if (config.index != 1)
		return name;
	snprintf(buffer, size, "k1_eth1_%s", name + strlen("k1_eth_"));
	return buffer;
}


static void
read_settings(K1EmacConfig& config)
{
	// Optional ~/config/settings/kernel/drivers/k1_emac (or loader
	// settings):
	//   k1_eth off                 never attach
	//   k1_eth_phy_reset off       do not pulse the PHY reset GPIO
	//   k1_eth_phy_delay keep      do not touch the PHY's RGMII delays
	//   k1_eth_pads keep           do not touch the RGMII/MDIO pad mux
	//   k1_eth_tx_delay <0-255>    MAC delay-line code (overrides the DT)
	//   k1_eth_rx_delay <0-255>
	//   k1_eth_mac 02:11:22:33:44:55
	//   k1_eth1 off                RV2 second jack only: do not attach it
	//   k1_eth1_tx_delay, k1_eth1_rx_delay, k1_eth1_mac: same for eth1
	void* handle = load_driver_settings("k1_emac");
	if (handle == NULL)
		return;
	char txName[32], rxName[32], macName[32];
	config.noPhyReset = setting_is_off(get_driver_parameter(handle,
		"k1_eth_phy_reset", "on", "on"));
	const char* pads = get_driver_parameter(handle, "k1_eth_pads", NULL,
		NULL);
	config.noPadSetup = pads != NULL && strcmp(pads, "keep") == 0;
	const char* delay = get_driver_parameter(handle, "k1_eth_phy_delay", NULL,
		NULL);
	config.noPhyDelayChange = delay != NULL && strcmp(delay, "keep") == 0;

	const char* tx = get_driver_parameter(handle, port_setting(config,
		txName, sizeof(txName), "k1_eth_tx_delay"), NULL, NULL);
	const char* rx = get_driver_parameter(handle, port_setting(config,
		rxName, sizeof(rxName), "k1_eth_rx_delay"), NULL, NULL);
	if (tx != NULL || rx != NULL) {
		if (config.delaySource == kDelayNone)
			config.delaySource = kDelayVendor;
		if (tx != NULL)
			config.txDelayCode = (int32)(strtoul(tx, NULL, 0) & 0xff);
		if (rx != NULL)
			config.rxDelayCode = (int32)(strtoul(rx, NULL, 0) & 0xff);
		INFO("%s: settings override the delay line: tx %" B_PRId32 " rx %"
			B_PRId32 "\n", config.name, config.txDelayCode,
			config.rxDelayCode);
	}

	uint8 mac[6];
	if (parse_mac(get_driver_parameter(handle, port_setting(config,
			macName, sizeof(macName), "k1_eth_mac"), NULL, NULL), mac)) {
		memcpy(config.mac, mac, 6);
		config.hasMac = true;
		config.macSource = config.index == 1 ? "settings k1_eth1_mac"
			: "settings k1_eth_mac";
	}
	unload_driver_settings(handle);
}


static int32
delay_ps_to_code(uint32 ps)
{
	// 15.6 ps steps, rounded (if_smte.c)
	uint32 code = (ps * 10 + 78) / 156;
	return code > 255 ? 255 : (int32)code;
}


static void
config_defaults(K1EmacConfig& config)
{
	memset(&config, 0, sizeof(config));
	config.index = -1;
	config.phyAddress = -1;
	config.resetGpio = -1;
	config.resetActiveLow = true;
	config.resetAssertUs = 10000;
	config.resetPostUs = 100000;
	config.txDelayCode = -1;
	config.rxDelayCode = -1;
	config.phyRxDelayPs = -1;
	config.phyTxDelayPs = -1;
}


static status_t
read_config(device_node* fdtNode, K1EmacConfig& config)
{
	fdt_device_module_info* module;
	fdt_device* device;
	if (!get_fdt(fdtNode, module, device))
		return B_ERROR;

	config_defaults(config);

	uint64 base = 0;
	uint64 size = 0;
	if (!module->get_reg(device, 0, &base, &size) || size == 0) {
		ERROR("no reg property\n");
		return B_BAD_VALUE;
	}
	config.physBase = base;
	config.physSize = size;
	snprintf(config.name, sizeof(config.name), "ethernet@%" B_PRIx64, base);
	if (base == kK1Emac0Phys)
		config.index = 0;
	else if (base == kK1Emac1Phys)
		config.index = 1;

	config.vendorDt = has_compatible(module, device, "ky,x1-emac")
		|| has_compatible(module, device, "spacemit,k1x-emac")
		|| has_compatible(module, device, "spacemit,k1-x-emac");

	// The RV2 vendor U-Boot DT has no interrupts property for the EMAC.
	config.irqFromDt = module->get_interrupt(device, 0, NULL, &config.irq);
	if (!config.irqFromDt) {
		if (config.index < 0) {
			ERROR("%s: no interrupts property\n", config.name);
			return B_BAD_VALUE;
		}
		config.irq = config.index == 0 ? kK1Emac0Irq : kK1Emac1Irq;
	}

	// APMU registers: mainline "spacemit,apmu = <&syscon_apmu 0x3e4>",
	// vendor "ctrl-reg = <0x3e4>" + "dline-reg = <0x3e8>".
	int length = 0;
	const void* apmu = module->get_prop(device, "spacemit,apmu", &length);
	uint32 value;
	if (apmu != NULL && length >= 8)
		config.apmuCtrl = cell(apmu, 1);
	else if (read_u32(module, device, "ctrl-reg", value))
		config.apmuCtrl = value;
	else if (config.index >= 0) {
		config.apmuCtrl = config.index == 0 ? kK1Emac0ApmuCtrl
			: kK1Emac1ApmuCtrl;
	} else {
		ERROR("%s: no APMU register (spacemit,apmu / ctrl-reg)\n",
			config.name);
		return B_BAD_VALUE;
	}
	config.apmuDline = config.apmuCtrl + kK1ApmuDlineDelta;
	if (read_u32(module, device, "dline-reg", value))
		config.apmuDline = value;
	if (config.apmuCtrl >= 0x800 - 4 || config.apmuDline >= 0x800 - 4) {
		ERROR("%s: APMU offsets %#" B_PRIx32 "/%#" B_PRIx32 " out of range\n",
			config.name, config.apmuCtrl, config.apmuDline);
		return B_BAD_VALUE;
	}

	const char* mode = (const char*)module->get_prop(device, "phy-mode",
		&length);
	if (mode == NULL)
		mode = (const char*)module->get_prop(device, "phy-connection-type",
			&length);
	strlcpy(config.phyModeName, mode != NULL && length > 0 ? mode : "rgmii",
		sizeof(config.phyModeName));
	if (strcmp(config.phyModeName, "rgmii-id") == 0)
		config.phyMode = kPhyModeRgmiiId;
	else if (strcmp(config.phyModeName, "rgmii-rxid") == 0)
		config.phyMode = kPhyModeRgmiiRxid;
	else if (strcmp(config.phyModeName, "rgmii-txid") == 0)
		config.phyMode = kPhyModeRgmiiTxid;
	else if (strncmp(config.phyModeName, "rmii", 4) == 0)
		config.phyMode = kPhyModeRmii;
	else
		config.phyMode = kPhyModeRgmii;
	config.refClockFromPhy = has_prop(module, device, "ref-clock-from-phy");

	// RGMII delays at the MAC
	bool tuning = has_prop(module, device, "clk_tuning_enable")
		|| has_prop(module, device, "clk-tuning-enable");
	if (config.vendorDt && tuning
		&& has_prop(module, device, "clk-tuning-by-delayline")) {
		config.delaySource = kDelayVendor;
		if (read_u32(module, device, "tx-phase", value))
			config.txDelayCode = (int32)(value & 0xff);
		if (read_u32(module, device, "rx-phase", value))
			config.rxDelayCode = (int32)(value & 0xff);
	} else if (config.vendorDt) {
		config.delaySource = kDelayNone;
		if (tuning) {
			INFO("%s: vendor clock tuning without delay line (by-reg/"
				"by-clk-revert) is not supported; delays left alone\n",
				config.name);
		}
	} else {
		config.delaySource = kDelayMainline;
		config.txDelayCode = read_u32(module, device, "tx-internal-delay-ps",
			value) ? delay_ps_to_code(value) : 0;
		config.rxDelayCode = read_u32(module, device, "rx-internal-delay-ps",
			value) ? delay_ps_to_code(value) : 0;
	}

	// PHY reset GPIO: vendor U-Boot "phy-reset-pin = <110>" (active low,
	// U-Boot emac_phy_reset), vendor Linux "emac,reset-gpio" +
	// "emac,reset-active-low" + "emac,reset-delays-us"; mainline puts
	// reset-gpios on the mdio-bus node (read in find_mdio).
	if (read_u32(module, device, "phy-reset-pin", value) && value < 128) {
		config.resetGpio = (int32)value;
		config.resetActiveLow = true;
		config.resetPostUs = 15000;	// vendor U-Boot: 10 ms low, 15 ms high
	} else {
		const void* gpio = module->get_prop(device, "emac,reset-gpio",
			&length);
		int32 pin;
		bool activeLow;
		if (parse_gpio(gpio, length, pin, activeLow)) {
			config.resetGpio = pin;
			config.resetActiveLow = activeLow
				|| has_prop(module, device, "emac,reset-active-low");
			const void* delays = module->get_prop(device,
				"emac,reset-delays-us", &length);
			if (delays != NULL && length >= 12) {
				config.resetAssertUs = cell(delays, 1);
				config.resetPostUs = cell(delays, 2);
			}
		}
	}
	if (config.resetAssertUs > 1000000)
		config.resetAssertUs = 1000000;
	if (config.resetPostUs > 1000000)
		config.resetPostUs = 1000000;

	const char* macProps[] = { "local-mac-address", "mac-address" };
	for (int i = 0; i < 2 && !config.hasMac; i++) {
		const uint8* mac = (const uint8*)module->get_prop(device, macProps[i],
			&length);
		if (mac != NULL && length == 6
			&& (mac[0] | mac[1] | mac[2] | mac[3] | mac[4] | mac[5]) != 0) {
			memcpy(config.mac, mac, 6);
			config.hasMac = true;
			config.macSource = macProps[i];
		}
	}

	find_mdio(module, fdtNode, config);
	if (config.phyAddress < 0 && read_u32(module, device, "phy-addr", value)
		&& value < 32) {
		config.phyAddress = (int32)value;
	}
	config.boardHash = board_hash(module, fdtNode);

	read_settings(config);
	return B_OK;
}


// #pragma mark - Orange Pi RV2 eth1 (built-in description)


/*!	The RV2's second RJ45 jack (the one farther from HDMI) is EMAC1, but the
	vendor U-Boot DT the RV2 hands to Beacon only has ethernet@cac80000.
	These facts come from the Orange Pi vendor Linux DT
	(orange-pi-6.6-ky x1.dtsi + x1_orangepi-rv2.dts, GPL-2.0, facts only):
	ky,x1-emac at 0xcac81000 size 0x420, interrupts <133>, ctrl-reg 0x3ec,
	dline-reg 0x3f0, pinctrl_gmac1 = GPIO29-43 MUX_MODE1,
	emac,reset-gpio <&gpio 115 0> + emac,reset-active-low +
	emac,reset-delays-us <0 10000 100000>, ref-clock-from-phy,
	clk-tuning-by-delayline tx-phase 90 rx-phase 73, phy-mode "rgmii",
	phy@1. Cross-checked with mainline Linux k1.dtsi / k1-orangepi-rv2.dts
	(eth1 at 0xcac81000, IRQ 133, spacemit,apmu 0x3ec, mdio reset-gpios
	K1_GPIO(115) active low 10000/100000 us, phy@1 = YT8531) and
	ccu-k1.c / reset-spacemit-k1.c (APMU_EMAC1_CLK_RES_CTRL bit 0 / bit 1).
	The values mirror eth0's working vendor-DT setup (same delay codes as
	the vendor U-Boot's eth0: tx 90, rx 73).
*/
static void
rv2_eth1_config(K1EmacConfig& config)
{
	config_defaults(config);
	config.physBase = kK1Emac1Phys;
	config.physSize = 0x420;
	snprintf(config.name, sizeof(config.name), "ethernet@%" B_PRIx64,
		(uint64)kK1Emac1Phys);
	config.index = 1;
	config.vendorDt = true;
	config.irq = kK1Emac1Irq;
	config.irqFromDt = false;
	config.apmuCtrl = kK1Emac1ApmuCtrl;
	config.apmuDline = kK1Emac1ApmuCtrl + kK1ApmuDlineDelta;
	strlcpy(config.phyModeName, "rgmii", sizeof(config.phyModeName));
	config.phyMode = kPhyModeRgmii;
	config.refClockFromPhy = true;
	config.delaySource = kDelayVendor;
	config.txDelayCode = 90;
	config.rxDelayCode = 73;
	config.phyAddress = 1;
	config.resetGpio = 115;
	config.resetActiveLow = true;
	config.resetAssertUs = 10000;
	config.resetPostUs = 100000;
}


static bool
dt_has_eth1(device_node* fdtNode)
{
	// Any FDT sibling named ethernet@cac81000 (mainline DTs have one; its
	// own status then decides whether it attaches through the normal path).
	device_node* parent = gDeviceManager->get_parent_node(fdtNode);
	if (parent == NULL)
		return false;
	device_attr attrs[] = {
		{ B_DEVICE_BUS, B_STRING_TYPE, { .string = "fdt" }},
		{}
	};
	device_node* child = NULL;
	bool found = false;
	while (!found
		&& gDeviceManager->get_next_child_node(parent, attrs, &child)
			== B_OK) {
		const char* name = NULL;
		if (gDeviceManager->get_attr_string(child, "fdt/name", &name, false)
				== B_OK && name != NULL
			&& strncmp(name, "ethernet@cac81000", 17) == 0) {
			found = true;
		}
	}
	if (found && child != NULL)
		gDeviceManager->put_node(child);
	gDeviceManager->put_node(parent);
	return found;
}


static bool
eth1_disabled()
{
	void* handle = load_driver_settings("k1_emac");
	if (handle == NULL)
		return false;
	bool off = setting_is_off(get_driver_parameter(handle, "k1_eth1", "on",
		"on"));
	unload_driver_settings(handle);
	return off;
}


/*!	True if \a fdtNode is the RV2's ethernet@cac80000 and EMAC1 should be
	added from the built-in table. Only on the Orange Pi RV2 (the Milk-V
	Jupiter and unknown K1 boards have no such jack, or other pins).
*/
static bool
want_rv2_eth1(device_node* fdtNode)
{
	if (beacon_k1_board() != kBeaconK1BoardOrangePiRv2)
		return false;
	fdt_device_module_info* module;
	fdt_device* device;
	if (!get_fdt(fdtNode, module, device))
		return false;
	uint64 base = 0;
	uint64 size = 0;
	if (!module->get_reg(device, 0, &base, &size) || base != kK1Emac0Phys)
		return false;
	if (dt_has_eth1(fdtNode)) {
		INFO("ethernet@cac81000 is in the DT; no built-in eth1 needed\n");
		return false;
	}
	if (eth1_disabled()) {
		SUMMARY("ethernet@cac81000: RV2 eth1 disabled by settings (k1_eth1 "
			"off)\n");
		return false;
	}
	return true;
}


// #pragma mark - driver hooks


static float
k1_emac_supports_device(device_node* parent)
{
	const char* bus;
	if (gDeviceManager->get_attr_string(parent, B_DEVICE_BUS, &bus, false)
			!= B_OK) {
		return -1.0f;
	}
	if (strcmp(bus, "fdt") != 0)
		return 0.0f;

	fdt_device_module_info* module;
	fdt_device* device;
	if (!get_fdt(parent, module, device))
		return 0.0f;

	bool match = false;
	for (int i = 0; kCompatibles[i] != NULL && !match; i++)
		match = has_compatible(module, device, kCompatibles[i]);
	if (!match)
		return 0.0f;

	const char* name = module->get_name(device);
	int length = 0;
	const char* okay = (const char*)module->get_prop(device, "status",
		&length);
	if (okay != NULL && strcmp(okay, "okay") != 0 && strcmp(okay, "ok") != 0) {
		INFO("%s: status \"%s\", not attaching\n", name != NULL ? name : "?",
			okay);
		return 0.0f;
	}
	if (driver_disabled()) {
		INFO("%s: disabled by settings (k1_eth off)\n",
			name != NULL ? name : "?");
		return 0.0f;
	}
	return 0.8f;
}


static status_t
k1_emac_register_device(device_node* parent)
{
	device_attr attrs[] = {
		{ B_DEVICE_PRETTY_NAME, B_STRING_TYPE,
			{ .string = "SpacemiT K1 Ethernet" }},
		{ B_DEVICE_FLAGS, B_UINT32_TYPE, { .ui32 = B_KEEP_DRIVER_LOADED }},
		{ K1_EMAC_PORT_ATTR, B_UINT32_TYPE, { .ui32 = kPortFromDt }},
		{}
	};
	status_t status = gDeviceManager->register_node(parent,
		K1_EMAC_DRIVER_MODULE_NAME, attrs, NULL, NULL);

	// Orange Pi RV2: a second driver node under eth0's FDT node drives the
	// eth1 jack the vendor DT leaves out. Its own failure never affects
	// eth0 (register_node only drops the eth1 node).
	if (want_rv2_eth1(parent)) {
		device_attr eth1Attrs[] = {
			{ B_DEVICE_PRETTY_NAME, B_STRING_TYPE,
				{ .string = "SpacemiT K1 Ethernet (RV2 eth1)" }},
			{ B_DEVICE_FLAGS, B_UINT32_TYPE,
				{ .ui32 = B_KEEP_DRIVER_LOADED }},
			{ K1_EMAC_PORT_ATTR, B_UINT32_TYPE, { .ui32 = kPortRv2Eth1 }},
			{}
		};
		status_t eth1 = gDeviceManager->register_node(parent,
			K1_EMAC_DRIVER_MODULE_NAME, eth1Attrs, NULL, NULL);
		if (eth1 != B_OK && eth1 != B_NAME_IN_USE) {
			ERROR("ethernet@cac81000: RV2 eth1 not attached: %s\n",
				strerror(eth1));
		}
	}
	return status;
}


struct k1_emac_driver {
	device_node*	node;
	K1EmacDevice*	device;
};


static status_t
k1_emac_init_driver(device_node* node, void** cookie)
{
	device_node* fdtNode = gDeviceManager->get_parent_node(node);
	uint32 port = kPortFromDt;
	gDeviceManager->get_attr_uint32(node, K1_EMAC_PORT_ATTR, &port, false);
	K1EmacConfig config;
	status_t status = B_OK;
	if (port == kPortRv2Eth1) {
		rv2_eth1_config(config);
		fdt_device_module_info* module;
		fdt_device* device;
		if (get_fdt(fdtNode, module, device))
			config.boardHash = board_hash(module, fdtNode);
		read_settings(config);
		SUMMARY("%s: Orange Pi RV2 eth1 from the built-in table (not in the "
			"DT): irq %" B_PRIu64 ", PHY reset GPIO115, PHY 1\n", config.name,
			config.irq);
	} else
		status = read_config(fdtNode, config);
	gDeviceManager->put_node(fdtNode);
	if (status != B_OK)
		return status;

	k1_emac_driver* driver = new(std::nothrow) k1_emac_driver;
	K1EmacDevice* device = new(std::nothrow) K1EmacDevice();
	if (driver == NULL || device == NULL) {
		delete driver;
		delete device;
		return B_NO_MEMORY;
	}

	status = device->Init(config);
	if (status != B_OK) {
		ERROR("%s: attach failed: %s\n", config.name, strerror(status));
		delete device;
		delete driver;
		return status;
	}

	driver->node = node;
	driver->device = device;
	*cookie = driver;
	return B_OK;
}


static void
k1_emac_uninit_driver(void* cookie)
{
	k1_emac_driver* driver = (k1_emac_driver*)cookie;
	delete driver->device;
	delete driver;
}


static status_t
k1_emac_register_child_devices(void* cookie)
{
	k1_emac_driver* driver = (k1_emac_driver*)cookie;
	int32 id = gDeviceManager->create_id(K1_EMAC_DEVICE_ID_GENERATOR);
	if (id < 0)
		return id;

	char name[64];
	snprintf(name, sizeof(name), "net/k1_emac/%" B_PRId32, id);

	status_t status = gDeviceManager->publish_device(driver->node, name,
		K1_EMAC_DEVICE_MODULE_NAME);
	if (status != B_OK) {
		ERROR("%s: cannot publish /dev/%s: %s\n", driver->device->Name(),
			name, strerror(status));
		gDeviceManager->free_id(K1_EMAC_DEVICE_ID_GENERATOR, id);
	} else
		INFO("%s: published /dev/%s\n", driver->device->Name(), name);
	return status;
}


// #pragma mark - device hooks


static status_t
k1_emac_init_device(void* driverCookie, void** deviceCookie)
{
	*deviceCookie = ((k1_emac_driver*)driverCookie)->device;
	return B_OK;
}


static void
k1_emac_uninit_device(void* deviceCookie)
{
}


static status_t
k1_emac_open(void* deviceCookie, const char* path, int openMode,
	void** _cookie)
{
	K1EmacDevice* device = (K1EmacDevice*)deviceCookie;
	k1_emac_handle* handle = new(std::nothrow) k1_emac_handle;
	if (handle == NULL)
		return B_NO_MEMORY;
	handle->device = device;

	status_t status = device->Open((openMode & O_NONBLOCK) != 0);
	if (status != B_OK) {
		delete handle;
		return status;
	}
	*_cookie = handle;
	return B_OK;
}


static status_t
k1_emac_close(void* cookie)
{
	((k1_emac_handle*)cookie)->device->Close();
	return B_OK;
}


static status_t
k1_emac_free(void* cookie)
{
	k1_emac_handle* handle = (k1_emac_handle*)cookie;
	handle->device->Free();
	delete handle;
	return B_OK;
}


static status_t
k1_emac_read(void* cookie, off_t position, void* buffer, size_t* _length)
{
	return ((k1_emac_handle*)cookie)->device->Read(buffer, _length);
}


static status_t
k1_emac_write(void* cookie, off_t position, const void* buffer,
	size_t* _length)
{
	return ((k1_emac_handle*)cookie)->device->Write(buffer, _length);
}


static status_t
k1_emac_control(void* cookie, uint32 op, void* buffer, size_t length)
{
	return ((k1_emac_handle*)cookie)->device->Control(op, buffer, length);
}


// #pragma mark - modules


static driver_module_info sK1EmacDriver = {
	{
		K1_EMAC_DRIVER_MODULE_NAME,
		0,
		NULL
	},

	k1_emac_supports_device,
	k1_emac_register_device,
	k1_emac_init_driver,
	k1_emac_uninit_driver,
	k1_emac_register_child_devices,
	NULL,	// rescan
	NULL,	// removed
};


static device_module_info sK1EmacDevice = {
	{
		K1_EMAC_DEVICE_MODULE_NAME,
		0,
		NULL
	},

	k1_emac_init_device,
	k1_emac_uninit_device,
	NULL,	// remove

	k1_emac_open,
	k1_emac_close,
	k1_emac_free,
	k1_emac_read,
	k1_emac_write,
	NULL,	// io
	k1_emac_control,

	NULL,	// select
	NULL,	// deselect
};


_EXPORT module_dependency module_dependencies[] = {
	{ B_DEVICE_MANAGER_MODULE_NAME, (module_info**)&gDeviceManager },
	{ NET_BUFFER_MODULE_NAME, (module_info**)&gBufferModule },
	{}
};


_EXPORT module_info* modules[] = {
	(module_info*)&sK1EmacDriver,
	(module_info*)&sK1EmacDevice,
	NULL
};
