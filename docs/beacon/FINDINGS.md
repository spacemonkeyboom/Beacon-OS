<!-- SPDX-License-Identifier: MIT -->
# Beacon findings: bugs and hardware quirks worth knowing

Things we learned bringing Haiku up on the Orange Pi RV (StarFive JH7110,
SiFive U74 cores, VIA VL805 USB, AP6256 / BCM43456 Wi-Fi). Most of them apply
beyond this board: to other Haiku ports and forks, to other RISC-V boards, and
to anyone using the same chips or the OpenBSD drivers. Each entry says what
we saw, why it happens, and the fix, with the file to look at. Use anything
here freely (the text is MIT; code keeps the licence named in its file).

Status: **confirmed** = tested on hardware; **pending** = written, not yet
confirmed.

## RISC-V / kernel

### Spurious page faults on the U74 (stale invalid TLB entries) — confirmed
* **Seen:** random `PANIC: page fault with interrupts disabled`, e.g. a store
  to a thread's own kernel stack. `dump_virt_page` shows the page valid,
  readable, writable, accessed and dirty.
* **Why:** the RISC-V privileged spec lets a core cache a translation that
  was invalid. Haiku does not `sfence.vma` when a PTE goes from invalid to
  valid, so a CPU can keep faulting on a page that is mapped.
* **Fix:** in the page-fault trap, walk the active page table; if it allows
  the access, flush that one entry and return (Linux does the same).
  `src/system/kernel/arch/riscv64/arch_int.cpp`, `beacon_spurious_page_fault()`.
  It logs the first 8 cases; we see a few per boot.

### Profiling panic: a leftover per-CPU profiling timer fires on another thread (2026-12-04) — pending (kernel built, not yet on a board)
* **Seen (Orange Pi RV, profiling Netfarer with `profile`):** `PANIC: page fault with interrupts disabled` in `profiling_event(timer*)+0x1e`, storePageFault, tval `0x20`, from `timer_interrupt` while thread "Worker Launcher" was in `thread_exit()` → `delete_sem_internal()` (`serial-logs/profiler-panic-2026-12-04_v1/panic-excerpt.log`). `0x20` is `offsetof(struct timer, hook)`: the first thing `profiling_event()` does after taking the lock is `debugInfo.profile.installed_timer->hook = NULL`, and the current thread's `installed_timer` was NULL. It had already run `clear_thread_debug_info()` in `thread_exit()`, so this timer was not its own. Not the U74 stale-TLB fault above (the address is NULL+0x20).
* **Why:** `user_debugger.cpp` keeps one profiling timer per CPU and assumes that the thread on that CPU owns it. The scheduler cancels the timer in `user_debug_thread_unscheduled()`, but only if `THREAD_FLAGS_DEBUGGER_INSTALLED` is set (`scheduler.cpp` `switch_thread()`). When the debugger detaches (`nub_thread_cleanup()` → `update_threads_debugger_installed_flag()`, e.g. `profile` quitting), another CPU clears that flag on every thread. Profiled threads that are running keep their timers armed. At the next context switch the hook is skipped, so the timer stays in that CPU's queue and later fires on whatever thread runs there. A second route: `B_DEBUG_MESSAGE_START_PROFILER` set `installed_timer = NULL` while a timer from an earlier run (`STOP_PROFILER` does not cancel it) could still be queued. Upstream Haiku has the same code (latest upstream change to the file, 2026-12-03, is unrelated).
* **Fix:** (1) `profiling_event()` now gets its `timer*` and ignores a timer that is not the current thread's `installed_timer`: it marks it unscheduled (`hook = NULL`) and returns. (2) `switch_thread()` also calls `user_debug_thread_unscheduled()` when `fromThread->debug_info.profile.installed_timer != NULL`, so a running thread's timer is always cancelled on its own CPU, even after the debugger is gone (`thread_resumes()` still re-arms only with a debugger). (3) START_PROFILER no longer overwrites `installed_timer`.
* **Files:** `src/system/kernel/debug/user_debugger.cpp` (`profiling_event()`, START_PROFILER), `src/system/kernel/scheduler/scheduler.cpp` (`switch_thread()`).
* **Test:** profile Netfarer (and other multi-threaded apps) many times, including quitting `profile` while the target runs and threads exit. Expect no panic.

### X512's riscv64 fixes (from X547/haiku `riscv-milkv-titan`) — pending
Cherry-picked with authorship kept: same-team check on context switch,
SBI timer clear, i-cache coherency, misaligned-access fixes (kernel and
app_server), software update of PTE access flags, PTE update race barrier.
Left out for now: EFI loader memory-map changes (our loader boots fine),
PCI/xHCI MSI rework, UR-DP1000-only changes, the PLIC IRQ limit (we reserve
1024 vectors).

### poll() wrote POLLNVAL/POLLERR/POLLHUP into `pollfd.events`: libevent spun on closed FDs (Netfarer "IPC I/O" threads at a whole core each) (2026-12-04) — cause and userland fix confirmed on the board (Orange Pi RV); kernel fix pending (image test-ipcspin-2026-12-04)
* **Seen:** during YouTube plus opening and closing windows, Netfarer's "IPC I/O Parent" thread and one content process's "IPC I/O Child" each used a whole core, nearly all of it kernel time (top: 188 ms user / 4641 ms kernel per 5 s). Video stuttered and the board reached 74 C, so the thermal guard throttled the CPU to 750 MHz. Repro: kill any one content process of a test copy (`kill -9`). Within a second the parent's IPC I/O thread goes from ~2 % to ~80 % of a core (6.5 s kernel per 8 s) and stays there. `stsample`: 84 % of samples in `_kern_poll` <- libevent `event_base_loop`. `strace` of the thread: 1252 `poll()` calls in 2 s, each returning at once with `{fd=85, revents=POLLNVAL}`. `fdinfo` showed that fd 85 no longer existed. Killing a second process added a second stale fd (127). Its history in the trace: `recvmsg(127)` = 0 (peer gone), then `ChannelPosix::CloseLocked()` → `StopWatchingFileDescriptor()` (`event_del`) → `close(127)`. Yet 127 stayed in every later `poll()`. Any channel close does this, not just a crash (a tab, window or preallocated process going away). That is why it shows up "when opening windows". The spin lasts until the fd number gets reused.
* **Why:** `common_poll()` (`src/system/kernel/events/wait_for_objects.cpp`) did `fds[i].events |= POLLNVAL | POLLERR | POLLHUP`, and `_user_poll()` copies the whole array back to userland. POSIX makes `events` input only. libevent's poll backend (`poll.c`; Netfarer uses the system libevent 2.1.12, built without kqueue, so it uses poll) keeps one pollfd array across calls. `poll_del()` clears POLLIN/POLLOUT and drops the fd only `if (!pfd->events)`. With the kernel's extra bits `events` never became 0, so libevent assumed another event still wanted the fd and kept it. After `close()` the fd reported POLLNVAL on every call, libevent dispatched to no one, and the loop spun. Upstream Haiku has the same code (since the 2008 change "common_poll() always selects POLLERR and POLLHUP"). Any program that reuses its pollfd array and tests `events` (libevent, and others) hits this. Not related to AF_UNIX: the unix socket code noted earlier (`UnixStreamEndpoint::Send` notifyWrite tests the wrong variable) is a separate, harmless oddity.
* **Fix (kernel):** keep the always-reported bits in `select_info.selected_events` only and compute `revents` from that, leaving `fds[i].events` untouched (`common_poll()`, 2 hunks; patch `local-build/ipcspin_v1/0001-kernel-poll-keep-events-input-only.patch`).
* **Userland proof:** `local-build/ipcspin_v1/c/pollfix.c`, an LD_PRELOAD shim that restores `events` after `poll()` (same effect as the kernel fix). On the board, killing two content processes with the shim loaded left the parent's IPC I/O thread at 61 ms user / 121 ms kernel per 8 s (1.5 % of a core, vs 81 % before), with 83 polls in 3 s and no POLLNVAL. (Haiku's LD_PRELOAD separates libraries with a space, not a colon.)
* **Test (image):** flash test-ipcspin-2026-12-04, play YouTube, open and close windows, `kill -9` one content process. Each IPC I/O thread should stay at a few % of a core (`ps -a` UTime/KTime).

### Boot loader crash when the first candidate boot partition does not mount (GitHub issue #1, 2026-12-06) — fix compiled, pending board test

* **Seen:** VisionFive 2 booting Beacon 0.5.1 from a USB stick through U-Boot EFI + GRUB chainload: the EFI loader faulted ("Store/AMO access fault", address 8) while trying file systems on the stick's first partition, and the board reset.
* **Why:** `platform_get_boot_partitions()` (EFI, and the same pattern on every other platform; upstream Haiku code from 2021) inserted candidate partitions into `bootPartitions` while they stayed in `gPartitions`. A boot `Node` has one list link, so both lists were corrupted. When the first candidate failed `Partition::Mount()`, `get_boot_file_system()` called `gPartitions.Remove()` on a node that was really in `bootPartitions` (previous == NULL but not `gPartitions`' head) and wrote through a NULL link. Normal boots never hit it because the ESP (first candidate) mounts as FAT and the loop moves on without removing it.
* **Trigger here:** the stick still held a valid GPT from earlier use in sectors Beacon's image leaves zero (LBA 1-3), so the image had most likely been written by a tool that skips zero blocks, leaving stale data in the FAT; the ESP no longer mounted. Also note `device_contains_partition()` accepts any non-GPT partition that fits in the device size, so candidates can come from other disks (follow-up).
* **Fix:** platforms now move candidates (`Remove` from the source list, then `Insert`); `get_boot_file_system()` removes a failed candidate from `bootPartitions` and returns the remaining candidates (including the mounted one) to `gPartitions`. Files: `src/system/boot/loader/vfs.cpp`, `src/system/boot/platform/*/devices.cpp`.
* **Workaround for users:** write images with plain `dd` (no sparse/zero skipping) or wipe the stick first (`wipefs -a` or `sgdisk --zap-all`).

## USB

### VIA VL805 xHCI (on PCIe) — confirmed
* **Seen:** transfers stall; keyboards stop after hot-plug.
* **Why:** the VL805 does not cope with Haiku's transfer ring layout and
  misses some event interrupts.
* **Fix:** a Linux-style inline transfer ring for the VL805 and event
  matching fixes; ISP on data-stage IN TRBs.
  `src/add-ons/kernel/busses/usb/xhci.cpp` (`fVL805`, `_LinkDescriptorForPipeVL805`,
  `_VL805InitRing`, `_VL805HandleEvent`).

## SD / SDIO (Synopsys DesignWare `dw_mmc`)

### Milk-V Mars: SD card clock 4x too fast, the ciu clock is ~198 MHz, not 50 (2026-12-14) — CONFIRMED on the Mars (12-14b boots, BFS mounts, no data errors)
* **Seen (Mars 4 GB, factory Milk-V U-Boot 2021.10 + OpenSBI 1.2, image
  12-14a):** dw_mmc on mmc@16020000 identifies the microSD (CMD8/41/2/3/9/7,
  ACMD6 4-bit) and logs "card clock 25000000 Hz (ciu 50000000 Hz, CLKDIV 1)",
  then multi-block reads fail with data CRC errors (RINTSTS 0xa0 / 0xa8 /
  0x100a8, 428 times); the BFS partition is never identified and the kernel
  panics "did not find any boot partitions".
* **Why:** the old Milk-V DT has no `clock-frequency` / `assigned-clock-rates`
  on the sdio nodes, so the driver assumed a 50 MHz ciu. The same log shows
  `sdio1_sdcard 0x80000002` and `sdio0_sdcard 0x80000002`: SYSCRG divider 2
  from axi_cfg0 (PLL2 1188 MHz / 3 = 396 MHz), so ciu = 198 MHz. The Orange
  Pi RV / VisionFive 2 firmware leaves divider 8 (49.5 MHz), which is why the
  50 MHz guess worked there. Proof from the firmware's own CLKDIVs: U-Boot
  left sdio0 (empty eMMC, probed at 400 kHz) at CLKDIV 0xf8 = 198 MHz / 496 =
  399 kHz, and sdio1 at CLKDIV 2 = 198 / 4 = 49.5 MHz (SD high speed). Our
  CLKDIV 1 gave 99 MHz to a card that was never switched to high speed
  (and the "400 kHz" enumeration ran at ~1.57 MHz). Not pads, phase or
  voltage: U-Boot read the same card fine at 49.5 MHz with the same pads.
  The VF2 Lite sdio1 hit the same reset-default divider 2 earlier (vf2lite-08).
  RenkuOS designware_mmc (Mars) also takes the ciu rate from the DT only;
  their Mars DT presumably carries it.
* **Fix:** `_MeasureJh7110Ciu()` reads the real rate, read-only: PLL2 from the
  SYS syscon (0x13030000 + 0x2c/0x30/0x34, Linux clk-starfive-jh7110-pll.c,
  layout as in RenkuOS Jh7110ClockTree.cpp), bus_root mux, axi_cfg0 and
  sdioN_sdcard dividers; it replaces the DT/assumed rate (logged as "ciu from
  SYSCRG: ..."). Generic safety net: DoIO retries a transfer up to 4 times on
  CRC-class errors (DCRC, SBE, EBE), and every 2 in a row halve the card clock
  (25 -> 12.5 -> 6.25 MHz, capped for the rest of the boot, logged "stepping
  the card clock down"). Also: on a Milk-V board (root compatible "milkv,*" or
  model "Milk-V ...") sdio0 is the 8-bit eMMC socket and GPIO62 is its
  SDIO0_RST, so the Orange Pi RV Wi-Fi GPIO62 fallback is not used there.
  `src/add-ons/kernel/busses/mmc/dw_mmc/DwMmc.cpp`, `kernel_interface.cpp`.
  VF2 / Orange Pi RV: ciu 49.5 MHz instead of the assumed 50; same CLKDIVs
  (1 at 25 MHz; 62 instead of 63 at 400 kHz).

### No 50 MHz SDIO without sample-phase tuning — confirmed
* **Seen:** BCM43456 firmware upload fails: long CMD53 block reads return
  I/O errors ("firmware verification failed"), small reads work.
* **Fix:** stay at 25 MHz until tuning exists.
  `src/add-ons/kernel/bus_managers/mmc/sdio.cpp`, `SdioCard::_SetupBus()`.
  Also: some dw_mmc error paths returned `B_IO_ERROR` silently; they log now
  (`busses/mmc/dw_mmc/DwMmc.cpp`).

## Wi-Fi (OpenBSD `bwfm` on Haiku's compatibility layers)

### Missing `wpa_supplicant` in small images — confirmed
Without the `wpa_supplicant` package there is no password dialog and WPA
networks cannot be joined. The `minimum` profile does not include it
(`build/jam/DefaultBuildProfiles`).

### Control replies time out: task-queue deadlock — confirmed
* **Seen:** scans and the WPA 4-way handshake work, but nearly every firmware
  command logs "timeout waiting for txctl response"; key install fails and
  the AP drops the station after ~10 s.
* **Why:** net80211 sends firmware commands from the shared task queue
  (`systq`) and sleeps there for the reply; the SDIO task that reads the
  reply was also queued on `systq`, so it ran only after the wait gave up.
* **Fix:** run the SDIO bus task on its own thread, woken by interrupts and
  sends, and serviced every 10 ms (Linux brcmfmac does the same watchdog).
  Credit: the idea comes from air/OS's `broadcomfmac` (MIT).
  `dev/sdmmc/if_bwfm_sdio.c`, `bwfm_sdio_poller()`.

### SDIO host interrupt disabled by the kernel under load — confirmed
* **Seen:** during a large transfer the link stays "up" but traffic nearly
  stops (pings 260-940 ms, SSH stalls); serial shows
  `Disabling unhandled io interrupt 74` (74 = sdio0, the Wi-Fi). Only the
  bus thread's 10 ms poll keeps the driver alive.
* **Why:** Haiku disables a non-shared vector when >99% of 10000
  interrupts go unclaimed. Our dw_mmc handler masked events in INTMASK and
  left RINTSTS for the waiting thread. On the JH7110 the line stayed up
  while a masked raw bit was set (logged: `RINTSTS 0x8` data-over, not in
  `INTMASK 0x1be84`, interrupts back to back), so it fired unclaimed.
* **Fix:** as Linux `dw_mci_interrupt()`: the handler copies the event
  bits into a software status and clears them in hardware; the driver
  reads `RINTSTS | copy` and acks both. 64 MB copied with no loss after.
  `src/add-ons/kernel/busses/mmc/dw_mmc/DwMmc.cpp` (`_Status()`, `_Ack()`).
  Unclaimed interrupts are now logged with the controller state.

### OpenBSD `bwfm_proto_bcdc_rxctl()` use-after-free — found by reading
On a reply whose length differs from the request, OpenBSD frees the pending
request but leaves it on `sc_bcdc_rxctlq`; the waiter times out and the
entry is used after free. We accept and truncate like Linux
(`brcmf_proto_bcdc_cmplt()`). `dev/ic/bwfm.c`. (Not triggered on our board
so far; worth fixing upstream.)

### Every firmware command times out after ~36 h: BCDC request id overflow — confirmed
*Cause found in the board log (test-07, 2026-12-06); fix confirmed on the
Orange Pi RV with test-w511fix-2026-12-06 (built from the fixed tree):
75000 firmware commands in 13 min (past the 65536 wrap), 0 slow calls,
0 txctl errors, Wi-Fi still pinging afterwards. Test tool:
~/beacon/local-build/wifi-txctl_2026-12-06/tool/scanpoll.cpp (asks for the
scan results in a loop; each call is one "sta_info" command).*
* **Seen:** Orange Pi RV, uptime 1 day 17 h, Wi-Fi associated and passing
  data, but the syslog had a `bwfm: timeout waiting for txctl response` +
  `bwfm: tx failed` pair **exactly every 2 s** (29-31 per minute in all 264
  one-minute stats windows, 7936 pairs in 4.4 h), idle or not. The frames
  did go out (the driver's "sent" counter rose by 30 a minute) and data
  frames kept arriving, so SDIO, interrupts and credits were fine.
* **Why:** the BCDC command header carries a 16-bit request id
  (`BWFM_BCDC_DCMD_ID_SET()` masks with 0xffff), but OpenBSD keeps
  `sc_bcdc_reqid` in an `int` and matches replies with
  `ctl->reqid != BWFM_BCDC_DCMD_ID_GET(flags)`. From command 65536 on, the
  firmware echoes only the low 16 bits and no reply ever matches again; each
  command waits 1 s and fails until the driver is reloaded. The Deskbar
  polls the link (SIOCGIFMEDIA) every 2 s and each poll sends a `sta_info`
  query (`bwfm_update_nodes()`), so 65536 commands take about 36.4 h. While
  wrapped, key installs (group rekey), the link watchdog's rejoin, scans and
  every ioctl also fail or stall for 1 s each.
* **Fix:** wrap the id at 16 bits like Linux brcmfmac (`u16 reqid` in
  `bcdc.c`), `bwfm_proto_bcdc_next_reqid()`. The failure log now names the
  command and request id and is limited to the first 20 failures, then one in
  100 with the total; the duplicate "tx failed"/"txctl failed" lines are
  gone. `dev/ic/bwfm.c`. The same overflow is in OpenBSD's `bwfm.c`.

### Wi-Fi round trips never under 10 ms: the SDIO card interrupt never fires — pending
*Measured on test-07 (2026-12-06); adaptive poll in test-wifi-2026-12-06b, not yet flashed.*
* **Seen:** Wi-Fi only, fresh boot: `ping -i 0.2 -c 3000` to the gateway
  0 % loss but median 10.5 ms (min 2.1, p99 111, max 221 ms); a 64 MB HTTP
  download from a LAN host 87 s = 0.77 MB/s (~6 Mbit/s), SHA-256 correct;
  ping during the download stayed at 10.3 ms.
* **Why:** the in-band SDIO card interrupt never reaches the host: dw_mmc
  logs `host SDIO interrupt on (... 0 seen so far)` and its counter stays 0,
  and the bus manager logs `card interrupt found by polling INT_PENDING
  (0x02); the host SDIO interrupt did not fire`. RX is served only by the
  bwfm bus thread's 10 ms poll, hence the 10 ms floor. The Linux DT for this
  board has no `cap-sdio-irq` on mmc0 and a TODO for the out-of-band IRQ on
  GPIO21, so Linux polls here too. Why DAT1 never latches (SEPINT, pin mux,
  controller) is still open.
* **Fix (workaround):** as Linux's polled `sdio_irq_thread()`: poll again
  after 1 ms while frames move, back off by doubling to 10 ms when idle
  (`bwfm_sdio_poller()`, `dev/sdmmc/if_bwfm_sdio.c`). Idle cost unchanged.
  The real fix is the OOB host-wake interrupt on GPIO21 (needs the GPIO
  interrupt support) or a working in-band interrupt.

### A Wi-Fi network joined from the Deskbar is not joined again after a restart — pending
*Causes found by reading the code and on the board (2026-12-06/07); fixes
built, the last one not yet on a board.* The maintainer joined from the
Deskbar menu; after a software restart there was no
`/boot/system/settings/network/wireless_networks` and no rejoin. Three
causes, all upstream behaviour:
1. **The password dialog does not store the network unless asked.** In
   wpa_supplicant's `_SuccessfullyJoined()` (Haiku fork,
   `wpa_gui-haiku/main_haiku.cpp`) the keystore entry and
   `BNetworkRoster::AddPersistentNetwork()` (-> net_server -> the
   `wireless_networks` file) depend on `persistent` = true, i.e. "Store this
   configuration" ticked, and the box (`WirelessConfigDialog.cpp`) starts
   unticked. Beacon's rebuild ticks it by default.
2. **With OpenBSD wlan drivers the network was never stored even when
   ticked.** These drivers join through `IEEE80211_IOC_HAIKU_JOIN` (the
   kernel's net80211 does the WPA handshake), so wpa_supplicant has no
   interface of its own and `_SuccessfullyJoined()` runs with
   `interface == NULL`. At e952d309 (the source of HaikuPorts
   2.10.haiku.3-3) that path saved the password to the keystore and
   **returned before `AddPersistentNetwork()`**. Seen on the board
   (test-gpupresent-2026-12-07, 3-4 installed): joined with the box ticked,
   `keystore_database` was updated, no `wireless_networks`, and net_server
   reported 0 stored networks (`BNetworkRoster::GetNextPersistentNetwork()`,
   tool `~/beacon/local-build/wpa-persist_v2/tool/netlist.cpp`). The later
   upstream fork calls `AddPersistentNetwork()` there too; Beacon's
   rebuild 2.10.haiku.3-5 has the same change (checked: two call sites in
   `main_haiku.o` at -O0, one before).
3. **net_server never auto-joins with OpenBSD wlan drivers.** Stored
   networks are joined by `NetServer::_AutoJoinNetwork()`, which
   `AutoconfigLooper` starts only on a `B_NETWORK_WLAN_SCANNED`
   notification. The FreeBSD wlan glue sends it; the OpenBSD glue
   (`ieee80211_haiku.cpp`) had it under `#if 0`, so with broadcomfullmac,
   iwx/iwm (idualwifi7260), iaxwifi200, iprowifi3945 and aic8800 a stored
   network was never joined at boot (and `BNetworkDevice::Scan(true)` only
   returned on its timeout). Fix: `ieee80211_end_scan()` queues a task
   (`ic_haiku_scan_task`) that sends `B_NETWORK_WLAN_SCANNED`
   (`ieee80211_node.c`, `ieee80211.c`, `ieee80211_var.h`,
   `ieee80211_proto.h`, `ieee80211_haiku.cpp` in
   `src/libs/compat/openbsd_wlan/net80211/`). In test-gpupresent-2026-12-07.

The package (`data/beacon/packages/wpa_supplicant-2.10.haiku.3-5-riscv64.hpkg`,
patch and source tarball beside it) replaces the HaikuPorts package on
riscv64 (`BeaconAddWpaSupplicant` in `build/jam/DefaultBuildProfiles`).
**Pitfall:** packed on Linux from a plainly extracted tree, the package had
no Haiku file attributes and the Deskbar said "Application could not be
found"; the packing recipe that keeps them is in
`data/beacon/packages/README.md`.
Saving also needs `B_NETWORK_WLAN_JOINED` within wpa_supplicant's 15 s join
timeout (sent when net80211 sets the link up). Beacon's Disconnect, rejoin
watchdog and wrong-password changes never remove stored networks.
**To test:** join from the Deskbar with the box ticked, check that
`wireless_networks` exists, restart, and see the board rejoin by itself.

### Firmware roaming off
net80211 selects the BSS and runs the handshake; firmware roaming can change
the peer underneath it. We set `roam_off 1` (as air/OS does).

## Ethernet (Synopsys DesignWare EQoS `dwmac`, JH7110 gmac0)

### Link never reported up; unused gmac1 left powered; no DMA recovery — pending
* **Seen:** with `dwmac` in rv15-rv18, `/dev/net/dwmac/0: link down` once
  and never a link change; gmac1 attached as far as "DMA software reset
  stuck" and "no PHY answers on MDIO" and failed. First-boot panics in
  rv16/rv18 (both before the interface was opened) got dwmac dropped from
  rv19 on; never proven to be dwmac, and the stale-TLB and X512 MMU fixes
  (PTE A/D update, PTE race barrier) since then match those panics better.
* **Why:** (1) Haiku's ethernet module registers `ETHER_SET_LINK_STATE_SEM`
  and then only calls `ETHER_GET_LINK_STATE` when that semaphore is
  released, so a driver that reads the PHY only in `GET_LINK_STATE` never
  sees the link come up. (2) The Orange Pi RV has no PHY on gmac1 (mainline
  DT disables it; the vendor U-Boot DT enables it); a failed attach left its
  clocks open and its reset released. (3) A fatal bus error or stuck ring
  needed close/reopen; with the link down a full TX ring blocked the stack.
* **Fix:** a per-device watchdog thread (1 s): PHY poll + link semaphore,
  stall checks (DMA_DEBUG_STATUS0 RX/TX "stopped", TX OWN not cleared for
  3 s with link, fatal bus error) -> stop, DMA software reset, fresh rings;
  RX "suspended" re-arms the tail; one stats line per minute. Attach
  failure and uninit stop the DMA, assert the resets and gate the clocks the
  driver opened before the DMA memory is freed; a controller firmware left
  out of reset is held in reset before any clock is opened. TX returns
  `ENETDOWN` instead of blocking when the ring is full without link. X512's
  MIT `visionfive2` dwmac (2023) was reviewed and not used: it is a
  skeleton (`Start()` returns `B_ERROR`, no PHY setup, no cache
  maintenance, `SendData` unimplemented, RX uses the TX ring).
* **File:** `src/add-ons/kernel/drivers/network/ether/dwmac/` (README.md has
  the expected serial lines and test steps).

## Images, packages and services

### OpenSSH needs a `sshd` user; first-boot keys may not appear — confirmed
* The nightly/release profiles create the `party` group naming `sshd` but
  never the user, so sshd exits with "Privilege separation user sshd does
  not exist". Add it with `AddUserToHaikuImage` (`build/jam/DefaultBuildProfiles`).
* OpenSSH's post-install key script did not run on one first boot; our
  start script (`data/beacon/beacon-sshd`) now runs `ssh-keygen -A` itself.

### gcc in the nightly image was never installed — confirmed
The nightly image only copies gcc to the Installer's optional folder
(`_packages_`). To build on the board, add `binutils gcc make` and
`gmp mpfr mpc` (the image builder requires dependencies listed) as system
packages, and put `haiku_devel` in `system packages` instead of
`_packages_` (`build/jam/OptionalPackages`; adding it twice fails with
"would need to uninstall package haiku_devel"). `haiku_devel` names
`haiku` as its base package, so it only activates in the system folder.

### mmc_disk serial trace slows large writes — confirmed
Upstream builds `mmc_disk` with `TRACE_MMC_DISK` on: two synchronous
115200-baud lines per block request. Turned off; the empty `TRACE` must
be a statement (`do { } while (0)`) or an `if/else` breaks.

## Media kit

### `media_server` hang at boot: missing `libgame.so` — confirmed
* **Seen:** boot stuck at the splash (all icons lit); launch_daemon spinning;
  `QueryPort: write_port failed ... Bad port ID`.
* **Why:** `media_addon_server` needs `libgame.so`; the minimal image did not
  have it, so the add-on server never came up and media_server waited.
* **Fix:** add `libgame.so` (and `libmedia.so`) to the image.
  `build/jam/images/definitions/minimum`.

### `au_reader` sign-compare — confirmed
`au_reader.cpp` fails with `-Werror=sign-compare` on riscv64; cast fix.

### A hardware decoder add-on must not claim a format it may refuse; riscv64 had no MP4 reader (2026-12-04) — pending (compile-tested, not yet on a board)
* **Seen (reading the code):** the Media Kit gives a format to the first
  decoder that lists it — add-on directories in `find_paths` order, inside a
  directory the registration order, which on packagefs is package insertion
  order, not alphabetical (`AddOnManager::_FindDecoder()`, packagefs
  `Directory::AddChild()`). There is no priority field, and
  `MediaExtractor::CreateDecoder()` does not try another decoder when
  `Setup()` fails. Also: every `BMediaTrack` creates its decoder when a file
  is opened, so `Setup()` runs for duration probes too. And Beacon's riscv64
  images have no ffmpeg add-on, which is Haiku's only MP4/MKV reader, so
  MediaPlayer could not open `.mp4` files at all there.
* **Fix:** `src/add-ons/media/plugins/wave511_h264`: (1) list H.264 only
  when `/dev/video/wave511/*` answers ioctl v6/v7 and the firmware runs;
  (2) open the device lazily in the first `Decode()` (the driver allows one
  descriptor); (3) when the hardware cannot take a stream, load the ffmpeg
  add-on's decoder in-process, replay the chunks since the last key frame,
  drop pictures already shown; (4) a small MP4 reader that steps aside when
  the ffmpeg add-on is installed; (5) MediaPlayer ends at `B_RGB32` without
  an overlay (BViews cannot draw Y'CbCr bitmaps, and Be's `B_YCbCr420` is a
  packed format, not I420), so the driver copies into the add-on's aligned
  I420 planes (`GET_FRAME_PLANES`) and a threaded BT.709/601 conversion
  writes the caller's bitmap. Other projects with a hardware decoder add-on
  (air/OS nvdec, sunxi_cedar) can reuse (2) and (3).
* **Board, first run (2026-12-04, confirmed cause by reading the code):** the
  reader worked but MediaPlayer said "no decoder installed".
  `FormatManager::MakeFormatFor()` gives a NEW encoding on every call (it
  does not look for the same description), and the AddOnManager unloads an
  add-on after registering it, so static caches are lost. The reader, in
  the reloaded add-on, called `MakeFormatFor()` again and got an encoding
  the registered decoder did not match. Fix: look the description up with
  `BMediaFormats::GetFormatFor()` first and only make it when absent (the
  ffmpeg add-on avoids this by using `GetFormatFor()` in its reader). Same
  trap for anyone whose reader and decoder share an add-on, or who calls
  another add-on's `GetSupportedFormats()` (the fallback no longer does).
  Still open: two add-ons that both `MakeFormatFor()` one description get
  two encodings and `GetFormatFor()` returns either one.
* **Files:** `src/add-ons/media/plugins/wave511_h264/*`,
  `src/add-ons/media/plugins/Jamfile`; docs/beacon/WAVE511-DECODE.md
  "Media Kit add-on".

### Wave511 decoder core ran at 500 MHz: the CPU boost raised its divider; now 750 MHz like Linux (2026-12-04) — pending (compile-tested, not yet on a board)
* **Seen:** the Wave511 core clock (`wave511_vce`, SYS clock 72) is a /1../7
  divider of PLL0 (reset value 2). The firmware leaves PLL0 at 1.0 GHz, so
  the core runs at 500 MHz. Beacon's loader raises PLL0 to 1.5 GHz and keeps
  every PLL0 child at or below its old rate, so it moves this divider 2 -> 3:
  still 500 MHz. Linux mainline sets PLL0 to 1.5 GHz in jh7110-common.dtsi
  (`assigned-clock-rates`) and never touches the divider, so JH7110 boards
  on Linux decode at 750 MHz. RenkuOS PR #689 (ee02e81df5) caps the VPU at
  750 MHz "as in Linux" and measured 1080p H.264 at 5.40 ms/frame at
  687 MHz vs 6.55 at 458 and 7.77 at 344 MHz.
* **Rating:** the JH7110 datasheet (v1.61) clock-structure figure draws
  `clk_vdec_cclk` at 625 MHz and `clk_vdec_axi` / `bclk` at 409.6 MHz, and
  table 5-6 gives "Video Decoder 400 MHz" max. The 400 MHz line matches the
  bus clocks; Beacon has those at bus_root / 3 = 396 MHz and does not change
  them. The core clock limit follows what Linux and RenkuOS run (750 MHz),
  which is above the datasheet's drawn 625 MHz: if the board shows decode
  errors or hangs, set `vpu_clock_mhz 625` (it gives 500 MHz at PLL0
  1.5 GHz, the old rate) and report it.
* **Fix:** at attach, with the vpu_dec resets still held, the driver sets the
  divider to ceil(PLL0 / limit) (limit 750 MHz; PLL0 from the
  jh7110_clock_reset module, or read from the SYS syscon), gate off while
  writing. PLL0 and every other clock are not written. JH7110S (VisionFive 2
  Lite): unchanged unless the settings ask. Override:
  `~/config/settings/kernel/drivers/wave511_jh7110` with `vpu_clock_mhz <n>`
  (100..750, or 0 = leave as found). Syslog: `VCE clock: PLL0 1500 MHz
  (clock_reset), divider 3 -> 2, 500 -> 750 MHz`; every 600 decoded frames
  and at close: `stream timing (...): ... DEC_PIC x.xx ms/frame avg`.
* **Files:** `src/add-ons/kernel/drivers/video/wave511_jh7110/syscrg.cpp`
  (`set_vce_divider()`), `decode.cpp` (`stream_log_timing()`), `Jamfile`
  (libfdt for the JH7110S check).
* **Test:** compare `DEC_PIC` ms/frame on the same 1080p clip with
  `vpu_clock_mhz 500` and the default; check decode output (checksums) and
  the SoC temperature during a long 1080p playback.

### Wave511 streams fail with B_NO_MEMORY after a day of use: one ~94 MiB contiguous area (2026-12-04) — pending (compile-tested)
* **Seen:** after many Netfarer/YouTube sessions (some processes killed with
  a stream open) every stream failed: `stream: sequence failed: Out of
  memory (reason 0x0)`; the one-shot test on a 320x180 clip failed at stage
  7 (frame allocation, task buffer 24310160 bytes). Earlier the same day
  the same tests passed.
* **Why:** the decoder put the task buffer (~23 MiB at every picture size)
  and every frame buffer in ONE `B_32_BIT_CONTIGUOUS` area: ~94 MiB at
  1080p, ~55 MiB at 720p, 24 MiB even for 320x180. Haiku cannot move pages,
  so after long use one free run that long below 4 GiB may not exist.
  Reading the stream paths found no leak (teardown in the `free` hook also
  covers killed teams); the one-shot `WAVE511_DECODE_TEST` did leak: after
  a firmware timeout it kept its areas (the VPU may still write them) but
  released the decoder, so every further timeout leaked another set.
* **Fix:** task buffer and each frame buffer are separate areas (largest run
  = task buffer); the test keeps the decoder busy until reboot after such a
  timeout; DMA bytes/areas held by the driver are counted and logged at
  open, sequence, close and on every failed allocation, so the next boot
  shows leak vs fragmentation. The media add-on also asks for fewer frames
  (queue 2) and a 1 MiB ring.
* **Files:** `src/add-ons/kernel/drivers/video/wave511_jh7110/decode.cpp`
  (`dma_create()`, `dma_delete()`, `stream_free_frames()`,
  `stream_seq_result()`, `stream_teardown()`, end of the decode test).
* **Note (2026-12-04 evening):** this fix is commit b1bb056530, but the
  working tree's `decode.cpp` had been put back to the v0.5.2 tag copy
  (about 14:14, during the release build) and stayed so; images built from
  the tree after that (incl. test-shutdown-2026-12-04) did NOT have it (no
  "driver DMA" lines in the syslog). Re-applied in the tree with the entry
  below.

### Wave511: after a client is killed, every later stream fails with B_NO_MEMORY — not a leak, contiguous memory (2026-12-04) — pending (compile-tested)
* **Seen:** Orange Pi RV, image test-shutdown-2026-12-04. Netfarer played a
  720p H.264 clip on the Wave511; that Netfarer was killed with `kill -9`
  with the stream open; the next Netfarer fell back to software:
  `stream: instance open ...` then
  `vm_page_allocate_page_run(): Failed to allocate run of length 14450
  (0 785920) in second iteration` and `stream: sequence failed: Out of
  memory (reason 0x0)`. Every later stream failed until a power cycle.
* **Why (from the board, read-only):** the killed stream was torn down
  properly: the `free` hook runs when the dead team's descriptor goes
  (`wave511_free()` -> `stream_teardown()`: abort in flight,
  `DESTROY_INSTANCE`, delete areas); no "keeping DMA areas" error, so the
  busy-until-reboot path did not fire; the next `STREAM_OPEN` (one
  descriptor only) and `CREATE_INSTANCE` worked; and `listarea 1` later
  shows no `wave511 stream` area at all. What failed is the next INIT_SEQ
  allocation: 14450 pages = 56 MiB physically contiguous below 4 GiB (task
  buffer + 11 frames in one area), and the kernel could not find such a
  run even after stealing cached pages. The 8 GiB board has only 3 GiB
  below 4 GiB; while the browser ran, the kernel added wired 8 MiB slab
  areas (five between the two streams in the log) and the browser's pages
  filled the run the first stream had freed, so no run that long came back
  until reboot. Linux's wave5 avoids this with CMA (a reserved region from
  which contiguous runs can always be had).
* **Fix:** (1) separate areas for task buffer and each frame (b1bb056530,
  re-applied): largest run ~23 MiB instead of 56-94 MiB. (2) A stream's
  areas are parked when it closes, after the instance is destroyed, and
  the next stream takes them (smallest parked area that fits, up to 160
  MiB parked): once one stream got its memory, play / kill / play reuses
  the same pages and does not need a new contiguous run. If a needed size
  is not parked and cannot be allocated, the parked areas are freed and it
  is retried once. Areas a wedged instance may still own are never parked.
  The parked areas are freed when the driver unloads. Syslog lines now say
  how much the driver holds and how much of it is parked.
* **Cost:** after the first hardware stream the driver keeps up to 160 MiB
  (55 MiB at 720p) pinned below 4 GiB until reboot or driver unload.
* **Files:** `src/add-ons/kernel/drivers/video/wave511_jh7110/decode.cpp`
  (`dma_get()`, `dma_put()`, `dma_cache_flush()`, `stream_free_frames()`,
  `stream_teardown()`, `stream_open()`, `stream_seq_result()`,
  `wave511_stream_shutdown()`), `decode.h`, `kernel_interface.cpp`
  (`wave511_uninit_driver()`).
* **Reusable:** any Haiku-family driver that needs large contiguous DMA
  buffers per session (camera, video, display overlay): keep them across
  sessions instead of asking the VM for a long run every time.

### Overlay and Wave511 lose their contiguous memory after hours of use: boot-reserved DMA pool (CMA-like) (2026-12-05) — pending (compile-tested)
* **Seen:** Orange Pi RV (8 GiB, 3 GiB below 4 GiB), image
  test-renku-2026-12-04, after hours of Netfarer:
  `vm_page_allocate_page_run(): Failed to allocate run of length 3060 (0
  785920) in second iteration`, then `dc8200_overlay: ERROR: pool:
  create_area failed: Out of memory` (repeated). 3060 pages = the overlay's
  12 MiB pool; Wave511 needs a 23 MiB task buffer and ~100 MiB per 1080p
  stream, also contiguous below 4 GiB.
* **Why:** Haiku never moves pages. Wired slab areas and user pages spread
  over low memory, so after long uptime no free run of 12-23 MiB exists
  below 4 GiB until reboot. Wave511's parking (entry above) only helps once
  a first stream got its memory, and the overlay and Wave511 could not share
  it. Linux uses CMA for this.
* **Fix:** the kernel reserves one contiguous region below 4 GiB at the
  start of `main2()`, before drivers and userland run (256 MiB with >= 3.5
  GiB RAM, 160 MiB >= 1.5 GiB, 96 MiB >= 768 MiB, only on FDT root
  `starfive,jh7110*`; driver settings file `beacon_dma_pool`, `size_mib N`,
  0 = off; max a quarter of low RAM). Dedicated pages, handed out by a
  private built-in module `generic/beacon_dma_pool/v1` (alloc/free/stats;
  best fit from the bottom, long-lived blocks at the top; `CLEAR` flag; KDL
  `dmapool`). `dc8200_overlay` takes its streaming pool (long-lived,
  cleared before userland can clone it) and stage-1 picture from it;
  `wave511_jh7110` takes every DMA buffer from it and returns pool blocks
  straight to the pool at stream close (only fallback areas are still
  parked). No pool or pool full: `create_area(B_32_BIT_CONTIGUOUS)` as
  before. No public header or ABI change.
* **Files:** `src/system/kernel/vm/beacon_dma_pool.cpp` (new),
  `headers/private/kernel/vm/beacon_dma_pool.h` (new),
  `headers/private/drivers/beacon_dma_pool.h` (new),
  `src/system/kernel/main.cpp`, `src/system/kernel/module.cpp`,
  `src/system/kernel/vm/Jamfile`,
  `src/add-ons/kernel/drivers/graphics/dc8200_overlay/dc8200_overlay.cpp`
  (`contiguous_alloc()`, `contiguous_free()`, `ensure_pool()`,
  `show_overlay()`, `uninit_driver()`) and its `Jamfile`,
  `src/add-ons/kernel/drivers/video/wave511_jh7110/decode.cpp`
  (`dma_pool()`, `dma_create()`, `dma_delete()`, `dma_put()`,
  `wave511_stream_shutdown()`). Design and test: `docs/beacon/DMA-POOL.md`.
* **Test:** boot log `beacon_dma_pool: 256 MiB at ...`; overlay log
  `pool: ... (Beacon DMA pool)`; hours of Netfarer with repeated hardware
  video open/close (and `kill -9` with a stream open) and
  `dc8200_overlay_test stream`: no pool failure or fallback lines, and
  `stream: closed; driver DMA` returns to the same value each time.
* **Reusable:** any Haiku-family kernel on SoCs without an IOMMU (camera,
  video, display, JPEG): reserve early, sub-allocate, fall back to
  `create_area`.

## Translators

### riscv64 `__swap_float()` ignored its argument: JPEG/GIF decodes crashed (2026-12-05) — cause confirmed on the board (Orange Pi RV); libroot fix built, pending in an image
* **Seen:** Tracker died with a JPEG wallpaper (rv27, "JPEGTranslator crashes on riscv64"). On the board, `BTranslationUtils::GetBitmap()` crashes for every JPEG (baseline, progressive, gray, CMYK, the rv27 EXIF wallpaper) and every GIF, in `memcpy` called from `BBitmapStream::WriteAt()`, fault address 0x68020000. `translate in.jpg out bits` works, PNG/TGA/PSD/WebP work.
* **Why:** `src/system/libroot/os/arch/riscv64/byteorder.S` swapped the integer register `a0` and returned. riscv64 Haiku uses the LP64D ABI: a `float`/`double` argument and result are in `fa0`, so `__swap_float()`/`__swap_double()` returned their argument unchanged and `B_HOST_TO_BENDIAN_FLOAT()` was a no-op. JPEG/GIF/BMP translators write the `TranslatorBitmap` bounds with that macro; `BBitmapStream` swaps them back with `swap_data()` (a real byte swap), gets bounds of ~1e-38, allocates a 1x1 bitmap and copies the whole picture into it. PNG/TGA/PSD fill the header another way, which hid the bug. Not JPEG and not libjpeg-turbo.
* **Fix:** `fmv.x.w`/`fmv.x.d` the value into `a0`, swap, keep the high word for floats, `fmv.w.x`/`fmv.d.x` back. Same symbols and signatures. Verified on the board by linking the fixed functions into a test program (they pre-empt libroot's): all JPEG variants and GIF decode (1168x784 EXIF JPEG in 115 ms). New Beacon translators (SVG, FFmpeg images) write the header with an explicit bit-pattern swap so they work on either libroot.
* **Reusable:** any LP64D port that copied the rv8 integer bswap routines for the float swap helpers (check every `__swap_float` written in assembly on a hard-float ABI). Symptom: translator bitmaps with tiny or zero bounds.
* **Files:** `src/system/libroot/os/arch/riscv64/byteorder.S`; test tools `~/beacon/local-build/media-tools_v1/` (`swaptest`, `mediaprobe`, `wtrace`).

### The FFmpeg media add-on was silently missing on riscv64 (2026-12-05) — confirmed on the board (userland: add-on + libs from a RAM file system)
* **Seen:** MediaPlayer on Beacon only played `.au`/raw WAV; no MP4/MKV/MP3 reader.
* **Why:** `build/jam/BuildFeatures` enables the `ffmpeg` feature only for `ffmpeg6_devel`. riscv64 build-packages have `ffmpeg 4.3-2`, so the feature was "unavailable" and `ffmpeg@ffmpeg` dropped out of the image without an error. HaikuPorts' riscv64 `ffmpeg-4.3-2` also needs `libssl.so.1.1`, which the image (OpenSSL 3) lacks.
* **Fix:** riscv64 falls back to `ffmpeg_devel` 4.3 for headers/link (the add-on still has its `LIBAVCODEC_VERSION_MAJOR < 60` paths). The image ships Beacon's build of the same version (`ffmpeg 4.3-3`: same sonames and provides; `h264_wave511` hardware H.264 with software fallback; libdav1d for AV1; no OpenSSL). Build and package scripts: `~/beacon/local-build/ffmpeg-media_v1/tools/`.
* **Also:** `AVCodecDecoder.cpp` used FFmpeg 5/6-only API unconditionally (`ch_layout`, `swr_alloc_set_opts2`, `AV_FRAME_FLAG_INTERLACED`), so the add-on did not compile against 4.3 at all. Added `BEACON_OLD_FFMPEG_API` branches (`channels`/`channel_layout`, `swr_alloc_set_opts`, `interlaced_frame`).
* **Board result:** 22 video files (H.264, HEVC, AV1, VP8, VP9, MPEG-2, MPEG-4/Xvid, Theora, WMV2, ProRes, MJPEG, FLV1, GIF) and 12 audio formats decode through `BMediaTrack`; 720p software decode: H.264 52 fps, HEVC 44 fps.

### FFmpeg 4.3 against dav1d 1.x (2026-12-05) — confirmed (AV1 webm/mp4 decode on the Orange Pi RV)
* **Why:** dav1d 1.0 (API 6) replaced `n_frame_threads`/`n_tile_threads` with `n_threads` + `max_frame_delay`; FFmpeg 4.3's `libdav1d.c` no longer compiles.
* **Fix:** `#if DAV1D_API_VERSION_MAJOR >= 6` branch that sets `n_threads` (and `max_frame_delay = 1` for low-delay), as FFmpeg 5.0 did; `DAV1D_MAX_TILE_THREADS`/`DAV1D_MAX_FRAME_THREADS` (gone in dav1d 1.x, still used by the option table) get fallback defines. Patch `ffmpeg-4.3-libdav1d-api7.patch`. dav1d 1.5 has RISC-V vector assembly, so the K1 (RVV 1.0) boards get fast AV1 without more work.

### New image translators: SVG (nanosvg) and "FFmpeg images" (2026-12-05) — confirmed on the board (SVG; TIFF, JPEG 2000, DDS, EXR, XPM via FFmpeg)
* `src/add-ons/translators/svg`: SVG -> B_RGBA32 with nanosvg (zlib licence, copied unchanged; `THIRD_PARTY.md`). Paths, shapes, gradients, transforms, viewBox; no `<text>`. Board: the Haiku logo SVG (683x178, gradients) renders in 12.6 ms.
* `src/add-ons/translators/ffmpeg_image`: one translator for TIFF, JPEG 2000, DDS, OpenEXR, XPM, DPX, JPEG-LS, PAM/PBM, PICT, Sun raster, XWD and 16-bit PCX through the system FFmpeg (dynamic, LGPL). Only FFmpeg's image "pipe" demuxers are accepted (no video/audio claimed); quality 0.3 so native translators win. Probe reads at most 64 KiB.
* QOI: the HaikuPorts `qoitranslator` package (BSD-2) goes into the image.
* Not covered: 1-bit PCX (FFmpeg 4.3 rejects it), Radiance HDR (no decoder in 4.3).
* Both Beacon translators write the `TranslatorBitmap` header with an explicit byte swap of the float bit pattern, so they are correct even on a libroot without the `__swap_float` fix.
* **Reusable:** both directories depend only on libbe/libtranslation (and FFmpeg for the second); they drop into any Haiku-family tree.

### Wave511 HEVC: FFmpeg side ready, driver patch waiting (2026-12-05) — FFmpeg side confirmed (falls back to software on the current driver); driver patch compile-tested out of tree only
* `hevc_wave511` (FFmpeg) is the H.264 wrapper with codec HEVC: `hevc_mp4toannexb`, software `hevc` fallback, Main/8-bit only (Main10 and other profiles go straight to software). Drivers that only know H.264 refuse `WAVE511_CODEC_HEVC` (2) at `STREAM_OPEN` with `B_BAD_VALUE`, and the wrapper falls back to software, so it is safe before the driver change.
* Driver change (`~/beacon/local-build/wave511-hevc_v1/wave511-hevc-driver_v1.patch`, not applied while the clock work is in the driver): `WAVE511_CODEC_HEVC = 2` in `wave511_ioctl.h`; the session remembers the codec; the instance is created as `W_HEVC_DEC` (0x00) instead of `W_AVC_DEC` (0x02); the sequence-change enable/notification mask adds the profile-change bit (5) for HEVC. Register facts from the Chips&Media Wave5 programming model as used by the Linux `wave5` driver, paraphrased (docs/beacon/WAVE511-LINUX.md).

### Wave511 wrappers fall back to software on a long-running board: no contiguous stream task buffer (2026-12-05) — seen on the board; fix belongs to the driver / DMA pool
* **Seen:** Orange Pi RV, test-renku-2026-12-04 up for days: every `h264_wave511`/`hevc_wave511` stream opened, then `dma: wave511 stream task: 23744 KiB contiguous below 4 GiB failed: Out of memory (... free memory 7.4 GiB, maybe fragmented)`; the wrapper switched to software (correct output, CPU speed).
* **Why:** the stream task buffer is sized for the 1920x1920 maximum and must be one physical run; see the boot-reserved DMA pool entry above.
* **Change (FFmpeg side):** the wrappers now pass the stream's coded size as `max_width/max_height` in `WAVE511_STREAM_OPEN` (driver logs `max 1280x720`), so drivers that size buffers per stream can ask for less. The current driver sizes the task buffer independently of it; that needs a driver change (or the DMA pool).

### VideoWallpaper: video under the desktop on the DC8200 overlay (2026-12-05) — built, pending
* `src/apps/videowallpaper`: decodes with the Media Kit (B_YCbCr422), writes frames into the overlay driver's uncached YUY2 buffers and shows them full screen in colour-key mode *under* the desktop (key RGB 16,0,16). The Desktop gets the key colour and no picture (saved and restored, also after a crash), so Tracker and app_server draw icons and windows as usual and nothing on the CPU composites per frame. Decode thread at B_LOW_PRIORITY, paced by time stamps; pauses when a window covers 85 % of the screen, during the screen saver, and at 68 C (resumes below 63 C). Start: `VideoWallpaper <file>`, stop: `VideoWallpaper --stop`; login job in `data/launch/user`.

### Tracker thumbnails for video (2026-12-05) — built, pending
* Tracker (`src/kits/tracker/Thumbnails.cpp`) made thumbnails only for `image/*` through translators. Beacon also accepts `video/*`: `BMediaFile` decodes one frame at ~10 % of the duration into B_RGB32 (alpha forced opaque), and it goes through the existing scaling, icon cache and `Media:Thumbnail` WebP attribute path. libtracker now links libmedia (a NEEDED entry; no exported symbol or class layout changed).

## Audio

* JH7110 PWM-DAC (3.5 mm) and I2S TX0 → HDMI audio, one device with an
  on-the-fly Output selector: see
  `src/add-ons/kernel/drivers/audio/pwmdac_jh7110/README.md` and
  `HDMI_AUDIO_PLAN.md`. Known: timer feeder sometimes runs up to 30 ms late
  (audible pops); DMA is the planned fix.

### Choosing headphones vs HDMI from the Deskbar volume icon; no jack-detect line on any JH7110 board (2026-12-07) — pending (desklink + hmulti_audio built, RC2 board check open)
* **What:** right-click the Deskbar speaker: an "Output" submenu lists the outputs of the system audio device with a check mark on the current one (Headphones / HDMI on `pwmdac_jh7110`). Choosing one switches while playing and is kept across reboots by the driver's settings file. `src/bin/desklink/MediaReplicant.cpp` (`_AddOutputMenu()`, `_SetAudioOutput()`); notes in `AUDIO.md`.
* **How (no new API):** the driver's `B_MULTI_MIX_MUX` control named "Output" becomes a discrete `B_INPUT_MUX` parameter "Output" in the hmulti_audio node. desklink takes the node from `BMediaRoster::GetAudioOutput()`, reads the item list and value from its parameter web and sets the value with `BParameter::SetValue()`, the same path as the pop-up in Media preferences. Devices without such a parameter get no submenu. Binary compatibility: only desklink changed; no header, class layout or exported symbol.
* **Gotcha (reusable):** hmulti_audio turns any discrete control with two items or fewer into an on/off switch. It writes and reads `multi_mix_value.enable` (a `bool` in the union), not `.mux`. A two-way mux driver must read `value.mux & 0xff` on SET_MIX (the upper bytes can be stale) and return the index in `mux` on GET_MIX (low byte = `enable`). `pwmdac_jh7110` already does both.
* **No auto-switch:** no JH7110 board here has a headphone-detect signal. VisionFive 2 V1.2A schematic: jack J4 (5-pin PJ322-style) carries only HP_L/HP_R from GPIO33/34 via RC filters; its switch pins go to no GPIO, and the GPIO table lists only GPIO33/34 for audio. The PWM-DAC "codec" in every DT (vendor, mainline VF2, Orange Pi RV) is a dummy `linux,spdif-dit` with no `hp-det-gpios`. The VF2 Lite has no jack. Orange Pi RV: DT only (`&pwmdac { status = "okay"; }`), schematic not checked. Plug/unplug switching needs a board revision with a detect line, or a codec HAT such as the WM8960 (that DT only names the "Headphone Jack" widget, still no detect GPIO).
* **Stale add-on copy (fixed, same day):** hmulti_audio saves its own copy of parameter values only when the node is destroyed (clean media_server quit or shutdown) and replays it at the next start. After a power cut that older copy would override the driver's file and undo the user's last choice. Fix: `MultiAudioNode::_DriverKeepsParameter()` skips the replay for the "Output" `B_INPUT_MUX` of devices under `/dev/audio/hmulti/pwmdac/`, so the driver's settings file decides. Other parameters and other drivers replay as before. Add-on-internal only: a private non-virtual method and a `MultiAudioDevice::Path()` inline. `src/add-ons/media/media-add-ons/multi_audio/MultiAudioNode.cpp`, `MultiAudioNode.h`, `MultiAudioDevice.h`.

### JH7110 HDMI audio played at half speed (I2S TX0 at 32 fs) (2026-12-04) — confirmed (Orange Pi RV, 0.6: measured 48223-48317 Hz on HDMI, sounds right by ear)
* **Seen:** Netfarer/YouTube over HDMI "slow, low pitched, crackly, breaks"; the jack on the same stream sounds right. Syslog: `stats (hdmi)` ~24169 Hz measured (= 48339.8 / 2) in every window, also on rv37 (2026-11-20, before the CPU boost; the "normal pitch" check then was by ear). Jack: 48339 Hz.
* **Why:** the HDMI sink clocked the DesignWare I2S TX0 at 32 fs (bclk = mclk / 8, lrck_mst = bclk_mst / 32, 16 bit clocks per channel). The FIFO then drains at half the LRCK: frames per window = TXFE refills x 4 and some ticks find the FIFO above threshold, so the FIFO was full and the feeder was not the limit. Linux (StarFive's upstream `dwc-i2s.c`, `jh7110_i2stx0_clk_cfg()`) and the chip's reset values use 64 fs: bclk = mclk / 4, lrck_mst = bclk_mst_inv / 64, CCR 0x00. Not the CPU boost: audio_root hangs off PLL2 and the boot clock dump is identical with and without it.
* **Fix:** 64 fs / bclk_mst_inv / CCR 0x00 by default (`I2sHdmi.cpp`, `Engine.cpp`); old setup via `i2s_bclk_fs 32`; the driver prints an ERROR when a sink drains at the wrong rate with few underruns.
* **Reusable:** on the JH7110 (and likely other DW I2S slaves fed by a CRG LRCK) use 64 fs for S16, not data width x 2.

### Kernel dprintf() stalls a CPU ~87 us per character (serial debug on) (2026-12-04) — confirmed from logs
* **Seen:** audio feeder `max late` ~29 ms in windows where the 330-character stats line was printed; 8-22 ms stalls from other drivers' lines (jack too).
* **Why:** `debug_output()` writes to the polled 8250 UART (115200 baud) with interrupts off under `sSpinlock`; other CPUs that dprintf meanwhile spin with interrupts off. A timer-fed 16-frame FIFO (0.35 ms) underruns.
* **Fix (audio driver):** stats only for the first window after start/switch, on a wrong rate, on new underruns (max once a minute), at stop (`stats_s <n>` for the old behaviour). Kernel-wide (open): asynchronous serial output, or boot without serial debug output on user images; DMA for audio.

## Web browser

### HaikuWebKit 1.10.0 + WebPositive on riscv64 — confirmed
WebPositive runs on the Orange Pi RV (C_LOOP JavaScript, no JIT/Wasm/WebGL).
Full write-up, patch and package definitions: [WEBKIT.md](WEBKIT.md). Key
points for other ports: Haiku riscv64 `MachineContext.h` mapping (`vregs
x[n-1]` = xn, then `pc`); `PlatformEnable.h` forces WebAssembly on riscv64
even with C_LOOP; plain `-I/system/...` paths are not sysroot-relative when
cross-compiling; GL/EGL must be optional without Mesa. Haiku's riscv64
build-packages snapshot is too old for WebKit's dependencies; the image
builder needs a locally generated HaikuPorts index (`RepositoryRules`) and
rejects packages whose vendor is not "Haiku Project" in that index.

### Netfarer (Firefox 160) JIT: misaligned loads trap to firmware on the U74 (2026-12-04) — confirmed on the board (Orange Pi RV)
* **Seen:** some JS operations cost ~500 ns each instead of a few ns: comparing a string to a constant (`s === "example"`), `obj[key]` with a non-atom key, `DataView` reads at odd offsets.
* **Why:** SpiderMonkey's riscv64 backend reports `SupportsUnalignedAccesses() == true` and `SupportsFastUnalignedFPAccesses() == true`, so its `load/store*Unaligned` helpers are plain `lw/ld/sw/sd`, Ion's DataView path loads directly, and the inline string-vs-constant compare reads 8/4 bytes at character offsets. The SiFive U74 has no misaligned access in hardware; each one traps to OpenSBI, which emulates it (~500-700 ns). Clang's C/C++ code is safe: `riscv64-unknown-haiku` does not enable `+unaligned-scalar-mem`, so `memcpy`-style reads become byte loads.
* **Fix:** the `*Unaligned` helpers use byte loads/stores (`loadBytewiseAny`/`storeBytewiseAny`), `SupportsFastUnalignedFPAccesses()` returns false, Ion's DataView fast path only covers 1-byte types on riscv64, and `branchIfNotStringCharsEquals` compares one character at a time on riscv64. Board, 1 GHz, ns per op: string compare 560 -> 50, `obj[nonAtomKey]` 840 -> 170, misaligned `getFloat64` 780 -> 40. Patch `beacon-ion-0003-riscv64-unaligned-helpers-bytewise.patch` (on top of 0001, which did the same for Baseline Interpreter operand reads and irregexp). The integer DataView part (`CodeGenerator.cpp`) is built but not yet measured on the board.
* **Reusable:** any SpiderMonkey/V8-style JIT on cores without hardware misaligned access (U74, U54, many embedded RISC-V parts). A quick check from userland: time a loop of `lw` at an odd address (~500 ns means firmware emulation).

### Netfarer (Firefox 160) JIT: quadratic branch chains in the riscv64 assembler made YouTube take 4 minutes (2026-12-04) — confirmed on the board (Orange Pi RV, 1.5 GHz)
* **Seen:** the YouTube watch page took 234-254 s to finish loading; one content-process main thread sat at 100% CPU the whole time while the JS helper threads were idle.
* **Why:** a thread sampler built on the debug nub (stop thread, read registers and stack, continue; no kernel profiler) put 97% of samples in `Assembler::jumpChainGetNextLink`, called from the Baseline compiler for the shared `postBarrierSlot_` label. Uses of an unbound label form a chain through the branch instructions. When the newest use is out of short range (jal ±1 MB, conditional branch ±4 KB), `branchOffset()` walks the whole chain and appends the new branch at the tail without moving the head, so every later use of that label walks the chain again: O(n^2). On ARM64 the same logic rarely triggers (128 MB range).
* **Fix:** `MacroAssemblerRiscv64::UseShortBranch` picks the long form (auipc+jalr) when the label is unbound and its newest use is out of short range; the long branch reaches the head and is inserted at the front (O(1)). Board: YouTube load-stop 252 s -> 44.5-46.7 s; a 110 000-element array literal test 29.7 s -> 2.1 s with identical results. Patch `beacon-ion-0004-riscv64-label-chain-no-quadratic.patch`.
* **Reusable:** any port with short branch ranges that uses the vixl-style linked label chains (riscv64, loong64-like backends). Symptom: one thread pegged inside the JIT compiler on big scripts.

### Haiku libroot `memcpy` falls back to a byte loop when source and destination alignments differ (2026-12-04) — slowness measured on the board; OS fix pending (built, host + qemu tested)
* **Seen:** the generic riscv64 `memcpy` (`src/system/libroot/posix/string/arch/generic/generic_memcpy.c`) copies 220-230 MB/s whenever `src` and `dst` have different alignment mod 8 (6-7x slower than its aligned case); it was the top function on Netfarer's parent main thread (6%). The same pattern was in musl `memmove.c` (byte loop unless the alignments match), the generic `memcmp.c` (byte loop unless both are 8-aligned) and `strcmp.c` (byte loop unless both are 4-aligned). The kernel used the same `generic_memcpy.c`, so `user_memcpy()`/`user_memset()` (setjmp + `memcpy`, `arch/generic/user_memory.h`) and every kernel copy had it too, and so did the EFI boot loader and `runtime_loader`.
* **Why:** the SiFive U74 (JH7110) has no misaligned access in hardware; a misaligned `ld`/`sd` traps to OpenSBI (~500-700 ns), so portable code that cannot assume misaligned access falls back to bytes.
* **Fix (in the OS, replaces the Netfarer `mmapfix_fastmem` preload):** new riscv64 cores in `src/system/libroot/posix/string/arch/riscv64/beacon_string_riscv64.h` (plain C, RV64GC, MIT): align the destination, then 8x-unrolled aligned 8-byte copies; when the source alignment differs, aligned source loads are shifted and merged (`(prev >> 8k) | (next << (64-8k))`), never a misaligned access. `memmove` copies backward with the same scheme when needed; `memcpy` is `memmove` (one compare up front), so programs that relied on the old forward-copying `memcpy` with overlapping buffers keep working. `memset` uses aligned unrolled 8-byte stores; `memcmp` compares words (shifted for mismatched alignment); `strcmp` compares words for any alignment pair, loading the next word only after the bytes already held were checked for the NUL, so no load ever crosses into a page the string does not reach. Wired into libroot (`riscv64_*.c` in that directory; generic `memcmp.c`/`strcmp.c` and musl `memmove.c` left out for riscv64), the kernel (`src/system/kernel/lib/arch/riscv64/Jamfile`, `src/system/kernel/lib/Jamfile`), `runtime_loader` and the EFI boot loader (`src/system/boot/Jamfile`). libroot's exported symbols and versions are unchanged. musl `strlen`/`memchr`/`strchr`/`strcpy` already use aligned-only word reads (or bytes) and were left as they are. Design notes and board commands: [fastmem-riscv64.md](fastmem-riscv64.md).
* **Tests:** `src/tests/system/libroot/posix/string/riscv64_fastmem_test.c` (every src/dst alignment 0-15, sizes 0-1024 plus large, guard bytes, overlaps in both directions, data ending before a `PROT_NONE` page) passes on x86_64 (gcc -O0/-O2/-O3, clang + UBSan) and under qemu-riscv64 (gcc 13 and clang 19 riscv64 code). Board speed: pending (the Netfarer preload of the same idea was 4-7x faster in the mismatched cases).
* **Build note:** jam does not re-merge a `MergeObject` when a source is only removed from its list; delete the stale merged objects once (`posix_string.o`, `posix_musl.o`, `posix_musl_string.o`, `kernel_lib_posix.o`, `kernel_lib_posix_arch_riscv64.o`, `boot_libroot_*.o`, `libruntime_loader*.a`) or the link fails with duplicate `memmove`/`memcmp`/`strcmp`.
* **Reusable:** any OS or libc on cores without fast misaligned access (U74, U54, many embedded RISC-V and older ARM parts). The header has no Haiku dependencies.

### Netfarer: uBlock Origin holds every request for ~18 s on the first launch of a profile (2026-12-04) — confirmed on the board
* **Seen:** right after a fresh profile starts, one request stalls for 17-19 s (the HTTP log shows `nsHttpChannel::Suspend called from script: WebRequest.sys.mjs`).
* **Why:** uBO's blocking `webRequest` listener cannot answer while its extension process compiles the 8 bundled filter lists (~18 s at 1-1.5 GHz). The uBO setting `suspendUntilListsAreLoaded=false` does not help. From the second launch on, uBO loads its "selfie" cache and the stall is gone (warm per-request overhead is small).
* **Note:** this is not what makes YouTube slow. A warm YouTube load spends ~3.5 min in the content process with no network traffic (investigation ongoing).

## Clock wrong after every boot (no battery-backed RTC)

*Confirmed (Orange Pi RV, 2026-11-25).* Boards without a battery-backed clock
start at a wrong date, and HTTPS then fails ("SSL peer certificate ... not
OK"). Haiku's boot-time NTP job (`data/launch/user`, `update-time`) only runs
if `~/config/settings/networktime settings` exists with "synchronize at boot",
and a fresh install has no such file, so it never ran. The default time zone
was GMT.

Fix: the job now always runs `Time --boot-update`, which skips only if the user
has turned "synchronize at boot" off, and retries for about two minutes while
Wi-Fi and DNS come up (`src/preferences/time/Time.cpp`). The default time zone
is America/New_York when none is saved (`src/kits/locale/LocaleRosterData.cpp`,
`src/servers/launch/InitRealTimeClockJob.cpp`). The earlier Time crash in
`nsdispatch` did not reproduce from the command line once the clock was close.

## Kernel panic "Failed to acquire spinlock" (fault in the trap entry code)

*Pending (rv61, 2026-11-25).* The SiFive U74 does not set a page's
accessed/dirty bits in hardware: the first access to a page with them clear
faults. Kernel mappings were made with the bits clear, so the first write to a
new kernel stack page could fault inside `SVec`/`SVecU` while they push the
trap frame. The nested trap overwrites `sepc`/`scause`/`stval`/`sstatus` of the
trap being entered, the original trap is lost, and the kernel then treats a
kernel fault as a user fault (deadlock in `send_signal_to_thread`).
Fix taken from **RenkuOS** (PR #523 by atomozero, MIT): kernel mappings get the
accessed/dirty bits up front (`RISCV64VMTranslationMap::Map()`), and a fault in
the trap entry code now panics with a clear message (`arch_int.cpp`). Beacon
also drops stale TLB entries for the incoming thread's kernel stack at every
context switch (`arch_thread.cpp`).

## Boot screens noisy, desktop white at first (JH7110 display not cache coherent)

*Pending (rv61).* The JH7110 display controller reads DDR behind the L2 cache,
so pixels written through the cached memory port show up late or as noise.
The same DDR is mapped uncached at 0x4_4000_0000 (JH7110 TRM table 2-4). Fix
taken from **RenkuOS** (PR #490 by atomozero, MIT): the EFI loader hands the
kernel the frame buffer through that alias (`gFrameBufferAliasOffset`,
`arch_dtb.cpp`, `video.cpp`). Beacon's periodic ccache flusher is skipped when
the frame buffer is uncached (`arch_platform.cpp`), and the display-replay code
programs the controller with the real DDR address (`arch_start.cpp`).

## Wi-Fi (BCM43456 via bwfm) drops after idling and never reconnects

*Pending (rv61).* With fast power saving, the link dropped after the board sat
idle, and the driver logged no LINK/DEAUTH event; idle pings were 200 ms to
1 s. Fix (`broadcomfullmac/dev/ic/bwfm.c`, `dev/sdmmc/if_bwfm_sdio.c`): power
saving off (CAM), plus a link watchdog that rescans and rejoins when net80211
is in RUN but nothing has been received for 3 minutes.

## Restart hangs ("pmic_ops: cannot read pmic power register")

*Pending (fix in arch_jh7110_restart.cpp, first image test-restart-2026-12-04,
not yet on a board).* A software restart or power-off on JH7110 boards stops
everything, then the board firmware fails to reset the board through the PMIC
and the board hangs until power-cycled. **It has never worked on Beacon:**
VisionFive 2 Lite and Orange Pi RV 2026-11-26 (unified-01), and the only
software restart on 2026-12-04 (test-shutdown, Orange Pi RV, serial log
`serial-logs/wifi-panic-2026-12-04_v1/serial-161712.log` line 21222:
`shutdown: file systems synced, restarting`, then OpenSBI
`pmic_ops: cannot read pmic power register`, hang). Every other "U-Boot SPL"
in that log is the user pulling the power, not a restart (corrected
2026-12-04; an earlier version of this entry counted them as good restarts).
Restart works under Linux on the same boards and firmware.

* **What the firmware does** (Orange Pi / StarFive SPI firmware: OpenSBI v1.2,
  StarFive `platform/generic/starfive/jh7110.c` + `lib/utils/i2c/dw_i2c.c`,
  read as reference): SRST -> `pm_system_reset()` -> turn on the I2C5 APB
  clock only if the whole clock register reads 0 (SYSCRG 0x228 + 4 * 5) ->
  power off all device power domains (PMU 0x17030000, waits for mode 0x3) ->
  read AXP15060 (I2C5, 0x36) register 0x32 -> write it back with bit 7 (+ bit
  6 for restart). Its DesignWare driver only writes IC_ENABLE 0, IC_TAR,
  IC_ENABLE 1 (no wait), then polls TFE and RFNE for 20 ms each. It never
  programs IC_CON (addressing mode, speed, master), the SCL counts or the SDA
  hold, never aborts or clears a failed transfer and never touches the I2C5
  reset: it relies on whoever used I2C5 last having programmed it. Any
  failure -> the message above and `sbi_hart_hang()`, no fallback.
* **Why it fails after Beacon and not after Linux (likely root cause):**
  U-Boot's ExitBootServices removes its I2C5 device and asserts the I2C5
  reset (SYSCRG 0x300 bit 17 = reset 81); the loader's display replay then
  releases it again. Every boot logs it:
  `BEACON-DISP: syscrg +0x300: 0xffe7efcc -> 0xffe5efcc`. So under Beacon
  I2C5 comes out of that reset with **all registers at their hardware reset
  defaults**, and nothing in Beacon ever programs it again (no Beacon kernel
  driver touches I2C5; the loader's own PMIC access happens before the reset
  and is wiped by it). At SRST OpenSBI therefore talks with the reset-default
  IC_CON / SCL counts, which on a DesignWare block are synthesis choices (the
  default IC_CON can select 10-bit addressing and fast/high speed), and the
  AXP15060 does not answer. Under Linux, i2c-designware programs IC_CON
  (7-bit master, standard/fast), the SCL counts and SDA hold at probe and
  they stay programmed, so OpenSBI's minimal driver works. Not yet proven on
  the board: the new kernel logs the register values it finds at boot
  (`jh7110 restart: boot: IC_CON ...`), so the first boot of the test image
  shows them without any restart. Ruled out: the CPU boost / loader I2C5
  state (wiped by the reset), the I2C5 clock gate (stays on; U-Boot's "clk
  u5_dw_i2c_clk_* already disabled" is only its reference count), Beacon's
  shutdown order (restart never worked, before or after it changed), pins
  (no Beacon driver writes GPIO19/20 or their pad/mux words).
* **Fix:** `src/system/kernel/arch/riscv64/arch_jh7110_restart.cpp` (MIT, own
  code), called from `arch_cpu_shutdown()` just before SRST on JH7110 boards
  (detected by the loader's `arch_args.cpuFrequency`, and IC_COMP_TYPE must
  read the DesignWare signature 0x44570140). It logs the I2C5 / clock /
  reset / PMU / GPIO19-20 state (`jh7110 restart: before restart: ...`),
  forces the clock on and the reset released, aborts any transfer, disables
  the controller and waits for IC_ENABLE_STATUS, clears all interrupts,
  **programs IC_CON = 7-bit master, standard speed, restart enable, slave
  disable** and target 0x36, standard-mode SCL counts 0x200/0x200 (~50-100 kHz),
  then does the same PMIC write as OpenSBI (read 0x32, write back | 0x80,
  | 0x40 for restart; STOP on the last command, which this
  IC_EMPTYFIFO_HOLD_MASTER_EN block needs), up to 3 attempts, and waits 1 s
  for the power to go. If anything fails it logs why (TX_ABRT_SOURCE,
  IC_STATUS) and leaves I2C5 disabled, idle and programmed (as Linux leaves
  it), then calls SRST as before, so OpenSBI's own attempt also gets a
  usable controller. Also works for power-off and from KDL `reboot`.
* **Test:** first boot: note the `jh7110 restart: boot:` lines (reset-default
  IC_CON etc.). Then restarts and power-offs (Deskbar, `shutdown -r`,
  `shutdown`). Serial must show `jh7110 restart: AXP15060 reg 0x32 = ...,
  writing ...` followed directly by U-Boot SPL (restart) or the board going
  dark (power-off), and no `pmic_ops` line.
* **Reusable:** OpenSBI v1.2's JH7110 PMIC reset needs I2C5 programmed by
  someone else; if your OS boots via U-Boot EFI (which resets I2C5 at
  ExitBootServices) and has no I2C driver for I2C5, program it (or do the
  PMIC write yourself) before SRST.

## HaikuPorts riscv64 fontconfig can't load

*Confirmed (2026-11-25).* `fontconfig-2.18.2-2` (riscv64) links
`libxml2.so.2`, but the riscv64 repository only has libxml2 2.15.3
(`libxml2.so.16`), so anything using fontconfig fails to load ("Missing
library") and `pkgman install fontconfig` can hang. Beacon rebuilds fontconfig
with expat, its default XML parser.

## Qt 5.15.19 on Haiku riscv64

*Confirmed (Orange Pi RV, 2026-11-25).* A Qt Widgets window and a
QNetworkAccessManager HTTPS request work. Cross-build notes, patch and
configure scripts: [QT5.md](QT5.md).

## "network_available" jobs never ran (time sync, time zone prompt)

*Confirmed fixed on the Orange Pi RV (rv63, 2026-11-25): update-time ran by
itself and set the clock.* On rv62, `launch_roster info update-time` showed the job
never launched. The launch daemon's NetworkWatcher only re-evaluates on
network-monitor messages; the Wi-Fi link came up while DHCP was still
running (`IFF_CONFIGURING`), and no later message made the network count as
available. Also, a listener registered after the network was up was never
told. Fix (`src/servers/launch/NetworkWatcher.cpp`): re-check every 5 s and
notify late listeners at once.

## NSPR 4.39 on Haiku riscv64

*Built (2026-11-25), not yet run.* HaikuPorts' NSPR patches have no riscv64
case: add riscv64 to the two Haiku headers and restrict the x86 atomics
assembly in `configure.in` to x86 (riscv64 uses the C atomics). Patch:
`beacon-nspr-4.39-riscv64.patch` (in docs/beacon/qt5). NSS cross-builds with a host `nsinstall` and `CROSS_COMPILE=1`
(no shlibsign/FIPS .chk files, as distros do).

## SSH dead after first boot: zero-filled host keys

*Confirmed cause (rv62) and fix (rv63, 2026-11-25): keys valid, SSH works
after a fresh flash.* `sshd` refused to
start ("unable to load host key: error in libcrypto"). All six key files had
their right sizes but held only zero bytes, dated 1970. They were made on the
first boot, before the clock was set; power was then cut (restart hangs on
this board, see the PMIC entry) before their data reached the disk, while BFS
had already journaled the sizes. `ssh-keygen -A` only makes missing keys, so
SSH stayed broken. Fix (`data/beacon/beacon-sshd`): test every host key with
`ssh-keygen -y`, move unreadable ones aside as `*.bad`, regenerate, `sync`.
Lesson for other first-boot writers: `sync` after writing anything vital.

## Static over the boot splash (JH7110, uncached frame buffer)

*Confirmed fixed on the Orange Pi RV (rv63, 2026-11-25).* Since we draw the
splash through the uncached DDR alias (0x4_4000_0000), U-Boot's own logo,
drawn through the cached port, left dirty L2 lines over the frame buffer.
Their later eviction wrote old pixels over the splash (static while the boot
icons light up). Fix: flush the frame buffer range (by its cached address,
through the ccache Flush64 register) before drawing the RISC-V screen,
around the splash, and before ExitBootServices
(`src/system/boot/platform/efi/video.cpp`, `arch/riscv64/arch_dtb.cpp`,
`arch/riscv64/arch_start.cpp`).

## OpenGL on Haiku riscv64: Mesa softpipe through libglvnd

*Confirmed on the Orange Pi RV (2026-11-25).* Mesa 25.3.6 (softpipe, no
LLVM) with libglvnd 1.7.0, cross-built: a BGLView window and a Qt
QOpenGLWidget both draw (GL 3.3 compatibility / 2.1). Two traps:

* **Don't render inside `BGLView::Draw()`.** With libglvnd's GL kit,
  `SwapBuffers()` hands the frame to the view as a bitmap and invalidates it;
  `BGLView::Draw()` paints that bitmap. An app that overrides `Draw()` to
  render hides every frame (white window) and re-renders on every swap.
  Render from `AttachedToWindow()`/`FrameResized()`/a timer instead.
* **qthaikuplugins' OSMesa-on-BGLView bridge read `GL_FRONT`** in
  `OSMesaSwapBuffers()` before any swap, so Qt windows were black. Read
  `GL_BACK`. Patch: `docs/beacon/qt5/beacon-qthaikuplugins-osmesa-backbuffer.patch`.

Also: libglvnd's HGL `meson.build` hard-codes a host header path (prefix it
with the sysroot); our headers have only `PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP`.
Patches in `docs/beacon/qt5/`.

## QML (Qt Quick) on Haiku riscv64

*Confirmed (2026-11-25).* qtdeclarative 5.15.19 with the QML JIT disabled
(5.15 has no riscv64 JIT backend; the V4 interpreter runs it). A
QQuickWidget renders through the OpenGL path above.

## Boot time sync hung for half an hour on a lossy Wi-Fi link

*Pending (next image).* `Time --boot-update` sat asleep in one blocking call
(the NTP server-name lookup) while the Wi-Fi link was dropping most packets,
so its retry loop never ran again. Fix (`src/preferences/time/Time.cpp`):
each boot attempt runs in its own thread with a 15 s limit (a hung attempt is
abandoned), retries every 2 s at first, then every 10 s, up to 20 tries.

## Clock re-syncs on every network reconnect

*Confirmed on the Orange Pi RV (rv63, 2026-11-25).* The `update-time` job
(`on network_available`) is relaunched each time the network comes back: the
launch daemon resets the sticky event when the network goes away and
relaunches a finished job when it fires again (launch_roster log: Wi-Fi
disabled and re-enabled, job relaunched in the same second). No extra code
needed beyond the NetworkWatcher re-check above.

## Wi-Fi chip recovery without a reboot (AP6256 / BCM43456 over SDIO)

*Pending (rv65; restart path fixed in rv70, untested).* On the Orange Pi RV the Wi-Fi chip sometimes (a) stops
answering on SDIO altogether: every CMD52/CMD53, even CCCR reads, times out;
or (b) sends a stream of IF events (code 54) with its scans never finishing.
Only a power cycle helped. Recovery now does what a power cycle does:

* `dw_mmc`: new host hook `power_cycle` (mmc_bus_interface): pulse the
  reset GPIO (mmc-pwrseq-simple, GPIO 62), reset the controller, back to
  400 kHz, 1-bit.
* SDIO bus manager: `reset_card` (sdio_bus_interface): power-cycle, enumerate
  again (CMD5, CMD3, CMD7, CCCR, CIS, bus width/clock), restore CCCR
  INT_ENABLE for functions that still have handlers.
* `broadcomfullmac`: count consecutive SDIO timeouts (30 = dead) and IF
  events (200 in 10 s = wedged); a restart thread takes net80211 to INIT,
  resets the card, redoes the chip setup (split out of attach as
  `bwfm_sdio_chip_setup()`), clears `sc_initialized` and calls `bwfm_init()`,
  which reloads the firmware and rejoins. At most once a minute, gives up
  after 5 failures in a row. rv66 test: the wedge seen was a trickle (~18 IF
  events and 3-5 aborted scans a minute), far under the storm threshold, so
  rv67 also restarts after 8 aborted scans (SCAN -> INIT) in a row with the
  interface up. Heavy packet loss without errors is not yet
  detected.

**rv69 test (2026-11-26): the restart itself killed the chip.** After 8
aborted scans the restart ran. The card was power-cycled and enumerated again
("card ready: RCA 0x0001 ..."), and then nothing worked: every txctl timed
out, "could not write MAC address" repeated, and no networks showed until a
cold power-off. The serial log never shows "sdio: card reset and enumerated
again" or any "chip restart ..." result line, so the restart thread never
returned. Three bugs, all fixed in rv70:

1. **Deadlock in `SdioCard::Reset()`.** It took the bus and then
   `fHandlerLock`. The SDIO IRQ thread (`_DispatchInterrupts`) takes
   `fHandlerLock` and then the bus, and it polls INT_PENDING all the time.
   During the long re-enumeration the two threads locked each other out. The
   bus stayed held for good, so every later txctl timed out. Fix: snapshot
   the installed handlers under `fHandlerLock` *before* taking the bus.
2. **Firmware was never downloaded again.** The restart cleared only the
   net80211-level `sc_sc.sc_initialized`. The SDIO-level `sc_initialized`
   stayed set, so `bwfm_sdio_preinit()` returned at once, and the freshly
   powered chip got no firmware or NVRAM. Fix: clear it, plus the cached
   backplane window (`sc_bar0`, otherwise chip setup would skip programming
   the window on a reset chip), the save/restore and clock state, the console
   address and the TX credit window, all before chip setup runs again. On
   the second run preinit skips establishing the interrupt hook and bus
   thread again (they still exist), and goes straight to enabling the card
   interrupt. With the interface down, the firmware is now still reloaded.
3. **Power-off too short for a real restart.** The recovery pulse on
   WL_REG_ON (GPIO 62) is now 1 s low and then 200 ms before CMD5 (was
   50 ms / 10 ms), so the chip's internal supplies drain and its boot ROM is
   up. The boot-time fallback keeps the short pulse. The user saw the
   wedged module survive a ~30 s power-off and recover only after a longer
   one. The RV cannot switch the module's supply: in the Linux DT, vmmc is
   `vcc3v3-pcie`, "always on by hardware", and vqmmc is the shared
   `vcc_3v3`. So WL_REG_ON is the only software reset. The AXP15060 is left
   alone. A serial dongle can also back-feed the board through its UART
   pins during a "power-off".

A warm reset (reset button) after the deadlock left the chip with the old
firmware wedged. A cold power-off cleared it. Whether a clean warm reset
still brings the chip up is part of the rv70 test.

## Boot splash shown twice (JH7110)

*Confirmed on rv68 (one splash).* The loader drew the splash, then ExitBootServices let the
firmware power the display (VOUT) off; arch_start turns it back on, so the
screen went black for ~2 s and the splash came back: it looked like two
splashes. On riscv64 the loader now only prepares the splash images, keeps
the RISC-V screen up while it works, and draws the splash once, right after
the display is restored (video_set_splash_deferred() /
video_draw_deferred_splash()).

## Wi-Fi does not rejoin after being switched off and on

*Confirmed on rv68 (rejoined after off/on).* After the interface is closed and reopened, AUTH timed out
with no firmware events at all. Suspect: bwfm_connect() sends "join" only if
the desired SSID is set, and it can be empty after the reopen. It now falls
back to the SSID of the node net80211 chose and logs every join ("connect:
join sent (N)") so the next log shows which step fails. rv63 shows the same
bug, so it predates the chip-recovery work. A warm reboot did not clear a
chip that got no ACKs from the AP; unplugging power did.

## Boot time sync never succeeded after one hung attempt

*Confirmed on rv69 (synced on its own at connect, then the time zone tab opened).* The b46bed6f70 fix ran each NTP attempt in a
thread with a 15 s limit. Once one attempt hung in the resolver, every later
attempt in the same process hung too (the stuck thread kept the resolver's
lock), so the clock stayed at 1970 while `Time --update` from a shell synced
at once. Each boot attempt now runs as a child process (`Time --update`,
killed after 15 s), and `--update` exits 1 on failure. Run from ~ on the
board: boot-style sync done in 1.4 s.

## Network preferences crashed when Wi-Fi was switched off

*Pending (rv69).* The crash came with the network menu open. Pulse() rebuilds
the wireless network menu every few pulses, removing and re-adding items. When
the network list changed while the menu was open, BMenu kept tracking a
removed item and crashed in BMenu::_SelectItem() -> BView::Invalidate(). The
rebuild now waits until the menu is closed. On the same rv68 test the Wi-Fi
rejoined after off/on (the join fallback works).

## Qt 6.10.3 runs on Beacon (riscv64)

*Confirmed on rv69.* The Qt 6 widget test app opened its window on the
Orange Pi RV: qtbase 6.10.3 cross-built with the HaikuPorts patchset plus
three fixes (memrchr guard, PIC only on Haiku, libexecinfo lambda), and
qt6-haikuplugins with the same OSMesa GL_BACK fix as Qt 5. Notes and patches:
the Beacon qt6 tree (QT6.md), to be copied into docs/beacon/qt6/.

## Qt Quick 6: software renderer works, OpenGL context creation crashes

*Seen on rv69.* qt6quick ("Hello from Qt Quick 6") runs with
`QT_QUICK_BACKEND=software`. With the default RHI/OpenGL path it crashes in
libEGL_mesa under BGLView::Renderer::Init(), called from qt6-haikuplugins'
OSMesaCreateContextExt() <- QHaikuGLContext <- QRhiGles2::create(). This
happens with both the threaded and the basic render loop. Qt 5 Quick worked
with the same libGL/Mesa, so the suspect is the context format Qt 6
requests (version/profile, depth/stencil) or the Qt 6 plugin's context setup.
Open.

## Rust std runs on riscv64 Haiku

*Confirmed on rv69.* With a custom target spec and `-Z build-std`, nightly
Rust's std builds for riscv64 Haiku unchanged and passes a std test on the
board (threads, TLS, files, time, networking, unwinding). Details and the
target spec: docs/beacon/rust/.

## VisionFive 2 Lite: vendor U-Boot boots only from partition 3

*Confirmed on vf2lite-01/02: autoboot from mmc 0:3 on the VF2 Lite and from
mmc 1:3 on the VisionFive 2 (8 GB).* The StarFive SDK U-Boot for the
VisionFive 2 Lite (starfive-tech/u-boot JH7110_VisionFive2_devel,
include/configs/starfive-visionfive2.h) has `bootpart=3`: `sdk_boot_env`
imports `vf2_uEnv.txt` from partition 3 and runs `${boot2}`;
`distro_boot_env` imports `uEnv_Lite.txt` from partition 3 and runs
`sysboot`. Our MMC image only had partitions 1 (FAT) and 2 (BFS), so the
board would stop at the U-Boot prompt. Fix: build/jam/images/MMCImage adds a
32 MiB FAT partition 3 (fat_shell cannot format FAT12) after the OS partition holding `vf2_uEnv.txt`, whose
`boot2` loads EFI/BOOT/BOOTRISCV64.EFI from partition 1 and runs `bootefi`
with U-Boot's device tree. Boards that read partition 1 ignore it.

## VisionFive 2 Lite: vendor DT says only "starfive,jh7110s"

*Confirmed on vf2lite-01 (VF2 Lite: Beacon splash and display replay
show).* The Lite's vendor U-Boot DT (starfive_visionfive2_lite.dts) has
root `compatible = "starfive,jh7110s"` only (mainline Linux lists
`"starfive,jh7110s", "starfive,jh7110"`). The EFI loader keyed the uncached
frame buffer alias (display engine does not snoop the L2) on
`"starfive,jh7110"`, so on the Lite nothing drawn after hand-off would show.
Fix: src/system/boot/platform/efi/arch/riscv64/arch_dtb.cpp also matches
`"starfive,jh7110s"`.

## VisionFive 2 Lite: sdio0 is the microSD slot, GPIO62 is a USB switch

*Confirmed on vf2lite-02 (VF2 Lite boots from the microSD on sdio0).*
dw_mmc fell back to pulsing GPIO62 (the Orange Pi RV Wi-Fi
WL_REG_ON) on JH7110 sdio0 when the DT had no mmc-pwrseq. On the Lite sdio0
is the 4-bit microSD slot and GPIO62 drives the USB0 switch
(jh7110-starfive-visionfive-2-lite.dtsi). Fix: the fallback now applies only
when sdio0 is described as 8-bit, which is the VisionFive 2 vendor DT the
Orange Pi RV gets. File: src/add-ons/kernel/busses/mmc/dw_mmc/kernel_interface.cpp.

## VisionFive 2 Lite: kernel store fault at the RAM base (OpenSBI region)

*Seen on the VF2 Lite with the Orange Pi RV image rv69 (serial log
vf2lite-20261126-105630). Fix confirmed on vf2lite-02: no panic on the Lite
(4 GB) and the VisionFive 2 (8 GB) still reaches the desktop.* The kernel panicked right
after the SBI version lines: storeAccessFault, tval 0xffffffff00000000
(physMapBase = physical 0x40000000), in memset() clearing a fresh page.
OpenSBI v1.2 sits at 0x40000000-0x4003ffff and is PMP-protected from
S-mode, but the Lite's SDK U-Boot reports that range as
EfiBootServicesData, so the loader gave it to the kernel as free RAM. (The
Orange Pi RV U-Boot reports 0x40000000-0x40080000 as EfiReservedMemoryType.)
Fix: the riscv64 EFI loader now removes every /memreserve/ entry and
/reserved-memory region of the device tree from RAM, and always keeps the
first 2 MiB of RAM (the SBI firmware's place below the usual kernel load
address) unless the loader itself already allocated pages there. Files:
src/system/boot/platform/efi/dtb.cpp, dtb.h, arch/riscv64/arch_mmu.cpp.
The same log showed the Lite's U-Boot looking only at mmc 0:3 (see the
partition 3 entry above) and a black screen (no "starfive,jh7110" in the
vendor DT, see the jh7110s entry above).

## riscv64 loader: physical memory ranges must stay sorted

*Seen on the VF2 Lite with vf2lite-01 (serial vf2lite-20261126-113640).
Fix confirmed on vf2lite-02 on the VF2 Lite and the VisionFive 2.* After the firmware carve-out the first RAM range
was split and its tail (0x40200000-0x47f00000) appended last. The kernel
takes physical_memory_range[0] as the RAM base (physMemBase,
gVirtFromPhysOffset in arch_vm_translation_map.cpp), so it used 0x47f11000
while the physical map started at 0x40200000: every physical-map access was
off, and the first fault died in STrap -> VMAddressSpace::GetKernel()
(NULL+0x54, no address space yet). Fix: sort the physical memory and
allocated range lists after all removals, before computing the physical
map. File: src/system/boot/platform/efi/arch/riscv64/arch_mmu.cpp.

## VisionFive 2 Lite: USB is the on-chip Cadence controller, not a VL805

*Confirmed on vf2lite-05 (VF2 Lite: keyboard and mouse work).* The
VisionFive 2 and the Orange Pi RV get their USB-A
ports from a VIA VL805 on PCIe 0. The Lite has pcie0 disabled; its ports
(1x USB 3.0 + 3x USB 2.0 through a hub) sit on the JH7110's own Cadence USB 3
block (cdns3), whose USB 3 PHY is PCIe PHY 0. vf2lite-02 had no driver for it,
so usb_hid found no devices. Fix: new GPL add-on
src/add-ons/kernel/busses/usb/cdns3_jh7110 (powers the block and switches the
cdns3 dual-role logic to host, following Linux cdns3-starfive.c / drd.c and
the StarFive PHY drivers), which publishes an "xhci_platform" node; the MIT
xhci add-on (src/add-ons/kernel/busses/usb/xhci.cpp) gained a platform
attachment for such nodes, and the device manager now searches busses/usb
for device tree nodes. Two Lite-specific details: VBUS is GPIO26 (high) and
the port switch GPIO62 (low); usb_125m is PLL0/div and PLL0 is 1.25 GHz on
the JH7110S, so the divider is computed from the real PLL0 rate (10 instead
of 12). The vendor DT marks the Lite's controller dr_mode "unknown"; the
VisionFive 2 / Orange Pi RV one is "peripheral" and is left alone.

## JH7110: frame buffer RAM was never reserved once the uncached alias was on

*Seen on the VF2 Lite (vf2lite-02, green lines over the splash and desktop
on some boots, clean on others with identical display/clock logs). The
reservation fix is confirmed in the vf2lite-04 log ("frame buffer
0xfe000000-0xfe7e9000 removed from RAM") and that boot was clean, but the
user later described the lines as 1-px horizontal runs from a coloured
pixel to the right edge, which looks like display FIFO underflow rather
than RAM reuse. Since the fix, vf2lite-04 and -05 gave 2 clean Lite boots
in a row: likely fixed, keep watching (display underflow stays the fallback
theory, see the vf2lite PLAN).* With the uncached DDR alias (RenkuOS #490),
frame_buffer.physical_buffer.start is RAM address + 0x4_0000_0000, and the
loader removed that alias range from RAM instead of the real one: the log
shows "frame buffer 0x4fe000000-0x4fe7e9000 removed from RAM" while the
physical ranges still contain 0xfe000000-0xfe7e9000. The kernel could then
hand frame buffer pages to anything, so whatever landed there showed on
screen (intermittent, depends on allocation). Affects every JH7110 board
since the alias change, the Orange Pi RV and VisionFive 2 included. Fix:
src/system/boot/platform/efi/arch/riscv64/arch_mmu.cpp subtracts
gFrameBufferAliasOffset before removing the range.

## cdns3_jh7110: the xHCI never started (child node without a module)

*Seen on the VF2 Lite with vf2lite-04: host mode on, then no xhci line, and
the glue ran twice. Fix confirmed on vf2lite-05 (xHCI starts, keyboard and
mouse work). A second probe pass still tried to register the glue again
(B_NAME_IN_USE, harmless); vf2lite-06 skips nodes that are already
attached.* The glue published its
"xhci_platform" child with register_node(..., NULL module, ...), which the
device manager rejects; the failed child registration also made the glue
node get initialized again (the second power-up sequence). Fix: the glue
node now carries xhci/phys, xhci/size, xhci/irq and names
"busses/usb/xhci/platform/driver_v1" as its B_DEVICE_FIXED_CHILD; the xhci
platform module is attached only that way (its supports_device returns 0).
Also measured: PLL0 on the Lite is 1.0 GHz (not the 1.25 GHz in Linux's
DT), so usb_125m needs div 8; the driver computes it from the PLL registers.

## VisionFive 2: USB "over current" on every port after the partition-3 autoboot

**Status:** CONFIRMED on the VisionFive 2 with vf2lite-07 (2026-11-26). Autoboot log shows "Port link up" from pci enum, 3 devices connected, 0 over-current, and keyboard and mouse work. Lite check pending.

**Symptom:** on the full VisionFive 2, vf2lite-02/05/06 reported root port 2 and hub 7
ports 0-3 "in an over current state". Only hub 2 port 0 connected, and there was no
keyboard or mouse. rv69 worked on the same hardware.

**What was ruled out:**
- The loader: vf2lite-06 with the rv69 loader failed the same way.
- The source: the kernel and add-on diff to rv69 is only wallpapers and Tracker.
- dw_mmc GPIO62: logged behaviour is identical on both.

**Cause (from the serial logs):** every working VF2 boot was a hand boot. The user
waited for U-Boot's distro boot to fail and typed load/bootefi at the prompt. Distro
boot runs PCIe enumeration first ("starfive_pcie pcie@2B000000: Port link up").
Every failing boot was the partition-3 autoboot, whose boot2 jumps straight to
bootefi, so U-Boot never brings up PCIe and the VL805 behind it. Haiku's own PCIe
bring-up alone leaves the VL805 reporting false over-current on its ports.

**Fix:** boot2 in vf2_uEnv.txt (build/jam/images/MMCImage) now runs `pci enum`
before loading the EFI loader. This is our own image's script, not a firmware or
env change. On the Lite, PCIe0 has no link and the command just returns.

**Later:** find what U-Boot's enumeration does that our starfive_pcie driver doesn't
(PERST timing, a VL805 settle delay, or bridge setup), so Beacon doesn't depend on
it. Then the image also works with boot paths that skip `pci enum`.

## VisionFive 2 Lite: the on-board Wi-Fi is an AIC8800D80 on sdio1

**Status:** identified from sources; probe in vf2lite-08, waiting for a hardware test.

**The module:** LB-LINK BL-M8800DS2-40 (AIC8800D80, Wi-Fi 6, BT 5.4), fitted only on some
boards. Sources: CNX Software's review, LB-LINK's product page, and the StarFive Linux 6.12
vendor branch (JH7110_VisionFive2_6.12.y_devel, 4cecf169f3).
- **Wi-Fi:** SDIO on mmc1 / sdio1 (0x16020000), 4-bit, non-removable, max 50 MHz.
- **Bluetooth:** UART1 with RTS/CTS on GPIO 22-25.

**Power:** WL_REG_ON is GPIO33, high = on. The vendor dw_mmc-starfive.c drives it low for
10 ms, then high, then waits 10 ms. There's no pwrseq node and no 32 kHz clock in the DT.

**The vendor U-Boot DT disables sdio1**, so U-Boot never muxes its pins. On the Lite only,
dw_mmc now:
- attaches to sdio1 anyway;
- turns its SYSCRG clocks on and deasserts its AHB reset if they were left off;
- muxes CLK GPIO10, CMD GPIO9 and DATA GPIO11/12/7/8, like Linux's mmc1_pins;
- powers the module through GPIO33 before probing.

The SDIO bus manager then prints the card's CIS vendor and device IDs.

**Driver:**
- Vendor Linux aic8800 (aic8800_fdrv + aic_load_fw): about 65k lines, RivieraWaves/AICSemi
  copyright, MODULE_LICENSE("GPL"), no per-file SPDX tags. It's a cfg80211 FullMAC driver.
- Firmware comes from /lib/firmware/aic8800_sdio: fmacfw_8800d80_u02.bin,
  fw_patch_8800d80_u02.bin, fw_adid_8800d80_u02.bin, lmacfw_rf_8800d80_u02.bin,
  calibmode_8800d80.bin. Its redistribution license is still to be found.

**vf2lite-08 result (2026-11-26):** the module answers CMD5 with OCR 0x20ffff00 (2 I/O
functions, no memory). That was the only answer it gave: after the bus manager's CMD0, CMD5
timed out, the bus manager fell back to SD/MMC init, and so the CIS was never read. The
"RCA: 1 Status: 520" line in the log belongs to sdio0, the SD card.

The cause was the clock. U-Boot leaves sdio1's card clock at the reset-default divider 2,
while U-Boot sets 8 for sdio0. With divider 2 the controller runs four times faster than the
50 MHz the driver assumes, so the "400 kHz" init clock was really about 1.6 MHz and
"25 MHz" about 100 MHz. vf2lite-09 forces divider 8 on the Lite's sdio1. Linux does the
equivalent: it sets SDIO1_SDCARD to 50 MHz through assigned-clock-rates.

**Firmware license (2026-11-26):** no license from AICSemi found.
- deepin wrote on netdev on 2025-12-03 that the firmware's redistribution license "remains
  unclear to date".
- The AIC8800 SDIO FullMAC driver series posted to linux-wireless on 2026-07-23 (it covers
  AIC8801, 8800DC and 8800D80) lists "firmware redistribution permission and the
  corresponding linux-firmware submission are not yet available".
- Radxa's Debian package marks all of src/*, including the firmware blobs, as GPL-2. That is
  the packager's label; it isn't a grant from AIC, and binary-only blobs can't meet GPL terms
  anyway.

So Beacon must not ship these blobs in images for now.
## Firefox 160.0.1 on riscv64 Beacon: two portability gaps (pending, untested on hardware)

Found while cross-building Firefox (HaikuPorts recipe base) for riscv64 Beacon, 2026-11-26.
Patch: ~/beacon/firefox/ff160/notes/beacon-firefox-160.0.1-riscv64.patch (MPL-2.0).

- **xptcall:** xpcom/reflect/xptcall/md/unix/moz.build only built the riscv64 stubs for Linux.
  Haiku riscv64 needs them too, or libxul fails to link (NS_InvokeByIndex).
- **SpiderMonkey FlushICache:** the riscv64 JIT had no Haiku branch and hit #error. It now calls
  clear_caches(addr, len, B_INVALIDATE_ICACHE | B_FLUSH_DCACHE); Beacon's kernel turns that into
  fence.i locally plus an SBI remote fence.i on the other harts.
- Also: navigator.platform/oscpu said "Haiku x86_64" regardless of CPU; now reports riscv64.
- **wasm signal handlers:** js/src/wasm/WasmSignalHandlers.cpp had no Haiku riscv64 context macros.
  Beacon's riscv64 signal frame: pc = uc_mcontext.pc, vregs x[0..30] hold x1..x31, so ra = x[0],
  sp = x[1], fp(s0) = x[7]. Checked against the kernel's arch_thread.cpp signal frame (pending, untested).
- Toolchain note: Debian's clang 19 + lld 19 handle --target=riscv64-unknown-haiku with the
  Haiku sysroot; HaikuPorts' lld >= 21 requirement is not enforced by configure (libxul link
  with lld 19 still unproven).

**vf2lite-11 result (2026-11-26): chip confirmed on hardware.** With dw_mmc's own probe skipped on the
Lite's sdio1, so that the bus manager sends the chip's first CMD5, the card enumerates:
- fn0 CIS MANFID vendor 0xc8a1, device 0x0082;
- fn2 MANFID 0xc8a1 / 0x0182, FUNCE max block 2048;
- no high-speed support; 4-bit at 25 MHz; the 4-bit CMD53 data check passes.

0xc8a1 / 0x0082 is AICSemi's AIC8800D80 SDIO ID. One "data error at end, RINTSTS 0x8088"
appears on the first 1-bit CMD53, before the bus-width switch. It's harmless so far and low
priority.

## AIC8800D80 driver (aic8800), milestone 1 "fw up" (pending, not yet run on hardware)

New driver src/add-ons/kernel/drivers/network/wlan/aic8800/ (GPL-2.0), ported from the Linux
aic8800 RFC v4 (linux-wireless, 2026-08-29), on the OpenBSD net80211 glue like broadcomfullmac.
What another port needs to know about the D80's SDIO protocol (details in the driver README):
- SDIO v3 register map on fn1: 0x00 interrupt enable, 0x01 pending, 0x03 free firmware buffers
  (1536 bytes each), 0x04 blocks waiting (120 = byte mode), 0x0F read FIFO, 0x10 write FIFO.
- Every host message is padded up to whole 512-byte blocks and carries a CRC-8 (poly 0x107) of
  its first 3 header bytes; firmware replies come back aggregated in the read FIFO.
- Boot: read 0x40500000 (revision in bits 21:16, U02 = 3), upload fmacfw to 0x120000 in 1 KB
  block writes, write the patch table, DBG_START_APP 0x120000 (auto), then MM_* requests.
- The first version polls fn1 0x04 rather than using the SDIO card interrupt.
- The shared OpenBSD sdmmc shim (broadcomfullmac/dev/sdmmc/sdmmc_io_haiku.c) now takes its log
  tag from SDMMC_TAG, so a second driver can build it (aic8800/aic_sdmmc_io.c).
Firmware is never shipped (no AIC licence): it is loaded from
/boot/system/non-packaged/data/firmware/aic8800/. Local test images add it at build time from
a git-ignored UserBuildConfig only.

**vf2lite-12 result (2026-11-26):** the AIC8800D80 enumerated at boot (CCCR, CIS, 4-bit, 25 MHz all
fine), but when aic8800 attached ~10 s later every CMD52 to the card timed out (no response:
first SDIO set_blocklen, then function_enable). Nothing logged a reset in between. The dw_mmc
per-command trace had used up its 64-line budget during enumeration, which is why the controller
showed no lines for those commands (they were sent, they just weren't logged).
(The "reg 0x200" in the shim's set_blocklen error is the block length, not an address.) The
"found" line printed twice is normal: the compat layer probes once in init_hardware and again
before attach.
Fix in vf2lite-13 (pending): like the Linux BSP, which powers the chip on and rescans the host
right before it uses it, aic8800 now checks the card with a CMD52 read of CCCR 0. If the card is
silent, it calls reset_card (WL_REG_ON power cycle plus re-enumeration, CMD5 first, no CMD0) and
tries again, up to two times. dw_mmc PowerCycle() now logs the reset GPIO, the Lite sdio1 pin mux
and the controller state before cycling, and refills the command trace budget to 24, so the next
log shows why the card went quiet and how it came back.

**vf2lite-13 result (2026-11-26): root cause found. jh7110_audio was taking over WL_REG_ON (confirmed on hardware).**
- On the VF2 Lite, GPIO33 is the AIC8800D80's WL_REG_ON. The PWM-DAC audio driver muxes GPIO33/34 to
  PWMDAC left/right for the 3.5 mm jack, as on the VF2 and the Orange Pi RV.
- The log showed it: "pinmux GPIO33/34 -> PWMDAC left/right". The new PowerCycle dump then read
  "GPIO33 (SDIO reset): DOUT 28 = peripheral signal 28", which is PWMDAC_LEFT. The PWM signal on
  the enable pin switched the chip off.
- The aic8800 power cycle took the pin back and the card answered again (CCCR 0x43). So the
  recovery works.
- Fix in the audio driver (src/add-ons/kernel/drivers/audio/pwmdac_jh7110): on the Lite (root
  compatible starfive,jh7110s / visionfive-2-lite*) it no longer brings up the jack sink and never
  writes the GPIO33/34 mux. The Lite's vendor DT disables pwmdac, pwmdac_codec and sound3, so the
  board has no PWM-DAC jack. HDMI audio is unchanged, and so are the VF2 and the RV.
  Lesson for other ports: on a board-specific pin like this, follow that board's DT, not the SoC's
  common pin groups.
- Chip revision: the Lite's D80 reports chip word 0xf3078820, revision 7 (U03; AIC uses the same id
  for U04). The upstream RFC accepts U02 only. AIC's own SDIO BSP (radxa-pkg/aic8800
  aicbsp_driver_fw_init) runs U02 and U03 the same way with the *_u02 firmware, so aic8800 now
  accepts 3 and 7 (pending).

**vf2lite-14 result (2026-11-26): MILESTONE 1 CONFIRMED ON HARDWARE (AIC8800D80 firmware up).**
- pwmdac reports "VF2 Lite: no PWM-DAC jack ... pinmux untouched". HDMI audio still works (the user
  heard the startup sound).
- The card answered at 26.8 s after boot with NO power cycle, which confirms the GPIO33 / PWM-DAC
  root cause.
- Boot ROM chip word 0xf3078820 (revision 7, U03). The 327440-byte fmacfw_8800d80_u02.bin uploaded
  in 163 ms (polled, 1 KB block writes). Firmware version word 0x06090101, boot status 0.
- MM_VERSION reports lmac 6.9.1.1, features 0x01e877d7, max 32 stations. The MAC address comes from
  the chip's efuse (xx:xx).
- /dev/net/aic8800/0 appears, net_server starts it, and Network prefs shows the Wi-Fi interface.
  Link stays down because scanning is not written yet (milestone 2).

## AIC8800D80 driver (aic8800), milestone 2 "scan" (confirmed, vf2lite-15)

File: src/add-ons/kernel/drivers/network/wlan/aic8800/if_aic_sdio.c (README has the full order).
- After firmware up the LMAC needs more set-up before it scans, in the order of Linux
  rwnx_platform_init / rwnx_open: MM_SET_STACK_START (its reply carries the 5 GHz flag), the RF init
  (MM_SET_TXPWR_IDX_LVL with the driver's built-in userconfig table, then MM_SET_RF_CALIB with the
  D80 calibration words), ME_CONFIG, ME_CHAN_CONFIG, and on interface up MM_START then MM_ADD_IF
  (station). Without a vif from MM_ADD_IF, SCANU_START has no interface to scan on.
- SCANU_START_REQ is acknowledged by SCANU_START_CFM_ADDTIONAL (sic). The real end of the scan is a
  later SCANU_START_CFM that arrives as an indication, after one SCANU_RESULT_IND per beacon or
  probe response. Each result carries the whole 802.11 frame, so it can go straight into net80211's
  ieee80211_input (no fake beacon as bwfm builds).
- Indications are read in the SDIO RX path, which holds the SDIO lock. net80211 can answer them
  with a command (end of scan, then a rescan), which needs that lock too. So indications are copied
  onto a queue and handled in a task (Giant, no SDIO lock).
- RX now comes by SDIO card interrupt (sdmmc_intr_establish/enable; the bus sets CCCR IEN). The
  chip-side enable is fn1 0x00 = 0x07, which bring-up already writes. Synchronous commands still
  poll under the same lock, so a reply is never lost between the two paths.
- Network names and addresses are not logged; the success line is "scan done, status 0, N results".

**vf2lite-15 result (2026-11-26): MILESTONE 2 CONFIRMED ON HARDWARE (scan).** Stack start (5 GHz
supported), RF calibrated, station interface up (vif 0), scan on 22 channels, "scan done, status 0,
7 results (firmware 5)", then periodic rescans; Network prefs lists the networks.

### JH7110 dw_mmc: the SDIO card interrupt is not usable on the VF2 Lite (polling instead) — confirmed (polling works, vf2lite-16)
* **Seen (vf2lite-15):** with the handler installed (INTMASK bit 16, CTRL int_enable, CCCR IEN 0x03)
  one host interrupt arrived, then none: "card interrupt found by polling INT_PENDING (0x02); the
  host SDIO interrupt did not fire". Before that, while bit 16 was masked, sdio1's handler got
  unclaimed interrupts with RINTSTS 0x10000 (raw SDIO bit only). The bit had latched during the
  1-bit enumeration (RINTSTS 0x10004 right after the 1-bit CMD53 check) and was never acked.
* **PLIC source:** 75 is right. Every JH7110 DT (mainline, StarFive 6.6 and 6.12) gives mmc1
  `interrupts = <75>`, and sdio1's handler is the one being called.
* **Why polling:** StarFive's own DTs, the Lite's included, leave `cap-sdio-irq` out of mmc1 (the
  CM board has it commented out). So their Linux runs the MMC core's polling sdio_irq_thread, never
  the host interrupt. On the JH7110 a masked raw status bit also holds the line up (see the RV
  "SDIO host interrupt disabled by the kernel" entry), which makes a mask-then-dispatch scheme storm.
* **Fix:** aic8800 no longer installs a card interrupt. A thread polls the chip's own status
  (fn1 0x04): every 10 ms when idle, halving to 1 ms while frames arrive, as Linux does without
  MMC_CAP_SDIO_IRQ. dw_mmc acks a raw SDIO bit while nobody uses the host SDIO interrupt, so a stale
  latch cannot hold the line up. The RV (bwfm, host interrupt in use) is unchanged.
  Files: aic8800/if_aic_sdio.c (aic_poll_thread), busses/mmc/dw_mmc/DwMmc.cpp (_HandleInterrupt).

### AIC8800 scan details — confirmed (vf2lite-16)
* Message 0x004f is MM_CHANNEL_SURVEY_IND: one per scanned channel (busy time, noise). Linux keeps it
  for nl80211 survey; it is now ignored without a log line.
* "7 results (firmware 5)": the firmware counts networks, but sends one SCANU_RESULT_IND per frame,
  and one network can answer with a beacon and a probe response. The log now shows frames and
  distinct BSSIDs. net80211 merges them into one node anyway.
* After a data CRC error on a 2-block FIFO read (RINTSTS 0xa8), the scan-done message was lost and
  the driver never scanned again ("scanning" stayed set, so later SCAN states sent nothing). A 15 s
  watchdog now ends a stuck scan, or a connect with no answer, and starts again.

## AIC8800D80 driver (aic8800), milestone 3 "join" (confirmed, vf2lite-16)

Same model as bwfm on OpenBSD: the firmware does 802.11 auth/assoc (SM_CONNECT_REQ, answered by
SM_CONNECT_IND), net80211 runs the WPA2-PSK 4-way handshake, and the keys go into the firmware
(MM_KEY_ADD). For WPA the connect request sets CONTROL_PORT_HOST, so the firmware passes only
EAPOL until ME_SET_CONTROL_PORT opens the port after the pairwise key. Queued frames are flushed
before a key is installed, so message 4 leaves unencrypted.
- RX data comes as the 802.11 MPDU after a 60-byte hardware header. It is already decrypted, but the
  CCMP/TKIP header is still in it, so 8 bytes are skipped before the LLC header. hw_rxhdr's
  decr_status is in the hwvect status word (byte 36, bits 4:2); is_80211_mpdu is bit 1 of the flags
  word at byte 48 (layouts computed from rwnx_rx.h with a host compiler).
- RX frames are queued to the same task as the indications, in FIFO order. So EAPOL message 1, which
  can follow SM_CONNECT_IND in the same FIFO read, is handled after the state reaches RUN.
- TX: struct hostdesc (28 bytes) after a 4-byte SDIO data header (type 0x01, CRC-8 on the D80), then
  the frame without its Ethernet header (Linux rwnx_start_xmit + aicwf_sdio_aggr).

## NSPR cross-build silently drops its Haiku code (confirmed on the board)

Cross-configuring NSPR 4.39 for riscv64-unknown-haiku sets OS_ARCH from the target triple in
lowercase ("haiku"), but HaikuPorts' Makefiles test `ifeq ($(OS_ARCH),Haiku)`. Result: prhaiku.cpp
(the BTimeZone wrapper) and -lbe are left out, and libnspr4.so fails to load with "Could not resolve
symbol '_PR_Haiku_GetLocalTimeOffset'". Fix: map `haiku*) OS_ARCH=Haiku ;;` in configure(.in).
NSS is not affected when built with OS_ARCH=Haiku OS_TARGET=Haiku. Found 2026-11-26 by the Firefox
library test on an Orange Pi RV; after the fix 15/16 checks pass (ffi, libevent, fontconfig/FreeType,
HarfBuzz, cairo/pixman, VP9, NSS, dlopen). The VP8 failure was a test bug (packets must be drained
after every vpx_codec_encode call; VP8 has no lag). With the bundled fonts.conf, bundle_v3 passes
16/16 on the RV, and sans-serif resolves to Noto Sans with HarfBuzz ligatures (17 glyphs for 19 chars).

**vf2lite-16 result (2026-11-26): MILESTONE 3 CONFIRMED ON HARDWARE (WPA2-PSK join + data).**
- connecting (WPA, channel 6), associated (aid 9, QoS), ASSOC -> RUN, four EAPOL messages, pairwise and
  group keys installed, link up. DHCP gave an address, the user pinged the internet from the Lite,
  and a laptop pinged the Lite with 0% loss. RX polling (no card interrupt) carries it.
- Two indications are now handled without a log line: 0x0044 = MM_CHANNEL_SWITCH_IND (the firmware moved
  the vif to its channel context, at connect), and 0x140b = ME_TX_CREDITS_UPDATE_IND (per-TID TX
  credits after a block-ack session; Linux resizes its queues, and we send one frame at a time).

### AIC8800 firmware as a separate package (Armbian-style) — pending
`aic8800_firmware.hpkg` carries the 15 unmodified files of StarFive's aic8800d80-sdio-wifi-firmware 2.2,
with NOTICE and PROVENANCE (md5s match the Debian package) in /boot/system/data/firmware/aic8800/.
The driver already searches there after non-packaged. The files stay out of the repository: the build
takes them from BEACON_AIC8800_FIRMWARE_DIR and skips the package without it. Boards without the chip
(Orange Pi RV, VF2) are unaffected: aic8800 does not match them.
Files: build/jam/packages/Aic8800Firmware, src/data/package_infos/any/aic8800_firmware,
data/beacon/aic8800_firmware/.

### package_daemon double free on first boot — fixed (unified-03, Orange Pi RV)
Every board's first boot showed a debug_server dialog: `double free` in package_daemon, stack
`free <- ~VolumeState <- ~CommitTransactionHandler <- Volume::_CommitTransaction <- Root::_JobRunner`
(also in older rv53/rv57 logs; not riscv-specific). Cause, in upstream code: the first-boot
transaction (posted by Volume::InitPackages when the administrative directory is new) fills
`fPackagesToActivate` with Package objects owned by the handler's cloned VolumeState. When any step
threw, the handler's destructor deleted those packages, then `delete fVolumeState` freed them again.
Fix: the destructor skips packages the state still owns. The thrown exception was never logged, so
`Volume::_CommitTransaction()` now logs it (error, package, paths, strings, system error, full message)
and first-boot processing logs its steps; the next first-boot syslog tells us which step fails.
The "Failed to get activated packages info" lines are normal on a fresh image (no activated-packages
file yet). QEMU note: Debian's EDK2 (`qemu-efi-riscv64`) with `-M virt,acpi=off` boots the loader
into the kernel, but the kernel is silent on QEMU's serial; U-Boot 2025.10 S-mode crashed in the loader.
Files: src/servers/package/CommitTransactionHandler.cpp, Volume.cpp.

### First boot processing stopped at HaikuPorts' less — fix pending hardware test
With the double free gone (unified-03 on the RV: no dialog), the new logging showed the real failure:
`less-451-1` declares included global writable files `settings/etc/sysless` and `sysless.src` but ships
no `settings/` at all, so opening the extracted source directory failed (ENOENT) and the exception ended
first boot processing. Every package after less in the (hash-ordered) list got no users, groups,
settings or writable files and no post-install scripts. The order differs per image, so which packages
lost out varied (on the RV, openssh came before less). Fix: skip a declared writable file the package
does not contain (warning), and in first boot mode log a failing package and continue with the rest
("First boot processing: N of M packages failed."). A scan of all downloaded .hpkg files found less to be
the only package with this defect. File: src/servers/package/CommitTransactionHandler.cpp.

## Firefox 160 on riscv64 Haiku: nsSystemInfo.cpp uses x86-only CPUID (pending)

*Status: fix applied in the Netfarer build, waiting for the first libxul link.*

The HaikuPorts Firefox patchset's Haiku CPU-information code in
`xpcom/base/nsSystemInfo.cpp` calls `get_cpuid()` and uses `cpuid_info`. These
exist only on x86 Haiku, so the file fails on riscv64 with 19 errors. The fix:
guard the CPUID block with `#if defined(__x86_64__) || defined(__i386__)`.
Other architectures still get the core count and frequency from
`get_cpu_info()`. The patch is in the Netfarer repository
(`firefox/patches/beacon-firefox-160.0.1-riscv64.patch`).

## Netfarer 160 on the Orange Pi RV: JIT reservation hint, then the window on HDMI

*2026-11-30. Confirmed on the board's HDMI display. The running binary uses mmapfix.so. The source fix is not rebuilt.*

`./netfarer --version` prints `Beacon Project Netfarer 160.0.1`. `run.sh shot` fails immediately: headless mode is not supported on this platform. `run.sh gui` died with SIGILL in `nsXPConnect::InitJSContext`. That instruction is SpiderMonkey's crash trap. `gMozCrashReason` was `js::jit::InitializeJit() failed`.

`InitProcessExecutableMemory` reserves about 2 GiB with a 46-bit mmap hint. Haiku on this Sv39 board returns EFAULT for a hint at or above `0x8000000000` instead of ignoring it. A null hint of the same size succeeds. The board has 8 GiB RAM.

Workaround on the board, not a rebuild: `~/nf/mmapfix.so` retries a failed non-MAP_FIXED mmap with a null hint. `~/nf/run.sh` sets `LD_PRELOAD` to it. With that loaded, the parent and content processes stayed up. The HDMI screenshot shows the window titled "YouTube — Webscape Netfarer" with `www.youtube.com` in the address bar. The page skeleton is up and the status line says it is transferring fonts; the video images were still gray placeholders. Screenshot: `docs/beacon/screenshots/beacon-netfarer-2026-11-30.png`. The source change for the next build is in `js/src/jit/ProcessExecutableMemory.cpp`: on Haiku, `ComputeRandomAllocationAddress` returns nullptr, same as OpenBSD.

The longer pickup, with commands and the media results, is `netfarer-pub_v1/docs/PICKUP.md` in the Webscape Netfarer tree. Use that file when another project wants the code.

## Netfarer: content script watchdog ignores user.js — confirmed, binary patched

* **Seen:** content scripts logged `Script terminated by timeout` while the Netfarer team stayed up. Rumble's media element then logged `AbortError`. `user.js` already had `dom.max_script_run_time` 0. After one integer in `libxul.so` was set to 0, `file:///boot/home/nf/slow.html` ran for 15 seconds and the tab read `SCRIPT-LIVED`.
* **Why:** the pref is static, `mirror: always`, compiled default 10. Content copies the parent's shared map at startup. A profile write does not change that copy.
* **Fix:** default the pref to 0 under `XP_HAIKU` in `browser/app/profile/firefox.js` (in `firefox/patches/beacon-firefox-160.0.1-riscv64.patch`). Not rebuilt. The 2026-11-30 board binary, 166126864 bytes, was patched at file offset 165164148 (`0x9d83474`) from `0a 00 00 00` to `00 00 00 00`. The 10 at offset 165165392 is a different pref. Revert the real one by writing `0a 00 00 00` back. No full-file backup.
* **Status:** confirmed on the Orange Pi RV. A rebuild still required for a clean binary.

## Netfarer: H.264, AAC, VP9, and Media Source — confirmed for local media

* **Seen:** plain files played on HDMI: silent VP9, silent baseline H.264, and H.264+AAC, all `err=0` with a painted frame. A fragmented baseline MP4 appended through `MediaSource` (`avc1.42C01E`, 150166 bytes) reached `readyState` 4 and moved from 1.56 s to 7.60 s. The user saw that clip. `isTypeSupported` was true for baseline, main, and high H.264, VP9, VP8, and one AV1 string. Native HLS `canPlayType` was empty.
* **Why:** ffvpx is audio-only off x86_64 and aarch64 (`MOZ_FFVPX_AUDIOONLY`). H.264 is system libavcodec 58 (FFmpeg 4.3) found through `LIBRARY_PATH`. VP9 is the linked `libvpx.so.12`. `LIBRARY_PATH` replaces Haiku's library search. `media.hls.enabled` is Android-only, which matches desktop Chrome, so a site player has to use Media Source.
* **Fix:** ship `libavcodec.so.58`, `libavutil.so.56`, `libavformat.so.58`, `libswresample.so.3`, and `libswscale.so.5` beside the app and include that directory in `LIBRARY_PATH`. Do not treat a `file://` `fetch()` failure as a decoder bug. Do not treat the Google sample URL `ForBiggerJoyrides.mp4` as one either: the board got HTTP 403 XML.
* **Not confirmed:** a Rumble or YouTube picture moving. AV1 decode. Audible AAC. Shots and the launch line are in `docs/PICKUP.md`.

## Netfarer emblem v5 — art confirmed, Firefox chrome not

`tools/make_emblem_v5.py` draws a fixed W over a turning Earth. Classic uses `art/emblem/emblem.gif`. The modern Qt bar uses `art/emblem/globe.gif`, toggled by View > Webscape globe (`QSettings` key `globe`, default on). The Qt shell compiled. The Firefox window on the board does not have this chrome yet.

## Netfarer: YouTube plays, and the riscv64 executable is posted

*2026-11-30, about 16:20 EST. This supersedes the "YouTube picture moving is not confirmed" line in the Media Source entry above.*

* **Seen:** the user said YouTube was working, reset the video, and the HDMI frame after the commercial is `docs/yt-action-retro-2026-11-30.png` in the public repo. The video is Action Retro, "NetBSD is Literally Magic," https://www.youtube.com/watch?v=sIerXVZZjLA. Playback is very slow. With AV1 left on, YouTube stayed on a black advertisement. With `media.av1.enabled` and `media.av1.use-dav1d` false, and WebM left on, the Action Retro picture appeared. Forcing WebM off brought the black advertisement back. Speakers were not checked on that YouTube opening. Do not publish the other site's frames.
* **Why:** advertising AV1 made YouTube pick a stream this build does not draw. WebM is how the picture that did draw was selected. The script watchdog is still the one integer at `libxul.so` offset 165164148.
* **Fix shipped:** release https://github.com/spacemonkeyboom/Webscape-Netfarer/releases/tag/netfarer-riscv64-2026-11-30 asset `netfarer-riscv64-2026-11-30.tar.gz`, 131361338 bytes, sha256 `d116ebd6e86736d6b9f323ef9de6fee8f0468129d6b6d60ca4364b2113026dd1`. Source commit 913393f, URL note follows it. `profile-template/user.js` turns AV1 off and does not turn WebM off. The bytes at offset 165164148 inside that archive are `00 00 00 00`. Offset 165165392 is still `0a 00 00 00`.
* **Next:** hardware acceleration, then the full themed Firefox chrome. Not a daily-driver video player yet.

## Netfarer stays out of Beacon until hardware video playback works

*User, 2026-11-30, after the GitHub post.* Netfarer does not go into a Beacon image, package set, or release screenshot until hardware acceleration is working and a video plays at a watchable rate. The slow software YouTube session does not qualify. The GitHub release may stay up.

*User, 2026-11-30.* Beacon always ships WebPositive. Do not remove it from `build/jam/DefaultBuildProfiles` or from an image. WebPositive already runs on the Orange Pi RV (HaikuWebKit 1.10.0, see [WEBKIT.md](WEBKIT.md)). Once Netfarer is integrated, Netfarer is the default browser and WebPositive stays installed. Integration is this hardware-video gate. It has not happened.

* **Seen:** JH7110 product brief lists a video decoder for H.264/H.265 up to 4K30 and an H.265 encoder. Vendor tree `JH7110_VisionFive2_6.6.y_devel` `jh7110.dtsi` has `vpu_dec@130a0000` (`starfive,vdec`, Wave511 clocks, interrupt 13, power domain `JH7110_PD_VDEC`), `jpu@13090000` (CODAJ12 JPEG), and `vpu_enc@130b0000` (Wave420L). No VP9 or AV1 block.
* **Why the current video is slow:** Netfarer decodes in software through FFmpeg 4.3 and libvpx. The Action Retro picture appeared only while WebM stayed on, so that frame was not an H.264 stream the Wave511 could take. Mesa 25.3.6 on this board is softpipe. The BXE-4-32 is unused.
* **Fix:** not started. Beacon needs a Wave511 decode driver before Firefox can hand it H.264 frames. Linux has the vendor `vdec` module with OpenMAX, and mainline `wave5` as V4L2 memory-to-memory. Haiku has neither. Forcing `media.webm.enabled` false is not the driver. It previously left YouTube on a black advertisement.
* **Status:** gate recorded. A read-only probe compiles and is not in an image. It does not decode. WebPositive stays in every image. Netfarer is the default browser only after it is integrated, which is after this gate.

## Video decode is one Wave511 driver, brought up on the Orange Pi RV

*User, 2026-11-30.* Optimize for the Orange Pi RV. Write down the VisionFive 2 and VisionFive 2 Lite work, and do not block the RV on those boards. The long note is [VIDEO.md](VIDEO.md).

* **Seen:** vendor `jh7110.dtsi` has `vpu_dec@130a0000` (`starfive,vdec`, interrupt 13) with `status = "disabled"`. The Orange Pi U-Boot `starfive_visionfive2.dts` does not enable it. The Lite vendor file includes that dts, sets compatible `starfive,jh7110s` only, and does not delete the node. The Linux VisionFive 2 board dtsi sets the node okay. The RV syslog on this day still logged GPIO62 as the Orange Pi RV Wi-Fi reset, so the bench board is the RV.
* **Why one driver:** the decoder is SoC IP. VF2 is the same JH7110. The Lite is the JH7110S, the same die at a lower CPU clock, and its product page claims the same H.264/H.265 decoder. VP9 and AV1 are not in the block.
* **RV work:** attach even when the node is disabled, the way `pwmdac_jh7110` does. Turn on the WAVE511 clocks and treat DMA as non-coherent from the first frame. Prove a local H.264 file, then a YouTube `avc1` stream. The posted Action Retro frame was software WebM.
* **Later:** VF2 should play that same file with no second driver. Lite must be checked for the node still existing, the VCE clock rate, and the non-coherent DMA path. The video driver must not touch GPIO62. On the Lite that pin is the USB switch.

## Wave511 probe driver, not a decoder yet

*2026-11-30. The armed image was booted on the Orange Pi RV. The chip answered. No frame was decoded.*

The boot log, in order: the read-only clock and reset dump, then `PMU VDEC power bit 3 is set`, then the six node clocks gated on, then resets 47, 48, 49, 50, and 53 released, then `product code 0x5110 expect 0x5110`, then `/dev/video/wave511/1` published. The parent clock word 69 was written and read back as `0x3`, so its gate bit did not stick. The product-code read still returned `0x5110`. Firmware was not loaded. `wave511_firmware_load()` is not linked into this image.

`src/add-ons/kernel/drivers/video/wave511_jh7110/` matches `starfive,vdec` and attaches when the node is disabled. It maps `0x130a0000` read-only. It does not touch GPIO.

Clocks and resets are raw SYSCRG words, same numbering as `pwmdac_jh7110` (PWMDAC_APB is 157 in that header). Wave511 clocks are words 70–73, plus parents 69, 75, and 76. Resets are 47–50, and vendor `rst_sram` is reset 53. The enable order that this boot ran is the VDEC power domain (PMU bit 3 at `0x17030000`), then clock 69 and the six clocks, then the five resets. That sequence is paraphrased in `WAVE511-LINUX.md`. Do not paste the Linux sources. DMA copies `DwmacDevice::_FlushPhys`, not the display alias `0x400000000`. The proof file, when a decode exists, is `/tmp/nf-vid/h264.mp4` (`avc1.42C01E`). Notes: `VIDEO.md`, `WAVE511-HAIKU-API.md`, `WAVE511-DMA.md`, `WAVE511-PROOF.md`, `WAVE511-FIRMWARE.md`, `WAVE511-LINUX.md`. The OpenMAX path names `chagall.bin` (949120 bytes). The StarFive `wave5` path requests `wave511_dec_fw.bin`. A 2026-11-28 VisionFive 2 report says a 952768-byte copy of that second name finished a stream that the 949120-byte file hung. `chagall.bin` and `LICENSE.txt` are on the laptop under `local-build/wave511-fw/` and are not in the running image. Do not commit the blob without `LICENSE.txt`.

## Wave511 firmware init and H.264 decode, polled, no IRQ — pending

*2026-12-03. Written and compiled; not yet run on hardware.*

* **Seen:** the November 30 firmware loader wrote only `CODE_BASE` and `CODE_SIZE` before `INIT_VPU`, wrote each remap page's control word after its addresses, and never checked `W5_RET_SUCCESS`. Linux `wave5_vpu_init()` also writes `CODE_PARAM`, `TEMP_BASE` (code buffer + 2 MiB), `TEMP_SIZE` (1 MiB), `HW_OPTION`, the backbone FIO words and `SEC_AXI_PARAM`, and writes the remap control word first.
* **Why it matters:** without a temp buffer the firmware may refuse or misbehave silently; a busy bit that clears does not by itself mean init succeeded.
* **Fix:** `firmware.cpp` now follows the wave5 order and register set (offsets taken under wave5's BSD-3-Clause option) and only marks the firmware running when `W5_RET_SUCCESS` is non-zero. `decode.cpp` adds a whole-stream H.264 decode (`CREATE_INSTANCE`, `INIT_SEQ`, `SET_FB` linear then compressed, `DEC_PIC`, `DESTROY_INSTANCE`) driven from an ioctl in the caller's thread, polling `W5_VPU_VPU_INT_STS` instead of installing a PLIC handler. Buffers are `B_32_BIT_CONTIGUOUS` areas flushed with SiFive Flush64 (the `DwmacDevice::_FlushPhys` stores) both before the VPU reads and before the CPU reads what it wrote. If an instance cannot be destroyed, its DMA areas are deliberately leaked rather than freed under a live DMA engine.
* **Proof to look for:** `wave511_h264_test` prints `MATCH` against `0xcda2a1b9`, FNV-1a 32 of frame 0 luma from ffmpeg's software decode of the 320x180 test clip (H.264 is bit-exact, so hardware must match). Notes: `WAVE511-DECODE.md`. Code: `src/add-ons/kernel/drivers/video/wave511_jh7110/decode.cpp`, `firmware.cpp`; `src/bin/wave511_h264_test/`.

## Wave511 firmware start at boot killed the SDIO Wi-Fi (Orange Pi RV, 2026-12-03)

* **Seen:** four boots of the test image that loaded `chagall.bin` inside the driver's attach. Each one timed out in INIT_VPU
  (`init still busy after 1000 ms`), and each one then lost the AP6256 Wi-Fi: `bwfm` found the SDIO card, but every CMD52 got
  a response error (`RINTSTS 0x6`) and attach failed. A full power-off did not help. The same image without the firmware load
  had working Wi-Fi.
* **Likely cause (not proven):** a half-started VCPU left out of reset making bus or DMA traffic.
* **Fix in the next image:** never start device firmware during boot. The load runs from an ioctl after the desktop is up, and
  a failed init puts the block back into reset right away. Other JH7110 ports should do the same with any co-processor
  firmware.
* **Also:** wired Ethernet (`dwmac`) works with a fixed address when no DHCP server is present:
  `ifconfig /dev/net/dwmac/0 10.42.0.2 netmask 255.255.255.0 up`.

## Orange Pi RV: wrong Wi-Fi password -> kernel panic (bwfm, 2026-12-03) — fix pending board test

* **Seen:** on the test-wave511-fw2-2026-12-03 image (the first boot in a while where the AP6256 attached), typing a wrong WPA
  password panicked the kernel. Serial showed nothing; no KDL text or syslog from that boot was saved, so the faulting
  instruction is **not known**. Not related to the Wave511 driver.
* **Most likely cause (from the code, not from a backtrace):** OpenBSD's bwfm and net80211 assume the kernel lock is held
  through a whole state change. On Haiku each firmware command waits for its reply with `tsleep()`, which drops Giant. So the
  ioctl path and the event task ran interleaved at every firmware command. A failed WPA join is the busiest case for this:
  the AP drops us (LINK down -> the task rescans), wpa_supplicant times out and leaves (`MLME_DEAUTH` -> ENETRESET ->
  `bwfm_stop()` + `bwfm_init()`), then the new password comes in as one more join, which is three ENETRESETs (NWID, WPAPSK,
  WPAPARMS), each one a stop + init. One thread freed every node and set INIT while the other was half-way through SCAN or
  AUTH and then finished it on the state that had just been torn down. Two BCDC control requests were also in flight at
  once (the firmware handles one; Linux brcmfmac uses a mutex). The resets also counted as "aborted scans", so a few
  retries could start the chip-restart thread, which had never run on hardware. That thread purged the tx queue without
  Giant and detached the chip while the ioctl or the task was still using it.
* **Fix:** a state gate in `dev/ic/bwfm.c` (`bwfm_state_lock()`/`bwfm_state_unlock()`). It is a sleeping flag under Giant,
  recursive for the thread that holds it, and taken by `bwfm_ioctl()`, `bwfm_task()` (events and async key commands),
  `bwfm_watchdog_task()` and the SDIO chip-restart thread. The SDIO bus thread never takes it, because it has to keep
  reading replies. While the gate is held, AUTH/ASSOC events go to the task instead of changing state on the bus thread,
  and the task now handles AUTH/ASSOC success itself. This also fixes a silent hang: an AUTH event that arrived before
  `ic_state` became AUTH was dropped, and the join never finished. A completed scan resets the aborted-scan counter, so a
  chip that is answering is not restarted. The restart thread (`dev/sdmmc/if_bwfm_sdio.c`) takes the gate before it sets
  `sc_restarting`, and purges the tx queue under Giant.
* **Missing evidence:** the KDL screen (photo) or `/var/log/syslog` (`bwfm: event ...` lines) from a panicking boot. If the
  panic comes back with this fix, those lines are needed.
* **Other ports:** any OpenBSD-net80211 driver on Haiku whose firmware commands sleep has the same problem: serialise the
  driver's entry points, because `tsleep()` does not keep the big lock.

## Orange Pi RV: no way to leave a Wi-Fi network, and no scan while associated (bwfm, 2026-12-04) — fix pending board test

* **Seen (test-next-2026-12-04, AP6256/BCM43456):** "I am unable to leave a network and then scan for available networks.
  There is no option to leave a network either." Joining, switching networks, wrong password then the right one, and
  disable/enable all worked. Serial during a switch: three `X -> INIT` lines, a few `bwfm: event 54` (BWFM_E_IF, 5 bytes of
  interface data, not a scan result) and two `bwfm: unexpected scan result (4)`, then `connect: join sent` and RUN.
* **Why, part 1 (UI):** Haiku has `BNetworkDevice::LeaveNetwork()` and `ifconfig <device> leave` (net_server ->
  wpa_supplicant -> `IEEE80211_IOC_MLME` DEAUTH -> empty NWID), but neither the Deskbar NetworkStatus menu nor the Network
  preferences offer it. Upstream Haiku has the same gap.
* **Why, part 2 (scanning):** with OpenBSD net80211 on Haiku a scan request (`IEEE80211_IOC_SCAN_REQ`) is a no-op in the
  wlan glue (`ieee80211_haiku.cpp`); it only reports whether the device happens to be in SCAN. Intel drivers rescan via
  their background-scan hook, but OpenBSD's bwfm has none. So once associated the node table is never refreshed, while the
  glue ages nodes out whenever results are read (`ieee80211_clean_inactive_nodes()`, 10 raises at >= 5 s): after about a
  minute the menus show only the current network, or nothing. Also, while joining (or failing to join) a named network,
  bwfm's escan asks only for that SSID (directed probe), and the firmware then reports only that network, so every other
  network vanished from the menus.
* **"unexpected scan result (4)" is (normally) harmless:** status 4 = BWFM_E_STATUS_ABORT. A join is three ENETRESETs
  (NWID, WPAPSK, WPAPARMS), each a `bwfm_stop()` + `bwfm_init()`; every stop aborts the escan the previous init started.
  The event task waits on the state gate meanwhile, so it sees those aborts only after the last init's scan is running
  (`ic_state` is SCAN again, not INIT, so the OpenBSD "abort after SCAN -> INIT" check doesn't match). The last scan then
  completes and the join goes on, as in the log. But if an abort ever *was* for the current scan, nothing restarted it and
  net80211 stayed in SCAN for good.
* **Fix:**
  * `src/apps/networkstatus/NetworkStatusView.cpp`: "Disconnect from wireless network" in the Deskbar menu when associated
    (`LeaveNetwork()`), and a scan request each time the menu opens.
  * `src/preferences/network/InterfaceView.{cpp,h}`: a "Disconnect" button for an associated wireless device; also asks
    for a scan every 30 s while networks are listed (before: only when the list was empty).
  * `src/libs/compat/openbsd_wlan/net80211/ieee80211_haiku.cpp`: `IEEE80211_IOC_SCAN_REQ` in RUN passes `SIOCS80211SCAN` to
    the driver (net80211 itself ignores it, so other OpenBSD drivers are unchanged).
  * `broadcomfullmac/dev/ic/bwfm.c`: `bwfm_list_scan()` handles `SIOCS80211SCAN` in RUN: a wildcard firmware escan
    without leaving the network, with `IEEE80211_F_BGSCAN` set so net80211 keeps the RSN IEs of the results; at most one per
    5 s, not during a WPA handshake; nodes are not freed first (the glue reads one node per ioctl); the end of that scan only
    clears the flag (no `ieee80211_end_scan()`, whose background path would roam). Escan requests with a wanted SSID also
    carry the wildcard SSID (as Linux brcmfmac gets from cfg80211). A scan watchdog (`bwfm_scan_watchdog()`, called from the
    SDIO poll thread in `dev/sdmmc/if_bwfm_sdio.c`) restarts a scan still running after 20 s and drops a stale list-scan flag.
* **Not changed:** after a leave the NWID is empty, so OpenBSD net80211 would join an *open* network on its own if one is in
  range (its normal "-nwid" behaviour; WPA networks are never joined without a password).
* **Reusable:** any OpenBSD-net80211 driver on Haiku without a bgscan hook needs a way to scan in RUN, or its network list
  empties a minute after associating; FullMAC firmware can scan while associated (Linux does it for every user scan).

## Wave511 mid-stream stall = firmware task buffer used linearly (2026-12-03) — cause and fix confirmed

* **Seen:** H.264 decode stops with one DEC_PIC queued but never started, at a point that fits "bitstream bytes + ~3 bytes per
  macroblock per picture ≈ free task-buffer space". A high-water scan shows the firmware writing the task buffer straight
  through and never reusing it; the param regions are never touched. Doubling the task buffer doubles the clip length that
  decodes (clean 1080p: 300/300 at 174 fps).
* **Not the cause:** cache flushing, bitstream ring layout/size, frame-buffer display flags, report queue, work buffer size.
* **Resolved:** the layout constants, see the next entry (vendor-SDK layout, confirmed on hardware).

## Wave511: chagall.bin needs the vendor-SDK task-buffer layout (2026-12-03) — confirmed

* **Seen:** H.264 decode on the Orange Pi RV stopped mid-stream (DEC_PIC queued, never started) once the firmware had
  written ~9.3 MB into a 15.5 MB task buffer. A high-water scan showed linear writes, no reuse; a 2x buffer doubled the run.
* **Why (confirmed on hardware, image test-wave511-cq4-2026-12-03):** `chagall.bin` is the StarFive vendor-SDK firmware (soft_3rdpart wave511: VLC_BUF_NUM 3,
  COMMAND_QUEUE_DEPTH 4). We used the Linux wave5 values (2, 2), which go with `wave511_dec_fw.bin`.
* **Fix:** task buffer vlc*3 + param*4 and CQ depth 4 (`decode.cpp`, ioctl v5). Any port pairing a Wave5 firmware blob with
  a driver must take the layout constants from the SDK that ships that blob.
* **Result:** long clips decode to the end: 1080p clean 10 s 300/300, 1080p Baseline 168.5 fps, High 152 fps, 720p
  ~290-304 fps, every first frame byte-exact with ffmpeg; `--linux-layout` (2/2) still stalls (control). Board log:
  `~/beacon/serial-logs/wave511-cq4-boot-2026-12-03/experiments.txt`. The streaming API (ioctl v6) uses the same layout.

### FFmpeg wrapper decoder with a software fallback aborts at decode.c:564 (fixed 2026-12-04)
- **Symptom:** Netfarer's `h264_wave511` wrapper (FFmpeg 4.3) called `abort()` as soon as its internal software h264 context returned a frame: `Assertion (frame->private_ref && ...sizeof(FrameDecodeData)) || !(avctx->codec->capabilities & AV_CODEC_CAP_DR1) failed at libavcodec/decode.c:564`.
- **Cause:** the outer codec sets `AV_CODEC_CAP_DR1`, so FFmpeg expects every frame it returns to carry per-frame decode data. Frames from the inner context's `avcodec_receive_frame()` have already had theirs freed. Hardware frames were fine because they come from `ff_get_buffer()`, which attaches it.
- **Fix:** call `ff_attach_decode_data(frame)` on every frame passed up from the inner context.

## Wave511 copy-out: 2 ms per MB from per-line Flush64 + a plain kernel memcpy, and a double copy in ffmpeg (2026-12-04) — v7 built, board split pending
* **Seen:** `STREAM_GET_FRAME` cost 6.1-6.6 ms per 1080p I420 frame (about 2.1 ms/MB at every size), while the VPU decodes at 157-199 fps. Through the ffmpeg wrapper the picture was copied a second time (bounce buffer -> `AVFrame`), so 1080p played at 70-75 fps.
* **Facts (from the source):** the DMA frame buffers are ordinary cached areas (not uncached). Each copy-out did one Flush64 store + `fence iorw` per 64-byte line of the whole buffer, then read every line from DRAM (455 us/MiB after a flush, v2 self-test). On riscv64, kernel `user_memcpy()` is setjmp + `generic_memcpy.c`, an 8-byte load/store loop with no unrolling, so a load miss stalls the in-order U74 on every line. (Since 2026-12-04 pending: the kernel uses the unrolled, alignment-safe `beacon_string_riscv64.h` copy instead; see the libroot `memcpy` entry.) A kernel add-on can use `user_access()` from `<arch/user_memory.h>`, because the kernel exports `setjmp`/`longjmp`.
* **Changed (ioctl v7):** flush only the cropped rows that get copied. Copy with an unrolled 64-byte loop plus a load 256 bytes ahead, inside one `user_access()` per plane. Added `WAVE511_STREAM_GET_FRAME_PLANES`, which copies straight into the caller's planes and strides, so ffmpeg wrapper v3 writes into Firefox's `get_buffer2` texture with one copy and no bounce buffer. `flush_usecs` splits the flush from the copy. Test switches: `--one-fence` and `--plain-copy`.
* **Reusable:** (1) For a big device-to-user copy on this SoC, flush only the range you read. Use an unrolled copy, not `user_memcpy`. Let the caller pass strides so userland needs no bounce buffer. (2) Versioned ioctls can stay compatible by buffer length: `GET_INFO` with the old 16-byte struct reports version 6, so clients that test `version == 6` keep working against a v7 driver.
* **Pending:** board numbers for Flush64 vs copy, and whether one fence per walk is safe (`board_v7.sh` in `~/beacon/local-build/ffmpeg-wave511_v3/tools/`).

## DC8200 overlay plane for video, and the real cost of the uncached frame buffer (2026-12-04) — pending (stage 1 built, not run)
* **Seen:** Netfarer shows 3-7 fps with hardware H.264 decode at ~5 % CPU. Drawing is the bottleneck: YUV->RGB, composite, app_server's back buffer, and `_CopyBackToFront` into a front buffer that, since rv61, is the **uncached** DDR alias. Every screen byte is an uncached store. The old 20 Hz ccache flusher thread no longer runs (`frame buffer is uncached, no flusher needed`).
* **Facts (StarFive Linux vs_dc_hw.c, board logs):** the JH7110 DC8200 is revision 0x5720 (6 layers). Overlay 0 at offset +0 (0x1540 config, 0x15c0/0x1840/0x1880 addresses, 0x17c0 size, 0x1640/0x1680 position) is on display 0 (HDMI), scales 1/3x..10x, and reads NV12, I420 (YV12 code), YUYV and RGB directly. Registers latch at vsync inside a bracket: 0x2518 bit0 hold, layer "valid" bit (0x1540 bit31 / 0x1cc0 bit12). Addresses are 32-bit (buffers below 4 GiB). The DC does not snoop the L2: Flush64 the picture first, and program the memory-port address, never the alias. The colour keys are source keys, so Haiku's destination-key overlay model needs a z swap (overlay z0, primary z1 with key transparency).
* **Changed:** new stage-1 test driver `src/add-ons/kernel/drivers/graphics/dc8200_overlay` (GPL-2.0, publishes `misc/dc8200_overlay`) and `src/bin/dc8200_overlay_test`, which shows a static picture, optionally scaled or keyed, and benchmarks uncached-alias writes vs cached+Flush64. Design and register map: `docs/beacon/DC8200-OVERLAY.md`.
* **Reusable:** any Haiku-family port on JH7110 (Renku, air/OS) can lift the register map and commit order. Wave511 linear frames are already DMA-contiguous below 4 GiB, so they can be scanned out with zero copy once the strides are 32-byte aligned.

### A Haiku shared library without a `.comment` section fails to load its dependencies (confirmed 2026-12-04)
- **Symptom:** a rebuilt Netfarer `libxul.so` would not load: `runtime_loader: ... Could not find .comment section`, `Failed to get gcc version`, then `Cannot open file libbe.so`, although libbe.so was in place and the old libxul (same NEEDED list) loaded fine.
- **Cause:** Haiku's runtime_loader reads the compiler version from `.comment` to pick the ABI library search paths. The new link had no `.comment` (stripped or never emitted), so the loader searched the wrong paths.
- **Fix:** add a `.comment` holding `GCC: (GNU) <version>`, e.g. `objcopy --add-section .comment=comment.bin --set-section-flags .comment=noload,readonly`, or make sure the link keeps it.

- **Root cause found (2026-12-04, nf-perf_v1):** the link does emit `.comment` (`Linker: LLD`, `GCC: (GNU) 13.3.0`, rustc, clang); `llvm-strip --strip-all` removes it. Strip with `llvm-strip --strip-all --keep-section=.comment` and nothing has to be added back.

### Netfarer: SpiderMonkey's riscv64 JIT saw no Zba/Zbb on Haiku (2026-12-04) — pending (built, not yet run on a board)
- **Seen:** the JIT is compiled in (`JS_CODEGEN_RISCV64`) and runs, but `ComputeRVExtensions()` in `js/src/jit/riscv64/Architecture-riscv64.cpp` only asks Linux `riscv_hwprobe`; on Haiku it returned nothing, so JIT code used plain RV64G although the JH7110 U74 has Zba and Zbb (OpenSBI `Base ISA: rv64imafdcbx`, U-Boot `rv64imacu_zba_zbb`).
- **Cause:** Haiku has no hwprobe, and user mode cannot read `misa`.
- **Fix:** probe once at JIT init with one instruction per extension (`sh1add`, `min`, `bset`, `czero.eqz`) under a temporary SIGILL handler + `sigsetjmp`. The riscv64 Haiku kernel (`arch_int.cpp` `SendSignal`) delivers SIGILL straight to an installed handler. `RISCV_EXT=rv64g` turns the extensions off again; `NETFARER_JIT_INFO=1` prints what was found.
- **Reusable:** any Haiku-family riscv64 port running SpiderMonkey (or another JIT) can use the same probe.

### Netfarer: quitting from outside crashed the parent with "You need to have a valid app_server connection first!" (2026-12-04) — pending (built, not yet run on a board)
- **Seen:** `quit application/x-vnd.Mozilla-Firefox` while YouTube loaded: debug_server stops the parent MainThread with that message.
- **Cause:** `HaikuApplication::QuitRequested()` returned true once `nsAppShell::Run()` had returned. Gecko only then closes windows, deletes BBitmaps and stops the compositor, but the BApplication (and its app_server link) was already gone.
- **Fix:** `QuitRequested()` now only asks Gecko to quit and returns false. Gecko ends the BApplication itself at the very end (`nsWidgetHaikuModuleDtor()` -> `HaikuApplication::Shutdown()`, which posts `_QUIT_` and never comes back through `QuitRequested()`). File: `widget/haiku/HaikuApplication.cpp`.

### JH7110 DC8200 overlay plane 0 shows YUV directly (confirmed 2026-12-04)
- `dc8200_overlay` (stage 1) displayed XRGB, NV12, I420 and YUY2 test bars and a 2x scaled picture correctly on the Orange Pi RV over HDMI; hiding restores every register. See docs/beacon/DC8200-OVERLAY.md.
- Measured on the board: writes to the uncached frame-buffer alias run at 741 MiB/s, faster than cached writes plus Flush64 (about 500 MiB/s combined), so the uncached frame buffer is the right choice; Flush64 costs 60.5 ns per 64-byte line.

### DC8200 destination colour keying works with a key RANGE; streaming video on overlay 0 (confirmed 2026-12-04)
- **Seen:** the stage-1 `show --keyed` test showed the bars only inside the key-coloured window, with the desktop intact (user confirmed on HDMI). Swapping the z order (overlay at z 0, primary at z 1 with source-key transparency, primary format forced to XRGB) gives Haiku's destination-key model on this source-key hardware.
- **Use:** the key registers 0x1508/0x1510 take a per-channel range. Netfarer fills the video rect with (16, 0, 16) and keys (1..16, 0, 1..16). That range also matches the key darkened by a translucent black overlay (player control gradients), but not pure black, so black windows over the video stay opaque. Set the background colour 0x1528 (U-Boot leaves 0xdeadbeef light blue) to black while keyed, so a stray key-range pixel outside the overlay shows black.
- **Streaming (driver version 2):** buffers come from one contiguous pool mapped through the uncached alias as a cloneable area. The client writes the frame with 64-bit stores (no flush), and FLIP swaps the address inside the 0x2518 hold bracket. The pool is never freed while a clone may exist, because a stale clone would otherwise write into reused RAM. Files: `src/add-ons/kernel/drivers/graphics/dc8200_overlay/`, Netfarer `gfx/webrender_bindings/HaikuVideoOverlay.cpp`. Board (1.5 GHz): `dc8200_overlay_test stream` 720p at 30 fps copies a frame in 3.4 ms (10% of one core), 1080p at 60 fps in 8.0 ms, flip 5-20 us. Moving and scaled planes were smooth with no tearing (user). Netfarer showed a 720p video on the overlay with the right placement and colours.
- **Gotcha (Netfarer):** WebRender reports the video rect in the `StartCompositing` dirty rects on every new picture. Unless that rect is dropped while the video is on the overlay, the window is repainted with the key every frame (21 ms present, app_server 14%). Dropping it brought presents from 27/s to 2/s.

### Screenshots and screen recordings missed the hardware video (DC8200 overlay); reads of the uncached front buffer were slow (2026-12-09) — pending (compiled for riscv64 and host-tested, not yet run on a board)
* **Seen:** on the JH7110 boards the Screenshot tool, `BScreen::ReadBitmap()` and Beacon Screen Recorder showed the colour key (magenta-black, 16,0,16) or plain black where Netfarer's video played; one screenshot (0.7 RC2, 2026-12-07 19:42) was fully black.
* **Why:** the video (zero-copy from Wave511) and fullscreen GL games (scan-out) sit on DC8200 overlay plane 0, which the display controller mixes in at scan-out. app_server's frame buffer only holds the key colour (keyed video under the desktop) or whatever was under a fullscreen scan-out, mostly black: a screenshot taken while a fullscreen GL game used scan-out is all black. That is the likely cause of the black shot (not confirmed); a running screen saver gives a black shot too (expected: that is what is on screen). Separately, `DrawingEngine::ReadBitmap()` read the **front** buffer, which on the JH7110 is the uncached DDR alias: every load is a bus transaction, so a full 1080p read (8 MiB) was the recorder's main cost.
* **Fix:** (1) `dc8200_overlay` version 4 publishes a second, non-exclusive, read-only device `/dev/misc/dc8200_overlay_capture` with one ioctl, `DC8200_OVERLAY_GET_CAPTURE` (state of the shown stream: format, strides, crop, screen rectangle, key range, background, shown buffer offset, cloneable alias area). (2) app_server `composite_hardware_overlay()` (new `src/servers/app/drawing/OverlayCapture.cpp`, MIT), called at the end of `DrawingEngine::ReadBitmap()`: clones the alias area read-only once, copies each needed source row with aligned 64-bit loads into cached memory (never per-pixel uncached loads), converts NV12/I420/YUY2 (BT.709 or BT.601 limited range, as configured) or XRGB to RGB, scales bilinearly into the screen rectangle on up to four cores (`parallel_rows`), and mixes it the way the DC does: on top, or keyed (only desktop pixels inside the key range per channel; key pixels outside the rectangle get the background colour). (3) `ReadBitmap()` reads the cached **back buffer** in 32-bit modes (`_CopyToFront()` copies those bytes unchanged) unless a connected BDirectWindow (e.g. SDL2) or a BWindowScreen draws into the front buffer alone (`Desktop::FrontBufferHasDirectWriters()`, checked by `ServerApp` before taking the drawing lock; new `frontBufferOnly` argument, default true for other callers).
* **Cost when nobody captures:** none. Nothing is opened before the first screen read; video playback, FLIP and the scan-out path are unchanged. On boards without the driver (K1: RV2, Jupiter; no overlay, video is drawn normally) the open fails and is retried at most every 5 s.
* **Host test:** keyed NV12 2x upscale (key range, stray key -> background, opaque desktop pixel kept), on-top clipping with an offset capture rectangle, YUY2 BT.709 2:1 downscale, I420 BT.601 and XRGB colours: all as expected.
* **Reusable:** any compositor whose video or game plane is a hardware layer needs its screen-read path to mix that layer back in; read source rows from uncached/write-combined memory in bulk, then convert from cache. A non-exclusive "observer" device node next to an exclusive one keeps the owner model intact.
* **Files:** `src/add-ons/kernel/drivers/graphics/dc8200_overlay/` (`dc8200_overlay.cpp`, `dc8200_overlay_ioctl.h`, README), `src/servers/app/drawing/OverlayCapture.{h,cpp}`, `drawing/DrawingEngine.{h,cpp}`, `drawing/interface/remote/RemoteDrawingEngine.{h,cpp}`, `drawing/Jamfile`, `Desktop.{h,cpp}`, `ServerApp.cpp`. Patch: `~/beacon/local-build/overlay-capture_v1/overlay-capture.patch`.

## Storage / boot volume

### The SD image's boot volume never grew past 1.4 GiB; it now fills the card (2026-12-04) — pending (host-tested, not yet on a board)
* **Seen:** on a 32 GB card the BFS system partition stayed at 1.4 GiB, about 30 GB unused; the Orange Pi RV ran out of space installing libxul.
* **Why:** the SD image (build/jam/images/MMCImage) is written as is: MBR with EFI FAT (entry 1), BFS (entry 2) and the VisionFive 2 FAT (entry 3) physically *after* BFS, so nothing could grow. Nothing in Haiku grows a boot volume either, and the obvious tools do not work on a mounted one:
  * `resizefs` goes through `BPartition::Resize()`, which insists on resizing the content, and the BFS disk system offers no resize (`bfs_resize()` is `#if 0`).
  * The BFS back-door ioctl `BFS_IOCTL_RESIZE` (ResizeVisitor) can run on a mounted volume, but growing moves whatever sits behind the bigger bitmap (on our image: the index directory at block 4141) and changes inode IDs under live vnodes (the needed `change_vnode_id()` does not exist), and `Volume::ResizeBlockCache()` deletes and recreates the block cache while other threads may use it. Not safe on a running system.
  * After the disk device manager resizes a partition (`KPartition::SetSize()`), devfs keeps the size the partition node was published with (`devfs.cpp` `partition->info.size`), so a mounted volume cannot use the new space before a reboot anyway.
* **Fix (two steps, no data ever moves):**
  1. Image: the VF2 FAT keeps table entry 3 but sits *before* BFS (33 MiB), BFS is last at 65 MiB (1 MiB aligned) — `MMCImage`. The BFS volume is made with a new `grow_reserve <MiB>` initialize parameter (`HAIKU_IMAGE_GROW_RESERVE`, 262144 = 256 GiB on riscv64): the log starts after room for a 256 GiB bitmap (16 MiB). Everything up to the log end is reserved, so the format stays plain BFS — the log simply does not start right after the bitmap, which BFS always allowed.
  2. First boot: `beacon_growfs` (launch_daemon job) grows only MBR entry 2 to the card end via `_kern_resize_partition()` with the content size unchanged. On the next mount the BFS add-on (`Volume::_GrowToDevice()`, before the block cache/journal/allocator exist) writes zeroed bitmap blocks into the reserved gap and then commits the new size with one super block write. Volumes without the gap (every normal BFS volume) are never touched.
* **Tested on the laptop:** the real BFS code (bfs_shell) grows 1400 MiB -> 29800 MiB, checkfs clean before/after, 2 GB written past the old end and read back intact, a garbage-filled gap is ignored by the old volume and zeroed by the grow, second mount is a no-op, plain volumes untouched, cap at the reserve; whole-image chain test (new layout, MBR entry 2 grown by the tool's math, BFS grown at mount, EFI and VF2 FAT byte-identical). Tests: `src/tests/add-ons/kernel/file_systems/bfs/beacon_grow/`.
* **Also worth knowing:** BFS initialize parameters are driver-settings text: `"block_size 2048 grow_reserve 1"` is ONE parameter with three values; separate parameters with `;` or a newline.
* **Files:** `src/add-ons/kernel/file_systems/bfs/Volume.cpp` (`Initialize()`, `_GrowToDevice()`), `bfs_disk_system.cpp`, `src/bin/beacon_growfs.cpp`, `src/bin/beacon_growfs_math.h`, `build/jam/images/MMCImage`, `build/scripts/build_haiku_image`, `data/launch/system`, `data/launch/user`. How-to and recovery: `docs/beacon/FILL-CARD.md`.

### Fill-card step 2 never happened after an unclean shutdown: BFS skipped the grow when the log was dirty (2026-12-04) — pending (host-tested; fix not yet on a board)
* **Seen (Orange Pi RV, 32 GB card, test image test-wifi-scan-2026-12-04):** step 1 worked (`beacon_growfs.log`: `decision: resize`, MBR entry 2 = 60581888 sectors, `/dev/disk/mmc/0/1` 31017926656 bytes), but after the restart the volume was still 1.4 GiB, the state stayed `restart-pending` and the syslog had no `growing volume` line. Earlier the same day the 0.5.2 release and respin2 cards grew fine (serial log: `bfs: growing volume "System Disk" from 716800 to 15145472 blocks`).
* **Why:** the boot that grew the partition did not end cleanly: the serial log shows the Wi-Fi driver hanging on SDIO timeouts (`bwfm: SDIO ... Operation timed out`) and then a board reset, with no unmount. On the next boot the kernel saw the big partition (`partition 2 ... size 31017926656, content size 1468006400`) but BFS printed `Replay log, disk was not correctly unmounted...`. `Volume::_GrowToDevice()` runs before the journal exists and returns at once when `log_start != log_end` (a dirty log must be replayed with the old layout), silently, and `Mount()` never tried again after `Journal::ReplayLog()`. So every boot after an unclean shutdown skipped the grow; a board that never shuts down cleanly never grows. The loader splash, the panel cache and the CPU boost were not involved (the BFS code is unchanged since v0.5.2; the loader passes only the partition offset, not its size).
* **Fix:** `Volume::Mount()` remembers whether the log was dirty; after a successful replay (the log is clean then) it deletes the journal and the block cache, calls `_GrowToDevice()` again and recreates the cache (with the new block count) and the journal, all before the block allocator and the root node exist, so nothing else uses the volume. `_GrowToDevice()` now logs `bfs: grow: log not clean, growing after the replay`, and Mount logs `bfs: grow: done after replaying the log`. Cards already in this state (partition grown, volume not) fix themselves on the next boot with the new kernel, clean shutdown or not.
* **Tested on the laptop:** `run_host_test.sh` section 9 copies an image while `bfs_shell` is writing until the copy has a dirty log, enlarges it to 8000 MiB and mounts it: log replayed, volume grown, checkfs clean. All earlier sections still pass.
* **Correction (2026-12-04):** the "restart" in the Seen/Why points above was the user pulling the power (they never use software restart; restart hangs on these boards, see "Restart hangs"). The SDIO timeouts just before the reset in the serial log are the Wi-Fi chip losing power during the unplug, not a shutdown hang. The fix is unchanged and still right: an unplug leaves the BFS log dirty just the same, and growing after the replay covers it.
* **Also worth knowing:** any "do X at mount before the journal" code in BFS must handle a dirty log; boards are often switched off by pulling the power.
* **Files:** `src/add-ons/kernel/file_systems/bfs/Volume.cpp` (`Mount()`, `_GrowToDevice()`), `src/tests/add-ons/kernel/file_systems/bfs/beacon_grow/run_host_test.sh`.

## Image build / release

### Keys baked into an image were refused by sshd: files kept the build host's 0664 mode (2026-12-04) — pending (fix built into 0.5.2, not yet run on a board)
* **Seen:** on test images that carry `home/config/settings/ssh/authorized_keys` (git-ignored UserBuildConfig), sshd refused the key; on the board `ls -l` showed the file `-rw-rw-r--` (test-wave511-fw2-2026-12-03).
* **Why:** `build/scripts/build_haiku_image` copies files into the BFS image with `fs_shell cp`, which keeps the mode of the source file on the build host. With the usual umask 002 that is 0664. OpenSSH runs with `StrictModes yes` and ignores an `authorized_keys` that the group can write (and checks its folder too). Folders made by the image builder are 0755, so only files are affected.
* **Fix:** after "Populating image", `build_haiku_image` gives `home/config/settings/ssh` mode 0700 and `authorized_keys`, `authorized_keys2`, `config`, `known_hosts` and `id_rsa`/`id_ecdsa`/`id_ed25519` mode 0600, if that folder is in the image (`fs_shell chmod`; it fails silently when the folder is absent, so release images without a key are unchanged). Other Haiku-family projects that bake keys or other secrets into images should chmod them the same way: `fs_shell` has `chmod` (not recursive).
* **Files:** `build/scripts/build_haiku_image`.

### Wave511 firmware ships as its own package, like the AIC8800 firmware (2026-12-04) — pending (built, package path not yet run on a board)
* **What:** `chagall.bin` (Chips&Media Wave511, from starfive-tech/soft_3rdpart) may be redistributed in binary form with its licence text (conditions 1-2; no reverse engineering, condition 3). Beacon 0.5.2 ships it unmodified in `wave511_firmware.hpkg` (`build/jam/packages/Wave511Firmware`, `src/data/package_infos/any/wave511_firmware`), installed at `/boot/system/data/firmware/wave511/` with `LICENSE.txt` and `PROVENANCE`, and the licence also in `/boot/system/data/licenses/`. The blob is not in the repository: the package is built only when `BEACON_WAVE511_FIRMWARE_DIR` points at a folder holding `chagall.bin` and `LICENSE.txt` (same pattern as `BEACON_AIC8800_FIRMWARE_DIR`).
* **Driver:** `WAVE511_LOAD_FIRMWARE` now takes the first `chagall.bin` found in `/boot/system/data/firmware/wave511/`, `/boot/system/non-packaged/data/firmware/wave511/`, then `/boot/home/` (the old test location) — `wave511_firmware_find_chagall()` in `firmware.cpp`.
* **Files:** the ones above, `src/add-ons/kernel/drivers/video/wave511_jh7110/{firmware.cpp,firmware.h,kernel_interface.cpp,README.md}`, `data/beacon/wave511_firmware/PROVENANCE`, `build/jam/HaikuPackages`, `build/jam/images/HaikuImage`.

## JH7110: CPU ran at 1.0 GHz (Linux runs it at 1.5 GHz)

*Pending (test image test-cpufreq-2026-12-04, not yet flashed).* Measured
2026-12-04 with a cycle-counter tool: the Orange Pi RV's U74 cores ran at
1.000 GHz under Beacon, 1.5 GHz under StarFive's Debian. Cause: the board
firmware (StarFive / Orange Pi U-Boot 2021.10 SPL) leaves PLL0 at its
1.0 GHz reset value (24 MHz x 125 / 3) with cpu_root = PLL0 and cpu_core /1.
Linux raises it itself: mainline `jh7110-common.dtsi` has
`assigned-clock-rates` cpu_core 500 MHz then PLL0 1.5 GHz, the sys CRG driver
moves cpu_root to the oscillator while PLL0 changes (PLL0 rate notifier), and
cpufreq-dt then takes the 1.5 GHz OPP after raising vdd_cpu. Numbers:
`jh7110.dtsi` OPPs 375/500/750 MHz at 0.80 V and 1.5 GHz at 1.04 V;
VisionFive 2 Lite (JH7110S, `jh7110-starfive-visionfive-2-lite.dtsi`)
312.5/417/625 MHz at 0.80 V and 1.25 GHz at 1.00 V. vdd_cpu is AXP15060
DCDC2 (I2C5, address 0x36; register 0x14, 0.5-1.2 V in 10 mV steps, then
20 mV steps to 1.54 V). StarFive's U-Boot reads a per-chip binning word from
OTP offset 0x7fc (0xef0 = 1.02 V, 0xfff/default = 1.04 V, 0xff0 = 1.06 V,
0x8f0 = 1.00 V, which it treats as a 1.25 GHz part) and patches the 1.5 GHz
OPP voltage. The DT that U-Boot's `bootefi` hands to Beacon has no OPP table.
Other PLL0 children: perh_root (if muxed to PLL0), wave511_vce,
qspi_ref_src, usb_125m, gmac_src, gmac0/1_gtxclk, gclk0 (via pll0_div2).

Fix: `src/system/boot/platform/efi/arch/riscv64/arch_jh7110_cpufreq.cpp`
(MIT, own code) runs once in the EFI loader before ExitBootServices (so the
display snapshot/replay keeps the new values): checks PLL0 is the 1.0 GHz
integer setting, finds the AXP15060 under I2C5 in the DT, reads the OTP
binning, raises DCDC2 first (5 ms settle, read back), scales up the PLL0
children dividers so no peripheral clock rises, moves cpu_root to the
oscillator, reprograms PLL0 (1.5 GHz = 125/2; 1.25 GHz = 625/12 on the
JH7110S or a 1.00 V-binned chip), waits 1 ms, moves cpu_root back. Any error
before the PLL step keeps 1.0 GHz. Log lines "JH7110 cpufreq: before/after"
with measured clock and voltage are in the syslog; the kernel reports the
new clock (`arch_args.cpuFrequency`, `sysinfo -cpu`). Opt out: safe mode
menu "Keep CPU at firmware clock" or `beacon_no_cpu_boost true` in
`~/config/settings/kernel/drivers/kernel`. Side effect to watch: the loader
leaves the I2C5 clock on and out of reset (U-Boot had gated it: "clk
u5_dw_i2c_clk_* already disabled"); this may also matter for the open
"pmic_ops: cannot read pmic power register" restart hang, which needs I2C5.
(It turned out not to matter: U-Boot's ExitBootServices resets I2C5 and the
display replay releases it, see "Restart hangs"; the restart fix is in the
kernel.)

First board run (test-next-2026-12-04, Orange Pi RV): the fallback worked
(stayed at 1 GHz) but the PMIC read failed with "I2C5 read timed out
(status 0xa7)". Cause: the JH7110's DesignWare I2C5 is built with
IC_EMPTYFIFO_HOLD_MASTER_EN. When the TX FIFO runs empty the master holds
SCL low (IC_STATUS 0xa7 = ACTIVITY | TFNF | TFE | MST_ACTIVITY |
MST_HOLD_TX_FIFO_EMPTY) and waits for a command with the STOP bit
(IC_DATA_CMD bit 9). The data byte had already arrived; only the
wait-for-idle step timed out. Fix (test-cpufreq2-2026-12-04): STOP on the
last command of each transfer (as U-Boot's designware_i2c.c does), clear
STOP_DET, and on any error abort and disable the controller so the bus is
released. That run also read the OTP binning word as 0xfffffff0;
StarFive's U-Boot masks it to 0xff0, which it maps to 1.06 V.

Opt-in for 1.5 GHz on the JH7110S (added 2026-12-04, *pending*, not yet run
on a VisionFive 2 Lite): `beacon_jh7110s_allow_1500 true` (same settings file,
or the boot menu safe-mode item "JH7110S: allow 1.5 GHz (at own risk)") makes
the JH7110S, and JH7110 chips with the 1.25 GHz binning word 0x8f0, use the
JH7110's 1.5 GHz preset (125/2) at the JH7110 1.5 GHz voltage: 1.04 V, or the
chip's binned 1.02 V (0xef0) / 1.06 V (0xff0); a 0x8f0 binning (1.00 V) is
for 1.25 GHz, so it gets 1.04 V. Off by default; the loader logs
"JH7110 cpufreq: JH7110S running above its 1.25 GHz rating by user opt-in".
**At your own risk: above the chip's rating, may be unstable, runs warmer.**
Safe mode and `beacon_no_cpu_boost` still win. JH7110 boards are unchanged.
User-facing how-to: `docs/beacon/CPU-CLOCK.md`.

## Boot splash

### The boot splash window is drawn by app_server's own decorator, offscreen (2026-12-04) — pending (compiled and linked for riscv64, not yet run on a board)
* **Wanted:** the boot splash panel should look exactly like a Beacon window ("System Starting" in the user's decorator, tab colour and title font), but the boot loader cannot render fonts or read app_server settings.
* **Found:** app_server's decorators can be run outside app_server. They only need a `DrawingEngine`, a `DesktopSettings` and a font manager: `BitmapDrawingEngine` (already used by `DefaultDecorator` for its button bitmaps) draws into a heap bitmap with no screen, and `GlobalFontManager` works in any process as an un-run `BLooper` (it stays locked by the creating thread; fonts are scanned on demand). The decorators never call into `Desktop`, so a forward declaration is enough; Stack & Tile's `SATDecorator` (base of the built-in Default and of BeDecorator) only adds a drag highlight, so a 10-line shim replaces it. The only other app_server code the drawing libraries pull in is picture clipping (`Canvas`, `ServerPicture`) and client shared memory (`ClientMemory`), which are stubbed. A real `BWindow` read back with `BScreen::GetBitmap()` would have to be visible on screen.
* **Also worth knowing:** the two decorator add-ons export the same `instantiate_decor_addon`; to link both into one program, rename it per object (`ObjectDefines ... : instantiate_decor_addon=...`). `libpainter.a` needs `drawing_support.cpp` from `libasdrawing.a`, which is linked before it; compile that file into the program (or repeat the library). Titled-window tabs use the **bold** font setting, not the plain one (`TabDecorator::_UpdateFont()`).
* **Files:** `src/bin/beacon_splash_render/` (README.md there), `data/launch/user` (`beacon-splash-render`), contract and loader side in `docs/beacon/SPLASH.md`.

### The boot loader can show a userland-rendered window: panel cache + kernel_args field (2026-12-04) — pending (host-tested, not yet on a board)
* **Wanted:** a boot splash that looks like a real window in the user's own tab colour and UI font, although the loader cannot read app_server settings or render fonts.
* **How:** userland renders the window once and stores it as `/boot/system/settings/beacon/splash/panel.bsp` (32-byte "BSPL" header + BGRA rows). The loader reads it after the boot volume is registered as `/boot` (`platform_switch_to_logo()` runs then, also on the riscv64 deferred path), checks it strictly, converts it to 24 bit and blits it with the existing blitters (32/24/16/15 bit). Any failure means the built-in panel. Checks and pixel steps are header-only (`headers/private/kernel/boot/beacon_splash_panel.h`) so a host test runs exactly the same code (`src/tests/system/boot/beacon_splash/`).
* **Opaque icons on a new background:** the built-in stage icons are opaque pictures on the desktop colour. Instead of colour keys in the kernel blitter, the loader moves near-desktop-colour pixels (background, ghost, shadows) onto the panel pixel underneath, once, in the icon buffer it hands to the kernel. The kernel's plain column copies then blend in.
* **kernel_args without breaking old kernels:** new last field `boot_splash_panel` (geometry only, 32 bytes via `kernel_args_malloc()`). The loader sends the bigger `kernel_args_size` only when it actually drew a cached panel, otherwise Haiku's two old sizes (`kernel_args_size_v1`, `kernel_args_size_v1_ucode`), so booting an older kernel keeps working unless a cache is present. Old kernels refuse unknown sizes ("Version mismatch"); pick "show debug output" in the boot menu (no splash, no cache) to boot one anyway.
* **Reusable:** any Haiku-family loader can show userland-made boot art the same way; the size-gated field is a pattern for adding kernel_args data without locking out older kernels.
* **riscv64 deferred path, no new gap (2026-12-04):** the cache is read in `beacon_prepare_deferred_splash()` while the RISC-V screen is still up (efi/video.cpp no longer calls GOP.SetMode for the current mode, so nothing blanks it). With a valid cache the built-in logo is not decompressed at all, so loader work before the splash grows by the file read only (minus ~0.6 MB of inflate). `video_draw_deferred_splash()` now fills the desktop colour *around* the panel and icon row instead of under them, so the centre of the RISC-V screen is never blanked before the panel lands (same lesson as the RISC-V-screen tear).
* **Files:** `src/system/boot/platform/generic/video_splash.cpp`, `headers/private/kernel/boot/{beacon_splash_panel.h,kernel_args.h}`, `src/system/boot/loader/main.cpp`, `src/system/kernel/{main.cpp,boot_splash.cpp}`, `headers/private/kernel/boot_splash.h`, `src/system/boot/platform/{efi/start.cpp,riscv/start.cpp,bios_ia32/long.cpp}`, `data/artwork/beacon/splash_v1/src/{make_splash.py,flat_tab.py}`. Design: `docs/beacon/SPLASH.md`.

## Desktop / launch_daemon

### No tray icons on first boot: launch_daemon only ever handled the first job waiting on a service (2026-12-04) — cause confirmed on the board, fix pending
* **Seen (Orange Pi RV, 0.5.2 and respin2):** on first boot Deskbar had no sound or network icons. `launch_roster log --user` showed "Skipped job beacon-fill-card-notice" **twice** and nothing at all for `first-login` (the upstream job that adds the tray replicants); `launch_roster start first-login` by hand worked and the icons appeared.
* **Why:** both jobs `requires x-vnd.Be-TSKB` (Deskbar). When the desktop target starts, Deskbar's event (`initial_volumes_mounted`) has not fired yet, so `_CanLaunchJobRequirements()` adds each job to Deskbar's pending list. When Deskbar launches, `LaunchDaemon::_LaunchJob()` walks that list; for each job it launched (or skipped) it does `index--; count--` "to remove the job from the pending list", but never removes the entry. So the next turn handles entry 0 again: with pending = {beacon-fill-card-notice, first-login}, the skipped notice job was handled twice and the loop ended before first-login. This hits any service with two or more pending requirers (jobs are kept sorted by name, so a Beacon job named before `first-login` was enough). Upstream Haiku has the same code; it only stayed hidden because stock Haiku has one job requiring Deskbar.
* **Fix:** `job->Pending().Remove(index)` before `index--; count--` (`src/servers/launch/LaunchDaemon.cpp`). Belt and braces: the Beacon jobs `beacon-fill-card-notice` and `beacon-splash-render` no longer `require` Deskbar (`data/launch/user`); `beacon_growfs --notify` (`src/bin/beacon_growfs.cpp`, only when a restart is pending) and `beacon_splash_render --watch` (`src/bin/beacon_splash_render/beacon_splash_render.cpp`) run `waitfor -m application/x-vnd.Be-TSKB` themselves. `data/system/boot/first_login/default_deskbar_items.sh` keeps its earlier `waitfor` + `sleep 3` (harmless).
* **Reusable:** in a Haiku launch file, don't let more than one job wait on the same service until this is fixed in your launch_daemon; or wait in the program (`waitfor -m <signature>`).

### Restart with Wi-Fi joined left the boot volume dirty: bwfm kept hammering a silent chip, and the kernel reset the board right after one sync (2026-12-04) — pending (built into test-shutdown-2026-12-04, not yet on a board)
* **Correction (2026-12-04, after the user's report):** the premise of this entry was wrong. There was no software restart at serial line ~14164: the user unplugged the board (they never use software restart, and agents may not restart it), and the SDIO timeouts just before were the AP6256 losing power during the unplug. The other "restarts" listed below were unplugs too. The dirty volume came from the unplug. The only real software restart that day (test-shutdown, line ~21220) showed the kernel part working (`bwfm: system shutting down: Wi-Fi chip left alone`, `shutdown: all teams gone after 64 ms`, `shutdown: file systems synced, restarting`) and then the firmware restart hang (see "Restart hangs"). The changes below are still sound hardening (a dead chip no longer blocks anything; the kernel waits for killed teams and syncs before the reset) and stay in. The loader's `i2c5_keep_usable_for_firmware()` has no effect on the restart: U-Boot resets I2C5 at ExitBootServices after it runs.
* **Seen (Orange Pi RV, test-wifi-scan-2026-12-04, Wi-Fi joined, user restart after fill-card step 1):** serial log `serial-logs/wifi-panic-2026-12-04_v1/serial-161712.log` lines ~14140-14164: with no driver activity just before (no `-> INIT`, no `wlan_control` lines; the last `bwfm: stats` line shows normal traffic), every SDIO command to the AP6256 suddenly times out (`sdio: ERROR: CMD53 read fn1 addr 0xc020 ... Operation timed out; aborting`, `bwfm: SDIO read_4 fn 1 reg 0xc020 failed`, then 0xc04c, 0xc040, the 0x1000a-c window, fn2 0x8000). That is the SDIO poll thread's service pass (`bwfm_sdio_task()`), repeated every 10 ms. The board reset in the middle of a line (`...; abor`) and the next boot printed `bfs: Replay log, disk was not correctly unmounted...` (line 15105). Every other restart in the same log (several with Wi-Fi joined, lines 2031, 3672, 5312, 6891, 8506, 10333, 12202) printed nothing at shutdown and came back clean.
* **How Haiku shuts down (this is the order that matters):** the registrar quits user apps, then system apps, then background apps (net_server, wpa_supplicant: its BSD driver deinit marks the interface down, i.e. `bwfm_stop()`), kills what is left, then calls `_kern_shutdown()`. `system_shutdown()` (`src/system/kernel/shutdown.cpp`) then, for a restart, only *sends* SIGKILL to every team, calls `sync()` once and immediately calls SBI SRST (OpenSBI "pm-reset" -> AXP15060 over I2C5). No driver is detached and nothing is unmounted. A killed team is still closing its files when `sync()` returns; a BFS close can start a transaction (size / last_modified index update, freeing a deleted-while-open file), so anything slowing the dying teams down leaves a non-empty log at the reset.
* **Why Wi-Fi made that likely (from the code):** once the chip stops answering, (1) the poll thread kept serving it every 10 ms, ~12 failing commands per pass, each printing `sdio: ERROR` lines (not rate-limited in the bus manager) synchronously to the serial port with interrupts off, so CPUs were busy printing during the final phase; (2) every firmware command waited 1 s for a reply that could not come, and a `bwfm_stop()` + `bwfm_init()` is ~30 commands: ~30 s per state change with the state gate held, with net_server / wpa_supplicant stuck in the ioctl (a team in a driver call cannot die, so its files stay open past the sync); (3) after 30 timeouts the chip-restart thread could power-cycle the card in the middle of the shutdown. What made the chip go silent at that moment is not in the log (Haiku prints nothing during shutdown); note that on the Orange Pi RV WL_REG_ON (GPIO62) is driven by the SDIO0 controller's `RST_N` output (DOUT 19 = GPOUT_SYS_SDIO0_RST_N, boot log "jh7110_gpio: GPIO62"), so anything that resets mmc0 or its RST_N register cuts the chip's power.
* **Fix:**
  * `bwfm` (`broadcomfullmac/dev/ic/bwfm.c`, `dev/ic/bwfmvar.h`, `dev/sdmmc/if_bwfm_sdio.c`): `bwfm_bus_unusable()` = `sc_dying` (set first thing in detach) or `sc_bus_dead` (the poll thread sets it after 8 SDIO timeouts in a row, clears it when the chip answers or after a chip restart) or the kernel's `gKernelShutdown`. Then firmware commands fail at once (`bwfm_proto_bcdc_txctl()`, which also waits in 50 ms steps and stops waiting when the bus goes bad), `bwfm_stop()` only takes net80211 to INIT, the link/scan watchdogs don't queue work, the chip restart never starts, the poll thread serves a dead chip every 250 ms instead of 10 ms, and once shutdown or detach began it does not touch the card at all (`bwfm: system shutting down: Wi-Fi chip left alone`). Same idea as Linux brcmfmac (`brcmf_sdio_bus_txctl()` returns -EIO unless the bus state is DATA; `brcmf_sdio_remove()` sets the state DOWN first) and OpenBSD's `bwfm_activate(DVACT_QUIESCE)`.
  * MMC bus manager (`src/add-ons/kernel/bus_managers/mmc/sdio.cpp`, `sdio.h`): CMD53 and INT_PENDING errors are shown for the first 16 failures in a row, then one "further errors are not shown" line until a command works again.
  * Kernel (`src/system/kernel/shutdown.cpp`): `gKernelShutdown` first, `sync()` before killing anything, then after the kills wait up to 3 s until all teams are gone (logs `shutdown: all teams gone after N ms` or lists the ones still alive), then `sync()` twice, log `shutdown: file systems synced, restarting|powering off`, then SRST.
  * EFI loader (`src/system/boot/platform/efi/arch/riscv64/arch_jh7110_cpufreq.cpp`): `i2c5_keep_usable_for_firmware()` turns the I2C5 clock on and releases its reset on every JH7110 boot, also when the CPU boost is opted out or gives up early, so OpenSBI's PMIC restart (the open "pmic_ops: cannot read pmic power register" hang) does not depend on the boost running.
* **Test:** several restarts and shutdowns with Wi-Fi joined; next boot's syslog must not contain `Replay log`; serial must show `shutdown: all teams gone ...` and `shutdown: file systems synced`, and no endless SDIO error stream.
* **Reusable:** on Haiku, never rely on a driver uninit at shutdown (there is none); a driver can read `gKernelShutdown`. Any firmware-command driver should fail fast once its bus is known dead instead of waiting out a timeout per command.

### beacon_splash_render showed up in Deskbar's application list (2026-12-04) — pending
* **Seen:** after every login Deskbar listed "beacon_..._render" as a running
  application, next to Tracker and the user's apps.
* **Why:** the launch job starts `beacon_splash_render --watch`, a BApplication
  that stays running to refresh the boot splash cache when the colours or
  decorator change. Without an `app_flags` resource Deskbar treats any
  BApplication as a normal app.
* **Fix:** a resource file marks it `B_EXCLUSIVE_LAUNCH | B_BACKGROUND_APP`
  (same as launch_daemon and keymap), so it runs but is not listed.
* **Files:** `src/bin/beacon_splash_render/beacon_splash_render.rdef`,
  `src/bin/beacon_splash_render/Jamfile` (`AddResources`).

## Taken from RenkuOS (2026-12-04)

Code and ideas from RenkuOS (<https://github.com/RenkuOS/Source>, tree
`9cf5267739`, mostly by atomozero on a Milk-V Mars, JH7110). Review:
`~/beacon/research/renku-mars_v1/REPORT.md` (local).

### JH7110: no thermal limit at 1.5 GHz; temperature sensor not in the vendor device tree (2026-12-04) — pending (built, image test-renku-2026-12-04 not yet flashed)
* **Seen (RenkuOS, Milk-V Mars):** at 1.5 GHz the board hangs at about 75 C
  under load. Beacon's loader runs JH7110 boards at 1.5 GHz (see "CPU ran
  at 1.0 GHz" above) with no thermal limit at all.
* **Also:** the StarFive / Orange Pi U-Boot 2021.10 device trees that
  Beacon boots with (U-Boot's own DT through `bootefi`) have **no**
  `starfive,jh7110-temp` node, and describe the clocks with the old single
  `starfive,jh7110-clkgen` node (other numbers than the mainline
  `starfive,jh7110-syscrg` binding). A driver that follows the device tree
  (RenkuOS' `jh7110_thermal`, `jh7110_clock_reset`) finds nothing there.
* **Fix:** took RenkuOS' `jh7110_clock_reset` module (unchanged, MIT) and
  `jh7110_thermal` driver (MIT). Beacon changes: on vendor DTs the sensor
  driver attaches to the `starfive,jh7110-clkgen` node and uses the sensor
  at 0x120e0000 with SYS CRG clocks 129/130 and resets 123/124 (mainline
  indices = hardware indices) through the module
  (`JH7110_CLOCK_RESET_HANDLE()`, appended to `fdt_clock_reset.h`). A guard
  thread reads the sensor once a second: at or above 70 C it halves
  `cpu_core` (SYS CRG clock 1; divider only, PLL0 and its other children
  untouched, `cpu_bus` follows as with Linux cpufreq), below 65 C it
  restores the loader's clock. Logged at most once a minute. Settings file
  `jh7110_thermal`: `cpu_guard false`, `throttle_c`, `resume_c`. RenkuOS'
  runtime cpufreq module was **not** taken (it would fight the loader
  boost). `cat /dev/power/jh7110_thermal/0` shows temperature, guard state
  and CPU clock; ActivityMonitor now also opens pch/amd/jh7110_thermal
  (idea from RenkuOS #493) and terminates the text before parsing.
* **Files:** `src/add-ons/kernel/generic/jh7110_clock_reset/`,
  `src/add-ons/kernel/drivers/power/jh7110_thermal/`,
  `headers/private/drivers/fdt_clock_reset.h`,
  `src/apps/activitymonitor/SystemInfoHandler.cpp`.

### JH7110: SYS CRG reset words read-modify-written by several drivers without a shared lock (2026-12-04) — pending (built, not on a board)
* **Seen (code review, RenkuOS PowerVR notes):** the SYS CRG reset assert
  registers `0x2f8 + 4 * (n / 32)` hold 32 resets each. wave511_jh7110
  (`syscrg.cpp`, resets 47-53), pwmdac_jh7110 (`Engine.cpp`, 96, 101, 102),
  powervr_jh7110 (21, 22, 27), dw_mmc (64, 65), dwmac (66, 67),
  StarFive PCIe (30) and the kernel restart path (81) each do their own
  read-modify-write, at most with local interrupts off. On SMP two drivers
  writing the same word at the same time can undo each other's bit
  (e.g. a reset silently re-asserted).
* **Fix:** wave511_jh7110, pwmdac_jh7110 and powervr_jh7110 now assert and
  release SYS resets through `generic/jh7110_clock_reset`, which writes
  under one spinlock and waits for the status bit (1 ms); without the
  module they fall back to the old local write (now with interrupts off).
  Today the words these three use overlap only with boot-time writers
  (PowerVR with PCIe in word 0), so this is preventive. **Follow-up:**
  move dw_mmc, dwmac, PCIe, cdns3 (STG CRG) and the restart path onto the
  module too.
* **Files:** `src/add-ons/kernel/drivers/video/wave511_jh7110/syscrg.cpp`,
  `src/add-ons/kernel/drivers/audio/pwmdac_jh7110/Engine.cpp`,
  `src/add-ons/kernel/drivers/gpu/powervr_jh7110/PowerVRDevice.cpp`
  (`set_sys_resets()`).

### JH7110 PowerVR BXE-4-32 GPU kernel driver (2026-12-04) — pending (built, not on a board)
* **What:** RenkuOS' `powervr_jh7110` (MIT; `rogue/` from Linux
  drm/imagination, `GPL-2.0-only OR MIT`, used under MIT), with
  `powervr_test`, and the firmware `rogue_36.50.54.182_v1.fw` in a separate
  `powervr_firmware` package (`BEACON_POWERVR_FIRMWARE_DIR`). Key hardware
  fact from Icenowy Zheng / Dominique Belhachemi: power Rascal and Dust up
  through `RGX_CR_POWER_EVENT` before releasing the reset, or the SLC, MMU
  and data masters never run.
* **Beacon changes:** default GPU clock 396 MHz (RenkuOS defaults to
  594 MHz; `core_clock_mhz 594` in the `powervr_jh7110` settings file);
  refuses the JH7110S (VF2 Lite) until tested; SYS resets via the shared
  lock (above).
* **Files / docs:** `src/add-ons/kernel/drivers/gpu/powervr_jh7110/`,
  `docs/beacon/POWERVR.md`.

### app_server: copies to an uncached frame buffer are slow from one core (2026-12-04) — pending (built, not on a board)
* **Seen (RenkuOS #638, Milk-V Mars):** the JH7110 frame buffer is written
  without the CPU cache; one core moves about 450 MB/s, four about
  700 MB/s. Back-to-front copies and bitmap scaling for video windows ran
  on one core.
* **Fix:** took #638 unchanged (MIT): `parallel_rows()` splits a row loop
  over up to three helper threads plus the caller for areas of 256 KB and
  more, used in `HWInterface::_CopyToFront()` (B_RGB32/B_RGBA32), the
  nearest-neighbour copy, unscaled `B_OP_COPY` and the non-SIMD bilinear
  filter. RenkuOS measured 1080p -> 1600x900 nearest neighbour 23.9 ->
  ~10 ms, bilinear ~60 -> 18.7 ms, with identical checksums. Beacon's
  DC8200 overlay path (video plane) does not go through this; it helps
  windowed video without the overlay and all large redraws.
* **Files:** `src/servers/app/drawing/ParallelRows.{cpp,h}`,
  `HWInterface.cpp`, `Painter/bitmap_painter/DrawBitmap*.h`.

### PowerVR Vulkan + GL through Zink on the Orange Pi RV: Mesa 26.2.8 pvr cross-built without target LLVM (2026-12-04) — pending (test tree in RAM on the board, not in an image)
* **What:** Mesa 26.2.8 + RenkuOS' four PR #730 patchsets (Haiku winsys on
  `powervr_jh7110`, Zink in the Haiku EGL driver, pvr performance, GL frames
  straight into BGLView), libglvnd 1.7.0 rev 5 merged with Beacon's riscv64
  patch, Khronos Vulkan-Loader 1.4.367 (HaikuPorts patches), vulkaninfo.
  Seen on the board (test-renku-2026-12-04, GPU 594 MHz): vulkaninfo lists
  `PowerVR B-Series BXE-4-32 MC1`, Vulkan 1.2.354, 76 device extensions;
  100 clears pixel-exact; 600 offscreen cube frames 512x512 correct at
  268 fps; windowed cube ~110 fps; GLTeapot through Zink 178-184 fps at the
  default size, 99-103 fps at 800x600 for 60 s (SoC 53.8 C), softpipe 27 fps
  at the default size. No GPU faults in the syslog. Details: `POWERVR.md`.
* **Cross-build without target LLVM:** Mesa's imagination driver needs THREE
  host tools, not two: `mesa_clc`, `vtn_bindgen2` **and `pco_clc`**
  (`-Dprecomp-compiler=system` looks for all of them). Build them for the
  host from the *same patched tree* (RenkuOS' pvr-performance patchset
  changes `pco`) with `-Dmesa-clc=enabled -Dinstall-mesa-clc=true
  -Dprecomp-compiler=enabled -Dinstall-precomp-compiler=true
  -Dtools=imagination` and no drivers. Debian's LLVM 19 is enough
  (Mesa wants >= 15 for CLC); LLVMSPIRVLib must match the LLVM minor
  (19.1). No root needed: the .debs (`libclang-19-dev`,
  `libllvmspirvlib-19-dev`, `libllvmspirvlib19.1`, `spirv-tools`,
  `glslang-tools`) were `dpkg -x`'d into a user folder, `llvm-config` copied
  into a symlink farm of `/usr/lib/llvm-19` + the extracted clang headers
  (llvm-config finds its prefix from its own path), plus a
  `libclang-cpp.so` link and own `.pc` files. libclc is not needed for
  mesa_clc in 26.x (only rusticl / microsoft-clc).
* **RenkuOS libglvnd rev 5 hard-codes their build machine:** its HGL
  `meson.build` hunk sets the private-headers include to
  `/home/atomozero/haiku-mars-build/...`. Dropped; Beacon's
  `sys_root`-prefixed path stays. Rev 5 also builds `-Dtls=false` (Haiku
  gives dlopen()ed libraries dynamic TLS only); Beacon now does the same.
* **Haiku has no Vulkan WSI in Mesa/the loader** (addressed 2026-12-05 with haiku-pi's Mesa WSI, next entry): pvr exposes no
  `VK_KHR_surface`/`VK_KHR_swapchain` here, so stock `vkcube` and
  swapchain samples cannot run (vulkaninfo prints a harmless loader error
  about `VK_KHR_swapchain`). Beacon's `vkcube_beacon` renders offscreen and
  blits into a `BBitmap`. GL is unaffected (Zink uses RenkuOS' EGL path).
* **egl_vendor JSON:** libglvnd resolves a `"./libEGL_mesa.so.0"`
  library_path relative to the JSON file (as the Vulkan loader does), so
  `__EGL_VENDOR_LIBRARY_FILENAMES` can point at a JSON anywhere.
* **Base images ship no libGL/libEGL:** a test tree can live in its own
  folder with `LIBRARY_PATH`, `VK_DRIVER_FILES`,
  `__EGL_VENDOR_LIBRARY_FILENAMES`, `PVR_I_WANT_A_BROKEN_VULKAN_DRIVER=1`,
  `GALLIUM_DRIVER=zink` (`docs/beacon/vulkan/vk-env.sh`). Don't put libEGL in
  `~/config/non-packaged/lib` while Netfarer tests run: its bundled
  `libGL.so.1` would start finding it.
* **Quit GL apps with `hey <app> quit`, not `kill`:** a `kill` of GLTeapot
  logged `GLTeapot killed for a problem in DirectConnected(): Operation
  timed out` (app_server, BDirectWindow).
* **Files:** `docs/beacon/vulkan/` (build scripts, PackageInfos, libglvnd
  patches, vkcube_beacon, GLTeapot build), work tree `~/beacon/vulkan`.

### Vulkan WSI on Haiku: stock vkcube and Sascha Willems samples in Haiku windows on the PowerVR GPU (2026-12-05) — pending (RAM test tree on the Orange Pi RV, not in an image)
* **What:** `VK_KHR_surface` + `VK_KHR_swapchain` for Mesa's pvr driver on Haiku, reusing the haiku-pi project's MIT Mesa WSI (<https://github.com/haiku-pi/mesa> `rpi4` `7ecda74bc02d`, `wsi_common_haiku.cpp`, `vk_haiku_surface.h`). Apps chain `VkHaikuSurfaceCreateInfoMESA` (sType 1000256900, a `BView *`) to `VkHeadlessSurfaceCreateInfoEXT`. Seen on the board: stock vkcube ~150-175 fps (500x500), Sascha Willems triangle ~66 fps and gears ~52 fps at 1280x720, all drawn correctly in titled windows and quitting with `hey`.
* **Prior art checked:** Khronos and HaikuPorts have no Haiku surface extension; X512's 2021 lavapipe WSI add-on opened a window of its own (no app API); RenkuOS PRs #725-#730 have no WSI. haiku-pi's API needs no new entry point, so the Khronos loader and existing headless-capable apps (Sascha Willems' `USE_HEADLESS` build) need only a few lines.
* **Loader gotcha:** Vulkan-Loader 1.4.367 copies each surface create info for its lazily created driver surfaces and **fails `vkCreateHeadlessSurfaceEXT` with `VK_ERROR_EXTENSION_NOT_PRESENT`** if the pNext chain holds a struct it does not know. It must list the Haiku struct (`loader/wsi.c`, size = `sizeof(VkHeadlessSurfaceCreateInfoEXT) + sizeof(void *)` = 32 on LP64; a size of `4 + 3 * 8` = 28 would cut off the view pointer because of padding).
* **Zero copy needs a wired area:** the WSI hands the driver a `BBitmap` built on its own area (`BBitmap(area_id, ...)`) through `VK_EXT_external_memory_host`. Our `POWERVR_IMPORT_AREA` refuses anything but `B_FULL_LOCK` areas, so haiku-pi's `B_NO_LOCK` would silently fall back to the CPU-copy path; Beacon allocates the area `B_FULL_LOCK`. Cache coherency works without driver flush/invalidate code because the kernel writes back and invalidates every mapped buffer at each submit and wait.
* **Stock vkcube on Haiku:** `cube.c` needs a platform (`--wsi haiku`), `gettime.h` and `main()` guards for `__HAIKU__`; Vulkan headers must come after `cube_functions.h` defines `VK_NO_PROTOTYPES`. Sascha Willems: tinygltf includes `<wordexp.h>` (Haiku has none); `triangle.cpp` has its own `main()` behind `__linux__`.
* **Re-tested RenkuOS' known issues:** `occlusionquery` reproduced (fragment job faults at GPU VA 0, `VK_ERROR_DEVICE_LOST`); `computenbody` is not hung but runs at 0.5 fps: 16 KB shared memory + 8 bytes of barrier counters exceeds pco's 75% threshold of the 16 KB local-memory limit, so shared memory is lowered to global memory. Opt-in knob `PVR_SHMEM_SPILL_THRESHOLD` added for the experiment (default unchanged).
* **Files:** `docs/beacon/vulkan/wsi/` (patches, build/package scripts, PackageInfos, board test script), `docs/beacon/POWERVR.md` ("Vulkan in a Haiku window"), work tree `~/beacon/vulkan` (`pkg/vk-test_v4.tar.gz`, `pkg/hpkg_v3/`).

### PowerVR: the GPU stops starting ("start failed: Out of memory") once memory below 4 GiB is fragmented (2026-12-05) — fixed in source (compile-tested), not yet run on a board
* **Seen (Orange Pi RV, test-renku-2026-12-04):** after ~10 Vulkan app runs, while another test was streaming video through Wave511, every new Vulkan process failed: syslog `powervr_jh7110: start failed: Out of memory`, vulkaninfo "Failed to detect any valid GPUs". 7.6 GB of RAM was free.
* **Why:** when the first client opens the GPU, `PowerVRDevice::Start()` calls `FirmwareHeap::Init()`, which creates an 8 MiB `B_32_BIT_CONTIGUOUS` area each time; when the last client closes, it is freed again. Wave511 and the GPU both need contiguous memory below 4 GiB, and file cache/ramfs pages fragment it, so an 8 MiB run may not exist later.
* **Fix (2026-12-05):** `FirmwareHeap::Init()` now allocates on the first GPU start only, from the boot-reserved Beacon DMA pool (`BEACON_DMA_LONG_LIVED`, top of the pool; `docs/beacon/DMA-POOL.md`), falling back to the old `B_32_BIT_CONTIGUOUS` area when there is no pool or it is full. The memory is kept across GPU power-down/up: `ReleaseMemory()` now calls the new `FirmwareHeap::Clear()` (bookkeeping only), and each later `Init()` clears both bitmaps and zeroes the whole 8 MiB before `_PrepareFirmware()` reloads the image, page table and firmware interface (it already flushes the whole heap with `Sync()` before the MIPS starts). Freed only in `~PowerVRDevice()` (driver unload). The audit found no other per-start contiguous allocation: client buffers are `B_FULL_LOCK`, parameter buffers `B_32_BIT_FULL_LOCK` (not contiguous), GPU page tables and CCBs come out of the firmware heap. Pool budget at 256 MiB is now ~128 MiB used (Wave511 ~100, overlay 12.5, stage-1 picture up to 8, PowerVR 8).
* **Verify on the board:** syslog shows `powervr_jh7110: firmware memory: 8192 KiB at 0x... (Beacon DMA pool), kept until the driver unloads` once; run `vkcube`/`vulkaninfo` 20+ times while a Wave511 stream plays: every run starts, no `start failed`, `firmware ... started` each time.
* **Files:** `src/add-ons/kernel/drivers/gpu/powervr_jh7110/PowerVRDevice.{cpp,h}` (marked "Beacon"), driver `README.md`/`THIRD_PARTY.md`, `docs/beacon/DMA-POOL.md`. Backup of the previous files: `~/beacon/archive/powervr-fwheap-backup_2026-12-05/`.

### Vulkan/GL system packages without environment variables (hpkg_v4 for the 0.7 image, 2026-12-05) — pending (built; softpipe fallback checked on the board, GPU path waits for a boot with the firmware-heap fix)
* **What:** pvr accepts the JH7110's BXE-4-32 (BVNC 36.50.54.182) on Haiku without `PVR_I_WANT_A_BROKEN_VULKAN_DRIVER` (one INFO line per process); Mesa's Haiku EGL tries zink first when `/dev/gpu/powervr_jh7110` exists and neither `GALLIUM_DRIVER` nor `LIBGL_ALWAYS_SOFTWARE` is set, falling back to softpipe. Patch `docs/beacon/vulkan/v4/mesa-beacon-system-driver.patch`; packages `~/beacon/vulkan/pkg/hpkg_v4/`.
* **No path variables needed:** the HaikuPorts Vulkan-Loader patch searches `vulkan/icd.d` under every `find_paths(B_FIND_PATH_ADD_ONS_DIRECTORY)` result (home + system, non-packaged + packaged); libglvnd's Haiku build has the four `add-ons/opengl/egl_vendor.d` folders built in. Ship the ICD in `add-ons/vulkan/icd.d` and the vendor JSON next to `libEGL_mesa.so.0` with `"./"` paths.
* **Why gate zink on the device node:** zink on a machine without a usable Vulkan device fails cleanly (screen NULL -> softpipe), but it loads the loader and every ICD and prints two `MESA: error: ZINK:` lines first. The node check keeps VF2 Lite / JH7110S (GPU driver off) and non-JH7110 machines quiet and fast. When the node exists but the GPU can't start (the firmware-heap OOM), the fallback was seen working on the board.
* **meson DESTDIR gotcha:** `DESTDIR=relative/path meson install -C build` installs under the *build* directory; make it absolute.
* **Package names:** the `package` tool lowercases resolvables (`lib:libGLESv2` is stored as `lib:libglesv2`), so case in PackageInfos doesn't matter; libglvnd-102 now gives versions for every lib it provides.
* **Netfarer risk (bundle `nf-release_v1`):** Netfarer bundles `libGL.so.1` + `libGLdispatch.so.0` but **no libEGL**; its launcher puts `$D/lib` first and `/boot/system/lib` (and `~/config/non-packaged/lib`) later in `LIBRARY_PATH`. Its bundled libGL's BGLView `dlopen()`s `libEGL.so.1`; today that fails (`[!] libEGL.so.1 not found`) and every WebGL attempt ends `FEATURE_FAILURE_BGL_INIT` (seen in YouTube/Google/sift logs). With libglvnd in the image, libEGL.so.1 comes from `/boot/system/lib`, so **WebGL starts working in Netfarer**, through Mesa: zink on the GPU on the JH7110, softpipe elsewhere. The bundle's libGLdispatch is a `tls=true` build (exports `_glapi_tls_Current`), the system libEGL is `tls=false`; libEGL only uses the versioned `__glDispatch*` ABI, and GLTeapot with the bundle's libGL/libGLdispatch first + system libEGL rendered without errors on the board (softpipe). Not broken, but a behaviour change: pages that probe WebGL (YouTube player, Google) now create GL contexts, i.e. Mesa start-up cost, extra memory and GPU use next to Wave511 video. The SWGL compositor itself doesn't use GL. To keep the old behaviour: `pref("webgl.disabled", true)` in Netfarer's defaults or `LIBGL_ALWAYS_SOFTWARE=1`/`GALLIUM_DRIVER=softpipe` in its launcher (software WebGL only); cleaner long term: drop the bundled libGL/libGLdispatch and use the system libglvnd.
* **Files:** `docs/beacon/vulkan/v4/` (build/package/board-test scripts, PackageInfos, patch), `docs/beacon/POWERVR.md` ("System packages for the 0.7 image"), work tree `~/beacon/vulkan` (`src/mesa-26.2.8-wsi_v2`, `build/mesa_wsi_v2`, `stage/mesa_wsi_v2`, `pkg/hpkg_v4{,_tree}`, `board-logs/v4_noenv_*`).

### Tracker: video thumbnails came out blank and no thumbnail was ever stored in `Media:Thumbnail` (2026-12-06) — fixed in source; standalone repro confirmed on the Orange Pi RV, fixed libtracker not yet run as Tracker
* **Seen (Orange Pi RV, test-07-2026-12-05):** in a Tracker window (list or icon view) image files got thumbnails, but every video got a blank (fully transparent) icon although `Media:Width`/`Media:Height` were written. No file (image or video) ever got a `Media:Thumbnail` attribute, so thumbnails were regenerated at every Tracker start.
* **Why (1, Beacon code):** `GrabVideoFrame()` created the decoded frame as a `B_BITMAP_NO_SERVER_LINK` bitmap; `ScaleBitmap()` draws it with `BView::DrawBitmap()` into an offscreen view, which needs the bitmap's app_server token. A no-server-link bitmap has none, so nothing was drawn.
* **Why (2, inherited from Haiku):** in `GenerateThumbnailJob::Execute()`, `status = Translate(..., B_WEBP_FORMAT) == B_OK;` stored 1 on success, and the following `status == B_OK` test then skipped the `WriteAttr()` exactly when the WebP encode worked. (Same line in upstream Haiku's Thumbnails.cpp.)
* **Fix:** the frame bitmap is a normal (server-linked) `B_RGB32` bitmap; the Translate result is kept as a `status_t`.
* **Evidence:** board test program `~/beacon/local-build/thumbtest_v1/thumbtest.cpp` (same grab/scale/WebP path): with `B_BITMAP_NO_SERVER_LINK` 0/16384 opaque pixels for all 21 test videos; with the fix 9216/16384 (16:9 letterbox) and a valid ~1.6 KB WebP for H.264, HEVC, AV1, VP8, VP9, MPEG-1/2/4, Xvid, MJPEG, ProRes, Theora, WMV2, FLV1, 3GP (contact sheet `~/beacon/local-build/thumbtest_v1/contact.png`). WebP encode through the translator confirmed separately (`translate s.png x.webp image/webp`).
* **To confirm in Tracker:** needs the new `libtracker.so` (board copy `~/media-test/lib/libtracker.so.thumbfix`) and a Tracker restart, i.e. the release image.
* **Files:** `src/kits/tracker/Thumbnails.cpp` (marked "Beacon"). Backup: `~/beacon/archive/tracker-thumb-fix_2026-12-06/`.

### VideoWallpaper: did not pause for the screen saver; failed to start on the software decoder (2026-12-06) — fixed in source, confirmed on the Orange Pi RV (test build)
* **Seen:** (a) screen saver running, but the decode thread kept using ~0.9 core; (b) after the Wave511 fell back to software, `VideoWallpaper <file>` exited with "General system error".
* **Why:** (a) it checked `application/x-vnd.Haiku-screenblanker`; the real signature is `application/x-vnd.Haiku.screenblanker` (`SCREEN_BLANKER_SIG`, headers/private/screen_saver). (b) The FFmpeg add-on answers a YCbCr422 request with B_RGB32 (Wave511 and software paths alike), and on the software path a **second** `DecodedFormat()` call on the same BMediaFile fails with B_ERROR, even on a freshly fetched track (probe `~/beacon/local-build/vwtest_v1/fmtprobe.cpp`). VideoWallpaper always asked a second time for RGB32.
* **Fix:** correct signature; accept an RGB32/RGBA32 answer to the first request and only ask again when the first call fails. The add-on's refusal to renegotiate is still open (other apps that call `DecodedFormat()` twice will hit it).
* **Evidence (instrumented copy `~/beacon/local-build/vwtest_v1/VideoWallpaperTest.cpp`):** screen_blanker started -> `PAUSE -> 1` within 0.5 s, flips stop; quit -> `PAUSE -> 0`, flips resume. Thermal threshold forced to 50 C -> paused at start. 85 % covering window -> decode thread 1 ms CPU in 5 s, resumes on close. `--stop` with the fixed binary restored `be:bgndimginfo` (xmas wallpaper) and `enabled false`.
* **Files:** `src/apps/videowallpaper/VideoWallpaper.cpp`. Backup: `~/beacon/archive/videowallpaper-blanker-fix_2026-12-06/`.

### Wave511: VPU hung after ~4100 looped 720p H.264 frames; one corrupted frame earlier (2026-12-06) — confirmed on the Orange Pi RV (driver fix, recovery and wrapper fix, test image test-w511fix-2026-12-06); one rare corruption still open
* **Seen (test-07 image, VideoWallpaper looping the 5 s `h264-720p.mp4`, 150 frames per loop, seek to 0 at each end):** overlay buffer dump at frame 90 of the first pass showed a macroblock-garbage picture with the burnt-in counter "138" (the software decode of frame 90 is clean and says "90"). After 4128 decoded frames: `DEC_PIC: no interrupt in 2000 ms (pc 0x317fe, seen 0x140)`, `DESTROY_INSTANCE: firmware refused, fail reason 0x1000` x10, `keeping DMA areas (60612 KiB) and the VPU busy until reboot`. The FFmpeg wrapper then fell back to software silently (good), but every later open says `Wave511 unavailable (No such device)` until a reboot. DEC_PIC time had risen from 2.6 to 3.9 ms/frame before the hang. The hang happened around a 9 s pause (no ReadFrames) during the covering-window test.
* **Leads (first guess, superseded below):** seek/flush on loop (many seeks per minute), idle gap during pause, frame output order after seek. Needs a reboot to re-test.
* **Reproduced (2026-12-06, after a restart, test-07 image, new stress tool `w511stress` straight on the ioctls; `~/beacon/local-build/w511stress_v1/`):** every pass after the first FLUSH is garbage. Pass 0 of `h264-720p` was bit-exact against the software decode; right after EOS + `WAVE511_STREAM_FLUSH` the first picture was a P/B picture decoded on top of the last picture of the previous pass, and the pass ended with 159 pictures for a 150-frame clip (the original syslog's "4128 decoded ... 4278 fetched" is the same effect). The driver's own counter showed why: within 7 pictures after the seek `bytes_consumed` jumped by ~987 KB (2.87 MB consumed for 1.89 MB fed). With FLUSH every pass, the VPU hung after 42 s (31 seeks) with the **identical signature** of the original report: passes ending with 0 of 150 frames, then `DEC_PIC: no interrupt in 2000 ms (pc 0x317fe, seen 0x140)`, `DESTROY_INSTANCE: firmware refused, fail reason 0x1000`, "keeping DMA areas ... until reboot". Control run, same driver, a new instance (STREAM_OPEN again) instead of FLUSH at every seek: **20,000 frames, 161 opens, 55 mid-stream seeks, 20 pauses of 5-15 s (193 s idle), mixed DECODE timeouts: 0 bad frames, 0 bad PTS, 0 hangs.** So the pauses, the 750 MHz VCE clock, the DMA pool and the copy-out are not the cause; the FLUSH path is.
* **Why (1, the hang and the garbage):** after `FLUSH_INSTANCE` the driver rewound its ring (rd = wr = ring start) and wrote the rewound `W5_BS_RD_PTR` with the next DEC_PIC. The firmware does not take that: it went on reading at its own position (the end of the previous pass), i.e. stale bytes of the last pass, then bytes the host was overwriting, because the host's free-space count assumed the firmware had restarted at the ring start. The decoder ran on a scrambled bitstream until it hung. wave5 (Linux) never rewinds: after a flush it reads the firmware's pointer with `GET_BS_RD_PTR` and sets wr = rd there (`streamoff_output()` in `wave5-vpu-dec.c`).
* **Why (2, wrong timestamps):** the driver's PTS FIFO has 64 slots and dropped the oldest entry when full. A 1 MiB ring holds ~80 access units of this clip, so a client that fills the ring got every PTS shifted (seen: all 1500 PTS off by 18 with ring-limited feeding). The FFmpeg wrapper normally stays under 40 AUs, but its counter counts every DEC_PIC result, not decoded pictures.
* **Why (3, the stutter users saw on the hardware path):** FFmpeg 4.3 sets `best_effort_timestamp` only for decoders with a `.decode` callback; `h264_wave511` uses `.receive_frame`, so every hardware frame reached Haiku's `AVCodecDecoder` with `start_time` = `AV_NOPTS_VALUE` (framehash: `-9223372036854775808` on every frame, software: 0, 33333, ...). VideoWallpaper paces by `start_time`, so it ran unpaced.
* **Fix (driver, confirmed on the board, test-w511fix-2026-12-06):** `stream_flush()` queries `GET_BS_RD_PTR` after `FLUSH_INSTANCE` and keeps the ring there (rd = wr = firmware pointer; out of range -> new instance). FEED with a PTS takes 0 bytes while the PTS FIFO is full (back-pressure instead of dropping). A DEC_PIC result with decoded index -2 (wave5 `DECODED_IDX_FLAG_SKIP`) pops its PTS. GET_INFO features: `WAVE511_FEATURE_SEEK_KEEPS_RING`, `_PTS_BACKPRESSURE`, `_RECOVER` (ioctl version stays 7). Syslog timing line now also prints displayed/dropped/errors/skipped/flushes/PTS-full and the longest idle gap between stream calls.
* **Recovery (driver, confirmed: 13 + 10 forced wedges, every one back in ~6 ms, reopen ~195 ms, no reboot):** a stream that timed out no longer keeps the VPU until reboot. At close the driver stops the VPU the wave5 way (`wave5_vpu_reset()`: BUSY cleared by hand, bus requests disabled and drained through the FIO backbone/GDI status, `W5_VPU_RESET_REQ` = all blocks, wait for `W5_VPU_RESET_STATUS` = 0), falls back to cycling the five SYSCRG vpu_dec reset lines if that does not complete, copies `chagall.bin` into its existing firmware area again and re-runs `INIT_VPU` (`wave511_firmware_recover()`, `firmware.cpp`). Once the VPU is stopped the stream's DMA areas are released. If it still fails, the next STREAM_OPEN and LOAD_FIRMWARE try again. Test hook `WAVE511_STREAM_TEST_WEDGE` marks the open stream hung (a DEC_PIC may still be in flight) so closing it runs the recovery for real (`w511stress --wedge-every N`).
* **Fix (FFmpeg wrapper, confirmed on the board with the test-07 kernel, `ffmpeg-media_v1/pkg_v5`, 4.3-4):** sets `best_effort_timestamp` (packet PTS, else DTS) on hardware frames; on drivers without `SEEK_KEEPS_RING` a seek re-issues STREAM_OPEN on the same descriptor instead of FLUSH. Media Kit check (framehash, 4 passes with `SeekToTime(0)`): hardware and software output identical in picture hash **and** start_time on all 600 frames (before: every hardware start_time NOPTS, garbage from pass 1 on).
* **Board results (test-w511fix-2026-12-06, 2026-12-06/07, `w511stress_v1/results/full_2026-12-06` and `board_2026-12-07`):**
  * Quick suite: all clean.
  * Full suite:

    | Test | Frames | Details |
    |---|---|---|
    | a: 720p | 60,000 | 423 passes, 422 seeks, 93 mid-seeks, 18 pauses of 5-15 s, 200 open/close cycles |
    | b: 1080p | 15,000 | |
    | c: HEVC | 15,000 | `BEACON_WAVE511_HEVC=1` |
    | d: forced wedges | 4,500 | 10 forced wedges, 10 recovered |
    | e: ring 256 KiB / queue 2 | 3,000 | |
    | Media Kit framehash | 1500 lines | hw = sw on all lines |

  * Across all of these: 0 hangs, 0 PTS errors, 0 lost frames, 0 stalls.
  * Media Kit random-seek test (`seektest`): hardware = software in picture hash and start_time for H.264 720p (1990 lines), H.264 1080p (1990 lines) and HEVC (40 seeks, 1474 lines).
  * HEVC framehash: 1500 of 1500 lines identical.
  * Further 0-bad runs:
    * 15,000 frames with 23 pauses
    * 60,000 frames with a 256 KiB ring (~2,800 wraps)
    * the exact test a again (seed 11, 60,000 frames + 200 cycles)
* **Open (rare, unexplained):** in the first full test a, frames 79-149 of one pass (pass 241 of 423) were wrong.
  * PTS and display order were correct, and the error flag was 0.
  * The first bad picture (a B picture) shows the burnt-in counter of its forward reference ("81") drawn with garbage prediction. Later pictures carry small errors until the next seek (a new start from frame 0) clears them.
  * It looks like a corrupt reference or bitstream read inside one pass, not a cache or copy-out fault.
  * It was not seen again in ~150,000 more stress frames (the runs above), so it is about 1 pass in 1,700.
  * Not caused by pauses or ring wrap (both tested hard above).
  * Dumps: `full_2026-12-06/results-20261206-225321/dump-a/`.
* **Not the cause (checked):** 9 s idle gaps (run with 5-15 s pauses at every state, incl. a DEC_PIC finished but not collected), the 750 MHz VCE clock (no hang in 20,000 frames at 750 without FLUSH), cache maintenance of the DMA-pool buffers (pass 0 and every reopen pass bit-exact). The earlier "frame 90 shows 138" dump came from the same mechanism (stale-data decoding after a seek), not from a first-pass fault: the stress tool never saw a bad first pass.
* **For other projects:** with Chips&Media Wave5 (chagall.bin), do not rewind the bitstream ring after `FLUSH_INSTANCE` by writing `W5_BS_RD_PTR`; continue at `GET_BS_RD_PTR` (or use the `SET_BS_RD_PTR` query). FFmpeg 4.x `.receive_frame` decoders must set `best_effort_timestamp` themselves.
* **Files:** `src/add-ons/kernel/drivers/video/wave511_jh7110/{decode.cpp,decode.h,firmware.cpp,firmware.h,syscrg.cpp,syscrg.h,kernel_interface.cpp,wave511_ioctl.h,README.md,THIRD_PARTY.md}`; `~/beacon/local-build/ffmpeg-media_v1/src/ffmpeg-4.3/libavcodec/{wave511dec.c,wave511_ioctl.h}` (diff: `patches/wave511dec_v3_seek-pts-fix_2026-12-06.diff`); stress tool and inputs `~/beacon/local-build/w511stress_v1/` (`mkw5s.py` builds `.w5s` files with software-decode hashes, `run_all.sh` = acceptance run). Backups: `~/beacon/archive/wave511-hang_2026-12-06/`.

### PowerVR presentation: presented frames were cache-synced around every GPU job (2026-12-06) — confirmed (test-gpupresent image: kernel time gone from the profile)
* **Seen:** chocolate-doom with SDL2's GL renderer on Zink at 1920x1080 was slow, and nearly all its time was kernel time: in a 5 s `profile`, `zfq0` (Zink flush queue) used 947 ms kernel and 18 ms user, the game thread 767 ms kernel and 168 ms user.
* **Why:** the Haiku pvr winsys submits synchronously, so every `SUBMIT_JOBS` is followed by a `WAIT`. The kernel's `sync_mapped_buffers()` runs at both. It does one SiFive Flush64 store (60.5 ns) for every 64-byte line of every shared buffer, about 1 ms per MiB. Imported areas (`POWERVR_IMPORT_AREA`) were always in that set, and the imported areas are the presented frames: EGL's zero-copy GL frames and the WSI's swapchain bitmaps, 8 MiB each at 1080p, two to four of them. So each job cost 32-64 ms of Flush64 time. The CPU-copy suspect was already gone: EGL renders straight into the shared bitmap area, and the WSI copies into the bitmap on the GPU.
* **Fix (API v3, compatible):** `POWERVR_IMPORT_CLIENT_SYNC` (the former reserved field of `powervr_import_area`) keeps an import out of the per-job sync. `POWERVR_SYNC_MEMORY` writes back and invalidates a buffer range, or a wired user range by address on any open file of the device. Mesa marks presented frames with `[pvr-csync]` in the area name. The winsys then imports them with the flag, the WSI invalidates through `vkInvalidateMappedMemoryRanges` (now implemented in pvr), and EGL invalidates by address after the frame fence. Each frame is now flushed once (8 MiB, about 8 ms at 1080p) instead of 16-32 MiB per submit and per wait. Old kernels ignore the field, so mixed old and new parts keep the old behaviour.
* **For other projects:** on a non-coherent SoC, don't put scan-out or presented buffers into an "every job" cache-maintenance set. Have the consumer invalidate once per frame. Look at whether a winsys waits after each submit: that doubles every per-job cost.
* **Files:** `src/add-ons/kernel/drivers/gpu/powervr_jh7110/driver.cpp`, `headers/private/drivers/powervr_jh7110.h`, `src/tests/add-ons/kernel/drivers/powervr_jh7110/powervr_test.cpp` (`sync`), `docs/beacon/vulkan/v5/` (patch, build and package scripts), `docs/beacon/POWERVR.md` ("Presentation speed"). Backups: `~/beacon/archive/gpu-present_2026-12-06/`.

### SDL2 Haiku: relative mouse mode warped forever — confirmed (Doom fullscreen 0.1-8 -> 16.4 fps)
* **Seen:** chocolate-doom fullscreen at 1080p ran at 0.1-8 fps while the same window size windowed ran at 18 fps.
* **Why:** in relative mode SDL's Haiku backend warps the pointer to the window centre after each move; the warp itself comes back as a (0,0) move and is warped again, so the window thread loops on warps.
* **Fix:** return early on (0,0) moves in `_HandleMouseMove` (`src/main/haiku/SDL_BApp.h` — the copy in `src/video/haiku/` is stale and unused; patching it did nothing). `docs/beacon/games/patches/libsdl2-2.32.10-beacon-mouse-warp-loop.patch`, libsdl2 2.32.10-102 in games pkg_v4.
* **For other projects:** if fullscreen is much slower than windowed with mouse grab, count mouse-move messages.

### PowerVR (Mesa pvr/pco): every fragment shader was punch-through — confirmed (Doom render pass 43 -> 23.5 ms)
* **Why:** pco always lowered run-time sample-mask and alpha-to-coverage checks and ISP feedback into user fragment shaders, so every draw used `ROGUE_TA_PASSTYPE_PUNCH_THROUGH` and opaque hidden-surface removal never happened. Separately, Zink makes `COLOR_WRITE_ENABLE` dynamic whenever `VK_EXT_color_write_enable` exists, and pvr implements it with a framebuffer fetch (translucent pass).
* **Fix:** `trivial_ms` in `pco_fs_data` when the pipeline's multisample state is static and one-sample; skip those lowerings, emit no feedback without discard/depth writes. Color write enable hidden on Haiku. Opt-outs `PVR_BEACON_FULL_MS_CHECKS=1`, `PVR_BEACON_COLOR_WRITE_ENABLE=1`. Patch `docs/beacon/vulkan/v6/mesa-gpu-present-v6.patch` (mesa_powervr-26.2.8-104).
* **For other projects (RenkuOS etc.):** check the pass type in the TA stream; anything other than opaque for plain 3D draws costs about half the GPU time on BXE-4-32.

### PowerVR: pipelined EGL presentation and asynchronous winsys submits — confirmed (Doom window 28 -> 34 fps at 396 MHz, 47.7 at 594)
* **Why:** EGL waited for each frame before returning from eglSwapBuffers, and the Haiku pvr winsys waited after every submit, so CPU and GPU never overlapped.
* **Fix:** an EGL presenter thread shows frames after their fence, with three shared frames; the winsys leaves vk_syncs pending on the job and waits with `POWERVR_WAIT`; a render waits for the last user of the same HWRT data; contexts/datasets wait for their last job before deletion. Pitfall: the gallium st does not recreate a NULL back buffer by itself — EGL must create the third frame, or everything renders into the front and the window stays black. Opt-outs `HAIKU_EGL_SYNC_PRESENT=1`, `PVR_HAIKU_SYNC_SUBMIT=1`.

### PowerVR JH7110: 594 MHz with a thermal limit — pending (kernel in test-gpu594 image, soak test after flashing)
* **What:** GPU default 594 MHz (PLL2 1188 / 2), stepping 594/396/297/198 MHz from jh7110_thermal's temperature (>= 70 C down, < 62 C up, >= 80 C to the lowest), divider changed only while the GPU is idle, firmware `core_clock_speed` updated, syslog rate-limited. jh7110_thermal exports a small kernel module (`drivers/power/jh7110_thermal/temperature_v1`) so other drivers can read the temperature. Based on RenkuOS's jh7110_thermal (MIT). `core_clock_mhz` and `thermal_limit` settings.

### PowerVR + DC8200: fullscreen GL scan-out, the GPU renders into overlay buffers — confirmed (test-scanout-2026-12-07: fullscreen Doom -nosmoothscale 46 swaps/s vs 34 on the copy path; failure cases still to test)
* **Why:** fullscreen Doom at 1080p was slower than the same window (26.7 vs 34 fps), because app_server copies every 8 MiB frame twice.
* **What:**
  * `dc8200_overlay` v3: a lazily allocated scan-out pool (4 x 1920x1088 XRGB, 31.9 MiB, Beacon DMA pool only; 3 x 25 MiB until test-60fps-2026-12-07, which capped 1080p near 52 fps because `WAIT_FLIP` has no line counter here and waits a whole frame period; with four buffers, confirmed 53.2 swaps/s. The rest of the cap is the presenter sleeping in `WAIT_FLIP` after every flip; hpkg_v11 tracks a per-buffer "free at" time instead, pending a board run), a 2 s flip watchdog (a hung game never freezes the screen) and `WAIT_FLIP` (latch seen on the display line counter 0x1450, layout probed at run time, else one frame period).
  * `powervr_jh7110` imports physical maps of the uncached DDR alias, translated to DDR addresses and never cache-synced.
  * libGL's BGLView exports `beacon_hgl_scanout_query/listen`: a window `BMessageFilter` reports focus, move, screen and workspace changes at once. There is no new virtual and no header change.
  * Mesa's Haiku EGL switches frames between shared bitmaps and scan-out buffers at swaps; the presenter FLIPs instead of calling `SetBitmap()`.
  * Every failure keeps the old path: no overlay device (other boards), device busy (a video player), old kernel, pool full, stride mismatch, not fullscreen.
  * Opt-out: `HAIKU_EGL_NO_SCANOUT=1`.
* **For other projects:** a non-coherent SoC's GPU can render straight into a display plane's buffers when both reach the same uncached DDR alias. The import path only has to translate alias addresses back to DDR and skip cache maintenance. The VeriSilicon DC8200's `DC_DISPLAY_CURRENT_LOCATION` is defined in the vendor's Linux driver but never used there, so treat its layout as unverified until probed.
* **Files:** `src/add-ons/kernel/drivers/graphics/dc8200_overlay/` (README "Version 3"), `src/add-ons/kernel/drivers/gpu/powervr_jh7110/driver.cpp` (`import_device_area()`), `~/beacon/vulkan/src/libglvnd-v1.7.0-scanout_v1/src/HGL/` (`GLView.cpp`, `beacon_hgl_scanout.h`), `~/beacon/vulkan/src/mesa-26.2.8-wsi_v5/src/egl/drivers/haiku/egl_haiku.cpp`. Backups: `~/beacon/archive/gpu-present_2026-12-06/scanout_orig/`.

### Mesa pvr: SPM scratch buffer reallocated twice per frame when render sizes alternate — confirmed (board, test library: Doom smooth scaling 10.4 -> 20.8 fps fullscreen)
* **Seen:** Chocolate Doom's default smooth scaling ran at ~10 fps on Zink, with both scan-out and copy presentation. strace showed ~15 `POWERVR_CREATE_BUFFER` per frame; the profile was kernel memset, GPU MMU mapping and cache sync.
* **Why:** `pvr_spm_scratch_buffer_get_buffer()` keeps one scratch buffer for partial renders and reuses it only when the new render state asks for exactly the same size. Zink with dynamic rendering creates a render state per render; two render targets of different sizes in one frame (an upscaled texture, then the window) freed and allocated a 6-8 MiB buffer each time.
* **Fix:** reuse the buffer when it is at least as big (only its device address is used, and only one partial render runs at a time). `~/beacon/vulkan/src/mesa-26.2.8-wsi_v5/src/imagination/vulkan/pvr_spm.c`.
* **For other projects:** upstream Mesa pvr has the same `==` check; any app that alternates render-target sizes pays a large allocation per render.

### Mesa pvr: transfer jobs leaked GPU memory on every resubmission of a command buffer — confirmed (board, test library: vkcube flat for 4 min, leak 414 -> 8 pages in 10 s)
* **Seen:** vkcube's frame rate halved in 10 minutes at a flat temperature; every powervr_jh7110 ioctl got slower over time (SUBMIT 176 -> 449 us, MAP 233 -> 1222 us) and the kernel's cache-sync walk took seconds per 30 s without syncing more bytes.
* **Why:** pvr builds transfer jobs at submit time (`pvr_arch_job_transfer.c`) and puts their PDS programs and suballocations on the command buffer's `bo_list`, which is freed only at reset or free. A command buffer submitted again without re-recording (the Haiku WSI's copy-to-linear command buffers, one per swapchain image) grew by a few buffers per submission: ~28 x 128 KiB per second. The kernel keeps buffers in one list per client, so lookups and the per-submit sync walk got slower as it grew.
* **Fix:** each transfer sub-command keeps the memory its last submission allocated in its own list and frees it at its next submission (legal: without `VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT` a command buffer is never resubmitted while pending) or when the sub-command is freed. Files: `pvr_arch_job_transfer.c`, `pvr_cmd_buffer.h`, `pvr_arch_cmd_buffer.c`, `pvr_job_transfer.h` in `~/beacon/vulkan/src/mesa-26.2.8-wsi_v5/src/imagination/vulkan`; mesa_powervr-26.2.8-106 (hpkg_v9).
* **For other projects:** upstream Mesa pvr has the same submit-time allocation into `bo_list`; any app or WSI that resubmits prerecorded transfer command buffers leaks until it resets them. A per-client linked list in a GPU kernel driver turns such a leak into a slowdown of every ioctl.

### Mesa EGL (Haiku) + Zink: every swap waited for the whole GPU frame — confirmed (board, test library: Doom 1080p window 38 -> 56 fps)
* **Seen:** the swap's `st_context_flush()` took ~20 ms per frame (strace: the main thread in a pthread condition), so the game's CPU work never overlapped the GPU.
* **Why:** without `PIPE_FLUSH_ASYNC`, `zink_flush()` ends with `sync_flush()` (wait until the submit thread has submitted). Beacon's powervr winsys waits for job dependencies on the CPU inside `vkQueueSubmit` (a transfer before the render), so "submitted" meant "nearly done on the GPU".
* **Fix:** a private frontend flag `ST_FLUSH_ASYNC` (maps to `PIPE_FLUSH_ASYNC`); the Haiku EGL swap uses it for pipelined frames, whose presenter thread waits on the fence anyway (`fence_finish` also waits for the submit). `HAIKU_EGL_SYNC_FLUSH=1` restores the old behaviour. Files: `src/gallium/include/frontend/api.h`, `src/mesa/state_tracker/st_manager.c`, `src/egl/drivers/haiku/egl_haiku.cpp` in `~/beacon/vulkan/src/mesa-26.2.8-wsi_v5`.
* **For other projects:** a Vulkan driver whose queue submit blocks on dependencies turns every synchronous Zink flush into a GPU wait; flush asynchronously where a fence is waited on elsewhere.

### libGL (libglvnd HGL): exit() with a BGLView open stopped in the debugger — confirmed (Chocolate Doom Quit, maintainer, 2026-12-07)
* **Seen:** quitting Chocolate Doom from the menu always ended in the debugger: "deleting referenceable object ... with reference count (2)", from `__cxa_finalize` <- `exit` <- `M_QuitResponse`.
* **Why:** `BGLView::sDisplay` is a static `BReferenceable` (count starts at 0), and every live BGLView renderer holds a `BReference` to it. Doom calls `exit()` with its SDL GL window still open, so the C++ static destructors destroy `sDisplay` while it is still referenced, and `~BReferenceable()` calls `debugger()`. The code comes from the HaikuPorts/RenkuOS libglvnd; it is not new with the pipelined EGL.
* **Fix:** `BGLView::Display::~Display()` sets `fReferenceCount = 0` (the process is ending, nothing to release). `~/beacon/vulkan/src/libglvnd-v1.7.0-scanout_v1/src/HGL/GLView.cpp`, libglvnd-1.7.0-103.
* **Test note:** a minimal SDL program that calls `exit(0)` with a GL renderer open (`~/beacon/vulkan/tools/exitgl_v1`) did not trigger it even with the old libGL (no reference left at exit there); Doom did, every time before the fix and never after.
* **For other projects:** never make a reference-counted object a C++ static unless its destructor tolerates references at `exit()`.

## Games and SDL ports (2026-12-06)

Cross-building the Beacon 0.7 games (docs/beacon/GAMES.md). Build notes and scripts: `~/beacon/games/notes/`; patches: `docs/beacon/games/patches/`.

### Cross sysroot must hold the image's library versions, not the newest HaikuPorts ones — confirmed (symbol check against the board's /boot/system/lib)
* **Seen:** binaries linked against current HaikuPorts freetype/libpng/jpeg/webp/xz pull in versioned symbols or sonames the image does not have (the image ships freetype 2.6.3, libpng 1.6.37, jpeg-turbo 2.1.3, libwebp 1.2.2, xz 5.6.1, icu74).
* **Fix:** build against the exact packages the image build downloads (`generated.riscv64/download`), and check every ELF's undefined symbols against a copy of the board's `/boot/system/lib` (`~/beacon/games/notes/symcheck.py`). Fix `.pc` prefixes from `/packages/<pkg>/.self` to `/boot/system`. A HaikuPorts CMake config can also point at a library that is not in the sysroot (glm: `libglm.so`); use a header-only config instead.

### SDL2_net needs -lnetwork on Haiku — confirmed (build)
* **Why/fix:** sockets live in libnetwork; configure SDL2_net with `-DCMAKE_SHARED_LINKER_FLAGS=-lnetwork`. EDuke32 also needs `-lnetwork -lexecinfo` (GNUmakefile).

### sdl12-compat: "Please define your platform" on Haiku — confirmed (build)
* **Fix:** use the POSIX dlopen path: `#elif defined(__unix__) || defined(__HAIKU__)` in `src/SDL12_compat.c` (`patches/sdl12-compat-1.2.68-haiku.patch`).

### EDuke32: incomplete FILE type and an unwanted libFLAC link — confirmed (build)
* **Fix:** skip the stdout/stderr redirect block in `source/build/src/baselayer.cpp` on Haiku; link `-lFLAC` only when `HAVE_FLAC` is not 0 (`patches/eduke32-20200907-beacon-haiku-riscv64.patch`).

### Emilia Pinball: Haiku is not `unix`, so 64-bit-unsafe code was enabled — confirmed (build)
* **Seen:** `base/Private.h` enables `RZR_PATCHES` (Win32 3ds code, not 64-bit clean) when `unix` is undefined, and Haiku's gcc does not define `unix`. Also `AM_PATH_ALLEGRO` undefined at autoreconf and `--without-x` options in configure *enable* the features (AC_ARG_WITH bug).
* **Fix:** `#if !defined(unix) && !defined(__HAIKU__)`; stub `AM_PATH_ALLEGRO` in acinclude.m4; build with `-DRZR_LIBSTATIC` (no libltdl); `EM_DATADIR "data"` (relative to the executable, so the package can live in apps/). `patches/emilia-pinball-haiku.patch`.

### Duke Nukem 3D shareware 1.3D: DN3DSW13.SHR is a ZIP self-extractor — confirmed (laptop)
* **Fix:** `unzip` reads it directly, so the original 3dduke13.zip can ship unmodified and a launcher unpacks it into the user's folder on first run (`~/beacon/games/notes/launchers/duke3d-shareware.sh`).

### Chocolate Doom on Zink: most time is kernel time in the present path — fixed (see the PowerVR presentation entries above: 18 -> 34 fps windowed, 47.7 at 594 MHz; 55.8 with the SPM and async-flush fixes, 2026-12-07)
* **Seen (Orange Pi RV, test image, 5 s profile):** Zink's flush thread `zfq0` 947 ms kernel, main thread 767 ms kernel vs 168 ms user. The game logic is cheap; uploading the full-screen intermediate texture and presenting it through Zink costs most.
* **Next:** compare SDL software renderer, smaller window/intermediate texture and vsync; default to the fastest. Chocolate Doom's timedemo exits through `I_Error`, which pops a dialog unless `-nogui` is given.

### OpenTTD 14.1: `open`/`O_RDWR` undeclared in ini.cpp when cross-compiling for Haiku — confirmed (build)
* **Why:** `ini.cpp` includes `<fcntl.h>`/`<unistd.h>` only when `_POSIX_C_SOURCE`/`_XOPEN_SOURCE` are defined, but calls `open()`/`fdatasync()` whenever `_POSIX_SYNCHRONIZED_IO` is set, which Haiku's headers set.
* **Fix:** also include them for `__HAIKU__` (`patches/openttd-14.1-haiku-ini.patch`). OpenTTD finds `baseset/`, `lang/`, `ai/` next to its executable, so the package keeps them in `apps/OpenTTD/`.

### SuperTux 0.7.0: data folder guess fails in a Haiku package; glm CMake config points at a missing library — confirmed (build)
* **Why:** SuperTux strips `INSTALL_SUBDIR_BIN` from `SDL_GetBasePath()` and appends `share/games/supertux2`; with the binary in `apps/SuperTux` that becomes a relative path. HaikuPorts glm's `glmConfig.cmake` imports `libglm.so`, which a sysroot built from runtime packages does not have.
* **Fix:** the launcher sets `SUPERTUX2_DATA_DIR` to the packaged data; configure with a header-only glm config (`patches/supertux-glm-headeronly-glmConfig.cmake`). Static fmt 11.2 because HaikuPorts riscv64 has no fmt >= 11.

### UZDoom pulls in glib through HaikuPorts zmusic — confirmed (symbol check)
* **Why:** zmusic's bundled FluidSynth needs glib2 (and glib2 needs libffi). Adds about 5 MB to the image.
* **Fix:** add `glib2` and `libffi` with `zmusic`; `~/beacon/games/notes/resolve-live.py` finds such chains against the image's package list.

### hpkgs made on Linux carry no Haiku attributes unless the build-host tools set them — confirmed (package listing)
* **Seen:** `package list -a` on the first games packages (pkg_v1) showed no attributes at all: no BEOS:APP_SIG/APP_FLAGS/ICON on the executables, no BEOS:TYPE anywhere (the same problem broke a Wi-Fi package: Deskbar said "Application could not be found").
* **Why:** on Linux, Haiku attributes exist only through libroot_build's emulation (`generated.riscv64/attributes`). Files copied or packaged without those tools have none.
* **Fix (`~/beacon/games/notes/make-games-packages.py`, `set_attributes()`):** for each game executable, `rc` an rdef (signature `application/x-vnd.Beacon-<Name>`, B_MULTIPLE_LAUNCH, version, vector icon) and `xres` it into the binary after stripping. Then `mimeset -f --mimedb generated.riscv64/objects/common/data/mime_db/mime_db` over the tree, `addattr -f <icon> -c VICN BEOS:ICON` on the Deskbar launcher scripts, and run `package create` with the same `LD_LIBRARY_PATH=generated.riscv64/objects/linux/lib`. SDL2 on Haiku reads the executable's signature for its BApplication. Shell-script Deskbar targets are fine: the Roster launches executable non-app files as scripts.
* **Dependency check:** a requires check that ignores versions missed glib2's `lib:libpcre2_8 >= 0.14.0` (the image has 0.12.0, from libpcre2 10.43), and package_daemon offered to download libpcre2 on the board. `~/beacon/games/notes/resolve-pkgdir.py` compares versions and follows the requires of added HaikuPorts packages.

### OpenTTD 14.1 refuses sdl-opengl on GL 2.1 that has GL_ARB_vertex_array_object — confirmed (board, 2026-12-07)
Seen: "Unable to load driver 'sdl-opengl'. The error was: Vertex array objects
not supported" on Zink (GL 2.1, which lists GL_ARB_vertex_array_object).
Cause: upstream bug in `src/video/opengl.cpp`: below GL 3.0 the check needs
the ARB **and** the APPLE extension (`!a || !b`), although `BindVBAExtension()`
uses either one. Fix: `!a && !b`
(games/patches/openttd-14.1-gl21-vao-check.patch, openttd 14.1-101). Then
sdl-opengl runs: 13.7 swaps/s in a 1280x720 window (16.6 with the hpkg_v9 GPU
libraries). Useful to any GL-2.1-only driver.

### OpenTTD never loads music sets from .tar; the Midi Kit needs a soundfont — confirmed (board, 2026-12-07)
Seen: `OpenTTD -h` lists OpenGFX and OpenSFX from their tars, but not OpenMSX;
music set "NoMusic". Cause: `MusicSet` is `BaseSet<MusicSet, ..., false>`
(the last argument is "search in tars"), because MIDI players need plain
files. Fix: the openttd_msx package (0.4.2-101) ships the files extracted.
The bemidi driver then plays through BMidiSynthFile -> BSoftSynth (fluidsynth
is built into libmidi.so), which loads a soundfont from `data/synth`
(midi settings, then TimGM6mb.sf2, then any file there); the image had none,
so music would stay silent. Fix: the HaikuPorts `timgmsoundfont` package
(public domain) goes on the image; openttd_msx requires it. After that the
synth is active (`BSoftSynth::LoadInstrument` UNIMPLEMENTED notes in the log
are harmless). Audible quality: pending.

### Emilia Pinball ignores window close / Deskbar Quit — confirmed fixed (board, 2026-12-07)
Seen: `hey EmiliaPinball quit` returns FALSE (SDL2 turns B_QUIT_REQUESTED into
SDL_QUIT) and the game keeps running. Cause: `Keyboard::poll()` drains the
SDL queue and drops SDL_QUIT, so `SDL_QuitRequested()` in the main loop never
sees it, and the menus block in `SDL_WaitEvent` waiting only for keys. Fix
(games/patches/emilia-pinball-beacon-quit.patch, 0.3.20241114-101): poll()
pushes SDL_QUIT back after the loop, and `waitForKey()` turns SDL_QUIT into
the menu's exit key, so the game saves config and high scores and exits.
Upstream-worthy for any platform.

### SuperTux 0.7 "opengl" renderer is fatal on GL 2.1 — confirmed (board, 2026-12-07)
Seen: "shader/shader330.frag: Shader compile failed: GLSL 3.30 is not
supported" (Zink on PowerVR: GLSL 1.10/1.20 only). `opengl20` and the default
`sdl` renderer work but reach only 2.5-4.2 fps (1280x720) / 9 fps (640x400)
on the BXE-4-32, GPU-bound (egl_haiku: ~220 ms waiting for the previous
frame). The launcher picks `--renderer opengl20` on first run; the package
stays off the default image list. Also: the launcher was packaged without the
executable bit, so the Deskbar entry could not start it (fixed in 101).

### SDL games: SIGTERM becomes SDL_QUIT, so `timeout` may not end them — confirmed (board, 2026-12-07)
SDL installs SIGINT/SIGTERM handlers that post SDL_QUIT. A game that answers
SDL_QUIT with a dialog (OpenTTD in a game: "Exit?") keeps running after
`timeout`'s SIGTERM. Test runs should use `timeout -s KILL`.

### OpenTTD abort once: libroot `pthread_mutex.cpp:96 mutex->owner == -1` — pending (seen once, 2026-12-07)
Seen once in five in-game runs, about 15 s after `hey quit` had opened the
Exit dialog; no stack (OpenTTD's own crash handler caught SIGABRT; no
execinfo backtrace in this build). Not reproduced since. Checked and ruled
out: libroot's lock/unlock/cond paths and the riscv64 atomics (the "weak"
compare-exchange compiles to a retrying lr/sc loop; seq_cst ordering);
OpenTTD's own std::mutex use (game_state/game_thread_wait/cmd_queue) only
unlocks in the locking thread. On Haiku an unlock from another thread returns
EPERM and leaves the mutex locked (a hang, not this assert), so the likely
cause is a mutex that was never initialised with PTHREAD_MUTEX_INITIALIZER /
pthread_mutex_init (zero-filled memory: owner 0, which is valid on glibc but
not on Haiku, where owner must start at -1), or one used after free. Next
step if it returns: run with OpenTTD's crash handler disabled so the debugger
catches the abort and gives the thread and stack.

### libroot mmap() and the runtime loader lock: deadlock with any app allocator — confirmed cause (board, 2026-12-07); preload fix confirmed, libroot fix pending (built, goes into the 0.7 RC image)
* **Seen:** Netfarer 0.2-5 froze while loading the YouTube home page on test-60fps-2026-12-07 (reproduced on the first try, after ~80 s of loading). Every thread of every Netfarer team was in `wait`, no CPU time moved, and the syslog showed nothing.
* **Getting stacks on riscv64:** Haiku's Debugger can't attach ("Operation not supported") because `src/kits/debugger/debugger_interface/local/LocalDebuggerInterface.cpp` only has x86/x86_64 Architecture classes. The kernel debugger API does work on riscv64. `~/beacon/bugs/netfarer-close-hang_2026-12-07/tstack/tstack.c` (MIT, small) stops each thread through `install_team_debugger` + `debug_thread`, reads pc/ra/sp with `B_DEBUG_MESSAGE_GET_CPU_STATE`, and prints every stack word that points into an image's text as image+offset (a heuristic backtrace for addr2line, no unwind info needed). Useful for any hang on riscv64.
* **Why (from the stacks):**
  * Thread "CanvasRenderer" was creating a WebGL context: BGLView, libEGL, libEGL_mesa, libvulkan, `dlopen()` (the Vulkan driver). The runtime loader runs the new library's initialisers (`init_dependencies`) while it holds its lock. An initialiser called `malloc()`, which is mozjemalloc in the Netfarer executable, and that waited in `pthread_mutex_lock` for mozjemalloc's lock.
  * Thread "StreamTrans #32" held that lock: `malloc()`, then the heap grew, then `mmap()`. libroot's `mmap()` (`src/system/libroot/posix/sys/mman.cpp`) calls `__gRuntimeLoader->get_nearest_symbol_at_address()` on every call just to name the area "<image> mmap area", and that takes the loader lock (`_kern_mutex_lock` in runtime_loader).
  * So it is a classic lock-order inversion. `pthread_create()` names threads the same way (`pthread.cpp`). This is stock Haiku behaviour. Any program with its own allocator or its own locks around `mmap()`/`pthread_create()` can hit it as soon as another thread `dlopen()`s a library whose initialisers allocate.
* **Fix 1 (Netfarer, no image):** the bundled `mmapfix.so` preload now does what libroot's `mmap()` does, but calls `_kern_map_file()` itself with a fixed area name, so it never enters the loader (`~/beacon/bugs/netfarer-close-hang_2026-12-07/mmapfix_v2/mmapfix.c`). It keeps the old "retry without the hint" behaviour.
* **Fix 2 (libroot, all apps):** the runtime loader gets `get_image_name_at_address_nonblocking()`. It try-locks the loader lock, copies the image name into the caller's buffer, and returns `B_WOULD_BLOCK` when another thread holds the lock. It is appended to `struct rld_export`, so the existing layout is unchanged; it is private between libroot and runtime_loader, so the public ABI is unchanged. `mmap()` and `pthread_create()` use it and fall back to "mmap area" / "pthread func" only when the lock is busy, so tools still see image names normally. Files: `src/system/runtime_loader/elf.cpp`, `export.cpp`, `runtime_loader_private.h`, `headers/private/runtime_loader/runtime_loader.h`, `src/system/libroot/posix/sys/mman.cpp`, `src/system/libroot/posix/pthread/pthread.cpp`.
* **Other libroot calls into the loader, checked:**
  * `dladdr()` still blocks, as it should: the caller asked for the loader.
  * `get_tls_address()` doesn't take the elf.cpp lock.
  * The debug allocator `guarded_heap.cpp` calls `get_nearest_symbol_at_address()` while dumping stack traces. That has the same pattern, but only on its debug and crash-report paths, so it is left as is and noted here.
* **For other projects:** don't take a dynamic-loader lock from `mmap()`, thread creation, or anything else an allocator can reach. Run-time initialisers called under the loader lock can always call `malloc()`.

### fork() makes physical-memory mappings copy-on-write: GPU writes lost, then "page still has mappings" panic at exit — confirmed (board, 2026-12-07: WIREDIAG kernel found it; test-forkfix-2026-12-07: vkcube + fork loop, forkrace and Netfarer SIGTERM/quit runs clean, 0 leaks)
* **Seen:** the kernel panicked in `VMCache::Delete()` (page still wired, 128 KiB cache) when Netfarer exited on SIGTERM. A diagnostic kernel (`BEACON_WIREDIAG`, which logs and releases wires left at team exit) showed the leaked pages: always in a "powervr buffer" area, only a few pages per buffer, each "still wired 1, mappings none, area wired ranges no". Reproduced with vkcube plus a preload that forks and execs `/bin/true` every 200 ms. vkcube also failed right away with a GPU job reset and `VK_ERROR` after the first forks. Without the fork loop, vkcube showed no leak.
* **Why:**
  * Mesa allocates most PowerVR buffers `POWERVR_BUFFER_UNCACHED`. For those, powervr_jh7110 maps the buffer's uncached DDR alias into the team with `vm_map_physical_memory_vecs()`. That is a `CACHE_TYPE_DEVICE` area, `B_FULL_LOCK`, *without* `B_SHARED_AREA`. Clones made by `vm_clone_area()` get `B_SHARED_AREA`, so cached buffers were never affected.
  * On `fork()`, `vm_copy_area()` treats every non-`B_SHARED_AREA` writable area as private and calls `vm_copy_on_write_area()`. That puts an anonymous cache on top of the device cache and write-protects the PTEs.
  * The parent's next write to the buffer faults and gets a private RAM page. The CPU writes there from then on, while the GPU keeps reading the real buffer (the job resets). `map_page()` wires the new page because the area is `B_FULL_LOCK`.
  * The area keeps `cache_type == CACHE_TYPE_DEVICE`. So at exit `UnmapPages()` / `VMTranslationMap::PageUnmapped()` skip page accounting, those wired counts never drop, and deleting the anonymous cache panics.
  * This is a stock Haiku VM bug. It hits any `vm_map_physical_memory*()` or userland `map_physical_memory()` mapping in a team that forks (MMIO included). Areas cloned from a device area were already shared, but the child's copy was left unmapped. A device cache can't fault pages in: `VMDeviceCache::Read()` panics.
* **Fix:**
  1. `vm_copy_area()` (`src/system/kernel/vm/vm.cpp`) treats areas with a device cache as shared. It also maps the child's copy right away, page by page from the source's translation map, because the source may consist of several physical runs. No page accounting is involved, the same as for `vm_clone_area()` of a device area.
  2. powervr_jh7110 (`driver.cpp`, `create_buffer()`) also passes `B_SHARED_AREA` for its physical maps, so the driver is right even on a kernel without fix 1.
  No public ABI change: `B_SHARED_AREA` is kernel-internal and already set on all clones.
* **For other projects:** never let fork/COW logic touch physical (device) mappings. If an unmap path skips page accounting for device areas, any anonymous page that ends up under such an area leaks.

### riscv64: a failed fork() panics in FreePageTable() — confirmed cause (board, 2026-12-07); fork_team fix confirmed (test-forkfix-2026-12-07: 252 forks racing buffer deletes, 27 areas skipped, no failure); destructor guard defensive, not exercised
* **Seen:** `vm_page_fault: unhandled page fault in kernel space at 0xffffffdc00000000` in `FreePageTable()`, from `~RISCV64VMTranslationMap`, `~VMAddressSpace`, `fork_team()`. Test: threads creating and deleting PowerVR buffers while the main thread forks.
* **Why:**
  * `fork_team()` (`src/system/kernel/team.cpp`) lists the parent's areas with `get_next_area_info()` and then `vm_copy_area()`s each one. When another thread deletes an area in between, the copy fails and the whole fork fails.
  * The half-built child address space is then deleted. No page was ever mapped in it, so its translation map still has `fPageTable == 0`.
  * `~RISCV64VMTranslationMap` calls `FreePageTable()` unconditionally, which walks physical page 0 (the physmap base) as a page table. `GetPageTableSize()` already checks for 0; the destructor didn't. This is stock Haiku code.
* **Fix:**
  * The destructor (`src/system/kernel/arch/riscv64/RISCV64VMTranslationMap.cpp`) returns early when `fPageTable == 0`.
  * `fork_team()` skips an area whose copy failed because the area no longer exists (checked again with `get_area_info()`), logging "fork: area N vanished, skipped". The result is the same as forking just after the deletion. Every other error still fails the fork through the existing cleanup.

### Mesa's Haiku EGL ignored OpenGL ES requests (every context was desktop GL), so WebGL failed on Zink/PowerVR — confirmed (board, 2026-12-07: esprobe + Netfarer WebGL 1 at ~47-55 fps, err 0; mesa -110 / hpkg_v12b via override: 15-min soak clean)
* **Seen:** Netfarer (Firefox 160) refused WebGL on the JH7110 GPU. Zink on PowerVR gives desktop GL 2.1 with GLSL 1.20, and WebGL on desktop GL needs GLSL 1.50 (`WebGLContextValidate.cpp`). Firefox can make WebGL contexts through EGL as OpenGL ES (`MOZ_WEBGL_FORCE_EGL=1`, pref `gfx.egl.prefer-gles.enabled`), where that check does not apply. But Mesa's Haiku EGL handed back a desktop GL context anyway.
* **Why (Mesa 26.2.8, `src/egl/drivers/haiku/egl_haiku.cpp`, `src/gallium/frontends/hgl/hgl.c`), with the RenkuOS/haiku-pi Haiku patches:**
  1. `hgl_create_context()` always asked the state tracker for `API_OPENGL_COMPAT` 1.0. The `EGL_OPENGL_ES_API` binding and `EGL_CONTEXT_MAJOR_VERSION` were never passed down.
  2. Every EGL config had `EGL_RENDERABLE_TYPE` = `EGL_OPENGL_BIT` only. So `eglChooseConfig()` with `EGL_OPENGL_ES2_BIT` found nothing.
  3. `eglMakeCurrent()` on a pbuffer crashed: `update_size()` dereferenced the window-system context, which pbuffers don't have. Firefox's headless WebGL context is a 16x16 pbuffer.
  4. When the state tracker could not create a context, `eglCreateContext()` returned `EGL_NO_CONTEXT` with the error still `EGL_SUCCESS`.
* **Fix:**
  * `hgl_create_context_api()` takes an ES major/minor. 0 means desktop GL, as before; 1 means `API_OPENGLES`, 2 or more `API_OPENGLES2`. egl_haiku passes the version for ES contexts.
  * Configs advertise the display's client APIs (`disp->ClientAPIs`).
  * `update_size()` returns early without a window-system context.
  * A failed create sets `EGL_BAD_MATCH`.
  * Desktop GL apps (GLTeapot, SDL2 GL games) take the old path unchanged. Package: mesa 26.2.8-109 (hpkg_v12, built on -107), and -110 (hpkg_v12b) with the terminate fixes below. Diff: `bugs/netfarer-webgl_2026-12-07/mesa_gles_egl_haiku.diff`.
* **What Zink on PowerVR gives as ES:** OpenGL ES 2.0, GLSL ES 1.0.16, float and half-float textures, standard derivatives, uint indices, VAOs, instancing, draw buffers, depth textures, anisotropic filtering, `GL_MAX_SAMPLES` 4. ES 3.0 isn't offered (needs more of desktop GL 3.x in the PowerVR Vulkan driver), so no WebGL 2. Full GL 3.2 is post-0.7.
* **For other projects:** in an EGL platform driver, pass the bound API and the requested version to the state tracker, advertise ES in `EGL_RENDERABLE_TYPE`, and make pbuffers survive the window-system paths.

### Mesa hgl never unregistered destroyed drawables from the state tracker — fix in mesa -109/-110 (hpkg_v12b); no failure in the S2 soak, but no direct test of the leak (pending a counter)
* **Why:** `hgl_destroy_st_framebuffer()` (`src/gallium/frontends/hgl/hgl.c`) freed the framebuffer without calling `st_api_destroy_drawable()`, which the dri and wgl frontends do. The state tracker kept each destroyed surface in its drawable table, and contexts could keep a framebuffer pointing at freed memory. Lookups match ID plus pointer, so mostly this is a leak that grows with surface churn: every WebGL context brings a pbuffer. A reused address could also make it a use-after-free.
* **Fix:** call `st_api_destroy_drawable(&buffer->base)` first, the same as dri/wgl.

### Netfarer: WebGL antialiasing (MSAA) silently off with libglvnd — confirmed cause (board, 2026-12-07: msaaprobe); not fixed (Firefox side, post-0.7)
* **Seen:** WebGL contexts asking for `antialias: true` render without AA. Firefox logs an incomplete multisample framebuffer (0x8CD6) and falls back.
* **Why:** libglvnd's `eglGetProcAddress()` returns a dispatch stub for *any* name, including extensions no driver has. Firefox loads `glRenderbufferStorageMultisample` as `EXT_SYMBOL3(..., ANGLE, APPLE, EXT)` and takes the first name that resolves. So it gets the dead ANGLE stub, and the 4x renderbuffer is never allocated. Zink/PowerVR does support 4x (`EXT_multisampled_render_to_texture`; msaaprobe with the real entry point gets a complete framebuffer).
* **Fix (later):** in Firefox's GLContext symbol loading, check the extension string before taking a suffixed name. Not done for 0.7: no AA in WebGL, nothing broken.
* **For other projects:** with glvnd, a non-NULL `eglGetProcAddress()` result proves nothing. Check the extension string.

### Netfarer: parent died in WebGL context churn — confirmed (board, 2026-12-07: cause caught by soak S1 under tcatch; fixed in mesa -110: reinitprobe 20/20 terminate/initialize rounds, Netfarer soak S2 15 min (30 reloads, 6 get.webgl.org hops) clean, YouTube + SIGTERM exit in 7 s, Doom/GLTeapot/vkcube unchanged)
* **Seen:** 1 failure in 3 runs on 2026-12-07 (run 3; run D and the 60-context run C were clean). The iframe WebGL context was torn down and recreated every 15 s and the page reloaded every 30 s; the parent died when the page navigated away. The content process logged "WebGL actor Initialize failed". There was no crash dialog: release `MOZ_CRASH` traps silently and a team debugger was not attached. Soak S1 with `tcatch` attached caught it: SIGSEGV in the CanvasRenderer thread, in `eglCreatePbufferSurface()` → `haiku_create_pbuffer_surface()` → `hgl_create_st_framebuffer()`, reading `display->fscreen`.
* **Why:** Firefox calls `eglTerminate()` when its last WebGL context goes away and `eglInitialize()` again for the next one. In Mesa's Haiku EGL driver (`egl_haiku.cpp`):
  1. `haiku_display_destroy()` freed the driver data but left `disp->DriverData` pointing at it. The next `haiku_initialize()` took the stale pointer as "already initialized" and bumped a ref count in freed memory, and the next pbuffer used a freed `hgl_display`. Whether it crashed depended on what had reused the memory.
  2. `haiku_terminate()` never released the display's non-current contexts and surfaces, and never freed the configs. Each terminate/initialize cycle added another full set of configs. egl_dri2 and egl_wgl do both.
  3. With 1 fixed, the second `eglInitialize()` created a new zink screen and crashed in zink's queue thread. That is the runtime_loader TLS bug below: destroying the screen unloads the PowerVR Vulkan ICD, and the reloaded ICD's new threads lose their first TLS writes.
  4. The driver also advertised `EGL_KHR_reusable_sync` with no `CreateSyncKHR` hook, so `eglCreateSyncKHR()` called NULL. Firefox doesn't use it.
* **Fix (mesa 26.2.8-110, hpkg_v12b):**
  * `disp->DriverData = NULL` after the free.
  * `_eglReleaseDisplayResources()` in terminate and `_eglCleanupDisplay()` in destroy, as egl_dri2/egl_wgl do.
  * `KHR_reusable_sync` is no longer advertised.
  * One zink `pipe_screen` is kept for the life of the process and reused by the next `eglInitialize()`. One display at a time uses it; others get their own as before. This avoids the ICD unload and reload and saves the Vulkan start-up on every WebGL re-initialization: reinitprobe's 20 rounds took ~3 s in all. `HAIKU_EGL_NO_SCREEN_CACHE=1` turns the cache off.
* **For other projects:** an EGL driver's terminate must clear `disp->DriverData`, release the display's resources and free its configs. Expect terminate/initialize cycles in a single process; browsers do them all the time.

### runtime_loader: threads lose their first TLS writes after a TLS library was unloaded (stock Haiku bug) — confirmed cause (board, 2026-12-07: tcatch stack in zink's queue thread; code read); stock bug reproduced (board, 2026-12-07: tlsrepro FAIL, 20 of 20 threads); fix goes into the 0.7 RC image, pending there (repro: `bugs/netfarer-webgl_2026-12-07/tlsrepro`); Mesa no longer hits it (zink screen cache)
* **Seen:** after an EGL terminate/initialize cycle, zink's new `zcfq0` thread crashed at address 0. `simple_mtx_init()` uses `util_call_once_data()` on Haiku (no futexes). That stores the function in a `thread_local` and calls it through `pthread_once()`, and the stored pointer read back as NULL, although the write and the read use the same `__tls_get_addr()` slot.
* **Why:** `src/system/runtime_loader/elf_tls.cpp`, `DynamicThreadVector`:
  * Each thread's DTV has a generation counter. `operator[]` compares it with the global generation, and a DSO's blocks are thrown away when that DSO was registered later than the thread's generation (its slot was reused).
  * `TLSBlockTemplates::Unregister()` (on `dlclose()` of a TLS library) bumps the global generation.
  * A thread's *first* dynamic-TLS access has no Generation yet, so it skips the check. `_ResizeVector()` then creates the Generation with counter **0**, not the current generation.
  * On the thread's second access, 0 < generation, so every block of a DSO loaded after any TLS unload is destroyed, including the block the thread just wrote. A fresh zero block comes back.
  * Net effect: in any process that has unloaded a TLS library, every thread started afterwards loses its first writes to the TLS of libraries loaded after that unload. In Netfarer: EGL terminate → zink screen destroy → `vkDestroyInstance()` → the Vulkan loader `dlclose()`s the PowerVR ICD → reload → crash. Anything that unloads and reloads add-ons (media, translators, Vulkan/GL drivers) can hit it.
* **Fix:** `_ResizeVector()` starts a new Generation at the current global generation (`TLSBlockTemplates::Get().GetGeneration(-1)`). A brand-new vector holds no stale blocks. One line, no ABI change. Diff: `bugs/netfarer-webgl_2026-12-07/runtime_loader_tls_generation.diff`.
* **Test:** `tlsrepro` (no GPU) does `dlopen()`/`dlclose()` of one TLS library, then `dlopen()`s a second, and in each of 20 new threads writes the second library's `thread_local` and reads it back. Stock: FAIL (threads lose the write); fixed: PASS.
* **For other projects:** a lazily created DTV must start at the current generation, not 0. Any DTV generation scheme with lazy creation is worth checking for this.

### Emilia Pinball window opens lower right; menu banner clipped — pending (built 2026-12-07, board check open)
Seen on a 1920x1080 screen: the window appears at the lower right, and the
first letter of the "https://pinball.sf.net 0.3..." line at the bottom of
the menu is cut off. Causes: `TextureUtil::initGrx()` calls
`SDL_CreateWindowAndRenderer(0, 0, ...)` and then `SDL_SetWindowSize()`; the
window keeps the position chosen for a 0x0 window, so it grows down and right.
The menu font is 0.06 x 0.8 wide per character on a 1.6-wide screen, i.e. 33
characters; the banner is 35, so `printRowCenter()` starts it off screen on
both sides. Fix (games/patches/emilia-pinball-beacon-window-banner.patch,
0.3.20241114-102): `SDL_SetWindowPosition(SDL_WINDOWPOS_CENTERED, ...)` after
the resize when not fullscreen, and drop the `https://` from the banner.

### OpenTTD asks about the automated survey on first run — confirmed in source (2026-12-07)
`network.participate_survey` defaults to "ask", which opens the "Participate
in automated survey?" window on the first visit to the main menu. Beacon
changes the default to "no" in `src/table/settings/network_private_settings.ini`
(games/patches/openttd-14.1-survey-default-no.patch, openttd 14.1-102), so no
prompt and nothing is sent; users can opt in under Settings. Checked: the
survey (on exit and in the crash handler) only transmits when the setting is
"yes"; the content service, multiplayer coordinator and TURN relay are used
only on request; there is no update check.

### Games as a top-level Deskbar menu — build-checked (2026-12-07)
A folder directly in `data/deskbar/menu/` (system or user, from any package)
becomes a top-level Deskbar menu, like Haiku's Applications, Demos, Desktop
applets and Preferences; packagefs merges the folder across packages. Beacon's
games packages (pkg_v11) put their relative symlinks in
`data/deskbar/menu/Games/` (4 levels below the package root, so targets are
`../../../../apps/...`). Haiku's own menus also carry a `SYS:NAME` attribute
for a localised name (`src/data/directory_attrs/deskbar-*.rdef`); Games has
none yet, so it reads "Games" in every language. Board check pending.

### BEOS:ICON takes only HVIF (or Icon-O-Matic data), not PNG — confirmed in source (2026-12-07); game icons build-checked, board check pending
`BIconUtils::GetVectorIcon()` (`src/libs/icon/IconUtils.cpp`) passes the
`BEOS:ICON` / `VICN` data to `FlatIconImporter` ('ncif' HVIF) and then to
`MessageImporter` (Icon-O-Matic 'IMSG'). There is no PNG path. If both fail,
it falls back to the 8-bit CMAP8 `BEOS:L:STD_ICON` (32x32) and
`BEOS:M:STD_ICON` (16x16), which are palette-reduced and scaled up at 64 px.
So the games' raster icons (each project's own 16/32/64 px frames) were turned
into HVIF without redrawing (`games/icons_v1/tools/pix2hvif.py`):
* each frame becomes a level-of-detail layer of pixel squares. A shape is
  visible when `scale >= min && (scale <= max || max >= 4)`, with byte/63.75
  and scale = size/64. The layers are (0,16), (16,33) and (33,255), so 16, 32
  and 64 px each get their own frame, drawn pixel for pixel, and no integer
  size falls between layers;
* painter's order (enclosing regions drawn first with their holes filled) so
  scaled sizes show no seams;
* HVIF allows 255 styles, paths and shapes, and 255 points per path. Outlines
  of one colour share a path through zero-width bridges, routed horizontally
  then vertically: AGG adds nothing for horizontal edges and handles vertical
  ones exactly, so a bridge and its way back cancel. A diagonal bridge could
  leave hairlines, and so does forgetting to close the first outline before
  bridging (seen in the cairo preview).
Also noted: Haiku's `data/artwork/icons/*` files (the old placeholder
`Prefs_Joystick` included) are Icon-O-Matic 'IMSG' data, not HVIF. They work
as `BEOS:ICON` only through the MessageImporter fallback. Applying icons to
a package keeps every other resource and attribute: `xres -o <exe> <saved
resources> -a VICN:101:BEOS:ICON <icon>` and `addattr -f <icon> -c VICN
BEOS:ICON` (`games/icons_v1/apply-game-icons.py`, pkg_v12).

### Netfarer: slow first launch on a fresh profile — measured (board, 2026-12-07: probes C1–C3, E1–E6, E5 cold after reboot); 0.2-7 candidate built, not installed (pending maintainer)
* **Where the time goes** (YouTube, test-rc1, `bugs/netfarer-coldstart_2026-12-07/`):
  * The first launch after boot spends about 14 s paging Netfarer in from SD (window at about 20–23 s against 6 s warm). The package can't fix that.
  * YouTube's own JS sets the floor: the masthead appears at about 36 s and the full page at about 42 s even on a warm profile (E4b). Content process CPU is 48–80 s.
  * On a fresh profile, uBlock Origin compiling its bundled lists (about 6 MB) costs about 55 CPU-seconds and about 18 s to the full page (E1 against C3). Remote Settings first sync costs about 15 parent CPU-seconds (E2).
  * Firefox prelaunches 3 content processes and preloads about:newtab. Cutting that to 1 and no preload saves CPU but no time to page (E6), so it isn't in 0.2-7.
* **0.2-7** (`local-build/nf-0.2-7_v1/dist`, sha256 9f6fbdad…):
  * uBO `suspendUntilListsAreLoaded=false`, autoUpdate off.
  * Studies, Normandy, Nimbus, ML, Suggest, backup and usage upload off via prefs.
  * Activity Stream extras off via policies (prefs don't stick, since AS re-sets its defaults).
* **Results:**
  * Fresh profile on a warm cache: full page 60 → 48 s.
  * Cold after reboot (E5): window 23 s, still blank at 42 s, search box about 60 s, full page about 78 s.
  * About 30 s to usable YouTube is not reachable by package changes on this CPU.
* **Remaining levers:**
  * Trim or precompile the uBO lists (maintainer decision).
  * Ship a pre-seeded profile (startupCache, uBO cache).
  * JIT and SD read speed.

### App hangs on launch when a launcher script started via a symlink exec()s it (BRoster::Launch) — root cause found, libbe fix built and VM-tested (2026-12-07), board check pending
* **Symptom:** JFTekWar -102 started from Deskbar never opened a window.
  * The main thread was stuck in SDL's `StartBeLooper`, waiting for `be_app->IsLaunching()` to turn false.
  * The roster listed the team under the launcher script's path (`apps/JFTekWar/TekWar`) but with the binary's signature.
  * Started over ssh it was fine, and a race made one board run look "fixed".
* **Not SDL-specific; upstream Haiku has it too.** Reproduced in the x86_64 nightly under QEMU (setup in `~/beacon/games/tekwar/deskbar_v1`):
  * A script `sleep 2; exec /boot/system/apps/StyledEdit`, started through a symlink, never shows a window.
  * The same script started directly works, and so does the same script without `exec`.
* **Root cause:**
  1. Deskbar entries are symlinks. `BRoster::_TranslateRef()` resolves the link in `docRef` but sets `appRef` to the link itself. So in `_LaunchApp()`, `isScript = wasDocument && *docRef == appRef` comes out false for a script started through a symlink.
  2. The shell team is therefore pre-registered. The registrar creates the app looper port and `set_port_owner()`s it to the team, and Launch queues `B_ARGV_RECEIVED` and `B_READY_TO_RUN` in it.
  3. When the script then exec()s a BApplication, `exec_team()` runs `delete_owned_ports()`, and the port and the queued messages are gone.
  4. The new BApplication finds itself pre-registered (registrar `InfoFor(team)`). It adopts the dead port id, does not post `B_READY_TO_RUN` itself (only non-pre-registered apps do), and waits forever.
  5. If the exec happens before the registrar creates the port, it works, hence the race.
* **Fix (libbe, `src/kits/app/Roster.cpp`, `_LaunchApp`):** also treat it as a script when `docRef` equals the link-resolved `appRef`. The script team is then not pre-registered, exactly as for a script started directly, and the exec'd app registers itself and posts its own `B_READY_TO_RUN`.
  * 17 lines; original saved in `~/beacon/local-build/save-2026-12-07-roster/Roster.cpp.orig`.
  * libbe.so builds for riscv64 and x86_64.
* **VM test** (patched x86_64 libbe in `~/config/non-packaged/lib`, with a small `be_roster->Launch(entry_ref)` tool):
  * The symlink-started signed SDL test hangs with the system libbe and works with the patched one, 3/3.
  * The symlinked StyledEdit exec script now opens its window.
  * A direct script launch and a normal app launch (DeskCalc) are unchanged.
* **Workaround in packages (independent of the fix):** launchers run the game as a child (`"$here/Game" "$@"` then `exit $?`), not `exec`.
  * JFTekWar 103 (coordinator hotfix) and 104, and ROTT pkg_v3, use it.
  * Chocolate Doom and other `exec` launchers should switch too. The image is safe once the libbe fix ships, but packages installed on older Beacon/Haiku are not.
* **To test on the board:** an image with the new libbe; start a script launcher that still uses exec from Deskbar.

### OpenTTD from Deskbar never opens: a menu symlink to the binary makes argv[0] the menu path — confirmed (RC2 board, 2026-12-07); fix built (openttd 14.1-107, pkg_v17), board check pending
* **Symptom:** Games > OpenTTD did nothing. Running the menu symlink by hand printed "Error: No available language packs" and exited 1. Opening `/boot/system/apps/OpenTTD/OpenTTD` directly worked.
* **Cause:** OpenTTD finds `lang/`, `baseset/`, `ai/` and `game/` in SP_BINARY_DIR, which `ChangeWorkingDirectoryToExecutable()` (`src/fileio.cpp`) takes from the dirname of argv[0], not from the real executable. A program started through a symlink gets the link's path as argv[0], here `data/deskbar/menu/Games`. The build sets no GLOBAL_DATA_DIR or SHARED_DIR, so nothing else finds the data.
* **Fix:** a launcher script `apps/OpenTTD/OpenTTD launcher` (`games/notes/launchers/openttd-launch.sh`). It resolves its own path with `readlink -f`, changes to that folder, runs `"$here/OpenTTD" "$@"` as a child (no exec; see the entry above) and ends with `exit $?`. The Deskbar entry points at the script. The script gets its file type from mimeset and the icon from apply-game-icons.py; the binary keeps APP_SIG and its resources. No `-c` is needed: the config stays in the personal folder, and the working folder (the binary's folder) is only scanned once, because duplicate search paths are dropped. Rebuilt from pkg_v16 by `games/notes/repack-openttd-launcher.py`; `make-games-packages.py` has the same change.
* **General rule:** any game that finds its data from argv[0] needs a launcher, or must look up its real path itself (`B_APP_IMAGE_SYMBOL` / `get_next_image_info`) rather than trust argv[0].

### Midi Kit soft synth crashes: BSoftSynth calls fluidlite from two threads without a lock (stock Haiku bug) — confirmed (board crash, 2026-12-07); libmidi fix built, board-tested from a non-packaged copy (run 4: music, song changes, clean exit); goes into the RC2 image
* **Symptom:** Taradino (ROTT) crashed with a debugger alert during a song change.
  * syslog: `Thread "Soft Synth control" entered the debugger: Segment violation`, PC in `libmidi.so fluid_dsp_float_interpolate_4th_order`.
* **Cause:** libmidi's `BSoftSynth` (`src/kits/midi/SoftSynth.cpp`) wraps fluidlite, which has no locking.
  * The BSoundPlayer thread renders with `fluid_synth_write_float()`, while `NoteOn`, `ControlChange`, `ProgramChange` and the rest call fluidlite directly from the caller's thread.
  * A voice that is turned off meanwhile gets `voice->sample = NULL`, and the renderer dereferences it. Voices are turned off by "all sound off" (CC 120) and by voice stealing at full polyphony.
  * Every Midi Kit user can hit it: OpenTTD (bemidi), JFTekWar's Haiku MIDI driver, SDL2_mixer native MIDI. CC 120 from another thread made it happen at once.
* **Fix (libmidi, `SoftSynth.cpp` only; header, class layout and exports unchanged):** a file-static `pthread_mutex_t`, taken around every fluid_* call.
  * Covered: NoteOn/Off, CC, ProgramChange, PitchBend, AllNotesOff, gain, reverb, and deleting the synth.
  * The render callback holds it only for `fluid_synth_write_float()`.
  * It is never held while the sound player starts or stops, because `BSoundPlayer::Stop()` waits for the callback, which takes the lock.
  * A second file-static mutex makes the lazy `_Init()` run once when two threads hit it.
  * `EnableReverb()` and `Volume()` no longer touch a NULL synth.
  * Built with `jam -q libmidi.so`; dynamic exports identical.
  * Originals, the old libmidi.so and the diff are in `~/beacon/local-build/backup-softsynth-2026-12-07/`.
* **Also, independent of the fix:** Beacon's SDL2_mixer (2.8.1-101) never sends CC 120. Its silence path uses all notes off (CC 123) and note-offs, which only start the release, and CC 120 inside songs is sent as CC 123.
* **Board check (run 4, 2026-12-07):** ROTT with this libmidi loaded from `~/rott_dbg/lib4` through LIBRARY_PATH. Music plays, there are song changes (menu, level, menu), and quitting through the menu exits cleanly. No crash in the syslog.
  * Not yet run from an image. The rare voice-stealing crash cannot be proven absent by a short run.

### SDL2_mixer native MIDI on Haiku played no music — fixed in sdl2_mixer 2.8.1-101 (board, 2026-12-07: maintainer hears ROTT music; note timing checked in the log)
* **Symptom:** ROTT (Taradino, SDL2_mixer MIDI) had no music on the board. Sound effects worked.
* **Cause (upstream `native_midi_haiku.cpp`):**
  1. Timidity is tried first and fails, because there is no timidity.cfg.
  2. Native MIDI sends the whole song at once through legacy `BMidi::Spray*` (midi2 endpoints via midi_server), with the event times, which are MIDI *ticks*, used as milliseconds.
  3. A looping song is re-sent in a busy loop with stale time stamps (the player thread spun, and a priority-120 MidiGlue consumer flooded).
  4. `native_midi_active()` reports false as soon as everything is queued, so SDL_mixer stops the song again.
* **Fix (Beacon rewrite of `native_midi_haiku.cpp`, same interface, exported API unchanged):**
  * One thread waits for each event, converting ticks with the file's division and its tempo changes (SMPTE division too), and calls `BMidiSynth` directly, like Beacon's JFAudioLib Haiku driver.
  * Loops, pause, resume, stop and volume work; pause and stop send note-offs.
  * The soft synth (and its soundfont) is started with the first song, not at `Mix_OpenAudio`.
  * At library unload the synth is deleted. A synth left running kept a quitting game stuck in exit(), with libmidi2's "Endpoint … has not been Release()d" messages.
  * `music.c`: on Haiku native MIDI is the default (`SDL_NATIVE_MUSIC` defaults to on there), so Timidity is not tried; `SDL_NATIVE_MUSIC=0` brings it back.
  * `BEACON_MIDI_DEBUG=1` prints note-ons/s, tick, tempo and division once a second.
  * Patch: `docs/beacon/games/patches/sdl2_mixer-2.8.1-beacon-haiku-native-midi.patch`.

### SDL2 relative mouse mode on Haiku: no motion with the pointer outside the window — fixed in libsdl2 2.32.10-103 (board, 2026-12-07)
* **Symptom:** after a game captured the mouse (`SDL_SetRelativeMouseMode`) while the pointer was outside its window (e.g. started from Deskbar, then keys only), the mouse did nothing.
* **Cause:** `HAIKU_SetRelativeMouseMode()` sets the view's `B_POINTER_EVENTS` mask only when `SDL_GetMouseFocus()` is set. SDL core calls it *before* it gives the window the mouse focus.
  * Haiku's SDL also has no `WarpMouse`, so the pointer was never brought into the window.
* **Fix (`src/video/haiku/SDL_bvideo.cc`):**
  * Fall back to the keyboard focus.
  * On capture, move the pointer to the window centre (where relative motion is measured from) and hide it; on release, show it.
  * Add `HAIKU_WarpMouse`.
  * Exports and NEEDED unchanged.
  * Patch: `docs/beacon/games/patches/libsdl2-2.32.10-beacon-relative-mouse-capture.patch`.
* **Board check (run 4):** pointer outside the window, focus given: captured, pointer hidden, motion arrives. ESC menu: released, pointer visible.

### Cross builds: CMake build trees carry RPATH /boot/system/lib, which overrides LIBRARY_PATH — confirmed (board, 2026-12-07)
* Binaries and libraries straight from a cross build tree have `RPATH [/boot/system/lib:]`, so test libraries in LIBRARY_PATH were silently ignored and the system copies loaded (check with `listimage <team>`).
* `cmake --install` strips it; staged libraries are fine.
* For programs packaged from the build tree (Taradino), configure with `-DCMAKE_SKIP_RPATH=ON`.

### File data lost on a hard lockup / power cut: the per-device page writer never writes a small tail of modified pages — root cause confirmed, kernel fix built and VM-tested (2026-12-07), board check pending
* **Seen (Orange Pi RV, test-rc1, hard lockup about 16:05, power cycle):**
  * Files written 7–30 minutes before had the right size and metadata, but stale contents. These were the ROTT data in `~/config/non-packaged/data/rott/` (old Netfarer profile blocks, zeros, a WAD with the correct header but the wrong sha) and `~/config/settings/JFTekWar/tekwar.ini`.
  * Files moved by rename were fine.
  * Evidence: `bugs/rott-lockup_2026-12-07/`.
* **Cause (`src/system/kernel/vm/vm_page_writer.cpp`, upstream commit 3bfaa91290 "Per-KDiskDevice modified queues and page writers", April 2026):**
  * `_PageWriter()` waits 3 s when its queue holds fewer than `kNumPages` (256 pages, 1 MiB). Since that commit, a timeout does `continue` instead of writing.
  * So the writer only writes when ≥256 pages are queued, when a writer is over quota, or under memory pressure. Before the commit it wrote every 3 s.
  * Whatever is left under 1 MiB per disk (the tail of every burst, every small file) stays dirty in RAM until `sync`, unmount or memory pressure, for as long as the system runs.
  * BFS journals the metadata (size, block runs) right away. After a crash, files therefore have the right size over blocks that were never written: old contents of freed blocks, or zeros.
  * Stock Haiku bug, not Beacon-specific; it hits every platform.
  * It probably also explains the "syslog is fresh each boot" impression: syslog_daemon appends (`O_APPEND`, rotates at 512 kB), but its appended pages never reached the disk. After the fixed reboot, the old syslog showed stale binary blocks.
* **Fix (Beacon, `vm_page_writer.cpp` only, kernel-internal, no ABI change):**
  * `PAGES_DIRTY_EXPIRE_INTERVAL` = 30 s (like Linux `dirty_expire_centisecs`).
  * When the writer's idle wait times out with pages still queued, it remembers when it first saw them. Once 30 s have passed, it writes out the whole queue (`flushExpired`), then starts a new period.
  * If nothing is writable (busy/wired pages) or a whole run fails, it backs off for another period instead of spinning.
  * Bulk/over-quota behaviour is unchanged.
  * Worst-case age of unwritten file data: about 33 s.
  * Diff: `local-build/save-2026-12-07-writeback/vm_page_writer-expire.diff`; original saved alongside.
* **VM test (x86_64 QEMU, 64 MB BFS scratch disk, write libroot copy + seq.txt + small.ini, then hard QMP quit ~105 s later):**
  * Stock kernel: libroot copy has the correct size, but the last 110 of its 324 pages are not on disk (wrong sha), the same symptom as on the board.
  * Patched kernel: the debug trace showed `run 256 ... left 112`, then 30 s later `expired, 112 pages` → `run 112 ... left 0`. After the hard kill, all 324 pages, seq.txt and small.ini are on disk.
  * Files: `bugs/rott-lockup_2026-12-07/writeback_v1/` (`disk_after_stock_crash.raw`, `disk_after_fixed_crash_v2.raw`).
* **SD cost:**
  * Bulk writes: none extra; they were already written at once.
  * Small/trickle writes are now written within ~33 s instead of never. An idle desktop showed one 4 KiB page (syslog) per ~33 s on the boot disk, about 120 B/s or ~10 MB/day.
  * A file rewritten continuously is written at most once per period.
* **Test gotchas:**
  * The x86_64 anyboot image boots its kernel from the embedded floppy boot archive, not from `haiku.hpkg`. Swapping the hpkg doesn't change the kernel; make the disk a normal install (`writembr`).
  * The loader takes the first `haiku-*.hpkg`/`haiku.hpkg` it finds; move the old one out.
  * The current tree's kernel panics in `boot_splash_set_stage()` under the Nov 19 loader. Boot with on-screen debug output.
  * Separately, `@nightly-anyboot` fails on x86_64: haiku-floppyboot.tgz is too big. `@nightly-raw` fails on x86_64 in `ffmpeg_image` (ffmpeg6 `const AVInputFormat**`).
* **Board check:** riscv64 kernel `local-build/save-2026-12-07-writeback/kernel_riscv64-writeback` (sha256 `6684516a…`). In a test image, write a few small files, wait 60 s, cut power, and check their sha after boot.

### SDL message boxes hidden behind full-screen SDL windows, so the app looks hung — fixed in libsdl2 2.32.10-105 (VM, 2026-12-07); a separate stall after the box is still open
* **Seen (Orange Pi RV, ROTT lockup session):**
  * Taradino's main thread was blocked in an alert (`AlertSem`, `bugs/rott-lockup_2026-12-07/stack1.txt`), with nothing visible on screen.
  * The maintainer clicked ROTT again, and up to three Taradino instances piled up.
* **Cause:**
  * `HAIKU_ShowMessageBox()` (`src/video/haiku/SDL_bmessagebox.cc`) uses a `BAlert`. Its default feel, `B_MODAL_APP_WINDOW_FEEL`, keeps it in front of its own app only.
  * SDL's full-screen window is an ordinary `B_NORMAL_WINDOW_FEEL` window resized to the screen (`SDL_BWin::_SetFullScreen`).
  * With more than one full-screen SDL app, or after another window is activated, the box can sit behind a full-screen window. The caller waits in `BAlert::Go()` and looks hung.
* **Fix:**
  * `SetFeel(B_FLOATING_ALL_WINDOW_FEEL)` in the message box constructor. The box floats above all windows; the caller is blocked in `Go()` anyway, so app modality added nothing.
  * ABI unchanged: libsdl2 -105's exported symbols, NEEDED and SONAME are identical to -104.
  * Patch: `docs/beacon/games/patches/libsdl2-2.32.10-beacon-messagebox-in-front.patch`.
* **VM test (x86_64 QEMU, stock nightly, 3 full-screen SDL2 apps with renderer and audio, each showing an SDL message box after 12/16/20 s; `bugs/rott-lockup_2026-12-07/msgbox_vm_v1/`):**
  * Unpatched build of the same tree: the first box can be dismissed, but the next one stays on screen and clicks don't reach it.
  * Patched build: each box shows in front and all three dismiss one after another.
* **Still open:**
  * After their boxes are dismissed, the apps don't resume or exit: no further frames, the 3 processes stay alive, SIGTERM is ignored.
  * The unpatched and the stock HaikuPorts SDL behave the same, so this is not a regression of -105.
  * Next step: a stack of the main thread after `Go()` returns.
* **Board check:** a game that hits an SDL error box while full-screen (e.g. Taradino without data) must show the box in front.

### Programs that exit with audio open and without SDL_Quit() hang forever in exit() (libmedia deadlock) — SDL workaround in libsdl2 2.32.10-106 (VM-tested 2026-12-07, not in a pkg set yet); libmedia fix prepared, not applied
* **Seen (VM):** after their message boxes, the test apps (fullscreen SDL2, audio open) never went away. This is not the message box: an app with no box that returns from `main()` without `SDL_Quit()` hangs the same way. With `SDL_Quit()`, or with only `SDL_QuitSubSystem(SDL_INIT_AUDIO)`, it exits.
* **Stacks (Debugger CLI, `bugs/rott-lockup_2026-12-07/stall_vm_v1/`):**
  * The main thread is in `exit()` → `__cxa_finalize` → `BPrivate::media::MediaRosterUndertaker::~MediaRosterUndertaker()` → `wait_for_thread()` on the media roster thread.
  * The `_BMediaRoster_` thread is in `BLooper::Quit()` → `~BMediaRosterEx` → `~TimeSourceObjectManager` → `BMediaNode::Release()` → `BMediaRoster::Roster()` → `mutex_lock(sInitLocker)`.
* **Cause (stock Haiku, `src/kits/media/MediaRoster.cpp`):**
  * The undertaker holds `sInitLocker` while it waits for the roster thread.
  * The roster thread needs that lock to release the time source still held for the app's `BSoundPlayer`, so it deadlocks.
  * It hits any program that exits while a media node is alive. SDL apps hit it when they exit without `SDL_Quit()` (or via `exit()` in an error path).
  * Taradino's error path calls `SDL_Quit()` after its box, so ROTT itself is not affected that way.
* **SDL workaround (libsdl2 -106, `src/audio/haiku/SDL_haikuaudio.cc`):**
  * A static object whose destructor calls `SDL_AudioQuit()`, a no-op if audio is not running.
  * libSDL2 depends on libmedia, so this destructor is registered later and runs before the undertaker. It is registered with `__dso_handle`, so it is safe across dlclose.
  * The class is in an anonymous namespace. Exported symbols, NEEDED and SONAME are identical to -105.
  * Patch: `docs/beacon/games/patches/libsdl2-2.32.10-beacon-audio-exit-hang.patch`.
* **VM test (x86_64 build of the same tree):**
  * No `SDL_Quit`: exits (it hung before).
  * With `SDL_Quit`: exits.
  * 3 fullscreen apps with message boxes and no `SDL_Quit`: all show their box, then exit. No processes left.
* **Proper fix (prepared, not applied while the RC2 build runs; needs jam, untested):** release `sInitLocker` before `wait_for_thread()` in the undertaker. Patch: `~/beacon/games/sdlbox_v2/libmedia/libmedia-undertaker-deadlock.patch`.
* **Package:** `~/beacon/games/sdlbox_v2/pkg_v2/libsdl2-2.32.10-106-riscv64.hpkg` (sha256 `485ce8f0…`). It is built from pkg_v15's -105 with only the library swapped and the version/description changed. Not in any pkg set.

## SpacemiT K1: root causes found bringing up the Orange Pi RV2 (summary, 0.7.1)

All confirmed on hardware on the Orange Pi RV2 (K1, 8 GB) on 2026-12-08 with
the M1f-M8 test images; details in the sections below. The Milk-V Jupiter
(same SoC) is **untested**.

* **Timer: use Sstc.** On the K1 the SBI TIME `set_timer` path armed timers
  that never raised an interrupt (every `snooze()` hung). The vendor OpenSBI
  enables Sstc (`menvcfg.STCE`), so the kernel writes `stimecmp` directly,
  as Linux does on Sstc harts. arch_timer.cpp still probes each path at
  boot (quietly since 0.7.1) and picks Sstc first. *Confirmed (m1f).*
* **Device-manager driver modules must be named `.../driver_v1`.** The
  sdhci_k1 SDIO module was registered under another suffix and the device
  manager never asked it to attach. *Confirmed (m3c).*
* **K1 EMAC: set the MDIO/RGMII pads and let the PHY settle.** The vendor
  U-Boot leaves GPIO0-14 out of the GMAC function and the PHY needs ~100 ms
  after reset; until then no PHY answered on MDIO. *Confirmed (m4b).*
* **RAM above 2 GiB.** K1 RAM is 0-2 GiB plus 4 GiB up (2-4 GiB is MMIO).
  Holding back everything above 2 GiB for DMA reach left Haiku with <2 of
  8 GB ("low resource memory", then a fault under Netfarer). Only
  [dmaLimit, 4 GiB) is held back now; 32-bit DMA allocations still land
  below 2 GiB. *Confirmed (m6).*
* **Restart/power-off through the P1 PMIC.** The vendor OpenSBI 1.3 has no
  K1 system-reset device, so SBI SRST did nothing. The kernel writes the P1
  (TWSI8, 0x41: reboot flag 0xab, PWR_CTRL2 0x7e) itself, with the SoC
  watchdog as fallback. Since 0.7.1 only on boards known to carry the P1
  there (RV2, Jupiter). *Confirmed (m6).*
* **HDMI audio without the RCPU.** The vendor stack starts the HDMI audio
  ADMA through RPMsg to the RCPU firmware (esos.elf), but that firmware only
  forwards the ADMA interrupt; the application cores can program the ADMA
  and SRAM ring themselves, so no firmware is needed or shipped.
  *Confirmed (m8).*

## SpacemiT K1 (Orange Pi RV2, Milk-V Jupiter): M0 bring-up

Written for the first K1 test image (`test-k1-m0-2026-12-04`), from the
vendor and mainline device trees and the vendor OpenSBI/U-Boot sources
(`~/beacon/jupiter/RESEARCH-v2.md`). Nothing below has run on a K1 yet.

### The K1 UART is a PXA/XScale 8250: honour reg-shift/reg-io-width and keep IER bit 6 (2026-12-04) — pending — **0.7.1 status: confirmed on hardware (Orange Pi RV2, serial log from m1f on)**
* **Seen (from the trees):** the vendor U-Boot DT on both boards describes
  uart0 as plain `"ns16550"` with `reg-shift = <2>`, `reg-io-width = <4>`,
  `clock-frequency = <14000000>`; mainline says `"spacemit,k1-uart",
  "intel,xscale-uart"`. The loader mapped `ns16550` to the byte-spaced
  `DebugUART8250`, so it would poke the wrong registers, and
  `DebugUART8250::InitPort()` wrote IER = 0, which on XScale-style UARTs also
  clears bit 6 (UUE, unit enable) and turns the UART off. It then
  re-programmed the divisor from 14 MHz by truncation (14000000 / (16 *
  115200) = 7, 9 % too fast; U-Boot rounds to 8).
* **Fix:** the loader now reads `reg-shift`/`reg-io-width` for every 8250
  node (`dtb_handle_uart()`); layouts the old code knew keep their old kind
  (byte-spaced `8250`, JH7110 `8250-dw`), anything else becomes the new
  `8250-mmio` kind with shift and width carried in `uart_info`, and the
  kernel debug console uses the same accessors. `InitPort()` now keeps
  IER bit 6 (reads 0 on 16550 and DesignWare UARTs, so they still get 0),
  and XScale compatibles set it. For `8250-mmio` UARTs and for nodes without
  a clock the loader keeps the firmware's baud settings instead of
  re-programming them. UART nodes whose `status` is not okay are skipped.
* **Files:** `src/system/boot/platform/efi/dtb.cpp`,
  `src/system/kernel/arch/generic/debug_uart_8250.cpp`,
  `headers/private/kernel/arch/generic/debug_uart_8250.h`,
  `headers/private/kernel/boot/uart.h`,
  `src/system/kernel/arch/riscv64/arch_debug_console.cpp`.

### Firmware can hand over with the vector unit on: clear sstatus.VS at CPU init (2026-12-04) — pending — **0.7.1 status: confirmed on hardware (Orange Pi RV2, boots since m1f)**
* **Seen (from the source):** the K1 vendor OpenSBI 1.3 sets `mstatus.VS`
  ("Enable Vector context", `sbi_hart.c`). Haiku's `arch_cpu_init_percpu()`
  kept every sstatus bit it did not know, and new threads copy sstatus, so
  every thread would run with V enabled while the kernel never saves the
  vector registers: silent corruption as soon as any code uses V.
* **Fix:** `arch_cpu_init_percpu()` sets sstatus.VS = Off (new `vs` field in
  `SstatusReg`). Vector instructions now trap; real V context switching is
  later work. The same line is the GhostWrite mitigation for T-Head C906/C910
  (MangoPi MQ-Pro). No-op on the JH7110's U74 (no V).
* **Files:** `src/system/kernel/arch/riscv64/arch_cpu.cpp`,
  `headers/private/system/arch/riscv64/arch_cpu_defs.h`.

### Non-coherent display on Svpbmt/Zicbom SoCs: PTE memory types and cache ops as one SoC-neutral layer (2026-12-04) — pending — **0.7.1 status: confirmed on hardware (Orange Pi RV2: desktop since m1f)**
* **Why:** the K1 has no coherent DMA (mainline `k1.dtsi` puts
  `dma-noncoherent` on the whole soc bus), so the display engine scanning out
  the EFI GOP frame buffer never sees pixels that sit in the CPU caches.
  Haiku's riscv64 page tables ignored the memory type completely.
* **Fix:** new layer `arch_memory_attr` with back ends picked by the loader:
  Svpbmt (PBMT = NC, PTE bits 61-62, for `B_WRITE_COMBINING_MEMORY`) and
  Zicbom (`cbo.clean/flush/inval` by address, 64-byte blocks). `Map()` and
  `Protect()` add the bits; when a page goes from cached to non-cacheable
  (the frame buffer console and the framebuffer driver both switch to
  write-combining after mapping) its lines are flushed first so a later
  eviction cannot overwrite the screen with stale pixels.
  `B_UNCACHED_MEMORY` deliberately stays PMA (it is the default type of every
  `map_physical_memory()`, RAM included) until the M1 DMA work. Without
  Svpbmt but with Zicbom, a 20 Hz `cbo.clean` frame buffer flusher runs
  instead (like the JH7110 ccache flusher). The XTheadMae/XTheadCmo back ends
  (Allwinner D1) have their enum values reserved but are not written.
* **Detection:** the K1 vendor U-Boot DT says only `riscv,isa =
  "rv64imafdcv"`, so extensions come from the DT when listed
  (`riscv,isa-extensions`, `_zicbom`/`_svpbmt` in `riscv,isa`,
  `riscv,cbom-block-size`) or from the SoC table (K1: both, 64 bytes). The
  loader proves Zicbom works in S-mode by executing one `cbo.clean` under a
  private trap vector (it traps if the core lacks it or firmware left
  `menvcfg.CBCFE` off). Svpbmt cannot be probed that way; vendor OpenSBI 1.3
  sets `menvcfg.PBMTE`, and the kernel setting `beacon_no_pbmt` turns the
  PTE bits off if a firmware does not.
* **Loader:** with the MMU off (U-Boot leaves satp bare) the loader flushes
  the frame buffer by physical address with `cbo.flush` after drawing.
* **Files:** `src/system/kernel/arch/riscv64/arch_memory_attr.cpp`,
  `headers/private/kernel/arch/riscv64/arch_memory_attr.h`,
  `src/system/kernel/arch/riscv64/RISCV64VMTranslationMap.cpp`,
  `src/system/kernel/arch/riscv64/arch_platform.cpp`,
  `src/system/boot/platform/efi/arch/riscv64/arch_dtb.cpp`,
  `headers/private/kernel/arch/riscv64/arch_kernel_args.h`.

### K1 DMA reach: low-2-GiB mode in the loader (2026-12-04) — pending
* **Why:** K1 RAM sits at 0-2 GiB and from 4 GiB up, and the soc buses remap
  the high part differently (`dma-ranges`); DWC3 USB reaches only the low
  2 GiB. Haiku has no per-bus DMA translation yet.
* **Fix:** the loader marks RAM at or above `dmaLimit` (2 GiB on the K1) as
  allocated, after the EFI allocation list is rebuilt. It stays in the memory
  list, so the kernel's physical map still covers anything firmware or the
  loader put there, but the page allocator never hands it out, so every DMA
  buffer has bus address = physical address. Lifted in M2 with dma-ranges.
  No effect on 2 GB boards or on the JH7110 (dmaLimit 0).
* **Files:** `src/system/boot/platform/efi/arch/riscv64/arch_mmu.cpp`
  (`reserve_ram_above_dma_limit()`), `arch_dtb.cpp`.

### K1 vendor U-Boot DT says timebase 10 MHz; the timer runs at 24 MHz (2026-12-04) — pending (verify on the board) — **0.7.1 status: confirmed on hardware (Orange Pi RV2, m1f)**
* **Seen (from the trees):** `timebase-frequency = <10000000>` in the vendor
  U-Boot DTs of both boards, `<24000000>` in the vendor Linux 6.1 DTS and in
  mainline `k1.dtsi`. Haiku takes the value from the DT the loader gets, so
  kernel time would run 2.4 times too fast.
* **Fix:** on the K1 the loader passes 24 MHz to the kernel and logs the
  override. To verify: KDL `time` / uptime against a stopwatch.
* **File:** `src/system/boot/platform/efi/arch/riscv64/arch_dtb.cpp`.

### K1 boot card: GPT with the ESP named "bootfs" and env_*.txt (2026-12-04) — pending — **0.7.1 status: confirmed on hardware (Orange Pi RV2: env_x1.txt loaded, every test image)**
* **Why:** the K1 vendor U-Boot (Bianbu-derived 2022.10, on SPI NOR) looks
  for a partition whose GPT *name* is `bootfs`, then imports
  `env_<CONFIG_SYS_CONFIG_NAME>.txt` from it with `env import -t` in
  `board_late_init()`, before autoboot (`k1x.c` `_load_env_from_blk()`).
  Milk-V names it `env_k1-x.txt`; on the Orange Pi RV2 (board `x1`) it is
  probably `env_x1.txt`.
* **Fix:** `build/scripts/beacon-k1-image.py` turns a finished Beacon MMC
  image into a K1 card: GPT, p1 = FAT ESP named `bootfs` with
  `EFI/BOOT/BOOTRISCV64.EFI` and `env_x1.txt`, `env_k1-x.txt`, `env_k1x.txt`
  (same text: `autoboot`/`bootcmd` = load the loader from
  `${bootfs_devname} ${boot_devnum}:${bootfs_part}` and
  `bootefi ${kernel_addr_r} ${fdtcontroladdr}`), p2 = BFS, last. The JH7110
  MBR image and its jam rules are unchanged. Never writes SPI NOR.
* **Not yet:** the fill-card tool (`beacon_growfs`) only handles MBR and
  leaves a GPT card alone (it says so and marks itself done); GPT growing is
  M1 work.

### First RV2 boot (2026-12-07): serial garbage after "So long, EFI!" = the loader re-programmed the UART divisor; splash stopped at the boot-disk icon — pending (image test-k1-m0-2026-12-07b)
* **Seen (Orange Pi RV2, `serial-logs/rv2_2026-12-07_230127_ttyUSB0.log`):**
  the loader runs to "Calling ExitBootServices. So long, EFI!", then about
  2.2 KB of baud-mismatch noise and silence. The loader log said
  `Chosen UART: kind 8250-dw ... clock 14000000`. HDMI (photos 23:02:43/47)
  showed the Beacon splash with icons 1-3 lit and icon 4 (mount boot volume)
  torn into cache-line stripes, so the kernel ran for a long time.
* **Why (UART):** the vendor DT calls the PXA-style UART plain `"ns16550"`
  with reg-shift 2 / reg-io-width 4, and `dtb_handle_uart()` turned every
  non-XScale shift-2/width-4 node into the DesignWare kind. That kind does not
  set `gUARTSkipInit`, so after ExitBootServices the loader's second
  `serial_enable()` called `InitPort(115200)` with divisor
  14000000 / (16 * 115200) = 7 (truncated; the firmware's divisor is right for
  the real clock). The kernel never re-programs the UART (`InitEarly()` is
  empty), so all kernel output kept that wrong baud. The M0 "keep firmware
  baud for 8250-mmio" rule never applied, because the port was not
  `8250-mmio`.
* **Fix (UART):** on a K1 board (root `ky,x1`, `spacemit,k1x`,
  `spacemit,k1-x`, `spacemit,k1`) every 8250 node is the XScale kind, so it
  becomes `8250-mmio` + skip-init (firmware divisor, FCR and MCR kept, IER
  bit 6 kept). Only a real `snps,dw-apb-uart` takes the DW path now (JH7110
  unchanged). `DebugUART8250Mmio::InitPort()` for XScale ports no longer
  touches the divisor, FCR or MCR at all (only LCR 8N1 + IER.UUE).
* **Why (screen):** the kernel's `"frame buffer"` area
  (`frame_buffer_console_init_post_vm()`) uses the default
  `map_physical_memory()` type, `B_UNCACHED_MEMORY`, which the M0 layer keeps
  as PMA = cacheable RAM. Nothing switches it to write-combining (the earlier
  entry assumed it would), and the cbo flusher was skipped whenever Svpbmt
  was available. So splash icons (and a KDL screen) stay in the CPU caches.
* **Fix (screen):** `boot_splash_set_stage()` cleans the icon rectangle with
  `cbo.clean` after drawing; the frame buffer console cleans each glyph,
  cursor, scroll and clear (so a panic in KDL reaches HDMI); the 20 Hz cbo
  flusher now runs on non-coherent SoCs even with Svpbmt. All no-ops without
  Zicbom (JH7110 unchanged).
* **Why it stops at icon 4 (believed, to confirm on serial):** there is no
  disk driver for the K1 yet. Its SD/eMMC hosts are SDHCI on the fdt bus
  (`spacemit,k1-sdhci`); Beacon's `sdhci` only attaches to PCI/ACPI and
  always uses SDMA, which on the non-coherent K1 needs cache maintenance
  (M1). USB is DWC3, also unsupported. `vfs_mount_boot_file_system()` waits
  15 s and panics "did not find any boot partitions"; on the K1 it now prints
  a plain line first: `K1: no boot volume: no disk driver for this board yet`.
* **Trace lines:** K1-only `K1: ...` dprintfs in `main.cpp` (kernel entry,
  vm init, modules, smp, timer, threads, vfs, waking harts, main2, stages
  1-7, boot volume mounted).
* **Files:** `src/system/boot/platform/efi/dtb.cpp`,
  `src/system/kernel/arch/generic/debug_uart_8250.cpp`,
  `src/system/kernel/main.cpp`, `src/system/kernel/fs/vfs_boot.cpp`,
  `src/system/kernel/boot_splash.cpp`,
  `src/system/kernel/debug/frame_buffer_console.cpp`,
  `src/system/kernel/arch/riscv64/arch_platform.cpp`.

## SpacemiT K1: M1 (SD card as the boot volume)

### The K1 SD slot is SDHCI on the FDT bus with vendor quirks; drive it with PIO first (2026-12-07) — pending (image test-k1-m0-2026-12-08-m1, not yet on a board) — **0.7.1 status: confirmed on hardware (Orange Pi RV2, m1f: SD card is the boot volume)**
* **Seen:** RV2 boot of 2026-12-07 stopped at "K1: stage 4: mounting the
  boot volume" / "vfs_boot: no boot partition yet": no disk driver. The SD
  host is SDHCI (`ky,x1-sdhci` in the RV2 vendor U-Boot DT, sdhci0 @
  0xd4280000, PLIC 99; `spacemit,k1-x-sdhci` on the Jupiter;
  `spacemit,k1-sdhci` in mainline). Haiku's `sdhci` add-on only attaches
  via PCI/ACPI, always uses SDMA on raw physical addresses (no cache
  maintenance; wrong on the non-coherent K1), and enables preset values on
  spec 3.0+ controllers, which the K1 does not support.
* **K1 facts (Linux `sdhci-of-k1.c`, `ccu-k1.c`):** capabilities base clock
  is broken (use the SDH "io" clock: APMU `SDHx_CLK_RES_CTRL` @ 0xd4282800
  + 0x54/0x58/0xe0, div bits 10:8 (+1), mux bits 7:5, gate bit 4; U-Boot DT
  `clk-src-freq` = 204.8 MHz); card detect is a GPIO (GPIO80), so the
  SDHCI CD state is not trusted; timeout value broken (use 0xE); after a
  full reset set PHY_CTRL(0x160) FUNC_EN|PLL_LOCK, PADCFG(0x178) drive 4 +
  RX bias, LEGACY_CTRL(0x10C) pad clock on, and OP_EXT(0x108)
  OVRRD_CLK_OEN|FORCE_CLK_ON for SD slots (MMC_CTRL(0x114) card mode for
  eMMC); set TX_CFG(0x11C) TX_INT_CLK_SEL before clock changes up to SDR50.
* **Fix:** new GPL-2.0-only add-on `busses/mmc/sdhci_k1`: FDT attach to the
  three K1 compatibles (K1-only, JH7110 unaffected; Haiku's MIT `sdhci`
  untouched), PIO through the buffer data port with a bounce buffer (no
  DMA: no cache ops, no 2 GiB limit), polled completion, base clock = max of
  DT and decoded APMU rate (never overclocks), card-detect test level forced
  if the SDHCI sees no card, 3.3 V default speed only (400 kHz then 25 MHz).
  eMMC slot skipped for now. `K1: sdhci:` trace lines, and vfs_boot lists
  all disks and partitions on the K1 (`K1: disk ...`).
* **Next for speed:** SDMA/ADMA2 with Zicbom clean/invalidate and buffers
  below `dmaLimit`, high-speed (50 MHz) via CMD6.
* **Files:** `src/add-ons/kernel/busses/mmc/sdhci_k1/*`,
  `src/add-ons/kernel/busses/mmc/Jamfile`, `build/jam/packages/Haiku`
  (module + boot module link, `@riscv64`),
  `src/system/kernel/fs/vfs_boot.cpp`.

### First run of sdhci_k1 froze the RV2 on the first controller store; default to U-Boot's set-up and 32-bit stores (2026-12-07) — pending (image test-k1-m0-2026-12-08-m1b)
* **Seen:** with the M1 image the controller was found (version 0x2 =
  SDHCI 3.00, firmware clock ctrl 0x307 = running, ~34 MHz from 204.8 MHz,
  APMU and DT both 204.8 MHz, caps base clock 0), then the board froze: no
  timeout message, no panic, splash stuck. The first store after those
  lines was an 8-bit SRST_ALL at 0x2f, followed by the Linux vendor quirk
  stores. Every wait loop there was bounded, so the CPU hung inside a bus
  access (or the reset took the bus down), not in a loop. Which of the two
  (narrow store vs. full reset/vendor writes) is not known yet.
* **Fix (workaround):** by default no SRST_ALL and no vendor stores (U-Boot
  already set up pads/PHY/clock to load our loader through this slot), only
  a CMD+DAT line reset; U-Boot's power and SD clock kept through init; all
  MMIO stores 32-bit aligned. Each step and each store is traced with its
  offset ("K1: sdhci: ... write 0x.. <- 0x.." / "done"), so a new freeze
  names the register. The Linux path stays behind `k1_full_reset on`.
* **Files:** `src/add-ons/kernel/busses/mmc/sdhci_k1/SdhciK1.cpp`,
  `SdhciK1.h`, `kernel_interface.cpp`, `README.md`.

### K1 SDHCI: a 32-bit store of 0xffffffff to the interrupt status register (0x30) froze the hart (2026-12-08) — workaround pending (image test-k1-m0-2026-12-08-m1c)
* **Seen (M1b, RV2 08:01):** with 32-bit-only stores, CMD+DAT reset, 0x38 <- 0 and
  0x34 <- 0x1ff0033 all completed and read back; the next store, the common
  "clear everything" 0x30 <- 0xffffffff, never returned (no trace line after it,
  board frozen). So this IP does not take writes to the read-only/reserved bits
  of 0x30 (bit 8 card interrupt, 14:9, 15 error summary, 31:27 vendor), or that
  store triggers something that wedges the bus. Linux never writes ~0 there
  (it writes back the bits it read), which is why mainline works.
* **Fix:** `_ClearStatus()`: read 0x30, write back only `read & wanted &
  0x07ff00ff` (normal 7:0, errors 26:16), skip the store when nothing is set.
  No 0xffffffff store anywhere in the driver. The first clears are traced.
* **Also checked:** PLIC routing. Haiku enables a source only when a handler
  is installed; sdhci_k1 installs none and signal enable is 0, so not an IRQ
  storm. (Haiku does not clear PLIC enables left by firmware; harmless while
  priorities stay 0.)
* **File:** `src/add-ons/kernel/busses/mmc/sdhci_k1/SdhciK1.cpp`, `SdhciK1.h`.

### K1: firmware-left PLIC state is now cleared, and unexpected claims are masked; freezes look asynchronous (2026-12-08) — pending (image test-k1-m0-2026-12-08-m1d)
* **Seen (M1c, RV2 10:58):** with a masked 0x30 clear the log stopped in the
  middle of a trace line ("... step 3 cle"), ~20 ms after the CMD+DAT reset and
  a few ms after 0x34 <- 0x1ff0033, like M1b. Haiku's dprintf runs with
  interrupts off, so an S-mode IRQ cannot cut a line; an unhandled PLIC claim
  only prints "unhandled io interrupt N" and completes (no masking), and no
  such lines appear. A mid-line stop therefore points at the bus/hart wedging
  (e.g. the UART store stalling) or an M-mode event, not at a register access
  that never returns. U-Boot left host control 0x1e (4-bit, HS, ADMA2 64).
* **Change:** on the K1 only, `arch_int_init()` reports and clears all
  firmware-left S-context enables and all non-zero source priorities (1..159,
  vendor riscv,ndev 159; priority is global, so M contexts are neutralised
  too), keeps a bitmap of sources the kernel enabled, and masks + traces any
  claimed source not in it. JH7110 path unchanged. sdhci_k1 prints U-Boot's
  DMA state (SDMA/ADMA address, ADMA error, transfer-active bits) and three
  "alive" lines ~1 ms apart after the reset and after the status-enable store.
* **Files:** `src/system/kernel/arch/riscv64/arch_int.cpp`,
  `src/add-ons/kernel/busses/mmc/sdhci_k1/SdhciK1.cpp`, `SdhciK1.h`.

### K1: the boot freezes a roughly fixed time after stage 3, with or without the SD driver (2026-12-08) — under investigation (diagnostic images test-k1-m0-2026-12-08-m1e-a / -b)
* **Seen:** m1/m1b/m1c/m1d each stopped later in the sdhci_k1 init sequence
  the more serial lines were added before it (M1d with six extra 1 ms-spaced
  lines got two steps further), and the M0b image without any SD driver
  stopped mid-line in "vfs_boot: no boot partition yet, waiting fo..." and
  never reached the 15 s panic. So the stop is time-based and not caused by
  sdhci_k1 register accesses (the M1b/M1c "fixes" for 0x30 were probably not
  needed; they are kept because they are harmless and match Linux).
* **Suspects:** (a) the 20 Hz cbo.clean frame-buffer flusher / cbo use in
  general, (b) the secondary harts once scheduled, (c) timer, (d) watchdog
  (unlikely: no reset seen).
* **Diagnostics:** `headers/private/kernel/arch/riscv64/beacon_k1_diag.h`
  (K1-only compile-time switches): heartbeat thread "K1: hb <ms> cpu <n>"
  every 50 ms for 30 s and per-hart idle-loop marks (`main.cpp`); NO_CBO
  forces the kernel cache-ops back end off (`arch_memory_attr.cpp`);
  SINGLE_HART makes the loader start only the boot hart (`arch_smp.cpp`,
  `arch_dtb_is_k1()` in `arch_dtb.cpp`). m1e-a = NO_CBO, m1e-b = SINGLE_HART.

### K1: kernel timer interrupts never arrived (snooze never returned); timer path is now tested at boot and chosen per K1 (2026-12-08) — fix pending (image test-k1-m0-2026-12-08-m1f) — **0.7.1 status: ROOT CAUSE confirmed on hardware (Orange Pi RV2, m1f): the SBI TIME path never interrupts on the K1 kernel; Sstc (stimecmp) is chosen**
* **Seen (M1e-a, RV2 11:30, cache ops off):** exactly one heartbeat
  ("K1: hb 12795 cpu 4"), every hart reached its idle loop, the boot thread
  went on through busy-wait spin() calls and stopped at the first snooze()
  in sdhci_k1 step 5. The heartbeat value is ms of `system_time()` (12.8 s
  after power-on at 24 MHz), so rdtime and the 10->24 MHz timebase override
  are consistent (kernel `arch_cpu_init` / `arch_init_timer` both use
  `arch_args.timerFrequency`, which the loader sets after the override).
  So timed wakeups (timer interrupt -> thread wake, possibly the IPI to the
  target hart) never happen on the K1. This also explains M0b's 15 s
  vfs_boot wait that never ended, and why the earlier "freezes" moved with
  the number of trace lines.
* **What the stock code does:** `arch_timer.cpp` arms with SBI TIME
  set_timer (EID 0x54494D45) on every hart, the trap handler disarms with
  set_timer(UINT64_MAX); `sie.STIE` is set per hart in
  `arch_cpu_init_percpu()` and on each arm. The K1 vendor OpenSBI is 1.3:
  it detects Sstc by a trapping stimecmp read (priv >= 1.12) and then sets
  menvcfg.STCE and implements set_timer as a direct stimecmp write
  (`lib/sbi/sbi_timer.c`), else CLINT mtimecmp + STIP injection. It also
  sets mie.MTIP unconditionally after a set_timer (a known 1.3 quirk that
  costs one spurious M trap with a stale mtimecmp). The vendor DT's
  riscv,isa is plain "rv64imafdcv", so the kernel cannot learn Sstc from
  the DT. Which part fails on the board is not yet known: the new traces
  below decide it in one run.
* **Change (K1 only, `socId == kRiscvSocK1`; JH7110 untouched):**
  `arch_init_timer()` probes SBI (spec version, TIME / IPI / legacy timer
  extensions), reads stimecmp through a private trap vector, then with
  interrupts off tests each path by arming 1 ms ahead and polling sip.STIP
  (must clear on disarm, rise 0.5-5 ms after arming, clear again): Sstc
  stimecmp writes, SBI TIME, legacy SBI set_timer. Preference: stimecmp
  (what mainline Linux uses on Sstc harts), then SBI TIME, then legacy.
  `main.cpp` then runs a real delivery test on the boot hart before the
  scheduler starts (interrupts on for up to 10 ms with only STIE enabled;
  the normal trap path must count it); if the chosen path does not trap,
  the other passing paths are tried. Non-boot harts re-check stimecmp in
  `arch_cpu_init_percpu()` and fall back to SBI TIME if it traps there.
  The trap handler disarms with the chosen path. Traces: first 3 set-timer
  calls per hart (deadline vs now), first 3 timer IRQs per hart, first 3
  software interrupts per hart and the first 8 IPI sends with the SBI error.
* **Files:** `src/system/kernel/arch/riscv64/arch_timer.cpp` (MIT),
  `arch_int.cpp`, `arch_smp.cpp`, `arch_cpu.cpp`, `src/system/kernel/main.cpp`,
  new `headers/private/kernel/arch/riscv64/beacon_k1_timer.h`.
* **Reading the M1f log:** all three tests FAIL -> the S-timer never
  reaches sip (firmware/mideleg problem); a test PASSes but "timer delivery
  ... NO TRAP" -> trap delivery (sstatus.SIE/sie/stvec) problem; delivery
  TRAP but heartbeats still stop -> look at the "K1: ipi" lines (the wakeup
  IPI to the hart that should run the thread).

## SpacemiT K1: M2 (USB host: keyboard and mouse)

### K1 USB is a DWC3 behind a vendor glue node; bring it up in Linux order with its two PHYs and the board's hub GPIOs (2026-12-08) — pending (image test-k1-m0-2026-12-08-m2, not yet on a board) — **0.7.1 status: confirmed on hardware (Orange Pi RV2, m2: keyboard + mouse)**
* **Seen (from the trees and the U-Boot log):** the DT Beacon boots with
  (RV2 vendor U-Boot) has `ky,x1-dwc3` (Jupiter: `spacemit,k1-x-dwc3`) with
  a `snps,dwc3` child at 0xc0a00000, PLIC 125, `dr_mode = "host"`, PHYs
  `ky,usb2-phy` @ 0xc0a30000 and the PCIe-port-A combo PHY @ 0xc0b10000
  (mode select bit 3 of APMU 0xd4282910). U-Boot finds 5 devices on the
  DWC3 bus (root hub, the GL3510's USB 2 and USB 3 halves, keyboard,
  mouse) and only its root hub on `ky,mv-ehci`, so the USB-A ports are all
  behind the DWC3. Board power: `ky,usb-hub` nodes with `vbus-gpios`
  (RV2: GPIO123, GPIO79); the Jupiter's `spacemit,usb-hub` also has
  `hub-gpios` (123 enable, 124 reset, active-low in mainline) and
  `regulator-force-boot-off`, i.e. U-Boot switches the hub off before the OS.
* **Fix:** new GPL add-on `busses/usb/dwc3_k1`: APMU clock/reset (CLK_USB30
  bit 8, RESET_USB30_AHB/VCC/PHY bits 9-11 = 1 when released, PCIe0 global
  reset bit 8 = 0 when released), hub/VBUS GPIOs from the DT, DWC3
  GUSB2PHYCFG/GUSB3PIPECTL quirks (UTMI 8-bit, SUSPHY off, ENBLSLPM off,
  U2_FREECLK_EXISTS off, DISRXDETINP3, DEPOCHANGE off), USB 2 PHY PLL
  (24 MHz divider 0xbec4, wait PLL_RDY), combo PHY USB 3 mode + PLL lock,
  GCTL host role, then the MIT xhci add-on attaches through the
  `xhci_platform` fixed-child pattern of `cdns3_jh7110`. DWC3/xHCI registers
  are read only after the APMU word shows the clock on and the resets
  released (a gated access can hang the bus); an xHCI firmware left running
  is halted before the reset cycle. Not a boot module, so it attaches at
  the post-boot-volume re-probe and cannot break the SD boot. Settings
  `k1_usb off` / `k1_usb_no_reset on` in `kernel/drivers/dwc3_k1`.
* **Files:** `src/add-ons/kernel/busses/usb/dwc3_k1/*`,
  `src/add-ons/kernel/busses/usb/Jamfile`, `build/jam/packages/Haiku`.

### Non-coherent USB DMA on the K1: rings, contexts and bounce buffers mapped Svpbmt NC; physical transfers get cache flushes (2026-12-08) — pending (image test-k1-m0-2026-12-08-m2) — **0.7.1 status: confirmed on hardware (Orange Pi RV2, m2)**
* **Why:** the USB stack allocates every controller structure (DCBAA,
  scratchpads, ERST/event ring, command ring, device/input contexts,
  transfer rings, TD bounce buffers) with `create_area(...,
  B_32_BIT_CONTIGUOUS)`, i.e. ordinary cached RAM. On the K1 the DWC3 does
  not snoop the caches, so the controller would read stale TRBs and the CPU
  stale events. Note for anyone reusing Beacon's memory layer: on K1 M0
  `B_UNCACHED_MEMORY` is still PMA (cacheable for RAM); only
  `B_WRITE_COMBINING_MEMORY` gives PBMT NC.
* **Fix:** new kernel helpers in `arch_memory_attr`:
  `riscv_dma_area_uncached(area, who)` calls `vm_set_area_memory_type(area,
  0, B_WRITE_COMBINING_MEMORY)` when the loader reported non-coherent DMA
  and Svpbmt (RISCV64VMTranslationMap::Protect() flushes each page's lines
  as it turns NC, so the zeroing done through the cached physical map is
  written back first); `riscv_cache_flush_physical_range()` (cbo.flush via
  the physical map), `riscv_dma_non_coherent()`, `riscv_soc_is_k1()`.
  `Stack::AllocateArea()` and `PhysicalMemoryAllocator` call the first
  right after `create_area()` (no-op on coherent SoCs: JH7110 unchanged).
  The xHCI driver flushes over `generic_io_vec` buffers of physical
  transfers before queueing and again after IN completions. Choice (a)
  over cbo maintenance around every hand-off: rings are polled/updated in
  place by both sides, which per-access cache ops would make fragile.
  NC memory is RVWMO main memory, so the existing `fence ow, ow` before
  doorbell writes still orders TRB stores. DMA stays below 2 GiB (DWC3
  reach) through the loader's `dmaLimit` reservation.
* **Traces (K1 only):** "K1: dma: <area>: area N mapped non-cacheable
  (Svpbmt NC): No error" for the first areas; "K1: usb: xhci version ...,
  N root ports", "root port N: PORTSC ...", "device enumerated: VID:PID
  ...", "HID attached: VID:PID handler N -> /dev/input/...".
* **Files:** `src/system/kernel/arch/riscv64/arch_memory_attr.cpp`,
  `headers/private/kernel/arch/riscv64/arch_memory_attr.h`,
  `src/add-ons/kernel/bus_managers/usb/Stack.cpp`,
  `src/add-ons/kernel/bus_managers/usb/PhysicalMemoryAllocator.cpp`,
  `src/add-ons/kernel/busses/usb/xhci.cpp`,
  `src/add-ons/kernel/drivers/input/usb_hid/Driver.cpp`.

## SpacemiT K1: M3 (Wi-Fi: AP6256 / BCM43456 on the RV2's SDIO slot)

### The RV2 Wi-Fi is on sdhci1 (0xd4280800), which the RV2 U-Boot DT leaves disabled and empty: bring it up from scratch (2026-12-08) — pending (m3b ran on the RV2 2026-12-08 without attaching, see the next entry; retest with m3c) — **0.7.1 status: confirmed on hardware (Orange Pi RV2, m3c: bwfm chip 4345 rev 9, DHCP)**
* **Seen (from the trees):** the DT Beacon boots with (Orange Pi
  `u-boot-orangepi` `v2022.10-ky`, `x1.dtsi`) has `sdhci1: sdh@d4280800`
  (`ky,x1-sdhci`, PLIC 100) with `status = "disabled"` and no board
  properties, so U-Boot never clocks it, muxes its pins or powers the
  module. The board facts are only in Orange Pi's vendor Linux DT
  (`linux-orangepi` `orange-pi-6.6-ky`, `x1_orangepi-rv2.dts`): 4-bit,
  non-removable, `no-mmc` + `no-sd`, `vqmmc-supply = <&dcdc_3>` (1.8 V max,
  always on), pins `pinctrl_mmc2` = GPIO15..20 in MUX_MODE1, pull-up, 1.8 V
  drive 2; `wlan-pwrseq` `regon-gpios = <&gpio 67 GPIO_ACTIVE_HIGH>`,
  `hostwake-gpios = <&gpio 66 ...>`; no `32k_out` pad (the 32 kHz LPO is on
  the board). Mainline's `k1-orangepi-rv2.dts` has no Wi-Fi node. Naming
  trap: in these DTs eMMC is `sdhci2` @ 0xd4281000 and the SD slot `sdhci0`
  @ 0xd4280000.
* **Fix (design):** `busses/mmc/sdhci_k1` gets a second module,
  `sdhci_k1/sdio/driver_v1` (m3b called it `sdhci_k1/sdio_v1`, see the next entry), with the MMC bus manager's SDIO hooks
  (`execute_buffer_command`, `set_sdio_irq_semaphore`, `enable_sdio_irq`,
  `power_cycle`). The SD module keeps them NULL, so the SD slot (boot
  volume) is driven exactly as before (no CMD5 probe there). The SDIO
  module attaches to a K1 node with `no-sd` + `no-mmc`, or to 0xd4280800 on
  an RV2 (root `xunlong,orangepi-rv2`, or `ky,x1` with "orangepi-rv2" in
  `model`) whatever its status. `init_driver` only stores the configuration;
  a thread started from `set_scan_semaphore` does the rest, so a K1 bus
  hang there cannot stop the device manager while it probes the boot disk
  (sdhci_k1 is a boot module):
  1. APMU 0xd4282858 (SDH1_CLK_RES_CTRL): gate bit 4 on, mux 0 (PLL1/6 =
     409.6 MHz) with divider field 1 (/2) = 204.8 MHz, FC bit 11 set and
     polled clear (<= 10 ms, as Linux `ccu_mix`), reset bit 1 = 1
     (released). Kept if already running. Only then is any SDHCI register
     read (a gated K1 peripheral can hang the bus).
  2. Pads GPIO15..20 = 0xd041 under the vendor function mask 0xff77 (MFPR
     at 0xd401e000 + (pin + 1) * 4). These pins are in no switchable IO
     power domain (Linux `pinctrl-k1.c`), so no AIB/ASAR unlock writes.
  3. CMD+DAT reset (no SRST_ALL by default; it was never proven safe on the
     K1), the Linux K1 reset quirks for a no-mmc host (PHY_FUNC_EN |
     PLL_LOCK, pad drive 4 + RX bias, pad clock on, OVRRD_CLK_OEN |
     FORCE_CLK_ON, TX internal clock), host control 2 1.8 V signalling
     (Linux `spacemit_sdhci_set_uhs_signaling()` sets SDHCI_CTRL_VDD_180 on
     every host without `no-sdio`), bus power 3.3 V bit, 400 kHz, card
     detect forced through the test level.
  4. WL_REG_ON (GPIO67) low 50 ms, high, wait 200 ms (K1 GPIO: GPSR/GPCR
     then GSDR, all write-1 registers, so other pins of the bank are never
     disturbed), then CMD52 I/O reset, CMD0, CMD8, CMD5 up to 25 x 20 ms;
     without an answer, one more power cycle (500 ms off), then one try with
     the other 1.8 V setting.
  CMD53 byte and block mode is PIO with any block size up to the
  capabilities' max block length; multi-block CMD53 sets the multi bit
  without auto CMD12; a CMD52 write to CCCR ABORT uses the SDHCI abort
  command type (spec 2.2.7). The card interrupt is polled: a host thread
  reads SDHCI status bit 8 every 1 ms while armed, masks it through the
  status enable and releases the bus manager's semaphore, as an ISR would
  (same idea as the VF2 Lite's dw_mmc polling); signal enable and PLIC 100
  stay off. The bus manager runs SDIO at 25 MHz = 20.48 MHz from 204.8 MHz.
* **Firmware/NVRAM:** the image's `brcmfmac43456-sdio.{bin,clm_blob,txt}`
  are used unchanged. Orange Pi ships an RV2 NVRAM
  (`orangepi-xunlong/firmware`, `nvram_ap6256.txt-orangepirv2`): the AP6256
  V1.4 file with one tuned 5 GHz power line (`maxp5ga0`); V1.4 differs from
  Beacon's V1.1 in RF tables, `ccode=DE` and `btc_mode`. Same 37.4 MHz
  crystal, so V1.1 should work; the RV2 file is not shipped (licence as
  unclear as V1.1). To try it, copy it to
  `/system/non-packaged/data/firmware/broadcomfullmac/brcmfmac43456-sdio.txt`.
* **Files:** `src/add-ons/kernel/busses/mmc/sdhci_k1/` (SdhciK1.{h,cpp},
  kernel_interface.cpp, new K1Board.{h,cpp}, Jamfile, README.md,
  THIRD_PARTY.md).

### A device-manager driver module name must end in "/driver_v1", or the module is never asked (2026-12-08) — cause confirmed on the RV2 (m3b), fix pending (m3c) — **0.7.1 status: ROOT CAUSE confirmed on hardware (Orange Pi RV2, m3c)**
* **Seen:** RV2 boot of m3b (13:01): SD boot, USB HID and the heartbeat all
  fine, but not one line from the new SDIO module: its `supports_device()`
  was never called, although the add-on file (also the boot module) exports
  it in `modules[]` and the FDT bus publishes the disabled sdhci1 node.
* **Why:** `device_node::_FindBestDriver()` lists candidates with
  `open_module_list_etc(path, "driver_v1")`, and `match_iterator_suffix()`
  in `module.cpp` keeps only names whose last component is exactly
  `driver_v1`. The second module was named `busses/mmc/sdhci_k1/sdio_v1`.
  A second driver module in one add-on works, but each name has to end in
  `/driver_v1`.
* **Fix:** renamed to `busses/mmc/sdhci_k1/sdio/driver_v1` (the module
  loader still finds it in the `busses/mmc/sdhci_k1` file by name prefix).
  Every `supports_device()` decision on a K1 SDHCI node is now traced
  (`K1: sdhci: sdio_v1 probe mmc@...: 0.0|0.8 (...)` with status,
  no-sd/no-mmc, sdh1 address and RV2-root results), as is
  `register_device`.
* **Files:** `src/add-ons/kernel/busses/mmc/sdhci_k1/SdhciK1.h`,
  `kernel_interface.cpp`.

## SpacemiT K1: M4 (wired Ethernet)

### K1 EMAC: OpenBSD's ISC smte(4) is a complete permissive driver; vendor U-Boot hands over with the MAC gated and in reset, and its DT lacks the IRQ (2026-12-08) — pending (image test-k1-m0-2026-12-08-m4, not yet on a board) — **0.7.1 status: confirmed on hardware (Orange Pi RV2, m4b)**
* **Seen (survey + trees):** drivers for the K1 EMAC exist in Linux mainline
  (`k1_emac`, GPL-2.0), the vendor kernels/U-Boot (GPL), RT-Thread
  (`eth-k1x-emac.c`, Apache-2.0) and **OpenBSD (`if_smte.c`, ISC, 2026)**;
  FreeBSD has only the DT bindings, NetBSD/Zephyr nothing. The RV2 vendor
  U-Boot DT (what an EFI OS gets) has only `ethernet@cac80000`
  `ky,x1-emac` with **no `interrupts`** (PLIC 131; eth1 = 133),
  `ctrl-reg 0x3e4`/`dline-reg 0x3e8` (APMU 0xd4282800), `tx-phase 90`/
  `rx-phase 73` (raw delay-line codes), `phy-mode "rgmii"`,
  `phy-reset-pin 110`, a PHY node claiming RTL8211F (`001c.c916`), and no
  MAC address (no ethernet aliases). The mainline RV2 DT says
  `rgmii-id`, MAC delays 0 and a Motorcomm YT8531. U-Boot's `emac_remove`
  runs before the OS (DM_FLAG_OS_PREPARE): reset asserted, clock gated.
* **Why it matters:** touching EMAC registers with the clock gated can hang
  the bus; an OS that relies on U-Boot's state or on the DT's IRQ fails.
* **Fix:** native ISC+MIT add-on `drivers/network/ether/k1_emac` based on
  smte: APMU EMACx_CLK_RES_CTRL bus clock (bit 0) on, reset (bit 1, 1 =
  released) pulsed and verified before any MAC access; RGMII select, TX
  clock from the PHY RX clock; IRQ 131/133 by address when the DT has
  none; PHY found by ID (YT8531 / RTL8211F / generic); vendor DT handled
  exactly as U-Boot does (delay-line codes, YT8531 delays at reset
  defaults), mainline DT as smte/ytphy do; YT8531 auto-sleep off; stable
  locally administered MAC hashed from the DT root when none is given;
  settings `k1_eth off`, `k1_eth_tx_delay`/`k1_eth_rx_delay`,
  `k1_eth_phy_delay keep`, `k1_eth_phy_reset off`, `k1_eth_mac`.
* **Files:** `src/add-ons/kernel/drivers/network/ether/k1_emac/*`,
  `src/add-ons/kernel/drivers/network/ether/Jamfile`,
  `build/jam/packages/Haiku`.

### K1 EMAC DMA: packed 16-byte descriptors share cache lines; map rings and buffers Svpbmt NC instead of cache maintenance (2026-12-08) — pending (image test-k1-m0-2026-12-08-m4) — **0.7.1 status: confirmed on hardware (Orange Pi RV2, m4b)**
* **Seen:** the EMAC descriptor is 16 bytes and the rings are contiguous
  (no skip field Beacon can rely on), so four descriptors share a 64-byte
  line; the K1 DMA does not snoop caches and takes 32-bit addresses inside
  the low-2-GiB DMA window.
* **Why:** flushing one descriptor's line can write stale CPU data over a
  neighbour the DMA just completed (U-Boot's x1_emac comments on the same
  hazard and uses uncached descriptors).
* **Fix:** one `B_32_BIT_CONTIGUOUS` area for both rings and all packet
  buffers, checked below 2 GiB and remapped non-cacheable with
  `riscv_dma_area_uncached()` (the M2 helper); the driver refuses to start
  DMA if that fails on a non-coherent SoC. Packets are copied in/out;
  `fence iorw,iorw` between descriptor fields, the OWN bit and MMIO.
* **Files:** `src/add-ons/kernel/drivers/network/ether/k1_emac/K1Emac.cpp`.

## SpacemiT K1: M5 (audio: Orange Pi RV2 headphone jack)

### K1 audio has complete permissive references: RT-Thread (Apache-2.0) for SSPA I2S + PDMA, OpenBSD smtiic (ISC) for I2C, NuttX es8388 (Apache-2.0) for the ES8323 (2026-12-08) — jack audio reported working on the RV2 (driver state of 13:21 inside image m3c, run 13:31; user confirmation in Netfarer pending); m5 adds only a probe trace — **0.7.1 status: confirmed on hardware (Orange Pi RV2: jack heard, m3c/m6)**
* **Seen:** the RV2 jack is an Everest ES8323 on I2C2 (0x11) fed by SSPA0
  (0xd4026000, a PXA SSP in PSP/I2S mode) with pdma0 request 21. The vendor
  U-Boot DT that Beacon receives has neither the codec nor i2s0 (the block
  only appears as a disabled spi0 "ky,x1-spi"); only the vendor Linux DT
  describes the audio card.
* **Why it matters:** the Linux drivers (vendor ky-snd-i2s.c, es8323.c,
  mmp_pdma_x1.c, i2c-x1.c) are GPL. RT-Thread's K1 BSP
  (bsp/spacemit/dm/audio, dma, i2c; Apache-2.0) covers the K1 SSPA, its
  clocks (APBC 0x80 audio mode, MPMU ISCCR1) and the mmp_pdma engine;
  OpenBSD's smtiic.c (ISC) is a small polled K1 I2C master; NuttX
  es8388.c (Apache-2.0) drives a register-compatible codec. Together they
  give a GPL-free driver.
* **Fix:** new add-on `drivers/audio/k1_audio` (Apache-2.0 as a whole):
  binds the 0xd4026000 node whatever its compatible/status, RV2 facts built
  in (pins GPIO84/85 mux 4, GPIO118-122 mux 3, codec 0x11, earphone switch
  GPIO79 high: also a USB VBUS line, never driven low), ISCCR1 for MCLK =
  256 fs (153.6 MHz x 16/200 at 48 kHz, x 147/2000 at 44.1 kHz, BCLK = MCLK/8
  = 32 fs), 32-bit FIFO word = one S16 stereo frame. Hardware bring-up runs
  on the first streaming ioctl (media server after login), never on the
  boot path; settings `k1_audio off`, `dma off`, `pins off`,
  `i2c_timing off`, `isccr_x2`, `swap_lr`, `codec_reg`.
* **Note:** RT-Thread programs ISCCR1 with half the vendor Linux MCLK
  (326/32600 at "64 fs"); the driver follows the Linux values (they match
  the card's mclk-fs 256) and logs the measured frame rate 2 s into a
  stream so a 2x clock error is visible (`isccr_x2 on` reproduces RT-Thread).
* **Files:** `src/add-ons/kernel/drivers/audio/k1_audio/*`,
  `src/add-ons/kernel/drivers/audio/Jamfile`, `build/jam/packages/Haiku`.

### K1 audio DMA on non-coherent memory: DMA straight over the multi_audio buffers, flushed per exchange; position from DSADR, no interrupt (2026-12-08) — first RV2 run plays (m3c, 13:31), measured-rate line not yet captured — **0.7.1 status: confirmed on hardware (Orange Pi RV2, m6: YouTube audio on the jack)**
* **Seen:** the media node writes the hmulti buffers through a cached
  user mapping; the K1 PDMA does not snoop caches and takes 32-bit
  addresses inside the low-2-GiB window.
* **Fix:** the buffers are one `B_32_BIT_CONTIGUOUS` area checked below
  2 GiB; the PDMA loops over it (cyclic ring of 4 KiB descriptors on a
  Svpbmt-NC page, `riscv_dma_area_uncached()`); at every
  `B_MULTI_BUFFER_EXCHANGE` the driver flushes (`riscv_cache_flush_physical_range()`,
  Zicbom) the buffer the node filled since the last exchange, one buffer
  period before the DMA reaches it. The play position is the channel's
  current source address (DSADR), polled with a snooze sized to the time
  left in the buffer, so no PLIC wiring is needed. PIO fallback thread for
  diagnosis. No copy and no bounce buffer.
* **Files:** `src/add-ons/kernel/drivers/audio/k1_audio/Engine.cpp`, `K1Pdma.cpp`.

### K1 HDMI audio needs the RCPU firmware: the ADMA is started through an RPMsg "startup" handshake with esos.elf (2026-12-08) — analysis, not implemented
* **Seen:** HDMI audio on the K1 goes through the "ADMA" (0xc0883800) into
  the RCPU audio SRAM (0xc08d0400) as IEC-958 subframes, with the HDMI
  audio enable bit at 0xc0400500 + 0x30. Both vendor Linux adma-ky.c and
  RT-Thread spacemit-snd-sspa.c boot the RCPU firmware (esos.elf,
  remoteproc + mailbox) and wait for "startup-ok" from its adma service
  before the first transfer.
* **Why it matters:** an OS that only has U-Boot's HDMI framebuffer cannot
  just program the HDMI audio registers; it needs remoteproc, mailbox and
  RPMsg first. The display driver is not the blocker.
* **Next step:** port the RT-Thread K1 rproc/RPMsg pieces (Apache-2.0),
  then the HDMI audio sink; or test whether the ADMA runs without the RCPU
  service.

### K1 EMAC first run on the RV2: MAC up, but no PHY answered on MDIO; set the RGMII/MDIO pads and wait 100 ms after the PHY reset (2026-12-08) — fix pending (image test-k1-m0-2026-12-08-m4b) — **0.7.1 status: ROOT CAUSE confirmed on hardware (Orange Pi RV2, m4b: MDIO pads + PHY settle)**
* **Seen (image m3c = m4 + Wi-Fi fix):** clock/reset, delay line and MAC
  registers fine (APMU ctrl 0x2007), PHY reset GPIO110 pulsed (pin was an
  input reading high), then every MDIO address 0-31 returned an empty ID
  (the MDIO engine completed, so the MAC side ran). U-Boot printed "RGMII
  interface" (its driver probed) but never used the network on this boot.
* **Why (two causes, not yet told apart on hardware):** (1) the RGMII/MDIO
  pads (eth0 GPIO0-14 function 1, GPIO110 function 0) are only set by
  U-Boot's pinctrl when its driver probes; an OS must not rely on that.
  (2) The vendor U-Boot waits only 15 ms after releasing the PHY reset;
  the mainline RV2 DT (YT8531) asks for 100 ms, and MDIO before that sees
  no PHY.
* **Fix:** the driver now writes the pinctrl_gmac0/1 pad values itself
  (MUX_MODE1 | EDGE_NONE | PULL_DIS | PAD_1V8_DS2 = 0x1041, function mask
  0xff77) and puts the reset pad in GPIO mode, waits at least 100 ms after
  the reset, and on an empty bus logs the raw PHYSID1 of all 32 addresses
  (ffff = nobody drives MDIO, 0000 = MDIO stuck low) and retries once with a
  50 ms + 300 ms pulse. Pad values, GPIO110 direction/level/pad before,
  during and after the pulse are logged. Setting `k1_eth_pads keep` skips
  the pad writes.
* **Files:** `src/add-ons/kernel/drivers/network/ether/k1_emac/K1Emac.{h,cpp}`,
  `kernel_interface.cpp`.

### K1 EMAC on the Orange Pi RV2: working (2026-12-08) — confirmed on hardware (image test-k1-m0-2026-12-08-m4b)
* Working on hardware 2026-12-08 13:56, m4b, DHCP OK; PHY is a Motorcomm
  YT8531 at MDIO address 1 (the vendor U-Boot DT's RTL8211F compatible is
  wrong); link 1000 full. The cause of the empty MDIO bus (previous entry)
  was the pads and/or the reset wait; m4b fixes both.
* Pitfall: the RV2 has two RJ45 jacks; only eth0 (ethernet@cac80000) is in
  the vendor U-Boot DT. The eth1 jack's PHY is powered by firmware and
  shows link LEDs and a switch link even though no OS driver runs it, so
  "link down" with a lit jack usually means the cable is in eth1. On the RV2, eth0 is the jack next to the HDMI connector.
* TODO (0.7.1): eth1 needs a DT node, pinmux GPIO29-43, PHY reset GPIO115
  and IRQ 133. *Done in the driver (next entry), pending an image test.*

### K1 EMAC: the Orange Pi RV2's second jack (eth1) is missing from the vendor U-Boot DT; add it from a built-in table on the RV2 only (2026-12-14) — confirmed on hardware (Orange Pi RV2, test-0.7.1-2026-12-14h: link 1000 full, DHCP, 64 MB over SSH, 0% loss; eth0 unchanged; Milk-V Jupiter still shows only eth0)
* **Seen:** the DT the RV2's SPI U-Boot hands to the OS has only
  `ethernet@cac80000`; eth1 (the jack farther from HDMI) is EMAC1 at
  0xcac81000 and is never attached. U-Boot does not mux its pads either.
* **Sources (survey):** Orange Pi vendor Linux `x1.dtsi` +
  `x1_orangepi-rv2.dts` (eth1: `ky,x1-emac`, reg 0xcac81000/0x420,
  interrupts 133, ctrl-reg 0x3ec, dline-reg 0x3f0, pinctrl_gmac1 =
  GPIO29-43 MUX_MODE1, `emac,reset-gpio` 115 active low, reset delays
  0/10000/100000 us, ref-clock-from-phy, delay line tx-phase 90 /
  rx-phase 73, phy-mode rgmii, phy@1); mainline Linux `k1.dtsi` +
  `k1-orangepi-rv2.dts` agree (IRQ 133, `spacemit,apmu` 0x3ec, mdio
  reset-gpios K1_GPIO(115), phy@1, YT8531); `ccu-k1.c` /
  `reset-spacemit-k1.c` give APMU_EMAC1_CLK_RES_CTRL bit 0 / bit 1.
  OpenBSD smte, RT-Thread and RenkuOS have nothing eth1-specific; FreeBSD
  and NetBSD have no K1 EMAC driver.
* **Fix:** on the RV2 only (`beacon_k1_board()`), when the DT has no node
  named `ethernet@cac81000`, `k1_emac_register_device()` for eth0's FDT
  node registers a second driver node (attribute `k1_emac/port` = 1) whose
  configuration comes from a built-in table with the values above
  (eth0's working vendor-DT path: pads, ≥100 ms PHY settle, YT8531
  handling). It publishes `/dev/net/k1_emac/1`, gets a MAC derived from the
  board like eth0 with the low bit set, and its failure leaves eth0 alone.
  A DT with its own eth1 node (mainline) attaches through the normal path;
  the Milk-V Jupiter never gets the built-in node. Settings: `k1_eth1 off`,
  `k1_eth1_mac`, `k1_eth1_tx_delay`, `k1_eth1_rx_delay` (the `k1_eth_*`
  ones now apply to eth0 only).
* **Lesson:** a board can have hardware its firmware DT omits; a small
  per-board table keyed on the DT root identity, used only when the DT
  has no node, adds it without touching other boards.
* **Files:** `src/add-ons/kernel/drivers/network/ether/k1_emac/kernel_interface.cpp`,
  `README.md`, `THIRD_PARTY.md`.

## SpacemiT K1: M6 (all RAM, restart and power-off)

### K1 low-DMA mode held back all RAM above 2 GiB: hold back only [dmaLimit, 4 GiB) and let Haiku's 32-bit restrictions do the rest (2026-12-08) — pending (image test-k1-m0-2026-12-08-m6) — **0.7.1 status: ROOT CAUSE confirmed on hardware (Orange Pi RV2, m6: ~8 GB seen, Netfarer + YouTube, no OOM)**
* **Seen (RV2, 8 GB, 13:34):** Netfarer start -> "low resource memory", then a
  kernel page fault (read of 0xffffffc080000000, no area there) and KDL. The
  kernel had < 2 GB: the loader's M0 low-DMA mode marked every byte at or
  above 2 GiB as allocated.
* **Why it was not needed:** K1 DRAM is 0-2 GiB plus 4 GiB and up (2-4 GiB is
  the MMIO hole; EFI map and DT memory nodes agree). Every K1 bus has an
  identity 0-2 GiB DMA window (vendor `ky-dram-bus` dma-ranges). Haiku's
  32-bit restrictions (B_32_BIT_FULL_LOCK/CONTIGUOUS, DMAResource
  high_address UINT32_MAX) stop at 4 GiB, so with no RAM in 2-4 GiB every
  32-bit allocation is already below 2 GiB. All K1 DMA users (USB stack
  areas, xhci TD buffers, usb_disk bounce buffers, k1_emac, k1_audio) are
  32-bit; sdhci_k1 is PIO through the physical map.
* **Fix:** the loader holds back only RAM in [dmaLimit, 4 GiB) (0 bytes on
  the K1), so the guarantee "32-bit = DMA-reachable" survives a board with
  RAM in that range. K1 trace lines with RAM total, usable, the policy and
  the physical-map range (loader), and what the kernel's page allocator got
  (vm init end). The physical map already covered all RAM (lowest to
  highest RAM byte); the faulting address is KERNEL_BASE + 2 GiB, a dynamic
  kernel area, not the physical map: most likely a stale reference after
  low-memory handling, not proven (ip unreadable on the noisy serial).
* **Files:** `src/system/boot/platform/efi/arch/riscv64/arch_mmu.cpp`,
  `src/system/kernel/arch/riscv64/arch_vm.cpp`.

### K1 restart/power-off: the RV2 vendor OpenSBI has no system-reset device; write the P1 PMIC over TWSI8, SoC watchdog as fallback (2026-12-08) — pending (image test-k1-m0-2026-12-08-m6) — **0.7.1 status: ROOT CAUSE confirmed on hardware (Orange Pi RV2, m6: restart and power-off work)**
* **Seen (RV2):** shutdown reached "file systems unmounted, restarting", then
  nothing until a manual reset. SBI SRST returns on the vendor OpenSBI 1.3
  (its lib/utils/reset has no SpacemiT driver; upstream OpenSBI added
  `fdt_reset_spacemit_p1` only in 2026). OpenBSD's smtpmic(4) commit notes the
  same for K3 firmware and overrides SRST.
* **Facts:** SpacemiT P1 (spm8821) at I2C address 0x41 on TWSI8
  (0xd401d800, pads PWR_SCL/PWR_SDA). PWR_CTRL2 0x7e: bit 1 SW reset, bit 2
  SW shutdown (Linux spacemit-p1-reboot, OpenBSD smtpmic, OpenSBI, vendor
  U-Boot). The vendor U-Boot's `reset` also sets bit 2 of the "alive"
  register 0xab (SYS_REBOOT_FLAG) first. APBC_TWSI8_CLK_RST (APBC 0x20) is
  write-only and reads 0 (Linux ccu-k1.c): write 0x3. SoC watchdog
  0xd4080000: unlock 0xbaba/0xeb10 at 0xb0/0xb4 before each write, WSR 0xc0
  = 0, WMR 0xbc = 1 (256 Hz ticks), WMER 0xb8 = 3, WCR 0xc8 = 1, MPMU_APRR
  (0xd4051020) bit 4 lets it reset the chip; clocks MPMU_WDTPCR 0x200 bits
  0-1, reset bit 2.
* **Fix:** `arch_k1_restart.cpp` (ISC AND MIT; polled TWSI master from
  OpenBSD smtiic.c via Beacon k1_audio) runs right before SRST with
  interrupts off: P1 read-modify-write (3 attempts, 1 s wait), then on a
  restart the watchdog (2 s), then SRST as before. Registers are mapped at
  boot; no I2C traffic at boot. Settings `beacon_k1_no_pmic`,
  `beacon_k1_no_wdt`. JH7110 path unchanged.
* **Traces:** "K1: restart: paths: ...", "K1: restart: P1 PWR_CTRL2 = 0x..,
  writing 0x.. (SW reset|SW shutdown)", failures name the step.
* **Files:** `src/system/kernel/arch/riscv64/arch_k1_restart.cpp`,
  `arch_cpu.cpp`, `Jamfile`.

## SpacemiT K1: M7 (GPU, IMG BXE-2-32)

### K1 GPU (IMG BXE-2-32): power domain first, or the SoC bus hangs (pending, K1 M7) — **0.7.1 status: confirmed on hardware (Orange Pi RV2, m7: powervr_test all checks passed)**

* **Seen (others):** reading the K1 GPU registers (0xcac00000) while the APMU
  GPU power domain is off hangs the SoC bus until a power cycle (NoBlobs
  Imagination_BXE-2-32 docs, experiment E004). U-Boot leaves the domain as it
  finds it.
* **Fix:** `powervr_jh7110` (K1 path, `PowerVRDeviceK1.cpp`) powers the
  domain (APMU+0xd0: SLEEP1, then SLEEP2, then isolation release, ~20 us
  apart; APMU+0xf0 bit 0 = on), turns on the pll1 tap in MPMU_ACGR, sets
  gpu_clk (APMU+0xcc: gate 4, mux 20:18, divider 14:12, FC 15), releases
  reset bit 1, and only then reads CORE_ID. All on the first `open()`, never
  at boot; every write traced before and after; `k1_gpu false` switches it
  off. Expected CORE_ID 0x0024001d003400b6.
* **Files:** `src/add-ons/kernel/drivers/gpu/powervr_jh7110/PowerVRDeviceK1.cpp`.

### K1 GPU sees high RAM 2 GiB lower than the CPU (pending, K1 M7) — **0.7.1 status: confirmed on hardware (Orange Pi RV2, m7)**

* **Seen:** the K1 puts RAM above 2 GiB at CPU physical 0x1_0000_0000; the
  GPU/VPU/DPU interconnect (vendor x1.dtsi `dram_range1`) maps bus
  0x8000_0000.. to CPU 0x1_0000_0000.. (the IMG DDK's `phys_cpu2gpu()` in
  img-rogue/ky/sysconfig.c subtracts 0x8000_0000 at or above 4 GiB).
  Physical addresses put into GPU page tables unchanged would point the GPU
  at the wrong RAM (or at I/O) for any client page above 4 GiB.
* **Fix:** `PowerVRDevice::BusAddress()` (identity on the JH7110) is applied
  where client pages enter the GPU MMU (`map_buffer()`); firmware memory,
  page tables and parameter-buffer pages are 32-bit allocations, which the
  M6 DMA-limit policy keeps below 2 GiB, where bus = CPU address.
* **Files:** `powervr_jh7110/driver.cpp`, `PowerVRDevice.h`,
  `PowerVRDeviceK1.cpp`.

### BXE-2-32 vs BXE-4-32: read the features from the firmware header (pending, K1 M7) — **0.7.1 status: confirmed on hardware (Orange Pi RV2, m7)**

* **Seen:** the 0.7 driver hard-codes a BXE-4-32 device description. Decoding
  the feature bits in both firmware images (rogue_36.29.52.182_v1.fw vs
  rogue_36.50.54.182_v1.fw, header layout as Linux `pvr_fw_get_device_info()`)
  shows the BXE-2-32 lacks `tpu_dm_global_registers` and
  `tpu_cem_datamaster_global_registers`, has 2 ISP IPP pipes (4), 8
  partitions (10), 2 ISP tiles in flight (4), a smaller common store, and
  BRN 63553 only (the BXE-4-32 also has 71242). Everything else, including
  the MIPS firmware processor, LAYOUT_MARS, phys_bus_width 36, SLC 16 KB, 1
  cluster and FW 1.1 build 6976702, is the same. Mesa 26.2.8's bxe-2-32.h
  agrees (Mesa needs no change; both cores are "non-conformant", run with
  PVR_I_WANT_A_BROKEN_VULKAN_DRIVER=1 as on the JH7110).
* **Fix:** `pvr_device_desc_init_bxe_2_32()`: the BXE-4-32 description without
  `tpu_dm_global_registers` (the compute stream's `tpu_tag_cdm_ctrl` word is
  then not expected), 2 ISP IPP pipes.
* **Files:** `powervr_jh7110/rogue/pvr_stream.cpp/.h`, `driver.cpp`.

### Svpbmt: B_UNCACHED_MEMORY is not uncached RAM on the K1 (note, K1 M7)

* **Seen:** `riscv_pte_memory_type_bits(B_UNCACHED_MEMORY)` returns 0 (PMA,
  so cached for RAM) on purpose; only `B_WRITE_COMBINING_MEMORY` gives
  Svpbmt NC. A driver that maps client RAM "uncached" with
  `B_UNCACHED_MEMORY` silently gets a cached mapping on a non-coherent SoC.
* **Fix:** `powervr_jh7110` maps `POWERVR_BUFFER_UNCACHED` buffers with
  `vm_set_area_memory_type(..., B_WRITE_COMBINING_MEMORY)` (as
  `riscv_dma_area_uncached()` does) and drops the flag (cached + synced)
  without Svpbmt. MMIO stays on plain mappings (NC is idempotent main
  memory, wrong for registers).
* **Files:** `powervr_jh7110/PowerVRDeviceK1.cpp`, `driver.cpp`.

## SpacemiT K1: M8 (HDMI audio)

### K1 HDMI audio does NOT need the RCPU firmware: esos.elf's adma service only forwards the ADMA interrupt (2026-12-08) — analysis; driver pending (image test-k1-m0-2026-12-08-m8, not yet on a board) — **0.7.1 status: ROOT CAUSE confirmed on hardware (Orange Pi RV2, m8: HDMI audio heard, no RCPU firmware)**
* **Seen:** vendor Linux `adma-ky.c` and RT-Thread `spacemit-snd-sspa.c`
  boot the RCPU firmware `esos.elf` (remoteproc, mailbox, RPMsg) and wait for
  "startup-ok" from its `adma-service` before starting the HDMI audio DMA
  ("ADMA", 0xc0883800). This looked like a hard dependency (M5 entry above).
* **Why:** the esos.elf RT-Thread embeds (sha256 d643349c...8f9f, from
  Bianbu's /lib/firmware) is not stripped. Its `rpmsg_endpoint_cb` on
  "startup" writes 1 to 0xc0883880 (ADMA interrupt enable), registers RCPU
  IRQ 55 and replies "startup-ok"; `adma_irq_handler` reads and clears
  0xc08838a0 (interrupt status) and, for bit 0, a thread sends "#". Nothing
  else in esos touches the ADMA, HDMI SSPA, HDMI TX or HDMI audio clock (its
  embedded DT has no such nodes). Apache NuttX's RCPU port names IRQ 55
  `SPACEMIT_K1X_RCPU_IRQ_HDMI_ADMA`. So the ADMA interrupt is wired to the
  RCPU only, and the RCPU is a period-interrupt forwarder; ADMA, SSPA,
  clocks and the TX enable bit are all programmed by the application CPU in
  both reference drivers.
* **Fix:** program the path from the AP and poll the ADMA's live source
  address (SAR at +0x10, Marvell TDMA layout) for the position. The AP must
  do what the remoteproc driver's prepare step did as a side effect: audio
  power domain (APMU+0x378 hardware mode, status APMU+0xf0), PLL1 audio taps
  (APB_SPARE2 bits 10/11), audio_clk gate + audio subsystem out of reset
  (APMU+0x14c bits 12; 0,2,3) while ESOS_BOOTUP (0xc088c030) stays 0 so the
  RCPU core never runs, AON clocks (0xc088c02c = 0xff), then the HDMI audio
  clock 0xc0882044 = 24.576 MHz / 512 = 48 kHz (value 0x1ff7). No N/CTS or
  audio infoframe registers exist in either reference driver: only HDMI TX
  0x30 bit 0. Samples go through the 15 KiB audio SRAM (0xc08d0400) as
  32-bit words: S16 << 8, V bit 24, C bit 26 in frames 25 and 32, even
  parity bit 27 over bits 26..0 (vendor; RT-Thread's parity also covers bits
  30/31), block start bit 30, present bit 31.
* **Files:** `src/add-ons/kernel/drivers/audio/k1_audio/K1Hdmi.cpp`,
  `K1HdmiRegs.h`, `Engine.cpp` (HDMI feeder thread, output selector).

### K1: touch the audio subsystem only when the HDMI TX is clocked and the audio domain is up; firmware licence avoided (2026-12-08) — pending (image m8) — **0.7.1 status: confirmed on hardware (Orange Pi RV2, m8)**
* **Seen:** registers in a powered-off or gated K1 block hang the bus
  (M1/M7). The HDMI audio path spans three domains: display (HDMI TX,
  0xc0400500), audio (0xc088xxxx, 0xc08dxxxx) and APMU.
* **Fix:** read APMU 0x1b8 (HDMI mclk gate bit 0, reset bit 9) before any
  HDMI TX access, power the audio domain and release its clock/reset before
  any 0xc088xxxx access, and trace the next block before touching it. If
  HDMI cannot come up, k1_audio falls back to the headphone output so the
  media node stays usable. Not booting esos.elf also means Beacon needs no
  vendor firmware blob: esos.elf carries no licence text (RT-Thread's
  README asks to "confirm the vendor firmware redistribution terms").
* **Files:** as above.


## SpacemiT K1: M9 (0.7.1: the K1 work on the 0.7 tree, one card for four boards)

### One GPT card for the JH7110 and K1 boards (2026-12-08) — **confirmed on hardware** (0.7.1/0.7.1b boot on the Orange Pi RV2 and on a JH7110 board)
* **Seen:** K1 vendor U-Boot finds its boot partition by GPT partition
  *name* (`bootfs`, `k1x.c _load_env_from_blk()`), so the K1 needs GPT;
  0.7's JH7110 card was MBR.
* **Fix:** build/scripts/beacon-gpt-image.py turns the finished MBR image
  into a GPT card with the same entry numbers and physical order: p1 ESP
  (GPT name `bootfs`: EFI loader, `uEnv.txt`, `env_x1.txt`, `env_k1-x.txt`,
  `env_k1x.txt`, `fdt/`), p3 the VF2 FAT (`vf2_uEnv.txt`, StarFive U-Boot
  `bootpart=3`), p2 BFS last. The JH7110 vendor U-Boots (StarFive SDK
  2021.10 and the Orange Pi 2021.10 fork) come from StarFive's tree, whose
  own Debian cards are GPT and whose `bootpart=3` is the GPT "image"
  partition, so GPT is expected to work there; not yet tried on a JH7110
  board.

### Fill the card on a GPT disk: move the backup header (2026-12-08) — **confirmed on hardware** (Orange Pi RV2: beacon_growfs "done: the boot volume fills the card", /boot 29.0 GiB; JH7110 board: p2 29G)
* **Seen:** beacon_growfs only knew MBR; on a GPT card the backup header
  sits at the end of the *image*, not of the card, and the BFS entry cannot
  grow past `last_usable_lba`.
* **Fix:** src/bin/beacon_growfs.cpp: for a GPT disk whose last partition
  is the boot BFS, it writes a new backup entry array + header at the end of
  the card, then the primary header (new `last_usable_lba`,
  `alternate_lba`, entry 2 end, CRCs), then the protective MBR size.

### K1 board identification and per-board tables; unknown K1 boards fail safe (2026-12-08) — pending (Jupiter untested)
* **Seen:** several K1 drivers keyed on RV2 facts (Wi-Fi power pin GPIO67,
  ES8323 codec on TWSI2, P1 PMIC) or on the RV2 root compatible only.
* **Fix:** arch/riscv64/arch_k1_board.cpp reads the DT root once
  (`beacon_k1_board()`: Orange Pi RV2, Milk-V Jupiter, unknown). sdhci_k1
  has an RV2 and a Jupiter Wi-Fi table (Jupiter: power GPIO67 + WL_REG_ON
  GPIO116, vendor DT k1-x_milkv-jupiter.dts); k1_audio uses the ES8323 jack
  only on the RV2 (HDMI everywhere); the P1 restart path runs only on the
  RV2/Jupiter. dwc3_k1 (hub/VBUS GPIOs) and k1_emac (reset GPIO, phases,
  PHY address) already take their facts from the DT.

### K1 diagnostics off by default (2026-12-08) — pending
* Heartbeat (`BEACON_K1_DIAG_HEARTBEAT`) and the bring-up traces
  (`BEACON_K1_DIAG_TRACE`, beacon_k1_diag.h) default to 0; each K1 driver
  prints one summary line and errors, and `verbose on` in its settings file
  (`k1_verbose on` for powervr_jh7110) brings the traces back.

### Milk-V Jupiter first boot (RV2 m8 card): U-Boot env import and an early loader fault (2026-12-08) — analysis; fixes pending
* **Seen** (serial log `jupiter_2026-12-08_first-boot.log`, CP2102, ~30 %
  garbled): vendor U-Boot "2022.10spacemit", 16384 MB DDR, SD "Card did not
  respond to voltage select! -110", mmc_init -95, "Cannot find blk
  device", "can not get available blk dev", then `## Error: "autoboot" not
  defined` at the prompt.
* **Why autoboot was undefined:** the SpacemiT U-Boot (board/spacemit/k1-x/
  k1x.c, `import_env_from_bootfs()` from `board_late_init()`) loads
  `env_<CONFIG_SYS_CONFIG_NAME>.txt` (`env_k1-x.txt` on the Jupiter) from the
  GPT partition **named** `bootfs`, and only after `mmc_init()` of the boot
  device worked. Here the SD did not initialise, so no env file was read;
  the environment in use on this board has `bootcmd=run autoboot` but no
  `autoboot` (SpacemiT's default env defines it in k1-x.env; Milk-V's
  build or a saved env evidently does not). Our env files
  define both, so with a working SD init the card autoboots. The SD init
  failure is a firmware/card matter (the RV2 shows the same on some cold
  boots); `mmc dev 0` at the prompt worked on retry.
* **The fault:** booted by hand (`load mmc 0:1 ${kernel_addr_r}
  EFI/BOOT/BOOTRISCV64.EFI; bootefi ${kernel_addr_r} ${fdtcontroladdr}`), the
  loader got to `main()`, printed the GPT of the card, and trapped in
  U-Boot's handler right after "Partition::Scan(): scan child ..." /
  "check for partitioning_system: GUID Partition Map", i.e. while the GPT
  module probed the first child partition. On the RV2 the same card goes on
  to Intel/Intel Extended, mounts BFS and loads the kernel. The reloc-
  adjusted EPC was negative (not U-Boot code), so the PC was in the loader;
  TVAL read as zeros. **So it is a loader fault, not the kernel.** Root
  cause not known yet (the log is too garbled to name the function).
* **Not the cause (checked):** RAM size. The vendor U-Boot caps `ram_top`
  at 2 GiB on 8 GB and 16 GB boards alike (`board_get_usable_ram_top()`),
  so the loader's EFI allocations land in the same 0-2 GiB range on the RV2
  and the Jupiter; banks are 0-2 GiB + 4-18 GiB, which the K1 low-DMA and
  physMap code handle (span 18 GiB in a 256 GiB kernel space). The Jupiter
  U-Boot DT root is `compatible = "spacemit,k1x", "riscv"`, model
  `"Milk-V Jupiter"`, which the K1 detection (loader) and board id (kernel)
  match; uart0/PLIC/CLINT/timebase nodes are the same as the RV2's.
* **Fix (0.7.1 tree, pending):** (1) a loader trap handler on the K1
  (src/system/boot/platform/efi/arch/riscv64/arch_dtb.cpp,
  `beacon_loader_trap_install()`): on a fault before the kernel's stvec it
  prints scause (named), sepc, stval, ra, sp, satp, the loader image base
  and sepc/ra as `loader+offset` three times, on its own stack. ImageBase
  is ELF address 0, so `addr2line -f -e boot_loader_efi <offset>` names
  the function. (2) A run-time trace switch: `setenv bootargs beacon_trace`
  before `bootefi` (U-Boot passes bootargs as the EFI load options); the
  loader turns on its K1 trace lines and the trap handler on any board, and
  passes `beacon_trace true` to the kernel as a safe mode setting, which
  turns on the kernel's K1 trace lines (`gBeaconK1Trace`,
  beacon_k1_diag.h). No rebuild needed for bring-up logs.

### K1 USB on the Orange Pi RV2: no devices since 15:15 on 2026-12-08: the onboard GL3510 hub is electrically absent, not a 0.7 software change (2026-12-08, 0.7.1b/0.7.1c) — analysis; physical check pending
* **Seen:** 0.7.1 and 0.7.1b on the RV2: Ethernet, desktop, timers fine;
  listusb shows only the XHCI RootHub, on every port the user tried.
* **First theory, disproven:** 0.7.1b waited 300 ms (and 1000 ms via the
  `vbus_delay_ms` setting) for hub/VBUS before the xHCI starts, on the
  idea that the removed bring-up prints had been a hidden delay. No
  change on the board. The longer default wait is harmless and kept.
* **Read from the live board** (read-only /dev/misc/mem): xHCI running
  (USBCMD 0x0d, USBSTS 0, IMAN IE=1, ERST/ERDP set), both root ports
  PORTSC 0x000002a0 (powered, link RxDetect, **no connect**), DWC3
  GDBGLTSSM USB 3 state RxDetect, GCTL/GUSB2PHYCFG/GUSB3PIPECTL/USB 2 PHY
  exactly the values dwc3_k1 logs it wrote and the same as the working
  m6 boot; GPIO79 and GPIO123 (hub power + VBUS) output high with pads in
  GPIO function. Nothing is on either root port: the onboard hub, which
  should always connect, does not even present a receiver. Interrupts are
  not the problem (no change was ever pending), and the PLIC is fine.
* **History from the serial logs:** m6 (14:20) and m7 (14:26, 14:33,
  including one boot right after a PMIC power-off) enumerated the GL3510
  halves (05e3:0610/0620) plus keyboard and mouse. After the 14:49
  power-off the card and the serial adapter went to the Milk-V Jupiter
  and a JH7110 board; **every RV2 boot since shows no hub**: m8 at 15:15
  (whose xHCI still printed every root port change: none), 0.7.1, 0.7.1b,
  and 0.7.1b with `k1_audio off`. m8 changed only k1_audio/audio_output.
  The USB sources of the 0.7.1 tree match the working k1-m0 tree apart
  from trace gating.
* **Conclusion so far:** a physical or board-state cause around 14:50
  (hub power, cabling, power supply, or a PMIC rail that only a full
  unplug resets), not the software. Test: unplug the RV2 fully for
  30 s; boot the m7 card (known good). If m7 also shows no hub, it is
  hardware.
* **Diagnostic added (0.7.1c):** dwc3_k1 prints a one-line status every
  second for 12 s after bring-up (`K1: usb: poll Ns: PORTSC … (ccs, pp,
  pls), USBCMD, USBSTS (eint, pcd), IMAN, LTSSM, GPIO79, GPIO123`);
  `status_poll off` in kernel/drivers/dwc3_k1 turns it off. File:
  src/add-ons/kernel/busses/usb/dwc3_k1/dwc3_k1.cpp.
* **Lesson for other ports:** before diffing drivers, read the port and
  link registers on the live board; "no connect on any root port,
  including the onboard hub" points at hardware, not the stack.

### /dev/misc/mem writes hang the calling thread on RISC-V (2026-12-08) — confirmed on hardware (Orange Pi RV2), not fixed
* **Seen:** writing a register through /dev/misc/mem (dd or perl syswrite)
  never returns: the thread spins at 100 % in the kernel and ignores
  kill -9; only a restart clears it. Reads work.
* **Why (likely):** mem.c maps the target page with B_WRITE_AREA only. A
  RISC-V PTE with W=1 and R=0 is a reserved encoding, so the store faults,
  the fault handler sees a writable area and retries forever.
* **Fix (not applied yet):** map with B_READ_AREA | B_WRITE_AREA in
  mem_write (src/add-ons/kernel/drivers/misc/mem.c), and/or have the RISC-V
  translation map add R whenever W is asked for.

## SpacemiT K1: video codec (Arm China Linlon v52_v76 VPU, 0.7.1)

### K1 VPU firmware: tag v2.0.4 is older than the branch head; ship c77a9486 (2026-12-09) — packaging only
The SpacemiT `k1x-vpu-firmware` repository (BSD-3-Clause) has the tag
`v2.0.4` and all `k1-bl-v2.1/v2.2.x-release` tags on commit 144f5fd
(2024-08-29, "v2.0rc4"), while the branch `k1-bl-v2.2.y` head c77a9486
(2026-10-27) carries a newer `hevcdec.fwb` (218880 -> 218752 bytes) and
`jpegdec.fwb`. Beacon ships the c77a9486 files (all 16, 4.3 MB, 1.5 MB in
the hpkg) in `k1x_vpu_firmware` at
`/boot/system/data/firmware/linlon-v52_v76-80-2/`, with the licence and
sha256s in PROVENANCE. The repo's `debian/copyright` is an unfilled
template, so the repo-level LICENSE governs. Fetch only these files with a
shallow, blob-filtered, sparse checkout (`git clone --filter=blob:none
--no-checkout --depth 1`, `git sparse-checkout set --no-cone`).
Files: `build/jam/packages/K1xVpuFirmware`,
`data/beacon/k1x_vpu_firmware/PROVENANCE`.

### K1 VPU bring-up: power domain APMU+0xa8 (status APMU+0xf0 bit 1), clock/reset APMU+0xa4, then the mvx core reset (2026-12-09) — confirmed on hardware (RV2, image 09b)
The VPU has no node in the vendor U-Boot DTs (RV2 `x1.dtsi`, Jupiter
`k1-x.dtsi`) or in mainline `k1.dtsi`, so `linlon_k1` is a legacy driver
that attaches from `riscv_soc_is_k1()`; on the JH7110 it publishes
nothing. Bring-up runs at the first open of `/dev/video/linlon/1`, never at
boot:
1. power domain SPT_PD_VPU: APMU+0xa8 |= SLEEP1 (bit 2), then SLEEP2
   (bit 3), then isolation release (bit 1), ~20 us apart; wait for
   APMU+0xf0 bit 1 (vendor x1-pm_domain.c order; the GPU domain at +0xd0
   uses the same bits with status bit 0). No VPU register is read before
   that bit is set: a K1 block accessed while its domain is off hangs the
   bus (see the GPU entry above);
2. MPMU_ACGR bit 14 (pll1_d3_819p2) on; APMU+0xa4: reset (bit 0) low, gate
   (bit 3) on, mux bits 12:10 = 2 (819.2 MHz), divider bits 15:13 = 0, FC
   bit 21, wait for FC to clear, reset bit 0 high (mainline ccu-k1.c /
   reset-spacemit-k1.c; Linux mvx sets 819.2 MHz);
3. read register 0x00: product 0x5662/0x5663 = v52_v76, revision bits
   15:8 (80), patch bits 7:0 (2), which name the firmware folder
   `linlon-v52_v76-80-2`;
4. core reset as Linux `reset_hw()`: RESET (0x50) = 1, wait until CORELSID
   (0x10) reads 0xf per core (all LSID slots free), CLKFORCE (0x24) = 0.
   Beacon bounds the wait (100 ms).
The last close puts the VPU back into reset (domain and clock stay on, as
for the GPU). Off switch: `k1_vpu false` in
`~/config/settings/kernel/drivers/linlon_k1`. Test: `linlon_test info`.
Files: `src/add-ons/kernel/drivers/video/linlon_k1/{driver.cpp,k1_vpu_power.cpp}`.

### K1 VPU decode core: what the Linlon (mvx) firmware needs from a host that is not Linux (2026-12-09) — confirmed on hardware (RV2, image 09b)
Porting the GPL-2.0 Linux mvx driver (the only driver for this VPU) to a
kernel without the Linux DMA API showed these rules, which any port needs:
* **Firmware image.** The whole `.fwb` file from byte 0 (header included,
  `rasc_jmp` is the first instruction) up to `text_length` goes to VPU VA
  0x1000 of every core region (protocol v3: core n at n * 16 MiB, 1 MiB
  long), executable, the same pages for all cores. BSS: one page per bit
  of `bss_bitmap[0..bss_bitmap_size)` from `bss_start_address`; pages inside
  `[master_rw_start, +master_rw_size)` are shared by all cores, other set
  bits get private pages per core. All 16 SpacemiT files are protocol 3.5
  (`r0p0-00eac0`); h264dec: 67 text pages, 12 private + 24 shared BSS.
* **Page tables.** PTE = attr << 30 | (bus >> 12) << 2 | access (40-bit
  bus addresses); L1 entries are attr 0 / access read-only; reserved but
  unbacked pages map the dummy bus address 0x1000 with access 0, and a VA
  that already holds a non-zero address counts as taken (the firmware's
  RPC allocator walks past taken ranges on that). MMU_CTRL of the LSID =
  PTE(attr 0, L1 bus address, read-write).
* **Bus addresses on the K1:** RAM below 2 GiB is seen 1:1, RAM from 4 GiB
  up 2 GiB lower (`phys_cpu2vpu()`); RAM at 2..4 GiB would alias, so refuse
  it. Everything the VPU reads by DMA (tables, firmware, queues) must be
  non-cacheable or flushed: Beacon maps it Svpbmt NC, so no `dma_sync` is
  needed; fences (`fence rw,o`) sit before every register write.
* **Start sequence** (Linux `fw_initial_setup()`): SET_OPTION watchdog 0,
  JOB {cores, frames 1}, GO, PING; every request is followed by IRQHOST = 1
  on the LSID and a job-queue add. SET_OPTION, GO/STOP and FLUSH answers
  each decrement a pending count; the stream is up when it reaches 0 and
  STATE_CHANGE said running. JOB_DEQUEUED must be answered with a new JOB.
  Two IDLE messages in a row: send SWITCH; protocol 3.1+ also wants
  IDLE_ACK after every IDLE.
* **Frame buffers** are only handed over after FRAME_ALLOC_PARAM (planar
  width/height, e.g. 1920x1088) and SEQUENCE_PARAMETERS (planar buffer
  count), and after the OUTPUT_FLUSH the host sends on SEQUENCE_PARAMETERS
  has been answered.
Beacon's port bounds every wait (Linux polls `TERMINATE` forever), resets
the cores if an LSID does not terminate before freeing its memory, and
guards against an interrupt storm on PLIC 74. Host check:
`tools/linlon_host_test.cpp` (33074 checks of tables, firmware mapping and
queue wrap-around against these rules, with the real firmware files).
Files: `src/add-ons/kernel/drivers/video/linlon_k1/{linlon_mmu,linlon_fw,linlon_hw,linlon_session,linlon_pool}.cpp`.

### K1 VPU streaming ioctls share the wave511 contract (2026-12-09) — confirmed on hardware (RV2, image 09b)
`linlon_ioctl.h` version 2 (MIT) keeps the calls, structures and flag
values of `wave511_ioctl.h` version 7 (STREAM_OPEN, FEED, DECODE,
GET_FRAME, GET_FRAME_PLANES, FLUSH, INFO; phases, SF_* and frame flags),
so one FFmpeg wrapper shape serves the JH7110 and the K1. The Linlon
firmware decodes on its own, so DECODE only waits; bitstream goes in 8
slots (one FEED fills at most one), PTS travel in `user_data_tag`, which
the firmware copies from bitstream to frame buffers. Test:
`linlon_test decode clip.h264 --compare clip.framecrc` (ffmpeg framecrc
with `-pix_fmt nv12`).
Files: `src/add-ons/kernel/drivers/video/linlon_k1/linlon_ioctl.h`,
`src/bin/linlon_test/linlon_test.cpp`.

### K1 VPU on the Orange Pi RV2: bit-exact for every codec tried; 1080p at 92-95 fps through FFmpeg (2026-12-09) — confirmed on hardware (RV2, image 09b)
`linlon_test` against ffmpeg's software framecrc (`-pix_fmt nv12`), all
pictures matching:
| Clip | Pictures | linlon_test | FFmpeg (h264/hevc/vp9_linlon) |
|---|---|---|---|
| H.264 1280x720 | 120/120, 150/150 | 102-104 fps | 196 fps |
| H.264 1920x1080 | 120/120 | 47.3 fps | 94-95 fps |
| HEVC 1920x1080 | 120/120 | 47.4 fps | 92-93 fps |
| VP9 1920x1080 (libvpx) | 60/60 | 46.2 fps | 92-94 fps |
| VP8 1280x720 (libvpx, IVF) | 60/60 | 95.3 fps | (no wrapper) |
Also matching: FLUSH + restart (seek), GET_FRAME_PLANES (NV12 and I420),
non-cacheable frames, 4 KiB feeds, 20 stream starts in a row, the polling
fallback (`k1_vpu_irq false`), and in FFmpeg a 720p -> 1080p resolution
switch inside one stream (new hardware stream, no software). The firmware
is running 20-51 ms after STREAM_OPEN; HW id 0x56635002 (v52_v76 r80p2),
2 cores, 4 LSIDs.
**The VPU is not the limit at 47 fps.** In `linlon_test` the 1080p rate
stayed at 47 fps whatever the VPU clock (409.6 MHz = 819.2 MHz), queue
depth, feed size or interrupt mode, which first looked like a memory
bandwidth limit. The FFmpeg wrapper on the same board and clips does
twice that. It feeds one packet (one access unit, marked END_OF_FRAME)
per FEED and looks at DECODE without waiting while it can feed;
`linlon_test` fills all 8 input slots with 64 KiB pieces of the raw file
(or whole IVF frames) and then waits in DECODE. So how the host feeds
decides the rate; the exact cause in the test loop is not pinned down yet.
Copy-out of a cached 1080p frame costs 1.4-3 ms (cache invalidation
0.3 ms): about 15-28 % of a picture's time at 94 fps, so zero copy would
help somewhat but is not essential. Non-cacheable frame buffers make the
copy 6.5x slower (9 ms per picture): keep frames cached and invalidate.
The clock-change "FC not acknowledged" log line (APMU+0xa4 reads 0x200808
right after the write) is harmless: the FC bit clears once the VPU leaves
reset (it reads 0x809 later).
Test clips: `~/beacon/local-build/k1-video_v1/vpu/board-test_v1/`.

### FFmpeg on the K1: hardware H.264/HEVC/VP9 through h264_wave511's fallback slot, JH7110 untouched (2026-12-09) — confirmed on hardware (RV2, image 09b; JH7110 not re-run yet)
Firefox and the Media Kit open the first decoder `avcodec_find_decoder()`
(or a walk of `av_codec_iterate()`) gives for a codec id, and that is
`h264_wave511` / `hevc_wave511`. Adding a K1 decoder in front would put
an extra layer into the JH7110 path, so instead the Wave511 wrappers'
software fallback picks `h264_linlon` / `hevc_linlon` when
`/dev/video/linlon/1` exists (no Wave511 node on the K1) and the plain
software decoder otherwise, exactly as in 0.7. `vp9_linlon` sits in front
of `vp9` and opens the software decoder at once when there is no node.
Both pass the caller's `get_buffer2` down, so the driver copies each
picture straight into Firefox's texture (or an overlay buffer). Sequence
changes (adaptive streaming) open a new hardware stream on the same
descriptor and replay the packets since the last keyframe; pictures shown
already are dropped by PTS. When building a test clip by concatenating
two TS files, give the second a larger `-output_ts_offset`: overlapping
timestamps make that PTS check drop real pictures. A second process gets
B_BUSY and decodes in software. `BEACON_LINLON=0` forces software.
Test: `ll_avtest --compare clip_i420.framecrc clip.mp4` (framecrc with
`-vsync passthrough -pix_fmt yuv420p`).
Files: `~/beacon/local-build/ffmpeg-media_v2/` (patch
`patches/ffmpeg-4.3-linlon_v1.patch`, test `avtest/ll_avtest.c`).

### Netfarer does not use the system FFmpeg: it loads its own bundled libavcodec (2026-12-09) — confirmed on hardware (RV2, image 09d)
Netfarer's launcher puts `/boot/system/apps/Netfarer/lib` first in
LIBRARY_PATH, and that folder carries its own `libavcodec.so.58`
(`ffmpeg-wave511_v3`, 2026-12-04, h264_wave511 only), so a new system
ffmpeg package changes nothing in the browser. On the K1 that copy found no
Wave511 node and decoded H.264 in software (two libavcodec threads, ~13
fps at 1080p in a test with the same library), while the overlay worked.
Fix without a Firefox rebuild: Netfarer 0.2-9 = 0.2-8 with only that file
replaced by `ffmpeg-wave511_v4` (the v3 tree plus `h264_linlon`; v3's
wave511dec.c changed only in which "software" decoder its fallback opens,
h264_linlon when `/dev/video/linlon/1` exists). Same library set as
Netfarer on the RV2: 1080p H.264 92.7 fps on the Linlon, 120/120 pictures
bit-exact. The JH7110 keeps the exact 0.2-8 decoder path. Firefox opens
only libavcodec and libavutil from that folder (the bundled libavformat
needs libssl.so.1.1, which the image does not have, and is never loaded).
The Netfarer release script (`nf-release_v1/make_release.sh`, NF_AVCODEC)
still defaults to the v3 library: point it at
`ffmpeg-wave511_v4/build/libavcodec/libavcodec.so.58` for later releases.

## SpacemiT K1: display video layer (Saturn DPU, 0.7.1)

### K1 hardware video layer on the Saturn DPU next to U-Boot's desktop; one SoC-neutral overlay device for all boards (2026-12-09) — **confirmed on hardware** (Orange Pi RV2, image 09c; I420/YUY2/crop by registers only)
Goal: zero-copy video on the Orange Pi RV2 / Milk-V Jupiter as on the
JH7110 (dc8200_overlay), without taking the desktop away from the EFI GOP
frame buffer U-Boot set up.
Facts used (offsets from the HDMI DPU at 0xc0440000; computed with gcc from
the Linux Saturn bitfield headers, checked against RT-Thread fb-spacemit.c
and vendor U-Boot spacemit_dpu.c):
* U-Boot drives one plane only: RDMA3 (0xd80) -> composer 2 (0x4c00) layer
  0, CTL2 (0x560) = 0x40008 (RDMA3 + output control). RDMA1 (0xb80) and
  layers 1.. are free. On Saturn-LE, RDMA1 is the channel that reads raw YUV.
* Commit = write shadow registers, then CFG_READY (0x56c) = 1. The hardware
  latches at vsync and clears the bit, so "previous commit latched" can be
  polled without an interrupt. ONLINE interrupt = PLIC 139; status 0x938
  (write 1 to clear), mask 0x910, bit 0 vsync, bit 9 underflow.
* RDMA formats: NV12 37, I420 38, YUYV 34, XRGB8888 8 (ARGB8888 4 is the
  desktop). Plane bases are 34-bit (low word + 2 bits). Crop is a bounding
  box (start, inclusive end). The CSC is six words of two 14-bit coefficients
  (Linux spacemit_yuv2rgb_coefs).
* fbc line memory is shared per RDMA pair (bank 0: RDMA0+1, 44544 bytes;
  bank 1: RDMA2+3, 35712). Linux gives an odd RDMA with an idle even partner
  the whole bank from 0, unshared: RDMA1 = start 0, size 1392 units (32 B),
  map 0. U-Boot never writes FBC_MEM_SIZE; the reset value on the RV2 is
  0x440 (start 0, 1088 units) for RDMA1 and RDMA3.
* The DPU MMU TBU for RDMA n is 2n (control at 0x1780 + 2n*0x40). Writing 0
  bypasses it for contiguous buffers.
* **Composer layer 0 is the TOP of the z order** (layer 7 the bottom;
  Linux spacemit_planes.c: hw_pid = n_planes - 1 - i, the primary plane
  uses layer 7). U-Boot puts its opaque desktop on layer 0. Seen on the
  RV2 (image 09b): a video layer on composer layer 1 showed nothing,
  although CTL2 (0x4000a), the layer word (0x3), its rectangle, RDMA1
  and the pool contents all read back right and CFG_READY cleared. Fix:
  "on top" = video on layer 0 with the desktop words moved to layer 1, in
  one commit; "keyed" = desktop (key on) on layer 0, video on layer 1.
  **Confirmed on hardware** (RV2, image 09c: XRGB, NV12, scaled, keyed and
  moving NV12 stream seen on HDMI, no tearing).
* Reading DPU registers through /dev/misc/mem: one sysread per block works
  (perl sysseek + sysread); dd bs=4 returns 0xffffffff after the first word.
* Composer colour key: layer word +0x10 bit 0 enables it, and the R/G/B
  thresholds (12-bit) live in the layer processor (0x2000 + n*0x300,
  +0x134..+0x140, enable bit 5 of +0). The Linux driver never uses it, so
  the LP index and scale are settings (`key_lp`, `key_bits`) until checked.
* Read APMU 0x1b8 (gate bit 0, reset bit 9) before touching the DPU; a gated
  block hangs the bus.
* Overlay memory: B_32_BIT_CONTIGUOUS (below 2 GiB on the K1) plus
  map_physical_memory(B_WRITE_COMBINING_MEMORY | B_CLONEABLE_AREA) gives an
  Svpbmt NC pool, and userland clones inherit NC (vm_clone_area copies the
  device area's memory type). Flush the cached alias once before first use.
  B_UNCACHED_MEMORY would be cached (see the M7 entry).
ABI: `headers/private/drivers/video_overlay_ioctl.h` (MIT) is
dc8200_overlay_ioctl.h v4 byte for byte (host static_assert test), with
the reserved words of GET_INFO turned into a capability block. A zero block
means a 0.7 DC8200 driver. Both drivers publish `/dev/misc/video_overlay` and
`/dev/misc/video_overlay_capture`. dc8200 keeps its old names. Clients try
the generic name first.
Files: `src/add-ons/kernel/drivers/graphics/saturn_overlay/` (GPL-2.0),
`headers/private/drivers/video_overlay_ioctl.h`,
`src/bin/video_overlay_test/`, dc8200_overlay.cpp (aliases),
`src/servers/app/drawing/OverlayCapture.cpp`,
`src/apps/videowallpaper/VideoWallpaper.cpp`.

## Media Kit: restarting the audio output crashed media_addon_server (0.7.1)

### Mixer output reconnect -> output restart -> timeline reset -> BTimeSource debugger() (2026-12-09) — cause confirmed on hardware (VisionFive 2); fixes pending (in test-0.7.1-2026-12-09b, not yet run)

* **Seen:** Beacon Screen Recorder 0.1 put a pass-through node between the
  system mixer and the audio output (mixer -> tap -> output) while YouTube
  played in Netfarer. The recording had no audio at all ("0 chunks") and
  the sound stopped. When recording stopped, syslog showed
  `jh7110_audio: stop (hdmi)` (at the start) and `start on hdmi` (at the
  end), then `DEBUGGER: BTimeSource::RealTimeFor: performance time too
  large` in three threads of media_addon_server: "Beep control", "Startup
  control" (the system sound players) and "Audio Mixer control". All were
  in `BMediaEventLooper::ControlLoop`. The team stayed in the debugger, so
  there was no sound until the media services were restarted.
* **Why:**
  1. Disconnecting the mixer's output makes Haiku's AudioMixer auto-stop the
     node it fed (`AudioMixer::Disconnect` -> `_AutoStop` ->
     `StopNode(output)`). MultiAudioNode stops its output thread and
     publishes (perf 0, real 0, drift 1). The mixer's auto-start after the
     new connection goes to the *new* downstream node, not to the output.
     So the mix thread waits for a valid time source
     (`MixerCore::_MixThread`) for as long as the tap stays in: no buffers
     and no sound.
  2. Reconnecting mixer -> output auto-starts the output. Its output thread
     calls `TimeComputer::Init(rate, system_time())`, which sets the
     performance time back to 0. Every node slaved to the system time
     source still has events queued at the old performance times, minutes
     ahead of the new timeline. `BTimeSource::RealTimeFor()` computes the
     difference in float, and it calls `debugger()` when the difference is
     2^24 us (16.8 s) or more and the drift is not exactly 1.0. On the
     JH7110 the drift is never 1.0 (the I2S clock runs at 48339.8 Hz for
     48 kHz, published drift 1.00725), so a restart after more than
     16.8 s of playback is always fatal. Stock Haiku rarely sees this,
     because the mixer auto-stops the output only after its last input is
     gone.
* **Fixes:**
  1. libmedia `TimeSource.cpp`: `RealTimeFor()` and `PerformanceTimeFor()`
     scale the difference in double (exact to 2^53 us), clamp the result,
     and print one warning per team instead of calling `debugger()`. Exported
     symbols and the class layout are unchanged (checked against the board's
     libmedia). Unit test (`tstest`, patched libmedia via LIBRARY_PATH on the
     VF2): differences of +1 s, +60 s, +1400 s and -60 s with drift 1.007247
     all give the expected times. The old code calls debugger() on the +60 s
     and +1400 s cases.
  2. multi_audio (the root cause): `_StopOutputThread()` remembers where the
     performance timeline stands, and the next `_OutputThread()` start
     continues it (`TimeComputer::Init(rate, now, performanceBase)`) instead
     of starting again at 0. Queued events stay roughly on time across an
     output restart.
  3. Recorders should not reconnect the mixer at all. Beacon Screen Recorder
     0.2 records from a loopback input of the audio output instead (a
     consumer connection, so playback is never touched). Its old tap mode
     (`--audio tap`) is used only on request. A loopback input for the JH7110
     driver (channels 2/3 return each buffer just played) is prepared as
     `local-build/screenrec-audio_v1/pwmdac_jh7110-loopback-input.patch`.
* **Files:** `src/kits/media/TimeSource.cpp`,
  `src/add-ons/media/media-add-ons/multi_audio/{MultiAudioNode,TimeComputer}.{cpp,h}`.
* **Recording "what you hear" on other systems:** PulseAudio/PipeWire
  monitor sources, Windows WASAPI loopback, ALSA snd-aloop, and macOS
  virtual drivers (BlackHole, Soundflower) all capture next to the
  playback path or inside the driver. None of them re-wires the
  application mixer.

### K1: media_addon_server dies with "BTimeSource::PublishTime: drift must be > 0" after `audio_output jack` (2026-12-09) — confirmed fixed on the Orange Pi RV2 (test-0.7.1-2026-12-10b/c: media_addon_server survives repeated switches) (seen once on the RV2, image 09d; fixed in test-0.7.1-2026-12-10b)
* **Seen:** on the RV2 with Netfarer playing, `audio_output jack` (switch the
  K1 audio output from HDMI to the headphone jack) crashed
  media_addon_server in `BTimeSource::PublishTime()`, which calls
  `debugger()` for drift <= 0. The team had to be killed and the media
  services restarted (the setting then read "output headphones").
* **Probable cause (read, not proven):** multi_audio's
  `TimeComputer::AddTimeStamp()` computes
  `drift = (performance now - performance at the oldest entry) / (real now -
  real at the oldest entry)`. Since the continuous-timeline change in the
  entry above, the performance time is carried across an output restart,
  while the frame count the driver reports after the switch starts again.
  Then the new performance time can stand at or behind the oldest entry,
  and the drift becomes 0 or negative and is published as it is.
* **Fix to try:** in `TimeComputer`, when the frame count goes backwards
  (or the driver was restarted), reset the time base and the entry ring
  (`fResetTimeBase`) instead of adding an entry; never publish a drift
  outside e.g. 0.5..2 (keep the last good one). Then test `audio_output`
  switches during playback on the K1 and the JH7110.
* **Files:** `src/add-ons/media/media-add-ons/multi_audio/TimeComputer.cpp`,
  `MultiAudioNode.cpp` (PublishTime calls).
* **Fix (2026-12-10):** `TimeComputer::AddTimeStamp()` rebases on the
  extrapolated time when the frame count goes backwards (no uint64
  wrap-around), skips the drift update when no real time has passed, keeps
  the last good drift for an implausible one (outside 0.5..2) and rebases
  only for a broken one (outside 0.1..10), so late buffers on a jittery
  driver do not restart the averaging. `BTimeSource::PublishTime()`
  (`src/kits/media/TimeSource.cpp`) no longer calls `debugger()` for a
  drift <= 0 or NaN: it logs once per team and publishes 1.0.

## SpacemiT K1: overlay buffer pool from the Beacon DMA pool (0.7.1)

### saturn_overlay: "pool: create_area failed: Out of memory" with 6 GiB free, once Netfarer had run (2026-12-10) — **confirmed on hardware** (Orange Pi RV2, image test-0.7.1-2026-12-10: `pool: 12533760 bytes at 0x1740c000 (Beacon DMA pool, Svpbmt NC)` with Netfarer 0.2-9 decoding on the VPU)

* **Seen:** Netfarer 0.2-9 played YouTube with the K1 hardware decoder (linlon_k1, very smooth, ~5% CPU on its busiest thread), but the video layer never came up: 21 × `saturn_overlay: ERROR: pool: create_area failed: Out of memory`, while `sysinfo` showed 6.7 GiB free. Netfarer fell back to its normal drawing path.
* **Why:** the overlay needs one 12 MiB physically contiguous run below 2 GiB (the K1 has RAM at 0–2 GiB and from 4 GiB up; the Saturn DPU is given addresses below 2 GiB). saturn_overlay is a legacy driver loaded on first open, so it asked for that run only after the browser had scattered wired and user pages over low memory. Haiku cannot move pages, so no such run was left. It had worked in 09d only because a test tool opened the device first. This is the same failure the JH7110 had (see "Beacon DMA pool"), but the boot-time pool defaulted to JH7110 only.
* **Fix:** `beacon_dma_pool` now also defaults on for SpacemiT K1 roots (`spacemit,k1*`, `ky,x1`; 256 MiB on 8 GiB boards, all below 2 GiB on the K1) (`src/system/kernel/vm/beacon_dma_pool.cpp`, `kPoolSocs`). saturn_overlay takes its pool from it as a long-lived block, the way dc8200_overlay does, and falls back to `create_area(B_32_BIT_CONTIGUOUS)` as before (`src/add-ons/kernel/drivers/graphics/saturn_overlay/saturn_overlay.cpp`, `ensure_pool()`, `release_pool_memory()`). Log line: `saturn_overlay: pool: ... (Beacon DMA pool, Svpbmt NC)`. linlon_k1 has its own IOMMU and does not need the pool.

### K1 GPU: pvr refused the BXE-2-32 without PVR_I_WANT_A_BROKEN_VULKAN_DRIVER (2026-12-10) — confirmed fixed (test-0.7.1-2026-12-10b: vkcube 128 fps without the variable) (driver confirmed on hardware with the variable: vkcube 125 fps, Orange Pi RV2, test-0.7.1-2026-12-10)

* **Seen:** on the RV2, `vulkaninfo` failed with `powervr is not a conformant Vulkan implementation for BXE-2-32 ... (VK_ERROR_INCOMPATIBLE_DRIVER)`; with `PVR_I_WANT_A_BROKEN_VULKAN_DRIVER=1` it lists `PowerVR B-Series BXE-2-32 MC1` and `vkcube_beacon` ran steadily at ~125 fps for 20 s, drawn correctly (user).
* **Why:** Beacon's Mesa patch (mesa-beacon-system-driver.patch) made pvr the system Vulkan driver only for the JH7110's BVNC 36.50.54.182. Without it, apps, zink (desktop GL) and WebGL on the K1 fall back to software.
* **Fix:** the same exception for the K1's BVNC 36.29.52.182 (`src/imagination/vulkan/pvr_physical_device.c`, patch `docs/beacon/vulkan/v4/mesa-beacon-k1-system-driver.patch`); package mesa_powervr-26.2.8-107 in `~/beacon/vulkan/pkg/hpkg_v13` (v12b otherwise unchanged).

### k1_audio: switching HDMI <-> headphones during playback started a second HDMI feeder: 2x speed, jack never started, next switch hung (2026-12-10) — confirmed fixed (Orange Pi RV2, test-0.7.1-2026-12-10c: switches instant at normal speed; 4 more switches during playback, 0 underruns, user heard no pops; one 47-minute HDMI run had 1 underrun)

* **Seen:** with the audio-switch crash fixed, four `audio_output` switches during Netfarer playback (hdmi, headphones, hdmi, headphones) kept media_addon_server alive, but after the second switch the sound stayed on HDMI, after the third it played about twice as fast (user), and the fourth `audio_output headphones` never returned.
* **Why:** `SetOutput()` set `fRunning = false` and called `_StopLocked()`, which drops the device lock while it waits for the HDMI feeder thread. In that gap the media node's `WaitBuffer()` saw a stopped stream and called `Start()` on the old output (HDMI): a second feeder thread whose id then replaced and lost the first, and `_StartLocked()` for the jack returned at once because `fRunning` was already true. The next switch to HDMI started yet another feeder; two feeders each advance `fPioOffset`, so the ring is consumed at 2x. The last switch waited in `wait_for_thread()` for a feeder that a racing restart had told to keep running (`fHdmiRun = true`). The JH7110 driver (pwmdac_jh7110) is not affected: it keeps the stream running and swaps the sink under a spinlock.
* **Fix:** `fSwitching` is set from stop to restart in `SetOutput()`; `Start()` refuses (B_BUSY) and `WaitBuffer()` waits (up to 2 s) while it is set, so only `SetOutput()` restarts the stream, on the new output. `_HdmiStartLocked()` refuses to start a feeder while one exists. Files: `src/add-ons/kernel/drivers/audio/k1_audio/Engine.cpp`, `K1Audio.h`.

## Milk-V Jupiter (SpacemiT K1): first boots of the one-card image (0.7.1)

### EFI loader: load fault in BootVolume::_SetTo() on the Jupiter, same card fine on the Orange Pi RV2 (2026-12-11) — fixed in test-0.7.1-2026-12-11a (loader reaches the kernel on the Jupiter; boot volume root and vtable sane)

* **Seen:** booted by hand from the Jupiter U-Boot prompt (`load mmc 0:1 ${kernel_addr_r} EFI/BOOT/BOOTRISCV64.EFI; bootefi ${kernel_addr_r} ${fdtcontroladdr}`), the loader scanned the GPT correctly and then trapped: `scause 0x5 (load access fault) stval 0x60` at `loader+0x13de2` = `BootVolume::_SetTo()` calling `fRootDirectory->Lookup("system")`. The root Directory the BFS mount returned had a NULL vtable.
* **Why (best reading):** the K1's SD DMA does not snoop the CPU caches. `EfiDevice::ReadAt()` read through U-Boot's `ReadBlocks()` into a variable-length array on the firmware stack and trusted the firmware to keep the caches right. The Jupiter's U-Boot (SpacemiT 2022.10) and the RV2's (Orange Pi 2021.10) differ there, and on the Jupiter the loader ended up with stale or overwritten lines.
* **Fix:** `ReadAt()` reads through a 64 KiB `.bss` bounce buffer in chunks (no large stack arrays) and calls the weak hook `beacon_dma_read_sync()` before and after each `ReadBlocks()`. On the K1 that does `cbo.flush` over the buffer (write back, then invalidate), so no dirty line can later overwrite the DMA data and the CPU reads what the DMA wrote. Other SoCs and architectures: no-op. Files: `src/system/boot/platform/efi/devices.cpp`, `src/system/boot/platform/efi/arch/riscv64/arch_dtb.cpp`; trace line `BEACON-TRACE: boot volume root ... vtable ...` in `src/system/boot/loader/vfs.cpp`.

### k1_emac: kernel panic "page fault ... at 0x1e4" in _ClockAndReset() on the Jupiter (2026-12-11) — fix in test-0.7.1-2026-12-11b (untested)

* **Seen:** kernel up on the Jupiter, then `PANIC: vm_page_fault ... 'Bad address' on fault at 0x1e4` in `K1EmacDevice::_ClockAndReset() + 0x1ea`, called from `K1EmacDevice::Init()`.
* **Why:** the Jupiter's U-Boot leaves `ethernet@cac80000` clocked and out of reset (the RV2's removes it). `_ClockAndReset()` then stops the MAC's DMA first with `_ResetHw()`, which writes MAC registers, but `Init()` mapped those registers (`fRegs`) only after `_ClockAndReset()`, so the write went through NULL.
* **Fix:** `Init()` maps the MAC registers before `_ClockAndReset()` (mapping touches no hardware). File: `src/add-ons/kernel/drivers/network/ether/k1_emac/K1Emac.cpp`. Lesson for every driver: a "firmware left it running" path must not run before the registers it touches are mapped; test on a board whose firmware leaves the device on.

### Serial console on K1 boards with CP2102 adapters (2026-12-11)

* CP2102 USB-serial adapters gave ~50–75% garbled text on both K1 boards at the documented 115200 8N1 (every parity, stop-bit and data-bit setting and 100k–130k baud tried: none clean), while the same adapters were clean on the JH7110 boards and a different adapter (CDC-ACM, `ttyACM0`) was 99.9% clean on the RV2. One CP2102 was outright faulty (identical bytes at every baud). Typing into the Jupiter U-Boot over a CP2102 loses the last character before Enter: end commands with two spaces. Use the CDC-ACM adapter for K1 work.

### Jupiter: no USB at all, "K1: usb: spacemit,k1-x-dwc3 node not enabled in the device tree" (2026-12-11) — fix in test-0.7.1-2026-12-11d (untested)

* **Seen:** Beacon reached the desktop on the Jupiter, but no USB device worked. With `verbose on` in `~/config/settings/kernel/drivers/dwc3_k1` the only line was `K1: usb: spacemit,k1-x-dwc3 node not enabled in the device tree`; the kernel also said `unknown K1 board (DT model "spacemit k1-x evb board")`.
* **Why:** this Jupiter's EEPROM holds no board name (U-Boot: `read tlvinfo from eeprom failed`, `Cannot find TLV data: product_name`), so the SpacemiT U-Boot falls back to its generic `k1-x_evb` device tree and passes that to the OS. In that tree `usbdrd3` (the DWC3 host behind every USB port on the Jupiter) is `disabled`; in the Jupiter tree it is `okay`. The driver correctly refused a disabled node.
* **Fix:** the card's ESP carries `fdt/k1-x_milkv-jupiter.dtb`, built unmodified from Milk-V's **U-Boot** tree (`milkv-jupiter/uboot-2022.10`; `data/beacon/k1_dtb/PROVENANCE`). The first try (12-11c) used Milk-V's Linux 6.1 tree: the loader went silent after ExitBootServices, because that tree names the UART, SD and other nodes differently from the U-Boot trees Beacon's drivers follow. The U-Boot Jupiter tree has the same /soc nodes as the EVB tree that boots, plus `usb3@0` okay and the `usb3hub` GPIO node. The SpacemiT U-Boot has no `fdt_addr_r`; it uses `dtb_addr`, and `env_k1-x.txt` / `env_k1x.txt` (read only by the SpacemiT U-Boot, i.e. the Jupiter) boot with it when `product_name` is unset, an EVB name or the Jupiter's; otherwise U-Boot's own DT as before (`build/scripts/beacon-gpt-image.py`). By hand: `load mmc 0:1 ${dtb_addr} fdt/k1-x_milkv-jupiter.dtb` and `bootefi ${kernel_addr_r} ${dtb_addr}`. The RV2 (`env_x1.txt`) is unchanged.

### Jupiter: never autoboots the card; stops at "=>" with `## Error: "nand_boot" not defined` (2026-12-11)

* **Why:** the Jupiter boots U-Boot from SPI NOR. In NOR mode `board_late_init()` looks for a block device with a `bootfs` partition (`get_available_boot_blk_dev()`), imports `env_k1-x.txt` from it and sets `boot_device`. But the SD card fails its first probe (`Card did not respond to voltage select! : -110`), so U-Boot reports `can not get available blk dev`, never imports Beacon's env, leaves `boot_device` empty, and `autoboot` falls through to the `nand_boot` test. `mmc rescan` at the prompt then reads the card fine.
* **Options:** a card that answers the first probe; or one U-Boot env change in SPI NOR (`setenv bootcmd "mmc rescan; ..."; saveenv`), reversible with `env default -a; saveenv`. Decision with the user.
* **Fix (pending):** Milk-V's own Bianbu card boots this board without help because it carries the whole K1 SD boot chain, and the K1 BootROM tries the SD card before SPI NOR (serial: `try sd ... invalid bootinfo magic code: 0x0`, then NOR). Beacon's GPT card now carries the same chain, copied unchanged from Bianbu 2.1.1: the BootROM header in bytes 0-79 of sector 0 (the protective MBR's partition table at 446 is untouched), and GPT partitions `fsbl` (LBA 256), `env` (768), `opensbi` (2048) and `uboot` (4096). The SPL finds OpenSBI and U-Boot by GPT partition **name** (`CONFIG_SYS_LOAD_IMAGE_PARTITION_NAME="opensbi"`, `..._SEC_PARTITION_NAME="uboot"`), so these entries sit after Beacon's own in the table and partitions 1-3 keep their numbers. In SD mode this U-Boot (Jan 2025, spacemit-com/uboot-2022.10 aebacc0c) imports `env_k1-x.txt` from the partition named `bootfs`, which runs `beacon_boot`. Even without that, its stock `mmc_boot` finds `EFI/BOOT/BOOTRISCV64.EFI` and runs `bootefi`. The Orange Pi RV2 has the same BootROM and will also run this chain from the card, so it must be tested there too. Files: `data/beacon/k1_boot/` (+ PROVENANCE with GPL source pointers), `build/scripts/beacon-gpt-image.py`.

### Milk-V Jupiter: GPU, VPU, HDMI audio, restart (2026-12-11, confirmed)

* With the Jupiter device tree from Milk-V's U-Boot tree (12-11d), the same drivers as on the RV2 work unchanged: `powervr_test` "all checks passed" and `vulkaninfo` shows "PowerVR B-Series BXE-2-32 MC1"; `linlon_test decode` on a 720p H.264 clip is bit-exact (120/120 at 82 fps); HDMI audio plays (user); USB 3 hub, keyboard and mouse work; `shutdown -r` restarts the board.
* Test tip: `linlon_test --compare` wants an ffmpeg framecrc made with `-pix_fmt nv12`. A yuv420p framecrc gives 0/120 with the low 16 bits of every Adler-32 matching (same bytes, different order).

### K1: CPU at 1229 MHz instead of the rated 1.6 GHz, "no valid cpufreq module found" (2026-12-11) — fix built, **untested on hardware**

* **Seen:** on the Jupiter, `rdcycle` against wall time gave 1229 MHz; the kernel logs `no valid cpufreq module found` (as on every riscv64 board: Beacon has no dynamic cpufreq module, the JH7110 boost is also a one-shot in the loader).
* **Why:** the board SPL leaves cluster 0 on `pll1_d2` (2457.6 MHz / 2 = 1228.8 MHz; APMU `CPU_C0_CLK_CTRL` 0xd4282b8c mux 4), and the vendor SPL's own default for cluster 1 is 614.4 MHz (`pll1_d4`). 1.6 GHz needs PLL3 (3.2 GHz) / 2 through the cluster "hi" mux and 1.05 V on P1 BUCK1 (it boots lower; 0.95 V is the OPP voltage for 1228.8 MHz and below).
* **Facts (all sources agree):** OPP table 0 (any K1; "M1" parts have extra 1.8 GHz tables we do not use): 614.4/819/1000/1228.8 MHz at 0.95 V, **1600 MHz at 1.05 V**, both clusters on one supply (vendor `k1-x_opp_table.dtsi`, mainline `k1-opp.dtsi`; mainline Jupiter/RV2 DTs cap `buck1` at 1.05 V). P1 BUCK1: ctrl 0x47 bit 0 = enable, VSEL 0x48, 500 mV + 5 mV × code (0x6e = 1.05 V), ramp 5 mV/µs (vendor `spm8821.h`, mainline `spacemit-p1.c`). `CPU_Cn_CLK_CTRL` (APMU 0xd4282800 + 0x38c / 0x390): bits 2:0 core mux (0 pll1_d4, 1 pll1_d3, 2 pll1_d6, 3 pll1_d5, 4 pll1_d2, 5 pll3_d3, 6 pll2_d3, 7 hi), 8:6 ACE div − 1, 11:9 TCM div − 1, bit 12 frequency-change request (self-clearing), bit 13 hi mux (0 pll3_d2, 1 pll3_d1). PLL3: APBS 0xd4090000 SWCR1 0x124 = 0x0050dd67 and SWCR3 0x12c = 0x43eaaaab (+ bit 31 enable) for 3.2 GHz, SWCR2 0x128 bit 1 = pll3_d2 gate, lock = MPMU POSR (0xd4050010) bit 29. Vendor SPL `raise_cpu_frequency()` enables PLL3 + pll3_d2, writes mux 7 with bit 13 clear, then bit 12 and waits; vendor Linux `spacemit-cpufreq.c` keeps ACE/TCM at core/2 and the OPP core raises the voltage before the clock.
* **Fix (loader, like the JH7110 one):** `src/system/boot/platform/efi/arch/riscv64/arch_k1_cpufreq.cpp`, called from `arch_dtb.cpp` for K1 only (after the 24 MHz timebase fix). Proceeds only on a known board (Jupiter / RV2) with the P1 at TWSI8 0x41 in the DT, both clusters on muxes 0–4 with no pending change, and PLL3 already holding the 3.2 GHz setting (never reprogrammed). Order: BUCK1 to 1.05 V (only if lower; read back, else the old code is written back and nothing else changes) → PLL3 on + lock (else off again, voltage restored) → pll3_d2 gate → per cluster (the other cluster first, the boot cluster last) ACE/TCM to /2 if /1, mux 7 + change request (100 ms bounded wait). Voltage is never lowered after a cluster clock was touched; no clock is ever lowered. The result goes to `kernel_args.cpuFrequency` (sysinfo). Opt-out: safe mode, `beacon_no_cpu_boost` (both SoCs) or `beacon_k1_no_cpu_boost true` in `~/config/settings/kernel/drivers/kernel` (also a boot-menu item).
* **Side fix:** `arch_jh7110_restart_init()` used `cpuFrequency != 0` to mean "this is a JH7110"; it now also checks `socId == kRiscvSocJh7110`, otherwise the K1 boost would have switched on the JH7110 I2C5 restart path on K1 boards (`src/system/kernel/arch/riscv64/arch_jh7110_restart.cpp`).
* **Not done:** no thermal throttling on the K1 yet (vendor trips 95/105 °C passive, 115 °C critical); CCI550 left at the firmware clock (vendor Linux sets 614 MHz); no runtime DVFS.

## Milk-V Jupiter Wi-Fi: Realtek RTL8852BS on sdhci1 (2026-12-11)

### Which driver to port — survey (2026-12-11)
* **Chip:** SDIO 0x024c:0xb852 = RTL8852BS (802.11ax 2x2, SoftMAC with firmware offloads). Board wiring (SpacemiT vendor Linux 6.1 `k1-x_milkv-jupiter.dts`; the U-Boot DT has no Wi-Fi node): `rf-pwrseq` power GPIO67 (high first), `wlan-pwrseq` regon GPIO116, host wake GPIO66 (falling edge, pinctrl IRQ 268), BT reset GPIO63; sdhci1 4-bit, non-removable, `no-mmc`/`no-sd`, I/O 1.8 V on DCDC3, pins `pinctrl_mmc2` GPIO15..20. The vendor DT loads module `8852bs` (Realtek's out-of-tree driver). These pins are already in `sdhci_k1` (`beacon_k1_board()`).
* **Linux mainline rtw89** (7.4-rc6): 8852B on PCIe and USB only; **no SDIO HCI** (only enum placeholders). Licence **GPL-2.0 OR BSD-3-Clause**. 8852B-relevant code ~72k lines + ~24k lines of tables. mac80211-based.
* **Realtek vendor rtl8852bs** (Armbian `wifi-rtl8852bs`, also in SpacemiT's Bianbu kernel): GPL-2.0, ~500k lines incl. tables, own 802.11 stack (`core/`), OS layer split (`phl/pltfm_ops_*.h`), firmware compiled in as C arrays. Has the only SDIO code: register domains, indirect access, SDIO power on, TX FIFO/page accounting.
* **FreeBSD:** rtw89 through LinuxKPI 802.11 (PCIe only). **OpenBSD/NetBSD:** no rtw89 (rtwn covers older chips). **Haiku:** nothing. **Zephyr, RT-Thread, U-Boot:** nothing for 8852B.
* **Plan:** chip logic from rtw89 (dual licence, current, clean), SDIO transport from the vendor driver, net80211 (OpenBSD glue, like iwx/aic8800) instead of mac80211. Firmware: linux-firmware `rtw89/rtw8852b_fw-1.bin` (Realtek binary licence, redistributable unmodified with notice, no reverse engineering) — can ship as a separate package like `aic8800_firmware`.

### SDIO access rules of the RTL8852BS (from the vendor driver) — pending (milestone 1 built, not run) — **0.7.1 status: confirmed on hardware (Milk-V Jupiter, 12-11w, 2026-12-14: WPA2 join, Netfarer over Wi-Fi)**
* Function 1, 17-bit addresses. 0x1000-0x1eff = SDIO-local registers (CMD52 direct, always reachable). WLAN/MAC registers: while the MAC is off or switching power, only through the indirect window (address 0x1040..43 with bit 31 set, data 0x1044.., control 0x1048 = 0x08 read / 0x04|size write, done when 0x1043 bit 7 is set again). Once on, CMD53 at the register's own address.
* Chip id without power on: indirect read of 0x00fc (0x51 = 8852B), cut = 0x00f1 >> 4.
* SDIO power on differs from PCIe: first leave HCI suspend (0x1084 bit 16 clear, wait bit 17), HIMR (0x1100) = 0 during the switch.
* MAC address: logical e-fuse **0x41a** for SDIO (PCIe/USB differ).
* Files: `src/add-ons/kernel/drivers/network/wlan/rtw89/` (README.md, THIRD_PARTY.md).

### RTL8852BS: "4-bit bus does not work, back to 1-bit" is a false negative; keep 4-bit for Realtek cards — pending (built, not run) — **0.7.1 status: confirmed on hardware (Milk-V Jupiter runs the card at 4-bit, 25 MHz, 12-11u/w)**
* **Seen (Jupiter serial):** after the CCCR bus-width write the 4-bit CMD53 data check failed, a CMD52's R5 then reported ILLEGAL_COMMAND "on the previous command", and the bus went back to 1-bit.
* **Why (likely):** `SdioCard::_CheckDataLines()` proves the data lines with a CMD53 *to function 0* (CCCR, byte mode). The card does not answer an illegal command; the flag shows up in the next R5, which is the CCCR ABORT CMD52 that `_Extended()` sends after any failed CMD53. Realtek's SDIO core apparently does not accept CMD53 on function 0 at all (Realtek's driver reads function 0 only with CMD52, `sdio_f0_readb`), so the check fails at any width. The high-speed path that would have tested 1-bit CMD53 first is disabled, so this was never seen in 1-bit.
* **Fix (narrow):** `SdioCard` keeps a sticky `fR5IllegalSeen` (set in `_Direct()` when a CMD52 R5 has ILLEGAL_COMMAND, cleared just before the 4-bit check). If the 4-bit check fails **and the card's CIS vendor is 0x024c (Realtek)**, one more CMD52 (CCCR 0) is sent; if ILLEGAL_COMMAND was seen, the bus stays 4-bit and logs `sdio: 4-bit CMD53 check on function 0 inconclusive: the Realtek card answered ILLEGAL_COMMAND ...; keeping 4-bit`. A Realtek failure without the flag logs `Realtek card: 4-bit CMD53 check failed without ILLEGAL_COMMAND` and falls back as before. All other cards (RV2 AP6256, VF2 Lite AIC8800) behave exactly as before. The rtw89 driver must verify CMD53 on function 1 itself (milestone 2 does).
* **File:** `src/add-ons/kernel/bus_managers/mmc/sdio.cpp`, `sdio.h`.
* **Superseded 2026-12-11 (card 12-11i): the function-0 CMD53 itself breaks the card. Fix pending (built, not run).** On 12-11i the rtw89 milestone 2 CMD53 check failed: its first CMD53 (fn1 write 0x1100, 4 bytes) got **no response at all** (command timeout), and the next R5 again said ILLEGAL_COMMAND, while CMD52 kept working (M1, e-fuse all fine). The boot's very first CMD53, the bus manager's 1-bit fn0 check, *was* answered but sent no data (buffer read timeout, DAT lines idle high). From then on the card ignored every CMD53: the 4-bit fn0 check and rtw89's fn1 write died at the command phase. Reading: the fn0 CMD53 leaves the Realtek SDIO core stuck (most likely in its transfer state, which the CCCR abort for function 0 does not clear), and in that state CMD53 is illegal and CMD52 is not. Linux's mmc core and Realtek's driver never send CMD53 to fn0, which is why nobody else sees it. **Fix:** `SdioCard::_Fn0Cmd53Safe()` is false for vendor 0x024c; then neither the 1-bit nor the 4-bit `_CheckDataLines()` runs, the bus is set to 4-bit by the CCCR write alone (`sdio: Realtek card: no CMD53 data check on function 0 ...` and `... 4-bit set without a function-0 CMD53 check ...`), and rtw89's fn1 check (CMD53 write + CMD52 read back, reverse, chip id) is the first CMD53 the card sees. Other cards are unchanged. The boot-chain change in 12-11i (card U-Boot + Jupiter DT instead of SPI U-Boot + evb DT) is probably not the cause: the fn0 failure was already seen on the earlier boot, and no earlier Jupiter boot ran M2. If 12-11j still fails at the fn1 CMD53, the shape of the error tells the next suspect: a command timeout again points at card state, while a data CRC error or buffer timeout points at the DAT path (pads, or the DCDC3 IO rail voltage, which the Jupiter DT leaves at 0.5-1.8 V and Linux's rf-pwrseq sets to 1.8 V).
* **Diagnostics for the next step (built 2026-12-11, in an image only if 12-11j still fails at the fn1 CMD53):** (1) the EFI loader logs the P1 rails the Wi-Fi module hangs off, read-only over TWSI8 before the kernel starts: `K1 cpufreq: P1 BUCK3 (DCDC3: Wi-Fi IO / vqmmc, wants 1.8 V): on|OFF, ctrl .. vsel .. (N uV)` and BUCK4 (spm8821: BUCK3 ctrl 0x4d / vsel 0x4e, BUCK4 0x50 / 0x51; code <= 0xaa: 0.5 V + 5 mV steps, above: 1.375 V + 25 mV steps, 1.8 V = 0xbc). The Jupiter DT leaves DCDC3 at "0.5-1.8 V, always-on" and only Linux's rf-pwrseq sets 1.8 V, so the firmware value is what Beacon gets. Skipped on no-boost/safe-mode boots. (2) sdhci_k1 setting `k1_sdio_verbose on|off` (default on on the Milk-V Jupiter only): the SDIO host's pad, 1.8 V, bus power, power-sequence, GPIO and clock lines without making the SD/eMMC hosts verbose. Files: `src/system/boot/platform/efi/arch/riscv64/arch_k1_cpufreq.cpp`, `src/add-ons/kernel/busses/mmc/sdhci_k1/{kernel_interface,SdhciK1,K1Board}.cpp`.

### Orange Pi RV2 AP6256 stops answering CMD5 under spacemit's U-Boot: P1 SWITCH1 — not the cause (kept for parity); real cause GPIO116, CONFIRMED 12-11o (see part 2)
* **Seen (12-11k, RV2):** `sdio: no answer to CMD5 (Operation timed out), not an SDIO card` on mmc@d4280800. Worked under the RV2's own Orange Pi U-Boot v2022.10-ky; 12-11k boots Bianbu's SPL/OpenSBI/U-Boot (spacemit aebacc0c), which does not know x1_orangepi-rv2 and runs with the k1-x_deb1 DT. BUCK3 (DCDC3, Wi-Fi IO) 1.8 V and BUCK4 3.3 V were on.
* **Only P1 difference between the two U-Boots:** both call `regulators_enable_boot_on()`; Orange Pi's `x1_spm8821.dtsi` marks `SWITCH_REG1` ("switch1") `regulator-boot-on`, spacemit's `k1-x_spm8821.dtsi` does not. The RV2 Linux DT keeps switch1 boot-on + always-on. Beacon has no PMIC driver, so it runs with whatever U-Boot left. (Orange Pi's U-Boot DT also drives GPIO116 high as vcc3v3_pcie; in the RV2 Linux DT that is PCIe1 power, not Wi-Fi. WL_REG_ON GPIO67 and the pads are set by sdhci_k1 itself on both.)
* **Diagnostic (built):** the EFI loader logs all P1 rails read-only: `K1 cpufreq: P1 bucks: 1 on N mV ...`, `P1 LDOs: 1 .. 11 ...`, `P1 SWITCH1: on|OFF (reg 0x59 = ..)` (spm8821: LDO1-4 = ALDO ctrl 0x5b+3n, LDO5-11 = DLDO ctrl 0x67+3n, volt = ctrl+1, 0.5 V + 25 mV from code 0x0b; SWITCH1 enable 0x59 bit 0).
* **Fix (landed 2026-12-11, compiled, not run):** on the RV2 only, the loader sets 0x59 bit 0 when it is clear, reads back and logs `RV2: P1 SWITCH1 was off, now on`, which is what Orange Pi's U-Boot does; works under either U-Boot.
* **Result 12-11l:** SWITCH1 went 0x0 -> 0x1 as intended, but CMD5 still timed out: not the (only) cause. See "part 2: GPIO116" below.

### RTL8852BS milestone 4a: net80211 receive path and software scan over SDIO — pending (built 2026-12-11, not run) — **0.7.1 status: confirmed on hardware (Milk-V Jupiter, 12-11w, 2026-12-14: WPA2 join, Netfarer over Wi-Fi)**
* **Confirmed before it (12-11k, Jupiter):** fn0-skip fix works; CMD53 check, firmware (FW_INIT_RDY 101 ms), MAC init, BB/RF tables (112 ms), RF calibration (34 ms), channel switch (54 ms) all pass; the channel-6 sniff heard a real AP (74 frames, 0 CRC errors). So rtw89's PHY code runs unchanged over SDIO.
* **RX frame layout (for anyone porting rtw89 receive):** WiFi packets (RX type 0) carry the 802.11 frame after the descriptor (16/32 bytes) + drv_info (8-byte units) + shift (2-byte units), **with the FCS appended** (the MAC init sets `B_AX_APPEND_FCS`; Linux tells mac80211 `RX_INCLUDES_FCS`), so strip 4 bytes before net80211. RSSI is not in the frame descriptor: it comes in the separate PPDU status packet (type 1), matched by the 3-bit PPDU counter (RX descriptor dword1 bits 6:4): skip the MAC info (8 bytes + 4 per user, padded to 8, + 96 if RX_CNT_VLD, + PLCP length x 8) when MAC_INFO_VLD (dword0 bit 23) is set, then PHY status header word 0 bits 31:24 = RSSI_AVG, dBm = raw / 2 - 110.
* **net80211 integration (Haiku OpenBSD compat):** `splnet()` there disables interrupts, so newstate must not do SDIO I/O: it records the state and runs the radio work (RX filter, channel switch) in a systq task, as OpenBSD's iwm does. Received frames are queued by the polling thread under the SDIO lock and handed to net80211 from a systq task outside it (net80211 can call straight back into if_start). Software scan: newstate(SCAN) tunes, a 200 ms timeout -> task -> `ieee80211_next_scan()`.
* **File:** `src/add-ons/kernel/drivers/network/wlan/rtw89/if_rtw89_sdio.c` (README "Milestone 4a").

### RTL8852B firmware as a separate package (like aic8800_firmware) — pending (package built 2026-12-11, not yet on a board) — **0.7.1 status: confirmed on hardware (Milk-V Jupiter, 12-11w, 2026-12-14: WPA2 join, Netfarer over Wi-Fi)**
* `rtw89_firmware.hpkg` carries linux-firmware's `rtw89/rtw8852b_fw-1.bin` (unmodified, sha256 5b68415e…d5d3a, v0.29.29.15) with `LICENCE.rtlwifi-firmware.txt` (Realtek: binary redistribution without modification, notice + disclaimer reproduced, no reverse engineering) and PROVENANCE (WHENCE excerpt) in `/boot/system/data/firmware/rtw89/`, the licence also in `/boot/system/data/licenses/`. Built only when `BEACON_RTW89_FIRMWARE_DIR` points at a folder with both files (local: `~/beacon/firmware-local/rtw89_v1`).
* Files: `build/jam/packages/Rtw89Firmware`, `src/data/package_infos/any/rtw89_firmware`, `data/beacon/rtw89_firmware/PROVENANCE`, `build/jam/HaikuPackages`, `build/jam/images/HaikuImage`; driver `rtw89` added to `build/jam/images/definitions/minimum` (riscv64).

### RTL8852BS firmware download over SDIO (no upstream SDIO code in rtw89) — pending (milestone 2 built 2026-12-11, not run) — **0.7.1 status: confirmed on hardware (Milk-V Jupiter, 12-11w, 2026-12-14: WPA2 join, Netfarer over Wi-Fi)**

Linux rtw89 only has PCIe/USB; the SDIO transport for the firmware download
had to be pieced together from the vendor driver. What matters:

* H2C/FWDL packets go to the TX FIFO by one CMD53 write at
  `(12 << 12) | 0x10000 | ceil(len / 8)` (AGG TX mode, set by
  `sdio_pre_init_8852b` clearing 0x1000 bit 13). The length lives in the
  address, so a packet must be one CMD53: pad to 8 bytes and, above 512,
  to whole blocks (one block-mode command), never split.
* Packet = 24-byte WD body (dword0 CHANNEL_DMA 12, FW_DL bit 20 for section
  data; dword2 TXPKT_SIZE) + 8-byte H2C header (header packet only) +
  payload. Before sending, 0x1110[28:16] (free H2C pages) must be
  >= ceil(pkt / 128) * 2.
* DLE quota for the download on SDIO is the vendor `dle_mem_sdio_8852b`
  DLFW set (same numbers as rtw89's USB DLFW set), with the WCPU WDE
  minimum (8) taken from the SDIO SCC set.
* rtw89 downloads only the base header (32 + 16 x sections = 80 bytes for
  0.29.29.15) even though the image header is 144 bytes (dynamic header).
* linux-firmware `rtw8852b_fw-1.bin` 0.29.29.15: both NORMAL_CE images have
  3 sections and the security section has mssc 0 (no key pool), so no
  MSS key handling is needed for non-secure-boot chips.
* CMD53 is proven with a write/read-back of 0x1100 and a CMD53 read of the
  chip id before any WLAN register uses it.

### Porting rtw89 MAC init to a non-Linux SDIO driver: copy the functions, shim the I/O — pending (built 2026-12-11, not run) — **0.7.1 status: confirmed on hardware (Milk-V Jupiter, 12-11w, 2026-12-14: WPA2 join, Netfarer over Wi-Fi)**

rtw89's AX MAC init (sys_init_ax / trx_init_ax and helpers, ~800 lines)
only needs register read/write/mask helpers, read_poll_timeout, a chip id
and a few dle_info fields. Copying the functions verbatim into one file
with a ~120-line compat header (`rtw89_compat.h`) and resolving the
#defines automatically from reg.h/mac.h/core.h (compile, collect
undeclared names, pull their #define, repeat: 311 defines) is far less
error-prone than retyping register sequences. Only the DLE/HFC step needs
SDIO-specific tables, which rtw89 lacks; those come from the vendor driver
(dle_mem_sdio_8852b SCC, hfc_*_sdio_8852b). Same approach should carry the
BB/RF table code (rtw8852b_table.c) for milestone 3c.

### RTL8852BS: PHY (BB/RF) registers over SDIO, and loading rtw89's 8852B tables — pending (built 2026-12-11, not run) — **0.7.1 status: confirmed on hardware (Milk-V Jupiter, 12-11w, 2026-12-14: WPA2 join, Netfarer over Wi-Fi)**

- PHY registers are the BB address + 0x10000 (rtw89 `rtw89_phy_gen_ax.cr_base`), RF direct access at 0xe000/0xf000 + 0x10000. That overlaps the SDIO TX FIFO address range (`(ch_dma << 12) | 0x10000`), but Realtek's vendor driver (`reg_read32_sdio()`/`reg_write32_sdio()`, `_sdio.c`) still accesses them by CMD53 at that address on the 8852B: the WLAN register domain goes up to 0x1ffff, and `chk_patch_reg_sdio()` (which would send 0x10000+ to the indirect window) is disabled for all 8852B cuts. Beacon's rtw89 does the same, but first compares four PHY registers read by CMD53 and through the indirect window (0x1040/0x1044/0x1048), and keeps 0x10000+ on the indirect window if any differ.
- The 8852B BB/RF/NCTL tables (rtw89 `rtw8852b_table.c`, ~14.5k entries) choose their branches by RFE type (logical e-fuse 0x2ca, `rtw8852bx_efuse.rfe_type`) and chip cut. RF writes go through the SWSI registers (2-4 SDIO transfers each), so loading the RF tables costs several thousand CMD53s.
- Porting method, the same as the MAC init: copy the rtw89 functions and tables verbatim into one file, resolve names with a script that pulls only the `#define`s and enums gcc reports as missing, and replace the chip-ops indirections with `#define`s. Every step ends with an SDIO error count, so a failed step returns an error instead of running on.
- The 8852B calibration data is partly outside the logical WiFi e-fuse map: rtw89 reads 128 physical bytes at 0x580 ("phycap": thermal / PA bias trim, TSSI trim, gain compensation) separately. A driver that only dumps the 0x000-0x4bf WiFi map and converts it to the logical map misses them; Beacon now reads them with the rest of the e-fuse.
- The RF calibration (`rtw8852b_rfk.c`) builds unchanged on top of the same shim once rtw89's state structs (DACK, IQK, DPK, TSSI, RFK MCC, e-fuse gain, power trim, one channel context) are in the device struct. Linux upstream rtw89 has no SDIO for the 8852B: `__rtw8852bx_read_efuse()` returns -EOPNOTSUPP for any HCI other than PCIe/USB, so an SDIO port must parse the e-fuse itself.
- The RX filter bits in R_AX_RX_FLTR_OPT (0xce20) are "check" bits: set = drop what fails the check. rtw89 clears A1_MATCH (bit 1), BC (bit 2) and BCN_CHK_EN (bit 7) while scanning so beacons from every BSS reach the host; the default after MAC init only passes your own BSS's beacons.
- Status: steps 1 (tables), 2 (RF calibration), 3 (channel switch) and 4 (beacon sniff on channel 6) compile; not yet run on hardware (first card with them: 12-11i).

### K1: no thermal protection for the 1.6 GHz boot clock (2026-12-11) — k1_thermal guard built, **pending (untested on hardware)**

* **Why:** the loader boost (entry above) runs both clusters at 1.6 GHz / 1.05 V, and Beacon had no K1 temperature reading at all. The vendor U-Boot device trees Beacon boots with have no sensor node (only mainline and vendor Linux DTs do).
* **Sensor facts:** block at 0xd4018000; clocks/reset APBC 0x6c (bit 0 bus, bit 1 core, bit 2 reset, set = held). Init: INT_EN 0x14 = 0xffffffff (all masked), TIME 0x0c low 24 bits = filter period 3 << 20 | 0xf << 4 | 0xf, PCTRL 0x00 clear SW_CTRL 21:18 and CTUNE 11:8, set RAW_SEL bit 7 + TEMP_MODE bit 3 + ENABLE bit 0, PCTRL2 0x04 bits 15:14 = 0 (24 MHz), EN 0x08 |= 0x1f, then PCTRL HW_AUTO bit 23. Sensor n: 16-bit field at 0x20 + (n / 2) × 4 (odd n: bits 31:16), °C = value − 278. Sensors 3 and 4 are the clusters (vendor `sensor_range = <3 4>`). Trips: vendor 95/105 °C passive, 115 °C critical; mainline 85 °C passive, 115 °C critical.
* **Fix:** new driver `src/add-ons/kernel/drivers/power/k1_thermal/` (README there): `/dev/power/k1_thermal/0` (pch_thermal interface) + guard thread (urgent-display priority, 1 s): ≥ 95 °C 1.6 GHz → 1228.8 MHz, ≥ 110 °C → 614.4 MHz, < 85 °C one step up per second, never above the start clock; unreadable cluster sensor → 1228.8 MHz and no step up. Voltage untouched (1.05 V). Clock changes = vendor SPL sequence, serialized under one lock in one thread, 100 ms bounded; a timeout stops all further changes. On the vendor U-Boot DTs it binds to the clock-controller node (`spacemit,k1x-ccu` / `ky,x1-ccu`).
* **Known gap:** if the driver does not attach, nothing guards the 1.6 GHz clock: check for the `k1_thermal: CPU thermal guard on` line on every K1 test.

### Orange Pi RV2 USB under Milk-V's card U-Boot: no firmware regression found; the board's hub has also been missing under Orange Pi's own U-Boot since 2026-12-08. dwc3_k1 now also drives vcc5v_otg and dumps PHY and pin state once (2026-12-11) — pending (not yet on a board)
* **Seen (12-11k, card U-Boot = spacemit uboot-2022.10 aebacc0c, kernel DT = Orange Pi `x1_orangepi-rv2.dtb`):** dwc3_k1 brings the xHCI up and GPIO79 and GPIO123 read 1. For 12 s both root ports stay at `PORTSC 0x2a0` (powered, RxDetect, no connect), with LTSSM in RxDetect and no port change. 12-11i (deb1 DT, GPIO79 0) looked the same.
* **This is not caused by the card U-Boot.** The logs show the same thing under Orange Pi's SPI U-Boot ever since 2026-12-08 ~14:50 (see the entry "K1 USB on the Orange Pi RV2: no devices since 15:15"). In `serial-logs/rv2_2026-12-09_195551_ttyUSB0.log`, 21:47:22-21:47:26, Orange Pi's U-Boot (model "... orangepi-rv2 board") prints `SWITCH_REG1@switch1: enabling` and `vcc3v3-pcie ... enabling`, initialises DWC3 + USB 2 PHY + "USB3 PHY init", and then `scanning bus dwc3@c0a00000 for devices... 1 USB Device(s) found`. That one device is the root hub; on 12-08 before 14:50 it found 5 (root hub, both GL3510 halves, keyboard, mouse). On 12-09 20:01, after the board had been unplugged, Orange Pi's own Linux image had no USB either. No RV2 boot after 12-08 14:50 in `serial-logs/` or PROGRESS.md shows any USB device. The GL3510's USB 2 half needs nothing from the SoC except power to pull D+ up, and it is missing under every firmware. So the 12-11k result is the same old fault, not a new regression.
* **P1 SWITCH1 does not fix USB:** Orange Pi's U-Boot turned SWITCH1 on in the 12-09 boot above and still found no hub. The loader's RV2 SWITCH1-on fix may still matter for the AP6256 Wi-Fi (see the Wi-Fi entry). No RV2 DT names a consumer for switch1; the vendor Linux DT keeps it boot-on + always-on without one.
* **What the two U-Boots actually do differently for RV2 USB** (sources: Orange Pi `x1_orangepi-rv2.dts`, `drivers/power/regulator/ky-hub-regulator.c` and `drivers/phy/ky/*` at 89bff4a7; Milk-V `k1-x_deb1.dts`; vendor Linux `x1_orangepi-rv2.dts`):
  * Orange Pi: drives `ky,usb-hub` vbus GPIO123 and GPIO79 high (hub regulator, default 10 ms delay). Drives the fixed regulator `vcc5v_otg` (GPIO126, always-on, boot-on, `u-boot,dm-spl`) high and `vcc3v3_pcie` (GPIO116) high. Puts pads 79/123/124/126 in GPIO function (mux 0).
  * Milk-V deb1: drives `spacemit,usb-hub` hub-gpios 123 + 124 and vbus GPIO97, with `regulator-force-boot-off` (switched off again before the OS starts). Has no regulator on GPIO126 or GPIO116, and GPIO79's pad is not in its gpio-range.
  * Vendor Linux: `usb3hub` uses vbus GPIO123 only ("usb3 hub pwr and output vbus"). GPIO79 is `earphone-sw-gpio` (audio), GPIO126 is the OTG controller's VBUS, GPIO116 is PCIe1 power and GPIO124 is a camera power-down.
  * The USB 2 PHY and combo PHY drivers are the same code in both U-Boots: 0xbec4 PLL divider, REG01 0x60ef, REG0D 0x1c and REG04 auto-clear on the USB 2 PHY; combo 0x68=0, 0x48=0x603a2276, 0x08=0x97c, 0x18=0. dwc3_k1 writes the same USB 2 PHY values and does Linux's read-modify-write of the combo PHY. The USB 2 path does not depend on the combo PHY, and both ports show no connect.
* **Change (dwc3_k1):**
  1. For parity with Orange Pi's U-Boot: if the DT has a `regulator-fixed` named `vcc5v_otg` with always-on/boot-on, its `gpio` is driven to the active level (`enable-active-high`). It is logged as `K1: usb: vbus: regulator vcc5v_otg (always-on in the DT) GPIO126 driven high`. Only that exact name is matched. The Jupiter DT has no regulator-fixed node, and JH7110 boards never load the driver.
  2. A read-only state dump, at most twice per boot: after bring-up, and at 3 s if neither port has connected. It prints APMU USB words; DWC3 GCTL/GSTS/GUSB2PHYCFG/GUSB3PIPECTL/LTSSM/LNMCC; USB 2 PHY 0x00-0x20/0x34/0x88/0x98; combo PHY 0x08/0x18/0x48/0x68/0x84; and the level, direction and MFPR pad word of GPIO 79/97/116/123/124/126.
* **Reading the dump:** on the USB 2 PHY line, bit 0 of 04 = PLL ready. `GPIO123 1 out` with a pad mux (bits 2:0) of 0 means the hub enable really reaches the pin. If all of that is right and the ports still show `ccs 0/0`, the hub is unpowered or broken. Measure the GL3510 supplies (5 V in, 3.3 V/1.2 V) and VBUS on the USB-A ports, and compare with the Jupiter's dump (same driver, working hub).
* **Files:** `src/add-ons/kernel/busses/usb/dwc3_k1/dwc3_k1.cpp`, `src/add-ons/kernel/busses/usb/dwc3_k1/README.md`.
* **Lesson:** before calling something a firmware regression, find the last boot where it worked under the old firmware, not just the last boot that ran the old firmware.

### CONFIRMED (12-11o): Orange Pi RV2 AP6256 CMD5 under spacemit U-Boot, part 2: GPIO116

**Cause:** Orange Pi's U-Boot DT has a fixed regulator "vcc3v3_pcie" on
GPIO116, and that rail also powers the AP6256 module, even though the RV2
Linux DT names it as PCIe1 power. Spacemit's k1-x_deb1 DT never drives
GPIO116, so under spacemit's U-Boot the module has no power and stays
silent. **Fix:** sdhci_k1 drives GPIO116 high on the RV2 before the
WL_REG_ON cycle. **Result 12-11o (RV2, spacemit U-Boot):** GPIO116 went
from input, 0, pad 0xb040 to output, 1, pad 0xd040. CMD5 answered on the
first try (OCR 0xb0ffff00), the bwfm firmware came up (BCM4345 rev 9), and
the scan listed 4 WPA2 networks. P1 "other" registers, read-only: 0x97=0x0
0x9e=0xc0 0x1d=0x3 0x92=0x0 0x99=0x0 0x7e=0x0 0xab=0xf0. SWITCH1 (0x59
bit 0): 12-11l showed it is not enough on its own, and no boot has tested
GPIO116 without it. The loader still sets it, because then both rails
match the known-good Orange Pi U-Boot state. Lesson for other boards: when
a radio is silent under a different U-Boot, compare the fixed regulators
in the two U-Boot DTs, not only the PMIC; a rail named for one device can
power another.

Investigation notes, as written before the test:

SWITCH1 on (12-11l) did not bring CMD5 back. Comparing the good 12-09 boot
(Orange Pi SPI U-Boot) with 12-11l: same APMU SDH1 clock, same pads (we set
GPIO15-20 and GPIO67 ourselves; those pads are not in a switchable K1 IO
power domain), same failure shape before (card silent: CMD8/CMD5 time out,
CMD0 fine). SPL and board code of the two U-Boots are the same; the
difference is the U-Boot DT. Orange Pi's x1_orangepi-rv2.dts has a fixed
regulator "vcc3v3_pcie" on GPIO116 (active high, always-on, boot-on) that
its U-Boot drives high ("vcc3v3-pcie-regulator ... enabling" in the good
log); spacemit's k1-x_deb1 DT has nothing on GPIO116. On the Jupiter (same
reference design) GPIO116 is the Wi-Fi WL_REG_ON. Fix tried for the next
image: sdhci_k1 drives GPIO116 high (pad MUX0, pull-up, 1.8 V DS2 as the
vendor Linux DT) before the WL_REG_ON cycle on the RV2 only; settings
`k1_sdio_power_gpio none` turns it off. SDIO bring-up traces are now on by
default on the RV2 too, and the loader logs the other spm8821 "switch"
registers (0x97 0x9e 0x1d 0x92 0x99 0x7e 0xab) read-only.

### PENDING (12-11): RTL8852BS milestone 4b: SDIO TX on the 8852B (rtw89) — **0.7.1 status: confirmed on hardware (Milk-V Jupiter, 12-11w, 2026-12-14: WPA2 join, Netfarer over Wi-Fi)**

How the TX path is built, for anyone porting rtw89 to SDIO (Linux rtw89 has
no SDIO transport): rtw89's AX `rtw89_core_fill_txdesc` WD (24-byte body +
24-byte info) plus STF_MODE (body dword 0 bit 10; the vendor driver sets it
for SDIO, rtw89 for USB), then one CMD53 to the channel FIFO
`(ch << 12) | 0x10000 | ceil(len/8)`. Management frames: channel 8 (B0MG),
QSEL 0x12, HW SSN select/mode 1. Data: channel 0 (ACH0), QSEL 0. Room check
(vendor `tx_allow_data_ch`): public pages in `R_AX_SDIO_TXPG_WP` (0x1110,
bits 12:0) >= ceil((len + 32 + 24) / 128) * 2, and the channel's used WD
pages (0x1114 + ch/2*4, low/high half) below the HFC max. Before TX:
WL-only antenna/PTA (GNT_WL SW high, GNT_BT SW low via the LTE indirect
register 0x38; `B_AX_LTE_MUX_CTRL_PATH`, 0x70 bit 26: without it BT owns
the arbiter and management TX stalls, as reported by the LiberNT driver on
the same K1 board family) and rtw89's default CMAC table for MAC ID 0.
Not yet run on hardware. Files: src/add-ons/kernel/drivers/network/wlan/
rtw89/rtw89_tx_ax.c, if_rtw89_sdio.c (rtw_tx_room, rtw_tx_frame,
rtw_tx_task, rtw_tx_setup).

### PENDING (12-11): RTL8852BS milestone 4c: address CAM, role and join info (rtw89) — **0.7.1 status: confirmed on hardware (Milk-V Jupiter, 12-11w, 2026-12-14: WPA2 join, Netfarer over Wi-Fi)**

On AX chips there is no MAC-address register: A1 matching (and so the
hardware ACK) comes from the address CAM, which the firmware writes from
the H2C_CL_MAC_ADDR_CAM_UPDATE (class 6, func 0) body; on the 8852B the
body is the 60-byte v0 layout (addrcam_ver 0, no w15 update mode). Order
used (rtw89 `rtw89_mac_vif_init` / `rtw89_core_sta_link_assoc`, station
subset): port 0 update (R_AX_PORT_CFG_P0 0xC400: net type, RX BSSID fit,
TSF sync, FUNC_EN; BCN_SPACE 0xC414), role maintain (class 8 func 4)
CREATE, join info (class 8 func 0, 1 word on AX) disconnected, address CAM
with our MAC; BSSID into the CAM before sending AUTH; at RUN: port INFRA,
join info connected, CAM with the AID. Not yet run on hardware. Files:
rtw89/rtw89_join_ax.c, if_rtw89_sdio.c (rtw_h2c_mac, rtw_join_update).

### PENDING (12-11): RTL8852BS milestone 4d: assoc CMAC table and firmware RA (rtw89) — **0.7.1 status: confirmed on hardware (Milk-V Jupiter, 12-11w, 2026-12-14: WPA2 join, Netfarer over Wi-Fi)**

The 8852B firmware does rate adaptation itself once it gets the RA H2C
(cat OUTSRC 2, class RA 1, func MACIDCFG 0; 16-byte AX body: mode bits
CCK/OFDM/HT, BW, MAC ID, SS, SGI/LDPC/STBC, 64-bit rate mask in rtw89's
bit order: CCK 0-3, OFDM 4-11, HT 1SS 12-19, HT 2SS 24-31). Data frames
then go out with the WD's USE_RATE off and fallback on. Before it, rtw89
sends the "assoc" CMAC table (CCTLINFO_UD with RTS/data fallback,
RTS lowest rate, UL/DL, port). The C2H receive ack echoes the H2C's
category, so the same ack wait works for cat 2. Not yet run on hardware.
Files: rtw89/rtw89_tx_ax.c (rtw89_ax_assoc_cmac_tbl, rtw89_ax_ra),
if_rtw89_sdio.c (rtw_h2c_send, rtw_ra_start).

### PENDING (12-11): RTL8852BS on 12-11p: unexpected join, TX unproven, a network missing (rtw89) — **resolved: no driver bug (the network was the user's own; the gate stays), TX fixed by 4f**

* **Update 12-11:** the "stranger's" network was the user's own (they
  clicked it), so there was no auto-join bug; the gate and logging stay.
  The missing network (Steelers) is a neighbour's and is dropped.

* **Join with a stranger's network:** OpenBSD net80211 (Haiku compat)
  reaches AUTH only when `ic_des_essid` matches the BSS and, for a WPA2
  BSS, `IEEE80211_F_RSNON` is set (`ieee80211_match_bss()`: no SSID ->
  ASSOCFAIL_ESSID; privacy without RSN -> ASSOCFAIL_PRIVACY). Both are set
  only by ioctl: `IEEE80211_IOC_HAIKU_JOIN` (wpa_supplicant, on net_server's
  join) -> SIOCS80211NWID / WPAPSK / WPAPARMS, each ENETRESET (the
  repeated "interface up" lines). The syslog shows `wlan_control 16`
  (ROAMING) and `78` (STA_INFO) just before, i.e. wpa_supplicant's bsd
  driver attaching. No network is saved in the settings, so the join was
  requested at run time (Deskbar/Network or a command). bwfm and aic8800
  join the same way (from ic_des_essid). The driver now gates AUTH on an
  ioctl-chosen SSID and logs the requesting team.
* **TX:** the 8852B TX power tables (by-rate, offset, limits, RU limits,
  TX shape: rtw89 `rtw8852bx_set_txpwr()` per channel; the LiberNT driver
  also programs them on every channel switch) are never written by this
  port; only the 0 dBm reference is. TSSI is not run either. Suspect #1
  for "frames counted as sent, no probe responses". The 4b2 TX report and
  register check tell MAC-side loss from air-side weakness.
* **Missing "Steelers":** 3c heard 1 beacon in 3 s on channel 6 (74
  frames); a 100 TU beacon should give ~30. Suspects: CCK reception
  (beacons at 1 Mbit/s), no DIG/dynamic gain, weak signal. The 4b2 scan
  log counts CCK vs OFDM beacons.

### CONFIRMED (12-11, source comparison): RTL8852BS SDIO TX page rules, SpacemiT v1.19.17-248 vs Armbian

Same in both: chk_rqd_pg_num formula (ple_rqd = ceil((pkt + WP_OFFSET + ple_rsvd 32
+ pd 24)/128) * 2, wde_rqd = 1), hfc_chcfg_sdio_8852b (ACH0-7/B0MG/B0HI min 2 max 102),
hfc_pubcfg_sdio_8852b (112/0/112/0), dle_mem_sdio_8852b SCC (wde_size13 126+2 x64,
ple_size13 688+16 x128, wde_qt12, ple_qt34/35), WP_SEC_RSVD 32 / WP_PLD_DESC 24, STF_MODE.
SpacemiT differences: (1) chk_fs_enuf wants wp_aval >= ple_rqd + MAC_AX_SDIO_CHECK_ENOUGH_SIZE,
but that is 0 unless CONFIG_PHL_WKARD_TXEN_ISSUE, which no SpacemiT Makefile sets;
(2) ud_fs refreshes only the H2C or only the data counters per call, and the room
re-check loop sleeps 5 ms (1 CPU) / 200 us between reads instead of spinning;
(3) sdio_pre_init moved to common code and adds set_sd_reset_sdio (0x04 bit 15 APDM_HPDN
per platform setting); (4) u16 -> u32 sizes. Result: Beacon rtw_tx_room() and the
HFC/DLE tables need no change (our WP_OFFSET is 0; we re-poll every 100 us, 50 ms cap).

### RTL8852BS: TX power tables never written (PENDING, 4f, 12-11) — **0.7.1 status: confirmed on hardware (Milk-V Jupiter, 12-11w, 2026-12-14: WPA2 join, Netfarer over Wi-Fi)**

Symptom (12-11p, Jupiter): scan worked, but no probe response to our own
probe requests and no auth answer, even from a strong AP (signal 96).
Cause suspected: the port wrote only the 0 dBm TX power reference. rtw89
writes the by-rate table (MAC 0xD2C0), rate offsets (0xD204), TX shape,
limit pages (0xD2EC) and RU limit pages (0xD33C) on every channel switch
(`__rtw8852bx_set_txpwr`); without them the limits keep their power-on
value. 4f copies that code and the 8852B tables (rtw8852b_table.c) and runs
it in `rtw89_ax_set_channel()`, regulatory domain WW (rtw89's default with
no country). Check on the board: the `4b2 TX check` 0xd2c0/0xd2ec values
from 12-11q (before) against the `txpwr ch N` lines (after).
Source: Linux rtw89 phy.c / rtw8852b_common.c / rtw8852b_table.c.

### RTL8852BS: WPA2 path and a dead 4b2 diagnostic (PENDING, 4e prep, 12-11) — **0.7.1 status: confirmed on hardware (Milk-V Jupiter, 12-11w, 2026-12-14: WPA2 join, Netfarer over Wi-Fi)**

* With no keys in the security CAM, OpenBSD net80211 (Haiku compat) runs
  the 4-way handshake in the kernel and does CCMP in software; the driver
  must hand protected frames up untouched (RX descriptor SW_DEC, as rtw89
  sees with no key) and send EAPOL-Key frames as plain data. 4e logs each
  EAPOL-Key frame (message 1/4..4/4), sends EAPOL at the lowest basic rate
  with a TX report, and counts protected data, MAC-decrypted/ICV-flagged
  frames and net80211's EAPOL/CCMP counters (`4e stats`).
* Bug found in 4b2: the "first probe response to our own probe request"
  line was unreachable because the scan diagnostics branch took every
  probe response first; 12-11r cannot print it. Fixed in 4e.

### Haiku WPA2 join on OpenBSD-stack drivers times out if the driver restarts on ENETRESET (PENDING, 4e2, 12-11) — **0.7.1 status: confirmed on hardware (Milk-V Jupiter, 12-11w, 2026-12-14: WPA2 join, Netfarer over Wi-Fi)**

* Haiku's wpa_supplicant joins OpenBSD-stack drivers with the HAIKU_JOIN
  ioctl (the 4-way handshake runs in the kernel's net80211) and gives up
  after 15 s without B_NETWORK_WLAN_JOINED (leave + "Failed to join
  network. (Incorrect password?)"). The compat layer issues three ioctls
  (SSID, PSK, WPA parameters); each returns ENETRESET (-2147454950, normal).
* rtw89 (12-11r) did stop + init on each ENETRESET: net80211 freed all
  nodes (INIT) and began a new 38-channel pass (~15 s), so association
  finished as the timeout fired and the handshake never had time.
* Fix: while scanning, keep the scan and node table on those ioctls and
  call `ieee80211_end_scan()` at the next dwell tick so net80211 picks from
  the networks already heard. Other OpenBSD-stack ports with slow scans
  (many channels, slow bus) should do the same.

### RTL8852BS: station RX filter at RUN blocks EAPOL 3/4 and own beacons (PENDING, 4e3, 12-11) — **0.7.1 status: workaround confirmed on hardware (12-11w, 2026-12-14); restoring the station filter is the follow-up**

12-11t: after ASSOC -> RUN the driver restored the RX filter value it had
before scanning (R_AX_RX_FLTR_OPT 0xCE20 with A1 match, broadcast check,
beacon BSSID check: rtw89's station value). EAPOL 1/4 arrived, 2/4 was sent
and ACKed, then nothing: own-BSS beacons fell to ~0 and the AP's 3/4 came
up only after the scan reopened the filter (three unACKed copies). The
filter now stays open while joined (net80211 filters in software; hardware
ACKs come from the address CAM). Likely root cause, to confirm: the
address/BSSID CAM fields the MAC uses for these checks (rtw89 v0 CAM:
BSSID CAM, port/band, A1 SMA) do not match what the checks expect.
* **Follow-up (after 0.7.1):** restore the station RX filter at RUN once our
  address/BSSID CAM entry matches rtw89's (`rtw89_cam_fill_addr_cam_info()`,
  `rtw89_cam_fill_bssid_cam_info()`); test that own-BSS beacons and unicast
  EAPOL still arrive with the checks on. Until then every frame on the
  channel crosses the SDIO bus (more CPU and bus load, no functional loss).
  `if_rtw89_sdio.c`, `rtw_newstate_task()`.

### OpenBSD net80211 ports: encapsulate in the start routine, or EAPOL 4/4 goes out encrypted (PENDING, 4e4, 12-11) — **0.7.1 status: confirmed on hardware (Milk-V Jupiter, 12-11w, 2026-12-14: WPA2 join, Netfarer over Wi-Fi)**

`ieee80211_recv_4way_msg3()` queues message 4/4 (`ieee80211_send_eapol_key()`
-> `ifq_enqueue()` + `if_start()`) and only afterwards installs the PTK and
sets `IEEE80211_NODE_TXPROT`. `ieee80211_encap()` marks a frame protected
when TXPROT is set, so a driver that defers `ieee80211_encap()` to a task
(needed on SDIO/USB, where the bus I/O sleeps) sends 4/4 encrypted with the
new PTK; the AP drops it, repeats 3/4 and never installs our key (12-11u on
the RTL8852BS: 3/4 retried at +1.4, +6.4, +16.4, +26.4 s; net80211 counted
CCMP errors). OpenBSD's own drivers encapsulate in `if_start`. Fix in rtw89:
`rtw_start()` now runs `ieee80211_encap()`/`ieee80211_encrypt()` when the
frame is queued and hands the 802.11 frame to the TX task.
Haiku-side OpenBSD-stack drivers whose start routine defers encap have the same race.

### SpacemiT K1 TWSI8 / P1: polled I2C must wait for ICR.TB and the STOP, or restart and power-off fail (PENDING, 12-11)

Seen on the Milk-V Jupiter (Bianbu 2.1.1 SPL + OpenSBI + U-Boot on the SD
card): power-off ends on "you can now turn off the computer"; restart looks
like power-off. Serial (12-11 21:30): the P1 PWR_CTRL2 *read* works (0x0),
the P1 "alive" read right after it fails silently, and every PWR_CTRL2
*write* times out (3 attempts); afterwards ICR 0x202000, ISR 0xc000x (UB +
ACKNAK: unit still busy), SDA stuck low. The SoC watchdog fallback then
resets the SoC, but the SPL fails with "mmc block read error" / "Unsupported
Boot Device". The same code worked on the Orange Pi RV2 on 12-08 (timing
luck; it booted from SPI NOR).

Why: the polled master (OpenBSD smtiic.c style) returned from a byte as soon
as ISR showed TX empty / RX full and then cleared ICR.IUE. Those ISR bits
come before the controller has clocked the ACK/NAK bit and the STOP, so the
unit was switched off in mid-byte with ICR.TB/STOP still set; the next
transfer started on a busy bus and timed out, and the P1, sending the last
bit of 0x00 / 0xf0 (a 0), kept SDA low. Only the first transfer after each
unit reset worked, which is exactly the log. The Bianbu OpenSBI has no K1
SRST device, so with the P1 write failed SRST returns and power-off stops at
the "safe to turn off" screen.

Why a SoC-only reset cannot boot the card: U-Boot switches the SD card to
1.8 V UHS (P1 LDO1 = vqmmc reads 1800 mV at loader time). The card leaves
1.8 V mode only on a power cycle, but vmmc is P1 DCDC4, the always-on 3.3 V
system rail; no GPIO card switch on these boards. The SPL sets LDO1 back to
3.3 V (u-boot,dm-spl, init 3.3 V) and talks 3.3 V to a card still in 1.8 V
mode. So restart must go through the P1 SW reset (full power cycle); the
watchdog stays only as a last resort (fine for SPI NOR boot).

Fix (`src/system/kernel/arch/riscv64/arch_k1_restart.cpp`): transfer method
of upstream OpenSBI `fdt_i2c_spacemit.c` + vendor Linux PIO: unit reset
before every transfer, unit enabled for the whole transfer, a byte is done
when the hardware clears ICR.TB (then ISR ACKNAK/BED/ALD checked), after the
STOP wait for ISR.UB/IBB clear and SDA/SCL high before IUE off; bounded bus
recovery before each transfer and after errors (unit reset, then up to 9
SCL pulses with RST_CYC = 1 + ICR.RSTREQ, bit 11, as the vendor driver
does); 3 tries per register with the failing step logged; PWR_CTRL2 written
"blind" (only our bit) if it cannot be read. The loader's copy
(`arch_k1_cpufreq.cpp`) has the same race but hides it with re-init retries
and read-back checks.

## Milk-V Mars: no USB-A ports, the firmware DT disables PCIe 0 (the VL805) (2026-12-14) — CONFIRMED on the Mars (12-14c: link Gen2 x1, VL805 found, USB works)

* **Seen (Mars, image 12-14b, factory Milk-V U-Boot 2021.10 of Jul 22 2023 / OpenSBI 1.2):** desktop and Ethernet work, keyboard and mouse on the USB-A ports do not. Only one `starfive_pcie: init` runs, for `apb 0x2c000000` (PCIe 1): "no perst-gpios in DT, assuming GPIO 28", "port 1 link down (LNKSTA 0x140)", "current Gen1 x0". U-Boot also prints only `starfive_pcie pcie@2C000000: Starfive PCIe bus probed.`, where the VisionFive 2 and Orange Pi RV print it for `pcie@2B000000` too. The same image finds the VL805 on those boards, always on PCIe 0 (`apb 0x2b000000`, "port 0 link up").
* **Why:** the Mars's VIA VL805 is on **PCIe 0**, as on the VisionFive 2 (mainline `jh7110-milkv-mars.dts` enables pcie0 + pcie1 with the common pins, PERST# GPIO 26/28; RenkuOS's PLDA driver says the same: "the factory U-Boot of the Milk-V Mars ... [leaves] PCIe0, the VL805 USB 3 controller" off). The factory U-Boot is built from the StarFive VF2_v3.0.4 tree, whose `starfive_visionfive2.dts` had `&pcie0 { status = "disabled"; }` and cdns3 `dr_mode = "host"`; StarFive enabled pcie0 only on 2023-08-10 (milkv-mars/mars-buildroot-sdk commit f4abec39, "dts: starfive: Enable pcie0 and set cdns3 mode to device"), after the factory build. Beacon uses the firmware's DT, and our driver skipped every node that is not "okay", so PCIe 0 was never touched. PCIe 1 has nothing on it, so its link-down is normal; the PERST# guess was not the problem.
* **Fix:** `starfive_pcie` accepts the disabled `pcie@2B000000` node when the DT root is a Milk-V Mars (compatible `milkv,mars` or a model starting "Milk-V Mars" without "CM"; not the Mars CM). Mars only: PERST# held 300 ms and 300 ms after release (U-Boot `starfive_pcie_init_port()` / RenkuOS cold start; no firmware ever enabled this port), link polled up to 2 s, and new log lines: "Milk-V Mars: pcie@2b000000 is "disabled" ... enabling it", "Milk-V Mars: port 0 = VL805 ...", "Mars: PHY0 mode word ...", "Mars pins (firmware / PERST# asserted / PERST# released): GPIO26/27/32/28/29/21 ...", "port 0 link up after N polls". VisionFive 2, VF2 Lite and Orange Pi RV take none of these paths. `src/add-ons/kernel/busses/pci/starfive/StarFivePCIe.{cpp,h}`.
* **Watch for:** the VisionFive 2 showed false USB over-current on every VL805 port when the OS cold-started PCIe 0 without U-Boot's `pci enum` (entry above). The Mars always cold-starts this port. If the next Mars log shows "in an over current state" on the VL805 hub ports, the next step is RenkuOS's hub over-current re-power (their `bus_managers/usb/Hub.cpp`, MIT) or finding what U-Boot's enumeration does for the VL805.
* **Not this:** the cdns3_jh7110 `ControllerReset() failed CMD_HCRST` on the USB-C / USB 2 port at 0x10110000 is a separate problem (also on other boards).

## Milk-V Mars: VL805 MSI never arrives when the OS cold-starts PCIe 0 — root port Memory Space bit (2026-12-14) — CONFIRMED on the Mars (12-14d: 0 missed interrupts, keyboard and mouse normal, user)

* **Seen (Mars, image 12-14c):** with PCIe 0 brought up by the OS (entry above), the VL805 enumerates and xhci says "using message signaled interrupts", but the mouse moves in big fast jumps and keys lag (same devices fine on the VisionFive 2). The log has "VL805: missed event interrupt #1..#20" from the first event on, each with `STS 0x8`/`0x18` (EINT set) and `IMAN 0x2` (IP set): the VL805 raised every interrupt and none reached the CPU, so xhci only saw events through its 100 ms fallback poll. No "bridge error event" lines. On the Orange Pi RV / VF2 the same image shows only a handful of misses over a whole session, with `STS 0x0` (late, not lost).
* **Why:** on the boards that work, U-Boot's PCI auto-config enumerated PCIe 0 and set the root port's command register to Memory Space + Bus Master (also visible: root port `line_size 08`, which only U-Boot writes). Haiku's PCI bus manager never sets Memory Space on a bridge on riscv64 (bus enumeration is PowerPC/m68k only), and only adds Bus Master to the parent bridges when a driver enables bus mastering (the Mars log shows "enabled bus-mastering for bridge 0 0:0:0", which never appears on the RV, where it was already on). So on the Mars the root port ran with Memory Space off: inbound DMA (event ring writes) worked, but the MSI memory write to the bridge doorbell (IMSI_ADDR 0x190, decoded through root-port BAR0 at PCI address 0) was not latched. RenkuOS's PLDA driver sets both bits on a cold start (`PldaPCIController::ConfigureJH7110Bridge()`), and Linux enables them through `pci_enable_device()` on the port. Strong circumstantial evidence; the next Mars log decides it.
* **Fix:** `starfive_pcie` sets Memory Space + Bus Master in the root port command register after setting up the bus numbers and windows, when either is off (status half written as 0, since its bits are RW1C). On firmware-initialised ports it only logs the value. New decisive log lines: "root port command 0x0000 -> 0x0006 ...", "port N: PLIC 56 handler install: No error", "port N: IMASK_LOCAL ... IMSI_ADDR register ...", "port N PLIC 56 interrupt #1..#8 (then #100, #1000, ...): ISTATUS_LOCAL ..., ISTATUS_MSI ...". `src/add-ons/kernel/busses/pci/starfive/StarFivePCIe.{cpp,h}`.
* **Safety net (xhci, VL805 only):** the fallback poll is now adaptive: after 3 misses in a row with no real event interrupt in between it polls every 4 ms ("polling every 4 ms until one arrives"), and the first real interrupt drops it back to 100 ms ("back to 100 ms fallback polling"). Cost while fast: 250 wake-ups/s, each a ring read plus one PCIe register read (well under 1% of one core). Also a per-second summary "VL805: last 1000 ms: N event interrupts, M missed ..." (first 30 active seconds, then once a minute and only with misses). `src/add-ons/kernel/busses/usb/xhci.{cpp,h}`.
* **Next Mars log:** expect "root port command 0x0000 -> 0x0006" (or 0x0004 -> 0x0006) for port 0, "PLIC 56 interrupt #1" lines with ISTATUS_LOCAL bit 28 (0x10000000) and a non-zero ISTATUS_MSI, and per-second summaries with event interrupts > 0 and missed 0. If the PLIC 56 lines never appear and "polling every 4 ms" shows up, MSI is still lost (look next at IMSI_ADDR register value and the STG syscon AXI slave settings); input should still feel normal thanks to the 4 ms poll.

### USB gamepad unplugged while open: update thread outlives its data (taken from RenkuOS)

*Pending* (2026-12-14). Seen: none on Beacon yet; RenkuOS fixed it this month. Cause: after the last close, `JoystickProtocolHandler`'s update thread can still be on its way out when a pad is unplugged, and the handler's data is freed under it. Fix: remember the last update thread and wait for it (1 s timeout) before the data goes. File: `src/add-ons/kernel/drivers/input/hid_shared/JoystickProtocolHandler.{cpp,h}`. Source: RenkuOS/Source (MIT, merged 2026-12-13, PR #1000 by atomozero); taken unchanged.

### Unplugging a USB gamepad panics "USB object did not become idle!" (2026-12-14)

*Pending* (built; seen on a Milk-V Mars, 12-14e). Seen: pulling a USB pad (HORIPAD for Switch) out of the VL805 → `PANIC: USB object did not become idle!` from `Pipe::~Pipe()` ← `Device::ClearEndpoints()` ← `XHCI::FreeDevice()` in the usb explore thread. KDL also listed 18 "joystick update" threads, one per game launch.
Causes:
1. `Object::WaitForIdle()` (`src/add-ons/kernel/bus_managers/usb/Object.cpp`, also linked into the host-controller drivers) waited only 20 × 100 µs = 2 ms for cancelled transfers to be freed, and tested the retry counter, which panics even when the object went idle on the last try. **Fix taken from RenkuOS (MIT, merged 2026-12-13):** wait up to 2 s and test the reference count.
2. `JoystickProtocolHandler::_Update()` waited for a report with `B_INFINITE_TIMEOUT`. Many pads only report changes, so after the last close the update thread never re-checked `fUpdateThread` and stayed behind; each open spawned another. Fix (Beacon): wait at most 100 ms (a timeout just loops), and `Open()` waits up to 500 ms for the previous thread to finish before spawning a new one.
Files: `bus_managers/usb/Object.cpp`, `drivers/input/hid_shared/JoystickProtocolHandler.cpp`. Rebuild `usb`, `usb_hid` and the host drivers (`<usb>xhci` etc.).
