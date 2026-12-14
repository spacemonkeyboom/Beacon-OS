// SPDX-License-Identifier: GPL-2.0 OR BSD-3-Clause
/*
 * rtw89_join_ax.c - station join support for the RTL8852BS (milestone 4c):
 * role maintain, join info and address/BSSID CAM H2C bodies, and the
 * port 0 register setup for a station.
 *
 * Taken from Linux rtw89 (torvalds b3b75d4f), GPL-2.0 OR BSD-3-Clause:
 *   core.h  enum rtw89_net_type/wifi_role/upd_mode/self_role/msk_sO_el
 *   cam.h   struct rtw89_h2c_addr_cam_v0 and the ADDR_CAM_* fields
 *   cam.c   rtw89_cam_addr_hash(), rtw89_cam_fill_addr_cam_info() and
 *           rtw89_cam_fill_bssid_cam_info() (8852B: addrcam_ver 0)
 *   fw.h    rtw89_h2c_role_maintain / rtw89_h2c_join fields, H2C ids
 *   fw.c    rtw89_fw_h2c_role_maintain(), rtw89_fw_h2c_join_info() (AX)
 *   mac.c   rtw89_mac_port_update() subset for port 0 (func_sw, rpt,
 *           net_type, bcn_prct, rx_sw, rx_sync, tx_sw, bcn_intv, func_en)
 *   reg.h   R_AX_PORT_CFG_P0 bits, R_AX_BCN_SPACE_CFG_P0, R_AX_BCN_CNT_TMR_P0
 * Copyright(c) 2019-2020 Realtek Corporation.
 * Copyright 2026, The Beacon Project (flat-parameter glue for one station
 *   interface, MAC ID 0, port 0, band 0, no mac80211).
 */

#include <string.h>
#include "rtw89_compat.h"

#ifndef cpu_to_le32
#define cpu_to_le32(x)	((u32)(x))	/* RISC-V is little-endian */
#endif

typedef u32 __le32;
#ifndef __packed
#define __packed __attribute__((packed))
#endif
#define le32_encode_bits(v, m)	cpu_to_le32(u32_encode_bits(v, m))

/* core.h */
enum rtw89_net_type {
	RTW89_NET_TYPE_NO_LINK		= 0,
	RTW89_NET_TYPE_AD_HOC		= 1,
	RTW89_NET_TYPE_INFRA		= 2,
	RTW89_NET_TYPE_AP_MODE		= 3,
};
enum rtw89_wifi_role {
	RTW89_WIFI_ROLE_NONE,
	RTW89_WIFI_ROLE_STATION,
};
enum rtw89_upd_mode {
	RTW89_ROLE_CREATE,
	RTW89_ROLE_REMOVE,
	RTW89_ROLE_TYPE_CHANGE,
	RTW89_ROLE_INFO_CHANGE,
	RTW89_ROLE_CON_DISCONN,
	RTW89_ROLE_BAND_SW,
	RTW89_ROLE_FW_RESTORE,
};
enum rtw89_self_role {
	RTW89_SELF_ROLE_CLIENT,
	RTW89_SELF_ROLE_AP,
	RTW89_SELF_ROLE_AP_CLIENT
};
enum rtw89_msk_sO_el {
	RTW89_NO_MSK,
	RTW89_SMA,
	RTW89_TMA,
	RTW89_BSSID
};

/* mac.h */
#define ADDR_CAM_ENT_SIZE  0x40
#define BSSID_CAM_ENT_SIZE 0x08

/* cam.h */
#define RTW89_BSSID_MATCH_ALL GENMASK(5, 0)

struct rtw89_h2c_addr_cam_v0 {
	__le32 w0; __le32 w1; __le32 w2; __le32 w3; __le32 w4;
	__le32 w5; __le32 w6; __le32 w7; __le32 w8; __le32 w9;
	__le32 w10; __le32 w11; __le32 w12; __le32 w13; __le32 w14;
} __packed;

#define ADDR_CAM_W1_IDX GENMASK(7, 0)
#define ADDR_CAM_W1_OFFSET GENMASK(15, 8)
#define ADDR_CAM_W1_LEN GENMASK(23, 16)
#define ADDR_CAM_W2_VALID BIT(0)
#define ADDR_CAM_W2_NET_TYPE GENMASK(2, 1)
#define ADDR_CAM_W2_BCN_HIT_COND GENMASK(4, 3)
#define ADDR_CAM_W2_HIT_RULE GENMASK(6, 5)
#define ADDR_CAM_W2_BB_SEL BIT(7)
#define ADDR_CAM_W2_ADDR_MASK GENMASK(13, 8)
#define ADDR_CAM_W2_MASK_SEL GENMASK(15, 14)
#define ADDR_CAM_W2_SMA_HASH GENMASK(23, 16)
#define ADDR_CAM_W2_TMA_HASH GENMASK(31, 24)
#define ADDR_CAM_W3_BSSID_CAM_IDX GENMASK(5, 0)
#define ADDR_CAM_W4_SMA0 GENMASK(7, 0)
#define ADDR_CAM_W4_SMA1 GENMASK(15, 8)
#define ADDR_CAM_W4_SMA2 GENMASK(23, 16)
#define ADDR_CAM_W4_SMA3 GENMASK(31, 24)
#define ADDR_CAM_W5_SMA4 GENMASK(7, 0)
#define ADDR_CAM_W5_SMA5 GENMASK(15, 8)
#define ADDR_CAM_W5_TMA0 GENMASK(23, 16)
#define ADDR_CAM_W5_TMA1 GENMASK(31, 24)
#define ADDR_CAM_W6_TMA2 GENMASK(7, 0)
#define ADDR_CAM_W6_TMA3 GENMASK(15, 8)
#define ADDR_CAM_W6_TMA4 GENMASK(23, 16)
#define ADDR_CAM_W6_TMA5 GENMASK(31, 24)
#define ADDR_CAM_W8_MACID GENMASK(7, 0)
#define ADDR_CAM_W8_PORT_INT GENMASK(10, 8)
#define ADDR_CAM_W8_TSF_SYNC GENMASK(13, 11)
#define ADDR_CAM_W9_AID12 GENMASK(11, 0)
#define ADDR_CAM_W12_BSSID_IDX GENMASK(5, 0)
#define ADDR_CAM_W12_BSSID_OFFSET GENMASK(23, 16)
#define ADDR_CAM_W12_BSSID_LEN GENMASK(31, 24)
#define ADDR_CAM_W13_BSSID_VALID BIT(0)
#define ADDR_CAM_W13_BSSID_MASK GENMASK(6, 1)
#define ADDR_CAM_W13_BSSID_BB_SEL BIT(7)
#define ADDR_CAM_W13_BSSID_BSS_COLOR GENMASK(13, 8)
#define ADDR_CAM_W13_BSSID_BSSID0 GENMASK(23, 16)
#define ADDR_CAM_W13_BSSID_BSSID1 GENMASK(31, 24)
#define ADDR_CAM_W14_BSSID_BSSID2 GENMASK(7, 0)
#define ADDR_CAM_W14_BSSID_BSSID3 GENMASK(15, 8)
#define ADDR_CAM_W14_BSSID_BSSID4 GENMASK(23, 16)
#define ADDR_CAM_W14_BSSID_BSSID5 GENMASK(31, 24)

/* fw.h */
#define RTW89_H2C_ROLE_MAINTAIN_W0_MACID GENMASK(7, 0)
#define RTW89_H2C_ROLE_MAINTAIN_W0_SELF_ROLE GENMASK(9, 8)
#define RTW89_H2C_ROLE_MAINTAIN_W0_UPD_MODE GENMASK(12, 10)
#define RTW89_H2C_ROLE_MAINTAIN_W0_WIFI_ROLE GENMASK(16, 13)
#define RTW89_H2C_ROLE_MAINTAIN_W0_BAND GENMASK(18, 17)
#define RTW89_H2C_ROLE_MAINTAIN_W0_PORT GENMASK(21, 19)

#define RTW89_H2C_JOININFO_W0_MACID GENMASK(7, 0)
#define RTW89_H2C_JOININFO_W0_OP BIT(8)
#define RTW89_H2C_JOININFO_W0_BAND BIT(9)
#define RTW89_H2C_JOININFO_W0_WMM GENMASK(11, 10)
#define RTW89_H2C_JOININFO_W0_TGR BIT(12)
#define RTW89_H2C_JOININFO_W0_ISHESTA BIT(13)
#define RTW89_H2C_JOININFO_W0_DLBW GENMASK(15, 14)
#define RTW89_H2C_JOININFO_W0_TF_MAC_PAD GENMASK(17, 16)
#define RTW89_H2C_JOININFO_W0_DL_T_PE GENMASK(20, 18)
#define RTW89_H2C_JOININFO_W0_PORT_ID GENMASK(23, 21)
#define RTW89_H2C_JOININFO_W0_NET_TYPE GENMASK(25, 24)
#define RTW89_H2C_JOININFO_W0_WIFI_ROLE GENMASK(29, 26)
#define RTW89_H2C_JOININFO_W0_SELF_ROLE GENMASK(31, 30)

/* reg.h */
#define R_AX_PORT_CFG_P0 0xC400
#define B_AX_BRK_SETUP BIT(16)
#define B_AX_TBTT_PROHIB_EN BIT(13)
#define B_AX_BCNTX_EN BIT(12)
#define B_AX_NET_TYPE_MASK GENMASK(11, 10)
#define B_AX_TSFTR_RST BIT(5)
#define B_AX_RX_BSSID_FIT_EN BIT(4)
#define B_AX_TSF_UDT_EN BIT(3)
#define B_AX_PORT_FUNC_EN BIT(2)
#define B_AX_TXBCN_RPT_EN BIT(1)
#define B_AX_RXBCN_RPT_EN BIT(0)
#define R_AX_BCN_SPACE_CFG_P0 0xC414
#define B_AX_BCN_SPACE_MASK GENMASK(15, 0)
#define R_AX_BCN_CNT_TMR_P0 0xC434

#define BCN_INTERVAL 100

/* --- Beacon glue: one station, MAC ID 0, port 0, band 0, CAM entry 0 --- */

#define RTW_AX_MACID	0
#define RTW_AX_PORT	0
#define RTW_AX_BAND	0

int rtw89_ax_role_maintain(u8 *buf, u8 upd_mode);
int rtw89_ax_join_info(u8 *buf, int dis_conn, u8 net_type);
int rtw89_ax_addr_cam(u8 *buf, const u8 *sma, const u8 *bssid, u8 net_type,
	u16 aid);
int rtw89_ax_port_update_sta(void *mem, u8 net_type, u16 bcn_int);

/* fw.c rtw89_fw_h2c_role_maintain(), body only; returns its length */
int
rtw89_ax_role_maintain(u8 *buf, u8 upd_mode)
{
	__le32 w0;

	w0 = le32_encode_bits(RTW_AX_MACID, RTW89_H2C_ROLE_MAINTAIN_W0_MACID) |
	     le32_encode_bits(RTW89_SELF_ROLE_CLIENT, RTW89_H2C_ROLE_MAINTAIN_W0_SELF_ROLE) |
	     le32_encode_bits(upd_mode, RTW89_H2C_ROLE_MAINTAIN_W0_UPD_MODE) |
	     le32_encode_bits(RTW89_WIFI_ROLE_STATION,
			      RTW89_H2C_ROLE_MAINTAIN_W0_WIFI_ROLE) |
	     le32_encode_bits(RTW_AX_BAND, RTW89_H2C_ROLE_MAINTAIN_W0_BAND) |
	     le32_encode_bits(RTW_AX_PORT, RTW89_H2C_ROLE_MAINTAIN_W0_PORT);
	memcpy(buf, &w0, 4);
	return 4;
}

/* fw.c rtw89_fw_h2c_join_info(), AX format, body only */
int
rtw89_ax_join_info(u8 *buf, int dis_conn, u8 net_type)
{
	__le32 w0;

	w0 = le32_encode_bits(RTW_AX_MACID, RTW89_H2C_JOININFO_W0_MACID) |
	     le32_encode_bits(dis_conn ? 1 : 0, RTW89_H2C_JOININFO_W0_OP) |
	     le32_encode_bits(RTW_AX_BAND, RTW89_H2C_JOININFO_W0_BAND) |
	     le32_encode_bits(0, RTW89_H2C_JOININFO_W0_WMM) |
	     le32_encode_bits(0, RTW89_H2C_JOININFO_W0_TGR) |
	     le32_encode_bits(0, RTW89_H2C_JOININFO_W0_ISHESTA) |
	     le32_encode_bits(0, RTW89_H2C_JOININFO_W0_DLBW) |
	     le32_encode_bits(0, RTW89_H2C_JOININFO_W0_TF_MAC_PAD) |
	     le32_encode_bits(0, RTW89_H2C_JOININFO_W0_DL_T_PE) |
	     le32_encode_bits(RTW_AX_PORT, RTW89_H2C_JOININFO_W0_PORT_ID) |
	     le32_encode_bits(net_type, RTW89_H2C_JOININFO_W0_NET_TYPE) |
	     le32_encode_bits(RTW89_WIFI_ROLE_STATION,
			      RTW89_H2C_JOININFO_W0_WIFI_ROLE) |
	     le32_encode_bits(RTW89_SELF_ROLE_CLIENT, RTW89_H2C_JOININFO_W0_SELF_ROLE);
	memcpy(buf, &w0, 4);
	return 4;
}

/* cam.c */
static u8 rtw89_cam_addr_hash(u8 start, const u8 *addr)
{
	u8 hash = 0;
	u8 i;

	for (i = start; i < 6; i++)
		hash ^= addr[i];

	return hash;
}

/*
 * cam.c rtw89_cam_fill_addr_cam_info() + rtw89_cam_fill_bssid_cam_info()
 * for addr CAM 0 / BSSID CAM 0, no mask, no security entries yet
 * (sec_ent_* stay 0 until milestone 4d). Body of H2C_CL_MAC_ADDR_CAM_UPDATE
 * (v0 layout, 60 bytes, as rtw89_fw_h2c_cam() sends it on AX chips).
 */
int
rtw89_ax_addr_cam(u8 *buf, const u8 *sma, const u8 *bssid, u8 net_type,
	u16 aid)
{
	struct rtw89_h2c_addr_cam_v0 *h2c = (struct rtw89_h2c_addr_cam_v0 *)buf;
	const u8 *tma = bssid;
	u8 sma_hash = rtw89_cam_addr_hash(0, sma);
	u8 tma_hash = rtw89_cam_addr_hash(0, tma);

	memset(h2c, 0, sizeof(*h2c));
	h2c->w1 = le32_encode_bits(0, ADDR_CAM_W1_IDX) |
		  le32_encode_bits(0, ADDR_CAM_W1_OFFSET) |
		  le32_encode_bits(ADDR_CAM_ENT_SIZE, ADDR_CAM_W1_LEN);
	h2c->w2 = le32_encode_bits(1, ADDR_CAM_W2_VALID) |
		  le32_encode_bits(net_type, ADDR_CAM_W2_NET_TYPE) |
		  le32_encode_bits(0, ADDR_CAM_W2_BCN_HIT_COND) |
		  le32_encode_bits(0, ADDR_CAM_W2_HIT_RULE) |
		  le32_encode_bits(0, ADDR_CAM_W2_BB_SEL) |
		  le32_encode_bits(0, ADDR_CAM_W2_ADDR_MASK) |
		  le32_encode_bits(RTW89_NO_MSK, ADDR_CAM_W2_MASK_SEL) |
		  le32_encode_bits(sma_hash, ADDR_CAM_W2_SMA_HASH) |
		  le32_encode_bits(tma_hash, ADDR_CAM_W2_TMA_HASH);
	h2c->w3 = le32_encode_bits(0, ADDR_CAM_W3_BSSID_CAM_IDX);
	h2c->w4 = le32_encode_bits(sma[0], ADDR_CAM_W4_SMA0) |
		  le32_encode_bits(sma[1], ADDR_CAM_W4_SMA1) |
		  le32_encode_bits(sma[2], ADDR_CAM_W4_SMA2) |
		  le32_encode_bits(sma[3], ADDR_CAM_W4_SMA3);
	h2c->w5 = le32_encode_bits(sma[4], ADDR_CAM_W5_SMA4) |
		  le32_encode_bits(sma[5], ADDR_CAM_W5_SMA5) |
		  le32_encode_bits(tma[0], ADDR_CAM_W5_TMA0) |
		  le32_encode_bits(tma[1], ADDR_CAM_W5_TMA1);
	h2c->w6 = le32_encode_bits(tma[2], ADDR_CAM_W6_TMA2) |
		  le32_encode_bits(tma[3], ADDR_CAM_W6_TMA3) |
		  le32_encode_bits(tma[4], ADDR_CAM_W6_TMA4) |
		  le32_encode_bits(tma[5], ADDR_CAM_W6_TMA5);
	h2c->w8 = le32_encode_bits(RTW_AX_PORT, ADDR_CAM_W8_PORT_INT) |
		  le32_encode_bits(RTW_AX_PORT, ADDR_CAM_W8_TSF_SYNC) |
		  le32_encode_bits(RTW_AX_MACID, ADDR_CAM_W8_MACID);
	if (net_type == RTW89_NET_TYPE_INFRA)
		h2c->w9 = le32_encode_bits(aid & 0xfff, ADDR_CAM_W9_AID12);

	h2c->w12 = le32_encode_bits(0, ADDR_CAM_W12_BSSID_IDX) |
		   le32_encode_bits(0, ADDR_CAM_W12_BSSID_OFFSET) |
		   le32_encode_bits(BSSID_CAM_ENT_SIZE, ADDR_CAM_W12_BSSID_LEN);
	h2c->w13 = le32_encode_bits(1, ADDR_CAM_W13_BSSID_VALID) |
		   le32_encode_bits(RTW89_BSSID_MATCH_ALL, ADDR_CAM_W13_BSSID_MASK) |
		   le32_encode_bits(0, ADDR_CAM_W13_BSSID_BB_SEL) |
		   le32_encode_bits(0, ADDR_CAM_W13_BSSID_BSS_COLOR) |
		   le32_encode_bits(bssid[0], ADDR_CAM_W13_BSSID_BSSID0) |
		   le32_encode_bits(bssid[1], ADDR_CAM_W13_BSSID_BSSID1);
	h2c->w14 = le32_encode_bits(bssid[2], ADDR_CAM_W14_BSSID_BSSID2) |
		   le32_encode_bits(bssid[3], ADDR_CAM_W14_BSSID_BSSID3) |
		   le32_encode_bits(bssid[4], ADDR_CAM_W14_BSSID_BSSID4) |
		   le32_encode_bits(bssid[5], ADDR_CAM_W14_BSSID_BSSID5);
	return sizeof(*h2c);
}

/*
 * mac.c rtw89_mac_port_update() for port 0 of a station: the steps that
 * matter for a client (func_sw, tx/rx beacon reports off, net_type,
 * bcn_prct, rx_sw, rx_sync, tx_sw, bcn_intv, func_en). The beacon
 * early/hold/mask/TBTT/hiq/mbssid/bss-color steps are AP-side or keep
 * their reset values; they are left out on purpose (see README).
 * `mem` is the rtw89_dev shim used by rtw89_mac_ax.c.
 */
int
rtw89_ax_port_update_sta(void *mem, u8 net_type, u16 bcn_int)
{
	struct rtw89_dev *rtwdev = mem;
	bool link = net_type != RTW89_NET_TYPE_NO_LINK;
	bool infra = net_type == RTW89_NET_TYPE_INFRA ||
		     net_type == RTW89_NET_TYPE_AD_HOC;

	if (!bcn_int)
		bcn_int = BCN_INTERVAL;

	/* func_sw */
	if (rtw89_read32_mask(rtwdev, R_AX_PORT_CFG_P0, B_AX_PORT_FUNC_EN)) {
		rtw89_write32_clr(rtwdev, R_AX_PORT_CFG_P0,
				  B_AX_PORT_FUNC_EN | B_AX_BRK_SETUP);
		rtw89_write32_set(rtwdev, R_AX_PORT_CFG_P0, B_AX_TSFTR_RST);
		rtw89_write32(rtwdev, R_AX_BCN_CNT_TMR_P0, 0);
	}
	/* tx_rpt / rx_rpt off */
	rtw89_write32_clr(rtwdev, R_AX_PORT_CFG_P0,
			  B_AX_TXBCN_RPT_EN | B_AX_RXBCN_RPT_EN);
	/* net_type */
	rtw89_write32_mask(rtwdev, R_AX_PORT_CFG_P0, B_AX_NET_TYPE_MASK,
			   net_type);
	/* bcn_prct */
	if (link)
		rtw89_write32_set(rtwdev, R_AX_PORT_CFG_P0,
				  B_AX_TBTT_PROHIB_EN | B_AX_BRK_SETUP);
	else
		rtw89_write32_clr(rtwdev, R_AX_PORT_CFG_P0,
				  B_AX_TBTT_PROHIB_EN | B_AX_BRK_SETUP);
	/* rx_sw, rx_sync */
	if (infra)
		rtw89_write32_set(rtwdev, R_AX_PORT_CFG_P0,
				  B_AX_RX_BSSID_FIT_EN | B_AX_TSF_UDT_EN);
	else
		rtw89_write32_clr(rtwdev, R_AX_PORT_CFG_P0,
				  B_AX_RX_BSSID_FIT_EN | B_AX_TSF_UDT_EN);
	/* tx_sw: no beacons from a station */
	rtw89_write32_clr(rtwdev, R_AX_PORT_CFG_P0, B_AX_BCNTX_EN);
	/* bcn_intv */
	rtw89_write32_mask(rtwdev, R_AX_BCN_SPACE_CFG_P0, B_AX_BCN_SPACE_MASK,
			   bcn_int);
	/* func_en */
	rtw89_write32_set(rtwdev, R_AX_PORT_CFG_P0, B_AX_PORT_FUNC_EN);
	return 0;
}
