#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright 2026, Beacon contributors.
"""Build the Beacon 0.7.1 SD card image for ALL supported boards (StarFive
JH7110: Orange Pi RV, VisionFive 2, VisionFive 2 Lite; SpacemiT K1: Orange
Pi RV2, Milk-V Jupiter) from a finished Beacon MMC image (0.7 MBR layout).

The MBR image and its build rules stay untouched; this script reads it and
lays the same pieces down on a GPT card. Entry numbers stay as in the MBR
image, because the JH7110 vendor U-Boots pick partitions by number:

  entry 1  EFI system partition at 4 MiB, 64 MiB, GPT NAME "bootfs":
             EFI/BOOT/BOOTRISCV64.EFI   the Haiku EFI loader (all boards)
             uEnv.txt                   JH7110 (Orange Pi RV / VF2 distro
                                        boot, partition 1): fdt_loaddtb
             env_x1.txt                 Orange Pi RV2 vendor U-Boot
             env_k1-x.txt               Milk-V Jupiter vendor U-Boot
             env_k1x.txt                spare K1 name
             fdt/k1-x_milkv-jupiter.dtb Milk-V Jupiter DT; env_k1-x.txt uses
                                        it when the SpacemiT U-Boot did not
                                        identify the board (blank EEPROM ->
                                        k1-x_evb control DT, USB disabled).
                                        Otherwise U-Boot's own DT is used.
           K1 vendor U-Boot board_late_init() looks for a partition whose
           GPT name is "bootfs" and imports env_<board>.txt from it.
  entry 3  FAT at 68 MiB, 32 MiB: vf2_uEnv.txt (StarFive SDK U-Boot,
           bootpart=3, on the VisionFive 2 / Lite)
  entry 2  Haiku BFS at 100 MiB, LAST on the card so beacon_growfs can grow
           it to the end of the card (it moves the backup GPT, see
           docs/beacon/FILL-CARD.md)

Usage: beacon-gpt-image.py <beacon.mmc.image> <out.image>
Needs mtools (mcopy, mformat, mmd, mdir) on the build host. Python standard
library only. Nothing is ever written to SPI NOR by anything on the card.
"""

import argparse
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import uuid
import zlib

SECTOR = 512
MIB = 1024 * 1024
LBA_PER_MIB = MIB // SECTOR

ESP_TYPE = uuid.UUID("c12a7328-f81f-11d2-ba4b-00a0c93ec93b")
DATA_TYPE = uuid.UUID("ebd0a0a2-b9e5-4433-87c0-68b6b72699c7")  # basic data
# K1 boot chain entries use the same type as Milk-V's cards (Linux data).
K1_BOOT_TYPE = uuid.UUID("0FC63DAF-8483-4772-8E79-3D69D8477DE4")
BFS_TYPE = uuid.UUID("42465331-3ba3-10f1-802a-4861696b7521")   # Haiku BFS

K1_ENV_NAMES = ["env_x1.txt", "env_k1-x.txt", "env_k1x.txt"]
# The SpacemiT U-Boot (Milk-V Jupiter) imports env_k1-x.txt / env_k1x.txt;
# the Orange Pi RV2 U-Boot imports env_x1.txt.
K1_SPACEMIT_ENV_NAMES = ["env_k1-x.txt", "env_k1x.txt"]
JUPITER_DTB = "k1-x_milkv-jupiter.dtb"
RV2_DTB = "x1_orangepi-rv2.dtb"

# One U-Boot variable per line ("env import -t"); same text as the K1 test
# cards that booted the Orange Pi RV2 (build/scripts/beacon-k1-image.py).
K1_ENV_TEXT = (
    "bootdelay=3\n"
    "beacon_boot=echo Beacon K1: starting the EFI loader from "
    "${bootfs_devname} ${boot_devnum}:${bootfs_part}; "
    "if load ${bootfs_devname} ${boot_devnum}:${bootfs_part} "
    "${kernel_addr_r} EFI/BOOT/BOOTRISCV64.EFI; then "
    "bootefi ${kernel_addr_r} ${fdtcontroladdr}; fi; "
    "echo Beacon K1: EFI loader did not start\n"
    "autoboot=run beacon_boot\n"
    "bootcmd=run beacon_boot\n"
)

# SpacemiT U-Boot: a Jupiter with a blank EEPROM gets the k1-x_evb control
# DT (USB host disabled). With product_name unset, an EVB name or the
# Jupiter's own, boot with fdt/k1-x_milkv-jupiter.dtb (Beacon supports no
# other SpacemiT-U-Boot board); otherwise, or if the file is missing, with
# U-Boot's own DT.
K1_SPACEMIT_ENV_TEXT = (
    "bootdelay=3\n"
    "beacon_pick_dt=setenv beacon_dt ${fdtcontroladdr}; "
    "echo Beacon K1: product_name ${product_name}; "
    # Orange Pi RV2: its EEPROM names it x1_orangepi-rv2, which Milk-V's
    # U-Boot does not know, so U-Boot falls back to its deb1 tree. Give it
    # Orange Pi's own U-Boot tree, the one Beacon is tested on.
    "if test \"${product_name}\" = x1_orangepi-rv2 "
    "|| test \"${product_name}\" = k1-x_orangepi-rv2 "
    "|| test \"${product_name}\" = k1_orangepi-rv2; then "
    "if load ${bootfs_devname} ${boot_devnum}:${bootfs_part} ${dtb_addr} "
    "fdt/" + RV2_DTB + "; then setenv beacon_dt ${dtb_addr}; "
    "echo Beacon K1: Orange Pi RV2 device tree; fi; fi; "
    "if test -z \"${product_name}\" || test \"${product_name}\" = k1_evb "
    "|| test \"${product_name}\" = k1-x_evb "
    "|| test \"${product_name}\" = k1_deb1 "
    "|| test \"${product_name}\" = k1-x_deb1 "
    "|| test \"${product_name}\" = k1-x_milkv-jupiter "
    "|| test \"${product_name}\" = k1_milkv-jupiter; then "
    "if load ${bootfs_devname} ${boot_devnum}:${bootfs_part} ${dtb_addr} "
    "fdt/" + JUPITER_DTB + "; then setenv beacon_dt ${dtb_addr}; "
    "echo Beacon K1: Milk-V Jupiter device tree; fi; fi\n"
    "beacon_boot=echo Beacon K1: starting the EFI loader from "
    "${bootfs_devname} ${boot_devnum}:${bootfs_part}; run beacon_pick_dt; "
    "if load ${bootfs_devname} ${boot_devnum}:${bootfs_part} "
    "${kernel_addr_r} EFI/BOOT/BOOTRISCV64.EFI; then "
    "bootefi ${kernel_addr_r} ${beacon_dt}; fi; "
    "echo Beacon K1: EFI loader did not start\n"
    "autoboot=run beacon_boot\n"
    "bootcmd=run beacon_boot\n"
)

README_TEXT = (
    "Beacon SD card for the StarFive JH7110 boards (Orange Pi RV,\n"
    "VisionFive 2, VisionFive 2 Lite) and the SpacemiT K1 boards (Orange Pi\n"
    "RV2, Milk-V Jupiter). uEnv.txt (JH7110), vf2_uEnv.txt (partition 3,\n"
    "VisionFive 2) and env_*.txt (K1) make each board's own U-Boot start\n"
    "EFI/BOOT/BOOTRISCV64.EFI. Nothing on this card writes SPI NOR.\n"
    "On the K1 boards the card also carries SpacemiT's SD boot chain\n"
    "(GPT partitions fsbl, env, opensbi, uboot, from Milk-V's Bianbu 2.1.1;\n"
    "source: github.com/spacemit-com/uboot-2022.10 aebacc0c, opensbi\n"
    "7947489e), which the K1 runs before its own SPI flash.\n"
    "\n"
    "Milk-V Jupiter, booting by hand at the U-Boot => prompt:\n"
    "  mmc dev 0\n"
    "  load mmc 0:1 ${dtb_addr} fdt/k1-x_milkv-jupiter.dtb\n"
    "  load mmc 0:1 ${kernel_addr_r} EFI/BOOT/BOOTRISCV64.EFI\n"
    "  bootefi ${kernel_addr_r} ${dtb_addr}\n"
)


# SpacemiT K1 boot chain for SD boot (bootinfo header, FSBL/SPL, env,
# OpenSBI, U-Boot), copied unchanged from Milk-V's Bianbu 2.1.1 card image;
# see data/beacon/k1_boot/PROVENANCE. The K1 BootROM tries the SD card
# before SPI NOR, so with these the K1 boards run this U-Boot from the card
# and never touch their own flash. SPL finds OpenSBI and U-Boot by GPT
# partition name; the entries go after Beacon's own so partition numbers
# 1-3 stay as they were.
K1_BOOT_PARTS = [
    # (file, partition name, first LBA, sectors)
    ("fsbl.bin", "fsbl", 256, 512),
    ("env.bin", "env", 768, 128),
    ("opensbi.bin", "opensbi", 2048, 2048),
    ("uboot.bin", "uboot", 4096, 4096),
]
K1_BOOTINFO = "bootinfo_sd.bin"


def read_mbr(path):
    with open(path, "rb") as f:
        mbr = f.read(SECTOR)
    if mbr[510:512] != b"\x55\xaa":
        sys.exit("%s: no MBR signature" % path)
    parts = []
    for i in range(4):
        e = mbr[446 + 16 * i:446 + 16 * (i + 1)]
        start, count = struct.unpack("<II", e[8:16])
        parts.append((e[4], start, count))
    return parts


def copy_range(src, dst, offset, length, dst_offset):
    with open(src, "rb") as fi, open(dst, "r+b") as fo:
        fi.seek(offset)
        fo.seek(dst_offset)
        left = length
        while left > 0:
            chunk = fi.read(min(left, 8 * MIB))
            if not chunk:
                sys.exit("short read from %s" % src)
            fo.write(chunk)
            left -= len(chunk)


def gpt_entry(type_uuid, part_uuid, first, last, name):
    n = name.encode("utf-16-le")
    return (type_uuid.bytes_le + part_uuid.bytes_le
        + struct.pack("<QQQ", first, last, 0) + n + b"\0" * (72 - len(n)))


def gpt_header(disk_uuid, current, backup, first_usable, last_usable,
        entries_lba, entries_crc):
    hdr = bytearray(struct.pack("<8sIIIIQQQQ16sQIII", b"EFI PART",
        0x00010000, 92, 0, 0, current, backup, first_usable, last_usable,
        disk_uuid.bytes_le, entries_lba, 128, 128, entries_crc))
    struct.pack_into("<I", hdr, 16, zlib.crc32(bytes(hdr)) & 0xffffffff)
    return bytes(hdr) + b"\0" * (SECTOR - len(hdr))


def mtools(*args):
    subprocess.check_call(list(args), stdout=subprocess.DEVNULL)


def new_fat(path, mib, label):
    with open(path, "wb") as f:
        f.truncate(mib * MIB)
    mtools("mformat", "-i", path, "-T", str(mib * LBA_PER_MIB), "-h", "64",
        "-s", "32", "-v", label, "::")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("mmc_image")
    ap.add_argument("out_image")
    ap.add_argument("--k1-dtb-dir", default=os.path.join(
        os.path.dirname(os.path.abspath(__file__)), "..", "..", "data",
        "beacon", "k1_dtb"))
    ap.add_argument("--k1-boot-dir", default=os.path.join(
        os.path.dirname(os.path.abspath(__file__)), "..", "..", "data",
        "beacon", "k1_boot"))
    args = ap.parse_args()

    if os.path.exists(args.out_image):
        sys.exit("%s exists; not overwriting" % args.out_image)

    parts = read_mbr(args.mmc_image)
    efi, bfs, vf2 = parts[0], parts[1], parts[2]
    if efi[0] != 0xef or bfs[0] != 0xeb or vf2[0] != 0x0c:
        sys.exit("unexpected MBR layout (want ef/eb/0c): %r" % (parts,))

    work = tempfile.mkdtemp(prefix="beacon-gpt-",
        dir=os.path.dirname(os.path.abspath(args.out_image)))
    try:
        src_esp = "%s@@%d" % (args.mmc_image, efi[1] * SECTOR)
        src_vf2 = "%s@@%d" % (args.mmc_image, vf2[1] * SECTOR)
        loader = os.path.join(work, "BOOTRISCV64.EFI")
        uenv = os.path.join(work, "uEnv.txt")
        vf2env = os.path.join(work, "vf2_uEnv.txt")
        mtools("mcopy", "-n", "-i", src_esp, "::EFI/BOOT/BOOTRISCV64.EFI",
            loader)
        mtools("mcopy", "-n", "-i", src_esp, "::uEnv.txt", uenv)
        mtools("mcopy", "-n", "-i", src_vf2, "::vf2_uEnv.txt", vf2env)

        # ESP ("bootfs")
        esp_mib = 64
        esp = os.path.join(work, "esp.fat")
        new_fat(esp, esp_mib, "BOOTFS")
        mtools("mmd", "-i", esp, "::EFI", "::EFI/BOOT", "::fdt")
        mtools("mcopy", "-i", esp, loader, "::EFI/BOOT/BOOTRISCV64.EFI")
        mtools("mcopy", "-i", esp, uenv, "::uEnv.txt")
        for name in K1_ENV_NAMES:
            p = os.path.join(work, name)
            with open(p, "w") as f:
                f.write(K1_SPACEMIT_ENV_TEXT if name in K1_SPACEMIT_ENV_NAMES
                    else K1_ENV_TEXT)
            mtools("mcopy", "-i", esp, p, "::" + name)
        dtb = os.path.join(args.k1_dtb_dir, JUPITER_DTB)
        if not os.path.isfile(dtb):
            sys.exit("missing %s" % dtb)
        mtools("mcopy", "-i", esp, dtb, "::fdt/" + JUPITER_DTB)
        dtb = os.path.join(args.k1_dtb_dir, RV2_DTB)
        if not os.path.isfile(dtb):
            sys.exit("missing %s" % dtb)
        mtools("mcopy", "-i", esp, dtb, "::fdt/" + RV2_DTB)
        readme = os.path.join(work, "BEACON.TXT")
        with open(readme, "w") as f:
            f.write(README_TEXT)
        mtools("mcopy", "-i", esp, readme, "::BEACON.TXT")

        # VF2 FAT (entry 3)
        vf2_mib = 32
        vf2fat = os.path.join(work, "vf2.fat")
        new_fat(vf2fat, vf2_mib, "BEACON VF2")
        mtools("mcopy", "-i", vf2fat, vf2env, "::vf2_uEnv.txt")

        # Layout (LBAs), 1 MiB aligned
        esp_first = 4 * LBA_PER_MIB
        esp_last = esp_first + esp_mib * LBA_PER_MIB - 1
        vf2_first = esp_last + 1
        vf2_last = vf2_first + vf2_mib * LBA_PER_MIB - 1
        bfs_first = vf2_last + 1
        bfs_last = bfs_first + bfs[2] - 1
        total = bfs_last + 1 + LBA_PER_MIB       # backup GPT + slack
        total = (total + LBA_PER_MIB - 1) // LBA_PER_MIB * LBA_PER_MIB
        last_usable = total - 34

        with open(args.out_image, "wb") as f:
            f.truncate(total * SECTOR)
        copy_range(esp, args.out_image, 0, esp_mib * MIB, esp_first * SECTOR)
        copy_range(vf2fat, args.out_image, 0, vf2_mib * MIB,
            vf2_first * SECTOR)
        copy_range(args.mmc_image, args.out_image, bfs[1] * SECTOR,
            bfs[2] * SECTOR, bfs_first * SECTOR)

        for fname, _, first, count in K1_BOOT_PARTS:
            path = os.path.join(args.k1_boot_dir, fname)
            if os.path.getsize(path) > count * SECTOR:
                sys.exit("%s does not fit its partition" % path)
            copy_range(path, args.out_image, 0, os.path.getsize(path),
                first * SECTOR)

        disk_uuid = uuid.uuid4()
        entries = gpt_entry(ESP_TYPE, uuid.uuid4(), esp_first, esp_last,
            "bootfs")
        entries += gpt_entry(BFS_TYPE, uuid.uuid4(), bfs_first, bfs_last,
            "Beacon")
        entries += gpt_entry(DATA_TYPE, uuid.uuid4(), vf2_first, vf2_last,
            "vf2boot")
        for _, name, first, count in K1_BOOT_PARTS:
            entries += gpt_entry(K1_BOOT_TYPE, uuid.uuid4(), first,
                first + count - 1, name)
        entries += b"\0" * (128 * 128 - len(entries))
        entries_crc = zlib.crc32(entries) & 0xffffffff

        pmbr = bytearray(SECTOR)
        with open(os.path.join(args.k1_boot_dir, K1_BOOTINFO), "rb") as f:
            bootinfo = f.read()
        if len(bootinfo) > 440:
            sys.exit("K1 bootinfo overlaps the MBR partition table")
        pmbr[0:len(bootinfo)] = bootinfo
        pmbr[446:462] = struct.pack("<BBBBBBBBII", 0, 0, 2, 0, 0xee, 0xff,
            0xff, 0xff, 1, min(total - 1, 0xffffffff))
        pmbr[510:512] = b"\x55\xaa"
        primary = gpt_header(disk_uuid, 1, total - 1, 34, last_usable, 2,
            entries_crc)
        backup = gpt_header(disk_uuid, total - 1, 1, 34, last_usable,
            total - 33, entries_crc)
        with open(args.out_image, "r+b") as f:
            f.write(pmbr)
            f.write(primary)
            f.write(entries)
            f.seek((total - 33) * SECTOR)
            f.write(entries)
            f.write(backup)
    finally:
        shutil.rmtree(work)

    print("GPT image %s: %d MiB; bootfs LBA %d-%d, vf2boot LBA %d-%d, "
        "BFS LBA %d-%d" % (args.out_image, total * SECTOR // MIB, esp_first,
            esp_last, vf2_first, vf2_last, bfs_first, bfs_last))


if __name__ == "__main__":
    main()
