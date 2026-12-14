/* SPDX-License-Identifier: GPL-2.0 OR BSD-3-Clause */
/*
 * Beacon: the small part of the Linux rtw89 environment that the copied AX
 * MAC init code (rtw89_mac_ax.c) needs, mapped onto the SDIO register
 * access of if_rtw89_sdio.c. RTL8852B (SDIO) only.
 */
#ifndef RTW89_COMPAT_H
#define RTW89_COMPAT_H

#include <sys/types.h>
#include <stdbool.h>
#include <stdint.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef int32_t s32;
typedef int8_t s8;
typedef int16_t s16;
typedef uint64_t u64;

#ifndef BIT
#define BIT(n)			(1U << (n))
#endif
#define GENMASK(h, l)	(((~0U) >> (31 - (h))) & ((~0U) << (l)))

static inline u32 rtw89_lowbit(u32 m) { return m & (~m + 1); }
#define FIELD_PREP(m, v)	(((u32)(v) * rtw89_lowbit(m)) & (m))
#define FIELD_GET(m, v)		(((u32)(v) & (m)) / rtw89_lowbit(m))
#define u32_encode_bits(v, m)	FIELD_PREP(m, v)
#define u32_get_bits(v, m)		FIELD_GET(m, v)
#define u32_replace_bits(o, v, m) (((o) & ~(u32)(m)) | FIELD_PREP(m, v))
#define u16_replace_bits(o, v, m) ((u16)u32_replace_bits(o, v, m))
#define FIELD_PREP_CONST(m, v)	(((u32)(v) << __builtin_ctz(m)) & (m))
#define min_t(t, a, b)	((t)(a) < (t)(b) ? (t)(a) : (t)(b))
#define RTW89_R32_EA	0xEAEAEAEA
#define RTW89_R32_DEAD	0xDEADBEEF

enum rtw89_core_chip_id { RTL8852A, RTL8852B, RTL8852BT, RTL8852C, RTL8851B,
	RTL8922A };
enum rtw89_hci_type { RTW89_HCI_TYPE_PCIE, RTW89_HCI_TYPE_USB,
	RTW89_HCI_TYPE_SDIO };
enum rtw89_mac_idx { RTW89_MAC_0 = 0, RTW89_MAC_1 = 1 };
enum rtw89_mac_hwmod_sel { RTW89_DMAC_SEL = 0, RTW89_CMAC_SEL = 1 };
enum rtw89_mac_fwd_target { RTW89_FWD_DONT_CARE = 0, RTW89_FWD_TO_HOST = 1,
	RTW89_FWD_TO_WLAN_CPU = 2 };
enum rtw89_machdr_frame_type { RTW89_MGNT = 0, RTW89_CTRL = 1,
	RTW89_DATA = 2 };
enum rtw89_cv { CHIP_CAV, CHIP_CBV, CHIP_CCV, CHIP_CDV };
enum rtw89_rpr_mode { RTW89_RPR_MODE_POH = 0, RTW89_RPR_MODE_STF };

/* verbatim from rtw89 core.h */
#define RF_PATH_MAX 4
#define LNA_GAIN_NUM 7
#define TIA_GAIN_NUM 2
enum rtw89_phy_idx {
	RTW89_PHY_0 = 0,
	RTW89_PHY_1 = 1,
	RTW89_PHY_NUM,
};

enum rtw89_rf_path {
	RF_PATH_A = 0,
	RF_PATH_B = 1,
	RF_PATH_C = 2,
	RF_PATH_D = 3,
	RF_PATH_AB,
	RF_PATH_AC,
	RF_PATH_AD,
	RF_PATH_BC,
	RF_PATH_BD,
	RF_PATH_CD,
	RF_PATH_ABC,
	RF_PATH_ABD,
	RF_PATH_ACD,
	RF_PATH_BCD,
	RF_PATH_ABCD,
};

enum rtw89_qta_mode {
	RTW89_QTA_SCC,
	RTW89_QTA_DBCC,
	RTW89_QTA_DLFW,
	RTW89_QTA_WOW,

	/* keep last */
	RTW89_QTA_INVALID,
};

enum rtw89_phy_bb_gain_band {
	RTW89_BB_GAIN_BAND_2G = 0,
	RTW89_BB_GAIN_BAND_5G_L = 1,
	RTW89_BB_GAIN_BAND_5G_M = 2,
	RTW89_BB_GAIN_BAND_5G_H = 3,
	RTW89_BB_GAIN_BAND_6G_L = 4,
	RTW89_BB_GAIN_BAND_6G_M = 5,
	RTW89_BB_GAIN_BAND_6G_H = 6,
	RTW89_BB_GAIN_BAND_6G_UH = 7,

	RTW89_BB_GAIN_BAND_NR,
};

enum rtw89_phy_bb_rxsc_num {
	RTW89_BB_RXSC_NUM_40 = 9, /* SC: 0, 1~8 */
	RTW89_BB_RXSC_NUM_80 = 13, /* SC: 0, 1~8, 9~12 */
	RTW89_BB_RXSC_NUM_160 = 15, /* SC: 0, 1~8, 9~12, 13~14 */
};

struct rtw89_phy_bb_gain_info {
	s8 lna_gain[RTW89_BB_GAIN_BAND_NR][RF_PATH_MAX][LNA_GAIN_NUM];
	s8 tia_gain[RTW89_BB_GAIN_BAND_NR][RF_PATH_MAX][TIA_GAIN_NUM];
	s8 lna_gain_bypass[RTW89_BB_GAIN_BAND_NR][RF_PATH_MAX][LNA_GAIN_NUM];
	s8 lna_op1db[RTW89_BB_GAIN_BAND_NR][RF_PATH_MAX][LNA_GAIN_NUM];
	s8 tia_lna_op1db[RTW89_BB_GAIN_BAND_NR][RF_PATH_MAX]
			[LNA_GAIN_NUM + 1]; /* TIA0_LNA0~6 + TIA1_LNA6 */
	s8 rpl_ofst_20[RTW89_BB_GAIN_BAND_NR][RF_PATH_MAX];
	s8 rpl_ofst_40[RTW89_BB_GAIN_BAND_NR][RF_PATH_MAX]
		      [RTW89_BB_RXSC_NUM_40];
	s8 rpl_ofst_80[RTW89_BB_GAIN_BAND_NR][RF_PATH_MAX]
		      [RTW89_BB_RXSC_NUM_80];
	s8 rpl_ofst_160[RTW89_BB_GAIN_BAND_NR][RF_PATH_MAX]
		       [RTW89_BB_RXSC_NUM_160];
};

/* milestone 3c: state of the copied RF calibration (verbatim types) */
#include "rtw89_core_ax.h"

/* Beacon: Linux DECLARE_EWMA(thermal, 4, 4) holder; read = last value */
struct ewma_thermal { unsigned long internal; };

struct rtw89_reg3_def { u32 addr; u32 mask; u32 data; };
struct rtw89_rrsr_cfgs { struct rtw89_reg3_def ref_rate;
	struct rtw89_reg3_def rsc; };

struct rtw89_chip_info {
	enum rtw89_core_chip_id chip_id;
	const struct rtw89_rrsr_cfgs *rrsr_cfgs;
	u8 rf_path_num;
	const u32 *rf_base_addr;
	u32 phycap_addr;
};

struct rtw89_dev {
	void *sc;		/* struct rtw_softc */
	const struct rtw89_chip_info *chip;
	struct { enum rtw89_hci_type type; } hci;
	struct { struct { u16 ple_pg_size; u16 c0_rx_qta; u16 c1_rx_qta; }
		dle_info; enum rtw89_qta_mode qta_mode; } mac;
	/* the leading members of rtw89 core.h struct rtw89_hal */
	struct rtw89_hal {
		u32 rx_fltr;
		u8 cv;
		u8 cid;
		u8 acv;
		u16 aid;
		u32 antenna_tx;
		u32 antenna_rx;
		u8 tx_nss;
		u8 rx_nss;
		bool tx_path_diversity;
		bool ant_diversity;
		bool ant_diversity_fixed;
		bool support_cckpd;
		bool support_igi;
		bool no_mcs_12_13;
		bool no_eht;
	} hal;
	/* milestone 3c: BB/RF */
	struct rtw89_efuse efuse;
	struct rtw89_phy_efuse_gain efuse_gain;
	struct rtw89_power_trim_info pwr_trim;
	struct { struct { u32 flags; } conf; } hw[1];	/* ieee80211_hw->conf */
	bool dbcc_en;
	union { struct rtw89_phy_bb_gain_info ax; } bb_gain;
	/* milestone 3c: RF calibration state (rtw8852b_rfk.c) */
	struct rtw89_dack_info dack;
	struct rtw89_iqk_info iqk;
	struct rtw89_dpk_info dpk;
	struct rtw89_tssi_info tssi;
	struct rtw89_rfk_mcc_info rfk_mcc;
	bool is_tssi_mode[RF_PATH_MAX];
	struct rtw89_fem_info fem;
	struct { struct ewma_thermal avg_thermal[RF_PATH_MAX]; } phystat;
	struct { struct { const struct rtw89_fw_txpwr_track_cfg *txpwr_trk; }
		elm_info; } fw;
	struct rtw89_chan chan;		/* Beacon: the one channel context */
	bool chan_set;			/* Beacon: a channel was set */
};

/* provided by if_rtw89_sdio.c */
u32 rtw89_sdio_read(void *sc, u32 addr, int size);
void rtw89_sdio_write(void *sc, u32 addr, int size, u32 val);
int rtw89_sdio_printf(const char *fmt, ...);
void rtw89_sdio_udelay(u32 us);
u32 rtw89_sdio_io_errors(void *sc);
u64 rtw89_sdio_time_us(void);

static inline u32 rtw89_read32(struct rtw89_dev *d, u32 a)
{ return rtw89_sdio_read(d->sc, a, 4); }
static inline u16 rtw89_read16(struct rtw89_dev *d, u32 a)
{ return rtw89_sdio_read(d->sc, a, 2); }
static inline u8 rtw89_read8(struct rtw89_dev *d, u32 a)
{ return rtw89_sdio_read(d->sc, a, 1); }
#define rtw89_write8(d, a, v)	rtw89_sdio_write((d)->sc, a, 1, v)
#define rtw89_write16(d, a, v)	rtw89_sdio_write((d)->sc, a, 2, v)
#define rtw89_write32(d, a, v)	rtw89_sdio_write((d)->sc, a, 4, v)
#define RTW89_RMW(d, a, n, c, s) \
	rtw89_sdio_write((d)->sc, a, n, \
		(rtw89_sdio_read((d)->sc, a, n) & ~(u32)(c)) | (s))
#define rtw89_write8_set(d, a, b)	RTW89_RMW(d, a, 1, 0, b)
#define rtw89_write8_clr(d, a, b)	RTW89_RMW(d, a, 1, b, 0)
#define rtw89_write16_set(d, a, b)	RTW89_RMW(d, a, 2, 0, b)
#define rtw89_write16_clr(d, a, b)	RTW89_RMW(d, a, 2, b, 0)
#define rtw89_write32_set(d, a, b)	RTW89_RMW(d, a, 4, 0, b)
#define rtw89_write32_clr(d, a, b)	RTW89_RMW(d, a, 4, b, 0)
#define rtw89_write8_mask(d, a, m, v)	RTW89_RMW(d, a, 1, m, FIELD_PREP(m, v))
#define rtw89_write16_mask(d, a, m, v)	RTW89_RMW(d, a, 2, m, FIELD_PREP(m, v))
#define rtw89_write32_mask(d, a, m, v)	RTW89_RMW(d, a, 4, m, FIELD_PREP(m, v))
#define rtw89_read32_mask(d, a, m)	FIELD_GET(m, rtw89_read32(d, a))
#define rtw89_io_pack(d)	do { } while (0)
#define rtw89_io_unpack(d)	do { } while (0)

#define rtw89_err(d, ...)	rtw89_sdio_printf(__VA_ARGS__)
#define rtw89_warn(d, ...)	rtw89_sdio_printf(__VA_ARGS__)
#define rtw89_debug(d, ...)	do { } while (0)

#define udelay(x)	rtw89_sdio_udelay(x)
#define fsleep(x)	rtw89_sdio_udelay(x)
#define mdelay(x)	rtw89_sdio_udelay((x) * 1000)

/* read_poll_timeout(op, val, cond, sleep_us, timeout_us, sleep_before,
 * args...) */
#define read_poll_timeout_atomic read_poll_timeout
#define read_poll_timeout(op, val, cond, sleep_us, timeout_us, sb, ...) \
({ \
	u32 __left = (timeout_us); \
	int __ret = 0; \
	for (;;) { \
		(val) = op(__VA_ARGS__); \
		if (cond) \
			break; \
		if (__left == 0) { \
			__ret = -ETIMEDOUT; \
			break; \
		} \
		rtw89_sdio_udelay((sleep_us) ? (sleep_us) : 1); \
		__left = __left > ((sleep_us) ? (sleep_us) : 1) \
			? __left - ((sleep_us) ? (sleep_us) : 1) : 0; \
	} \
	__ret; \
})

static inline bool rtw89_is_rtl885xb(struct rtw89_dev *d)
{
	return d->chip->chip_id == RTL8852B || d->chip->chip_id == RTL8851B
		|| d->chip->chip_id == RTL8852BT;
}


/* AX band 1 registers are band 0 + 0x2000 (RTW89_MAC_AX_BAND_REG_OFFSET);
 * only band 0 is used here */
static inline u32 rtw89_mac_reg_by_idx(struct rtw89_dev *d, u32 reg, u8 band)
{
	(void)d;
	return band == 0 ? reg : reg + 0x2000;
}

int rtw89_ax_sdio_dle_hfc_scc(struct rtw89_dev *d);
/* entry points if_rtw89_sdio.c calls; "dev" is rtw89_ax_dev_size() bytes */
size_t rtw89_ax_dev_size(void);
void rtw89_ax_dev_setup(void *dev, void *sc, u8 cv, u8 rfe_type);
int rtw89_ax_mac_init(void *dev);
int rtw89_ax_phy_init(void *dev);
void rtw89_ax_efuse_parse(void *dev, const u8 *log_map, const u8 *phycap);
int rtw89_ax_rfk_init(void *dev);
int rtw89_ax_set_channel(void *dev, u8 ch, int band_5g);
u32 rtw89_ax_read_rf(void *dev, u8 path, u32 addr);

#endif
