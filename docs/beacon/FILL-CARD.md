<!-- SPDX-License-Identifier: MIT -->
# Fill the card: the boot volume grows to the whole SD card

Status: **pending** (host-tested on the laptop; in Beacon 0.5.2; not yet run on a board).

Like Raspberry Pi OS, a Beacon SD image now uses the whole card. Step 1
happens on the first boot. Step 2 happens on the restart after that.

## Card layout (MBR)

| Table entry | What | Where | Size |
|---|---|---|---|
| 1 | EFI FAT (loader, uEnv.txt) | 2 KiB | 32 MiB |
| 3 | VF2 FAT (`vf2_uEnv.txt`, VisionFive 2 / Lite U-Boot reads partition 3) | 33 MiB | 32 MiB |
| 2 | BFS "System Disk" | 65 MiB | 1400 MiB in the image, **then grows to the card end** |

Only the VF2 FAT has moved: it used to sit after BFS. The entry numbers are
the same as before, so U-Boot (`bootpart=3`) and the loader see no change.
There is no GPT, so there is no backup header at the end of the image that
would have to move.

## GPT cards (Beacon 0.7.1: one card for JH7110 and K1 boards)

From 0.7.1 the image is GPT (build/scripts/beacon-gpt-image.py), because
the SpacemiT K1 vendor U-Boot finds its boot partition by GPT name
(`bootfs`). Entry numbers and order stay as above:

| GPT entry | What | Where | Size |
|---|---|---|---|
| 1 | ESP, name `bootfs` (loader, uEnv.txt, env_x1.txt, env_k1-x.txt, env_k1x.txt, fdt/) | 4 MiB | 64 MiB |
| 3 | VF2 FAT (`vf2_uEnv.txt`) | 68 MiB | 32 MiB |
| 2 | BFS "System Disk" | 100 MiB | as in the MBR image, **then grows** |

A GPT has a backup header and entry array in the last 33 sectors of the
disk. Written to a bigger card, they sit at the end of the *image*; the
primary header points there (`alternate_lba`) and its `last_usable_lba`
stops the BFS entry from growing. On a GPT disk `beacon_growfs` therefore
rewrites the table itself (src/bin/beacon_growfs_gpt.h) instead of asking
the kernel to resize the entry:

1. new backup entry array + backup header at the end of the card
   (outside every partition), flushed;
2. primary header (new `alternate_lba`, `last_usable_lba`, entry 2 end,
   CRCs) and the primary entry array: LBA 1-33 in one write, flushed;
3. the protective MBR's size field.

Disk/partition GUIDs and names do not change. If power is lost after step
1, the old primary table is still valid (it still points at the old
backup, which is untouched); after step 2 both copies are new. Haiku's GPT
module reads the primary header and follows its `alternate_lba`, so both
states mount. The BFS grow on the next restart is the same as on MBR.
Host test: `sfdisk -V` on an image grown with the same code reports no
errors (2026-12-08, ~/beacon/local-build/k1-07_v1/gpt-test/growtest.cpp).

## How it works

1. **The image builder** formats BFS with `grow_reserve 262144`
   (`HAIKU_IMAGE_GROW_RESERVE` in `build/jam/DefaultBuildProfiles`, in MiB). The
   log is placed after enough room for the block bitmap of a 256 GiB volume.
   This costs 16 MiB. The room is marked as used, so the format is plain BFS.
2. **First boot:** the launch_daemon job `x-vnd.Beacon-fill-card` runs
   `beacon_growfs --first-boot`. It finds the BFS partition behind `/boot`. If
   it is the last partition of an MBR disk and the volume has room to grow,
   the tool changes only MBR entry 2 so that it ends at the end of the card
   (rounded down to 1 MiB, at most 256 GiB of BFS, below the 2 TiB MBR limit).
   The mounted volume is not touched. A notification asks the user to restart
   once.
3. **Next restart:** when BFS mounts and finds its partition bigger than the
   volume and a reserved gap in front of the log, it grows itself before
   anything else uses the volume (`Volume::_GrowToDevice()`). If the volume
   was not unmounted cleanly, BFS first replays its log and then grows. It writes zeroed
   bitmap blocks into the gap, flushes, and then writes the new size into the
   super block. No file data or metadata moves.
4. On that boot, `beacon_growfs` sees that the volume fills the card. It
   writes `/boot/system/settings/beacon/fill-card.done` and never runs again.

The tool does nothing (it logs why and marks itself done) when:

* the boot device is an image file;
* the disk is read-only;
* the disk uses neither an MBR nor a GPT (0.7.1);
* the boot volume is not BFS on a primary partition;
* another partition follows the boot partition (images built before this
  change);
* the volume has no reserved room (images built before this change);
* the card is less than 32 MiB bigger than the image.

On an error it writes the error to the log and the boot carries on. The next
boot tries again.

## Checking on the board

After the first boot:

```
cat /boot/system/var/log/beacon_growfs.log
cat /boot/system/settings/beacon/fill-card.state     # restart-pending
df /boot                                             # still ~1.4 GiB
```

Restart once, then:

```
df /boot                                             # ~card size
grep "growing volume\|volume grown" /var/log/syslog
cat /boot/system/settings/beacon/fill-card.done
```

The log should show `decision: resize` on the first boot and
`decision: none` / `done: the boot volume fills the card` after the restart.
You can run `beacon_growfs --dry-run` at any time to see what it would do;
it changes nothing.

## Host tests (laptop)

```
T=src/tests/add-ons/kernel/file_systems/bfs/beacon_grow
B=generated.riscv64/objects/linux/x86_64/release/tools/bfs_shell/bfs_shell
$T/run_host_test.sh  $B <work dir>                  # BFS grow, checkfs, 2 GB past old end
$T/run_math_test.sh  $B <work dir> [old .mmc.image] # partition decision math
$T/run_chain_test.sh $B <new-layout .mmc image> <work dir>   # whole card, end to end
```

## If something goes wrong

* **Power lost during step 2 (partition entry):** the MBR is one 512-byte
  sector, written in one go. Either the old entry or the new one is on the
  card. Both describe a valid partition that holds the unchanged volume.
* **Power lost during step 3 (BFS grow):** until the super block is written,
  only blocks inside the reserved gap change, and the old volume never reads
  them. The super block is one 512-byte sector, written after a cache flush.
  After a power loss the volume is either the old size (it grows on the next
  boot) or the new size, complete.
* **The volume does not grow after a restart:** look in the syslog for
  `bfs: grow` and `Replay log`. If the last shutdown was not clean (power
  cut, hang at shutdown), the BFS log holds transactions: BFS replays it
  first (`bfs: grow: log not clean, growing after the replay`) and then
  grows (`bfs: grow: done after replaying the log`). Images built before
  2026-12-04 evening skipped the grow on such a boot, so a board that never
  shut down cleanly stayed at 1.4 GiB with the state `restart-pending`; a
  newer image fixes such a card on its next boot (see FINDINGS.md).
* **Undo or stop it:** create `/boot/system/settings/beacon/fill-card.done`
  before the first boot (on the laptop with `bfs_shell`), or delete the job
  from `/boot/system/data/launch/system`. A partition that was already grown
  can stay that way: a BFS volume smaller than its partition is valid.
* **Recovery on the laptop:** `sfdisk -d` on the card shows the table. BFS
  can be checked with
  `bfs_shell --start-offset <p2 start bytes> --end-offset <p2 end bytes> /dev/sdX`
  and then `checkfs`.
* If all else fails, flash the image again. The card is never changed outside
  partition 2 and the table entry for partition 2.
