/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * SpacemiT K1 (Orange Pi RV2, Milk-V Jupiter) glue for the on-chip
 * Synopsys DesignWare USB 3 controller (DWC3) in host mode, for Beacon (a
 * Haiku-derived operating system).
 *
 * This add-on powers the controller and its two PHYs (the K1 USB 2 PHY and
 * the PCIe0/USB 3 combo PHY), turns on the board's hub/VBUS GPIOs, sets the
 * DWC3 global registers for host mode, and names Haiku's xhci platform
 * driver as its fixed child. Haiku's (MIT) <usb>xhci add-on then drives the
 * xHCI registers at the start of the DWC3 block; no xHCI code is here.
 *
 * Register maps, bit values and init sequences derived from Linux
 * (torvalds/linux v7.4-rc5, fe6ff8d5d675c01793b9f051d16055dd4aa75244):
 *   drivers/phy/spacemit/phy-k1-usb2.c (GPL-2.0-only)
 *     Copyright (C) 2025 SpacemiT (Hangzhou) Technology Co. Ltd
 *     Copyright (C) 2025 Ze Huang <huang.ze@linux.dev>
 *   drivers/phy/spacemit/phy-k1-pcie.c (GPL-2.0)
 *     Copyright (C) 2025 by RISCstar Solutions Corporation.
 *   drivers/usb/dwc3/dwc3-generic-plat.c (GPL-2.0-only)
 *     Copyright (C) 2025 Ze Huang <huang.ze@linux.dev>
 *   drivers/usb/dwc3/core.c, core.h (GPL-2.0)
 *     Copyright (C) 2010-2011 Texas Instruments Incorporated
 *   drivers/reset/spacemit/reset-spacemit-k1.c (GPL-2.0-only)
 *   drivers/gpio/gpio-spacemit-k1.c (GPL-2.0 OR MIT)
 *   include/dt-bindings/clock/spacemit,k1-syscon.h, include/soc/spacemit/
 *     k1-syscon.h, drivers/clk/spacemit/ccu-k1.c (GPL-2.0-only)
 * Device tree facts from the Orange Pi RV2 vendor U-Boot DT (x1.dtsi,
 * x1_orangepi-rv2.dts), the Milk-V Jupiter vendor U-Boot DT (k1-x.dtsi,
 * k1-x_milkv-jupiter.dts) and mainline k1.dtsi / k1-orangepi-rv2.dts /
 * k1-milkv-jupiter.dts. Device manager glue shape from Beacon's
 * cdns3_jh7110 (same directory). See THIRD_PARTY.md.
 */


#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <KernelExport.h>
#include <bus/FDT.h>
#include <device_manager.h>
#include <driver_settings.h>


#define DWC3_K1_MODULE_NAME "busses/usb/dwc3_k1/driver_v1"
#define XHCI_PLATFORM_MODULE_NAME "busses/usb/xhci/platform/driver_v1"
#define PRETTY_NAME "SpacemiT K1 DWC3 USB 3 (host)"

// Beacon M9: bring-up traces only with "verbose on" in
// ~/config/settings/kernel/drivers/dwc3_k1; K1_SUMMARY and ERROR always.
static bool
dwc3_k1_verbose()
{
	static int32 sVerbose = -1;
	if (sVerbose < 0) {
		void* handle = load_driver_settings("dwc3_k1");
		sVerbose = 0;
		if (handle != NULL) {
			sVerbose = get_driver_boolean_parameter(handle, "verbose", false,
				true) ? 1 : 0;
			unload_driver_settings(handle);
		}
	}
	return sVerbose == 1;
}
static const uint32 kDefaultVbusDelayMs = 300;
#define K1_SUMMARY(x...)	dprintf("K1: usb: " x)
#define K1_INFO(x...)	do { if (dwc3_k1_verbose()) dprintf("K1: usb: " x); } while (false)
#define ERROR(x...)		dprintf("K1: usb: ERROR: " x)


static device_manager_info* gDeviceManager;


// Glue/core compatibles. All are K1-only, so JH7110 boards never bind.
//   "ky,x1-dwc3"          Orange Pi RV2 vendor U-Boot DT (glue, child
//                         "snps,dwc3" @ 0xc0a00000)
//   "spacemit,k1-x-dwc3"  Milk-V Jupiter vendor U-Boot / Linux 6.1 DT (glue)
//   "spacemit,k1-dwc3"    mainline Linux (single node, no child)
static const char* const kGlueCompatibles[] = {
	"ky,x1-dwc3",
	"spacemit,k1-x-dwc3",
	"spacemit,k1-dwc3",
	NULL
};

// Board hub/VBUS power nodes of the vendor DTs (U-Boot drives every GPIO in
// "hub-gpios" and "vbus-gpios" to its active level).
static const char* const kHubCompatibles[] = {
	"ky,usb-hub",
	"spacemit,usb-hub",
	NULL
};


enum {
	// K1 blocks (mainline k1.dtsi, vendor x1.dtsi)
	kDwc3Phys			= 0xc0a00000,
	kDwc3Size			= 0x10000,
	kDwc3Irq			= 125,
	kUsb2PhyPhys		= 0xc0a30000,
	kComboPhyPhys		= 0xc0b10000,
	kApmuPagePhys		= 0xd4282000,
	kApmuOffset			= 0x800,		// APMU = 0xd4282800
	kGpioPhys			= 0xd4019000,
	kPinctrlPhys		= 0xd401e000,	// MFPR pad registers (0x250 bytes)

	// APMU registers (k1-syscon.h) and bits (ccu-k1.c, reset-spacemit-k1.c)
	kApmuUsbClkResCtrl	= 0x05c,
	kUsbAxiRstn			= 1u << 0,		// RESET_USB_AXI (deassert = 1)
	kUsbAxiClk			= 1u << 1,		// CLK_USB_AXI
	kUsbP1AxiRstn		= 1u << 4,		// RESET_USBP1_AXI (EHCI port)
	kUsbP1Clk			= 1u << 5,		// CLK_USB_P1
	kUsb30Clk			= 1u << 8,		// CLK_USB30 (DWC3 + USB 2 PHY)
	kUsb30AhbRstn		= 1u << 9,		// RESET_USB30_AHB
	kUsb30VccRstn		= 1u << 10,		// RESET_USB30_VCC
	kUsb30PhyRstn		= 1u << 11,		// RESET_USB30_PHY
	kUsb30Rstn			= kUsb30AhbRstn | kUsb30VccRstn | kUsb30PhyRstn,
	kApmuUsbPhyCtrl0	= 0x110,		// PMUA_USB_PHY_CTRL0 (= vendor phy_sel)
	kComboPhySelUsb3	= 1u << 3,		// 0: PCIe, 1: USB 3
	kApmuPcie0ClkResCtrl = 0x3cc,
	kPcie0GlobalRst		= 1u << 8,		// RESET_PCIE0_GLOBAL (assert = 1)
	kPcieAppHoldPhyRst	= 1u << 30,

	// USB 2 PHY (phy-k1-usb2.c)
	kU2RstModeCtrl		= 0x04,
	kU2PllReady			= 1u << 0,
	kU2ClkCdrEn			= 1u << 1,
	kU2ClkPllEn			= 1u << 2,
	kU2ClkMacEn			= 1u << 3,
	kU2MacRstn			= 1u << 5,
	kU2CdrRstn			= 1u << 6,
	kU2PllRstn			= 1u << 7,
	kU2HsLineTxMode		= 1u << 13,
	kU2FsLineTxMode		= 1u << 14,
	kU2TxHostCtrl		= 0x10,
	kU2HostDiscAutoClr	= 1u << 2,
	kU2HstxpHwCtrl		= 0x34,
	kU2HstxpRstn		= 1u << 2,
	kU2ClkHstxpEn		= 1u << 3,
	kU2HstxpMode		= 1u << 4,
	kU2PllDivCfg		= 0x98,
	// FIELD_PREP(FDIV_REG_MASK, 0x1ec4) | FIELD_PREP(FRACT_0_1, 1) |
	// DIV_LOCAL_EN: fdiv bits 12:0 = 0x1ec4, freq_sel (14:13) = 1 (24 MHz),
	// bit 15 = local divider
	kU2PllDivValue		= (0x1ec4 & 0x1fff) | (1u << 13) | (1u << 15),

	// Combo PHY, lane 0 (phy-k1-pcie.c)
	kCpClkCfg			= 0x0008,
	kCpPllReady			= 1u << 0,
	kCpTimerAdjMask		= 0xfu << 7,
	kCpTimerAdjUsb		= 0x2u << 7,
	kCpSwPhyInitDone	= 1u << 11,
	kCpPll1				= 0x0048,
	kCpRef100Wssc		= 1u << 12,
	kCpFrefSelMask		= 0x7u << 13,
	kCpFref24M			= 0x1u << 13,
	kCpSscDepMask		= 0xfu << 16,
	kCpSscDep5000ppm	= 0xau << 16,
	kCpUsb3TestCtrl		= 0x0068,
	kCpRcalResult		= 0x0084,
	kCpRTuneDone		= 1u << 10,

	// DWC3 (core.h)
	kGctl				= 0xc110,
	kGctlPrtcapMask		= 3u << 12,
	kGctlPrtcapHost		= 1u << 12,
	kGctlScaledownMask	= 3u << 4,
	kGuctl1				= 0xc11c,
	kGuctl1TxIpgapLinecheckDis = 1u << 28,
	kGsnpsid			= 0xc120,
	kGuctl				= 0xc12c,
	kGuctlHstinAutoRetry = 1u << 14,
	kGusb2PhyCfg0		= 0xc200,
	kU2CfgFreeclkExists	= 1u << 30,
	kU2CfgUsbTrdTimMask	= 0xfu << 10,
	kU2CfgUsbTrdTimUtmi8 = 9u << 10,
	kU2CfgEnblSlpm		= 1u << 8,
	kU2CfgSusPhy		= 1u << 6,
	kU2CfgUlpiUtmiSel	= 1u << 4,
	kU2CfgPhyIf16		= 1u << 3,
	kGusb3PipeCtl0		= 0xc2c0,
	kU3PipeDisRxDetInP3	= 1u << 28,
	kU3PipeUxExitPx		= 1u << 27,
	kU3PipeDepoChange	= 1u << 18,
	kU3PipeSusPhy		= 1u << 17,

	// xHCI capability/operational registers (only read here, plus the
	// halt of a controller firmware left running)
	kXhciCapLength		= 0x00,
	kXhciHcsParams1		= 0x04,
	kXhciUsbCmd			= 0x00,		// operational
	kXhciUsbSts			= 0x04,		// operational
	kXhciCmdRun			= 1u << 0,
	kXhciStsHalted		= 1u << 0,

	// K1 GPIO (gpio-spacemit-k1.c): per-bank registers
	kGpioPlr			= 0x00,
	kGpioPdr			= 0x0c,
	kGpioPsr			= 0x18,
	kGpioPcr			= 0x24,
	kGpioSdr			= 0x54,
};

static const uint32 kGpioBankOffsets[4] = { 0x0, 0x4, 0x8, 0x100 };


struct Dwc3K1 {
	area_id		areas[6];
	int32		areaCount;
	vuint32*	apmu;
	vuint32*	dwc3;
	vuint32*	usb2Phy;
	vuint32*	comboPhy;
	vuint32*	gpio;
	uint64		dwc3Phys;
	uint32		irq;
	bool		noReset;
	uint32		vbusDelayMs;
	uint32		vbusDelaySettingMs;
	device_node*	ownNode;

	Dwc3K1() : areaCount(0), apmu(NULL), dwc3(NULL), usb2Phy(NULL),
		comboPhy(NULL), gpio(NULL), dwc3Phys(kDwc3Phys), irq(kDwc3Irq),
		noReset(false), vbusDelayMs(0), vbusDelaySettingMs(0), ownNode(NULL) {}
	~Dwc3K1()
	{
		for (int32 i = 0; i < areaCount; i++)
			delete_area(areas[i]);
	}

	vuint32* Map(phys_addr_t phys, size_t size, const char* name)
	{
		void* virt = NULL;
		area_id area = map_physical_memory(name, phys, size,
			B_ANY_KERNEL_ADDRESS, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA,
			&virt);
		if (area < 0) {
			ERROR("cannot map %s at %#" B_PRIxPHYSADDR "\n", name, phys);
			return NULL;
		}
		areas[areaCount++] = area;
		return (vuint32*)virt;
	}
};


static inline uint32
rd(vuint32* base, uint32 offset)
{
	return base[offset / 4];
}


static inline void
wr(vuint32* base, uint32 offset, uint32 value)
{
	base[offset / 4] = value;
}


static inline void
update(vuint32* base, uint32 offset, uint32 mask, uint32 value)
{
	wr(base, offset, (rd(base, offset) & ~mask) | (value & mask));
}


static bool
poll_bits(vuint32* base, uint32 offset, uint32 mask, uint32 want,
	bigtime_t timeout, bigtime_t* _took)
{
	bigtime_t start = system_time();
	while (true) {
		if ((rd(base, offset) & mask) == want) {
			if (_took != NULL)
				*_took = system_time() - start;
			return true;
		}
		if (system_time() - start > timeout)
			break;
		spin(20);
	}
	if (_took != NULL)
		*_took = system_time() - start;
	return false;
}


// #pragma mark - device tree helpers


static bool
get_fdt(device_node* node, fdt_device_module_info*& module,
	fdt_device*& device)
{
	return gDeviceManager->get_driver(node, (driver_module_info**)&module,
		(void**)&device) == B_OK;
}


static bool
has_string(const char* list, int length, const char* value)
{
	if (list == NULL)
		return false;
	const char* end = list + length;
	while (list < end) {
		if (strcmp(list, value) == 0)
			return true;
		list += strlen(list) + 1;
	}
	return false;
}


static bool
prop_has_string(fdt_device_module_info* module, fdt_device* device,
	const char* name, const char* value)
{
	int length = 0;
	const char* list = (const char*)module->get_prop(device, name, &length);
	return has_string(list, length, value);
}


static const char*
matching_compatible(fdt_device_module_info* module, fdt_device* device,
	const char* const* compatibles)
{
	for (int i = 0; compatibles[i] != NULL; i++) {
		if (prop_has_string(module, device, "compatible", compatibles[i]))
			return compatibles[i];
	}
	return NULL;
}


static bool
status_okay(fdt_device_module_info* module, fdt_device* device)
{
	int length = 0;
	const char* status = (const char*)module->get_prop(device, "status",
		&length);
	return status == NULL || strcmp(status, "okay") == 0
		|| strcmp(status, "ok") == 0;
}


static uint32
be32(const uint8* bytes)
{
	return ((uint32)bytes[0] << 24) | ((uint32)bytes[1] << 16)
		| ((uint32)bytes[2] << 8) | bytes[3];
}


static bool
read_u32(fdt_device_module_info* module, fdt_device* device, const char* name,
	uint32& value)
{
	int length = 0;
	const uint8* bytes = (const uint8*)module->get_prop(device, name, &length);
	if (bytes == NULL || length < 4)
		return false;
	value = be32(bytes);
	return true;
}


static bool
is_fdt_node(device_node* node)
{
	const char* bus;
	return gDeviceManager->get_attr_string(node, B_DEVICE_BUS, &bus, false)
		== B_OK && strcmp(bus, "fdt") == 0;
}


//! Finds the "snps,dwc3" child of a vendor glue node (referenced) or NULL.
static device_node*
find_core_child(device_node* node)
{
	device_attr attrs[] = {
		{ "fdt/compatible", B_STRING_TYPE, { .string = "snps,dwc3" }},
		{}
	};
	device_node* child = NULL;
	if (gDeviceManager->get_next_child_node(node, attrs, &child) != B_OK)
		return NULL;
	return child;
}


static const char*
dr_mode(fdt_device_module_info* module, fdt_device* device)
{
	int length = 0;
	return (const char*)module->get_prop(device, "dr_mode", &length);
}


static void
read_settings(Dwc3K1* usb, bool* _off)
{
	// Optional ~/config/settings/kernel/drivers/dwc3_k1 (or the boot
	// loader's settings):
	//   k1_usb off            never attach (USB stays as firmware left it)
	//   k1_usb_no_reset on    keep firmware's controller/PHY state: no APMU
	//                         reset cycle, no PHY re-init if already running
	//   vbus_delay_ms 300     hub/VBUS settle time before the xHCI starts
	//                         (overrides the DT and the default)
	void* handle = load_driver_settings("dwc3_k1");
	if (handle == NULL)
		return;
	if (_off != NULL) {
		const char* value = get_driver_parameter(handle, "k1_usb", "on",
			"on");
		*_off = value != NULL && (strcmp(value, "off") == 0
			|| strcmp(value, "no") == 0 || strcmp(value, "false") == 0);
	}
	if (usb != NULL) {
		usb->noReset = get_driver_boolean_parameter(handle,
			"k1_usb_no_reset", false, true);
		const char* delay = get_driver_parameter(handle, "vbus_delay_ms",
			NULL, NULL);
		if (delay != NULL) {
			uint32 ms = strtoul(delay, NULL, 10);
			if (ms >= 10 && ms <= 2000)
				usb->vbusDelaySettingMs = ms;
		}
	}
	unload_driver_settings(handle);
}


// #pragma mark - driver


static float
dwc3_k1_supports_device(device_node* parent)
{
	if (!is_fdt_node(parent))
		return 0.0f;

	fdt_device_module_info* module;
	fdt_device* device;
	if (!get_fdt(parent, module, device))
		return 0.0f;

	const char* compatible = matching_compatible(module, device,
		kGlueCompatibles);
	if (compatible == NULL)
		return 0.0f;

	// Already attached (the device manager probes FDT nodes again after
	// the boot volume is mounted).
	{
		device_attr ours[] = {
			{ B_DEVICE_PRETTY_NAME, B_STRING_TYPE, { .string = PRETTY_NAME }},
			{}
		};
		device_node* existing = NULL;
		if (gDeviceManager->get_next_child_node(parent, ours, &existing)
				== B_OK) {
			gDeviceManager->put_node(existing);
			return 0.0f;
		}
	}

	if (!status_okay(module, device)) {
		K1_INFO("%s node not enabled in the device tree\n", compatible);
		return 0.0f;
	}

	bool off = false;
	read_settings(NULL, &off);
	if (off) {
		K1_INFO("controller found (%s) but \"k1_usb off\" in settings: "
			"not attaching\n", compatible);
		return 0.0f;
	}

	// Host only. Vendor DTs put dr_mode on the snps,dwc3 child, mainline on
	// the node itself; both RV2 and Jupiter say "host".
	const char* mode = dr_mode(module, device);
	device_node* child = find_core_child(parent);
	if (child != NULL) {
		fdt_device_module_info* childModule;
		fdt_device* childDevice;
		if (get_fdt(child, childModule, childDevice)) {
			const char* childMode = dr_mode(childModule, childDevice);
			if (childMode != NULL)
				mode = childMode;
		}
		gDeviceManager->put_node(child);
	}
	if (mode != NULL && strcmp(mode, "host") != 0) {
		K1_INFO("controller found (%s) with dr_mode \"%s\": not attaching\n",
			compatible, mode);
		return 0.0f;
	}

	return 0.8f;
}


static void
read_config(device_node* fdtNode, Dwc3K1& usb)
{
	fdt_device_module_info* module;
	fdt_device* device;
	device_node* core = find_core_child(fdtNode);
	device_node* regNode = core != NULL ? core : fdtNode;

	if (get_fdt(regNode, module, device)) {
		uint64 reg, size;
		if (module->get_reg(device, 0, &reg, &size) && reg != 0)
			usb.dwc3Phys = reg;
		uint64 irq;
		if (module->get_interrupt(device, 0, NULL, &irq) && irq != 0)
			usb.irq = (uint32)irq;
	}
	if (core != NULL)
		gDeviceManager->put_node(core);
}


/*!	The xHCI (MIT <usb>xhci, platform attachment) is this node's fixed
	child; it reads xhci/phys, xhci/size and xhci/irq from here. The device
	manager initializes this node (power-up, host mode) before the child.
*/
static status_t
dwc3_k1_register_device(device_node* parent)
{
	Dwc3K1 config;
	read_config(parent, config);

	device_attr attrs[] = {
		{ B_DEVICE_PRETTY_NAME, B_STRING_TYPE, { .string = PRETTY_NAME }},
		{ B_DEVICE_FIXED_CHILD, B_STRING_TYPE,
			{ .string = XHCI_PLATFORM_MODULE_NAME }},
		{ "xhci/phys", B_UINT64_TYPE, { .ui64 = config.dwc3Phys }},
		{ "xhci/size", B_UINT64_TYPE, { .ui64 = kDwc3Size }},
		{ "xhci/irq", B_UINT32_TYPE, { .ui32 = config.irq }},
		{}
	};
	status_t status = gDeviceManager->register_node(parent,
		DWC3_K1_MODULE_NAME, attrs, NULL, NULL);
	K1_INFO("controller found: DWC3 at %#" B_PRIx64 ", PLIC irq %" B_PRIu32
		"; xhci_platform child named: %s\n", config.dwc3Phys, config.irq,
		strerror(status));
	return status;
}


// #pragma mark - bring-up steps


static void
gpio_drive(Dwc3K1& usb, uint32 pin, bool high, const char* what)
{
	if (pin >= 128 || usb.gpio == NULL)
		return;
	vuint32* bank = usb.gpio + kGpioBankOffsets[pin / 32] / 4;
	uint32 bit = 1u << (pin % 32);
	uint32 levelBefore = rd(bank, kGpioPlr), dirBefore = rd(bank, kGpioPdr);

	// level first, then direction, so the pin never glitches the other way
	wr(bank, high ? kGpioPsr : kGpioPcr, bit);
	wr(bank, kGpioSdr, bit);

	K1_INFO("vbus: %s GPIO%" B_PRIu32 " %s -> %s, output (was %s, %s)\n",
		what, pin, (levelBefore & bit) != 0 ? "high" : "low",
		(rd(bank, kGpioPlr) & bit) != 0 ? "high" : "low",
		(dirBefore & bit) != 0 ? "output" : "input",
		(levelBefore & bit) != 0 ? "high" : "low");
}


static int
power_hubs_under(Dwc3K1& usb, device_node* parent)
{
	int hubs = 0;
	for (int c = 0; kHubCompatibles[c] != NULL; c++) {
		device_attr attrs[] = {
			{ "fdt/compatible", B_STRING_TYPE,
				{ .string = kHubCompatibles[c] }},
			{}
		};
		device_node* hub = NULL;
		while (gDeviceManager->get_next_child_node(parent, attrs, &hub)
				== B_OK) {
			fdt_device_module_info* module;
			fdt_device* device;
			if (!get_fdt(hub, module, device) || !status_okay(module, device))
				continue;
			hubs++;
			uint32 delay;
			if (read_u32(module, device, "vbus_delay_ms", delay)
				&& delay > usb.vbusDelayMs && delay <= 1000) {
				usb.vbusDelayMs = delay;
			}
			static const char* const kProps[] = { "hub-gpios", "vbus-gpios" };
			for (int p = 0; p < 2; p++) {
				int length = 0;
				const uint8* cells = (const uint8*)module->get_prop(device,
					kProps[p], &length);
				if (cells == NULL)
					continue;
				// vendor DTs: #gpio-cells = 2 -> <phandle pin flags>
				if (length % 12 != 0) {
					K1_INFO("vbus: %s %s has %d bytes, not <phandle pin "
						"flags> cells; skipped\n", kHubCompatibles[c],
						kProps[p], length);
					continue;
				}
				for (int i = 0; i < length / 12; i++) {
					uint32 pin = be32(cells + i * 12 + 4);
					uint32 flags = be32(cells + i * 12 + 8);
					// flags bit 0 = GPIO_ACTIVE_LOW
					gpio_drive(usb, pin, (flags & 1) == 0, kProps[p]);
				}
			}
		}
	}
	return hubs;
}


/*!	Beacon 12-11 (RV2 under the card U-Boot): fixed regulators that feed the
	board's USB 5 V. Orange Pi's U-Boot DT for the RV2 (also the kernel DT
	Beacon boots it with) has "vcc5v_otg", a regulator-fixed with
	regulator-always-on/boot-on on GPIO126, which Orange Pi's U-Boot drives
	high; Milk-V's card U-Boot (deb1 DT) has no such node and leaves the pin
	alone. Vendor Linux names GPIO126 the OTG port's VBUS. Driving it matches
	the last known-good RV2 state. Only nodes with that exact regulator-name
	are touched; the Jupiter DT has no regulator-fixed node at all.
*/
static int
power_usb_regulators_under(Dwc3K1& usb, device_node* parent)
{
	static const char* const kUsbRegulatorNames[] = { "vcc5v_otg", NULL };
	int count = 0;
	device_attr attrs[] = {
		{ "fdt/compatible", B_STRING_TYPE, { .string = "regulator-fixed" }},
		{}
	};
	device_node* node = NULL;
	while (gDeviceManager->get_next_child_node(parent, attrs, &node) == B_OK) {
		fdt_device_module_info* module;
		fdt_device* device;
		if (!get_fdt(node, module, device) || !status_okay(module, device))
			continue;
		int length = 0;
		const char* name = (const char*)module->get_prop(device,
			"regulator-name", &length);
		if (name == NULL)
			continue;
		bool wanted = false;
		for (int i = 0; kUsbRegulatorNames[i] != NULL; i++) {
			if (strcmp(name, kUsbRegulatorNames[i]) == 0)
				wanted = true;
		}
		if (!wanted)
			continue;
		if (module->get_prop(device, "regulator-always-on", &length) == NULL
			&& module->get_prop(device, "regulator-boot-on", &length)
				== NULL) {
			continue;
		}
		const uint8* cells = (const uint8*)module->get_prop(device, "gpio",
			&length);
		if (cells == NULL || length != 12) {
			K1_SUMMARY("vbus: regulator %s has no <phandle pin flags> gpio; "
				"skipped\n", name);
			continue;
		}
		// regulator-fixed: active high only with enable-active-high
		bool activeHigh = module->get_prop(device, "enable-active-high",
			&length) != NULL;
		uint32 pin = be32(cells + 4);
		gpio_drive(usb, pin, activeHigh, name);
		K1_SUMMARY("vbus: regulator %s (always-on in the DT) GPIO%" B_PRIu32
			" driven %s\n", name, pin, activeHigh ? "high" : "low");
		count++;
	}
	return count;
}


/*!	Drives every "hub-gpios"/"vbus-gpios" pin of the vendor usb-hub nodes
	to its active level (what vendor U-Boot does; the Jupiter DT even asks
	U-Boot to switch them off before the OS starts). The nodes sit under the
	DT root; every FDT ancestor of the glue node is searched, so it does not
	matter whether the glue is under "/" or "/soc".
*/
static void
power_hubs(Dwc3K1& usb, device_node* ownNode)
{
	int hubs = 0;
	device_node* current = gDeviceManager->get_parent_node(ownNode);
		// the glue's FDT node
	while (current != NULL && is_fdt_node(current)) {
		device_node* parent = gDeviceManager->get_parent_node(current);
		if (parent == NULL || !is_fdt_node(parent)) {
			if (parent != NULL)
				gDeviceManager->put_node(parent);
			break;
		}
		hubs += power_hubs_under(usb, parent);
		power_usb_regulators_under(usb, parent);
		gDeviceManager->put_node(current);
		current = parent;
	}
	if (current != NULL)
		gDeviceManager->put_node(current);
	if (hubs == 0)
		K1_INFO("vbus: no usb-hub nodes in the device tree, GPIOs left alone\n");
}


static void
log_apmu(Dwc3K1& usb, const char* when)
{
	uint32 ctrl = rd(usb.apmu, kApmuUsbClkResCtrl);
	K1_INFO("clock/reset %s: APMU usb %#010" B_PRIx32 " (usb30 clk %s, rst "
		"ahb/vcc/phy %s/%s/%s; axi clk %s rst %s), phy sel %#010" B_PRIx32
		" (combo PHY %s), pcie0 %#010" B_PRIx32 " (global rst %s, app hold "
		"%s)\n", when, ctrl,
		(ctrl & kUsb30Clk) != 0 ? "on" : "off",
		(ctrl & kUsb30AhbRstn) != 0 ? "off" : "ON",
		(ctrl & kUsb30VccRstn) != 0 ? "off" : "ON",
		(ctrl & kUsb30PhyRstn) != 0 ? "off" : "ON",
		(ctrl & kUsbAxiClk) != 0 ? "on" : "off",
		(ctrl & kUsbAxiRstn) != 0 ? "off" : "ON",
		rd(usb.apmu, kApmuUsbPhyCtrl0),
		(rd(usb.apmu, kApmuUsbPhyCtrl0) & kComboPhySelUsb3) != 0
			? "USB 3" : "PCIe",
		rd(usb.apmu, kApmuPcie0ClkResCtrl),
		(rd(usb.apmu, kApmuPcie0ClkResCtrl) & kPcie0GlobalRst) != 0
			? "ON" : "off",
		(rd(usb.apmu, kApmuPcie0ClkResCtrl) & kPcieAppHoldPhyRst) != 0
			? "ON" : "off");
}


static bool
dwc3_accessible(Dwc3K1& usb)
{
	uint32 ctrl = rd(usb.apmu, kApmuUsbClkResCtrl);
	return (ctrl & kUsb30Clk) != 0 && (ctrl & kUsb30Rstn) == kUsb30Rstn;
}


//!	If firmware left the xHCI running, stop it before the reset cycle so
//	no bus master is mid-transfer when its reset is asserted.
static void
halt_firmware_xhci(Dwc3K1& usb)
{
	uint32 capLength = rd(usb.dwc3, kXhciCapLength) & 0xff;
	uint32 snpsid = rd(usb.dwc3, kGsnpsid);
	if (capLength == 0 || capLength > 0x80) {
		K1_INFO("firmware state: GSNPSID %#010" B_PRIx32 ", CAPLENGTH %#"
			B_PRIx32 " (not plausible, no halt)\n", snpsid, capLength);
		return;
	}
	vuint32* op = usb.dwc3 + capLength / 4;
	uint32 cmd = rd(op, kXhciUsbCmd), sts = rd(op, kXhciUsbSts);
	K1_INFO("firmware state: GSNPSID %#010" B_PRIx32 ", GCTL %#010" B_PRIx32
		", USBCMD %#010" B_PRIx32 ", USBSTS %#010" B_PRIx32 " (%s)\n", snpsid,
		rd(usb.dwc3, kGctl), cmd, sts,
		(cmd & kXhciCmdRun) != 0 ? "running" : "stopped");
	if ((cmd & kXhciCmdRun) == 0)
		return;
	wr(op, kXhciUsbCmd, cmd & ~kXhciCmdRun);
	bigtime_t took;
	bool halted = poll_bits(op, kXhciUsbSts, kXhciStsHalted, kXhciStsHalted,
		20000, &took);
	K1_INFO("firmware xHCI %s after %" B_PRId64 " us (USBSTS %#010" B_PRIx32
		")\n", halted ? "halted" : "did NOT halt", took, rd(op, kXhciUsbSts));
}


static void
dwc3_phy_setup(Dwc3K1& usb)
{
	// dwc3_ss_phy_setup(): K1 DT quirks dis_u3_susphy, dis_rxdet_inp3,
	// dis-del-phy-power-chg.
	uint32 before3 = rd(usb.dwc3, kGusb3PipeCtl0);
	uint32 pipe = before3 & ~(kU3PipeUxExitPx | kU3PipeSusPhy
		| kU3PipeDepoChange);
	pipe |= kU3PipeDisRxDetInP3;
	wr(usb.dwc3, kGusb3PipeCtl0, pipe);

	// dwc3_hs_phy_setup(): UTMI 8-bit (phy_type "utmi"), SUSPHY off
	// (dis_u2_susphy), ENBLSLPM off (dis_enblslpm), U2_FREECLK_EXISTS off
	// (dis-u2-freeclk-exists, mainline DT).
	uint32 before2 = rd(usb.dwc3, kGusb2PhyCfg0);
	uint32 cfg = before2 & ~(kU2CfgUlpiUtmiSel | kU2CfgPhyIf16
		| kU2CfgUsbTrdTimMask | kU2CfgSusPhy | kU2CfgEnblSlpm
		| kU2CfgFreeclkExists);
	cfg |= kU2CfgUsbTrdTimUtmi8;
	wr(usb.dwc3, kGusb2PhyCfg0, cfg);

	K1_INFO("dwc3 phy cfg: GUSB3PIPECTL %#010" B_PRIx32 " -> %#010" B_PRIx32
		", GUSB2PHYCFG %#010" B_PRIx32 " -> %#010" B_PRIx32 "\n", before3,
		rd(usb.dwc3, kGusb3PipeCtl0), before2, rd(usb.dwc3, kGusb2PhyCfg0));
}


static void
usb2_phy_init(Dwc3K1& usb)
{
	uint32 before = rd(usb.usb2Phy, kU2RstModeCtrl);
	// "make sure the usb controller is not under reset process"
	spin(200);
	wr(usb.usb2Phy, kU2PllDivCfg, kU2PllDivValue);
	bigtime_t took;
	bool ready = poll_bits(usb.usb2Phy, kU2RstModeCtrl, kU2PllReady,
		kU2PllReady, 50000, &took);
	if (!ready) {
		// The vendor DT says "pll-lock-bypass"; go on, but say so.
		ERROR("usb2 phy: PLL not ready after %" B_PRId64 " us (ctrl %#010"
			B_PRIx32 "), continuing\n", took, rd(usb.usb2Phy, kU2RstModeCtrl));
	}
	wr(usb.usb2Phy, kU2RstModeCtrl, kU2FsLineTxMode | kU2HsLineTxMode
		| kU2ClkPllEn | kU2ClkCdrEn | kU2ClkMacEn | kU2PllRstn | kU2CdrRstn
		| kU2MacRstn);
	wr(usb.usb2Phy, kU2HstxpHwCtrl, kU2HstxpRstn | kU2ClkHstxpEn
		| kU2HstxpMode);
	update(usb.usb2Phy, kU2TxHostCtrl, kU2HostDiscAutoClr, kU2HostDiscAutoClr);
	K1_INFO("usb2 phy: ctrl %#010" B_PRIx32 " -> %#010" B_PRIx32 ", PLL %s "
		"(%" B_PRId64 " us), div cfg %#010" B_PRIx32 "\n", before,
		rd(usb.usb2Phy, kU2RstModeCtrl), ready ? "ready" : "NOT ready", took,
		rd(usb.usb2Phy, kU2PllDivCfg));
}


static status_t
combo_phy_init_usb3(Dwc3K1& usb)
{
	uint32 clkBefore = rd(usb.comboPhy, kCpClkCfg);
	uint32 rcal = rd(usb.comboPhy, kCpRcalResult);

	// k1_pcie_phy_init_usb()
	update(usb.apmu, kApmuUsbPhyCtrl0, kComboPhySelUsb3, kComboPhySelUsb3);
	wr(usb.comboPhy, kCpUsb3TestCtrl, 0);

	// k1_pcie_phy_pll_prepare() for USB mode
	update(usb.comboPhy, kCpClkCfg, kCpTimerAdjMask, kCpTimerAdjUsb);
	update(usb.comboPhy, kCpPll1, kCpSscDepMask, kCpSscDep5000ppm);
	update(usb.comboPhy, kCpPll1, kCpRef100Wssc | kCpFrefSelMask, kCpFref24M);
	update(usb.comboPhy, kCpClkCfg, kCpSwPhyInitDone, kCpSwPhyInitDone);

	bigtime_t took;
	bool locked = poll_bits(usb.comboPhy, kCpClkCfg, kCpPllReady, kCpPllReady,
		500000, &took);
	K1_INFO("usb3 combo phy: clk cfg %#010" B_PRIx32 " -> %#010" B_PRIx32
		", pll1 %#010" B_PRIx32 ", rcal %#010" B_PRIx32 " (%s), PLL %s after %"
		B_PRId64 " us\n", clkBefore, rd(usb.comboPhy, kCpClkCfg),
		rd(usb.comboPhy, kCpPll1), rcal,
		(rcal & kCpRTuneDone) != 0 ? "tuned" : "not tuned",
		locked ? "locked" : "NOT locked", took);
	return locked ? B_OK : B_TIMED_OUT;
}


static status_t
dwc3_k1_power_up(Dwc3K1& usb)
{
	usb.apmu = usb.Map(kApmuPagePhys, B_PAGE_SIZE, "dwc3_k1 apmu");
	usb.dwc3 = usb.Map(usb.dwc3Phys, kDwc3Size, "dwc3_k1 dwc3");
	usb.usb2Phy = usb.Map(kUsb2PhyPhys, B_PAGE_SIZE, "dwc3_k1 usb2 phy");
	usb.comboPhy = usb.Map(kComboPhyPhys, B_PAGE_SIZE, "dwc3_k1 combo phy");
	usb.gpio = usb.Map(kGpioPhys, B_PAGE_SIZE, "dwc3_k1 gpio");
	if (usb.apmu == NULL || usb.dwc3 == NULL || usb.usb2Phy == NULL
		|| usb.comboPhy == NULL || usb.gpio == NULL) {
		return B_NO_MEMORY;
	}
	usb.apmu += kApmuOffset / 4;

	K1_INFO("bring-up: DWC3 %#" B_PRIx64 ", USB 2 PHY %#x, combo PHY %#x, "
		"irq %" B_PRIu32 "%s\n", usb.dwc3Phys, kUsb2PhyPhys, kComboPhyPhys,
		usb.irq, usb.noReset ? ", k1_usb_no_reset (keep firmware state)" : "");
	log_apmu(usb, "at entry");

	// 1. A controller firmware left powered: look, and stop a running xHCI.
	//    Its registers are only touched with its clock on and out of reset
	//    (a clock-gated MMIO access can hang the K1 bus).
	bool firmwareRunning = dwc3_accessible(usb);
	if (firmwareRunning)
		halt_firmware_xhci(usb);
	else
		K1_INFO("firmware state: DWC3 clock off or in reset, not read\n");

	// 2. Hub power / VBUS.
	power_hubs(usb, usb.ownNode);

	// 3. Combo PHY out of its global reset, app hold off (phy-k1-pcie.c
	//    probe), so the USB 3 side works without the PCIe driver.
	update(usb.apmu, kApmuPcie0ClkResCtrl, kPcie0GlobalRst | kPcieAppHoldPhyRst,
		0);

	// 4. DWC3 clock and reset cycle (dwc3-generic-plat.c, reset-delay 2).
	update(usb.apmu, kApmuUsbClkResCtrl, kUsb30Clk, kUsb30Clk);
	if (!usb.noReset || !firmwareRunning) {
		update(usb.apmu, kApmuUsbClkResCtrl, kUsb30Rstn, 0);
		spin(10);
		update(usb.apmu, kApmuUsbClkResCtrl, kUsb30Rstn, kUsb30Rstn);
		spin(100);
	}
	log_apmu(usb, "after clock/reset");
	if (!dwc3_accessible(usb)) {
		ERROR("DWC3 clock/reset bits did not stick, giving up\n");
		return B_ERROR;
	}

	uint32 snpsid = rd(usb.dwc3, kGsnpsid);
	if ((snpsid >> 16) != 0x5533 && (snpsid >> 16) != 0x3331
		&& (snpsid >> 16) != 0x3332) {
		ERROR("unexpected GSNPSID %#010" B_PRIx32 " (want 0x5533xxxx), "
			"giving up\n", snpsid);
		return B_ERROR;
	}
	K1_INFO("DWC3 GSNPSID %#010" B_PRIx32 " (core revision %#06" B_PRIx32
		"), GCTL %#010" B_PRIx32 "\n", snpsid, snpsid & 0xffff,
		rd(usb.dwc3, kGctl));

	// 5. DWC3 PHY interface setup, then the PHYs (dwc3_core_init order).
	dwc3_phy_setup(usb);
	if (!usb.noReset || !firmwareRunning) {
		usb2_phy_init(usb);
		if (combo_phy_init_usb3(usb) != B_OK) {
			ERROR("usb3 combo phy PLL did not lock; USB 2 devices may still "
				"work\n");
		}
	} else
		K1_INFO("PHYs kept as firmware set them (k1_usb_no_reset)\n");

	// 6. Global control: host role (dwc3_set_prtcap), no scale-down,
	//    host IN auto-retry (dwc3_core_init), TX IPGAP line check off
	//    (vendor DT snps,dis-tx-ipgap-linecheck-quirk; cores >= 2.50a).
	uint32 gctl = rd(usb.dwc3, kGctl);
	wr(usb.dwc3, kGctl, (gctl & ~(kGctlPrtcapMask | kGctlScaledownMask))
		| kGctlPrtcapHost);
	update(usb.dwc3, kGuctl, kGuctlHstinAutoRetry, kGuctlHstinAutoRetry);
	if ((snpsid & 0xffff) >= 0x250a && (snpsid >> 16) == 0x5533) {
		update(usb.dwc3, kGuctl1, kGuctl1TxIpgapLinecheckDis,
			kGuctl1TxIpgapLinecheckDis);
	}
	K1_INFO("DWC3 host mode: GCTL %#010" B_PRIx32 " -> %#010" B_PRIx32
		", GUCTL %#010" B_PRIx32 ", GUCTL1 %#010" B_PRIx32 "\n", gctl,
		rd(usb.dwc3, kGctl), rd(usb.dwc3, kGuctl), rd(usb.dwc3, kGuctl1));

	// 7. Let VBUS and the board hub come up before the xHCI resets ports.
	//    0.7.1b: default 300 ms (was 100). The working m2-m8 images printed
	//    ~10 synchronous serial lines plus 50 ms heartbeats between hub
	//    power-on and this point, so the hub really had ~250 ms; with the
	//    traces off (0.7.1) only the 100 ms remained and no USB device
	//    showed up on the Orange Pi RV2. The Milk-V Jupiter vendor U-Boot
	//    DT asks for vbus_delay_ms = <250> on the same hub node.
	uint32 vbusMs = kDefaultVbusDelayMs;
	if (usb.vbusDelayMs > vbusMs)
		vbusMs = usb.vbusDelayMs;
	if (usb.vbusDelaySettingMs != 0)
		vbusMs = usb.vbusDelaySettingMs;
	bigtime_t vbusDelay = vbusMs * 1000LL;
	snooze(vbusDelay);

	uint32 capLength = rd(usb.dwc3, kXhciCapLength);
	uint32 params1 = rd(usb.dwc3, kXhciHcsParams1);
	K1_SUMMARY("xHCI ready for the platform driver: version %#06" B_PRIx32
		", CAPLENGTH %#" B_PRIx32 ", %" B_PRIu32 " ports, %" B_PRIu32
		" slots (waited %" B_PRId64 " ms for VBUS)\n", capLength >> 16,
		capLength & 0xff, params1 >> 24, params1 & 0xff, vbusDelay / 1000);
	return B_OK;
}


// #pragma mark - one-time state dump (Beacon 12-11, RV2 under the card U-Boot)


//!	pinctrl-k1.c spacemit_k1_pin_to_offset() (MFPR order), as in sdhci_k1.
static uint32
k1_pad_offset(uint32 pin)
{
	uint32 offset = 0;
	if (pin <= 85)
		offset = pin + 1;
	else if (pin <= 92)
		offset = pin + 37;
	else if (pin <= 97)
		offset = pin + 24;
	else if (pin == 98)
		offset = 93;
	else if (pin == 99)
		offset = 92;
	else if (pin == 100)
		offset = 91;
	else if (pin == 101)
		offset = 90;
	else if (pin == 102)
		offset = 95;
	else if (pin == 103)
		offset = 94;
	else if (pin <= 110)
		offset = pin + 6;
	else if (pin <= 127)
		offset = pin + 20;
	return offset << 2;
}


/*!	Read-only dump of everything that tells "hub unpowered" from "PHY not
	running" from "pin not in GPIO function": APMU USB clock/reset words, the
	DWC3 PHY interface and link registers, the USB 2 PHY and combo PHY
	registers Linux/U-Boot program, and level, direction and pad (MFPR)
	of every GPIO either U-Boot DT ties to K1 USB power (RV2: 79, 123, 126;
	Jupiter: 97, 123, 124; 116 = RV2 vcc3v3_pcie for comparison). At most
	two dumps per boot (after bring-up, and once if nothing has connected
	3 s later); only called after the bring-up has turned the clocks on.
	Pad word: bits 2:0 mux (GPIO = 0 on these pins, 1 on DVL1/GPIO97),
	15:13 pull (6 up, 5 down, 0 off), 12:10/11 drive strength.
*/
static void
dwc3_k1_dump_state(phys_addr_t dwc3Phys, const char* when)
{
	static int32 sDumps = 0;
	if (atomic_add(&sDumps, 1) >= 2)
		return;

	void* virt[5] = {};
	area_id areas[5];
	const phys_addr_t phys[5] = { kApmuPagePhys, dwc3Phys, kUsb2PhyPhys,
		kComboPhyPhys, kGpioPhys };
	const size_t sizes[5] = { B_PAGE_SIZE, kDwc3Size, B_PAGE_SIZE,
		B_PAGE_SIZE, B_PAGE_SIZE };
	bool ok = true;
	for (int i = 0; i < 5; i++) {
		areas[i] = map_physical_memory("dwc3_k1 diag", phys[i], sizes[i],
			B_ANY_KERNEL_ADDRESS, B_KERNEL_READ_AREA, &virt[i]);
		if (areas[i] < 0)
			ok = false;
	}
	void* padVirt = NULL;
	area_id padArea = map_physical_memory("dwc3_k1 diag pads", kPinctrlPhys,
		B_PAGE_SIZE, B_ANY_KERNEL_ADDRESS, B_KERNEL_READ_AREA, &padVirt);

	if (ok) {
		vuint32* apmu = (vuint32*)virt[0] + kApmuOffset / 4;
		vuint32* dwc3 = (vuint32*)virt[1];
		vuint32* u2 = (vuint32*)virt[2];
		vuint32* cp = (vuint32*)virt[3];
		vuint32* gpio = (vuint32*)virt[4];

		K1_SUMMARY("diag %s: APMU usb %#010" B_PRIx32 " physel %#010" B_PRIx32
			" pcie0 %#010" B_PRIx32 "; DWC3 GCTL %#010" B_PRIx32 " GSTS %#010"
			B_PRIx32 " GUSB2PHYCFG %#010" B_PRIx32 " GUSB3PIPECTL %#010"
			B_PRIx32 " LTSSM %#010" B_PRIx32 " LNMCC %#010" B_PRIx32 "\n", when,
			rd(apmu, kApmuUsbClkResCtrl), rd(apmu, kApmuUsbPhyCtrl0),
			rd(apmu, kApmuPcie0ClkResCtrl), rd(dwc3, kGctl), rd(dwc3, 0xc118),
			rd(dwc3, kGusb2PhyCfg0), rd(dwc3, kGusb3PipeCtl0),
			rd(dwc3, 0xc164), rd(dwc3, 0xc168));
		K1_SUMMARY("diag %s: usb2 phy 00 %#06" B_PRIx32 " 04 %#06" B_PRIx32
			" (pll %s) 08 %#06" B_PRIx32 " 0c %#06" B_PRIx32 " 10 %#06" B_PRIx32
			" 14 %#06" B_PRIx32 " 18 %#06" B_PRIx32 " 1c %#06" B_PRIx32 " 20 %#06"
			B_PRIx32 " 34 %#06" B_PRIx32 " 88 %#06" B_PRIx32 " 98 %#06" B_PRIx32
			"\n", when, rd(u2, 0x00), rd(u2, 0x04),
			(rd(u2, 0x04) & kU2PllReady) != 0 ? "ready" : "NOT ready",
			rd(u2, 0x08), rd(u2, 0x0c), rd(u2, 0x10), rd(u2, 0x14),
			rd(u2, 0x18), rd(u2, 0x1c), rd(u2, 0x20), rd(u2, 0x34),
			rd(u2, 0x88), rd(u2, 0x98));
		K1_SUMMARY("diag %s: combo phy 08 %#010" B_PRIx32 " (pll %s) 18 %#010"
			B_PRIx32 " 48 %#010" B_PRIx32 " 68 %#010" B_PRIx32 " 84 %#010"
			B_PRIx32 " (U-Boot writes 08=0x97c 18=0 48=0x603a2276 68=0)\n",
			when, rd(cp, kCpClkCfg),
			(rd(cp, kCpClkCfg) & kCpPllReady) != 0 ? "locked" : "NOT locked",
			rd(cp, 0x18), rd(cp, kCpPll1), rd(cp, kCpUsb3TestCtrl),
			rd(cp, kCpRcalResult));

		static const uint32 kPins[] = { 79, 97, 116, 123, 124, 126 };
		char line[256];
		int pos = 0;
		for (size_t i = 0; i < sizeof(kPins) / sizeof(kPins[0]); i++) {
			uint32 pin = kPins[i];
			vuint32* bank = gpio + kGpioBankOffsets[pin / 32] / 4;
			uint32 bit = 1u << (pin % 32);
			uint32 pad = padVirt != NULL
				? rd((vuint32*)padVirt, k1_pad_offset(pin)) : 0;
			pos += snprintf(line + pos, sizeof(line) - pos,
				" GPIO%" B_PRIu32 " %u %s pad %#06" B_PRIx32 ";", pin,
				(rd(bank, kGpioPlr) & bit) != 0 ? 1 : 0,
				(rd(bank, kGpioPdr) & bit) != 0 ? "out" : "in", pad);
			if (pos >= (int)sizeof(line))
				break;
		}
		K1_SUMMARY("diag %s: pins (level dir pad):%s\n", when, line);
	} else
		ERROR("diag %s: cannot map the registers\n", when);

	for (int i = 0; i < 5; i++) {
		if (areas[i] >= 0)
			delete_area(areas[i]);
	}
	if (padArea >= 0)
		delete_area(padArea);
}


// Beacon 0.7.1c: a one-shot status poll for the "no USB devices" hunt.
// Once a second for 12 s after bring-up it prints both root PORTSC
// registers, USBCMD/USBSTS (EINT bit 3, PCD bit 4), interrupter 0 IMAN
// (IP bit 0, IE bit 1), the DWC3 USB 3 LTSSM state (GDBGLTSSM) and the
// levels of the RV2 hub/VBUS GPIOs 79 and 123. Read-only; its own
// mappings; ends by itself. "status_poll off" in
// ~/config/settings/kernel/drivers/dwc3_k1 turns it off.
static bool
dwc3_k1_status_poll_enabled()
{
	void* handle = load_driver_settings("dwc3_k1");
	if (handle == NULL)
		return true;
	bool enabled = get_driver_boolean_parameter(handle, "status_poll", true,
		true);
	unload_driver_settings(handle);
	return enabled;
}


static status_t
dwc3_k1_status_poll(void* data)
{
	phys_addr_t dwc3Phys = (phys_addr_t)(addr_t)data;
	void* dwc3Virt = NULL;
	void* gpioVirt = NULL;
	area_id dwc3Area = map_physical_memory("dwc3_k1 status poll", dwc3Phys,
		kDwc3Size, B_ANY_KERNEL_ADDRESS, B_KERNEL_READ_AREA, &dwc3Virt);
	area_id gpioArea = map_physical_memory("dwc3_k1 status poll gpio",
		kGpioPhys, B_PAGE_SIZE, B_ANY_KERNEL_ADDRESS, B_KERNEL_READ_AREA,
		&gpioVirt);
	if (dwc3Area >= 0 && gpioArea >= 0) {
		vuint32* dwc3 = (vuint32*)dwc3Virt;
		vuint32* gpio = (vuint32*)gpioVirt;
		uint32 capLength = rd(dwc3, kXhciCapLength) & 0xff;
		uint32 rtsOff = rd(dwc3, 0x18) & ~0x1fu;
		uint32 ports = rd(dwc3, kXhciHcsParams1) >> 24;
		for (int32 i = 1; i <= 12; i++) {
			snooze(1000000);
			uint32 portsc0 = rd(dwc3, capLength + 0x400);
			uint32 portsc1 = ports > 1 ? rd(dwc3, capLength + 0x410) : 0;
			uint32 usbCmd = rd(dwc3, capLength + kXhciUsbCmd);
			uint32 usbSts = rd(dwc3, capLength + kXhciUsbSts);
			uint32 iman = rd(dwc3, rtsOff + 0x20);
			uint32 ltssm = rd(dwc3, 0xc164);
			// GPIO bank 2 (79 = bit 15) at +0x8, bank 3 (123 = bit 27)
			// at +0x100; level register at +0 of each bank.
			uint32 bank2 = rd(gpio, 0x8);
			uint32 bank3 = rd(gpio, 0x100);
			K1_SUMMARY("poll %" B_PRId32 "s: PORTSC %#010" B_PRIx32 " %#010"
				B_PRIx32 " (ccs %u/%u, pp %u/%u, pls %u/%u), USBCMD %#"
				B_PRIx32 ", USBSTS %#" B_PRIx32 " (eint %u, pcd %u), IMAN %#"
				B_PRIx32 ", LTSSM %#010" B_PRIx32 " (state %u), GPIO79 %u, "
				"GPIO123 %u\n", i, portsc0, portsc1, portsc0 & 1,
				portsc1 & 1, (portsc0 >> 9) & 1, (portsc1 >> 9) & 1,
				(portsc0 >> 5) & 0xf, (portsc1 >> 5) & 0xf, usbCmd, usbSts,
				(usbSts >> 3) & 1, (usbSts >> 4) & 1, iman, ltssm,
				(ltssm >> 22) & 0xf, (bank2 >> 15) & 1, (bank3 >> 27) & 1);
			if (i == 3 && (portsc0 & 1) == 0 && (portsc1 & 1) == 0)
				dwc3_k1_dump_state(dwc3Phys, "no connect at 3 s");
		}
	} else
		ERROR("status poll: cannot map the registers\n");
	if (dwc3Area >= 0)
		delete_area(dwc3Area);
	if (gpioArea >= 0)
		delete_area(gpioArea);
	return B_OK;
}


static status_t
dwc3_k1_init_driver(device_node* node, void** cookie)
{
	Dwc3K1* usb = new(std::nothrow) Dwc3K1();
	if (usb == NULL)
		return B_NO_MEMORY;

	usb->ownNode = node;
	device_node* fdtNode = gDeviceManager->get_parent_node(node);
	read_config(fdtNode, *usb);
	gDeviceManager->put_node(fdtNode);
	read_settings(usb, NULL);

	status_t status = dwc3_k1_power_up(*usb);
	if (status != B_OK) {
		ERROR("bring-up failed: %s; no USB on this controller\n",
			strerror(status));
		delete usb;
		return status;
	}
	*cookie = usb;
	dwc3_k1_dump_state(usb->dwc3Phys, "after bring-up");
	if (dwc3_k1_status_poll_enabled()) {
		thread_id poll = spawn_kernel_thread(dwc3_k1_status_poll,
			"dwc3_k1 status poll", B_LOW_PRIORITY,
			(void*)(addr_t)usb->dwc3Phys);
		if (poll >= 0)
			resume_thread(poll);
	}
	return B_OK;
}


static void
dwc3_k1_uninit_driver(void* cookie)
{
	delete (Dwc3K1*)cookie;
}


static driver_module_info gDwc3K1Module = {
	{
		DWC3_K1_MODULE_NAME,
		0,
		NULL
	},
	dwc3_k1_supports_device,
	dwc3_k1_register_device,
	dwc3_k1_init_driver,
	dwc3_k1_uninit_driver,
	NULL,	// register_child_devices: the xHCI is a fixed child
	NULL,	// rescan
	NULL,	// removed
};


_EXPORT module_dependency module_dependencies[] = {
	{ B_DEVICE_MANAGER_MODULE_NAME, (module_info**)&gDeviceManager },
	{}
};


_EXPORT module_info* modules[] = {
	(module_info*)&gDwc3K1Module,
	NULL
};
