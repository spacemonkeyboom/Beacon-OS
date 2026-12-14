/*
 * SPDX-License-Identifier: ISC
 *
 * PHY specifics for the Beacon K1 EMAC driver: Motorcomm YT8531 (Orange Pi
 * RV2 per the mainline DT) and Realtek RTL8211F (named by the RV2 vendor
 * U-Boot DT, "ethernet-phy-id001c.c916"). The PHY is identified by its ID
 * registers at run time; both paths exist because the two DTs disagree.
 *
 * YT8531 RGMII delay programming follows OpenBSD sys/dev/mii/ytphy.c
 * (ytphy_yt8521_init; ISC licence):
 *   Copyright (c) 2001 Theo de Raadt
 *   Copyright (c) 2023 Mark Kettenis <kettenis@openbsd.org>
 *
 *   Permission to use, copy, modify, and distribute this software for any
 *   purpose with or without fee is hereby granted, provided that the above
 *   copyright notice and this permission notice appear in all copies.
 *
 *   THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 *   WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 *   MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 *   ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 *   WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 *   ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 *   OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 *
 * Register facts used without copying code: YT8531 sleep control (ext 0x27
 * bit 15, the mainline "motorcomm,auto-sleep-disabled" property) and the
 * specific status register 0x11; RTL8211F page 0xd08 registers 0x11 bit 8
 * (TX delay) and 0x15 bit 3 (RX delay) and PHY status register 0x1a (as in
 * OpenBSD rgephy.c, Linux realtek and vendor U-Boot realtek.c).
 *
 * Beacon parts: Copyright 2026, The Beacon Project, MIT licence.
 */


#include "K1Emac.h"


// Beacon M9: bring-up traces only with "verbose on" in
// ~/config/settings/kernel/drivers/k1_emac; SUMMARY and ERROR lines always.
extern "C" bool k1_emac_verbose(void);
#define SUMMARY(x...)	dprintf("K1: eth: " x)
#define INFO(x...)	do { if (k1_emac_verbose()) dprintf("K1: eth: " x); } while (false)


enum {
	kYtPhyId8531		= 0x4f51e91b,
	kYtPhyId8531S		= 0x4f51e91a,
	kRtlPhyId8211F		= 0x001cc916,

	// Motorcomm extended registers through 0x1e (address) / 0x1f (data)
	kYtExtAddr			= 0x1e,
	kYtExtData			= 0x1f,
	kYtSpecStatus		= 0x11,
	kYtExtSleepCtrl		= 0x27,
	kYtSleepSw			= 1u << 15,
	kYtExtChipConfig	= 0xa001,
	kYtRxcDlyEn			= 1u << 8,
	kYtExtRgmiiConfig1	= 0xa003,
	kYtRxDelayShift		= 10,
	kYtRxDelayMask		= 0xfu << 10,
	kYtTxDelayShift		= 0,
	kYtTxDelayMask		= 0xfu << 0,

	kYtStatusDuplex		= 1u << 13,
	kYtStatusSpeedShift	= 14,
	kYtStatusResolved	= 1u << 11,

	// Realtek RTL8211F
	kRtlPageSelect		= 0x1f,
	kRtlPageMii			= 0x0d08,
	kRtlMiiCr1			= 0x11,
	kRtlTxDelayEn		= 0x0100,
	kRtlMiiCr2			= 0x15,
	kRtlRxDelayEn		= 0x0008,
	kRtlPhyStatus		= 0x1a,
	kRtlStatusLink		= 0x0004,
	kRtlStatusDuplex	= 0x0008,
	kRtlStatusSpeedMask	= 0x0030,
	kRtlStatusSpeed1000	= 0x0020,
	kRtlStatusSpeed100	= 0x0010,
};


int32
k1_phy_kind(uint32 phyId)
{
	if (phyId == kYtPhyId8531 || phyId == kYtPhyId8531S)
		return kPhyYt8531;
	if ((phyId & 0xfffffff0) == (kRtlPhyId8211F & 0xfffffff0))
		return kPhyRtl8211f;
	return kPhyGeneric;
}


const char*
k1_phy_kind_name(int32 kind)
{
	switch (kind) {
		case kPhyYt8531:
			return "Motorcomm YT8531";
		case kPhyRtl8211f:
			return "Realtek RTL8211F";
		default:
			return "unknown, generic MII";
	}
}


static int32
yt_read_ext(K1EmacDevice* device, int32 phy, uint16 reg)
{
	if (device->MdioWrite(phy, kYtExtAddr, reg) != B_OK)
		return -1;
	return device->MdioRead(phy, kYtExtData);
}


static void
yt_write_ext(K1EmacDevice* device, int32 phy, uint16 reg, uint16 value)
{
	if (device->MdioWrite(phy, kYtExtAddr, reg) == B_OK)
		device->MdioWrite(phy, kYtExtData, value);
}


static int32
rtl_read_paged(K1EmacDevice* device, int32 phy, uint16 page, int32 reg)
{
	int32 old = device->MdioRead(phy, kRtlPageSelect);
	device->MdioWrite(phy, kRtlPageSelect, page);
	int32 value = device->MdioRead(phy, reg);
	device->MdioWrite(phy, kRtlPageSelect, old >= 0 ? (uint16)old : 0);
	return value;
}


static void
rtl_write_paged(K1EmacDevice* device, int32 phy, uint16 page, int32 reg,
	uint16 value)
{
	int32 old = device->MdioRead(phy, kRtlPageSelect);
	device->MdioWrite(phy, kRtlPageSelect, page);
	device->MdioWrite(phy, reg, value);
	device->MdioWrite(phy, kRtlPageSelect, old >= 0 ? (uint16)old : 0);
}


void
k1_phy_log_state(K1EmacDevice* device, int32 phy, int32 kind,
	const char* when)
{
	if (kind == kPhyYt8531) {
		int32 addr = device->MdioRead(phy, kYtExtAddr);
		int32 chip = yt_read_ext(device, phy, kYtExtChipConfig);
		int32 rgmii = yt_read_ext(device, phy, kYtExtRgmiiConfig1);
		int32 sleep = yt_read_ext(device, phy, kYtExtSleepCtrl);
		if (addr >= 0)
			device->MdioWrite(phy, kYtExtAddr, (uint16)addr);
		INFO("%s: YT8531 %s: chip_config(a001) %#06" B_PRIx32 " (rxc delay "
			"%s), rgmii_config1(a003) %#06" B_PRIx32 " (rx delay sel %" B_PRId32
			", tx delay sel %" B_PRId32 ", 150 ps units), sleep(27) %#06"
			B_PRIx32 " (auto sleep %s)\n", device->Name(), when, chip,
			chip >= 0 && (chip & kYtRxcDlyEn) != 0 ? "1.9 ns on" : "off",
			rgmii, rgmii >= 0 ? (rgmii & kYtRxDelayMask) >> kYtRxDelayShift : -1,
			rgmii >= 0 ? (rgmii & kYtTxDelayMask) >> kYtTxDelayShift : -1,
			sleep, sleep >= 0 && (sleep & kYtSleepSw) != 0 ? "on" : "off");
	} else if (kind == kPhyRtl8211f) {
		int32 cr1 = rtl_read_paged(device, phy, kRtlPageMii, kRtlMiiCr1);
		int32 cr2 = rtl_read_paged(device, phy, kRtlPageMii, kRtlMiiCr2);
		INFO("%s: RTL8211F %s: page d08 reg 11 %#06" B_PRIx32 " (tx delay %s),"
			" reg 15 %#06" B_PRIx32 " (rx delay %s)\n", device->Name(), when,
			cr1, cr1 >= 0 && (cr1 & kRtlTxDelayEn) != 0 ? "on" : "off", cr2,
			cr2 >= 0 && (cr2 & kRtlRxDelayEn) != 0 ? "on" : "off");
	}
}


static void
yt8531_set_delays(K1EmacDevice* device, int32 phy, bool rxid, bool txid,
	const K1EmacConfig& config)
{
	// OpenBSD ytphy_yt8521_init(): default 1950 ps each way when the PHY
	// adds the delay, 0 otherwise; a value of 1900 + n * 150 ps uses the
	// fixed 1.9 ns RXC delay plus n steps.
	uint32 rxDelay = config.phyRxDelayPs >= 0 ? config.phyRxDelayPs : 1950;
	uint32 txDelay = config.phyTxDelayPs >= 0 ? config.phyTxDelayPs : 1950;
	bool rxDelayEn = false;
	if (!rxid)
		rxDelay = 0;
	if (!txid)
		txDelay = 0;
	if (rxDelay >= 1900 && ((rxDelay - 1900) % 150) == 0) {
		rxDelay -= 1900;
		rxDelayEn = true;
	}

	int32 addr = device->MdioRead(phy, kYtExtAddr);
	int32 data = yt_read_ext(device, phy, kYtExtChipConfig);
	if (data >= 0) {
		if (rxDelayEn)
			data |= kYtRxcDlyEn;
		else
			data &= ~kYtRxcDlyEn;
		yt_write_ext(device, phy, kYtExtChipConfig, (uint16)data);
	}
	data = yt_read_ext(device, phy, kYtExtRgmiiConfig1);
	if (data >= 0) {
		uint32 rxSel = (rxDelay + 75) / 150;
		uint32 txSel = (txDelay + 75) / 150;
		if (rxSel > 15)
			rxSel = 15;
		if (txSel > 15)
			txSel = 15;
		data &= ~(kYtRxDelayMask | kYtTxDelayMask);
		data |= (rxSel << kYtRxDelayShift) | (txSel << kYtTxDelayShift);
		yt_write_ext(device, phy, kYtExtRgmiiConfig1, (uint16)data);
	}
	if (addr >= 0)
		device->MdioWrite(phy, kYtExtAddr, (uint16)addr);
}


void
k1_phy_configure(K1EmacDevice* device, int32 phy, int32 kind,
	const K1EmacConfig& config)
{
	bool rxid = config.phyMode == kPhyModeRgmiiId
		|| config.phyMode == kPhyModeRgmiiRxid;
	bool txid = config.phyMode == kPhyModeRgmiiId
		|| config.phyMode == kPhyModeRgmiiTxid;
	const char* name = device->Name();

	if (kind == kPhyYt8531) {
		// Keep the RX clock running without a cable (mainline RV2 DT sets
		// motorcomm,auto-sleep-disabled); a stopped RX clock can stall the
		// MAC's DMA reset.
		int32 addr = device->MdioRead(phy, kYtExtAddr);
		int32 sleep = yt_read_ext(device, phy, kYtExtSleepCtrl);
		if (sleep >= 0 && (sleep & kYtSleepSw) != 0)
			yt_write_ext(device, phy, kYtExtSleepCtrl,
				(uint16)(sleep & ~kYtSleepSw));
		if (addr >= 0)
			device->MdioWrite(phy, kYtExtAddr, (uint16)addr);
	}

	if (config.noPhyDelayChange) {
		INFO("%s: PHY delays left alone (settings k1_eth_phy_delay keep)\n",
			name);
		return;
	}
	if (config.phyMode == kPhyModeRmii)
		return;

	if (kind == kPhyYt8531) {
		if (config.vendorDt && config.phyMode == kPhyModeRgmii) {
			// The vendor U-Boot has no Motorcomm driver: its working setup
			// is the YT8531 reset defaults plus the MAC delay line. Mirror
			// that instead of zeroing the PHY delays.
			INFO("%s: YT8531 delays kept at reset defaults (vendor DT, "
				"\"rgmii\": as the vendor U-Boot leaves them; MAC delay line "
				"does the rest)\n", name);
			return;
		}
		yt8531_set_delays(device, phy, rxid, txid, config);
		INFO("%s: YT8531 delays set for \"%s\" (rx %s, tx %s; OpenBSD ytphy "
			"rules)\n", name, config.phyModeName, rxid ? "on" : "off",
			txid ? "on" : "off");
	} else if (kind == kPhyRtl8211f) {
		// U-Boot realtek.c and OpenBSD rgephy: enable the delay for the
		// directions the phy-mode asks for, disable the others.
		int32 cr1 = rtl_read_paged(device, phy, kRtlPageMii, kRtlMiiCr1);
		if (cr1 >= 0) {
			cr1 = txid ? (cr1 | kRtlTxDelayEn) : (cr1 & ~kRtlTxDelayEn);
			rtl_write_paged(device, phy, kRtlPageMii, kRtlMiiCr1,
				(uint16)cr1);
		}
		int32 cr2 = rtl_read_paged(device, phy, kRtlPageMii, kRtlMiiCr2);
		if (cr2 >= 0) {
			cr2 = rxid ? (cr2 | kRtlRxDelayEn) : (cr2 & ~kRtlRxDelayEn);
			rtl_write_paged(device, phy, kRtlPageMii, kRtlMiiCr2,
				(uint16)cr2);
		}
		INFO("%s: RTL8211F delays set for \"%s\" (rx %s, tx %s)\n", name,
			config.phyModeName, rxid ? "on" : "off", txid ? "on" : "off");
	}
}


bool
k1_phy_read_status(K1EmacDevice* device, int32 phy, int32 kind, bool& up,
	uint32& speed, bool& fullDuplex)
{
	// BMSR link is latched low: read twice.
	device->MdioRead(phy, kMiiBmsr);
	int32 bmsr = device->MdioRead(phy, kMiiBmsr);
	if (bmsr < 0)
		return false;

	if (kind == kPhyYt8531) {
		int32 status = device->MdioRead(phy, kYtSpecStatus);
		if (status < 0)
			return false;
		up = (bmsr & kBmsrLink) != 0 && (bmsr & kBmsrAnComplete) != 0
			&& (status & kYtStatusResolved) != 0;
		fullDuplex = (status & kYtStatusDuplex) != 0;
		switch ((status >> kYtStatusSpeedShift) & 3) {
			case 2:
				speed = 1000;
				break;
			case 1:
				speed = 100;
				break;
			default:
				speed = 10;
				break;
		}
		return true;
	}

	// RTL8211F
	int32 status = device->MdioRead(phy, kRtlPhyStatus);
	if (status < 0)
		return false;
	up = (bmsr & kBmsrLink) != 0 && (bmsr & kBmsrAnComplete) != 0
		&& (status & kRtlStatusLink) != 0;
	fullDuplex = (status & kRtlStatusDuplex) != 0;
	switch (status & kRtlStatusSpeedMask) {
		case kRtlStatusSpeed1000:
			speed = 1000;
			break;
		case kRtlStatusSpeed100:
			speed = 100;
			break;
		default:
			speed = 10;
			break;
	}
	return true;
}
