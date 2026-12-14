# rtw89: third-party code

| File | Licence | Origin |
|---|---|---|
| `if_rtw89_sdio.c` | GPL-2.0 | Beacon port: register sequences and constants from Realtek's rtl8852bs vendor driver (GPL-2.0) and Linux rtw89 (GPL-2.0 OR BSD-3-Clause); functions named in its header comment; the net80211 glue (newstate/scan tasks, `rtw_start()` encapsulating at queue time, the join-while-scanning shortcut) follows the structure of OpenBSD wireless drivers (ISC), no code copied; Beacon changes are GPL-2.0 too |
| `rtw89_mac_ax.c`, `rtw89_reg_ax.h`, `rtw89_compat.h` | GPL-2.0 OR BSD-3-Clause (rtw89 code and defines, Realtek 2019-2020; the SDIO DLE/HFC numbers come from the GPL-2.0 vendor driver, so treat `rtw89_mac_ax.c` as GPL-2.0) | Linux rtw89 mac.c / reg.h / mac.h / core.h / rtw8852b.c, function bodies unchanged; compat shim and SDIO DLE/HFC function by Beacon |
| `rtw89_phy_ax.c`, `rtw89_reg_phy.h`, `rtw89_core_ax.h` | GPL-2.0 OR BSD-3-Clause (Realtek 2019-2024) | Linux rtw89 rtw8852b_table.c (BB, BB gain, radio A/B, NCTL, TX power tracking tables), rtw8852b_rfk.c + rtw8852b_rfk_table.c (RF calibration, whole files), phy.c, mac.c, chan.c, util.c, coex.h, rtw8852b.c, rtw8852b_common.c; `rtw89_core_ax.h` = core.h/fw.h types (generated, verbatim); tables and function bodies unchanged, Beacon glue `rtw89_ax_phy_init()` at the end; 4f: phy.c TX power by rate / offset / limit / RU limit (`rtw89_phy_set_txpwr_*_ax` and helpers, 6 GHz dropped, limit readers without DA/SAR/TPE, which are unset here as in rtw89 without them), rtw8852b_common.c `rtw8852bx_set_tx_shape` + `rtw8852bx_bb_set_tx_shape_dfir`, glue `rtw89_ax_set_txpwr()` = `__rtw8852bx_set_txpwr` with a zero path offset; `rtw89_reg_phy.h` generated verbatim from reg.h / mac.h / core.h / fw.h / phy.h / rtw8852b_common.h |
| `rtw89_txpwr_tbl_ax.c`, `rtw89_txpwr_ax.h` | GPL-2.0 OR BSD-3-Clause (Realtek 2019-2020) | Linux rtw89 (torvalds b3b75d4f) rtw8852b_table.c (`rtw89_8852b_txpwr_byrate`, `rtw89_8852b_txpwr_lmt_2g/5g`, `rtw89_8852b_txpwr_lmt_ru_2g/5g`, verbatim; the by-rate table made non-static); header = core.h / phy.h / reg.h TX power types and registers, verbatim |
| `rtw89_tx_ax.c` | GPL-2.0 OR BSD-3-Clause (Realtek 2019-2020) | Linux rtw89 core.h (TX descriptor and coex GNT types), txrx.h (`RTW89_TXWD_*`), core.c (`rtw89_build_txwd_*`, `rtw89_core_fill_txdesc`), mac.c (`rtw89_mac_write_lte`, `rtw89_mac_cfg_gnt`, `rtw89_mac_cfg_ctrl_path`), fw.h (`SET_CTRL_INFO_*`, `SET_CMC_TBL_*`), fw.c (`__rtw89_fw_h2c_set_tx_path`), reg.h; bodies unchanged; Beacon glue at the end (`rtw89_ax_fill_txdesc`, `rtw89_ax_wl_only_ant`, `rtw89_ax_default_cmac_tbl` = the body of `rtw89_fw_h2c_default_cmac_tbl`; 4d: fw.h `SET_CMC_TBL_*` used by `rtw89_fw_h2c_assoc_cmac_tbl` and `struct rtw89_h2c_ra` / `RTW89_H2C_RA_*`, core.h `rtw89_ra_mode`, phy.h `RA_MASK_*`; `rtw89_ax_assoc_cmac_tbl` = the body of `rtw89_fw_h2c_assoc_cmac_tbl` (no HE), `rtw89_ax_ra` = the mask logic of phy.c `rtw89_phy_ra_sta_update` (20 MHz, no HE/VHT, no RSSI trim) + the AX body of `rtw89_fw_h2c_ra`) |
| `rtw89_join_ax.c` | GPL-2.0 OR BSD-3-Clause (Realtek 2019-2020) | Linux rtw89 (torvalds b3b75d4f) core.h (`rtw89_net_type`, `wifi_role`, `upd_mode`, `self_role`, `msk_sO_el`), mac.h (CAM entry sizes), cam.h (`rtw89_h2c_addr_cam_v0`, `ADDR_CAM_*`), cam.c (`rtw89_cam_addr_hash`; `rtw89_cam_fill_addr_cam_info` + `rtw89_cam_fill_bssid_cam_info` for addrcam_ver 0), fw.h/fw.c (`rtw89_fw_h2c_role_maintain`, `rtw89_fw_h2c_join_info` AX bodies), mac.c (`rtw89_mac_port_update` station subset), reg.h (port 0 bits); Beacon glue: flat parameters for one station (MAC ID 0, port 0, band 0, CAM 0) |
| `glue.c`, `rtw_sdmmc_io.c`, `Jamfile` | MIT | Beacon (as aic8800) |
| `../broadcomfullmac/dev/sdmmc/sdmmc_io_haiku.c` (built in via `rtw_sdmmc_io.c`) | MIT | Beacon SDIO shim |

Copyright holder of the copied code: Realtek Corporation (2019-2020).

## Sources

Realtek vendor driver, as kept by Armbian: github.com/armbian/wifi-rtl8852bs,
commit `c895ffa95355bbe38b5be00ff59314eb1fc69100` (2026-11-04, "Fix build on
Linux 7.4"), driver v1.19.x, licence GPL-2.0 (`LICENSE`). Files used:

```
4b8760b0a52555842d250812c19696b02ab4881cf74222ac6aef71f98e1f6fde  phl/hal_g6/mac/mac_ax/_sdio.c
f5d7e466b00de9b7bece7a0bb390432f8fb00ab91ff6a82cc1d17b8dd7c4b40b  phl/hal_g6/mac/mac_ax/mac_8852b/_sdio_8852b.c
6b5165773e399567fbb9bf32a2030b3909c1d0cea1e8b04642107b71ef08b4ca  phl/hal_g6/mac/mac_ax/mac_8852b/pwr_seq_func_8852b.c
3302acfd88613c438c58b04a4075d102dbeb8abe2b3b9f650b86ce16f020a34a  phl/hal_g6/mac/mac_ax.c
08af1feba2d2e920f77cb911875d11125420739d2c5d55beccee974ba99dd1d4  phl/hal_g6/mac/mac_ax/efuse.c
35eb343a25d473ab271599be43c159851dced7fd85db2df13a1b9d534dc0a801  phl/hal_g6/mac/hci_reg_ax.h
b30e3826578e7d83391b519bd29857a7dc3ada2c30a632c869eb012eb6e664ea  phl/hal_g6/mac/mac_ax/dle.c
71eab24a24855ae6adcfc7a905b70d63fcb54f43cfdb5571eed4e994bdf5f31f  phl/hal_g6/mac/mac_ax/hci_fc.c
b3f44e133f2cee93b32ef939f87abafcb420be9cbbb6ea3f407408a850822078  phl/hal_g6/mac/mac_ax/fwdl.c
97d36df5e03b338e61b5469736496a6a9176c7f4781217c860da9d36d2d8638f  phl/hal_g6/mac/mac_ax/init.c
11c0615d8e037dc289a4b30a08939377e94ec2f5a18a7ffc495487136e14eb14  phl/hal_g6/mac/mac_ax/fwcmd.c
b1b6b72afdf397fb5d4cb93e915c3bbb6af480e81207d7cab538ed22a846ffa3  phl/hal_g6/mac/mac_ax/mac_8852b/trx_desc_8852b.c
e4b379001c8098b95da31f6d41f74130b99e7a497c3f6fe6a559b2bd002e2fc6  phl/hal_g6/hal_api_mac.c
b60fa15beacdb894cf5002df53e0114cfe1069b009031bf4949bf1f3c5cba82c  phl/hal_g6/hal_headers_le.h
20ff303443281ff116ec415e550d4b8a3a27252c33f4b29fbf83e2bb70110464  phl/hal_g6/mac/mac_ax/_sdio.h
```

Linux rtw89 (`drivers/net/wireless/realtek/rtw89`), torvalds/linux master
`b3b75d4f18c4fe2f2be3cb718095483d46330808` (7.4-rc6), licence
GPL-2.0 OR BSD-3-Clause. Files used:

```
1cd4146af524cfa97c46a7298cf80c43029bde91995b76618b3a1d3c6c509ffd  efuse.c
7d72e2a57ee32fc6238159e0d9c44b82bb17e12796babd8d8395ce86bcf0e244  mac.c
d6783058b3ecc545120f9f3271a92b38bc90274720c2b7bf776121cb3f5781ae  reg.h
8711b908e202fd1093eb8ebb7cc365c8805389e66bf234bdfdd625458b8d435c  fw.h
79ae51a68a2381afb8fef234c62f0435f2220ad2db849920cfe1e497b3d2a14a  rtw8852b.c
a4f312be84dc514bbe14e1f5d71d2636e5545455ce9543349807058168d3b0d7  fw.c
289a65bb1d9fcd15ef841cf331b8c1e7e3f7a43a0c1e2fd8f41020f50243a72a  core.c
5ea42ea3f645f88e414aa59c0a10fd81e6241e43f74cfdd94f3e786010ad10ad  core.h
c0b58ec83f4b4b8ca0eb0429d92e6da850c69d2b3968da0952c7180a05b9ee8b  txrx.h
c9578eab79cddef3f5ee1ee1144b3dddc68c490bb79429a51fca75126772f3fd  mac.h
d0d6e7749cc74cde1c445038f5f31ea28a38e09ff6de56b74bbf4ab4fa859234  phy.c
f36d8948293d1cd892948a2fa62f3cc3fb0b521874828dd6d94b3755b1592b33  phy.h
bcee2f4357f6ada16c831f460edc5e00c5471a79333b606e36cfa0b630352d09  rtw8852b_table.c
88237c313fa97fc2556826b2499e42e939cab87df5dd740428d0b18c15377bc9  rtw8852b_common.c
f58fead1913d8bf4c9453e47bbe12241f96bb68109d1806eccf9b11c8ce54666  rtw8852b_common.h
d42c49a251070a18159d1e4d375cc2f8d07c3b36a701b18c072a6ac0b6240d62  rtw8852b_rfk.c
a0c69d7721cf39b6465d2870420c7185c1cceb8b58e7d7233d7ad1075e9d3e81  rtw8852b_rfk.h
ebc6840d2e15c7a9f12fb7d7121ca19bb8acff93524d3902a7ce892e0714fc21  rtw8852b_rfk_table.c
bcfd6ae0c3ade813e6b3206507fcfc8e87ee4e087e0496b1475b18273176218c  chan.c
6337181e32224ec70bfbfab91dcbcf11cf501815c627adc5122e32310212037a  util.c
12e5a051987a3bd9fb03f3ab69616ebe6615dada1137a546614444ae7c67b96c  util.h
ed77319db043b70b164e926bda150385b94b82beb9813d015e4c39be0e9dd3e1  coex.h
9dd580aeb1fd739972d25b118d49e9846e28106e53c04d2b7a936e19ec9fe02d  rtw8852b.h
```

Local copies (untrusted downloads, screened):
`~/beacon/jupiter/upstream/rtl8852bs-armbian_v1/`,
`~/beacon/jupiter/upstream/linux-rtw89_v1/`.

Board wiring (reference only, not code): SpacemiT vendor Linux 6.1
`k1-x_milkv-jupiter.dts` (rf-pwrseq: power GPIO67, WL regon GPIO116,
host wake GPIO66, BT reset GPIO63; sdhci1 4-bit, 1.8 V I/O on DCDC3).

## Firmware: not in this driver

Packaged separately as `rtw89_firmware.hpkg` (build/jam/packages/Rtw89Firmware,
provenance in data/beacon/rtw89_firmware/PROVENANCE) when
`BEACON_RTW89_FIRMWARE_DIR` is set.

`rtw8852b_fw-1.bin` from linux-firmware (`rtw89/`), Realtek, licence
"LICENCE.rtlwifi_firmware.txt" (Debian: binary-redist-Realtek-restrictive):
redistribution in binary form without modification is allowed if the
copyright notice and disclaimer are reproduced; no reverse engineering.
So it may ship in a separate package (like `aic8800_firmware`) with that
notice. sha256 (linux-firmware main, fetched 2026-12-11):
`5b68415e3bfe72715d63a70703d4471b04b5475b8ff69cfdc8cdf48233cd5d3a`
(Debian trixie firmware-realtek 20250410 carries an older -1 file,
`81c146406dce47cfdf719f88d0fdb13b75cfb651226650722280ab81f7e331f2`).
The driver loads it at run time from `/boot/system/non-packaged/data/firmware/rtw89/`
or `/boot/system/data/firmware/rtw89/`.
