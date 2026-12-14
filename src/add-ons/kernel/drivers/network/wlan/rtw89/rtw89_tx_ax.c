// SPDX-License-Identifier: GPL-2.0 OR BSD-3-Clause
/*
 * Beacon milestone 4b: TX descriptor and WL-only antenna/PTA setup for the
 * RTL8852B on SDIO, copied from Linux rtw89 (torvalds b3b75d4f), Copyright(c)
 * 2019-2020 Realtek Corporation: core.h (struct rtw89_tx_desc_info,
 * rtw89_txwd_body/info, rtw89_mac_ax_gnt/coex_gnt), txrx.h (RTW89_TXWD_*),
 * core.c (rtw89_build_txwd_*, rtw89_core_fill_txdesc), mac.c
 * (rtw89_mac_write_lte, rtw89_mac_cfg_gnt, rtw89_mac_cfg_ctrl_path),
 * fw.h (SET_CTRL_INFO_*, SET_CMC_TBL_*), fw.c (__rtw89_fw_h2c_set_tx_path),
 * reg.h (registers used here). Function bodies are unchanged; the Beacon
 * entry points rtw89_ax_fill_txdesc() and rtw89_ax_wl_only_ant() are at
 * the end. See THIRD_PARTY.md.
 */
#include <errno.h>
#include <string.h>
#include "rtw89_compat.h"
#include "rtw89_reg_phy.h"	/* enum rf_path (RF_A, RF_AB) */

#ifndef __packed
#define __packed	__attribute__((packed))
#endif
#define cpu_to_le32(x)	((u32)(x))	/* riscv64 is little-endian */
typedef u32 __le32;
#define test_bit(nr, flags)	0
#define RTW89_FLAG_UNPLUGGED	0

#define R_AX_SYS_SDIO_CTRL 0x0070
#define B_AX_LTE_MUX_CTRL_PATH BIT(26)
#define R_AX_LTE_CTRL 0xDAF0
#define R_AX_LTE_WDATA 0xDAF4
#define R_AX_LTE_RDATA 0xDAF8
#define R_AX_LTE_SW_CFG_1 0x0038
#define B_AX_GNT_BT_RFC_S1_SW_VAL BIT(31)
#define B_AX_GNT_BT_RFC_S1_SW_CTRL BIT(30)
#define B_AX_GNT_WL_RFC_S1_SW_VAL BIT(29)
#define B_AX_GNT_WL_RFC_S1_SW_CTRL BIT(28)
#define B_AX_GNT_BT_BB_S1_SW_VAL BIT(27)
#define B_AX_GNT_BT_BB_S1_SW_CTRL BIT(26)
#define B_AX_GNT_WL_BB_S1_SW_VAL BIT(25)
#define B_AX_GNT_WL_BB_S1_SW_CTRL BIT(24)
#define B_AX_GNT_BT_RFC_S0_SW_VAL BIT(15)
#define B_AX_GNT_BT_RFC_S0_SW_CTRL BIT(14)
#define B_AX_GNT_WL_RFC_S0_SW_VAL BIT(13)
#define B_AX_GNT_WL_RFC_S0_SW_CTRL BIT(12)
#define B_AX_GNT_BT_BB_S0_SW_VAL BIT(11)
#define B_AX_GNT_BT_BB_S0_SW_CTRL BIT(10)
#define B_AX_GNT_WL_BB_S0_SW_VAL BIT(9)
#define B_AX_GNT_WL_BB_S0_SW_CTRL BIT(8)

/* txrx.h */
#define RTW89_TXWD_BODY0_WP_OFFSET GENMASK(31, 24)
#define RTW89_TXWD_BODY0_WP_OFFSET_V1 GENMASK(28, 24)
#define RTW89_TXWD_BODY0_MORE_DATA BIT(23)
#define RTW89_TXWD_BODY0_WD_INFO_EN BIT(22)
#define RTW89_TXWD_BODY0_FW_DL BIT(20)
#define RTW89_TXWD_BODY0_CHANNEL_DMA GENMASK(19, 16)
#define RTW89_TXWD_BODY0_HDR_LLC_LEN GENMASK(15, 11)
#define RTW89_TXWD_BODY0_STF_MODE BIT(10)
#define RTW89_TXWD_BODY0_WD_PAGE BIT(7)
#define RTW89_TXWD_BODY0_HW_AMSDU BIT(5)
#define RTW89_TXWD_BODY0_HW_SSN_SEL GENMASK(3, 2)
#define RTW89_TXWD_BODY0_HW_SSN_MODE GENMASK(1, 0)
#define RTW89_TXWD_BODY1_ADDR_INFO_NUM GENMASK(31, 26)
#define RTW89_TXWD_BODY1_PAYLOAD_ID GENMASK(31, 16)
#define RTW89_TXWD_BODY1_SEC_KEYID GENMASK(5, 4)
#define RTW89_TXWD_BODY1_SEC_TYPE GENMASK(3, 0)
#define RTW89_TXWD_BODY2_MACID GENMASK(30, 24)
#define RTW89_TXWD_BODY2_TID_INDICATE BIT(23)
#define RTW89_TXWD_BODY2_QSEL GENMASK(22, 17)
#define RTW89_TXWD_BODY2_TXPKT_SIZE GENMASK(13, 0)
#define RTW89_TXWD_BODY3_BK BIT(13)
#define RTW89_TXWD_BODY3_AGG_EN BIT(12)
#define RTW89_TXWD_BODY3_SW_SEQ GENMASK(11, 0)
#define RTW89_TXWD_INFO0_USE_RATE BIT(30)
#define RTW89_TXWD_INFO0_DATA_BW GENMASK(29, 28)
#define RTW89_TXWD_INFO0_GI_LTF GENMASK(27, 25)
#define RTW89_TXWD_INFO0_DATA_RATE GENMASK(24, 16)
#define RTW89_TXWD_INFO0_DATA_ER BIT(15)
#define RTW89_TXWD_INFO0_DATA_STBC BIT(12)
#define RTW89_TXWD_INFO0_DATA_LDPC BIT(11)
#define RTW89_TXWD_INFO0_DISDATAFB BIT(10)
#define RTW89_TXWD_INFO0_DATA_BW_ER BIT(8)
#define RTW89_TXWD_INFO0_MULTIPORT_ID GENMASK(6, 4)
#define RTW89_TXWD_INFO1_DATA_TXCNT_LMT_SEL BIT(31)
#define RTW89_TXWD_INFO1_DATA_TXCNT_LMT GENMASK(30, 25)
#define RTW89_TXWD_INFO1_DATA_RTY_LOWEST_RATE GENMASK(24, 16)
#define RTW89_TXWD_INFO1_A_CTRL_BSR BIT(14)
#define RTW89_TXWD_INFO1_MAX_AGGNUM GENMASK(7, 0)
#define RTW89_TXWD_INFO2_AMPDU_DENSITY GENMASK(20, 18)
#define RTW89_TXWD_INFO2_SEC_TYPE GENMASK(12, 9)
#define RTW89_TXWD_INFO2_SEC_HW_ENC BIT(8)
#define RTW89_TXWD_INFO2_FORCE_KEY_EN BIT(8)
#define RTW89_TXWD_INFO2_SEC_CAM_IDX GENMASK(7, 0)
#define RTW89_TXWD_INFO3_SPE_RPT BIT(10)
#define RTW89_TXWD_INFO4_HW_RTS_EN BIT(31)
#define RTW89_TXWD_INFO4_RTS_EN BIT(27)
#define RTW89_TXWD_INFO4_SW_DEFINE GENMASK(3, 0)

/* core.h */
struct rtw89_txwd_body {
	__le32 dword0;
	__le32 dword1;
	__le32 dword2;
	__le32 dword3;
	__le32 dword4;
	__le32 dword5;
} __packed;

struct rtw89_txwd_info {
	__le32 dword0;
	__le32 dword1;
	__le32 dword2;
	__le32 dword3;
	__le32 dword4;
	__le32 dword5;
} __packed;

struct rtw89_tx_desc_info {
	u16 pkt_size;
	u8 wp_offset;
	u8 mac_id;
	u8 qsel;
	u8 ch_dma;
	u8 hdr_llc_len;
	bool is_bmc;
	bool en_wd_info;
	bool wd_page;
	bool use_rate;
	bool dis_data_fb;
	bool tid_indicate;
	bool agg_en;
	bool bk;
	u8 ampdu_density;
	u8 ampdu_num;
	bool sec_en;
	bool report;
	bool tx_cnt_lmt_en;
	u8 sn: 4;
	u8 tx_cnt_lmt: 6;
	u8 addr_info_nr;
	u8 sec_keyid;
	u8 sec_type;
	u8 sec_cam_idx;
	u8 sec_seq[6];
	u16 data_rate;
	u16 data_retry_lowest_rate;
	u8 data_bw;
	u8 gi_ltf;
	bool fw_dl;
	u16 seq;
	bool a_ctrl_bsr;
	u8 hw_ssn_sel;
#define RTW89_MGMT_HW_SSN_SEL	1
	u8 hw_seq_mode;
#define RTW89_MGMT_HW_SEQ_MODE	1
	bool hiq;
	u8 port;
	bool er_cap;
	bool stbc;
	bool ldpc;
	bool upd_wlan_hdr;
	bool mlo;
	bool sw_mld;
};

struct rtw89_mac_ax_gnt {
	u8 gnt_bt_sw_en;
	u8 gnt_bt;
	u8 gnt_wl_sw_en;
	u8 gnt_wl;
} __packed;

struct rtw89_mac_ax_wl_act {
	u8 wlan_act_en;
	u8 wlan_act;
} __packed;

#define RTW89_MAC_AX_COEX_GNT_NR 2
struct rtw89_mac_ax_coex_gnt {
	struct rtw89_mac_ax_gnt band[RTW89_MAC_AX_COEX_GNT_NR];
	struct rtw89_mac_ax_wl_act bt[RTW89_MAC_AX_COEX_GNT_NR];
};

/* core.c */
static __le32 rtw89_build_txwd_body0(struct rtw89_tx_desc_info *desc_info)
{
	u32 dword = FIELD_PREP(RTW89_TXWD_BODY0_WP_OFFSET, desc_info->wp_offset) |
		    FIELD_PREP(RTW89_TXWD_BODY0_WD_INFO_EN, desc_info->en_wd_info) |
		    FIELD_PREP(RTW89_TXWD_BODY0_CHANNEL_DMA, desc_info->ch_dma) |
		    FIELD_PREP(RTW89_TXWD_BODY0_HDR_LLC_LEN, desc_info->hdr_llc_len) |
		    FIELD_PREP(RTW89_TXWD_BODY0_WD_PAGE, desc_info->wd_page) |
		    FIELD_PREP(RTW89_TXWD_BODY0_FW_DL, desc_info->fw_dl) |
		    FIELD_PREP(RTW89_TXWD_BODY0_HW_SSN_SEL, desc_info->hw_ssn_sel) |
		    FIELD_PREP(RTW89_TXWD_BODY0_HW_SSN_MODE, desc_info->hw_seq_mode);

	return cpu_to_le32(dword);
}

static __le32 rtw89_build_txwd_body2(struct rtw89_tx_desc_info *desc_info)
{
	u32 dword = FIELD_PREP(RTW89_TXWD_BODY2_TID_INDICATE, desc_info->tid_indicate) |
		    FIELD_PREP(RTW89_TXWD_BODY2_QSEL, desc_info->qsel) |
		    FIELD_PREP(RTW89_TXWD_BODY2_TXPKT_SIZE, desc_info->pkt_size) |
		    FIELD_PREP(RTW89_TXWD_BODY2_MACID, desc_info->mac_id);

	return cpu_to_le32(dword);
}

static __le32 rtw89_build_txwd_body3(struct rtw89_tx_desc_info *desc_info)
{
	u32 dword = FIELD_PREP(RTW89_TXWD_BODY3_SW_SEQ, desc_info->seq) |
		    FIELD_PREP(RTW89_TXWD_BODY3_AGG_EN, desc_info->agg_en) |
		    FIELD_PREP(RTW89_TXWD_BODY3_BK, desc_info->bk);

	return cpu_to_le32(dword);
}

static __le32 rtw89_build_txwd_info0(struct rtw89_tx_desc_info *desc_info)
{
	u32 dword = FIELD_PREP(RTW89_TXWD_INFO0_USE_RATE, desc_info->use_rate) |
		    FIELD_PREP(RTW89_TXWD_INFO0_DATA_BW, desc_info->data_bw) |
		    FIELD_PREP(RTW89_TXWD_INFO0_GI_LTF, desc_info->gi_ltf) |
		    FIELD_PREP(RTW89_TXWD_INFO0_DATA_RATE, desc_info->data_rate) |
		    FIELD_PREP(RTW89_TXWD_INFO0_DATA_STBC, desc_info->stbc) |
		    FIELD_PREP(RTW89_TXWD_INFO0_DATA_LDPC, desc_info->ldpc) |
		    FIELD_PREP(RTW89_TXWD_INFO0_DISDATAFB, desc_info->dis_data_fb) |
		    FIELD_PREP(RTW89_TXWD_INFO0_MULTIPORT_ID, desc_info->port);

	return cpu_to_le32(dword);
}

static __le32 rtw89_build_txwd_info1(struct rtw89_tx_desc_info *desc_info)
{
	u32 dword = FIELD_PREP(RTW89_TXWD_INFO1_MAX_AGGNUM, desc_info->ampdu_num) |
		    FIELD_PREP(RTW89_TXWD_INFO1_A_CTRL_BSR, desc_info->a_ctrl_bsr) |
		    FIELD_PREP(RTW89_TXWD_INFO1_DATA_RTY_LOWEST_RATE,
			       desc_info->data_retry_lowest_rate) |
		    FIELD_PREP(RTW89_TXWD_INFO1_DATA_TXCNT_LMT_SEL,
			       desc_info->tx_cnt_lmt_en) |
		    FIELD_PREP(RTW89_TXWD_INFO1_DATA_TXCNT_LMT, desc_info->tx_cnt_lmt);

	return cpu_to_le32(dword);
}

static __le32 rtw89_build_txwd_info2(struct rtw89_tx_desc_info *desc_info)
{
	u32 dword = FIELD_PREP(RTW89_TXWD_INFO2_AMPDU_DENSITY, desc_info->ampdu_density) |
		    FIELD_PREP(RTW89_TXWD_INFO2_SEC_TYPE, desc_info->sec_type) |
		    FIELD_PREP(RTW89_TXWD_INFO2_SEC_HW_ENC, desc_info->sec_en) |
		    FIELD_PREP(RTW89_TXWD_INFO2_SEC_CAM_IDX, desc_info->sec_cam_idx);

	return cpu_to_le32(dword);
}

static __le32 rtw89_build_txwd_info3(struct rtw89_tx_desc_info *desc_info)
{
	u32 dword = FIELD_PREP(RTW89_TXWD_INFO3_SPE_RPT, desc_info->report);

	return cpu_to_le32(dword);
}

static __le32 rtw89_build_txwd_info4(struct rtw89_tx_desc_info *desc_info)
{
	bool rts_en = !desc_info->is_bmc;
	u32 dword = FIELD_PREP(RTW89_TXWD_INFO4_RTS_EN, rts_en) |
		    FIELD_PREP(RTW89_TXWD_INFO4_HW_RTS_EN, 1) |
		    FIELD_PREP(RTW89_TXWD_INFO4_SW_DEFINE, desc_info->sn);

	return cpu_to_le32(dword);
}

void rtw89_core_fill_txdesc(struct rtw89_dev *rtwdev,
			    struct rtw89_tx_desc_info *desc_info,
			    void *txdesc)
{
	struct rtw89_txwd_body *txwd_body = (struct rtw89_txwd_body *)txdesc;
	struct rtw89_txwd_info *txwd_info;

	txwd_body->dword0 = rtw89_build_txwd_body0(desc_info);
	txwd_body->dword2 = rtw89_build_txwd_body2(desc_info);
	txwd_body->dword3 = rtw89_build_txwd_body3(desc_info);

	if (!desc_info->en_wd_info)
		return;

	txwd_info = (struct rtw89_txwd_info *)(txwd_body + 1);
	txwd_info->dword0 = rtw89_build_txwd_info0(desc_info);
	txwd_info->dword1 = rtw89_build_txwd_info1(desc_info);
	txwd_info->dword2 = rtw89_build_txwd_info2(desc_info);
	txwd_info->dword3 = rtw89_build_txwd_info3(desc_info);
	txwd_info->dword4 = rtw89_build_txwd_info4(desc_info);

}

/* mac.c */
int rtw89_mac_write_lte(struct rtw89_dev *rtwdev, const u32 offset, u32 val)
{
	u8 lte_ctrl;
	int ret;

	ret = read_poll_timeout(rtw89_read8, lte_ctrl, (lte_ctrl & BIT(5)) != 0,
				50, 50000, false, rtwdev, R_AX_LTE_CTRL + 3);
	if (ret && !test_bit(RTW89_FLAG_UNPLUGGED, rtwdev->flags))
		rtw89_err(rtwdev, "[ERR]lte not ready(W)\n");

	rtw89_write32(rtwdev, R_AX_LTE_WDATA, val);
	rtw89_write32(rtwdev, R_AX_LTE_CTRL, 0xC00F0000 | offset);

	return ret;
}

int rtw89_mac_cfg_gnt(struct rtw89_dev *rtwdev,
		      const struct rtw89_mac_ax_coex_gnt *gnt_cfg)
{
	u32 val = 0, ret;

	if (gnt_cfg->band[0].gnt_bt)
		val |= B_AX_GNT_BT_RFC_S0_SW_VAL | B_AX_GNT_BT_BB_S0_SW_VAL;

	if (gnt_cfg->band[0].gnt_bt_sw_en)
		val |= B_AX_GNT_BT_RFC_S0_SW_CTRL | B_AX_GNT_BT_BB_S0_SW_CTRL;

	if (gnt_cfg->band[0].gnt_wl)
		val |= B_AX_GNT_WL_RFC_S0_SW_VAL | B_AX_GNT_WL_BB_S0_SW_VAL;

	if (gnt_cfg->band[0].gnt_wl_sw_en)
		val |= B_AX_GNT_WL_RFC_S0_SW_CTRL | B_AX_GNT_WL_BB_S0_SW_CTRL;

	if (gnt_cfg->band[1].gnt_bt)
		val |= B_AX_GNT_BT_RFC_S1_SW_VAL | B_AX_GNT_BT_BB_S1_SW_VAL;

	if (gnt_cfg->band[1].gnt_bt_sw_en)
		val |= B_AX_GNT_BT_RFC_S1_SW_CTRL | B_AX_GNT_BT_BB_S1_SW_CTRL;

	if (gnt_cfg->band[1].gnt_wl)
		val |= B_AX_GNT_WL_RFC_S1_SW_VAL | B_AX_GNT_WL_BB_S1_SW_VAL;

	if (gnt_cfg->band[1].gnt_wl_sw_en)
		val |= B_AX_GNT_WL_RFC_S1_SW_CTRL | B_AX_GNT_WL_BB_S1_SW_CTRL;

	ret = rtw89_mac_write_lte(rtwdev, R_AX_LTE_SW_CFG_1, val);
	if (ret) {
		if (!test_bit(RTW89_FLAG_UNPLUGGED, rtwdev->flags))
			rtw89_err(rtwdev, "Write LTE fail!\n");
		return ret;
	}

	return 0;
}

int rtw89_mac_cfg_ctrl_path(struct rtw89_dev *rtwdev, bool wl)
{
	u8 val = rtw89_read8(rtwdev, R_AX_SYS_SDIO_CTRL + 3);

	val = wl ? val | BIT(2) : val & ~BIT(2);
	rtw89_write8(rtwdev, R_AX_SYS_SDIO_CTRL + 3, val);

	return 0;
}


/* Beacon: what the copied fw.h/fw.c helpers need from struct sk_buff */
struct sk_buff { u8 *data; };
static inline void le32p_replace_bits(__le32 *p, u32 v, u32 m)
{
	*p = u32_replace_bits(*p, v, m);
}

/* fw.h */
static inline void SET_CTRL_INFO_MACID(void *table, u32 val)
{
	le32p_replace_bits((__le32 *)(table) + 0, val, GENMASK(6, 0));
}
static inline void SET_CTRL_INFO_OPERATION(void *table, u32 val)
{
	le32p_replace_bits((__le32 *)(table) + 0, val, BIT(7));
}
#define SET_CMC_TBL_MASK_TXPWR_MODE GENMASK(2, 0)
static inline void SET_CMC_TBL_TXPWR_MODE(void *table, u32 val)
{
	le32p_replace_bits((__le32 *)(table) + 5, val, GENMASK(11, 9));
	le32p_replace_bits((__le32 *)(table) + 13, SET_CMC_TBL_MASK_TXPWR_MODE,
			   GENMASK(11, 9));
}
#define SET_CMC_TBL_MASK_NTX_PATH_EN GENMASK(3, 0)
static inline void SET_CMC_TBL_NTX_PATH_EN(void *table, u32 val)
{
	le32p_replace_bits((__le32 *)(table) + 6, val, GENMASK(19, 16));
	le32p_replace_bits((__le32 *)(table) + 14, SET_CMC_TBL_MASK_NTX_PATH_EN,
			   GENMASK(19, 16));
}
#define SET_CMC_TBL_MASK_PATH_MAP_A GENMASK(1, 0)
static inline void SET_CMC_TBL_PATH_MAP_A(void *table, u32 val)
{
	le32p_replace_bits((__le32 *)(table) + 6, val, GENMASK(21, 20));
	le32p_replace_bits((__le32 *)(table) + 14, SET_CMC_TBL_MASK_PATH_MAP_A,
			   GENMASK(21, 20));
}
#define SET_CMC_TBL_MASK_PATH_MAP_B GENMASK(1, 0)
static inline void SET_CMC_TBL_PATH_MAP_B(void *table, u32 val)
{
	le32p_replace_bits((__le32 *)(table) + 6, val, GENMASK(23, 22));
	le32p_replace_bits((__le32 *)(table) + 14, SET_CMC_TBL_MASK_PATH_MAP_B,
			   GENMASK(23, 22));
}
#define SET_CMC_TBL_MASK_PATH_MAP_C GENMASK(1, 0)
static inline void SET_CMC_TBL_PATH_MAP_C(void *table, u32 val)
{
	le32p_replace_bits((__le32 *)(table) + 6, val, GENMASK(25, 24));
	le32p_replace_bits((__le32 *)(table) + 14, SET_CMC_TBL_MASK_PATH_MAP_C,
			   GENMASK(25, 24));
}
#define SET_CMC_TBL_MASK_PATH_MAP_D GENMASK(1, 0)
static inline void SET_CMC_TBL_PATH_MAP_D(void *table, u32 val)
{
	le32p_replace_bits((__le32 *)(table) + 6, val, GENMASK(27, 26));
	le32p_replace_bits((__le32 *)(table) + 14, SET_CMC_TBL_MASK_PATH_MAP_D,
			   GENMASK(27, 26));
}
#define SET_CMC_TBL_MASK_ANTSEL_A BIT(0)
static inline void SET_CMC_TBL_ANTSEL_A(void *table, u32 val)
{
	le32p_replace_bits((__le32 *)(table) + 6, val, BIT(28));
	le32p_replace_bits((__le32 *)(table) + 14, SET_CMC_TBL_MASK_ANTSEL_A,
			   BIT(28));
}
#define SET_CMC_TBL_MASK_ANTSEL_B BIT(0)
static inline void SET_CMC_TBL_ANTSEL_B(void *table, u32 val)
{
	le32p_replace_bits((__le32 *)(table) + 6, val, BIT(29));
	le32p_replace_bits((__le32 *)(table) + 14, SET_CMC_TBL_MASK_ANTSEL_B,
			   BIT(29));
}
#define SET_CMC_TBL_MASK_ANTSEL_C BIT(0)
static inline void SET_CMC_TBL_ANTSEL_C(void *table, u32 val)
{
	le32p_replace_bits((__le32 *)(table) + 6, val, BIT(30));
	le32p_replace_bits((__le32 *)(table) + 14, SET_CMC_TBL_MASK_ANTSEL_C,
			   BIT(30));
}
#define SET_CMC_TBL_MASK_ANTSEL_D BIT(0)
static inline void SET_CMC_TBL_ANTSEL_D(void *table, u32 val)
{
	le32p_replace_bits((__le32 *)(table) + 6, val, BIT(31));
	le32p_replace_bits((__le32 *)(table) + 14, SET_CMC_TBL_MASK_ANTSEL_D,
			   BIT(31));
}
#define SET_CMC_TBL_MASK_MGQ_RPT_EN BIT(0)
static inline void SET_CMC_TBL_MGQ_RPT_EN(void *table, u32 val)
{
	le32p_replace_bits((__le32 *)(table) + 1, val, BIT(21));
	le32p_replace_bits((__le32 *)(table) + 9, SET_CMC_TBL_MASK_MGQ_RPT_EN,
			   BIT(21));
}
#define SET_CMC_TBL_MASK_DOPPLER_CTRL GENMASK(1, 0)
static inline void SET_CMC_TBL_DOPPLER_CTRL(void *table, u32 val)
{
	le32p_replace_bits((__le32 *)(table) + 7, val, GENMASK(19, 18));
	le32p_replace_bits((__le32 *)(table) + 15, SET_CMC_TBL_MASK_DOPPLER_CTRL,
			   GENMASK(19, 18));
}
#define SET_CMC_TBL_MASK_TXPWR_TOLERENCE GENMASK(3, 0)
static inline void SET_CMC_TBL_TXPWR_TOLERENCE(void *table, u32 val)
{
	le32p_replace_bits((__le32 *)(table) + 7, val, GENMASK(27, 24));
	le32p_replace_bits((__le32 *)(table) + 15, SET_CMC_TBL_MASK_TXPWR_TOLERENCE,
			   GENMASK(27, 24));
}
#define SET_CMC_TBL_MASK_DATA_DCM BIT(0)
static inline void SET_CMC_TBL_DATA_DCM(void *table, u32 val)
{
	le32p_replace_bits((__le32 *)(table) + 5, val, BIT(12));
	le32p_replace_bits((__le32 *)(table) + 13, SET_CMC_TBL_MASK_DATA_DCM,
			   BIT(12));
}
#define H2C_CL_MAC_FR_EXCHG		0x5
#define H2C_FUNC_MAC_CCTLINFO_UD	0x2
#define H2C_CMC_TBL_LEN 68

/* fw.c */
static void __rtw89_fw_h2c_set_tx_path(struct rtw89_dev *rtwdev,
				       struct sk_buff *skb)
{
	const struct rtw89_chip_info *chip = rtwdev->chip;
	struct rtw89_hal *hal = &rtwdev->hal;
	u8 ntx_path;
	u8 map_b;

	if (chip->rf_path_num == 1) {
		ntx_path = RF_A;
		map_b = 0;
	} else {
		ntx_path = hal->antenna_tx ? hal->antenna_tx : RF_AB;
		map_b = ntx_path == RF_AB ? 1 : 0;
	}

	SET_CMC_TBL_NTX_PATH_EN(skb->data, ntx_path);
	SET_CMC_TBL_PATH_MAP_A(skb->data, 0);
	SET_CMC_TBL_PATH_MAP_B(skb->data, map_b);
	SET_CMC_TBL_PATH_MAP_C(skb->data, 0);
	SET_CMC_TBL_PATH_MAP_D(skb->data, 0);
}


/* fw.h: SET_CMC_TBL_* used by rtw89_fw_h2c_assoc_cmac_tbl() */
#define SET_CMC_TBL_MASK_DISRTSFB BIT(0)
static inline void SET_CMC_TBL_DISRTSFB(void *table, u32 val)
{
	le32p_replace_bits((__le32 *)(table) + 1, val, BIT(25));
	le32p_replace_bits((__le32 *)(table) + 9, SET_CMC_TBL_MASK_DISRTSFB,
			   BIT(25));
}
#define SET_CMC_TBL_MASK_DISDATAFB BIT(0)
static inline void SET_CMC_TBL_DISDATAFB(void *table, u32 val)
{
	le32p_replace_bits((__le32 *)(table) + 1, val, BIT(26));
	le32p_replace_bits((__le32 *)(table) + 9, SET_CMC_TBL_MASK_DISDATAFB,
			   BIT(26));
}
#define SET_CMC_TBL_MASK_RTS_RTY_LOWEST_RATE GENMASK(3, 0)
static inline void SET_CMC_TBL_RTS_RTY_LOWEST_RATE(void *table, u32 val)
{
	le32p_replace_bits((__le32 *)(table) + 2, val, GENMASK(31, 28));
	le32p_replace_bits((__le32 *)(table) + 10, SET_CMC_TBL_MASK_RTS_RTY_LOWEST_RATE,
			   GENMASK(31, 28));
}
#define SET_CMC_TBL_MASK_RTS_TXCNT_LMT_SEL BIT(0)
static inline void SET_CMC_TBL_RTS_TXCNT_LMT_SEL(void *table, u32 val)
{
	le32p_replace_bits((__le32 *)(table) + 2, val, BIT(11));
	le32p_replace_bits((__le32 *)(table) + 10, SET_CMC_TBL_MASK_RTS_TXCNT_LMT_SEL,
			   BIT(11));
}
#define SET_CMC_TBL_MASK_DATA_TXCNT_LMT_SEL BIT(0)
static inline void SET_CMC_TBL_DATA_TXCNT_LMT_SEL(void *table, u32 val)
{
	le32p_replace_bits((__le32 *)(table) + 3, val, BIT(6));
	le32p_replace_bits((__le32 *)(table) + 11, SET_CMC_TBL_MASK_DATA_TXCNT_LMT_SEL,
			   BIT(6));
}
#define SET_CMC_TBL_MASK_ULDL BIT(0)
static inline void SET_CMC_TBL_ULDL(void *table, u32 val)
{
	le32p_replace_bits((__le32 *)(table) + 7, val, BIT(17));
	le32p_replace_bits((__le32 *)(table) + 15, SET_CMC_TBL_MASK_ULDL,
			   BIT(17));
}
#define SET_CMC_TBL_MASK_MULTI_PORT_ID GENMASK(2, 0)
static inline void SET_CMC_TBL_MULTI_PORT_ID(void *table, u32 val)
{
	le32p_replace_bits((__le32 *)(table) + 5, val, GENMASK(2, 0));
	le32p_replace_bits((__le32 *)(table) + 13, SET_CMC_TBL_MASK_MULTI_PORT_ID,
			   GENMASK(2, 0));
}
#define SET_CMC_TBL_MASK_NOMINAL_PKT_PADDING GENMASK(1, 0)
static inline void SET_CMC_TBL_NOMINAL_PKT_PADDING(void *table, u32 val)
{
	le32p_replace_bits((__le32 *)(table) + 7, val, GENMASK(21, 20));
	le32p_replace_bits((__le32 *)(table) + 15, SET_CMC_TBL_MASK_NOMINAL_PKT_PADDING,
			   GENMASK(21, 20));
}
static inline void SET_CMC_TBL_NOMINAL_PKT_PADDING40(void *table, u32 val)
{
	le32p_replace_bits((__le32 *)(table) + 7, val, GENMASK(23, 22));
	le32p_replace_bits((__le32 *)(table) + 15, SET_CMC_TBL_MASK_NOMINAL_PKT_PADDING,
			   GENMASK(23, 22));
}
static inline void SET_CMC_TBL_NOMINAL_PKT_PADDING80(void *table, u32 val)
{
	le32p_replace_bits((__le32 *)(table) + 7, val, GENMASK(31, 30));
	le32p_replace_bits((__le32 *)(table) + 15, SET_CMC_TBL_MASK_NOMINAL_PKT_PADDING,
			   GENMASK(31, 30));
}
static inline void SET_CMC_TBL_NOMINAL_PKT_PADDING160(void *table, u32 val)
{
	le32p_replace_bits((__le32 *)(table) + 8, val, GENMASK(29, 28));
	le32p_replace_bits((__le32 *)(table) + 16, SET_CMC_TBL_MASK_NOMINAL_PKT_PADDING,
			   GENMASK(29, 28));
}
#define SET_CMC_TBL_MASK_BSR_QUEUE_SIZE_FORMAT BIT(0)
static inline void SET_CMC_TBL_BSR_QUEUE_SIZE_FORMAT(void *table, u32 val)
{
	le32p_replace_bits((__le32 *)(table) + 6, val, BIT(13));
	le32p_replace_bits((__le32 *)(table) + 14, SET_CMC_TBL_MASK_BSR_QUEUE_SIZE_FORMAT,
			   BIT(13));
}


/* fw.h: RA H2C (AX, struct rtw89_h2c_ra) and its class */
struct rtw89_h2c_ra {
	__le32 w0;
	__le32 w1;
	__le32 w2;
	__le32 w3;
} __packed;

#define RTW89_H2C_RA_W0_IS_DIS BIT(0)
#define RTW89_H2C_RA_W0_MODE GENMASK(5, 1)
#define RTW89_H2C_RA_W0_BW_CAP GENMASK(7, 6)
#define RTW89_H2C_RA_W0_MACID GENMASK(15, 8)
#define RTW89_H2C_RA_W0_DCM BIT(16)
#define RTW89_H2C_RA_W0_ER BIT(17)
#define RTW89_H2C_RA_W0_INIT_RATE_LV GENMASK(19, 18)
#define RTW89_H2C_RA_W0_UPD_ALL BIT(20)
#define RTW89_H2C_RA_W0_SGI BIT(21)
#define RTW89_H2C_RA_W0_LDPC BIT(22)
#define RTW89_H2C_RA_W0_STBC BIT(23)
#define RTW89_H2C_RA_W0_SS_NUM GENMASK(26, 24)
#define RTW89_H2C_RA_W0_GILTF GENMASK(29, 27)
#define RTW89_H2C_RA_W0_UPD_BW_NSS_MASK BIT(30)
#define RTW89_H2C_RA_W0_UPD_MASK BIT(31)
#define RTW89_H2C_RA_W1_RAMASK_LO32 GENMASK(31, 0)
#define RTW89_H2C_RA_W2_RAMASK_HI32 GENMASK(30, 0)
#define RTW89_H2C_RA_W3_FIX_GILTF_EN BIT(11)
#define RTW89_H2C_RA_W3_FIX_GILTF GENMASK(14, 12)

/* core.h enum rtw89_ra_mode; phy.h RA masks (8852B: 2 TX streams) */
#define RTW89_RA_MODE_CCK	BIT(0)
#define RTW89_RA_MODE_OFDM	BIT(1)
#define RTW89_RA_MODE_HT	BIT(2)
#define RA_MASK_CCK_RATES	0xfULL			/* GENMASK_ULL(3, 0) */
#define RA_MASK_OFDM_RATES	0xff0ULL		/* GENMASK_ULL(11, 4) */
#define RA_MASK_SUBCCK_RATES	0x5ULL
#define RA_MASK_SUBOFDM_RATES	0x10ULL
#define RA_MASK_HT_1SS_RATES	0xff000ULL		/* GENMASK_ULL(19, 12) */
#define RA_MASK_HT_2SS_RATES	0xff000000ULL		/* GENMASK_ULL(31, 24) */


/* Beacon glue (not rtw89 code) */

/* rate argument of rtw89_ax_fill_txdesc(): let the firmware's RA choose */
#define RTW89_AX_RATE_BY_FW	0xffff

#ifndef le32_encode_bits
#define le32_encode_bits(v, m)	cpu_to_le32(u32_encode_bits(v, m))
#endif
#ifndef RTW89_HW_RATE_CCK1
#define RTW89_HW_RATE_CCK1	0x0	/* core.h enum rtw89_hw_rate */
#define RTW89_HW_RATE_OFDM6	0x4
#endif

int rtw89_ax_assoc_cmac_tbl(u8 *buf, u8 macid, u8 port, int band_2g);
int rtw89_ax_ra(u8 *buf, u8 macid, int band_2g, u16 legacy,
	const u8 *ht_rx_mask, int ht_sgi20, int ht_ldpc, int ht_stbc);

/*
 * One TX descriptor (24-byte WD body + 24-byte WD info) for a frame on the
 * SDIO data path. Management frames as rtw89_core_tx_update_mgmt_info():
 * HW SSN select/mode 1, fixed rate (CCK1 on 2.4 GHz, OFDM6 on 5 GHz),
 * no rate fallback. Data frames (milestone 4b: no rate adaptation yet) the
 * same fixed rate. STF_MODE is set as rtw89_usb_ops_tx_write() does and
 * as the vendor driver's txdes_proc_*_8852b() does for SDIO.
 * Returns the descriptor length.
 */
int
rtw89_ax_fill_txdesc(void *buf, u32 pkt_size, u8 ch_dma, u8 qsel, u8 mac_id,
	u16 rate, u16 seq, int mgmt, int is_bmc, int rpt_sn)
{
	struct rtw89_tx_desc_info desc_info;
	struct rtw89_txwd_body *txwd_body = buf;

	memset(&desc_info, 0, sizeof(desc_info));
	desc_info.pkt_size = pkt_size;
	desc_info.ch_dma = ch_dma;
	desc_info.qsel = qsel;
	desc_info.mac_id = mac_id;
	desc_info.is_bmc = is_bmc;
	desc_info.seq = seq;	/* rtw89_core_tx_update_desc_info(): from the header */
	desc_info.en_wd_info = true;
	if (rpt_sn >= 0) {
		/*
		 * 4b2: ask for a TX report (C2H class MISC, func TX_REPORT) as
		 * rtw89 does for frames that need a status (desc_info->report,
		 * ->sn); the CMAC table has MGQ_RPT_EN set for this.
		 */
		desc_info.report = true;
		desc_info.sn = rpt_sn & 0xf;
	}
	if (rate == RTW89_AX_RATE_BY_FW) {
		/* 4d: firmware rate adaptation (RA H2C sent at RUN) */
		desc_info.use_rate = false;
		desc_info.dis_data_fb = false;
	} else {
		desc_info.use_rate = true;
		desc_info.dis_data_fb = true;
		desc_info.data_rate = rate;
	}
	if (mgmt) {
		desc_info.hw_ssn_sel = RTW89_MGMT_HW_SSN_SEL;
		desc_info.hw_seq_mode = RTW89_MGMT_HW_SEQ_MODE;
	}

	memset(buf, 0, sizeof(struct rtw89_txwd_body)
		+ sizeof(struct rtw89_txwd_info));
	rtw89_core_fill_txdesc(NULL, &desc_info, buf);
	txwd_body->dword0 |= cpu_to_le32(RTW89_TXWD_BODY0_STF_MODE);
	return sizeof(struct rtw89_txwd_body) + sizeof(struct rtw89_txwd_info);
}


/*
 * WL owns the antenna and the PTA: what rtw89's coex does for
 * BTC_ANT_WONLY (_set_ant(): _set_gnt(PHY_ALL, GNT_SW_HI, GNT_SW_LO),
 * then rtw89_chip_cfg_ctrl_path(BTC_CTRL_BY_WL)). Beacon has no BT coex;
 * without B_AX_LTE_MUX_CTRL_PATH, BT keeps the arbiter and management TX
 * stalls (reported for this chip on the K1).
 */
int
rtw89_ax_wl_only_ant(void *mem)
{
	struct rtw89_dev *rtwdev = mem;
	struct rtw89_mac_ax_coex_gnt gnt;
	int i, ret;

	memset(&gnt, 0, sizeof(gnt));
	for (i = 0; i < RTW89_MAC_AX_COEX_GNT_NR; i++) {
		gnt.band[i].gnt_wl_sw_en = 1;
		gnt.band[i].gnt_wl = 1;
		gnt.band[i].gnt_bt_sw_en = 1;
		gnt.band[i].gnt_bt = 0;
	}
	ret = rtw89_mac_cfg_gnt(rtwdev, &gnt);
	rtw89_mac_cfg_ctrl_path(rtwdev, true);
	return ret;
}

/*
 * The body of rtw89_fw_h2c_default_cmac_tbl() (fw.c) for an AX chip with
 * h2c_cctl_func_id = H2C_FUNC_MAC_CCTLINFO_UD, station role, no TX reports:
 * the same SET_* calls into a H2C_CMC_TBL_LEN buffer. The caller sends it
 * as H2C cat MAC, class H2C_CL_MAC_FR_EXCHG, func H2C_FUNC_MAC_CCTLINFO_UD,
 * done-ack. Returns the length.
 */
int
rtw89_ax_default_cmac_tbl(void *mem, u8 *buf, u8 macid)
{
	struct rtw89_dev *rtwdev = mem;
	struct sk_buff skb_s = { buf }, *skb = &skb_s;

	memset(buf, 0, H2C_CMC_TBL_LEN);
	SET_CTRL_INFO_MACID(skb->data, macid);
	SET_CTRL_INFO_OPERATION(skb->data, 1);
	SET_CMC_TBL_TXPWR_MODE(skb->data, 0);
	__rtw89_fw_h2c_set_tx_path(rtwdev, skb);
	SET_CMC_TBL_ANTSEL_A(skb->data, 0);
	SET_CMC_TBL_ANTSEL_B(skb->data, 0);
	SET_CMC_TBL_ANTSEL_C(skb->data, 0);
	SET_CMC_TBL_ANTSEL_D(skb->data, 0);
	/* 4b2: as rtw89 with hci.tx_rpt_enabled (USB): management TX reports */
	SET_CMC_TBL_MGQ_RPT_EN(skb->data, 1);
	SET_CMC_TBL_DOPPLER_CTRL(skb->data, 0);
	SET_CMC_TBL_TXPWR_TOLERENCE(skb->data, 0);
	return H2C_CMC_TBL_LEN;
}


/*
 * The body of rtw89_fw_h2c_assoc_cmac_tbl() (fw.c) for the 8852B
 * (h2c_cctl_func_id = H2C_FUNC_MAC_CCTLINFO_UD), a station without HE (so
 * all nominal packet paddings are 0 and the BSR format is 0), not P2P.
 * Lowest RTS retry rate CCK1 on 2.4 GHz, OFDM6 on 5 GHz. Sent like the
 * default table: cat MAC, class H2C_CL_MAC_FR_EXCHG, H2C_FUNC_MAC_CCTLINFO_UD.
 */
int
rtw89_ax_assoc_cmac_tbl(u8 *buf, u8 macid, u8 port, int band_2g)
{
	struct sk_buff skb_s = { buf }, *skb = &skb_s;
	u8 pads[4] = { 0, 0, 0, 0 };
	u16 lowest_rate = band_2g ? RTW89_HW_RATE_CCK1 : RTW89_HW_RATE_OFDM6;

	memset(buf, 0, H2C_CMC_TBL_LEN);
	SET_CTRL_INFO_MACID(skb->data, macid);
	SET_CTRL_INFO_OPERATION(skb->data, 1);
	SET_CMC_TBL_DISRTSFB(skb->data, 1);
	SET_CMC_TBL_DISDATAFB(skb->data, 1);
	SET_CMC_TBL_RTS_RTY_LOWEST_RATE(skb->data, lowest_rate);
	SET_CMC_TBL_RTS_TXCNT_LMT_SEL(skb->data, 0);
	SET_CMC_TBL_DATA_TXCNT_LMT_SEL(skb->data, 0);
	SET_CMC_TBL_ULDL(skb->data, 1);
	SET_CMC_TBL_MULTI_PORT_ID(skb->data, port);
	SET_CMC_TBL_NOMINAL_PKT_PADDING(skb->data, pads[0]);
	SET_CMC_TBL_NOMINAL_PKT_PADDING40(skb->data, pads[1]);
	SET_CMC_TBL_NOMINAL_PKT_PADDING80(skb->data, pads[2]);
	SET_CMC_TBL_NOMINAL_PKT_PADDING160(skb->data, pads[3]);
	SET_CMC_TBL_BSR_QUEUE_SIZE_FORMAT(skb->data, 0);
	return H2C_CMC_TBL_LEN;
}

/*
 * phy.c rtw89_phy_ra_sta_update() for a non-HE/VHT station, 20 MHz, as a
 * function of flat inputs, then the AX body of fw.c rtw89_fw_h2c_ra()
 * (no CSI). Inputs, in rtw89's bit order:
 *   legacy: mac80211 supp_rates style bitmap for the band (2.4 GHz: bit 0-3
 *           CCK 1/2/5.5/11, bit 4-11 OFDM 6..54; 5 GHz: bit 0-7 OFDM 6..54)
 *   ht_rx_mask: the AP's HT MCS RX bitmap bytes 0-1 (0 = no HT)
 * rtw89's RSSI-based mask trim (rtw89_phy_ra_mask_rssi) is left out: the
 * firmware starts from init_rate_lv 0 and moves within the mask itself.
 * Sent as cat OUTSRC (2), class RA (1), func MACIDCFG (0).
 * Returns the body length (16).
 */
int
rtw89_ax_ra(u8 *buf, u8 macid, int band_2g, u16 legacy,
	const u8 *ht_rx_mask, int ht_sgi20, int ht_ldpc, int ht_stbc)
{
	struct rtw89_h2c_ra *h2c = (struct rtw89_h2c_ra *)buf;
	u64 ra_mask = 0, ra_mask_bak, mask;
	u8 mode = 0, ss_num = 0;
	bool ht = ht_rx_mask != NULL && (ht_rx_mask[0] | ht_rx_mask[1]) != 0;

	if (ht) {
		mode |= RTW89_RA_MODE_HT;
		ra_mask |= ((u64)ht_rx_mask[1] << 24) |
			   ((u64)ht_rx_mask[0] << 12);
		ss_num = ht_rx_mask[1] != 0 ? 1 : 0;
	}
	if (band_2g) {
		ra_mask |= legacy;
		if (legacy & 0xf)
			mode |= RTW89_RA_MODE_CCK;
		if (legacy & 0xff0)
			mode |= RTW89_RA_MODE_OFDM;
	} else {
		ra_mask |= (u64)legacy << 4;
		mode |= RTW89_RA_MODE_OFDM;
	}

	ra_mask_bak = ra_mask;
	if (mode >= RTW89_RA_MODE_HT) {
		mask = RA_MASK_HT_1SS_RATES | RA_MASK_HT_2SS_RATES;
		if (mode & RTW89_RA_MODE_OFDM)
			mask |= RA_MASK_SUBOFDM_RATES;
		if (mode & RTW89_RA_MODE_CCK)
			mask |= RA_MASK_SUBCCK_RATES;
		ra_mask &= mask;
	} else if (mode & RTW89_RA_MODE_OFDM) {
		ra_mask &= (RA_MASK_OFDM_RATES | RA_MASK_SUBCCK_RATES);
	}
	if (ra_mask == 0)	/* rtw89_phy_ra_mask_recover() */
		ra_mask = ra_mask_bak;

	memset(h2c, 0, sizeof(*h2c));
	h2c->w0 = le32_encode_bits(mode, RTW89_H2C_RA_W0_MODE) |
		  le32_encode_bits(0 /* RTW89_CHANNEL_WIDTH_20 */, RTW89_H2C_RA_W0_BW_CAP) |
		  le32_encode_bits(macid, RTW89_H2C_RA_W0_MACID) |
		  le32_encode_bits(0, RTW89_H2C_RA_W0_DCM) |
		  le32_encode_bits(0, RTW89_H2C_RA_W0_ER) |
		  le32_encode_bits(0, RTW89_H2C_RA_W0_INIT_RATE_LV) |
		  le32_encode_bits(0, RTW89_H2C_RA_W0_UPD_ALL) |
		  le32_encode_bits(ht && ht_sgi20, RTW89_H2C_RA_W0_SGI) |
		  le32_encode_bits(ht && ht_ldpc, RTW89_H2C_RA_W0_LDPC) |
		  le32_encode_bits(ht && ht_stbc, RTW89_H2C_RA_W0_STBC) |
		  le32_encode_bits(ss_num, RTW89_H2C_RA_W0_SS_NUM) |
		  le32_encode_bits(0, RTW89_H2C_RA_W0_GILTF) |
		  le32_encode_bits(0, RTW89_H2C_RA_W0_UPD_BW_NSS_MASK) |
		  le32_encode_bits(0, RTW89_H2C_RA_W0_UPD_MASK);
	h2c->w1 = le32_encode_bits((u32)ra_mask, RTW89_H2C_RA_W1_RAMASK_LO32);
	h2c->w2 = le32_encode_bits((u32)(ra_mask >> 32), RTW89_H2C_RA_W2_RAMASK_HI32);
	h2c->w3 = le32_encode_bits(0, RTW89_H2C_RA_W3_FIX_GILTF_EN) |
		  le32_encode_bits(0, RTW89_H2C_RA_W3_FIX_GILTF);
	return sizeof(*h2c);
}
