/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Beacon: Realtek RTL8852BS (802.11ax, SDIO) - milestone 1, "probe".
 *
 * Target: the Milk-V Jupiter's on-board Wi-Fi (SpacemiT K1 sdhci1,
 * SDIO ids 0x024c:0xb852, one I/O function).
 *
 * Milestone 1: identify the chip, power the WLAN MAC on, read the e-fuse
 * and print the MAC address, find the firmware file and select the image
 * for this chip revision. All of it is CMD52 (direct for the SDIO-local
 * registers, through the SDIO indirect-access window for the WLAN
 * registers), so it works on a 1-bit bus and needs no CMD53.
 * Milestone 2: prove CMD53 and switch WLAN registers to it, SDIO and DMAC
 * pre-init (DLE quota for the download, H2C flow control), download the
 * firmware over the SDIO TX FIFO (H2C channel 12) and wait for
 * FW_INIT_RDY; then stop the firmware again.
 * The driver does not attach a network interface yet (it returns ENXIO
 * after the report). See README.md for what comes next.
 *
 * Sources (see THIRD_PARTY.md for revisions and checksums):
 *  - Realtek vendor driver rtl8852bs (GPL-2.0), as kept by Armbian
 *    (github.com/armbian/wifi-rtl8852bs):
 *      phl/hal_g6/mac/mac_ax/_sdio.c            reg_chk_sdio(), local vs.
 *                                               WLAN register domains
 *      phl/hal_g6/mac/mac_ax/mac_8852b/_sdio_8852b.c
 *                                               _r_indir_cmd52_sdio_8852b(),
 *                                               w_indir_cmd52_sdio_8852b()
 *      phl/hal_g6/mac/mac_ax/mac_8852b/pwr_seq_func_8852b.c
 *                                               mac_pwr_on_sdio_8852b()
 *      phl/hal_g6/mac/mac_ax.c                  get_chip_info() (SDIO)
 *      phl/hal_g6/mac/mac_ax/efuse.c            offset_sdio (MAC at 0x41A)
 *      phl/hal_g6/mac/hci_reg_ax.h              SDIO local registers
 *  - Linux rtw89 (GPL-2.0 OR BSD-3-Clause), torvalds master 7.4-rc6:
 *      efuse.c   rtw89_dump_physical_efuse_map_ddv(), the DDV power cut,
 *                rtw89_dump_logical_efuse_map()
 *      mac.c     rtw89_mac_write_xtal_si_ax(), rtw89_mac_reset_pwr_state_ax()
 *      fw.h/fw.c struct rtw89_mfw_hdr / rtw89_mfw_info, rtw89_mfw_recognize()
 *      reg.h     register and bit names (values checked against the vendor)
 *      rtw8852b.c e-fuse sizes
 *      mac.c     rtw89_mac_dmac_pre_init(), rtw89_mac_dle_init(),
 *                rtw89_mac_hfc_init(), rtw89_mac_{en,dis}able_cpu_ax(),
 *                rtw89_fwdl_check_path_ready_ax(), rtw89_fw_get_rdy_ax()
 *      fw.c      rtw89_fw_hdr_parser_v0(), __rtw89_fw_download*(),
 *                rtw89_fw_check_rdy()
 *      core.c    rtw89_core_fill_txdesc() (H2C/FWDL WD body)
 *  - vendor (milestone 2): mac_ax/_sdio.c tx_cmd_addr_sdio(),
 *      tx_allow_fwcmd_ch(), chk_rqd_pg_num(), _pltfm_sdio_cmd53_r*();
 *      mac_8852b/_sdio_8852b.c sdio_pre_init_8852b(), ud_fs_8852b();
 *      mac_ax/dle.c dle_mem_sdio_8852b[], mac_ax/hci_fc.c hfc_preccfg_sdio;
 *      mac_ax/init.c mac_hal_init() (WDT bits); hal_g6/hal_api_mac.c
 *      rtw_hal_mac_sdio_check_tx_allow() (8-byte / block padding)
 *
 * Copyright(c) 2019-2020 Realtek Corporation.
 * Copyright 2026, The Beacon Project (Haiku port: CMD52-only register
 *   access on the Beacon SDIO bus, milestone structure).
 *
 * The firmware is NOT part of this driver. It is loaded at run time from
 * /boot/system/non-packaged/data/firmware/rtw89/ (or the packaged
 * data/firmware/rtw89/): rtw8852b_fw-1.bin from linux-firmware (Realtek,
 * redistributable in binary form, see THIRD_PARTY.md).
 */

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/malloc.h>
#include <sys/device.h>
#include <sys/mutex.h>
#include <sys/socket.h>
#include <sys/sockio.h>
#include <sys/mbuf.h>
#include <sys/task.h>

#include <net/if.h>
#include <net/if_dl.h>
#include <net/if_media.h>
#include <net/if_types.h>

#include <netinet/in.h>
#include <netinet/if_ether.h>

#include <net80211/ieee80211_var.h>

#include <dev/sdio/haiku_sdio.h>
#include <dev/sdmmc/sdmmcvar.h>

#include <KernelExport.h>
#include <stdarg.h>
#include <OS.h>
#include <sdio_bus.h>
#include <driver_settings.h>

/* 0.7.1: bring-up diagnostics, off unless "rtw89_verbose on" */
int rtw89_sdio_verbose(void);


#define RTW_NAME				"rtw89"

#define RTW_VENDOR_REALTEK		0x024c
#define RTW_DEVICE_8852BS		0xb852	/* PID_HW_DEF_8852BS */
#define RTW_DEVICE_8852BSA		0xa85b	/* PID_HW_DEF_8852BSA (not seen yet) */

#define RTW_BLOCK_SIZE			512

/* hci_reg_ax.h: SDIO local registers (function 1, 0x1000..0x1eff) */
#define SDIO_LOCAL_REG_START	0x1000
#define SDIO_LOCAL_REG_END		0x1f00
#define R_AX_SDIO_INDIRECT_ADDR	0x1040
#define  B_AX_INDIRECT_RDY		(1U << 31)
#define R_AX_SDIO_INDIRECT_DATA	0x1044
#define R_AX_SDIO_INDIRECT_CTRL	0x1048
#define  B_AX_INDIRECT_REG_R	(1U << 3)
#define  B_AX_INDIRECT_REG_W	(1U << 2)
#define R_AX_SDIO_BUS_CTRL		0x1084
#define  B_AX_HCI_RESUME_RDY	(1U << 17)
#define  B_AX_HCI_SUS_REQ		(1U << 16)
#define R_AX_SDIO_HIMR			0x1100
#define SDIO_WAIT_CNT			50		/* mac_ax/_sdio.h */

/* rtw89 reg.h: WLAN (MAC) registers used here */
#define R_AX_SYS_ISO_CTRL		0x0000
#define  B_AX_PWC_EV2EF_B15		(1U << 15)
#define  B_AX_PWC_EV2EF_B14		(1U << 14)
#define  B_AX_ISO_EB2CORE		(1U << 8)
#define R_AX_SYS_PW_CTRL		0x0004
#define  B_AX_DIS_WLBT_PDNSUSEN_SOPC (1U << 18)
#define  B_AX_RDY_SYSPWR		(1U << 17)
#define  B_AX_EN_WLON			(1U << 16)
#define  B_AX_AFSM_PCIE_SUS_EN	(1U << 12)
#define  B_AX_AFSM_WLSUS_EN		(1U << 11)
#define  B_AX_APFM_SWLPS		(1U << 10)
#define  B_AX_APFN_ONMAC		(1U << 8)
#define R_AX_SYS_WL_EFUSE_CTRL	0x000a
#define  B_AX_AUTOLOAD_SUS		(1U << 5)
#define R_AX_SYS_ADIE_PAD_PWR_CTRL 0x0018
#define  B_AX_SYM_PADPDN_WL_PTA_1P3 (1U << 6)
#define  B_AX_SYM_PADPDN_WL_RFC_1P3 (1U << 5)
#define R_AX_AFE_LDO_CTRL		0x0020
#define  B_AX_AON_OFF_PC_EN		(1U << 23)
#define R_AX_EFUSE_CTRL			0x0030
#define  B_AX_EF_RDY			(1U << 29)
#define  B_AX_EF_ADDR_SHIFT		16
#define  B_AX_EF_ADDR_MASK		(0x7ffU << 16)
#define R_AX_EFUSE_CTRL_1_V1	0x0038
#define  B_AX_EF_BURST			(1U << 19)
#define R_AX_PLATFORM_ENABLE	0x0088
#define  B_AX_PLATFORM_EN		(1U << 0)
#define R_AX_WLLPS_CTRL			0x0090
#define  B_AX_DIS_WLBT_LPSEN_LOPC (1U << 1)
#define R_AX_PMC_DBG_CTRL2		0x00cc
#define  B_AX_SYSON_DIS_PMCR_AX_WRMSK (1U << 2)
#define R_AX_SYS_CFG1			0x00f0
#define R_AX_SYS_CHIPINFO		0x00fc
#define R_AX_SPS_DIG_ON_CTRL0	0x0200
#define  B_AX_VREFPFM_L_SHIFT	22
#define  B_AX_VREFPFM_L_MASK	(0xfU << 22)
#define  B_AX_VOL_L1_MASK		0xfU
#define R_AX_WLAN_XTAL_SI_CTRL	0x0270
#define  B_AX_WL_XTAL_SI_CMD_POLL (1U << 31)
#define  XTAL_SI_NORMAL_WRITE	0x00
#define R_AX_EECS_EESK_FUNC_SEL	0x02d8
#define  B_AX_PINMUX_EESK_FUNC_SEL_MASK (0xfU << 4)
#define R_AX_IC_PWR_STATE		0x03f0
#define  B_AX_WLMAC_PWR_STE_SHIFT 8
#define  MAC_AX_MAC_ON			1
#define R_AX_SPS_DIG_OFF_CTRL0	0x0400
#define  B_AX_C3_L1_MASK		(0x3U << 4)
#define  B_AX_C1_L1_MASK		0x3U
#define R_AX_DMAC_FUNC_EN		0x8400
#define R_AX_CMAC_FUNC_EN		0xc000

/* XTAL SI (rtw89 mac.h) */
#define XTAL_SI_XTAL_XMD_2		0x24
#define XTAL_SI_XTAL_XMD_4		0x26
#define XTAL_SI_ANAPAR_WL		0x90
#define XTAL_SI_SRAM_CTRL		0xa1

/* chip */
#define RTW_CHIPINFO_8852B		0x51	/* CHIP_ID_HW_DEF_8852B */
#define RTW_CHIP_CAV			0

/* rtw8852b.c e-fuse layout */
#define RTW_EFUSE_SEC_CTRL_SIZE	4
#define RTW_EFUSE_PHY_SIZE		1216
#define RTW_EFUSE_LOG_SIZE		2048
#define RTW_EFUSE_SDIO_MAC_ADDR	0x41a	/* vendor efuse.c offset_sdio */
#define RTW_PWR_K_CHK_OFFSET	0x5e9	/* vendor pwr_seq_func_8852b.c */
#define RTW_PWR_K_CHK_VALUE		0xaa

/* firmware (rtw89 fw.h, core.h) */
#define RTW_FW_NAME				"rtw8852b_fw-1.bin"
#define RTW_FW_NAME_OLD			"rtw8852b_fw.bin"
#define RTW89_MFW_SIG			0xff
#define RTW89_FW_NORMAL			1
#define RTW89_FW_NORMAL_CE		5

/* ---- milestone 2: firmware download ---- */

/* SDIO local registers (hci_reg_ax.h) */
#define R_AX_SDIO_TX_CTRL		0x1000
#define  B_AX_CMD53_TX_FORMAT	(1U << 13)
#define  B_AX_RXINT_READ_MASK_DIS (1U << 3)
#define  B_AX_EN_RPT_TXCRC		(1U << 9)	/* in R_AX_SDIO_BUS_CTRL */
#define R_AX_SDIO_TXPG_WP		0x1110
#define  B_AX_SDIO_ACH12_AVAL_PG_SHIFT 16
#define  B_AX_SDIO_PG_MASK		0x1fff
/* SDIO TX FIFO address (mac_ax/_sdio.h, tx_cmd_addr_sdio(), AGG mode) */
#define SDIO_TX_BASE			0x10000
#define SDIO_CMD_ADDR_TXFF_SHIFT 12
#define SDIO_8BYTE_LEN_MASK		0x0fff
#define RTW_DMA_H2C				12		/* MAC_AX_DMA_H2C / RTW89_DMA_H2C */

/* WLAN registers (rtw89 reg.h, vendor mac_reg_ax.h) */
#define R_AX_SYS_CLK_CTRL		0x0008
#define  B_AX_CPU_CLK_EN		(1U << 14)
#define R_AX_HCI_OPT_CTRL		0x0074
#define  B_AX_SDIO_DATA_PAD_SMT	(1U << 19)
#define  B_AX_WCPU_EN			(1U << 1)	/* in R_AX_PLATFORM_ENABLE */
#define  B_AX_APB_WRAP_EN		(1U << 2)	/* in R_AX_PLATFORM_ENABLE */
#define R_AX_HALT_H2C_CTRL		0x0160
#define R_AX_HALT_C2H_CTRL		0x0164
#define R_AX_HALT_H2C			0x0168
#define R_AX_HALT_C2H			0x016c
#define R_AX_SYS_CFG5			0x0170
#define  B_AX_WDT_WAKE_PCIE_EN	(1U << 10)
#define  B_AX_WDT_WAKE_USB_EN	(1U << 9)
#define R_AX_WCPU_FW_CTRL		0x01e0
#define  B_AX_WCPU_FWDL_EN		(1U << 0)
#define  B_AX_H2C_PATH_RDY		(1U << 1)
#define  B_AX_FWDL_PATH_RDY		(1U << 2)
#define  B_AX_WCPU_FWDL_STS_SHIFT 5
#define  B_AX_WCPU_FWDL_STS_MASK (7U << 5)
#define  B_AX_WDT_PLT_RST_EN	(1U << 16)
#define R_AX_BOOT_REASON		0x01e6
#define  B_AX_BOOT_REASON_MASK	0x7
#define R_AX_UDM1				0x01f4
#define R_AX_UDM2				0x01f8
#define R_AX_SEC_CTRL			0x0c00
#define  B_AX_SEC_IDMEM_SIZE_CONFIG_MASK (3U << 16)
#define R_AX_HCI_FUNC_EN		0x8380
#define  B_AX_HCI_TXDMA_EN		(1U << 0)
#define  B_AX_HCI_RXDMA_EN		(1U << 1)
#define R_AX_BOOT_DBG			0x83f0
#define  B_AX_MAC_FUNC_EN		(1U << 30)	/* in R_AX_DMAC_FUNC_EN */
#define  B_AX_DMAC_FUNC_EN		(1U << 29)
#define  B_AX_DLE_WDE_EN		(1U << 26)
#define  B_AX_DLE_PLE_EN		(1U << 23)
#define  B_AX_PKT_BUF_EN		(1U << 22)
#define  B_AX_DISPATCHER_EN		(1U << 18)
#define R_AX_DMAC_CLK_EN		0x8404
#define  B_AX_DLE_WDE_CLK_EN	(1U << 26)
#define  B_AX_DLE_PLE_CLK_EN	(1U << 23)
#define  B_AX_DISPATCHER_CLK_EN	(1U << 18)
#define R_AX_HCI_FC_CTRL		0x8a00
#define  B_AX_HCI_FC_EN			(1U << 0)
#define  B_AX_HCI_FC_CH12_EN	(1U << 3)
#define  B_AX_HCI_FC_CH12_FULL_COND_MASK (3U << 10)
#define R_AX_CH_PAGE_CTRL		0x8a04
#define  B_AX_PREC_PAGE_CH12_SHIFT 16
#define R_AX_WDE_PKTBUF_CFG		0x8c08
#define R_AX_WDE_QTA0_CFG		0x8c40	/* QTAn = 0x8c40 + 4 n */
#define R_AX_WDE_INI_STATUS		0x8d00
#define R_AX_PLE_PKTBUF_CFG		0x9008
#define R_AX_PLE_QTA0_CFG		0x9040	/* QTAn = 0x9040 + 4 n */
#define R_AX_PLE_INI_STATUS		0x9100
#define  DLE_MGN_INI_RDY		0x3		/* Q_MGN_INI_RDY | BUF_MGN_INI_RDY */
#define  DLE_PAGE_SEL_MASK		0x3
#define  DLE_START_BOUND_SHIFT	8
#define  DLE_START_BOUND_MASK	(0x3fU << 8)
#define  DLE_FREE_PAGE_SHIFT	16
#define  DLE_FREE_PAGE_MASK		(0x1fffU << 16)
#define  DLE_QTA_MAX_SHIFT		16		/* min [11:0], max [27:16] */
#define DLE_BOUND_UNIT			(8 * 1024)
#define S_AX_WDE_PAGE_SEL_64	0
#define S_AX_PLE_PAGE_SEL_128	1
#define R_AX_CK_EN				0xc004
#define R_AX_CMAC_REG_END		0xffff
#define CMAC_CLK_ALLEN			0xffffffffU
#define RTW_R32_DEAD			0xdeadbeefU
#define MAC_REG_POOL_COUNT		10

/* firmware download (rtw89 fw.h / txrx.h, vendor fwdl.c / trx_desc_8852b.c) */
#define RTW_WD_BODY_LEN			24		/* struct rtw89_txwd_body */
#define RTW_TXWD_CHANNEL_DMA_SHIFT 16
#define RTW_TXWD_FW_DL			(1U << 20)
#define RTW_TXWD_TXPKT_SIZE_MASK 0x3fff
#define H2C_HEADER_LEN			8
#define FWCMD_TYPE_H2C			0
#define H2C_CAT_MAC				0x1
#define H2C_CL_MAC_FWDL			0x3
#define H2C_FUNC_MAC_FWHDR_DL	0x0
#define FWDL_SECTION_MAX_NUM	10
#define FWDL_SECTION_CHKSUM_LEN	8
#define FWDL_SECTION_PER_PKT_LEN 2020
#define FWDL_SECURITY_SECTION_TYPE 9
#define FWDL_SECURITY_SIGLEN	512
#define FORMATTED_MSSC			0xff
#define RTW_PLE_PG_SIZE			128		/* DLFW quota: PLE 128-byte pages */
#define FWDL_WAIT_US			400000	/* FWDL_WAIT_CNT, 1 us steps */
#define RTW_FWDL_INITIAL_STATE	0
#define RTW_FWDL_CHECKSUM_FAIL	2
#define RTW_FWDL_SECURITY_FAIL	3
#define RTW_FWDL_CV_NOT_MATCH	4
#define RTW_FWDL_WCPU_FW_INIT_RDY 7
#define RTW_FWDL_TRIES			3		/* rtw89 retries 5 times */
#define RTW_TXBUF_SIZE			4096
#define RTW_PHYCAP_ADDR		0x580	/* rtw8852b_chip_info.phycap_addr */
#define RTW_PHYCAP_SIZE		128
#define RTW_EFUSE_RFE_TYPE	0x2ca	/* rtw8852bx_efuse.rfe_type (logical) */
#define RTW_PHY_REG_BASE	0x10000	/* rtw89_phy_gen_ax.cr_base */
#define EFUSE_EXTERNALPN_ADDR_AX 0x5ec	/* rtw89 efuse.c, secure-boot bytes */


struct rtw_softc {
	struct ieee80211com		 sc_ic;		/* must be first (OpenBSD glue) */
	device_t				 sc_dev;
	int						 sc_net_attached;	/* milestone 2+ */
	struct sdmmc_softc		 sc_sdmmc;
	struct sdmmc_function	*sc_sf;

	int						 sc_pwr_seq;	/* CMD52 indirect path only */
	uint8_t					 sc_chipinfo;
	uint8_t					 sc_cv;
	uint8_t					 sc_efuse_valid;
	uint8_t					 sc_macaddr[6];
	uint8_t					*sc_phy_map;
	uint8_t					*sc_log_map;

	/* selected firmware image (milestone 2 downloads it) */
	u_char					*sc_fw;
	size_t					 sc_fw_size;
	size_t					 sc_fw_offset;
	size_t					 sc_fw_len;

	/* milestone 2 */
	uint8_t					 sc_secsel[2];	/* e-fuse 0x5ec, 0x5ed */
	int						 sc_cmd53_regs;	/* WLAN registers by CMD53 */
	uint8_t					*sc_txbuf;		/* RTW_TXBUF_SIZE */
	uint8_t					*sc_rxbuf;		/* RTW_RXBUF_SIZE */
	int						 sc_io_error;	/* sticky, rtw89_mac_ax.c I/O */

	/* milestone 3b/3c: the copied rtw89 code's struct rtw89_dev */
	void					*sc_ax;
	size_t					 sc_ax_size;
	int						 sc_phy_indirect;	/* 0x10000+ indirect */
	uint8_t					 sc_phycap[RTW_PHYCAP_SIZE];	/* e-fuse 0x580 */
	int						 sc_phycap_valid;
	struct rtw_sniff		*sc_sniff;		/* beacon sniff, or NULL */
	uint32_t				 sc_rx_other;	/* unhandled RX packets seen */

	/* milestone 4a: net80211, RX thread, software scan */
	int						(*sc_newstate)(struct ieee80211com *,
								enum ieee80211_state, int);
	struct task				 sc_newstate_task;
	enum ieee80211_state	 sc_ns_state;
	int						 sc_ns_arg;
	struct timeout			 sc_scan_to;
	struct task				 sc_scan_task;
	struct task				 sc_rx_task;
	thread_id				 sc_rx_thread;
	volatile int32			 sc_rx_quit;
	struct mutex			 sc_rxq_mtx;
	struct rtw_rxq_entry	*sc_rxq;		/* RTW_RXQ_LEN */
	unsigned				 sc_rxq_head, sc_rxq_tail;
	int8_t					 sc_ppdu_rssi[8];
	uint8_t					 sc_ppdu_valid;
	uint8_t					 sc_chan;		/* channel the radio is on */
	int						 sc_fltr_open;
	uint32_t				 sc_fltr_saved;
	uint32_t				 sc_rx_mgmt, sc_rx_crc, sc_rx_drop, sc_tx_drop;
	uint32_t				 sc_scans, sc_c2h_logged, sc_auth_logged;
	/* milestone 4b: TX */
	struct task				 sc_tx_task;
	int						 sc_tx_ready;	/* WL antenna + CMAC table set */
	uint32_t				 sc_h2c_seq;	/* 4c H2C sequence (from 4) */
	int						 sc_joined;	/* 4c: port 0 INFRA, join info sent */
	int						 sc_ra_on;	/* 4d: RA H2C acked, data rate by FW */
	/* 4b2: join gate, TX proof and scan diagnostics */
	int						 sc_join_req;	/* an SSID was set by ioctl */
	uint32_t				 sc_tx_rpt_sn, sc_tx_rpt_ok, sc_tx_rpt_fail;
	uint32_t				 sc_tx_rpt_logged, sc_join_refused;
	uint32_t				 sc_rx_bcn_cck, sc_rx_bcn_ofdm, sc_rx_bcn_other;
	uint8_t					 sc_seen[64][6];	/* BSSIDs logged once */
	int						 sc_nseen;
	bigtime_t				 sc_stats_time;
	uint32_t				 sc_tx_mgmt, sc_tx_data, sc_tx_err, sc_tx_full;
	uint32_t				 sc_rx_data, sc_rx_presp_me, sc_state_logged;
	/* 4e: WPA2 with software CCMP, diagnostics */
	uint32_t				 sc_rx_prot, sc_rx_hwdec, sc_rx_icv, sc_rx_eapol;
	uint32_t				 sc_tx_eapol, sc_tx_prot;
	/* 4e2: join without a rescan, and join timing */
	volatile int			 sc_join_now;
	/* 4e4: data frames encapsulated (and encrypted) in rtw_start() */
	struct mbuf_queue		 sc_txq;
	uint32_t				 sc_rx_prot_logged;
	/* 4e3: RX in RUN: beacons of our BSS, unicast data to us */
	uint32_t				 sc_rx_bss_bcn, sc_rx_ucast_me;
	bigtime_t				 sc_join_t0;
};


#define SDIO_OPS(sc)	((sc)->sc_sdmmc.sc_sdio)
#define SDIO_COOKIE(sc)	((sc)->sc_sdmmc.sc_sdio_cookie)


/* #pragma mark - CMD52 */


static int
rtw_status_to_errno(status_t status)
{
	if (status == B_OK)
		return 0;
	if (status == B_TIMED_OUT)
		return ETIMEDOUT;
	if (status == B_BAD_VALUE)
		return EINVAL;
	return EIO;
}


static int
rtw_cmd52_read(struct rtw_softc *sc, uint32_t addr, uint8_t *value)
{
	status_t status = SDIO_OPS(sc)->read_byte(SDIO_COOKIE(sc), 1, addr,
		value);
	if (status != B_OK)
		printf("%s: CMD52 read 0x%05x failed: %s\n", RTW_NAME,
			(unsigned)addr, strerror(status));
	return rtw_status_to_errno(status);
}


static int
rtw_cmd52_write(struct rtw_softc *sc, uint32_t addr, uint8_t value)
{
	status_t status = SDIO_OPS(sc)->write_byte(SDIO_COOKIE(sc), 1, addr,
		value);
	if (status != B_OK)
		printf("%s: CMD52 write 0x%05x = 0x%02x failed: %s\n", RTW_NAME,
			(unsigned)addr, value, strerror(status));
	return rtw_status_to_errno(status);
}


static inline int
rtw_is_local(uint32_t addr)
{
	return addr >= SDIO_LOCAL_REG_START && addr < SDIO_LOCAL_REG_END;
}


/* #pragma mark - indirect WLAN register access (power off / power switch) */


/* the indirect engine sets INDIRECT_ADDR bit 31 again when it is done */
static int
rtw_indir_wait(struct rtw_softc *sc, const char *what, uint32_t addr)
{
	uint8_t tmp = 0;
	int cnt, error;

	for (cnt = SDIO_WAIT_CNT; cnt > 0; cnt--) {
		error = rtw_cmd52_read(sc, R_AX_SDIO_INDIRECT_ADDR + 3, &tmp);
		if (error != 0)
			return error;
		if ((tmp & 0x80) != 0)
			return 0;
	}
	printf("%s: SDIO indirect %s of 0x%04x did not finish\n", RTW_NAME, what,
		(unsigned)addr);
	return ETIMEDOUT;
}


static int
rtw_indir_set_addr(struct rtw_softc *sc, uint32_t addr)
{
	int error;

	if ((error = rtw_cmd52_write(sc, R_AX_SDIO_INDIRECT_ADDR, addr)) != 0
		|| (error = rtw_cmd52_write(sc, R_AX_SDIO_INDIRECT_ADDR + 1,
			addr >> 8)) != 0
		|| (error = rtw_cmd52_write(sc, R_AX_SDIO_INDIRECT_ADDR + 2,
			addr >> 16)) != 0)
		return error;
	return rtw_cmd52_write(sc, R_AX_SDIO_INDIRECT_ADDR + 3,
		(addr | B_AX_INDIRECT_RDY) >> 24);
}


/* _r_indir_cmd52_sdio_8852b() + r32_indir_sdio_8852b(): size = 1, 2 or 4 */
static int
rtw_indir_read(struct rtw_softc *sc, uint32_t addr, int size, uint32_t *value)
{
	uint8_t b[4] = { 0, 0, 0, 0 };
	int error, i;

	if ((error = rtw_indir_set_addr(sc, addr)) != 0
		|| (error = rtw_cmd52_write(sc, R_AX_SDIO_INDIRECT_CTRL,
			B_AX_INDIRECT_REG_R)) != 0
		|| (error = rtw_indir_wait(sc, "read", addr)) != 0)
		return error;
	for (i = 0; i < size; i++) {
		if ((error = rtw_cmd52_read(sc, R_AX_SDIO_INDIRECT_DATA + i, &b[i]))
				!= 0)
			return error;
	}
	*value = b[0] | (b[1] << 8) | (b[2] << 16) | ((uint32_t)b[3] << 24);
	return 0;
}


/* w_indir_cmd52_sdio_8852b(): size = 1, 2 or 4 */
static int
rtw_indir_write(struct rtw_softc *sc, uint32_t addr, int size, uint32_t value)
{
	int error, i;
	uint8_t ctrl = B_AX_INDIRECT_REG_W | (size == 4 ? 2 : size == 2 ? 1 : 0);

	if ((error = rtw_indir_set_addr(sc, addr)) != 0)
		return error;
	for (i = 0; i < size; i++) {
		if ((error = rtw_cmd52_write(sc, R_AX_SDIO_INDIRECT_DATA + i,
				value >> (8 * i))) != 0)
			return error;
	}
	if ((error = rtw_cmd52_write(sc, R_AX_SDIO_INDIRECT_CTRL, ctrl)) != 0)
		return error;
	return rtw_indir_wait(sc, "write", addr);
}


/* #pragma mark - CMD53 (milestone 2) */


static inline uint32_t
rtw_get_le32(const uint8_t *p)
{
	return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24);
}


static inline void
rtw_put_le32(uint8_t *p, uint32_t v)
{
	p[0] = v;
	p[1] = v >> 8;
	p[2] = v >> 16;
	p[3] = v >> 24;
}


/*
 * One CMD53 on function 1 at 'addr', incrementing address, like the vendor
 * driver's sdio_io() (rtw_sdio_raw_read/write with fixed = 0). Up to 512
 * bytes go in byte mode; longer transfers must be whole 512-byte blocks and
 * go as one block-mode command, so the address (which carries the length
 * for the TX FIFO) is sent exactly once.
 */
static int
rtw_cmd53(struct rtw_softc *sc, uint32_t addr, int write, void *buf,
	uint32_t len)
{
	uint32_t flags = SDIO_RW_INCREMENT, count = len;
	status_t status;

	if (len == 0)
		return EINVAL;
	if (len > RTW_BLOCK_SIZE) {
		if ((len % RTW_BLOCK_SIZE) != 0)
			return EINVAL;
		flags |= SDIO_RW_BLOCK_MODE;
		count = len / RTW_BLOCK_SIZE;
	}
	status = SDIO_OPS(sc)->rw_extended(SDIO_COOKIE(sc), 1, addr,
		write != 0, buf, count, flags);
	if (status != B_OK) {
		printf("%s: CMD53 %s 0x%05x, %u bytes failed: %s\n", RTW_NAME,
			write ? "write" : "read", (unsigned)addr, (unsigned)len,
			strerror(status));
	}
	return rtw_status_to_errno(status);
}


/*
 * reg_read*_sdio() after power on: WLAN registers by CMD53 at their own
 * address. On the 8852B the CMAC range can read 0xdeadbeef while its clock
 * is gated; _pltfm_sdio_cmd53_r*() then sets R_AX_CK_EN and retries.
 * Callers pass naturally aligned 1/2/4-byte accesses only.
 */
static int
rtw_cmd53_reg_read(struct rtw_softc *sc, uint32_t addr, int size,
	uint32_t *value)
{
	uint8_t b[4] = { 0, 0, 0, 0 };
	int error, cnt;

	if (addr >= R_AX_CMAC_FUNC_EN && addr <= R_AX_CMAC_REG_END) {
		uint32_t dw = addr & ~3U, v = 0;
		int shift = (addr & 3) * 8;

		for (cnt = 0; cnt < MAC_REG_POOL_COUNT; cnt++) {
			if ((error = rtw_cmd53(sc, dw, 0, b, 4)) != 0)
				return error;
			v = rtw_get_le32(b);
			if (v != RTW_R32_DEAD)
				break;
			rtw_put_le32(b, CMAC_CLK_ALLEN);
			if ((error = rtw_cmd53(sc, R_AX_CK_EN, 1, b, 4)) != 0)
				return error;
		}
		v >>= shift;
		*value = size == 4 ? v : v & ((1U << (8 * size)) - 1);
		return 0;
	}

	if ((error = rtw_cmd53(sc, addr, 0, b, size)) != 0)
		return error;
	*value = rtw_get_le32(b);
	if (size < 4)
		*value &= (1U << (8 * size)) - 1;
	return 0;
}


static int
rtw_cmd53_reg_write(struct rtw_softc *sc, uint32_t addr, int size,
	uint32_t value)
{
	uint8_t b[4];

	rtw_put_le32(b, value);
	return rtw_cmd53(sc, addr, 1, b, size);
}


/* #pragma mark - register access (reg_read*_sdio / reg_write*_sdio) */


/*
 * SDIO-local registers always use CMD52. WLAN registers go through the
 * indirect window (CMD52 only; what the vendor driver does while the MAC is
 * off or switching power) until milestone 2 has proven CMD53
 * (rtw_cmd53_check()); from then on they use CMD53 at their own address on
 * function 1, as reg_read*_sdio() does after power on.
 */
static int
rtw_read(struct rtw_softc *sc, uint32_t addr, int size, uint32_t *value)
{
	if (rtw_is_local(addr)) {
		uint8_t b;
		int error, i;

		*value = 0;
		for (i = 0; i < size; i++) {
			if ((error = rtw_cmd52_read(sc, addr + i, &b)) != 0)
				return error;
			*value |= (uint32_t)b << (8 * i);
		}
		return 0;
	}
	if (sc->sc_cmd53_regs && (addr & (size - 1)) == 0
		&& !(sc->sc_phy_indirect && addr >= RTW_PHY_REG_BASE))
		return rtw_cmd53_reg_read(sc, addr, size, value);
	return rtw_indir_read(sc, addr, size, value);
}


static int
rtw_write(struct rtw_softc *sc, uint32_t addr, int size, uint32_t value)
{
	if (rtw_is_local(addr)) {
		int error, i;

		for (i = 0; i < size; i++) {
			if ((error = rtw_cmd52_write(sc, addr + i, value >> (8 * i)))
					!= 0)
				return error;
		}
		return 0;
	}
	if (sc->sc_cmd53_regs && (addr & (size - 1)) == 0
		&& !(sc->sc_phy_indirect && addr >= RTW_PHY_REG_BASE))
		return rtw_cmd53_reg_write(sc, addr, size, value);
	return rtw_indir_write(sc, addr, size, value);
}


/* read-modify-write: value = (value & ~clear) | set; size 1, 2 or 4 */
static int
rtw_rmw(struct rtw_softc *sc, uint32_t addr, int size, uint32_t clear,
	uint32_t set)
{
	uint32_t value;
	int error = rtw_read(sc, addr, size, &value);

	if (error != 0)
		return error;
	return rtw_write(sc, addr, size, (value & ~clear) | set);
}


/* pwr_poll_u32(): wait until (reg & mask) == want, up to ~20 ms */
static int
rtw_poll32(struct rtw_softc *sc, uint32_t addr, uint32_t mask, uint32_t want)
{
	uint32_t value = 0;
	int error, i;

	for (i = 0; i < 2000; i++) {
		if ((error = rtw_read(sc, addr, 4, &value)) != 0)
			return error;
		if ((value & mask) == want)
			return 0;
		snooze(10);
	}
	printf("%s: register 0x%04x = 0x%08x, waited for 0x%08x under mask "
		"0x%08x\n", RTW_NAME, (unsigned)addr, (unsigned)value,
		(unsigned)want, (unsigned)mask);
	return ETIMEDOUT;
}


/* rtw89_mac_write_xtal_si_ax() */
static int
rtw_write_xtal_si(struct rtw_softc *sc, uint8_t offset, uint8_t val,
	uint8_t mask)
{
	uint32_t val32 = offset | ((uint32_t)val << 8) | ((uint32_t)mask << 16)
		| (XTAL_SI_NORMAL_WRITE << 24) | B_AX_WL_XTAL_SI_CMD_POLL;
	int error, i;

	if ((error = rtw_write(sc, R_AX_WLAN_XTAL_SI_CTRL, 4, val32)) != 0)
		return error;
	for (i = 0; i < 1000; i++) {
		if ((error = rtw_read(sc, R_AX_WLAN_XTAL_SI_CTRL, 4, &val32)) != 0)
			return error;
		if ((val32 & B_AX_WL_XTAL_SI_CMD_POLL) == 0)
			return 0;
		snooze(50);
	}
	printf("%s: xtal si not ready (W): offset 0x%x val 0x%x mask 0x%x\n",
		RTW_NAME, offset, val, mask);
	return ETIMEDOUT;
}


/* #pragma mark - chip id */


/* mac_ax.c get_chip_info(), SDIO case */
static int
rtw_chip_info(struct rtw_softc *sc)
{
	uint32_t id, cfg;
	int error;

	if ((error = rtw_indir_read(sc, R_AX_SYS_CHIPINFO, 1, &id)) != 0
		|| (error = rtw_indir_read(sc, R_AX_SYS_CFG1 + 1, 1, &cfg)) != 0)
		return error;
	sc->sc_chipinfo = id & 0xff;
	sc->sc_cv = (cfg & 0xff) >> 4;
	printf("%s: chip id 0x%02x (%s), cut version %u (%c-cut)\n", RTW_NAME,
		sc->sc_chipinfo, sc->sc_chipinfo == RTW_CHIPINFO_8852B ? "RTL8852B"
			: "unknown", sc->sc_cv, 'A' + sc->sc_cv);
	if (sc->sc_chipinfo != RTW_CHIPINFO_8852B) {
		printf("%s: not an RTL8852B, not attaching\n", RTW_NAME);
		return ENXIO;
	}
	return 0;
}


/* #pragma mark - e-fuse */


/* rtw89 efuse.c rtw89_enable_efuse_pwr_cut_ddv() */
static int
rtw_efuse_pwr_cut(struct rtw_softc *sc, int enable)
{
	int error = 0;

	if (enable) {
		if ((error = rtw_rmw(sc, R_AX_PMC_DBG_CTRL2, 1, 0,
				B_AX_SYSON_DIS_PMCR_AX_WRMSK)) != 0
			|| (error = rtw_rmw(sc, R_AX_SYS_ISO_CTRL, 2, 0,
				B_AX_PWC_EV2EF_B14)) != 0)
			return error;
		snooze(1000);
		if ((error = rtw_rmw(sc, R_AX_SYS_ISO_CTRL, 2, 0,
				B_AX_PWC_EV2EF_B15)) != 0
			|| (error = rtw_rmw(sc, R_AX_SYS_ISO_CTRL, 2, B_AX_ISO_EB2CORE,
				0)) != 0)
			return error;
		if (sc->sc_cv == RTW_CHIP_CAV)
			error = rtw_rmw(sc, R_AX_EFUSE_CTRL_1_V1, 4, 0, B_AX_EF_BURST);
		return error;
	}

	if (sc->sc_cv == RTW_CHIP_CAV
		&& (error = rtw_rmw(sc, R_AX_EFUSE_CTRL_1_V1, 4, B_AX_EF_BURST, 0))
			!= 0)
		return error;
	if ((error = rtw_rmw(sc, R_AX_SYS_ISO_CTRL, 2, 0, B_AX_ISO_EB2CORE)) != 0
		|| (error = rtw_rmw(sc, R_AX_SYS_ISO_CTRL, 2, B_AX_PWC_EV2EF_B15, 0))
			!= 0)
		return error;
	snooze(1000);
	if ((error = rtw_rmw(sc, R_AX_SYS_ISO_CTRL, 2, B_AX_PWC_EV2EF_B14, 0))
			!= 0)
		return error;
	return rtw_rmw(sc, R_AX_PMC_DBG_CTRL2, 1, B_AX_SYSON_DIS_PMCR_AX_WRMSK,
		0);
}


/* rtw89_dump_physical_efuse_map_ddv(), without the power cut */
static int
rtw_efuse_read_phys(struct rtw_softc *sc, uint32_t addr, uint32_t count,
	uint8_t *out)
{
	uint32_t ctl;
	int error, i;

	for (; count > 0; count--, addr++) {
		ctl = (addr << B_AX_EF_ADDR_SHIFT) & B_AX_EF_ADDR_MASK;
		if ((error = rtw_write(sc, R_AX_EFUSE_CTRL, 4, ctl & ~B_AX_EF_RDY))
				!= 0)
			return error;
		for (i = 0; i < 1000; i++) {
			if ((error = rtw_read(sc, R_AX_EFUSE_CTRL, 4, &ctl)) != 0)
				return error;
			if ((ctl & B_AX_EF_RDY) != 0)
				break;
			snooze(1);
		}
		if ((ctl & B_AX_EF_RDY) == 0) {
			printf("%s: e-fuse byte 0x%03x not ready\n", RTW_NAME,
				(unsigned)addr);
			return EBUSY;
		}
		*out++ = ctl & 0xff;
	}
	return 0;
}


/* rtw89_dump_logical_efuse_map() */
static int
rtw_efuse_logical(const uint8_t *phy, uint8_t *log)
{
	uint32_t phy_idx = RTW_EFUSE_SEC_CTRL_SIZE;
	uint32_t log_idx, blk;
	uint8_t hdr1, hdr2, word_en;
	int i;

	memset(log, 0xff, RTW_EFUSE_LOG_SIZE);
	while (phy_idx < RTW_EFUSE_PHY_SIZE - RTW_EFUSE_SEC_CTRL_SIZE) {
		hdr1 = phy[phy_idx];
		hdr2 = phy[phy_idx + 1];
		if (hdr1 == 0xff || hdr2 == 0xff)
			break;
		blk = ((hdr2 & 0xf0) >> 4) | ((hdr1 & 0x0f) << 4);
		word_en = hdr2 & 0xf;
		phy_idx += 2;
		for (i = 0; i < 4; i++) {
			if ((word_en & (1 << i)) != 0)
				continue;
			log_idx = (blk << 3) + (i << 1);
			if (phy_idx + 1 > RTW_EFUSE_PHY_SIZE - RTW_EFUSE_SEC_CTRL_SIZE - 1
				|| log_idx + 1 > RTW_EFUSE_LOG_SIZE)
				return EINVAL;
			log[log_idx] = phy[phy_idx];
			log[log_idx + 1] = phy[phy_idx + 1];
			phy_idx += 2;
		}
	}
	return 0;
}


static int
rtw_efuse_read(struct rtw_softc *sc)
{
	uint32_t ctrl = 0;
	bigtime_t start = system_time();
	int error, i;

	if ((error = rtw_read(sc, R_AX_SYS_WL_EFUSE_CTRL, 2, &ctrl)) != 0)
		return error;
	sc->sc_efuse_valid = (ctrl & B_AX_AUTOLOAD_SUS) != 0;
	if (!sc->sc_efuse_valid)
		printf("%s: e-fuse autoload not done (0x000a = 0x%04x)\n", RTW_NAME,
			(unsigned)ctrl);

	if ((error = rtw_efuse_pwr_cut(sc, 1)) != 0)
		return error;
	error = rtw_efuse_read_phys(sc, 0, RTW_EFUSE_PHY_SIZE, sc->sc_phy_map);
	/* rtw89_efuse_read_fw_secure_ax(): two bytes outside the WiFi map */
	if (error == 0)
		error = rtw_efuse_read_phys(sc, EFUSE_EXTERNALPN_ADDR_AX, 2,
			sc->sc_secsel);
	/* rtw89_parse_phycap_map(): calibration bytes outside the WiFi map
	 * (thermal / PA bias trim, TSSI trim, gain compensation); optional */
	if (error == 0) {
		sc->sc_phycap_valid = rtw_efuse_read_phys(sc, RTW_PHYCAP_ADDR,
			RTW_PHYCAP_SIZE, sc->sc_phycap) == 0;
		if (!sc->sc_phycap_valid)
			printf("%s: e-fuse calibration bytes (0x580) unreadable\n",
				RTW_NAME);
	}
	rtw_efuse_pwr_cut(sc, 0);
	if (error != 0) {
		printf("%s: e-fuse dump failed\n", RTW_NAME);
		return error;
	}
	if ((error = rtw_efuse_logical(sc->sc_phy_map, sc->sc_log_map)) != 0) {
		printf("%s: e-fuse map does not parse\n", RTW_NAME);
		return error;
	}
	for (i = 0; i < 6; i++)
		sc->sc_macaddr[i] = sc->sc_log_map[RTW_EFUSE_SDIO_MAC_ADDR + i];
	printf("%s: e-fuse read in %u ms (autoload %s), MAC address "
		"%02x:%02x:%02x:%02x:%02x:%02x\n", RTW_NAME,
		(unsigned)((system_time() - start) / 1000),
		sc->sc_efuse_valid ? "ok" : "NOT done",
		sc->sc_macaddr[0], sc->sc_macaddr[1], sc->sc_macaddr[2],
		sc->sc_macaddr[3], sc->sc_macaddr[4], sc->sc_macaddr[5]);
	return 0;
}


/* one byte of the logical map, read straight from the physical e-fuse map
 * like mac_read_efuse_plus() does during power on: walk the map */
static int
rtw_efuse_peek(struct rtw_softc *sc, uint32_t offset, uint8_t *value)
{
	int error;

	if ((error = rtw_efuse_pwr_cut(sc, 1)) != 0)
		return error;
	error = rtw_efuse_read_phys(sc, 0, RTW_EFUSE_PHY_SIZE, sc->sc_phy_map);
	rtw_efuse_pwr_cut(sc, 0);
	if (error == 0)
		error = rtw_efuse_logical(sc->sc_phy_map, sc->sc_log_map);
	if (error == 0)
		*value = sc->sc_log_map[offset];
	return error;
}


/* #pragma mark - power on */


#define CHECK(x)	do { if ((error = (x)) != 0) goto out; } while (0)

/* mac_pwr_on_sdio_8852b() (vendor, SDIO variant of rtw8852b_pwr_on_func) */
static int
rtw_pwr_on(struct rtw_softc *sc)
{
	uint32_t state = 0;
	uint8_t pwr_k = 0;
	int error = 0;

	/* rtw89_mac_reset_pwr_state_ax() */
	CHECK(rtw_read(sc, R_AX_IC_PWR_STATE, 4, &state));
	if (((state >> B_AX_WLMAC_PWR_STE_SHIFT) & 3) == MAC_AX_MAC_ON) {
		printf("%s: MAC is already powered on (0x03f0 = 0x%08x), not "
			"switching it again\n", RTW_NAME, (unsigned)state);
		return 0;
	}

	/* sdio_pwr_switch_8852b(PWR_PRE_SWITCH): mask the HCI interrupts */
	CHECK(rtw_write(sc, R_AX_SDIO_HIMR, 4, 0));
	sc->sc_pwr_seq = 1;

	/* 0x1086[0] = 0, wait for 0x1086[1] (leave HCI suspend) */
	CHECK(rtw_rmw(sc, R_AX_SDIO_BUS_CTRL, 4, B_AX_HCI_SUS_REQ, 0));
	CHECK(rtw_poll32(sc, R_AX_SDIO_BUS_CTRL, B_AX_HCI_RESUME_RDY,
		B_AX_HCI_RESUME_RDY));

	CHECK(rtw_rmw(sc, R_AX_SYS_PW_CTRL, 4,
		B_AX_AFSM_WLSUS_EN | B_AX_AFSM_PCIE_SUS_EN, 0));
	CHECK(rtw_rmw(sc, R_AX_SYS_PW_CTRL, 4, 0, B_AX_DIS_WLBT_PDNSUSEN_SOPC));
	CHECK(rtw_rmw(sc, R_AX_WLLPS_CTRL, 4, 0, B_AX_DIS_WLBT_LPSEN_LOPC));
	CHECK(rtw_rmw(sc, R_AX_SYS_PW_CTRL, 4, B_AX_APFM_SWLPS, 0));
	CHECK(rtw_poll32(sc, R_AX_SYS_PW_CTRL, B_AX_RDY_SYSPWR, B_AX_RDY_SYSPWR));

	CHECK(rtw_rmw(sc, R_AX_AFE_LDO_CTRL, 4, 0, B_AX_AON_OFF_PC_EN));
	CHECK(rtw_poll32(sc, R_AX_AFE_LDO_CTRL, B_AX_AON_OFF_PC_EN,
		B_AX_AON_OFF_PC_EN));

	/* 0x400[1:0] = 1, 0x400[5:4] = 3 */
	CHECK(rtw_rmw(sc, R_AX_SPS_DIG_OFF_CTRL0, 4,
		B_AX_C1_L1_MASK | B_AX_C3_L1_MASK, 0x1 | (0x3 << 4)));

	CHECK(rtw_rmw(sc, R_AX_SYS_PW_CTRL, 4, 0, B_AX_EN_WLON));
	CHECK(rtw_rmw(sc, R_AX_SYS_PW_CTRL, 4, 0, B_AX_APFN_ONMAC));
	CHECK(rtw_poll32(sc, R_AX_SYS_PW_CTRL, B_AX_APFN_ONMAC, 0));

	/* reset the platform twice: 0x88[0] 1 -> 0 -> 1 -> 0 -> 1 */
	CHECK(rtw_rmw(sc, R_AX_PLATFORM_ENABLE, 1, 0, B_AX_PLATFORM_EN));
	CHECK(rtw_rmw(sc, R_AX_PLATFORM_ENABLE, 1, B_AX_PLATFORM_EN, 0));
	CHECK(rtw_rmw(sc, R_AX_PLATFORM_ENABLE, 1, 0, B_AX_PLATFORM_EN));
	CHECK(rtw_rmw(sc, R_AX_PLATFORM_ENABLE, 1, B_AX_PLATFORM_EN, 0));
	CHECK(rtw_rmw(sc, R_AX_PLATFORM_ENABLE, 1, 0, B_AX_PLATFORM_EN));

	CHECK(rtw_rmw(sc, R_AX_SYS_ADIE_PAD_PWR_CTRL, 4, 0,
		B_AX_SYM_PADPDN_WL_PTA_1P3));
	CHECK(rtw_write_xtal_si(sc, XTAL_SI_ANAPAR_WL, 0x40, 0x40));
	CHECK(rtw_rmw(sc, R_AX_SYS_ADIE_PAD_PWR_CTRL, 4, 0,
		B_AX_SYM_PADPDN_WL_RFC_1P3));
	CHECK(rtw_write_xtal_si(sc, XTAL_SI_ANAPAR_WL, 0x20, 0x20));
	CHECK(rtw_write_xtal_si(sc, XTAL_SI_ANAPAR_WL, 0x04, 0x04));
	CHECK(rtw_write_xtal_si(sc, XTAL_SI_ANAPAR_WL, 0x08, 0x08));
	CHECK(rtw_write_xtal_si(sc, XTAL_SI_ANAPAR_WL, 0x00, 0x10));
	CHECK(rtw_write_xtal_si(sc, XTAL_SI_ANAPAR_WL, 0x01, 0x01));
	CHECK(rtw_write_xtal_si(sc, XTAL_SI_ANAPAR_WL, 0x02, 0x02));
	CHECK(rtw_write_xtal_si(sc, XTAL_SI_ANAPAR_WL, 0x00, 0x80));
	CHECK(rtw_write_xtal_si(sc, XTAL_SI_SRAM_CTRL, 0x00, 0x02));
	/* RTL8852B (not BP): XTAL_SI 0x24[6:4] = 0 */
	CHECK(rtw_write_xtal_si(sc, XTAL_SI_XTAL_XMD_2, 0x00, 0x70));
	CHECK(rtw_write_xtal_si(sc, XTAL_SI_XTAL_XMD_4, 0x00, 0x0f));

	CHECK(rtw_rmw(sc, R_AX_PMC_DBG_CTRL2, 4, 0, B_AX_SYSON_DIS_PMCR_AX_WRMSK));
	CHECK(rtw_rmw(sc, R_AX_SYS_ISO_CTRL, 4, 0, B_AX_ISO_EB2CORE));
	CHECK(rtw_rmw(sc, R_AX_SYS_ISO_CTRL, 4, B_AX_PWC_EV2EF_B15, 0));
	snooze(1000);
	CHECK(rtw_rmw(sc, R_AX_SYS_ISO_CTRL, 4, B_AX_PWC_EV2EF_B14, 0));
	CHECK(rtw_rmw(sc, R_AX_PMC_DBG_CTRL2, 4, B_AX_SYSON_DIS_PMCR_AX_WRMSK, 0));

	/* power calibration done? (e-fuse 0x5e9 == 0xaa) */
	if (rtw_efuse_peek(sc, RTW_PWR_K_CHK_OFFSET, &pwr_k) != 0)
		printf("%s: could not read the power-K e-fuse byte\n", RTW_NAME);
	if (pwr_k != RTW_PWR_K_CHK_VALUE) {
		CHECK(rtw_rmw(sc, R_AX_SPS_DIG_ON_CTRL0, 4,
			B_AX_VOL_L1_MASK | B_AX_VREFPFM_L_MASK,
			0x9 | (0xaU << B_AX_VREFPFM_L_SHIFT)));
	}

	/* DMAC (0x8400) and CMAC (0xc000) function enables */
	CHECK(rtw_rmw(sc, R_AX_DMAC_FUNC_EN, 4, 0, 0x7fff8000));
	CHECK(rtw_rmw(sc, R_AX_CMAC_FUNC_EN, 4, 0, 0x7000803f));

	/* 0x2d8[7:4] = 1 */
	CHECK(rtw_rmw(sc, R_AX_EECS_EESK_FUNC_SEL, 4,
		B_AX_PINMUX_EESK_FUNC_SEL_MASK, 0x1 << 4));

	printf("%s: MAC powered on (power-K e-fuse 0x%02x)\n", RTW_NAME, pwr_k);

out:
	/* PWR_POST_SWITCH / PWR_END_SWITCH: the HIMR stays 0 (no interrupts
	 * in milestone 1) */
	sc->sc_pwr_seq = 0;
	if (error != 0)
		printf("%s: power on failed (%d)\n", RTW_NAME, error);
	return error;
}

#undef CHECK


/* #pragma mark - firmware */


static uint32_t
rtw_le32(const uint8_t *p)
{
	return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24);
}


/*
 * rtw89_mfw_recognize(): a multi-firmware file is a 16-byte header
 * (sig 0xff, count, version) and 16-byte entries (cv, type, mp, -,
 * offset, size). Take the NORMAL_CE (else NORMAL) image with the highest
 * cv not above the chip's, mp = 0.
 */
static int
rtw_fw_select(struct rtw_softc *sc)
{
	const char *names[] = { RTW_FW_NAME, RTW_FW_NAME_OLD };
	const int types[] = { RTW89_FW_NORMAL_CE, RTW89_FW_NORMAL };
	const uint8_t *best = NULL;
	const char *name = NULL;
	unsigned n, t, i, count;

	for (n = 0; n < sizeof(names) / sizeof(names[0]); n++) {
		if (loadfirmware(names[n], &sc->sc_fw, &sc->sc_fw_size) == 0
			&& sc->sc_fw != NULL && sc->sc_fw_size > 0) {
			name = names[n];
			break;
		}
	}
	if (name == NULL) {
		printf("%s: firmware %s not found. Put linux-firmware's "
			"rtw89/%s in /boot/system/non-packaged/data/firmware/" RTW_NAME
			"/\n", RTW_NAME, RTW_FW_NAME, RTW_FW_NAME);
		return ENOENT;
	}

	if (sc->sc_fw_size < 16 || sc->sc_fw[0] != RTW89_MFW_SIG) {
		/* legacy single-image file */
		sc->sc_fw_offset = 0;
		sc->sc_fw_len = sc->sc_fw_size;
		best = NULL;
	} else {
		count = sc->sc_fw[1];
		if (16 + count * 16 > sc->sc_fw_size) {
			printf("%s: %s: bad multi-firmware header\n", RTW_NAME, name);
			return EINVAL;
		}
		for (t = 0; t < 2 && best == NULL; t++) {
			for (i = 0; i < count; i++) {
				const uint8_t *e = sc->sc_fw + 16 + i * 16;
				if (e[1] != types[t] || e[2] != 0 || e[0] > sc->sc_cv)
					continue;
				if (best == NULL || best[0] < e[0])
					best = e;
			}
		}
		if (best == NULL) {
			printf("%s: %s has no image for cut %u\n", RTW_NAME, name,
				sc->sc_cv);
			return ENOENT;
		}
		sc->sc_fw_offset = rtw_le32(best + 4);
		sc->sc_fw_len = rtw_le32(best + 8);
		if (sc->sc_fw_offset + sc->sc_fw_len > sc->sc_fw_size
			|| sc->sc_fw_len < 32) {
			printf("%s: %s: image outside the file\n", RTW_NAME, name);
			return EINVAL;
		}
	}

	{
		/* rtw89_fw_hdr dword 1: major, minor, sub, sub index */
		const uint8_t *h = sc->sc_fw + sc->sc_fw_offset;
		printf("%s: firmware %s (%u bytes): %s image for cut %u, %u bytes, "
			"version %u.%u.%u.%u\n", RTW_NAME, name, (unsigned)sc->sc_fw_size,
			best == NULL ? "legacy" : best[1] == RTW89_FW_NORMAL_CE
				? "NORMAL_CE" : "NORMAL", best != NULL ? best[0] : 0,
			(unsigned)sc->sc_fw_len, h[4], h[5], h[6], h[7]);
	}
	return 0;
}


/* #pragma mark - milestone 2: CMD53 path, MAC pre-init, firmware download */


#define TRY(x)	do { if ((error = (x)) != 0) return error; } while (0)


/* wait until (reg & mask) == want, for up to 'timeout' microseconds */
static int
rtw_poll_us(struct rtw_softc *sc, uint32_t addr, int size, uint32_t mask,
	uint32_t want, bigtime_t timeout, uint32_t *last)
{
	bigtime_t end = system_time() + timeout;
	uint32_t value = 0;
	int error;

	for (;;) {
		if ((error = rtw_read(sc, addr, size, &value)) != 0)
			return error;
		if ((value & mask) == want)
			break;
		if (system_time() > end) {
			if (last != NULL)
				*last = value;
			return ETIMEDOUT;
		}
		snooze(10);
	}
	if (last != NULL)
		*last = value;
	return 0;
}


/*
 * Prove CMD53 before relying on it (the bus manager keeps a Realtek card on
 * 4 bits even when its function-0 CMD53 test was inconclusive, see
 * FINDINGS.md). Write a pattern to the SDIO-local interrupt mask register
 * with CMD53 and read it back with CMD52, then the reverse, then read the
 * chip id (0x00fc, a WLAN register) with CMD53 and compare it with the
 * milestone-1 CMD52 value. The card interrupt is not enabled in the CCCR,
 * so the mask pattern cannot raise an interrupt; the old value is restored.
 */
static int
rtw_cmd53_check(struct rtw_softc *sc)
{
	const uint32_t pat1 = 0x0055aa00, pat2 = 0x00aa5500;
	uint32_t saved = 0, v = 0;
	uint8_t b[4];
	const char *what = NULL;
	int error;

	if ((error = rtw_read(sc, R_AX_SDIO_HIMR, 4, &saved)) != 0)
		return error;

	rtw_put_le32(b, pat1);
	if ((error = rtw_cmd53(sc, R_AX_SDIO_HIMR, 1, b, 4)) != 0) {
		what = "CMD53 write";
		goto out;
	}
	if ((error = rtw_read(sc, R_AX_SDIO_HIMR, 4, &v)) != 0)
		goto out;
	if (v != pat1) {
		printf("%s: CMD53 wrote 0x%08x to 0x%04x, CMD52 reads 0x%08x\n",
			RTW_NAME, (unsigned)pat1, R_AX_SDIO_HIMR, (unsigned)v);
		what = "CMD53 write, CMD52 read back";
		error = EIO;
		goto out;
	}
	if ((error = rtw_write(sc, R_AX_SDIO_HIMR, 4, pat2)) != 0)
		goto out;
	if ((error = rtw_cmd53(sc, R_AX_SDIO_HIMR, 0, b, 4)) != 0) {
		what = "CMD53 read";
		goto out;
	}
	if (rtw_get_le32(b) != pat2) {
		printf("%s: CMD52 wrote 0x%08x to 0x%04x, CMD53 reads 0x%08x\n",
			RTW_NAME, (unsigned)pat2, R_AX_SDIO_HIMR,
			(unsigned)rtw_get_le32(b));
		what = "CMD52 write, CMD53 read back";
		error = EIO;
		goto out;
	}
	if ((error = rtw_cmd53_reg_read(sc, R_AX_SYS_CHIPINFO, 1, &v)) != 0) {
		what = "CMD53 WLAN register read";
		goto out;
	}
	if (v != sc->sc_chipinfo) {
		printf("%s: chip id by CMD53 0x%02x, by CMD52 0x%02x\n", RTW_NAME,
			(unsigned)v, sc->sc_chipinfo);
		what = "CMD53 WLAN register read";
		error = EIO;
		goto out;
	}

out:
	rtw_write(sc, R_AX_SDIO_HIMR, 4, saved);
	if (error != 0) {
		printf("%s: CMD53 check FAILED at: %s. The firmware download needs "
			"CMD53; see the bus width line above\n", RTW_NAME,
			what != NULL ? what : "register access");
		return error;
	}
	sc->sc_cmd53_regs = 1;
	printf("%s: CMD53 check passed (local write/read back, chip id 0x%02x "
		"by CMD53); WLAN registers now use CMD53\n", RTW_NAME,
		sc->sc_chipinfo);
	return 0;
}


/* sdio_pre_init_8852b(): AGG TX mode (tx_seq unused there) */
static int
rtw_sdio_pre_init(struct rtw_softc *sc)
{
	int error;

	TRY(rtw_rmw(sc, R_AX_HCI_OPT_CTRL, 4, 0, B_AX_SDIO_DATA_PAD_SMT));
	TRY(rtw_rmw(sc, R_AX_SDIO_TX_CTRL, 4, B_AX_CMD53_TX_FORMAT,
		B_AX_RXINT_READ_MASK_DIS));
	TRY(rtw_rmw(sc, R_AX_SDIO_BUS_CTRL, 2, 0, B_AX_EN_RPT_TXCRC));
	return 0;
}


/*
 * rtw89_mac_ctrl_hci_dma_trx(true) + rtw89_mac_dmac_pre_init():
 * hci_func_en, dmac_func_pre_en, dle_init(DLFW), hfc_init(reset, en = 0,
 * h2c_en = 1). Quotas are the SDIO DLFW set (vendor dle.c
 * dle_mem_sdio_8852b[MAC_AX_QTA_DLFW] = wde_size9, ple_size8, wde_qt4,
 * ple_qt13; the WCPU WDE minimum comes from the SCC set, wde_qt12.wcpu = 8)
 * and the SDIO H2C pre-cost (vendor hci_fc.c hfc_preccfg_sdio: 40 pages,
 * full condition X1).
 */
static int
rtw_dmac_pre_init(struct rtw_softc *sc)
{
	/* PLE QTA0..10: cma0_tx, cma1_tx, c2h, h2c, wcpu, mpdu_proc, cma0_dma,
	 * cma1_dma, bb_rpt, wd_rel, cpu_io (ple_qt13, min = max) */
	static const uint16_t ple_qt13[11] = { 0, 0, 16, 48, 0, 0, 0, 0, 0, 0,
		0 };
	const uint32_t wde_lnk = 0, wde_unlnk = 1024, wde_pg = 64;
	const uint32_t ple_lnk = 64;
	uint32_t v, bound, last = 0;
	int error, i;

	TRY(rtw_rmw(sc, R_AX_HCI_FUNC_EN, 4, 0,
		B_AX_HCI_TXDMA_EN | B_AX_HCI_RXDMA_EN));
	TRY(rtw_write(sc, R_AX_DMAC_FUNC_EN, 4, B_AX_MAC_FUNC_EN
		| B_AX_DMAC_FUNC_EN | B_AX_DISPATCHER_EN | B_AX_PKT_BUF_EN));
	TRY(rtw_write(sc, R_AX_DMAC_CLK_EN, 4, B_AX_DISPATCHER_CLK_EN));

	/* dle_init(DLFW) */
	TRY(rtw_rmw(sc, R_AX_DMAC_FUNC_EN, 4, B_AX_DLE_WDE_EN | B_AX_DLE_PLE_EN,
		0));
	TRY(rtw_rmw(sc, R_AX_DMAC_CLK_EN, 4, 0,
		B_AX_DLE_WDE_CLK_EN | B_AX_DLE_PLE_CLK_EN));

	TRY(rtw_read(sc, R_AX_WDE_PKTBUF_CFG, 4, &v));
	v &= ~(DLE_PAGE_SEL_MASK | DLE_START_BOUND_MASK | DLE_FREE_PAGE_MASK);
	v |= S_AX_WDE_PAGE_SEL_64 | (wde_lnk << DLE_FREE_PAGE_SHIFT);
	TRY(rtw_write(sc, R_AX_WDE_PKTBUF_CFG, 4, v));

	bound = (wde_lnk + wde_unlnk) * wde_pg / DLE_BOUND_UNIT;
	TRY(rtw_read(sc, R_AX_PLE_PKTBUF_CFG, 4, &v));
	v &= ~(DLE_PAGE_SEL_MASK | DLE_START_BOUND_MASK | DLE_FREE_PAGE_MASK);
	v |= S_AX_PLE_PAGE_SEL_128 | (bound << DLE_START_BOUND_SHIFT)
		| (ple_lnk << DLE_FREE_PAGE_SHIFT);
	TRY(rtw_write(sc, R_AX_PLE_PKTBUF_CFG, 4, v));

	/* WDE QTA0 hif, QTA1 wcpu (min 8, max 0), QTA3 pkt_in, QTA4 cpu_io */
	TRY(rtw_write(sc, R_AX_WDE_QTA0_CFG + 0 * 4, 4, 0));
	TRY(rtw_write(sc, R_AX_WDE_QTA0_CFG + 1 * 4, 4, 8));
	TRY(rtw_write(sc, R_AX_WDE_QTA0_CFG + 3 * 4, 4, 0));
	TRY(rtw_write(sc, R_AX_WDE_QTA0_CFG + 4 * 4, 4, 0));
	for (i = 0; i < 11; i++) {
		TRY(rtw_write(sc, R_AX_PLE_QTA0_CFG + i * 4, 4,
			ple_qt13[i] | ((uint32_t)ple_qt13[i] << DLE_QTA_MAX_SHIFT)));
	}

	TRY(rtw_rmw(sc, R_AX_DMAC_FUNC_EN, 4, 0,
		B_AX_DLE_WDE_EN | B_AX_DLE_PLE_EN));
	if ((error = rtw_poll_us(sc, R_AX_WDE_INI_STATUS, 4, DLE_MGN_INI_RDY,
			DLE_MGN_INI_RDY, 2000, &last)) != 0) {
		printf("%s: WDE not ready (0x%04x = 0x%08x)\n", RTW_NAME,
			R_AX_WDE_INI_STATUS, (unsigned)last);
		return error;
	}
	if ((error = rtw_poll_us(sc, R_AX_PLE_INI_STATUS, 4, DLE_MGN_INI_RDY,
			DLE_MGN_INI_RDY, 2000, &last)) != 0) {
		printf("%s: PLE not ready (0x%04x = 0x%08x)\n", RTW_NAME,
			R_AX_PLE_INI_STATUS, (unsigned)last);
		return error;
	}

	/* hfc_init(true, false, true): only the H2C channel */
	TRY(rtw_rmw(sc, R_AX_HCI_FC_CTRL, 4,
		B_AX_HCI_FC_EN | B_AX_HCI_FC_CH12_EN, 0));
	TRY(rtw_write(sc, R_AX_CH_PAGE_CTRL, 4, 40U << B_AX_PREC_PAGE_CH12_SHIFT));
	TRY(rtw_rmw(sc, R_AX_HCI_FC_CTRL, 4, B_AX_HCI_FC_CH12_FULL_COND_MASK, 0));
	TRY(rtw_rmw(sc, R_AX_HCI_FC_CTRL, 4, 0, B_AX_HCI_FC_CH12_EN));

	/* mac_hal_init(): WDT must not wake the (absent) PCIe/USB host and
	 * must not reset the platform (wdt_plt_rst_en = 0) */
	TRY(rtw_rmw(sc, R_AX_SYS_CFG5, 4,
		B_AX_WDT_WAKE_PCIE_EN | B_AX_WDT_WAKE_USB_EN, 0));
	TRY(rtw_rmw(sc, R_AX_WCPU_FW_CTRL, 4, B_AX_WDT_PLT_RST_EN, 0));
	return 0;
}


/* rtw89_mac_disable_cpu_ax() (885xb: rtw89_disable_fw_watchdog toggles
 * APB_WRAP_EN) */
static int
rtw_disable_cpu(struct rtw_softc *sc)
{
	int error;

	TRY(rtw_rmw(sc, R_AX_PLATFORM_ENABLE, 4, B_AX_WCPU_EN, 0));
	TRY(rtw_rmw(sc, R_AX_WCPU_FW_CTRL, 4, B_AX_WCPU_FWDL_EN
		| B_AX_H2C_PATH_RDY | B_AX_FWDL_PATH_RDY, 0));
	TRY(rtw_rmw(sc, R_AX_SYS_CLK_CTRL, 4, B_AX_CPU_CLK_EN, 0));
	TRY(rtw_rmw(sc, R_AX_PLATFORM_ENABLE, 4, B_AX_APB_WRAP_EN, 0));
	TRY(rtw_rmw(sc, R_AX_PLATFORM_ENABLE, 4, 0, B_AX_APB_WRAP_EN));
	TRY(rtw_rmw(sc, R_AX_PLATFORM_ENABLE, 4, B_AX_PLATFORM_EN, 0));
	TRY(rtw_rmw(sc, R_AX_PLATFORM_ENABLE, 4, 0, B_AX_PLATFORM_EN));
	return 0;
}


/* rtw89_mac_enable_cpu_ax(boot_reason 0, dlfw = true) */
static int
rtw_enable_cpu(struct rtw_softc *sc)
{
	uint32_t v;
	int error;

	TRY(rtw_read(sc, R_AX_PLATFORM_ENABLE, 4, &v));
	if ((v & B_AX_WCPU_EN) != 0) {
		printf("%s: WCPU still enabled (0x0088 = 0x%08x)\n", RTW_NAME,
			(unsigned)v);
		return EBUSY;
	}
	TRY(rtw_write(sc, R_AX_UDM1, 4, 0));
	TRY(rtw_write(sc, R_AX_UDM2, 4, 0));
	TRY(rtw_write(sc, R_AX_HALT_H2C_CTRL, 4, 0));
	TRY(rtw_write(sc, R_AX_HALT_C2H_CTRL, 4, 0));
	TRY(rtw_write(sc, R_AX_HALT_H2C, 4, 0));
	TRY(rtw_write(sc, R_AX_HALT_C2H, 4, 0));
	TRY(rtw_rmw(sc, R_AX_SYS_CLK_CTRL, 4, 0, B_AX_CPU_CLK_EN));

	TRY(rtw_read(sc, R_AX_WCPU_FW_CTRL, 4, &v));
	v &= ~(B_AX_WCPU_FWDL_EN | B_AX_H2C_PATH_RDY | B_AX_FWDL_PATH_RDY
		| B_AX_WCPU_FWDL_STS_MASK);
	v |= (RTW_FWDL_INITIAL_STATE << B_AX_WCPU_FWDL_STS_SHIFT)
		| B_AX_WCPU_FWDL_EN;
	TRY(rtw_write(sc, R_AX_WCPU_FW_CTRL, 4, v));

	TRY(rtw_rmw(sc, R_AX_SEC_CTRL, 4, B_AX_SEC_IDMEM_SIZE_CONFIG_MASK,
		2U << 16));
	TRY(rtw_rmw(sc, R_AX_BOOT_REASON, 2, B_AX_BOOT_REASON_MASK, 0));
	TRY(rtw_rmw(sc, R_AX_PLATFORM_ENABLE, 4, 0, B_AX_WCPU_EN));
	return 0;
}


/* free H2C pages: ud_fs_8852b() reads R_AX_SDIO_TXPG_WP with CMD53 */
static int
rtw_h2c_aval(struct rtw_softc *sc, uint32_t *aval)
{
	uint8_t b[4];
	int error;

	TRY(rtw_cmd53(sc, R_AX_SDIO_TXPG_WP, 0, b, 4));
	*aval = (rtw_get_le32(b) >> B_AX_SDIO_ACH12_AVAL_PG_SHIFT)
		& B_AX_SDIO_PG_MASK;
	return 0;
}


/*
 * Send one packet on the H2C (firmware command) channel, the SDIO way:
 * 24-byte WD body (h2c/fwdl: CHANNEL_DMA 12, FW_DL for firmware parts,
 * TXPKT_SIZE), optional 8-byte H2C header, payload; wait until the H2C
 * channel has ceil(pkt / 128) * 2 free pages (tx_allow_fwcmd_ch()), then
 * one CMD53 write to the TX FIFO address (12 << 12) | 0x10000 | ceil(len/8)
 * (tx_cmd_addr_sdio(), AGG mode), padded to 8 bytes and, above 512 bytes,
 * to whole blocks (rtw_hal_mac_sdio_check_tx_allow(), hal_sdio_cmd53_w()).
 */
static int
rtw_fwcmd_tx(struct rtw_softc *sc, const void *payload, uint32_t len,
	int fwdl, const uint8_t *h2c_hdr)
{
	uint32_t pkt = len + (h2c_hdr != NULL ? H2C_HEADER_LEN : 0);
	uint32_t total = RTW_WD_BODY_LEN + pkt;
	uint32_t need = ((pkt + RTW_PLE_PG_SIZE - 1) / RTW_PLE_PG_SIZE) * 2;
	uint32_t aval = 0, addr, xfer;
	bigtime_t end;
	uint8_t *p = sc->sc_txbuf;
	int error;

	xfer = (total + 7) & ~7U;
	if (xfer > RTW_BLOCK_SIZE)
		xfer = (xfer + RTW_BLOCK_SIZE - 1) & ~(RTW_BLOCK_SIZE - 1);
	if (p == NULL || xfer > RTW_TXBUF_SIZE || pkt > RTW_TXWD_TXPKT_SIZE_MASK)
		return EINVAL;

	end = system_time() + 100000;
	for (;;) {
		TRY(rtw_h2c_aval(sc, &aval));
		if (aval >= need)
			break;
		if (system_time() > end) {
			printf("%s: H2C channel full: %u pages free, %u needed\n",
				RTW_NAME, (unsigned)aval, (unsigned)need);
			return ETIMEDOUT;
		}
		snooze(20);
	}

	memset(p, 0, xfer);
	rtw_put_le32(p, ((uint32_t)RTW_DMA_H2C << RTW_TXWD_CHANNEL_DMA_SHIFT)
		| (fwdl ? RTW_TXWD_FW_DL : 0));
	rtw_put_le32(p + 8, pkt & RTW_TXWD_TXPKT_SIZE_MASK);
	p += RTW_WD_BODY_LEN;
	if (h2c_hdr != NULL) {
		memcpy(p, h2c_hdr, H2C_HEADER_LEN);
		p += H2C_HEADER_LEN;
	}
	memcpy(p, payload, len);

	addr = ((uint32_t)RTW_DMA_H2C << SDIO_CMD_ADDR_TXFF_SHIFT) | SDIO_TX_BASE
		| (((total + 7) / 8) & SDIO_8BYTE_LEN_MASK);
	return rtw_cmd53(sc, addr, 1, sc->sc_txbuf, xfer);
}


struct rtw_fw_section {
	const uint8_t	*data;
	uint32_t		 len;
	uint32_t		 type;
	uint32_t		 dladdr;
};


/*
 * rtw89_fw_hdr_parser_v0() for the non-secure-boot path: 32-byte header,
 * SEC_NUM 16-byte section headers, optional dynamic header (DYN_HDR, total
 * length in w3), then the section data. A security section (type 9) is
 * followed by mssc * 512 signature bytes, which are not downloaded.
 * The formatted MSS key pool (mssc low byte 0xff) is not handled; the
 * linux-firmware rtw8852b_fw-1.bin 0.29.29.15 images do not use it
 * (checked on the host: mssc = 0).
 */
static int
rtw_fw_parse(struct rtw_softc *sc, struct rtw_fw_section *sec,
	uint32_t *nsec, uint32_t *base_len)
{
	const uint8_t *fw = sc->sc_fw + sc->sc_fw_offset;
	uint32_t len = sc->sc_fw_len;
	uint32_t w3, w6, w7, n, base, hdr, p, i;

	if (len < 32)
		return EINVAL;
	w3 = rtw_get_le32(fw + 12);
	w6 = rtw_get_le32(fw + 24);
	w7 = rtw_get_le32(fw + 28);
	n = (w6 >> 8) & 0xff;
	if (n == 0 || n > FWDL_SECTION_MAX_NUM) {
		printf("%s: firmware: bad section count %u\n", RTW_NAME, (unsigned)n);
		return EINVAL;
	}
	base = 32 + 16 * n;
	hdr = (w7 & (1U << 16)) != 0 ? (w3 >> 16) & 0xff : base;
	if (base > len || hdr < base || hdr > len
		|| (hdr > base && (hdr - base < 4
			|| rtw_get_le32(fw + base) != hdr - base))) {
		printf("%s: firmware: bad header length (base %u, total %u)\n",
			RTW_NAME, (unsigned)base, (unsigned)hdr);
		return EINVAL;
	}

	p = hdr;
	for (i = 0; i < n; i++) {
		const uint8_t *s = fw + 32 + 16 * i;
		uint32_t s1 = rtw_get_le32(s + 4), s2 = rtw_get_le32(s + 8);
		uint32_t slen = s1 & 0xffffff, mssc_len = 0;

		if ((s1 & (1U << 28)) != 0)
			slen += FWDL_SECTION_CHKSUM_LEN;
		sec[i].type = (s1 >> 24) & 0xf;
		sec[i].dladdr = rtw_get_le32(s) & 0x1fffffff;
		if (sec[i].type == FWDL_SECURITY_SECTION_TYPE) {
			if ((s2 & 0xff) == FORMATTED_MSSC) {
				printf("%s: firmware uses a formatted MSS key pool; not "
					"supported yet\n", RTW_NAME);
				return EOPNOTSUPP;
			}
			if (s2 > 64)
				return EINVAL;
			mssc_len = s2 * FWDL_SECURITY_SIGLEN;
		}
		if (p + slen + mssc_len > len || p + slen + mssc_len < p) {
			printf("%s: firmware: section %u outside the image\n", RTW_NAME,
				(unsigned)i);
			return EINVAL;
		}
		sec[i].data = fw + p;
		sec[i].len = slen;
		p += slen + mssc_len;
	}
	if (p != len) {
		printf("%s: firmware: sections end at %u, image is %u bytes\n",
			RTW_NAME, (unsigned)p, (unsigned)len);
		return EINVAL;
	}
	*nsec = n;
	*base_len = base;
	return 0;
}


static void
rtw_fwdl_fail_dump(struct rtw_softc *sc)
{
	uint32_t ctrl = 0, dbg = 0;

	rtw_read(sc, R_AX_WCPU_FW_CTRL, 4, &ctrl);
	rtw_read(sc, R_AX_BOOT_DBG, 4, &dbg);
	printf("%s: firmware download failed: 0x01e0 = 0x%08x (status %u), "
		"0x83f0 = 0x%08x\n", RTW_NAME, (unsigned)ctrl,
		(unsigned)((ctrl & B_AX_WCPU_FWDL_STS_MASK)
			>> B_AX_WCPU_FWDL_STS_SHIFT), (unsigned)dbg);
}


/* __rtw89_fw_download(): one attempt */
static int
rtw_fw_download_once(struct rtw_softc *sc, const struct rtw_fw_section *sec,
	uint32_t nsec, uint32_t base_len)
{
	uint8_t hdr[32 + 16 * FWDL_SECTION_MAX_NUM];
	uint8_t h2c[H2C_HEADER_LEN];
	uint32_t i, off, n, last = 0, sts;
	int error;

	TRY(rtw_disable_cpu(sc));
	TRY(rtw_enable_cpu(sc));

	if ((error = rtw_poll_us(sc, R_AX_WCPU_FW_CTRL, 1, B_AX_H2C_PATH_RDY,
			B_AX_H2C_PATH_RDY, FWDL_WAIT_US, &last)) != 0) {
		printf("%s: H2C path not ready (0x01e0 = 0x%02x)\n", RTW_NAME,
			(unsigned)last);
		return error;
	}

	/* header: base part only (rtw89 sends hdr_len - dynamic_hdr_len),
	 * with PART_SIZE patched into w7 */
	memcpy(hdr, sc->sc_fw + sc->sc_fw_offset, base_len);
	rtw_put_le32(hdr + 28, (rtw_get_le32(hdr + 28) & ~0xffffU)
		| FWDL_SECTION_PER_PKT_LEN);
	rtw_put_le32(h2c, (FWCMD_TYPE_H2C << 16) | H2C_CAT_MAC
		| (H2C_CL_MAC_FWDL << 2) | (H2C_FUNC_MAC_FWHDR_DL << 8)
		| (0U << 24));
	rtw_put_le32(h2c + 4, (base_len + H2C_HEADER_LEN) & 0x3fff);
	TRY(rtw_fwcmd_tx(sc, hdr, base_len, 0, h2c));

	if ((error = rtw_poll_us(sc, R_AX_WCPU_FW_CTRL, 1, B_AX_FWDL_PATH_RDY,
			B_AX_FWDL_PATH_RDY, FWDL_WAIT_US, &last)) != 0) {
		printf("%s: FWDL path not ready after the header (0x01e0 = 0x%02x)\n",
			RTW_NAME, (unsigned)last);
		return error;
	}
	TRY(rtw_write(sc, R_AX_HALT_H2C_CTRL, 4, 0));
	TRY(rtw_write(sc, R_AX_HALT_C2H_CTRL, 4, 0));

	for (i = 0; i < nsec; i++) {
		for (off = 0; off < sec[i].len; off += n) {
			n = sec[i].len - off;
			if (n > FWDL_SECTION_PER_PKT_LEN)
				n = FWDL_SECTION_PER_PKT_LEN;
			if ((error = rtw_fwcmd_tx(sc, sec[i].data + off, n, 1, NULL))
					!= 0) {
				printf("%s: section %u: send failed at %u of %u bytes\n",
					RTW_NAME, (unsigned)i, (unsigned)off,
					(unsigned)sec[i].len);
				return error;
			}
		}
	}

	snooze(5000);
	error = rtw_poll_us(sc, R_AX_WCPU_FW_CTRL, 1, B_AX_WCPU_FWDL_STS_MASK,
		RTW_FWDL_WCPU_FW_INIT_RDY << B_AX_WCPU_FWDL_STS_SHIFT, FWDL_WAIT_US,
		&last);
	if (error != 0) {
		sts = (last & B_AX_WCPU_FWDL_STS_MASK) >> B_AX_WCPU_FWDL_STS_SHIFT;
		printf("%s: firmware not ready: status %u%s\n", RTW_NAME,
			(unsigned)sts,
			sts == RTW_FWDL_CHECKSUM_FAIL ? " (checksum fail)"
			: sts == RTW_FWDL_SECURITY_FAIL ? " (security fail)"
			: sts == RTW_FWDL_CV_NOT_MATCH ? " (cut version mismatch)" : "");
		return error;
	}
	return 0;
}


/*
 * Milestone 2: after milestone 1 (power on, e-fuse, firmware file chosen),
 * switch WLAN register access to CMD53, run the SDIO and DMAC pre-init and
 * download the firmware, then wait for FW_INIT_RDY (rtw89_mac_partial_init()
 * order). Every failure returns an error; nothing here can panic.
 */
static int
rtw_milestone2(struct rtw_softc *sc)
{
	struct rtw_fw_section sec[FWDL_SECTION_MAX_NUM];
	uint32_t nsec = 0, base_len = 0, i, total = 0;
	bigtime_t start;
	int error, try;

	if (sc->sc_secsel[0] != 0xff || sc->sc_secsel[1] != 0xff) {
		printf("%s: e-fuse secure-boot bytes 0x5ec = %02x %02x (not ff ff); "
			"this firmware carries no keys (mssc 0), trying the plain "
			"download\n", RTW_NAME, sc->sc_secsel[0], sc->sc_secsel[1]);
	}

	if ((error = rtw_fw_parse(sc, sec, &nsec, &base_len)) != 0)
		return error;
	for (i = 0; i < nsec; i++)
		total += sec[i].len;
	printf("%s: firmware image: %u sections, %u bytes to download (header "
		"%u bytes)\n", RTW_NAME, (unsigned)nsec, (unsigned)total,
		(unsigned)base_len);

	if ((error = rtw_cmd53_check(sc)) != 0)
		return error;
	if ((error = rtw_sdio_pre_init(sc)) != 0) {
		printf("%s: SDIO pre-init failed\n", RTW_NAME);
		return error;
	}
	if ((error = rtw_dmac_pre_init(sc)) != 0) {
		printf("%s: DMAC pre-init (DLE/HFC for the download) failed\n",
			RTW_NAME);
		return error;
	}
	printf("%s: MAC pre-init done (DLE DLFW quota, H2C flow control)\n",
		RTW_NAME);

	start = system_time();
	for (try = 1; try <= RTW_FWDL_TRIES; try++) {
		error = rtw_fw_download_once(sc, sec, nsec, base_len);
		if (error == 0)
			break;
		rtw_fwdl_fail_dump(sc);
		if (try < RTW_FWDL_TRIES)
			printf("%s: firmware download attempt %d failed, retrying\n",
				RTW_NAME, try);
	}
	if (error != 0)
		return error;

	printf("%s: milestone 2 done: firmware running (FW_INIT_RDY) after "
		"%u ms, attempt %d\n", RTW_NAME,
		(unsigned)((system_time() - start) / 1000), try);
	return 0;
}

/* #pragma mark - milestone 3a: RX FIFO and the first C2H */


#define R_AX_SDIO_HISR			0x1104
#define  B_AX_RX_REQUEST_INT	(1U << 0)
#define R_AX_SDIO_RX_REQ_LEN	0x1108
#define  B_AX_RX_REQ_LEN_MASK	0x3ffff
#define SDIO_CMD_ADDR_RXFF		0x1f00
#define R_AX_RXDMA_SETTING		0x8908
#define  B_AX_PLE_BURST_READ	(1U << 24)
#define RTW_RXBUF_SIZE			(32 * 1024)

/* RX descriptor dword 0 (rtw89 txrx.h AX_RXD_*) */
#define AX_RXD_RPKT_LEN_MASK	0x3fff
#define AX_RXD_SHIFT_SHIFT		14
#define AX_RXD_RPKT_TYPE_SHIFT	24
#define AX_RXD_DRV_INFO_SHIFT	28
#define AX_RXD_LONG_RXD			(1U << 31)
#define RTW89_CORE_RX_TYPE_C2H	10

/* H2C / C2H (rtw89 fw.h) */
#define H2C_HDR_REC_ACK			(1U << 14)
#define H2C_CL_FW_INFO			0x0
#define H2C_FUNC_LOG_CFG		0x0
#define H2C_LOG_CFG_LEN			12
#define RTW89_FW_LOG_PATH_C2H	1
#define RTW89_C2H_HEADER_LEN	8
#define RTW89_MAC_C2H_CLASS_INFO 0
#define RTW89_MAC_C2H_FUNC_REC_ACK 0
#define RTW89_MAC_C2H_FUNC_DONE_ACK 1


/*
 * Read whatever the chip has queued in the SDIO RX FIFO: length from
 * 0x1108 (get_sdio_rx_req_len_8852b), one CMD53 read of 0x1f00 padded to
 * 4 bytes / whole blocks (rtw_hal_mac_sdio_rx, hal_sdio_cmd53_r), then walk
 * the aggregated packets (rtw_hal_mac_sdio_parse_rx: RX descriptor 16 or
 * 32 bytes + driver info * 8 + shift * 2, payload, 8-byte aligned).
 * *acked is set when a C2H "rec ack" for (cat, class, func, seq) arrives.
 */
/*
 * Milestone 3c step 4: beacon sniff. WiFi packets (RX type 0) carry the
 * 802.11 frame right after the descriptor, drv_info and shift, like rtw89's
 * rtw89_core_query_rxdesc(); dword3 bit 9 is the CRC32 error flag.
 */
#define RTW89_CORE_RX_TYPE_WIFI		0
#define RTW89_CORE_RX_TYPE_PPDU_STAT	1
#define AX_RXD_CRC32_ERR			(1U << 9)
#define RTW_SNIFF_MAX_BSS			24

struct rtw_softc;
static void rtw_net_rx_packet(struct rtw_softc *sc, uint32_t type,
	const uint8_t *rxd, const uint8_t *pl, uint32_t len);

struct rtw_sniff {
	uint32_t	wifi, ppdu, other, crc, beacons, probe_resp;
	int			nbss, dropped;
	struct {
		uint8_t		bssid[6];
		char		ssid[33];
		uint16_t	count;
	} bss[RTW_SNIFF_MAX_BSS];
};


static void
rtw_sniff_packet(struct rtw_sniff *sn, uint32_t type, uint32_t d3,
	const uint8_t *f, uint32_t len)
{
	uint32_t fc, ie, i;
	const uint8_t *bssid;
	char ssid[33];
	int n;

	if (type == RTW89_CORE_RX_TYPE_PPDU_STAT) {
		sn->ppdu++;
		return;
	}
	if (type != RTW89_CORE_RX_TYPE_WIFI) {
		sn->other++;
		return;
	}
	sn->wifi++;
	if ((d3 & AX_RXD_CRC32_ERR) != 0) {
		sn->crc++;
		return;
	}
	/* management frames: beacon (subtype 8) and probe response (5) */
	if (len < 36)
		return;
	fc = f[0];
	if (fc == 0x80)
		sn->beacons++;
	else if (fc == 0x50)
		sn->probe_resp++;
	else
		return;
	bssid = f + 16;

	strcpy(ssid, "(hidden)");
	for (ie = 36; ie + 2 <= len && ie + 2 + f[ie + 1] <= len;
			ie += 2 + f[ie + 1]) {
		uint32_t l = f[ie + 1];
		int any = 0;

		if (f[ie] != 0)
			continue;
		if (l > 32)
			break;
		for (i = 0; i < l; i++) {
			uint8_t c = f[ie + 2 + i];

			ssid[i] = c >= 0x20 && c < 0x7f ? c : '?';
			if (c != 0)
				any = 1;
		}
		ssid[l] = '\0';
		if (l == 0 || !any)
			strcpy(ssid, "(hidden)");
		break;
	}

	for (n = 0; n < sn->nbss; n++) {
		if (memcmp(sn->bss[n].bssid, bssid, 6) == 0) {
			sn->bss[n].count++;
			return;
		}
	}
	if (sn->nbss == RTW_SNIFF_MAX_BSS) {
		sn->dropped++;
		return;
	}
	memcpy(sn->bss[n].bssid, bssid, 6);
	strlcpy(sn->bss[n].ssid, ssid, sizeof(sn->bss[n].ssid));
	sn->bss[n].count = 1;
	sn->nbss++;
}


static int
rtw_rx_poll_once(struct rtw_softc *sc, uint32_t want_ack, int *acked,
	int *packets)
{
	uint32_t len = 0, xfer, off;
	uint8_t b[4];
	int error;

	TRY(rtw_cmd53(sc, R_AX_SDIO_RX_REQ_LEN, 0, b, 4));
	len = rtw_get_le32(b) & B_AX_RX_REQ_LEN_MASK;
	if (len == 0)
		return 0;

	xfer = (len + 3) & ~3U;
	if (xfer > RTW_BLOCK_SIZE)
		xfer = (xfer + RTW_BLOCK_SIZE - 1) & ~(RTW_BLOCK_SIZE - 1);
	if (xfer > RTW_RXBUF_SIZE) {
		printf("%s: RX: %u bytes queued, more than the %u-byte buffer\n",
			RTW_NAME, (unsigned)len, RTW_RXBUF_SIZE);
		return EMSGSIZE;
	}
	TRY(rtw_cmd53(sc, SDIO_CMD_ADDR_RXFF, 0, sc->sc_rxbuf, xfer));

	for (off = 0; off + 16 <= len;) {
		const uint8_t *p = sc->sc_rxbuf + off;
		uint32_t d0 = rtw_get_le32(p);
		uint32_t pktsize = d0 & AX_RXD_RPKT_LEN_MASK;
		uint32_t type = (d0 >> AX_RXD_RPKT_TYPE_SHIFT) & 0xf;
		uint32_t hdr = ((d0 & AX_RXD_LONG_RXD) != 0 ? 32 : 16)
			+ ((d0 >> AX_RXD_DRV_INFO_SHIFT) & 0x7) * 8
			+ ((d0 >> AX_RXD_SHIFT_SHIFT) & 0x3) * 2;
		const uint8_t *pl = p + hdr;

		if (off + hdr + pktsize > len) {
			printf("%s: RX: packet at %u (type %u, %u bytes) runs past the "
				"%u queued bytes\n", RTW_NAME, (unsigned)off,
				(unsigned)type, (unsigned)pktsize, (unsigned)len);
			break;
		}
		(*packets)++;
		if (type == RTW89_CORE_RX_TYPE_C2H
			&& pktsize >= RTW89_C2H_HEADER_LEN) {
			uint32_t w0 = rtw_get_le32(pl);
			uint32_t cat = w0 & 0x3, cls = (w0 >> 2) & 0x3f;
			uint32_t func = (w0 >> 8) & 0xff;

			if (cat == H2C_CAT_MAC && cls == RTW89_MAC_C2H_CLASS_INFO
				&& (func == RTW89_MAC_C2H_FUNC_REC_ACK
					|| func == RTW89_MAC_C2H_FUNC_DONE_ACK)
				&& pktsize >= RTW89_C2H_HEADER_LEN + 4) {
				uint32_t w2 = rtw_get_le32(pl + 8);

				if (rtw89_sdio_verbose())
					printf("%s: C2H %s ack for H2C cat %u class %u func %u "
						"seq %u\n", RTW_NAME,
						func == RTW89_MAC_C2H_FUNC_REC_ACK ? "receive" : "done",
						(unsigned)(w2 & 0x3), (unsigned)((w2 >> 2) & 0x3f),
						(unsigned)((w2 >> 8) & 0xff),
						(unsigned)((w2 >> 16) & 0xff));
				if (func == RTW89_MAC_C2H_FUNC_REC_ACK
					&& (w2 & 0xffffff) == want_ack)
					*acked = 1;
			} else if (cat == H2C_CAT_MAC && cls == 9 /* CLASS_MISC */
				&& func == 1 /* FUNC_TX_REPORT */
				&& pktsize >= RTW89_C2H_HEADER_LEN + 16) {
				/*
				 * 4b2: rtw89_mac_c2h_tx_rpt() (non-8852C layout): w2
				 * bits 7:6 TX state (0 done, 1 retry limit, 2 lifetime,
				 * 3 MAC ID drop), 11:8 our SW_DEFINE; w5 13:8 TX count.
				 */
				uint32_t w2 = rtw_get_le32(pl + 8);
				uint32_t w5 = rtw_get_le32(pl + 20);
				uint32_t st = (w2 >> 6) & 0x3;
				static const char *const names[4] = { "done",
					"retry limit", "lifetime", "MAC ID drop" };

				if (st == 0)
					sc->sc_tx_rpt_ok++;
				else
					sc->sc_tx_rpt_fail++;
				if (rtw89_sdio_verbose() && sc->sc_tx_rpt_logged++ < 24) {
					printf("%s: 4b2 TX report sn %u: %s after %u tries "
						"(%u done / %u failed so far)\n", RTW_NAME,
						(unsigned)((w2 >> 8) & 0xf), names[st],
						(unsigned)((w5 >> 8) & 0x3f),
						(unsigned)sc->sc_tx_rpt_ok,
						(unsigned)sc->sc_tx_rpt_fail);
				}
			} else if (!sc->sc_net_attached || (rtw89_sdio_verbose()
					&& sc->sc_c2h_logged++ < 16)) {
				printf("%s: C2H cat %u class %u func %u, %u bytes\n",
					RTW_NAME, (unsigned)cat, (unsigned)cls, (unsigned)func,
					(unsigned)pktsize);
			}
		} else if (sc->sc_net_attached && sc->sc_sniff == NULL
			&& (type == RTW89_CORE_RX_TYPE_WIFI
				|| type == RTW89_CORE_RX_TYPE_PPDU_STAT)) {
			rtw_net_rx_packet(sc, type, p, pl, pktsize);
		} else if (sc->sc_sniff != NULL) {
			rtw_sniff_packet(sc->sc_sniff, type, rtw_get_le32(p + 12), pl,
				pktsize);
		} else if (rtw89_sdio_verbose() && (sc->sc_rx_other++ < 8
			|| (type == 6 /* TX_REPORT */ && sc->sc_rx_other < 40))) {
			printf("%s: RX packet type %u, %u bytes\n", RTW_NAME,
				(unsigned)type, (unsigned)pktsize);
		}
		off += (hdr + pktsize + 7) & ~7U;
	}

	/* rx request is level-triggered from 0x1108; clear the HISR bit too */
	rtw_put_le32(b, B_AX_RX_REQUEST_INT);
	rtw_cmd53(sc, R_AX_SDIO_HISR, 1, b, 4);
	return 0;
}


/*
 * Milestone 3a: with the firmware running, enable the SDIO RX path
 * (sdio_init: no PLE burst read), send one harmless H2C - the firmware log
 * configuration with logging OFF, path C2H, no components - with the
 * receive-ack bit, and wait up to 500 ms for the C2H "receive ack" that
 * names it. That proves H2C and C2H both ways over SDIO.
 */
static int
rtw_c2h_probe(struct rtw_softc *sc, uint32_t seq, const char *label)
{
	uint8_t h2c[H2C_HEADER_LEN], body[H2C_LOG_CFG_LEN];
	uint32_t want = H2C_CAT_MAC | (H2C_CL_FW_INFO << 2)
		| (H2C_FUNC_LOG_CFG << 8) | (seq << 16);
	bigtime_t end;
	int error, acked = 0, packets = 0;

	TRY(rtw_rmw(sc, R_AX_RXDMA_SETTING, 4, B_AX_PLE_BURST_READ, 0));

	memset(body, 0, sizeof(body));
	rtw_put_le32(body, 0 /* RTW89_FW_LOG_LEVEL_OFF */
		| (RTW89_FW_LOG_PATH_C2H << 8));
	rtw_put_le32(h2c, (FWCMD_TYPE_H2C << 16) | H2C_CAT_MAC
		| (H2C_CL_FW_INFO << 2) | (H2C_FUNC_LOG_CFG << 8) | (seq << 24));
	rtw_put_le32(h2c + 4, ((H2C_LOG_CFG_LEN + H2C_HEADER_LEN) & 0x3fff)
		| H2C_HDR_REC_ACK);
	if ((error = rtw_fwcmd_tx(sc, body, sizeof(body), 0, h2c)) != 0) {
		printf("%s: could not send the first H2C\n", RTW_NAME);
		return error;
	}

	end = system_time() + 500000;
	while (!acked && system_time() < end) {
		if ((error = rtw_rx_poll_once(sc, want, &acked, &packets)) != 0)
			return error;
		if (!acked)
			snooze(1000);
	}
	if (!acked) {
		printf("%s: milestone %s: no C2H receive-ack within 500 ms (%d RX "
			"packets seen)\n", RTW_NAME, label, packets);
		return ETIMEDOUT;
	}
	printf("%s: milestone %s done: H2C sent and C2H received over SDIO "
		"(%d RX packets)\n", RTW_NAME, label, packets);
	return 0;
}


/* #pragma mark - milestone 3b: full MAC init (rtw89_mac_ax.c) */


/* callbacks for the copied rtw89 code (rtw89_compat.h) */
uint32_t rtw89_sdio_read(void *cookie, uint32_t addr, int size);
void rtw89_sdio_write(void *cookie, uint32_t addr, int size, uint32_t val);
int rtw89_sdio_printf(const char *fmt, ...);
void rtw89_sdio_udelay(uint32_t us);
uint32_t rtw89_sdio_io_errors(void *cookie);
uint64_t rtw89_sdio_time_us(void);
size_t rtw89_ax_dev_size(void);
void rtw89_ax_dev_setup(void *dev, void *sc, uint8_t cv, uint8_t rfe_type);
int rtw89_ax_mac_init(void *dev);
int rtw89_ax_phy_init(void *dev);
void rtw89_ax_efuse_parse(void *dev, const uint8_t *log_map,
	const uint8_t *phycap);
int rtw89_ax_rfk_init(void *dev);
int rtw89_ax_set_channel(void *dev, uint8_t ch, int band_5g);
uint32_t rtw89_ax_read_rf(void *dev, uint8_t path, uint32_t addr);
/* rtw89_tx_ax.c (milestone 4b) */
int rtw89_ax_fill_txdesc(void *buf, uint32_t pkt_size, uint8_t ch_dma,
	uint8_t qsel, uint8_t mac_id, uint16_t rate, uint16_t seq, int mgmt,
	int is_bmc, int rpt_sn);
int rtw89_ax_wl_only_ant(void *dev);
int rtw89_ax_default_cmac_tbl(void *dev, uint8_t *buf, uint8_t macid);


uint32_t
rtw89_sdio_read(void *cookie, uint32_t addr, int size)
{
	struct rtw_softc *sc = cookie;
	uint32_t v = 0;

	if (rtw_read(sc, addr, size, &v) != 0) {
		if (sc->sc_io_error++ == 0)
			printf("%s: rtw89 code: read 0x%05x failed\n", RTW_NAME,
				(unsigned)addr);
		return 0xeaeaeaea;
	}
	return v;
}


void
rtw89_sdio_write(void *cookie, uint32_t addr, int size, uint32_t val)
{
	struct rtw_softc *sc = cookie;

	if (rtw_write(sc, addr, size, val) != 0 && sc->sc_io_error++ == 0)
		printf("%s: rtw89 code: write 0x%05x failed\n", RTW_NAME,
			(unsigned)addr);
}


uint32_t
rtw89_sdio_io_errors(void *cookie)
{
	return ((struct rtw_softc *)cookie)->sc_io_error;
}


uint64_t
rtw89_sdio_time_us(void)
{
	return (uint64_t)system_time();
}



/*
 * 0.7.1: the bring-up diagnostics (per-frame TX reports, H2C acks, scan
 * sightings, EAPOL and protected-frame lines, 20 s statistics, TX power and
 * TX path snapshots) are off by default. Turn them on with
 *	rtw89_verbose on
 * in the driver settings file "rtw89" (/boot/home/config/settings/kernel/
 * drivers/rtw89). Read once at attach; join, leave and error lines always
 * print.
 */
static int sRtwVerbose = -1;

int
rtw89_sdio_verbose(void)
{
	return sRtwVerbose > 0;
}


static void
rtw_verbose_load(void)
{
	void *handle;

	if (sRtwVerbose >= 0)
		return;
	sRtwVerbose = 0;
	handle = load_driver_settings("rtw89");
	if (handle != NULL) {
		sRtwVerbose = get_driver_boolean_parameter(handle, "rtw89_verbose",
			false, true) ? 1 : 0;
		unload_driver_settings(handle);
	}
	if (sRtwVerbose)
		printf("%s: verbose diagnostics on (rtw89_verbose)\n", RTW_NAME);
}

int
rtw89_sdio_printf(const char *fmt, ...)
{
	char buf[160];
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	printf("%s", buf);
	return 0;
}


void
rtw89_sdio_udelay(uint32_t us)
{
	if (us < 100)
		spin(us);
	else
		snooze(us);
}


/*
 * Milestone 3b: rtw89_mac_init() after the download - BB/RF enable,
 * sys_init, DLE/HFC with the SDIO SCC quota, STA scheduler, MPDU
 * processor, security engine, CMAC 0 init, host release-report mode.
 */
static int
rtw_milestone3b(struct rtw_softc *sc)
{
	bigtime_t start = system_time();
	int ret;

	if (sc->sc_ax == NULL) {
		sc->sc_ax_size = rtw89_ax_dev_size();
		sc->sc_ax = malloc(sc->sc_ax_size, M_DEVBUF, M_WAITOK | M_ZERO);
		if (sc->sc_ax == NULL)
			return ENOMEM;
	}
	rtw89_ax_dev_setup(sc->sc_ax, sc, sc->sc_cv,
		sc->sc_log_map[RTW_EFUSE_RFE_TYPE]);

	sc->sc_io_error = 0;
	ret = rtw89_ax_mac_init(sc->sc_ax);
	if (ret != 0 || sc->sc_io_error != 0) {
		printf("%s: milestone 3b: MAC init failed (%d, %d I/O errors)\n",
			RTW_NAME, ret, sc->sc_io_error);
		return EIO;
	}
	printf("%s: milestone 3b done: MAC initialised (SCC quota, CMAC 0) in "
		"%u ms\n", RTW_NAME, (unsigned)((system_time() - start) / 1000));
	return 0;
}


/* #pragma mark - milestone 3c: BB/RF (rtw89_phy_ax.c) */


/*
 * PHY registers (0x10000 + BB address, RF direct at 0x1e000/0x1f000). The
 * vendor driver accesses them by CMD53 at their own address like the other
 * WLAN registers (reg_read32_sdio(): domain WLAN_REG up to 0x1ffff, the
 * 8852B has no reg_sdio patch). Compare a few with the indirect window
 * first; if anything differs, keep 0x10000+ on the indirect window.
 */
static void
rtw_phy_access_check(struct rtw_softc *sc)
{
	static const uint32_t regs[] = { 0x10704, 0x14004, 0x14008, 0x1400c };
	uint32_t direct, indirect;
	int i, same = 0;

	sc->sc_phy_indirect = 0;
	for (i = 0; i < (int)(sizeof(regs) / sizeof(regs[0])); i++) {
		if (rtw_cmd53_reg_read(sc, regs[i], 4, &direct) != 0
			|| rtw_indir_read(sc, regs[i], 4, &indirect) != 0) {
			printf("%s: PHY register 0x%05x: read failed\n", RTW_NAME,
				(unsigned)regs[i]);
			continue;
		}
		if (direct == indirect)
			same++;
		else {
			printf("%s: PHY register 0x%05x: CMD53 0x%08x, indirect "
				"0x%08x\n", RTW_NAME, (unsigned)regs[i],
				(unsigned)direct, (unsigned)indirect);
		}
	}
	if (same != (int)(sizeof(regs) / sizeof(regs[0]))) {
		sc->sc_phy_indirect = 1;
		printf("%s: PHY registers through the indirect window\n",
			RTW_NAME);
	} else
		printf("%s: PHY registers by CMD53 (checked %d)\n", RTW_NAME, same);
}


/*
 * Milestone 3c step 4: listen on the current channel (6) for 3 seconds with
 * the RX filter opened the way rtw89 opens it while scanning
 * (rtw89_ops_configure_filter: no A1 match, no broadcast check, beacons
 * from any BSS), and list the networks heard. A probe: never fails 3c.
 */
#define R_AX_RX_FLTR_OPT		0xce20
#define B_AX_A_A1_MATCH			(1U << 1)
#define B_AX_A_BC				(1U << 2)
#define B_AX_A_BCN_CHK_EN		(1U << 7)
#define RTW_SNIFF_TIME			3000000

static void
rtw_milestone3c_sniff(struct rtw_softc *sc)
{
	const uint32_t open_bits = B_AX_A_A1_MATCH | B_AX_A_BC
		| B_AX_A_BCN_CHK_EN;
	struct rtw_sniff *sn;
	uint32_t fltr = 0;
	bigtime_t end;
	int i, error = 0, acked = 0, packets = 0;

	sn = malloc(sizeof(*sn), M_DEVBUF, M_WAITOK | M_ZERO);
	if (sn == NULL)
		return;
	sc->sc_io_error = 0;
	if (rtw_read(sc, R_AX_RX_FLTR_OPT, 4, &fltr) != 0
		|| rtw_write(sc, R_AX_RX_FLTR_OPT, 4, fltr & ~open_bits) != 0
		|| rtw_rmw(sc, R_AX_RXDMA_SETTING, 4, B_AX_PLE_BURST_READ, 0) != 0) {
		printf("%s: beacon sniff: could not open the RX filter\n", RTW_NAME);
		free(sn, M_DEVBUF, sizeof(*sn));
		return;
	}

	sc->sc_sniff = sn;
	end = system_time() + RTW_SNIFF_TIME;
	while (system_time() < end) {
		int before = packets;

		if ((error = rtw_rx_poll_once(sc, 0xffffffff, &acked, &packets))
				!= 0)
			break;
		if (packets == before)
			snooze(2000);
	}
	sc->sc_sniff = NULL;
	rtw_write(sc, R_AX_RX_FLTR_OPT, 4, fltr);

	for (i = 0; i < sn->nbss; i++) {
		const uint8_t *b = sn->bss[i].bssid;

		printf("%s: heard \"%s\" %02x:%02x:%02x:%02x:%02x:%02x (%u frames)\n",
			RTW_NAME, sn->bss[i].ssid, b[0], b[1], b[2], b[3], b[4], b[5],
			(unsigned)sn->bss[i].count);
	}
	printf("%s: milestone 3c step 4%s: %d networks heard on channel 6 in "
		"3 s (%u beacons, %u probe responses, %u WiFi frames, %u CRC errors, "
		"%u PPDU reports, %u other%s)\n", RTW_NAME,
		error != 0 ? " stopped by an RX error" : sn->nbss > 0 ? " done"
			: " (nothing heard)",
		sn->nbss, (unsigned)sn->beacons, (unsigned)sn->probe_resp,
		(unsigned)sn->wifi, (unsigned)sn->crc, (unsigned)sn->ppdu,
		(unsigned)sn->other, sn->dropped ? ", list full" : "");
	free(sn, M_DEVBUF, sizeof(*sn));
}


/*
 * Milestone 3c step 3: channel switches through rtw89's set_channel path;
 * afterwards RF 0x18 (RR_CFGCH) bits 7:0 hold the channel on both paths.
 * Ends on channel 6.
 */
static int
rtw_milestone3c_channels(struct rtw_softc *sc)
{
	static const struct { uint8_t ch, band_5g; } chans[] = {
		{ 1, 0 }, { 6, 0 }, { 11, 0 }, { 36, 1 }, { 6, 0 },
	};
	bigtime_t start = system_time();
	uint32_t a, b;
	int i, ret, bad = 0;

	for (i = 0; i < (int)(sizeof(chans) / sizeof(chans[0])); i++) {
		sc->sc_io_error = 0;
		ret = rtw89_ax_set_channel(sc->sc_ax, chans[i].ch, chans[i].band_5g);
		a = rtw89_ax_read_rf(sc->sc_ax, 0, 0x18);
		b = rtw89_ax_read_rf(sc->sc_ax, 1, 0x18);
		if (ret != 0 || sc->sc_io_error != 0 || (a & 0xff) != chans[i].ch
			|| (b & 0xff) != chans[i].ch)
			bad++;
		printf("%s: channel %u: RF 0x18 A=0x%05x B=0x%05x%s\n", RTW_NAME,
			chans[i].ch, (unsigned)a, (unsigned)b,
			ret != 0 || sc->sc_io_error != 0 ? " (switch failed)"
			: (a & 0xff) != chans[i].ch || (b & 0xff) != chans[i].ch
				? " (MISMATCH)" : "");
	}
	if (bad != 0) {
		printf("%s: milestone 3c step 3: %d of %d channel switches failed\n",
			RTW_NAME, bad, i);
		return EIO;
	}
	printf("%s: milestone 3c step 3 done: channel switch 1/6/11/36/6 in %u ms\n",
		RTW_NAME, (unsigned)((system_time() - start) / 1000));
	return 0;
}


/*
 * Milestone 3c step 1: rtw89_core_start() after the MAC init - BB/RF reset,
 * BB table + TX power unit + gain table + BB reset, RF tables (path A and
 * B), NCTL table; then RF 0x00/0x18 are read back.
 */
static int
rtw_milestone3c(struct rtw_softc *sc)
{
	bigtime_t start = system_time();
	int ret;

	rtw_phy_access_check(sc);
	rtw89_ax_efuse_parse(sc->sc_ax, sc->sc_log_map,
		sc->sc_phycap_valid ? sc->sc_phycap : NULL);
	sc->sc_io_error = 0;
	ret = rtw89_ax_phy_init(sc->sc_ax);
	if (ret != 0 || sc->sc_io_error != 0) {
		printf("%s: milestone 3c: BB/RF init failed (%d, %d I/O errors)\n",
			RTW_NAME, ret, sc->sc_io_error);
		return EIO;
	}
	printf("%s: milestone 3c step 1 done: BB/RF/NCTL tables loaded (RFE %u) "
		"in %u ms\n", RTW_NAME, sc->sc_log_map[RTW_EFUSE_RFE_TYPE],
		(unsigned)((system_time() - start) / 1000));

	/* step 2: RF calibration (rtw8852b_rfk_init) and TX power/path */
	start = system_time();
	sc->sc_io_error = 0;
	ret = rtw89_ax_rfk_init(sc->sc_ax);
	if (ret != 0 || sc->sc_io_error != 0) {
		printf("%s: milestone 3c: RF calibration failed (%d, %d I/O "
			"errors)\n", RTW_NAME, ret, sc->sc_io_error);
		return EIO;
	}
	printf("%s: milestone 3c step 2 done: RF calibrated (DPK init, RCK, DACK, "
		"RX DCK) in %u ms\n", RTW_NAME,
		(unsigned)((system_time() - start) / 1000));

	if ((ret = rtw_milestone3c_channels(sc)) != 0)
		return ret;
	/* the step-4 beacon sniff (rtw_milestone3c_sniff) proved RX on
	 * 12-11i/k; milestone 4a's net80211 scan replaces it at attach */
	return 0;
}


#undef TRY


/* #pragma mark - Haiku attachment */


/* #pragma mark - milestone 4a: net80211 attach, RX path, software scan */


/*
 * Milestone 4a. After 3c the chip stays up and the interface attaches to
 * net80211 (OpenBSD, as aic8800/bwfm). There is no card interrupt yet: a
 * kernel thread polls the SDIO RX FIFO (1-5 ms) under the SDIO lock, keeps
 * the management frames (beacons, probe responses) with the RSSI of their
 * PPDU status report, and a systq task hands them to net80211 outside the
 * lock. Scanning is net80211's software scan (OpenBSD urtwn/athn style):
 * newstate(SCAN) tunes the radio through rtw89's set_channel path, a
 * 200 ms timer calls ieee80211_next_scan(). The RX filter is opened the way
 * rtw89 opens it while scanning. No TX yet: management frames net80211
 * queues (auth) are dropped, so a join attempt goes back to scanning.
 */
#define RTW_RXQ_LEN				256
#define RTW_RX_POLL_IDLE_US		5000
#define RTW_RX_POLL_MIN_US		1000
#define RTW_SCAN_DWELL_MS		200
#define AX_RXD_MAC_INFO_VLD		(1U << 23)
#define AX_RXD_ICV_ERR			(1U << 10)
#define RTW_FCS_LEN				4
#define RTW_RSSI_NONE			(-100)

struct rtw_rxq_entry {
	struct mbuf	*m;
	int8_t		 rssi;
	uint8_t		 chan;
	uint8_t		 ppdu_cnt;
};

static const uint8_t rtw_5ghz_channels[] = {
	36, 40, 44, 48, 52, 56, 60, 64, 100, 104, 108, 112, 116, 120, 124,
	128, 132, 136, 140, 144, 149, 153, 157, 161, 165,
};

int rtw89_ax_set_channel(void *dev, uint8_t ch, int band_5g);


static struct mbuf *
rtw_newbuf(void)
{
	struct mbuf *m;

	MGETHDR(m, M_DONTWAIT, MT_DATA);
	if (m == NULL)
		return NULL;
	MCLGET(m, M_DONTWAIT);
	if (!(m->m_flags & M_EXT)) {
		m_freem(m);
		return NULL;
	}
	return m;
}


/*
 * 4b2 scan diagnostics: count beacons and probe responses by PHY (RX
 * descriptor dword 1 bits 24:16, rtw89 AX_RXD_RX_DATARATE_MASK: 0-3 CCK,
 * 4-11 OFDM, above that HT/VHT/HE) and log each BSSID the first time it is
 * heard (up to 64), with channel and rate, so a missing network can be
 * told apart from one heard but dropped later.
 */
/*
 * 4e: is this 802.11 data frame (unprotected, 3-address) an EAPOL-Key
 * frame? LLC/SNAP AA AA 03 00 00 00 + ethertype 0x888E, then EAPOL
 * version, type 3 (Key), length, descriptor type, key info (big endian).
 * Returns the key info, or -1.
 */
static int
rtw_eapol_key_info(const uint8_t *f, uint32_t len)
{
	static const uint8_t snap[8] = { 0xaa, 0xaa, 0x03, 0, 0, 0, 0x88, 0x8e };
	uint32_t hdr = 24;

	if (len < 24 || (f[0] & IEEE80211_FC0_TYPE_MASK)
			!= IEEE80211_FC0_TYPE_DATA
		|| (f[1] & IEEE80211_FC1_PROTECTED) != 0
		|| (f[1] & IEEE80211_FC1_DIR_MASK) == IEEE80211_FC1_DIR_DSTODS)
		return -1;
	if ((f[0] & IEEE80211_FC0_SUBTYPE_QOS) != 0)
		hdr += 2;
	if (len < hdr + 8 + 7 || memcmp(f + hdr, snap, 8) != 0
		|| f[hdr + 9] != 3 /* EAPOL_KEY */)
		return -1;
	return (f[hdr + 13] << 8) | f[hdr + 14];
}


/* 4e: which message of the 4-way (or group) handshake, from the key info */
static const char *
rtw_eapol_msg_name(int info)
{
	int pairwise = (info & 0x0008) != 0, ack = (info & 0x0080) != 0;
	int mic = (info & 0x0100) != 0, secure = (info & 0x0200) != 0;

	if (!pairwise)
		return ack ? "group 1/2" : "group 2/2";
	if (ack)
		return mic ? "3/4" : "1/4";
	return secure ? "4/4" : "2/4";
}


static void
rtw_scan_diag(struct rtw_softc *sc, uint32_t d1, const uint8_t *pl,
	uint32_t len)
{
	uint32_t rate = (d1 >> 16) & 0x1ff;
	const uint8_t *bssid = pl + 16, *ie = pl + 36, *end = pl + len - 4;
	char ssid[33];
	int i, n = 0;

	if (rate <= 3)
		sc->sc_rx_bcn_cck++;
	else if (rate <= 11)
		sc->sc_rx_bcn_ofdm++;
	else
		sc->sc_rx_bcn_other++;
	for (i = 0; i < sc->sc_nseen; i++)
		if (memcmp(sc->sc_seen[i], bssid, 6) == 0)
			return;
	if (sc->sc_nseen >= 64)
		return;
	memcpy(sc->sc_seen[sc->sc_nseen++], bssid, 6);
	if (ie + 2 <= end && ie[0] == 0 && ie + 2 + ie[1] <= end) {
		n = ie[1] > 32 ? 32 : ie[1];
		memcpy(ssid, ie + 2, n);
	}
	if (!rtw89_sdio_verbose())
		return;
	ssid[n] = '\0';
	for (i = 0; i < n; i++)
		if (ssid[i] < 0x20 || ssid[i] > 0x7e)
			ssid[i] = '?';
	printf("%s: 4b2 scan: first %s from %02x:%02x:%02x:%02x:%02x:%02x "
		"\"%s\" on channel %u, rate %#x (%s)\n", RTW_NAME,
		(pl[0] & IEEE80211_FC0_SUBTYPE_MASK) == IEEE80211_FC0_SUBTYPE_BEACON
			? "beacon" : "probe response",
		bssid[0], bssid[1], bssid[2], bssid[3], bssid[4], bssid[5], ssid,
		(unsigned)sc->sc_chan, (unsigned)rate,
		rate <= 3 ? "CCK" : rate <= 11 ? "OFDM" : "HT/VHT/HE");
}


/*
 * Called from rtw_rx_poll_once() with the SDIO lock held. PPDU status
 * reports carry the RSSI (rtw89_core_rx_process_mac_ppdu(): MAC info, then
 * the PHY status header, RSSI_AVG in bits 31:24, dBm = raw / 2 - 110); they
 * are matched to frames by the 3-bit PPDU counter of the RX descriptor.
 * Frames are queued with that counter; the RSSI is filled in at the end of
 * the poll, when the PPDU report of the same batch has been seen.
 */
static void
rtw_net_rx_packet(struct rtw_softc *sc, uint32_t type, const uint8_t *rxd,
	const uint8_t *pl, uint32_t len)
{
	uint32_t d0 = rtw_get_le32(rxd), d1 = rtw_get_le32(rxd + 4);
	uint32_t d3 = rtw_get_le32(rxd + 12);
	uint8_t cnt = (d1 >> 4) & 0x7;
	struct rtw_rxq_entry *e;
	unsigned next;
	struct mbuf *m;

	if (type == RTW89_CORE_RX_TYPE_PPDU_STAT) {
		const uint8_t *ps = pl, *end = pl + len;
		uint8_t raw;

		if ((d0 & AX_RXD_MAC_INFO_VLD) != 0) {
			uint32_t w0, w1, usr;

			if (len < 8)
				return;
			w0 = rtw_get_le32(pl);
			w1 = rtw_get_le32(pl + 4);
			usr = w0 & 0xf;
			if (usr > 4)
				return;
			ps = pl + 8 + usr * 4 + ((usr & 1) ? 4 : 0)
				+ ((w0 & (1U << 29)) ? 96 : 0) + (((w1 >> 16) & 0xff) << 3);
		}
		if (ps + 4 > end)
			return;
		raw = ps[3];
		if (raw == 0)
			return;
		sc->sc_ppdu_rssi[cnt] = (int8_t)((int)(raw >> 1) - 110);
		sc->sc_ppdu_valid |= 1 << cnt;
		return;
	}

	/*
	 * 4b: no keys in the security CAM, so protected frames come up as
	 * they were sent and net80211 decrypts them in software; only a CRC
	 * error drops a frame (an ICV flag without a key is not trusted).
	 */
	if ((d3 & AX_RXD_CRC32_ERR) != 0) {
		sc->sc_rx_crc++;
		return;
	}
	/* management and data frames (FC type bits 3:2 = 0 or 2) */
	if (len < sizeof(struct ieee80211_frame) + RTW_FCS_LEN)
		return;
	if ((pl[0] & IEEE80211_FC0_TYPE_MASK) == IEEE80211_FC0_TYPE_DATA) {
		int info;

		sc->sc_rx_data++;
		if (IEEE80211_ADDR_EQ(pl + 4, sc->sc_macaddr))
			sc->sc_rx_ucast_me++;
		/*
		 * 4e: no keys in the security CAM, so the MAC must hand protected
		 * frames up as sent (SW_DEC, dword3 bit 1); HW_DEC (bit 2) without
		 * SW_DEC would mean a frame already decrypted, ICV (bit 10) is not
		 * trusted without a key. Counted, not acted on.
		 */
		if ((pl[1] & IEEE80211_FC1_PROTECTED) != 0) {
			/*
			 * 4e4: the first few protected frames once a key may exist:
			 * length, descriptor dword3 and the CCMP header (PN, key ID;
			 * no payload), to check nothing (IV, MIC) is stripped.
			 */
			if (rtw89_sdio_verbose()
				&& sc->sc_ic.ic_state == IEEE80211_S_RUN && sc->sc_rx_prot_logged < 4
				&& len >= 24 + 8 + RTW_FCS_LEN) {
				sc->sc_rx_prot_logged++;
				printf("%s: 4e4 RX protected: %u bytes (with FCS), d3 %#x, "
					"A1 %s, CCMP header %02x %02x %02x %02x %02x %02x %02x "
					"%02x\n", RTW_NAME, (unsigned)len, (unsigned)d3,
					IEEE80211_IS_MULTICAST(pl + 4) ? "group" : "unicast",
					pl[24], pl[25], pl[26], pl[27], pl[28], pl[29], pl[30],
					pl[31]);
			}
			sc->sc_rx_prot++;
			if ((d3 & (1U << 2)) != 0 && (d3 & (1U << 1)) == 0)
				sc->sc_rx_hwdec++;
			if ((d3 & (1U << 10)) != 0)
				sc->sc_rx_icv++;
		} else if ((info = rtw_eapol_key_info(pl, len - RTW_FCS_LEN)) >= 0
			&& sc->sc_rx_eapol++ < 16 && rtw89_sdio_verbose()) {
			printf("%s: 4e EAPOL RX: key info %#06x (message %s) from "
				"%02x:%02x:%02x:%02x:%02x:%02x, %u bytes, +%u ms\n",
				RTW_NAME, info, rtw_eapol_msg_name(info), pl[10], pl[11],
				pl[12], pl[13], pl[14], pl[15], (unsigned)(len - RTW_FCS_LEN),
				(unsigned)((system_time() - sc->sc_join_t0) / 1000));
		}
	} else if ((pl[0] & IEEE80211_FC0_TYPE_MASK) != IEEE80211_FC0_TYPE_MGT)
		return;
	else if ((pl[0] & IEEE80211_FC0_SUBTYPE_MASK)
			== IEEE80211_FC0_SUBTYPE_BEACON
		|| (pl[0] & IEEE80211_FC0_SUBTYPE_MASK)
			== IEEE80211_FC0_SUBTYPE_PROBE_RESP) {
		if (sc->sc_joined && sc->sc_ic.ic_bss != NULL
			&& IEEE80211_ADDR_EQ(pl + 16, sc->sc_ic.ic_bss->ni_bssid))
			sc->sc_rx_bss_bcn++;
		rtw_scan_diag(sc, d1, pl, len);
		/* 4e fix: 4b2 made this unreachable (scan_diag took it first) */
		if ((pl[0] & IEEE80211_FC0_SUBTYPE_MASK)
				== IEEE80211_FC0_SUBTYPE_PROBE_RESP
			&& IEEE80211_ADDR_EQ(pl + 4, sc->sc_macaddr)
			&& sc->sc_rx_presp_me++ == 0) {
			printf("%s: milestone 4b: first probe response to our own "
				"probe request (from %02x:%02x:%02x:%02x:%02x:%02x, "
				"channel %u): TX works\n", RTW_NAME, pl[10], pl[11], pl[12],
				pl[13], pl[14], pl[15], (unsigned)sc->sc_chan);
		}
	}
	len -= RTW_FCS_LEN;
	if (len > MCLBYTES) {
		sc->sc_rx_drop++;
		return;
	}

	mtx_enter(&sc->sc_rxq_mtx);
	next = (sc->sc_rxq_tail + 1) % RTW_RXQ_LEN;
	mtx_leave(&sc->sc_rxq_mtx);
	if (next == sc->sc_rxq_head || (m = rtw_newbuf()) == NULL) {
		sc->sc_rx_drop++;
		return;
	}
	memcpy(mtod(m, uint8_t *), pl, len);
	m->m_pkthdr.len = m->m_len = len;
	mtx_enter(&sc->sc_rxq_mtx);
	e = &sc->sc_rxq[sc->sc_rxq_tail];
	e->m = m;
	e->rssi = RTW_RSSI_NONE;
	e->chan = sc->sc_chan;
	e->ppdu_cnt = cnt;
	sc->sc_rxq_tail = next;
	mtx_leave(&sc->sc_rxq_mtx);
	if ((pl[0] & IEEE80211_FC0_TYPE_MASK) == IEEE80211_FC0_TYPE_MGT)
		sc->sc_rx_mgmt++;
}


/* after a poll: give the frames queued in it the RSSI of their PPDU */
static void
rtw_net_rx_batch_done(struct rtw_softc *sc, unsigned from)
{
	unsigned i;

	mtx_enter(&sc->sc_rxq_mtx);
	for (i = from; i != sc->sc_rxq_tail; i = (i + 1) % RTW_RXQ_LEN) {
		struct rtw_rxq_entry *e = &sc->sc_rxq[i];

		if ((sc->sc_ppdu_valid & (1 << e->ppdu_cnt)) != 0)
			e->rssi = sc->sc_ppdu_rssi[e->ppdu_cnt];
	}
	mtx_leave(&sc->sc_rxq_mtx);
	sc->sc_ppdu_valid = 0;
}


/* systq: queued frames into net80211 (outside the SDIO lock) */
static void
rtw_rx_task(void *arg)
{
	struct rtw_softc *sc = arg;
	struct ieee80211com *ic = &sc->sc_ic;
	struct ifnet *ifp = &ic->ic_if;
	struct mbuf_list ml = MBUF_LIST_INITIALIZER();

	for (;;) {
		struct rtw_rxq_entry e;
		struct ieee80211_rxinfo rxi;
		struct ieee80211_node *ni;

		mtx_enter(&sc->sc_rxq_mtx);
		if (sc->sc_rxq_head == sc->sc_rxq_tail) {
			mtx_leave(&sc->sc_rxq_mtx);
			break;
		}
		e = sc->sc_rxq[sc->sc_rxq_head];
		sc->sc_rxq[sc->sc_rxq_head].m = NULL;
		sc->sc_rxq_head = (sc->sc_rxq_head + 1) % RTW_RXQ_LEN;
		mtx_leave(&sc->sc_rxq_mtx);

		if ((ifp->if_flags & IFF_RUNNING) == 0) {
			m_freem(e.m);
			continue;
		}
		memset(&rxi, 0, sizeof(rxi));
		rxi.rxi_rssi = e.rssi;
		rxi.rxi_chan = e.chan;
		ni = ieee80211_find_rxnode(ic, mtod(e.m, struct ieee80211_frame *));
		ieee80211_inputm(ifp, e.m, ni, &rxi, &ml);
		ieee80211_release_node(ic, ni);
	}
	if_input(ifp, &ml);
}


static void rtw_stats_maybe(struct rtw_softc *sc);

static int32
rtw_rx_thread(void *arg)
{
	struct rtw_softc *sc = arg;
	bigtime_t period = RTW_RX_POLL_IDLE_US;

	while (!sc->sc_rx_quit) {
		int i, packets = 0, acked = 0, before;
		unsigned from;

		rw_enter_write(&sc->sc_sdmmc.sc_lock);
		from = sc->sc_rxq_tail;
		for (i = 0; i < 16; i++) {
			before = packets;
			if (rtw_rx_poll_once(sc, 0xffffffff, &acked, &packets) != 0
				|| packets == before)
				break;
		}
		rtw_net_rx_batch_done(sc, from);
		rw_exit(&sc->sc_sdmmc.sc_lock);

		if (sc->sc_rxq_head != sc->sc_rxq_tail)
			task_add(systq, &sc->sc_rx_task);
		if (sc->sc_net_attached)
			rtw_stats_maybe(sc);	/* 4e */
		if (packets > 0)
			period = MAX(period / 2, RTW_RX_POLL_MIN_US);
		else
			period = MIN(period + 1000, RTW_RX_POLL_IDLE_US);
		snooze(period);
	}
	return 0;
}


/* #pragma mark - milestone 4b: TX */


/*
 * SDIO data-path TX (vendor driver, GPL-2.0: _sdio.c tx_allow_data_ch(),
 * chk_rqd_pg_num(), chk_fs_enuf(), tx_cmd_addr_sdio(); _sdio_8852b.c
 * ud_fs_8852b(); init_8852b.c ple_rsvd_space 32, payload_desc_size 24):
 * a packet needs ceil((size + 32 + 24) / 128) * 2 free public (WP) pages
 * and one WD page on its channel (used < HFC max 102, rtw89_mac_ax.c).
 * Management frames go on B0MG (channel 8, QSEL B0_MGMT), data on ACH0
 * (QSEL BE_0), as rtw89 (txrx.h rtw89_core_get_qsel(), get_ch_dma()).
 */
#define R_AX_SDIO_TXPG_0		0x1114
#define RTW_TXCH_ACH0			0
#define RTW_TXCH_B0MG			8
#define RTW_TX_QSEL_BE_0		0x00
#define RTW_TX_QSEL_B0_MGMT		0x12
#define RTW_HW_RATE_CCK1		0x0
#define RTW_HW_RATE_OFDM6		0x4
#define RTW_TX_PLE_RSVD			32
#define RTW_TX_PD_SIZE			24
#define RTW_TX_CH_MAX_PG		102
#define RTW_TX_WD_LEN			48		/* WD body 24 + WD info 24 */

#define TRY(x)	do { if ((error = (x)) != 0) return error; } while (0)

/* SDIO lock held */
static int
rtw_tx_room(struct rtw_softc *sc, u_int ch, uint32_t pkt)
{
	uint32_t need = ((pkt + RTW_TX_PLE_RSVD + RTW_TX_PD_SIZE
		+ RTW_PLE_PG_SIZE - 1) / RTW_PLE_PG_SIZE) * 2;
	bigtime_t end = system_time() + 50000;
	uint8_t b[28];
	uint32_t wp, used;
	int error;

	for (;;) {
		TRY(rtw_cmd53(sc, R_AX_SDIO_TXPG_WP, 0, b, sizeof(b)));
		wp = rtw_get_le32(b) & B_AX_SDIO_PG_MASK;
		used = (rtw_get_le32(b + 4 + (ch / 2) * 4) >> ((ch & 1) ? 16 : 0))
			& B_AX_SDIO_PG_MASK;
		if (wp >= need && used < RTW_TX_CH_MAX_PG)
			return 0;
		if (system_time() > end) {
			if (sc->sc_tx_full++ < 4) {
				printf("%s: TX channel %u full: %u public pages free (%u "
					"needed), %u used on the channel\n", RTW_NAME, ch,
					(unsigned)wp, (unsigned)need, (unsigned)used);
			}
			return ENOBUFS;
		}
		snooze(100);
	}
}


/* rtw89_ax_fill_txdesc() rate: let the firmware's RA choose (4d) */
#define RTW89_AX_RATE_BY_FW		0xffff


/* rtw_tx_frame() kinds: 0 data, 1 management, 2 EAPOL data (4e) */
#define RTW_TXF_EAPOL	2

/* SDIO lock held; m is a whole 802.11 frame (no FCS) */
static int
rtw_tx_frame(struct rtw_softc *sc, struct mbuf *m, int mgmt)
{
	struct ieee80211com *ic = &sc->sc_ic;
	struct ieee80211_frame *wh = mtod(m, struct ieee80211_frame *);
	uint32_t pkt = m->m_pkthdr.len, total, xfer, addr;
	u_int ch = mgmt ? RTW_TXCH_B0MG : RTW_TXCH_ACH0;
	uint16_t rate, seq;
	uint8_t *p = sc->sc_txbuf;
	int error;

	if (pkt < sizeof(*wh) || RTW_TX_WD_LEN + pkt + RTW_BLOCK_SIZE
			> RTW_TXBUF_SIZE)
		return EMSGSIZE;
	/*
	 * 4d: unicast data uses the firmware's rate adaptation once the RA
	 * H2C was acked; management and group frames keep the lowest rate.
	 */
	/*
	 * 4e: EAPOL (mgmt == RTW_TXF_EAPOL) goes out like a management frame:
	 * lowest basic rate, TX report; it stays a data frame on the BE queue.
	 */
	int eapol = mgmt == RTW_TXF_EAPOL, rpt = mgmt != 0;

	if (eapol)
		mgmt = 0;
	if (!mgmt && !eapol && sc->sc_ra_on
			&& !IEEE80211_IS_MULTICAST(wh->i_addr1))
		rate = RTW89_AX_RATE_BY_FW;
	else
		rate = !IEEE80211_IS_CHAN_5GHZ(ic->ic_bss->ni_chan)
			? RTW_HW_RATE_CCK1 : RTW_HW_RATE_OFDM6;
	seq = (letoh16(*(uint16_t *)wh->i_seq) >> IEEE80211_SEQ_SEQ_SHIFT)
		& 0xfff;
	TRY(rtw_tx_room(sc, ch, pkt));

	total = rtw89_ax_fill_txdesc(p, pkt, ch, mgmt ? RTW_TX_QSEL_B0_MGMT
		: RTW_TX_QSEL_BE_0, 0, rate, seq, mgmt,
		IEEE80211_IS_MULTICAST(wh->i_addr1),
		rpt ? (int)(sc->sc_tx_rpt_sn++ & 0xf) : -1);
	m_copydata(m, 0, pkt, (caddr_t)(p + total));
	total += pkt;
	xfer = (total + 7) & ~7U;
	if (xfer > RTW_BLOCK_SIZE)
		xfer = (xfer + RTW_BLOCK_SIZE - 1) & ~(RTW_BLOCK_SIZE - 1);
	memset(p + total, 0, xfer - total);
	addr = ((uint32_t)ch << SDIO_CMD_ADDR_TXFF_SHIFT) | SDIO_TX_BASE
		| (((total + 7) / 8) & SDIO_8BYTE_LEN_MASK);
	return rtw_cmd53(sc, addr, 1, p, xfer);
}


/*
 * systq: send what net80211 queued (rtw_start() may run with interrupts
 * off, and CMD53 sleeps). Management frames first; data frames are
 * encapsulated and, on a protected network, encrypted in software by
 * net80211 (no keys in the security CAM yet).
 */
/*
 * 4b2, SDIO lock held, read-only: where did a management frame go? Logged
 * after the 1st and the 20th management frame:
 *   TX pages: public WP pages free (0x1110) and B0MG channel use (0x1124
 *     low half) - pages back = the MAC took the frame out of the HCI FIFO;
 *   error flags: DMAC (0x8524), WDE (0x8C3C), PLE (0x903C), TX packet
 *     control B0 (0x9F7C, bad WD fields), PTCL (0xC6C4);
 *   scheduler TX enable (0xC348, bit 8 = management queue);
 *   TX power: rate control (0xD200), by-rate (0xD2C0: CCK, 0xD2C4: OFDM
 *     6-18), limits (0xD2EC, 0xD2F0). All zero by-rate/limit words mean the
 *     power tables were never written (the 0 dBm reference only).
 */
static void
rtw_tx_snapshot(struct rtw_softc *sc, const char *when)
{
	static const uint32_t regs[] = { 0x1110, 0x1124, 0x8524, 0x8c3c, 0x903c,
		0x9f7c, 0xc6c4, 0xc348, 0xd200, 0xd2c0, 0xd2c4, 0xd2ec, 0xd2f0 };
	uint32_t v[sizeof(regs) / sizeof(regs[0])];
	unsigned i;

	for (i = 0; i < sizeof(regs) / sizeof(regs[0]); i++) {
		v[i] = 0xdeadbeef;
		(void)rtw_read(sc, regs[i], 4, &v[i]);
	}
	printf("%s: 4b2 TX check %s: pages WP %u B0MG used %u; err DMAC %#x "
		"WDE %#x PLE %#x TXPKTCTL %#x PTCL %#x; CTN_TXEN %#x; power ctrl %#x "
		"byrate %#x %#x limit %#x %#x\n", RTW_NAME, when,
		(unsigned)(v[0] & 0x1fff), (unsigned)(v[1] & 0x1fff), (unsigned)v[2],
		(unsigned)v[3], (unsigned)v[4], (unsigned)v[5], (unsigned)v[6],
		(unsigned)(v[7] & 0xffff), (unsigned)v[8], (unsigned)v[9],
		(unsigned)v[10], (unsigned)v[11], (unsigned)v[12]);
}


static void
rtw_tx_task(void *arg)
{
	struct rtw_softc *sc = arg;
	struct ieee80211com *ic = &sc->sc_ic;
	struct ifnet *ifp = &ic->ic_if;
	struct ieee80211_node *ni;
	struct ieee80211_frame *wh;
	struct ieee80211_key *k;
	struct mbuf *m;
	int mgmt, error;

	for (;;) {
		ni = NULL;
		m = mq_dequeue(&ic->ic_mgtq);
		if (m != NULL) {
			ni = m->m_pkthdr.ph_cookie;
			mgmt = 1;
		} else {
			/* 4e4: already encapsulated/encrypted by rtw_start() */
			m = mq_dequeue(&sc->sc_txq);
			if (m == NULL)
				break;
			ni = m->m_pkthdr.ph_cookie;
			if (ic->ic_state != IEEE80211_S_RUN) {
				m_freem(m);
				if (ni != NULL)
					ieee80211_release_node(ic, ni);
				continue;
			}
			wh = mtod(m, struct ieee80211_frame *);
			mgmt = 0;
			if (m->m_pkthdr.len >= 24 + 8 + 7) {
				/* the header may sit in its own mbuf after encap */
				uint8_t head[26 + 8 + 7];
				uint32_t n = MIN((uint32_t)m->m_pkthdr.len, sizeof(head));
				int info;

				m_copydata(m, 0, n, (caddr_t)head);
				info = rtw_eapol_key_info(head, n);
				if (info >= 0) {
					mgmt = RTW_TXF_EAPOL;
					if (sc->sc_tx_eapol++ < 16 && rtw89_sdio_verbose())
						printf("%s: 4e EAPOL TX: key info %#06x (message "
							"%s), %u bytes, +%u ms\n", RTW_NAME, info,
							rtw_eapol_msg_name(info),
							(unsigned)m->m_pkthdr.len,
							(unsigned)((system_time() - sc->sc_join_t0)
								/ 1000));
				}
			}
		}

		rw_enter_write(&sc->sc_sdmmc.sc_lock);
		error = sc->sc_tx_ready ? rtw_tx_frame(sc, m, mgmt) : ENXIO;
		if (error == 0 && mgmt == 1 && rtw89_sdio_verbose()
			&& (sc->sc_tx_mgmt == 0
				|| sc->sc_tx_mgmt == 19)) {
			snooze(2000);
			rtw_tx_snapshot(sc, sc->sc_tx_mgmt == 0
				? "after the 1st management frame"
				: "after the 20th management frame");
		}
		rw_exit(&sc->sc_sdmmc.sc_lock);
		if (error == 0) {
			if (mgmt == 1)
				sc->sc_tx_mgmt++;
			else
				sc->sc_tx_data++;
		} else if (sc->sc_tx_err++ < 4) {
			printf("%s: TX of a %s frame failed (%d)\n", RTW_NAME,
				mgmt == 1 ? "management" : "data", error);
		}
		m_freem(m);
		if (ni != NULL)
			ieee80211_release_node(ic, ni);
	}
}


/*
 * SDIO lock held, once before the interface attaches: WL owns the antenna
 * and the PTA (rtw89 coex BTC_ANT_WONLY), and MAC ID 0 (our station) gets
 * rtw89's default CMAC control table (TX paths A+B), as
 * rtw89_mac_vif_init() does with rtw89_fw_h2c_default_cmac_tbl().
 */
#define H2C_HDR_DONE_ACK		(1U << 15)
#define H2C_CL_MAC_FR_EXCHG		0x5
#define H2C_FUNC_MAC_CCTLINFO_UD 0x2
static int
rtw_tx_setup(struct rtw_softc *sc)
{
	uint8_t h2c[H2C_HEADER_LEN], body[128];
	const uint32_t seq = 3;
	uint32_t want = H2C_CAT_MAC | (H2C_CL_MAC_FR_EXCHG << 2)
		| (H2C_FUNC_MAC_CCTLINFO_UD << 8) | (seq << 16);
	uint32_t v = 0;
	bigtime_t end;
	int error, len, acked = 0, packets = 0;

	sc->sc_io_error = 0;
	if (rtw89_ax_wl_only_ant(sc->sc_ax) != 0 || sc->sc_io_error != 0) {
		printf("%s: milestone 4b: could not give WL the antenna\n",
			RTW_NAME);
		return EIO;
	}
	(void)rtw_read(sc, 0x0070 /* R_AX_SYS_SDIO_CTRL */, 4, &v);

	len = rtw89_ax_default_cmac_tbl(sc->sc_ax, body, 0);
	rtw_put_le32(h2c, (FWCMD_TYPE_H2C << 16) | H2C_CAT_MAC
		| (H2C_CL_MAC_FR_EXCHG << 2) | (H2C_FUNC_MAC_CCTLINFO_UD << 8)
		| (seq << 24));
	rtw_put_le32(h2c + 4, ((len + H2C_HEADER_LEN) & 0x3fff)
		| H2C_HDR_REC_ACK | H2C_HDR_DONE_ACK);
	TRY(rtw_fwcmd_tx(sc, body, len, 0, h2c));
	end = system_time() + 500000;
	while (!acked && system_time() < end) {
		TRY(rtw_rx_poll_once(sc, want, &acked, &packets));
		if (!acked)
			snooze(1000);
	}
	if (!acked) {
		printf("%s: milestone 4b: no ack for the CMAC table H2C\n",
			RTW_NAME);
		return ETIMEDOUT;
	}
	printf("%s: milestone 4b: WL owns the antenna (SYS_SDIO_CTRL %#x), "
		"CMAC table for MAC ID 0 set\n", RTW_NAME, (unsigned)v);
	sc->sc_tx_ready = 1;
	return 0;
}


/* #pragma mark - milestone 4c: station port, role, join info, address CAM */

/* rtw89_join_ax.c */
int rtw89_ax_role_maintain(uint8_t *buf, uint8_t upd_mode);
int rtw89_ax_join_info(uint8_t *buf, int dis_conn, uint8_t net_type);
int rtw89_ax_addr_cam(uint8_t *buf, const uint8_t *sma, const uint8_t *bssid,
	uint8_t net_type, uint16_t aid);
int rtw89_ax_port_update_sta(void *mem, uint8_t net_type, uint16_t bcn_int);

#define H2C_CL_MAC_ADDR_CAM_UPDATE	0x6
#define H2C_FUNC_MAC_ADDR_CAM_UPD	0x0
#define H2C_CL_MAC_MEDIA_RPT		0x8
#define H2C_FUNC_MAC_JOININFO		0x0
#define H2C_FUNC_MAC_FWROLE_MAINTAIN	0x4
#define RTW_ROLE_CREATE			0
#define RTW_ROLE_INFO_CHANGE		3
#define RTW_ROLE_CON_DISCONN		4
#define RTW_NET_NO_LINK			0
#define RTW_NET_INFRA			2
enum { RTW_JOIN_CREATE, RTW_JOIN_AUTH, RTW_JOIN_RUN, RTW_JOIN_LEAVE };

/*
 * SDIO lock held. Send one MAC-category H2C and wait up to 200 ms for its
 * receive ack. rtw_rx_poll_once() hands any 802.11 frames it meets on to
 * net80211, so waiting does not lose traffic.
 */
static int
rtw_h2c_send(struct rtw_softc *sc, uint8_t cat, uint8_t cls, uint8_t func,
	const uint8_t *body, int len, const char *what)
{
	uint8_t h2c[H2C_HEADER_LEN];
	uint32_t seq = sc->sc_h2c_seq++ & 0xff, want;
	bigtime_t end;
	int error, acked = 0, packets = 0;

	/* the C2H receive ack echoes cat/class/func/seq of the H2C */
	want = cat | (cls << 2) | (func << 8) | (seq << 16);
	rtw_put_le32(h2c, (FWCMD_TYPE_H2C << 16) | cat | (cls << 2)
		| (func << 8) | (seq << 24));
	rtw_put_le32(h2c + 4, ((len + H2C_HEADER_LEN) & 0x3fff)
		| H2C_HDR_REC_ACK | H2C_HDR_DONE_ACK);
	TRY(rtw_fwcmd_tx(sc, body, len, 0, h2c));
	end = system_time() + 200000;
	while (!acked && system_time() < end) {
		TRY(rtw_rx_poll_once(sc, want, &acked, &packets));
		if (!acked)
			snooze(1000);
	}
	if (!acked) {
		printf("%s: milestone 4c: no ack for the %s H2C\n", RTW_NAME, what);
		return ETIMEDOUT;
	}
	return 0;
}


static int
rtw_h2c_mac(struct rtw_softc *sc, uint8_t cls, uint8_t func,
	const uint8_t *body, int len, const char *what)
{
	return rtw_h2c_send(sc, H2C_CAT_MAC, cls, func, body, len, what);
}


/* #pragma mark - milestone 4d: assoc CMAC table, firmware rate adaptation */

/* rtw89_tx_ax.c (4d) */
int rtw89_ax_assoc_cmac_tbl(uint8_t *buf, uint8_t macid, uint8_t port,
	int band_2g);
int rtw89_ax_ra(uint8_t *buf, uint8_t macid, int band_2g, uint16_t legacy,
	const uint8_t *ht_rx_mask, int ht_sgi20, int ht_ldpc, int ht_stbc);
#define H2C_CAT_OUTSRC			0x2
#define H2C_CL_OUTSRC_RA		0x1
#define H2C_FUNC_OUTSRC_RA_MACIDCFG	0x0

/*
 * net80211 rate set -> rtw89 supp_rates-style bitmap: 2.4 GHz bit 0-3
 * CCK 1/2/5.5/11, bit 4-11 OFDM 6..54; 5 GHz bit 0-7 OFDM 6..54.
 */
static uint16_t
rtw_legacy_bitmap(const struct ieee80211_rateset *rs, int band_2g)
{
	static const uint8_t cck[4] = { 2, 4, 11, 22 };
	static const uint8_t ofdm[8] = { 12, 18, 24, 36, 48, 72, 96, 108 };
	uint16_t map = 0;
	int i, j;

	for (i = 0; i < rs->rs_nrates; i++) {
		uint8_t r = rs->rs_rates[i] & IEEE80211_RATE_VAL;

		for (j = 0; band_2g && j < 4; j++)
			if (r == cck[j])
				map |= 1 << j;
		for (j = 0; j < 8; j++)
			if (r == ofdm[j])
				map |= 1 << (j + (band_2g ? 4 : 0));
	}
	return map;
}


/*
 * SDIO lock held. RA for MAC ID 0 (rtw89_phy_ra_assoc). HT stays off in
 * net80211 until A-MPDU RX reordering is in, so the mask is legacy only
 * today. Without the ack, data keeps the fixed rate (sc_ra_on 0).
 */
static void
rtw_ra_start(struct rtw_softc *sc)
{
	struct ieee80211_node *ni = sc->sc_ic.ic_bss;
	uint8_t body[16];
	int b2g = !IEEE80211_IS_CHAN_5GHZ(ni->ni_chan);
	int ht = (ni->ni_flags & IEEE80211_NODE_HT) != 0;
	uint16_t legacy = rtw_legacy_bitmap(&ni->ni_rates, b2g);
	int len;

	len = rtw89_ax_ra(body, 0, b2g, legacy, ht ? ni->ni_rxmcs : NULL,
		(ni->ni_htcaps & IEEE80211_HTCAP_SGI20) != 0,
		(ni->ni_htcaps & IEEE80211_HTCAP_LDPC) != 0,
		(ni->ni_htcaps & IEEE80211_HTCAP_RXSTBC_MASK) != 0);
	if (rtw_h2c_send(sc, H2C_CAT_OUTSRC, H2C_CL_OUTSRC_RA,
			H2C_FUNC_OUTSRC_RA_MACIDCFG, body, len, "RA") != 0)
		return;
	sc->sc_ra_on = 1;
	printf("%s: milestone 4d: firmware rate adaptation on (legacy rates "
		"%#x%s)\n", RTW_NAME, (unsigned)legacy, ht ? ", HT" : "");
}

/*
 * SDIO lock held. Port 0 + role + join info + address/BSSID CAM entry 0,
 * the station subset of rtw89_mac_vif_init() / rtw89_core_sta_link_assoc().
 *   create:  at attach (NO_LINK, BSSID zero) - after rtw_tx_setup()
 *   AUTH:    BSSID known: CAM INFO_CHANGE (A1/A2/A3 match, ACKs to us)
 *   RUN:     INFRA: port update, join info, CAM CON_DISCONN with the AID
 *   INIT/SCAN from RUN: NO_LINK again (join info dis_conn)
 */
static int
rtw_join_update(struct rtw_softc *sc, int step, const uint8_t *bssid,
	uint16_t aid, uint16_t bcn_int)
{
	static const uint8_t zero[IEEE80211_ADDR_LEN];
	uint8_t body[128];	/* largest: CMAC table, 68 */
	uint8_t net = step == RTW_JOIN_RUN ? RTW_NET_INFRA : RTW_NET_NO_LINK;
	int error, len;

	if (bssid == NULL)
		bssid = zero;
	sc->sc_io_error = 0;
	if (step == RTW_JOIN_CREATE || step == RTW_JOIN_RUN
		|| step == RTW_JOIN_LEAVE) {
		if (rtw89_ax_port_update_sta(sc->sc_ax, net, bcn_int) != 0
			|| sc->sc_io_error != 0) {
			printf("%s: milestone 4c: port 0 update failed\n", RTW_NAME);
			return EIO;
		}
	}
	if (step == RTW_JOIN_CREATE) {
		len = rtw89_ax_role_maintain(body, RTW_ROLE_CREATE);
		TRY(rtw_h2c_mac(sc, H2C_CL_MAC_MEDIA_RPT,
			H2C_FUNC_MAC_FWROLE_MAINTAIN, body, len, "role maintain"));
	}
	if (step == RTW_JOIN_RUN) {
		/* 4d: rtw89_core_sta_link_assoc() order: assoc CMAC table first */
		len = rtw89_ax_assoc_cmac_tbl(body, 0, 0,
			!IEEE80211_IS_CHAN_5GHZ(sc->sc_ic.ic_bss->ni_chan));
		TRY(rtw_h2c_mac(sc, H2C_CL_MAC_FR_EXCHG, H2C_FUNC_MAC_CCTLINFO_UD,
			body, len, "assoc CMAC table"));
	}
	if (step == RTW_JOIN_LEAVE)
		sc->sc_ra_on = 0;
	if (step != RTW_JOIN_AUTH) {
		len = rtw89_ax_join_info(body, step != RTW_JOIN_RUN, net);
		TRY(rtw_h2c_mac(sc, H2C_CL_MAC_MEDIA_RPT, H2C_FUNC_MAC_JOININFO,
			body, len, "join info"));
	}
	len = rtw89_ax_addr_cam(body, sc->sc_macaddr, bssid, net,
		step == RTW_JOIN_RUN ? aid : 0);
	TRY(rtw_h2c_mac(sc, H2C_CL_MAC_ADDR_CAM_UPDATE, H2C_FUNC_MAC_ADDR_CAM_UPD,
		body, len, "address CAM"));
	printf("%s: milestone 4c: %s (BSSID %s, AID %u)\n", RTW_NAME,
		step == RTW_JOIN_CREATE ? "station role and address CAM set"
		: step == RTW_JOIN_AUTH ? "address CAM has the BSSID, hardware ACKs on"
		: step == RTW_JOIN_RUN ? "joined: port 0 INFRA, join info sent"
		: "left the network: port 0 NO_LINK",
		ether_sprintf((u_int8_t *)bssid), (unsigned)aid);
	if (step == RTW_JOIN_RUN)
		rtw_ra_start(sc);	/* 4d; failure keeps the fixed rate */
	return 0;
}
#undef TRY


/* SDIO lock held */
static void
rtw_rx_filter_open(struct rtw_softc *sc, int open)
{
	const uint32_t bits = B_AX_A_A1_MATCH | B_AX_A_BC | B_AX_A_BCN_CHK_EN;
	uint32_t v;

	if (open == sc->sc_fltr_open)
		return;
	if (open) {
		if (rtw_read(sc, R_AX_RX_FLTR_OPT, 4, &v) != 0)
			return;
		sc->sc_fltr_saved = v;
		rtw_write(sc, R_AX_RX_FLTR_OPT, 4, v & ~bits);
	} else
		rtw_write(sc, R_AX_RX_FLTR_OPT, 4, sc->sc_fltr_saved);
	sc->sc_fltr_open = open;
}


/* SDIO lock held */
static void
rtw_set_chan(struct rtw_softc *sc, struct ieee80211_channel *c)
{
	struct ieee80211com *ic = &sc->sc_ic;
	u_int chan = ieee80211_chan2ieee(ic, c);

	if (chan == 0 || chan > 255 || chan == sc->sc_chan)
		return;
	sc->sc_io_error = 0;
	if (rtw89_ax_set_channel(sc->sc_ax, chan, IEEE80211_IS_CHAN_5GHZ(c))
			!= 0 || sc->sc_io_error != 0) {
		printf("%s: could not switch to channel %u\n", RTW_NAME,
			(unsigned)chan);
		return;
	}
	sc->sc_chan = chan;
}


static void
rtw_scan_to(void *arg)
{
	struct rtw_softc *sc = arg;

	task_add(systq, &sc->sc_scan_task);
}


/*
 * 4b2 stats every 20 s; 4e: also outside scans (called from the RX thread
 * too), plus the WPA2 counters: protected data in/out, EAPOL-Key frames,
 * frames the MAC decrypted or flagged, and net80211's own crypto counts.
 */
static void
rtw_stats_maybe(struct rtw_softc *sc)
{
	const struct ieee80211_stats *st = &sc->sc_ic.ic_stats;

	if (!rtw89_sdio_verbose()
		|| system_time() - sc->sc_stats_time <= 20000000)
		return;
	sc->sc_stats_time = system_time();
	printf("%s: 4b2 stats: RX beacons/probe responses CCK %u OFDM %u "
		"other %u, %d BSSIDs; RX mgmt %u data %u CRC %u dropped %u; TX "
		"mgmt %u (reports %u done, %u failed), data %u, errors %u, "
		"full %u\n", RTW_NAME, (unsigned)sc->sc_rx_bcn_cck,
		(unsigned)sc->sc_rx_bcn_ofdm, (unsigned)sc->sc_rx_bcn_other,
		sc->sc_nseen, (unsigned)sc->sc_rx_mgmt,
		(unsigned)sc->sc_rx_data, (unsigned)sc->sc_rx_crc,
		(unsigned)sc->sc_rx_drop, (unsigned)sc->sc_tx_mgmt,
		(unsigned)sc->sc_tx_rpt_ok, (unsigned)sc->sc_tx_rpt_fail,
		(unsigned)sc->sc_tx_data, (unsigned)sc->sc_tx_err,
		(unsigned)sc->sc_tx_full);
	if (sc->sc_ic.ic_state != IEEE80211_S_RUN && sc->sc_rx_eapol == 0)
		return;
	printf("%s: 4e3 RX while joined: %u beacons of our BSS, %u unicast "
		"data frames to us (all states)\n", RTW_NAME,
		(unsigned)sc->sc_rx_bss_bcn, (unsigned)sc->sc_rx_ucast_me);
	printf("%s: 4e stats: state %d link %d; RX protected data %u (MAC-decrypted %u, "
		"ICV flag %u), EAPOL %u; TX protected data %u, EAPOL %u; net80211 "
		"EAPOL-Key %u (bad MIC %u, replay %u), CCMP errors %u replays %u, "
		"port closed %u\n", RTW_NAME, (int)sc->sc_ic.ic_state,
		(int)sc->sc_ic.ic_if.if_link_state,
		(unsigned)sc->sc_rx_prot, (unsigned)sc->sc_rx_hwdec,
		(unsigned)sc->sc_rx_icv, (unsigned)sc->sc_rx_eapol,
		(unsigned)sc->sc_tx_prot, (unsigned)sc->sc_tx_eapol,
		(unsigned)st->is_rx_eapol_key, (unsigned)st->is_rx_eapol_badmic,
		(unsigned)st->is_rx_eapol_replay, (unsigned)st->is_ccmp_dec_errs,
		(unsigned)st->is_ccmp_replays, (unsigned)st->is_rx_unauth);
}


static void
rtw_scan_task(void *arg)
{
	struct rtw_softc *sc = arg;
	struct ieee80211com *ic = &sc->sc_ic;

	rtw_stats_maybe(sc);
	if (ic->ic_state != IEEE80211_S_SCAN)
		return;
	if (sc->sc_join_now) {
		/* 4e2: see rtw_ioctl() */
		sc->sc_join_now = 0;
		if (rtw89_sdio_verbose())
			printf("%s: 4e2: join request while scanning: choosing from the "
				"networks heard so far (+%u ms)\n", RTW_NAME,
				(unsigned)((system_time() - sc->sc_join_t0) / 1000));
		ieee80211_end_scan(&ic->ic_if);
		return;
	}
	ieee80211_next_scan(&ic->ic_if);
}


static void
rtw_newstate_task(void *arg)
{
	struct rtw_softc *sc = arg;
	struct ieee80211com *ic = &sc->sc_ic;
	struct ifnet *ifp = &ic->ic_if;
	enum ieee80211_state nstate = sc->sc_ns_state;
	enum ieee80211_state ostate = ic->ic_state;
	int arg2 = sc->sc_ns_arg;

	if (nstate != IEEE80211_S_SCAN)
		timeout_del(&sc->sc_scan_to);

	switch (nstate) {
	case IEEE80211_S_INIT:
		rw_enter_write(&sc->sc_sdmmc.sc_lock);
		if (sc->sc_joined) {
			(void)rtw_join_update(sc, RTW_JOIN_LEAVE, NULL, 0, 0);
			sc->sc_joined = 0;
		}
		rtw_rx_filter_open(sc, 0);
		rw_exit(&sc->sc_sdmmc.sc_lock);
		break;
	case IEEE80211_S_SCAN:
		if (ostate != IEEE80211_S_SCAN)
			sc->sc_scans++;
		rw_enter_write(&sc->sc_sdmmc.sc_lock);
		if (sc->sc_joined) {
			(void)rtw_join_update(sc, RTW_JOIN_LEAVE, NULL, 0, 0);
			sc->sc_joined = 0;
		}
		rtw_rx_filter_open(sc, 1);
		rtw_set_chan(sc, ic->ic_bss->ni_chan);
		rw_exit(&sc->sc_sdmmc.sc_lock);
		timeout_add_msec(&sc->sc_scan_to, RTW_SCAN_DWELL_MS);
		break;
	case IEEE80211_S_AUTH:
	case IEEE80211_S_ASSOC:
	case IEEE80211_S_RUN:
		/*
		 * 4c: AUTH puts the BSSID into address CAM entry 0, so the
		 * hardware matches A1 and ACKs frames to us; RUN makes port 0
		 * INFRA, sends the join info and the AID, then closes the
		 * receive filter again (A1 match + BSSID fit).
		 */
		rw_enter_write(&sc->sc_sdmmc.sc_lock);
		rtw_set_chan(sc, ic->ic_bss->ni_chan);
		if (sc->sc_tx_ready && nstate == IEEE80211_S_AUTH
			&& ostate != IEEE80211_S_AUTH)
			(void)rtw_join_update(sc, RTW_JOIN_AUTH,
				ic->ic_bss->ni_bssid, 0, 0);
		if (sc->sc_tx_ready && nstate == IEEE80211_S_RUN
			&& rtw_join_update(sc, RTW_JOIN_RUN, ic->ic_bss->ni_bssid,
				IEEE80211_AID(ic->ic_bss->ni_associd),
				ic->ic_bss->ni_intval) == 0) {
			uint32_t fltr = 0;

			sc->sc_joined = 1;
			/*
			 * 4e3: keep the RX filter open (as while scanning). 12-11t:
			 * with the scan-time checks restored at RUN (A1 match,
			 * broadcast check, beacon BSSID check, rtw89's station
			 * value) the MAC passed almost nothing: own-BSS beacons
			 * stopped (+15 in 20 s instead of ~10/s) and the AP's
			 * EAPOL 3/4 never came up; they arrived only once the
			 * scan reopened the filter. net80211 filters in software;
			 * hardware ACKs come from the address CAM, not this
			 * register. Cost: every frame on the channel crosses SDIO.
			 *
			 * FOLLOW-UP (after 0.7.1): restore the station filter
			 * (sc_fltr_saved) here once our address/BSSID CAM entry
			 * matches rtw89's (rtw89_cam_fill_addr_cam_info() and
			 * rtw89_cam_fill_bssid_cam_info(): BSSID CAM index, port,
			 * band, SMA/TMA hit bits) and own-BSS beacons plus unicast
			 * EAPOL are seen with the checks on. See FINDINGS.md.
			 */
			rtw_rx_filter_open(sc, 1);
			(void)rtw_read(sc, R_AX_RX_FLTR_OPT, 4, &fltr);
			if (rtw89_sdio_verbose())
				printf("%s: 4e3: RX filter left open in RUN (now %#x, the "
					"station value would be %#x)\n", RTW_NAME,
					(unsigned)fltr, (unsigned)sc->sc_fltr_saved);
		}
		rw_exit(&sc->sc_sdmmc.sc_lock);
		if (sc->sc_state_logged++ < 24) {
			printf("%s: milestone 4b: %s \"%.*s\" (%s, channel %u, "
				"%u management + %u data frames sent, +%u ms since the "
				"join request)\n", RTW_NAME,
				nstate == IEEE80211_S_AUTH ? "authenticating with"
				: nstate == IEEE80211_S_ASSOC ? "associating with"
				: "joined", ic->ic_bss->ni_esslen, ic->ic_bss->ni_essid,
				ether_sprintf(ic->ic_bss->ni_bssid),
				(unsigned)sc->sc_chan, sc->sc_tx_mgmt, sc->sc_tx_data,
				(unsigned)((system_time() - sc->sc_join_t0) / 1000));
		}
		break;
	default:
		break;
	}
	sc->sc_newstate(ic, nstate, arg2);
}


/* net80211 may call this with interrupts off: defer the radio work */
static int
rtw_newstate(struct ieee80211com *ic, enum ieee80211_state nstate, int arg)
{
	struct rtw_softc *sc = ic->ic_softc;
	struct ieee80211_node *ni = ic->ic_bss;

	/*
	 * Join gate (4b2): never authenticate unless a network was chosen
	 * through the SSID ioctl (net_server / wpa_supplicant, i.e. the user)
	 * and this BSS carries exactly that SSID. net80211 only gets here
	 * with ic_des_essid set, but the driver does not rely on that alone.
	 */
	if (nstate == IEEE80211_S_AUTH && (!sc->sc_join_req
			|| ic->ic_des_esslen == 0 || ni == NULL
			|| ni->ni_esslen != ic->ic_des_esslen
			|| memcmp(ni->ni_essid, ic->ic_des_essid, ic->ic_des_esslen)
				!= 0)) {
		if (sc->sc_join_refused++ < 8) {
			printf("%s: join gate: refusing to authenticate with \"%.*s\" "
				"(no network chosen by the user)\n", RTW_NAME,
				ni != NULL ? ni->ni_esslen : 0,
				ni != NULL ? (const char *)ni->ni_essid : "");
		}
		nstate = IEEE80211_S_SCAN;
		arg = -1;
	}

	sc->sc_ns_state = nstate;
	sc->sc_ns_arg = arg;
	task_add(systq, &sc->sc_newstate_task);
	return 0;
}


/*
 * 4b: the sending happens in rtw_tx_task(). 4e4: but data frames are
 * encapsulated and encrypted here, when net80211 queues them, as OpenBSD
 * drivers do in their start routine. net80211 queues EAPOL 4/4 and only
 * then installs the PTK and sets IEEE80211_NODE_TXPROT
 * (ieee80211_recv_4way_msg3()); encapsulating later in the task (12-11u)
 * sent 4/4 encrypted with the new PTK, so the AP never accepted it,
 * kept repeating 3/4 and never installed our key.
 */
static void
rtw_start(struct ifnet *ifp)
{
	struct rtw_softc *sc = ifp->if_softc;
	struct ieee80211com *ic = &sc->sc_ic;
	struct ieee80211_node *ni;
	struct ieee80211_frame *wh;
	struct ieee80211_key *k;
	struct mbuf *m;

	if ((ifp->if_flags & IFF_RUNNING) == 0)
		return;
	while (ic->ic_state == IEEE80211_S_RUN) {
		IFQ_DEQUEUE(&ifp->if_snd, m);
		if (m == NULL)
			break;
#if NBPFILTER > 0
		if (ifp->if_bpf != NULL)
			bpf_mtap(ifp->if_bpf, m, BPF_DIRECTION_OUT);
#endif
		ni = NULL;
		if ((m = ieee80211_encap(ifp, m, &ni)) == NULL) {
			sc->sc_tx_err++;
			continue;
		}
		wh = mtod(m, struct ieee80211_frame *);
		if ((wh->i_fc[1] & IEEE80211_FC1_PROTECTED) != 0) {
			sc->sc_tx_prot++;
			k = ieee80211_get_txkey(ic, wh, ni);
			if ((m = ieee80211_encrypt(ic, m, k)) == NULL) {
				sc->sc_tx_err++;
				if (ni != NULL)
					ieee80211_release_node(ic, ni);
				continue;
			}
		}
		m->m_pkthdr.ph_cookie = ni;
		if (mq_full(&sc->sc_txq)) {
			sc->sc_tx_full++;
			m_freem(m);
			if (ni != NULL)
				ieee80211_release_node(ic, ni);
			continue;
		}
		mq_enqueue(&sc->sc_txq, m);
	}
	task_add(systq, &sc->sc_tx_task);
}


/* 4e4: drop frames rtw_start() queued but the task has not sent */
static void
rtw_txq_purge(struct rtw_softc *sc)
{
	struct mbuf *m;

	while ((m = mq_dequeue(&sc->sc_txq)) != NULL) {
		struct ieee80211_node *ni = m->m_pkthdr.ph_cookie;

		m_freem(m);
		if (ni != NULL)
			ieee80211_release_node(&sc->sc_ic, ni);
	}
}


static void
rtw_init(struct ifnet *ifp)
{
	struct rtw_softc *sc = ifp->if_softc;

	ifp->if_flags |= IFF_RUNNING;
	printf("%s: interface up, scanning 2.4 + 5 GHz (milestone 4b: active "
		"scan, open and WPA2 join with software crypto)\n", RTW_NAME);
	ieee80211_begin_scan(ifp);
	(void)sc;
}


static void
rtw_stop(struct ifnet *ifp)
{
	struct rtw_softc *sc = ifp->if_softc;

	ifp->if_flags &= ~IFF_RUNNING;
	timeout_del(&sc->sc_scan_to);
	ieee80211_new_state(&sc->sc_ic, IEEE80211_S_INIT, -1);
	rtw_txq_purge(sc);
}


/*
 * 4b2: say who chose a network. The SSID and WPA settings only arrive by
 * ioctl (net_server's join -> wpa_supplicant -> IEEE80211_IOC_HAIKU_JOIN);
 * log the SSID (never a key) and the calling team, so an unexpected join
 * can be traced to the program that asked for it.
 */
static void
rtw_log_join_ioctl(struct ifnet *ifp, u_long cmd, int error)
{
	struct rtw_softc *sc = ifp->if_softc;
	struct ieee80211com *ic = &sc->sc_ic;
	thread_info ti;
	team_info tm;
	const char *who = "?";

	if (get_thread_info(find_thread(NULL), &ti) == B_OK
		&& get_team_info(ti.team, &tm) == B_OK)
		who = tm.args;
	if (cmd == SIOCS80211NWID) {
		sc->sc_join_req = ic->ic_des_esslen > 0;
		sc->sc_join_t0 = system_time();
		printf("%s: join request: SSID %s\"%.*s\" (by %.64s, ioctl result "
			"%d; ENETRESET is normal)\n",
			RTW_NAME, ic->ic_des_esslen > 0 ? "" : "cleared ",
			ic->ic_des_esslen, (const char *)ic->ic_des_essid, who, error);
	} else {
		printf("%s: join request: WPA %s (by %.64s, error %d)\n", RTW_NAME,
			(ic->ic_flags & IEEE80211_F_RSNON) != 0 ? "on" : "off", who,
			error);
	}
}


static int
rtw_ioctl(struct ifnet *ifp, u_long cmd, caddr_t data)
{
	int error = 0;

	switch (cmd) {
	case SIOCSIFADDR:
		ifp->if_flags |= IFF_UP;
		/* FALLTHROUGH */
	case SIOCSIFFLAGS:
		if (ifp->if_flags & IFF_UP) {
			if (!(ifp->if_flags & IFF_RUNNING))
				rtw_init(ifp);
		} else {
			if (ifp->if_flags & IFF_RUNNING)
				rtw_stop(ifp);
		}
		break;
	case SIOCADDMULTI:
	case SIOCDELMULTI:
		break;
	default:
		error = ieee80211_ioctl(ifp, cmd, data);
		if (cmd == SIOCS80211NWID || cmd == SIOCS80211WPAPARMS)
			rtw_log_join_ioctl(ifp, cmd, error);
	}
	if (error == ENETRESET) {
		struct rtw_softc *sc = ifp->if_softc;

		if ((ifp->if_flags & (IFF_UP | IFF_RUNNING))
				!= (IFF_UP | IFF_RUNNING)) {
			/* nothing to restart */
		} else if (sc->sc_ic.ic_state == IEEE80211_S_SCAN
			&& (cmd == SIOCS80211NWID || cmd == SIOCS80211WPAPSK
				|| cmd == SIOCS80211WPAPARMS)) {
			/*
			 * 4e2: a join request while scanning. A restart (stop + init)
			 * frees every node net80211 has heard and starts a new pass
			 * over 38 channels; wpa_supplicant's HAIKU_JOIN gives up after
			 * 15 s, which the 12-11r join hit right after ASSOC -> RUN,
			 * before the 4-way handshake could finish. Keep scanning
			 * instead and end the pass at the next dwell tick (after the
			 * SSID, PSK and WPA ioctls of one request), so net80211
			 * chooses from what it has already heard; with no match it
			 * just scans on. Joined or authenticating: restart as before.
			 */
			sc->sc_join_now = 1;
		} else {
			rtw_stop(ifp);
			rtw_init(ifp);
		}
		error = 0;
	}
	return error;
}


static int
rtw_media_change(struct ifnet *ifp)
{
	int error = ieee80211_media_change(ifp);
	return error == ENETRESET ? 0 : error;
}


static int
rtw_net_attach(struct rtw_softc *sc)
{
	struct ieee80211com *ic = &sc->sc_ic;
	struct ifnet *ifp = &ic->ic_if;
	unsigned i;
	int chan;

	sc->sc_rxq = malloc(sizeof(*sc->sc_rxq) * RTW_RXQ_LEN, M_DEVBUF,
		M_WAITOK | M_ZERO);
	if (sc->sc_rxq == NULL)
		return ENOMEM;
	mtx_init(&sc->sc_rxq_mtx, IPL_NET);
	task_set(&sc->sc_rx_task, rtw_rx_task, sc);
	task_set(&sc->sc_newstate_task, rtw_newstate_task, sc);
	task_set(&sc->sc_scan_task, rtw_scan_task, sc);
	task_set(&sc->sc_tx_task, rtw_tx_task, sc);
	mq_init(&sc->sc_txq, 128, IPL_NET);
	timeout_set(&sc->sc_scan_to, rtw_scan_to, sc);
	sc->sc_chan = 6;		/* where milestone 3c left the radio */

	ic->ic_softc = sc;
	ic->ic_phytype = IEEE80211_T_OFDM;
	ic->ic_opmode = IEEE80211_M_STA;
	ic->ic_state = IEEE80211_S_INIT;
	ic->ic_caps = IEEE80211_C_WEP | IEEE80211_C_RSN;
	ic->ic_sup_rates[IEEE80211_MODE_11B] = ieee80211_std_rateset_11b;
	ic->ic_sup_rates[IEEE80211_MODE_11G] = ieee80211_std_rateset_11g;
	ic->ic_sup_rates[IEEE80211_MODE_11A] = ieee80211_std_rateset_11a;
	for (chan = 1; chan <= 13; chan++) {
		ic->ic_channels[chan].ic_freq =
			ieee80211_ieee2mhz(chan, IEEE80211_CHAN_2GHZ);
		ic->ic_channels[chan].ic_flags = IEEE80211_CHAN_CCK
			| IEEE80211_CHAN_OFDM | IEEE80211_CHAN_DYN
			| IEEE80211_CHAN_2GHZ;
	}
	for (i = 0; i < nitems(rtw_5ghz_channels); i++) {
		chan = rtw_5ghz_channels[i];
		ic->ic_channels[chan].ic_freq =
			ieee80211_ieee2mhz(chan, IEEE80211_CHAN_5GHZ);
		ic->ic_channels[chan].ic_flags = IEEE80211_CHAN_A;
		/* DFS channels: listen only */
		if (chan >= 52 && chan <= 144)
			ic->ic_channels[chan].ic_flags |= IEEE80211_CHAN_PASSIVE;
	}
	ic->ic_ibss_chan = &ic->ic_channels[1];
	IEEE80211_ADDR_COPY(ic->ic_myaddr, sc->sc_macaddr);

	ifp->if_softc = sc;
	ifp->if_flags = IFF_BROADCAST | IFF_SIMPLEX | IFF_MULTICAST;
	ifp->if_ioctl = rtw_ioctl;
	ifp->if_start = rtw_start;
	strlcpy(ifp->if_xname, RTW_NAME, IFNAMSIZ);

	if_alloc_inplace(ifp, IFT_ETHER);
	if_attach(ifp);
	ieee80211_ifattach(ifp);
	sc->sc_newstate = ic->ic_newstate;
	ic->ic_newstate = rtw_newstate;
	IEEE80211_ADDR_COPY(IF_LLADDR(ifp), ic->ic_myaddr);
	IEEE80211_ADDR_COPY(ic->ic_ac.ac_enaddr, ic->ic_myaddr);
	ieee80211_media_init(ifp, rtw_media_change, ieee80211_media_status);
	sc->sc_net_attached = 1;

	sc->sc_rx_thread = spawn_kernel_thread(rtw_rx_thread, "rtw89 rx",
		B_REAL_TIME_DISPLAY_PRIORITY, sc);
	if (sc->sc_rx_thread < 0) {
		printf("%s: could not start the RX thread\n", RTW_NAME);
		return ENOMEM;
	}
	resume_thread(sc->sc_rx_thread);
	printf("%s: milestone 4b: interface attached (MAC %02x:%02x:%02x:%02x:"
		"%02x:%02x), RX by polling, %u channels (13 at 2.4 GHz, %u at "
		"5 GHz), TX %s\n", RTW_NAME, sc->sc_macaddr[0],
		sc->sc_macaddr[1], sc->sc_macaddr[2], sc->sc_macaddr[3],
		sc->sc_macaddr[4], sc->sc_macaddr[5],
		13 + (unsigned)nitems(rtw_5ghz_channels),
		(unsigned)nitems(rtw_5ghz_channels),
		sc->sc_tx_ready ? "on (B0MG + ACH0, fixed lowest rate)" : "OFF");
	return 0;
}


static void
rtw_net_detach(struct rtw_softc *sc)
{
	struct ifnet *ifp = &sc->sc_ic.ic_if;
	unsigned i;

	if (sc->sc_rx_thread >= 0) {
		status_t ret;
		sc->sc_rx_quit = 1;
		wait_for_thread(sc->sc_rx_thread, &ret);
		sc->sc_rx_thread = -1;
	}
	timeout_del(&sc->sc_scan_to);
	task_del(systq, &sc->sc_scan_task);
	task_del(systq, &sc->sc_newstate_task);
	task_del(systq, &sc->sc_rx_task);
	task_del(systq, &sc->sc_tx_task);
	if (sc->sc_net_attached) {
		ieee80211_ifdetach(ifp);
		if_detach(ifp);
		sc->sc_net_attached = 0;
	}
	if (sc->sc_rxq != NULL) {
		for (i = 0; i < RTW_RXQ_LEN; i++)
			m_freem(sc->sc_rxq[i].m);
		free(sc->sc_rxq, M_DEVBUF, sizeof(*sc->sc_rxq) * RTW_RXQ_LEN);
		sc->sc_rxq = NULL;
	}
	printf("%s: detached (%u scans; RX %u management, %u data, %u probe "
		"responses to us, %u CRC errors, %u drops; TX %u management, %u "
		"data, %u errors, %u channel-full)\n", RTW_NAME, sc->sc_scans,
		sc->sc_rx_mgmt, sc->sc_rx_data, sc->sc_rx_presp_me, sc->sc_rx_crc,
		sc->sc_rx_drop, sc->sc_tx_mgmt, sc->sc_tx_data, sc->sc_tx_err,
		sc->sc_tx_full);
}


static int
rtw_sdio_probe(device_t dev)
{
	struct haiku_sdio_device *hdev = haiku_sdio_get_device(dev);

	if (hdev == NULL || hdev->vendor != RTW_VENDOR_REALTEK
		|| (hdev->device != RTW_DEVICE_8852BS
			&& hdev->device != RTW_DEVICE_8852BSA)
		|| hdev->function != 1)
		return ENXIO;

	printf("%s: found Realtek RTL8852BS SDIO %04x:%04x function %u "
		"(%u functions)\n", RTW_NAME, hdev->vendor, hdev->device,
		hdev->function, hdev->function_count);
	return BUS_PROBE_DEFAULT;
}


static void
rtw_free(struct rtw_softc *sc)
{
	free(sc->sc_phy_map, M_DEVBUF, RTW_EFUSE_PHY_SIZE);
	free(sc->sc_log_map, M_DEVBUF, RTW_EFUSE_LOG_SIZE);
	free(sc->sc_fw, M_DEVBUF, sc->sc_fw_size);
	free(sc->sc_txbuf, M_DEVBUF, RTW_TXBUF_SIZE);
	free(sc->sc_rxbuf, M_DEVBUF, RTW_RXBUF_SIZE);
	sc->sc_rxbuf = NULL;
	free(sc->sc_ax, M_DEVBUF, sc->sc_ax_size);
	sc->sc_ax = NULL;
	sc->sc_phy_map = sc->sc_log_map = NULL;
	sc->sc_fw = NULL;
	sc->sc_txbuf = NULL;
	sc->sc_cmd53_regs = 0;
}


static int
rtw_sdio_attach(device_t dev)
{
	struct rtw_softc *sc = device_get_softc(dev);
	struct haiku_sdio_device *hdev = haiku_sdio_get_device(dev);
	sdio_card_info info;
	int error, radio_ok = 0;

	sc->sc_dev = dev;
	sc->sc_rx_thread = -1;
	rtw_verbose_load();

	if (sdmmc_haiku_attach(&sc->sc_sdmmc, hdev) != 0) {
		printf("%s: cannot set up the SDIO card\n", RTW_NAME);
		return ENXIO;
	}
	if (sc->sc_sdmmc.sc_function_count < 1) {
		printf("%s: card has no I/O function\n", RTW_NAME);
		goto fail;
	}
	sc->sc_sf = &sc->sc_sdmmc.sc_functions[1];

	memset(&info, 0, sizeof(info));
	info.size = sizeof(info);
	if (SDIO_OPS(sc)->get_card_info(SDIO_COOKIE(sc), &info) == B_OK) {
		printf("%s: bus %u-bit, %u kHz%s, card \"%s\"\n", RTW_NAME,
			info.bus_width, (unsigned)info.clock_khz,
			info.high_speed ? ", high speed" : "", info.product);
	}

	sc->sc_phy_map = malloc(RTW_EFUSE_PHY_SIZE, M_DEVBUF, M_WAITOK | M_ZERO);
	sc->sc_log_map = malloc(RTW_EFUSE_LOG_SIZE, M_DEVBUF, M_WAITOK | M_ZERO);
	sc->sc_txbuf = malloc(RTW_TXBUF_SIZE, M_DEVBUF, M_WAITOK | M_ZERO);
	sc->sc_rxbuf = malloc(RTW_RXBUF_SIZE, M_DEVBUF, M_WAITOK | M_ZERO);
	if (sc->sc_phy_map == NULL || sc->sc_log_map == NULL
		|| sc->sc_txbuf == NULL || sc->sc_rxbuf == NULL)
		goto fail;

	rw_enter_write(&sc->sc_sdmmc.sc_lock);
	sdmmc_io_set_blocklen(sc->sc_sf, RTW_BLOCK_SIZE);
	error = sdmmc_io_function_enable(sc->sc_sf);
	if (error != 0)
		printf("%s: could not enable function 1\n", RTW_NAME);
	if (error == 0)
		error = rtw_chip_info(sc);
	if (error == 0)
		error = rtw_pwr_on(sc);
	if (error == 0)
		error = rtw_efuse_read(sc);
	rw_exit(&sc->sc_sdmmc.sc_lock);
	if (error != 0)
		goto fail;

	if (rtw_fw_select(sc) != 0)
		goto fail;

	printf("%s: milestone 1 done (chip, power, e-fuse, firmware file)\n",
		RTW_NAME);

	/* milestone 2: CMD53, MAC pre-init, firmware download, FW_INIT_RDY */
	rw_enter_write(&sc->sc_sdmmc.sc_lock);
	error = rtw_milestone2(sc);
	if (error == 0) {
		/* 3a and 3b are probes: report, never fail M2 because of them */
		if (rtw_c2h_probe(sc, 0, "3a") != 0)
			printf("%s: milestone 3a failed\n", RTW_NAME);
		if (rtw_milestone3b(sc) == 0) {
			if (rtw_c2h_probe(sc, 1, "3b C2H") != 0)
				printf("%s: C2H after the MAC init failed\n", RTW_NAME);
			if (rtw_milestone3c(sc) == 0) {
				if (rtw_c2h_probe(sc, 2, "3c C2H") != 0)
					printf("%s: C2H after the BB/RF init failed\n",
						RTW_NAME);
				else
					radio_ok = 1;
			}
		}
	}
	if (radio_ok) {
		/* 4b: a failure here leaves a receive-only interface (4a) */
		(void)rtw_tx_setup(sc);
		/* 4c: a failure here leaves 4b (TX, but no hardware ACKs) */
		sc->sc_h2c_seq = 4;
		if (sc->sc_tx_ready)
			(void)rtw_join_update(sc, RTW_JOIN_CREATE, NULL, 0, 0);
		rw_exit(&sc->sc_sdmmc.sc_lock);
		if (rtw_net_attach(sc) == 0)
			return 0;
		printf("%s: milestone 4a: net80211 attach failed\n", RTW_NAME);
		rtw_net_detach(sc);
		rw_enter_write(&sc->sc_sdmmc.sc_lock);
		error = ENXIO;
	}
	if (sc->sc_cmd53_regs) {
		/*
		 * Milestone 3 (net80211 attach, scan, join, WPA) is not written
		 * yet: stop the WCPU again (also after a failed download) and
		 * leave the chip quiet.
		 */
		rtw_disable_cpu(sc);
	}
	rw_exit(&sc->sc_sdmmc.sc_lock);
	if (error != 0)
		printf("%s: milestone 2 failed (error %d); no network interface\n",
			RTW_NAME, error);
	else
		printf("%s: firmware stopped again; no network interface until "
			"milestone 3\n", RTW_NAME);

fail:
	rtw_free(sc);
	sdmmc_haiku_detach(&sc->sc_sdmmc);
	return ENXIO;
}


static int
rtw_sdio_detach(device_t dev)
{
	struct rtw_softc *sc = device_get_softc(dev);
	struct ifnet *ifp = &sc->sc_ic.ic_if;

	rtw_net_detach(sc);
	rw_enter_write(&sc->sc_sdmmc.sc_lock);
	rtw_disable_cpu(sc);
	rw_exit(&sc->sc_sdmmc.sc_lock);
	rtw_free(sc);
	sdmmc_haiku_detach(&sc->sc_sdmmc);
	return 0;
}


static device_method_t rtw_sdio_methods[] = {
	DEVMETHOD(device_probe,		rtw_sdio_probe),
	DEVMETHOD(device_attach,	rtw_sdio_attach),
	DEVMETHOD(device_detach,	rtw_sdio_detach),
	DEVMETHOD_END
};

static driver_t rtw_sdio_driver = {
	"rtw89",
	rtw_sdio_methods,
	sizeof(struct rtw_softc)
};

DRIVER_MODULE(rtw89, sdio, rtw_sdio_driver, NULL, NULL);
