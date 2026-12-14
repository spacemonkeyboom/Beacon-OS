# rtw89: Realtek RTL8852BS (802.11ax) Wi-Fi over SDIO

Target: the Milk-V Jupiter's on-board Wi-Fi (SpacemiT K1 `sdhci1`
@0xd4280800, SDIO ids 0x024c:0xb852, one I/O function, max block 512).
Licence: GPL-2.0 (register sequences from Realtek's vendor driver, GPL-2.0,
and Linux rtw89, GPL-2.0 OR BSD-3-Clause; see THIRD_PARTY.md).

Status (2026-12-14, Beacon 0.7.1): **works on hardware.** Image 12-11w on
the Milk-V Jupiter joins a WPA2-PSK (CCMP) network and Netfarer browses
over it; a wrong password brings the password prompt back, no crash. The
card runs at 4-bit, 25 MHz. Firmware comes from `rtw89_firmware.hpkg`.

Diagnostics are quiet by default. For the bring-up output (TX reports, H2C
acks, scan sightings, EAPOL lines, 20 s statistics, TX power lines), put
`rtw89_verbose on` in the driver settings file
`/boot/home/config/settings/kernel/drivers/rtw89` and reboot.

## Known limits (0.7.1)

* **Bands:** 2.4 GHz channels 1-13 and 5 GHz 36-165 (52-144 passive/DFS:
  listen only) are scanned. Joining is tested on 2.4 GHz only (channel 11);
  5 GHz joins are untested.
* **Legacy rates only:** 802.11b/g/a, at most 54 Mbit/s. No HT/VHT/HE
  (802.11n/ac/ax) and no A-MPDU/A-MSDU yet; the firmware chooses the
  legacy rate.
* **Security:** WPA2-PSK through net80211 (OpenBSD) in software; CCMP is
  tested, TKIP is not; no hardware crypto. No WPA3/SAE (not in
  net80211). Open networks work too.
* **TX power:** rtw89's 8852B tables with the world-wide (WW) regulatory
  limits, the lowest common limits; no country setting yet (e.g. channel 11
  at 14 dBm CCK / 14.5 dBm OFDM). No per-channel TSSI/IQK/DPK calibration
  after the start-up calibration.
* **No power save:** the radio stays awake while joined.
* **RX:** the hardware RX filter stays open while joined (see FINDINGS),
  and RX is polled by a kernel thread (no card interrupt), so CPU and SDIO
  load are higher than they need to be.
* **Scanning** is done in software, one channel per 200 ms (about 10-15 s
  per pass over all channels); joins use the networks already heard.
* Station mode only (no access point or monitor mode); Bluetooth on the
  same module is not supported.
* Net80211's own state lines (`SCAN -> SCAN` ...) still print on kernels
  built with KDEBUG (the shared compat layer, not this driver).

## Milestone 1

All register access is CMD52, so it works on the 1-bit bus the K1 currently
falls back to:

* SDIO-local registers (0x1000-0x1eff on function 1): CMD52 direct.
* WLAN/MAC registers: through the SDIO indirect window - write the address
  to 0x1040..0x1043 (bit 31 set), data to 0x1044.., then 0x1048 = 0x08
  (read) or 0x04 | size (write, size 0/1/2 = 1/2/4 bytes); wait until
  0x1043 bit 7 is set again; read data from 0x1044...

Order:

1. Block size 512, enable function 1.
2. Chip id: `R_AX_SYS_CHIPINFO` (0x00fc) must be 0x51 (RTL8852B); cut
   version = `0x00f1 >> 4`.
3. Power on (vendor `mac_pwr_on_sdio_8852b`): HIMR = 0; leave HCI suspend
   (0x1084 bit 16 clear, wait bit 17); the 8852B power sequence with XTAL SI
   writes (0x0270); power-K e-fuse check (0x5e9 == 0xaa); DMAC/CMAC
   function enables. Skipped if 0x03f0[9:8] says the MAC is already on.
4. E-fuse (rtw89 DDV path): power cut on, 1216 physical bytes through
   `R_AX_EFUSE_CTRL` (0x0030, address in bits 26:16, ready bit 29), power
   cut off; logical map (2048 bytes); SDIO MAC address at logical **0x41a**
   (PCIe/USB use other offsets).
5. Firmware file: `rtw8852b_fw-1.bin` (then `rtw8852b_fw.bin`) from
   `/boot/system/non-packaged/data/firmware/rtw89/` or the packaged
   `data/firmware/rtw89/`. Multi-firmware header parsed like
   `rtw89_mfw_recognize()`: NORMAL_CE (type 5), else NORMAL (1), highest cut
   <= the chip's, mp = 0. Prints the image version.
6. Milestone 2 follows (below); the driver still returns ENXIO (no network
   interface yet).

Expected serial lines: `rtw89: found Realtek RTL8852BS ...`, `rtw89: chip id
0x51 (RTL8852B), cut version N`, `rtw89: MAC powered on ...`, `rtw89: e-fuse
read in N ms ..., MAC address xx:..`, `rtw89: firmware rtw8852b_fw-1.bin ...
version 0.29.29.15`, `rtw89: milestone 1 done`.

Firmware for testing (not in the tree): linux-firmware `rtw89/rtw8852b_fw-1.bin`
(sha256 5b68415e3bfe72715d63a70703d4471b04b5475b8ff69cfdc8cdf48233cd5d3a,
copy in ~/beacon/jupiter/upstream/linux-firmware-rtw8852b_v1/). Licence:
Realtek binary redistribution (LICENCE.rtlwifi_firmware.txt) - unmodified
redistribution allowed with the notice, so a `rtw89_firmware` package like
`aic8800_firmware` is possible.

## Milestone 2 (this code): firmware up

Order (rtw89 `rtw89_mac_partial_init`, SDIO parts from the vendor driver):

1. Read the e-fuse secure-boot bytes 0x5ec/0x5ed (logged if not ff ff; the
   0.29.29.15 images carry no MSS keys, mssc = 0, so the plain download is
   tried either way).
2. Parse the image (rtw89 `rtw89_fw_hdr_parser_v0`): 3 sections, 144-byte
   header of which the first 80 (base part) are downloaded, with
   PART_SIZE = 2020 patched into w7. Formatted MSS key pools are refused
   (EOPNOTSUPP).
3. **CMD53 check:** write HIMR (0x1100) with CMD53, read back with CMD52;
   the reverse; read the chip id (0x00fc) with CMD53. Pass -> WLAN registers
   use CMD53 at their own address from now on (CMAC 0xc000-0xffff with the
   0xdeadbeef / `R_AX_CK_EN` retry). Fail -> error, stop.
4. `sdio_pre_init_8852b`: 0x0074 |= DATA_PAD_SMT; 0x1000: clear
   CMD53_TX_FORMAT (AGG TX mode), set RXINT_READ_MASK_DIS; 0x1084 |=
   EN_RPT_TXCRC.
5. DMAC pre-init: HCI_FUNC_EN TX/RX DMA; DMAC_FUNC_EN / CLK_EN; DLE with the
   SDIO DLFW quota (WDE 64-byte pages, 0 linked / 1024 unlinked; PLE
   128-byte pages, 64 linked, bound 8; WDE wcpu min 8; PLE c2h 16, h2c 48);
   wait for WDE/PLE ready; H2C-only flow control (pre-cost 40 pages, full
   condition X1); WDT wake/platform-reset bits off.
6. Download (up to 3 attempts): disable CPU (incl. the 885xb APB_WRAP
   toggle and PLATFORM_EN toggle), enable CPU with FWDL_EN; wait H2C path
   ready (0x01e0 bit 1); header as H2C (class FWDL, func FWHDR_DL); wait
   FWDL path ready (bit 2); HALT_H2C/C2H_CTRL = 0; every section in
   2020-byte parts with the FW_DL bit; 5 ms; wait for 0x01e0[7:5] = 7
   (FW_INIT_RDY). Fail -> 0x01e0 / 0x83f0 dump with the status decoded
   (2 checksum, 3 security, 4 cut mismatch).
7. Stop the CPU again (no M3 yet) and return ENXIO.

SDIO TX of one H2C/FWDL packet: 24-byte WD body (dword0 CHANNEL_DMA 12 |
FW_DL, dword2 TXPKT_SIZE), [8-byte H2C header], payload; wait until
0x1110[28:16] (ACH12 free pages) >= ceil(pkt / 128) * 2; one CMD53 write to
`0x1c000 | ceil(len / 8)`, length padded to 8, above 512 bytes to whole
512-byte blocks (one block-mode CMD53).

Expected serial lines (after the M1 lines): `rtw89: firmware image: 3
sections, ...`, `rtw89: CMD53 check passed ...`, `rtw89: MAC pre-init done
...`, `rtw89: milestone 2 done: firmware running (FW_INIT_RDY) after N ms`,
`rtw89: firmware stopped again; no network interface until milestone 3`.
Failure lines name the step: `CMD53 check FAILED at: ...`, `WDE/PLE not
ready`, `H2C path not ready`, `H2C channel full`, `FWDL path not ready after
the header`, `firmware not ready: status N (...)`, `firmware download
failed: 0x01e0 = ...`.

## Milestone 3a (this code): first C2H

After FW_INIT_RDY: clear B_AX_PLE_BURST_READ (0x8908, vendor `sdio_init`),
send one H2C (FW_INFO / LOG_CFG: logging off, path C2H) with REC_ACK, then
poll 0x1108 (RX request length) and read the RX FIFO 0x1f00 for up to
500 ms, walking the aggregated packets (16/32-byte RX descriptor + driver
info + shift, 8-byte aligned). Success = a C2H "receive ack" naming
cat 1 / class 0 / func 0 / seq 0. Only a probe: on failure it prints and
the driver still stops the WCPU and returns ENXIO.

Serial: `rtw89: C2H receive ack for H2C cat 1 class 0 func 0 seq 0`,
`rtw89: milestone 3a done: H2C sent and C2H received over SDIO (N RX
packets)`; failure: `rtw89: milestone 3a: no C2H receive-ack within 500 ms
(N RX packets seen)`.

## Milestone 3b (this code): full MAC init

`rtw89_mac_ax.c` holds rtw89's AX MAC init copied unchanged (sys_init_ax,
sta_sch/mpdu_proc/sec_eng init, cmac_init_ax with scheduler, addr CAM, RX
filter, CCA, NAV, spatial reuse, TMAC, TRX protocol, RMAC, CMAC common,
PTCL, CMAC DMA, set_host_rpr_ax) plus `rtw89_ax_sdio_dle_hfc_scc()`: the
DLE/HFC step with the vendor's SDIO SCC tables (WDE 126+2 x 64 B, PLE
688+16 x 128 B, quotas wde_qt12 / ple_qt34-35; HFC channels 2/102 pages,
public 112, SDIO mode). `rtw89_compat.h` maps rtw89_read/write* onto the
driver's register access; `rtw89_reg_ax.h` is the 311 rtw89 defines it
uses (generated, verbatim). Left out: IMR setup (Beacon polls), DBCC.

Order after M2: 3a C2H probe (download quota), 3b MAC init, then a second
C2H probe (H2C seq 1). Serial: `rtw89: milestone 3b done: MAC initialised
(SCC quota, CMAC 0) in N ms`, then `rtw89: C2H receive ack for H2C cat 1
class 0 func 0 seq 1` and `rtw89: milestone 3b C2H done: ...`. Failure:
`rtw89: milestone 3b: MAC init failed (ret, N I/O errors)` with rtw89's own
`[ERR]...` line naming the block (e.g. `[ERR]CMAC0 init`, `[ERR]PLE cfg
ready (SCC)`), or `rtw89: milestone 3b C2H: no C2H receive-ack ...`.
Still no network interface; the WCPU is stopped and attach returns ENXIO.

## Milestone 3c step 1 (this code): BB/RF tables

`rtw89_phy_ax.c` is what `rtw89_core_start()` does after the MAC init on
the 8852B, copied from rtw89 with the tables: `reset_bb_rf` (8852bx
disable/enable incl. the XTAL SI RFC writes), the BB table, TX power unit,
BB gain table (kept in RAM for later channel switches), BB reset, the RF
tables for paths A and B (SWSI writes), and the NCTL table (IQK/DPK engine)
from `rtw89_phy_dm_init()`. Table branches are picked by the e-fuse RFE
type (logical 0x2ca) and the chip version, as in rtw89. Not yet: the RF
register list H2C to the firmware (power save only), DM init (DIG, CFO,
EDCCA...), RF calibration.

PHY registers live at 0x10000 + BB address. The vendor driver accesses
them by CMD53 at that address like other WLAN registers; the driver first
compares four of them read by CMD53 and through the indirect window and
falls back to the indirect window if any differ.

Serial: `rtw89: PHY registers by CMD53 (checked 4)` (or `... through the
indirect window` after `PHY register 0x1xxxx: CMD53 ..., indirect ...`),
`rtw89: RF path A: 0x00=0x..... 0x18=0x.....`, the same for path B,
`rtw89: milestone 3c step 1 done: BB/RF/NCTL tables loaded (RFE n) in N
ms`, then a third C2H probe (`... seq 2`, `milestone 3c C2H done`).
Failure: `rtw89: milestone 3c: BB/RF init failed (ret, N I/O errors)`
after one of `rtw89: BB/RF reset failed`, `rtw89: N SDIO errors during the
BB tables|RF tables|NCTL table`, rtw89's own `invalid PHY package: rfe/cv`,
`write rf busy swsi`, `failed to poll nctl block`. All of them return;
the WCPU is stopped and attach returns ENXIO as before.

## Milestone 3c step 2 (this code): RF calibration

Also in `rtw89_phy_ax.c`, copied from rtw89: the 8852B RF calibration
(`rtw8852b_rfk.c` and its tables, whole) and the `rtw8852b_common.c`
functions around it (e-fuse TSSI/gain parsing, phycap trims, BB setup,
channel/bandwidth and gain helpers, TX power reference, TX/RX path).
Before the BB/RF init the driver parses the e-fuse like rtw89's
`read_efuse`/`read_phycap` (the 128 calibration bytes at physical 0x580
are now read with the rest of the e-fuse). After step 1 it runs the rest of
`rtw89_phy_dm_init()` that the radio needs: thermal, bb_sethw,
`rtw8852b_rfk_init()` (DPK init, RCK, DACK, RX DCK) on the default channel
(2.4 GHz channel 1, 20 MHz), set_txpwr_ctrl, power_trim, cfg_txrx_path.
Not yet: DIG/CFO/EDCCA (track work), BT coex, TX power by rate/limit.
Scheduler TX stop/resume around calibration uses the register path (rtw89
uses an H2C once the firmware is up).

Serial: `rtw89: thermal A n B n, DACK done (ADDCK timeout 0/0, DADCK 0/0,
MSBK 0/0), RX gain offsets valid|none, power trim programmed|none`, then
`rtw89: milestone 3c step 2 done: RF calibrated (DPK init, RCK, DACK, RX
DCK) in N ms`. A 1 in a timeout pair means that calibration timed out
(rtw89 carries on too). Failure: `rtw89: milestone 3c: RF calibration
failed (ret, N I/O errors)` after `rtw89: N SDIO errors during the BB
setup|RF calibration|TX power/path setup`.

## Milestone 3c step 3 (this code): channel switch

`rtw89_ax_set_channel()` is rtw89's `__rtw89_set_channel()` for the 8852B
at 20 MHz: `rtw8852b_set_channel_help()` (scheduler TX off, PPDU status
off, TSSI and ADC off, BB reset), MAC/BB/RF channel set
(`rtw8852bx_set_channel_mac/_bb`, `rtw8852b_set_channel_rf`), the reverse,
and the TSSI setup when the band changes. Not yet: TX power by rate/limit
(`set_txpwr`) and the per-link calibration (`rtw8852b_rfk_channel`: RX DCK,
IQK, TSSI, DPK; rtw89 runs it for an associated link, not per scan
channel). The attach probe switches to channels 1, 6, 11, 36 and back to 6
and reads RF 0x18 (RR_CFGCH, bits 7:0 = channel) on both paths.

Serial: `rtw89: channel 1: RF 0x18 A=0x..... B=0x.....` for each channel
(bits 7:0 = 0x01, 0x06, 0x0b, 0x24, 0x06), then `rtw89: milestone 3c
step 3 done: channel switch 1/6/11/36/6 in N ms`. Failure: a line ending
in `(MISMATCH)` or `(switch failed)`, then `rtw89: milestone 3c step 3:
N of 5 channel switches failed`.

## Milestone 3c step 4 (this code): beacon sniff

On channel 6 the driver opens the RX filter as rtw89 does while scanning
(no A1 match, no broadcast check, beacons from any BSS: clears bits 1, 2
and 7 of R_AX_RX_FLTR_OPT 0xce20), polls the RX FIFO for 3 s, parses WiFi
packets (802.11 frame after the descriptor, drv_info and shift, as in
`rtw89_core_query_rxdesc()`), lists beacons and probe responses by BSSID,
then restores the filter. A probe: it never fails 3c. Other RX packets
outside the sniff are printed only for the first 8.

Serial: one `rtw89: heard "SSID" xx:xx:xx:xx:xx:xx (N frames)` per
network, then `rtw89: milestone 3c step 4 done: N networks heard on
channel 6 in 3 s (B beacons, P probe responses, W WiFi frames, C CRC
errors, R PPDU reports, O other)`. With nothing heard the line says
`step 4 (nothing heard)`; the counters then show whether the RX path
delivers anything (W, R) or only CRC errors (bad RX gain/calibration).

## Milestone 4a (this code): network interface and scan (receive only)

When 3c succeeds the chip now stays up and the driver attaches a network
interface (OpenBSD net80211 through Haiku's compat layer, as aic8800 and
broadcomfullmac do), MAC address from the e-fuse.

* RX: no SDIO card interrupt yet. A kernel thread ("rtw89 rx") polls the RX
  FIFO every 1-5 ms under the SDIO lock. Management frames (beacons, probe
  responses) are copied out without their FCS (the MAC appends it, rtw89
  `B_AX_APPEND_FCS`) and get the RSSI of their PPDU status report (PHY
  status header bits 31:24, dBm = raw / 2 - 110, matched by the 3-bit PPDU
  counter). A systq task hands them to net80211 outside the lock.
* Scan: net80211's software scan. newstate(SCAN) runs in a systq task: it
  opens the RX filter as rtw89 does while scanning and tunes the radio with
  `rtw89_ax_set_channel()`; a 200 ms timer calls `ieee80211_next_scan()`.
  Channels 1-13 and 36-165 (52-144 passive), about 8 s per pass.
* No TX yet: management frames net80211 queues are dropped, so when it picks
  a network it logs `milestone 4a: no TX yet, not joining "SSID"; scanning
  again` and scans on, which keeps the list fresh.
* The 3-second step-4 sniff no longer runs at attach.

Serial: after the 3c lines, `rtw89: milestone 4a: interface attached (MAC
.., RX by polling, 38 channels (13 at 2.4 GHz, 25 at 5 GHz), no TX yet`,
then `rtw89: interface up, scanning 2.4 + 5 GHz (milestone 4a: receive
only)` when the network stack brings it up. Test: the networks appear in
Network preferences / `ifconfig /dev/net/rtw89/0 list` (the device path may
differ), with signal levels, on both bands.

## Milestone 4b (this code): TX, active scan, join (untested)

* Before the interface attaches: WL gets the antenna and the PTA as rtw89's
  coex does for a WL-only setup (`BTC_ANT_WONLY`: GNT_WL software high,
  GNT_BT software low on both bands, `B_AX_LTE_MUX_CTRL_PATH` in
  `R_AX_SYS_SDIO_CTRL`); without that bit BT keeps the arbiter and
  management TX stalls (a fact learnt from the LiberNT rtw8852bs driver,
  GPL-3.0, read as reference only). MAC ID 0 gets rtw89's default CMAC
  control table (H2C FR_EXCHG / CCTLINFO_UD, TX paths A+B).
* TX: `rtw_start()` queues a systq task (CMD53 sleeps). Each frame gets a
  48-byte WD (body + info, rtw89 `rtw89_core_fill_txdesc`, STF_MODE as the
  vendor driver and rtw89 USB set for SDIO/USB), fixed lowest rate (CCK 1M
  on 2.4 GHz management, else OFDM 6M; no rate adaptation yet), HW sequence
  numbers for management frames. Management frames go to B0MG (channel 8,
  QSEL 0x12), data to ACH0 (QSEL 0). Room check as the vendor driver's
  `tx_allow_data_ch()`: `R_AX_SDIO_TXPG_WP` public pages >= ceil((len + 32 +
  24) / 128) * 2 and the channel's used WD pages (`R_AX_SDIO_TXPG_0 +
  ch/2*4`) below the HFC max (102). One CMD53 to `(ch << 12) | 0x10000 |
  len/8`.
* Data frames: net80211 encapsulates; on WPA2 networks net80211 encrypts
  (software CCMP) and decrypts. No keys in the security CAM yet.
* RX now also passes data frames; only CRC errors are dropped.
* Join: net80211 runs auth/assoc. The RX filter stays open and there is no
  address CAM entry yet (4c), so the chip receives frames to us but does
  not ACK them: expect the AP to retransmit and the link to be weak or to
  drop.

Serial: `milestone 4b: WL owns the antenna (SYS_SDIO_CTRL ..), CMAC table
for MAC ID 0 set`, `interface attached (..), TX on (B0MG + ACH0, fixed
lowest rate)`, then during the first scan `first probe response to our own
probe request (from .., channel N): TX works`, and when a network is chosen
`authenticating with` / `associating with` / `joined "SSID"`. Counters are
printed at detach. The Wi-Fi password is typed by the user on the board.

## Milestone 4c (this code): station port, role, address CAM (untested)

`rtw89_join_ax.c` (Linux rtw89 cam.c/fw.c/mac.c, see THIRD_PARTY.md) builds
the H2C bodies; `rtw_join_update()` in `if_rtw89_sdio.c` sends them, each
with a receive ack (200 ms), the station subset of rtw89's
`rtw89_mac_vif_init()` / `rtw89_core_sta_link_assoc()`:

* attach (after 4b's TX setup): port 0 NO_LINK, role maintain CREATE
  (MAC ID 0, client, station, band 0, port 0), join info "disconnected",
  address CAM entry 0 (our MAC, BSSID CAM 0, zero BSSID).
* AUTH: address CAM with the BSSID, so the MAC matches A1 and ACKs frames
  sent to us.
* RUN: port 0 INFRA (RX BSSID fit, TSF sync, beacon interval), join info
  "connected", address CAM with the AID; then the receive filter closes
  again (A1 match + BSSID fit) after being open since 4a.
* INIT / a new SCAN after RUN: back to NO_LINK.

A failure is logged and leaves 4b behaviour. Serial: `milestone 4c: station
role and address CAM set`, `address CAM has the BSSID, hardware ACKs on`,
`joined: port 0 INFRA, join info sent (BSSID .., AID N)`, or `no ack for the
.. H2C` / `port 0 update failed`.

## Milestone 4d (this code): assoc CMAC table, firmware rate adaptation (untested)

At RUN, in rtw89's `rtw89_core_sta_link_assoc()` order: the assoc CMAC
table for MAC ID 0 (`rtw89_ax_assoc_cmac_tbl()`: no RTS/data fallback
override, lowest RTS retry rate CCK1 / OFDM6, UL/DL station, port 0), then
join info and address CAM (4c), then the RA H2C (`rtw89_ax_ra()`, cat
OUTSRC 2, class 1, func 0) with a legacy rate mask built from the AP's rate
set (HT stays off for now). Once the RA H2C is acked, unicast data frames
leave `use_rate` off so the firmware picks the rate; management and group
frames keep the fixed lowest rate. No ack: the 4b fixed rate stays. Serial:
`milestone 4d: firmware rate adaptation on (legacy rates 0x..)`.

## 4b2 (this code): join gate, TX proof, scan diagnostics (12-11p follow-up)

12-11p on the Jupiter: scan works (16 networks), but no probe response to
our own probes ever arrived, the user's network was not listed, and
net80211 went SCAN -> AUTH with a neighbour's WPA2 network.

* **Join gate:** `rtw_newstate()` turns any AUTH into SCAN unless an SSID
  was set through the SSID ioctl (`sc_join_req`) and the BSS carries
  exactly that SSID. `join request: SSID "..." (by <team args>)` and
  `join request: WPA on|off` name the program that chose the network (the
  SSID only, never a key). Refusals: `join gate: refusing to authenticate`.
* **TX proof:** management frames ask for a TX report (WD info SPE_RPT +
  SW_DEFINE, CMAC table MGQ_RPT_EN = 1, as rtw89 with `tx_rpt_enabled`);
  C2H class 9 func 1 is logged as `4b2 TX report sn N: done|retry limit|
  lifetime|MAC ID drop after N tries`. After the 1st and 20th management
  frame, `4b2 TX check` reads (read-only) the TX pages, the DMAC/WDE/PLE/
  TX-packet-control/PTCL error flags, CTN_TXEN and the TX power registers
  (0xD200, by-rate 0xD2C0/4, limits 0xD2EC/F0).
* **Scan diagnostics:** `4b2 scan: first beacon|probe response from BSSID
  "SSID" on channel N, rate R (CCK|OFDM|...)` once per BSSID (64 max), and
  every 20 s `4b2 stats:` (beacons by CCK/OFDM, RX/TX counters, reports).

## Milestone 4f (this code): per-channel TX power

Until now only the 0 dBm reference (`rtw8852bx_set_txpwr_ref`) was
written; the by-rate table (MAC 0xD2C0), the rate offsets (0xD204), the
limit pages (0xD2EC) and the RU limit pages (0xD33C) kept their power-on
contents. rtw89 writes all of them on every channel switch
(`rtw8852b_chip_ops.set_txpwr` = `__rtw8852bx_set_txpwr`), and so does
`rtw89_ax_set_channel()` now, between the channel set and the end of
`set_channel_help`, as `__rtw89_set_channel()` does:

* by rate (`rtw89_phy_set_txpwr_byrate_ax`), offsets, TX shape (2.4 GHz
  CCK DFIR filter + OFDM triangular shape), limits, RU limits, reference;
* tables: `rtw89_txpwr_tbl_ax.c` (rtw8852b_table.c by-rate, 2.4/5 GHz
  limits and RU limits, verbatim); types in `rtw89_txpwr_ax.h`;
* regulatory domain: `RTW89_WW` (rtw89's "00", no country set), the
  world-wide minimum; e.g. channel 11 gets 14 dBm CCK, 14.5 dBm OFDM;
* not yet: antenna-gain (DA) tables, SAR, 6 GHz, a country setting.
  rtw89 reduces each of those to "no constraint" when not configured.

Log: `rtw89: txpwr ch N (1/2 dBm): byrate cck .. ofdm .., limit 1tx cck ..
ofdm .. mcs ..; 0xd2c0=.. 0xd2ec=..` for the first 6 channel switches and
for channel 11 (40 lines max).

## Milestone 4e prep (this code): WPA2 with software CCMP

No keys go into the security CAM yet: net80211 (OpenBSD) runs the 4-way
handshake in the kernel (the PSK comes from wpa_supplicant through the join
ioctl) and does CCMP in software (`ieee80211_encrypt()` in `rtw_tx_task()`,
`ieee80211_inputm()` decrypts on RX). The MAC must pass protected frames up
untouched (RX descriptor SW_DEC), which is what rtw89 sees with no key.

* **EAPOL-Key TX:** detected after `ieee80211_encap()` (LLC/SNAP 0x888E,
  type Key); sent on the BE data queue at the lowest basic rate with a TX
  report, logged `4e EAPOL TX: key info .. (message 2/4|4/4|group 2/2)`.
* **EAPOL-Key RX:** `4e EAPOL RX: key info .. (message 1/4|3/4|group 1/2)
  from <AP>` (16 lines max).
* **Counters:** `4e stats` every 20 s in RUN (or once EAPOL was seen):
  protected data in/out, frames the MAC marked decrypted (HW_DEC without
  SW_DEC: should stay 0) or ICV-flagged, EAPOL counts, and net80211's
  EAPOL-Key / bad MIC / replay / CCMP error / port-closed counters. The
  20 s stats now also run outside scans (from the RX thread).
* **Fix:** the "first probe response to our own probe request" line was
  unreachable after 4b2 (the scan diagnostics took probe responses first).

## 4e2 (this code): join without a rescan (12-11r follow-up)

12-11r associated (AUTH -> ASSOC -> RUN, every management frame ACKed) but
wpa_supplicant cleared the SSID right after RUN, twice. Haiku's
wpa_supplicant joins OpenBSD-stack drivers with the HAIKU_JOIN ioctl (the
4-way handshake runs in net80211 in the kernel) and gives up 15 s later if
no B_NETWORK_WLAN_JOINED arrived (`kMsgJoinTimeout` -> leave + "Failed to
join network"). The request is three ioctls (SSID, PSK, WPA parameters),
each returning ENETRESET (the "error -2147454950" in the log, which is
expected), and each made the driver stop + init: net80211 freed every node
it had heard and started a new 38-channel pass (~15 s at the current dwell
and channel-switch cost), so RUN came just as the timeout fired.

Now, while scanning, those three ioctls keep the scan and the node table;
the next dwell tick calls `ieee80211_end_scan()`, so net80211 chooses from
what it has already heard (no match: it scans on). Joined or
authenticating: stop + init as before. Log: `4e2: join request while
scanning`, and the AUTH/ASSOC/RUN and EAPOL lines carry `+N ms` since the
join request; `4e stats` shows the link state.

## 4e3 (this code): RX filter stays open while joined (12-11t follow-up)

12-11t: join in 0.3 s, EAPOL 1/4 in, 2/4 out and ACKed, then nothing
while in RUN; the AP's 3/4 came up only after the scan reopened the RX
filter (three unACKed copies). Own-BSS beacons nearly stopped in RUN as
well, so the station-mode filter value restored at RUN (A1 match,
broadcast check, beacon BSSID check) let almost nothing through. The
filter now stays open in RUN, as while scanning; net80211 drops what is
not ours, and hardware ACKs depend on the address CAM, not this register.
Log: `4e3: RX filter left open in RUN (now .., the station value would be
..)` and, every 20 s, `4e3 RX while joined: N beacons of our BSS, N
unicast data frames to us`. Turning the checks back on waits for the
address/BSSID CAM setup to match rtw89.

## 4e4 (this code): EAPOL 4/4 in the clear (12-11u follow-up)

12-11u: 1/4, 2/4 and 3/4 went through, but no 4/4 was ever seen and the
AP kept repeating 3/4. net80211 (`ieee80211_recv_4way_msg3()`) queues 4/4
on the interface queue and only then installs the PTK and sets
`IEEE80211_NODE_TXPROT`. OpenBSD drivers encapsulate in their start
routine, at queue time, so 4/4 goes out in the clear; this driver did
`ieee80211_encap()` later in its TX task, by which time TXPROT was set, so
4/4 left encrypted with the new PTK and the AP (which has not installed
it) dropped it. Now `rtw_start()` encapsulates and encrypts each data frame
when it is queued (it does not sleep) and puts the 802.11 frame on
`sc_txq`; the task only sends. Also logged: the first 4 protected frames
received in RUN (length, RX descriptor dword 3, CCMP header) to check that
the MAC strips nothing, since net80211 counted many CCMP errors.

## What is left (after 0.7.1)

* Restore the station RX filter once the address/BSSID CAM matches rtw89
  (FINDINGS: "station RX filter at RUN blocks EAPOL 3/4").
* HT (net80211 ic_htcaps, A-MPDU RX reordering, the HT RA mask), then VHT.
* Hardware crypto (security CAM, rtw89 `cam.c`), power save (LPS).
* Per-link calibration (IQK, TSSI, DPK), DM init (DIG, CFO), a country
  setting for TX power.
* Card interrupt (in-band DAT1 or host-wake GPIO66) instead of polling.
* BT (shares the module; UART, not SDIO) is out of scope.
