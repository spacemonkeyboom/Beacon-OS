#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright 2026, Beacon contributors.
"""Build a Beacon SD card image for SpacemiT K1 boards (Orange Pi RV2,
Milk-V Jupiter) from a finished Beacon MMC image (the JH7110 layout).

The JH7110 image and its build rules stay untouched: this script only reads
it, takes the BFS partition and the EFI loader out of it and lays them down
on a GPT card the K1 vendor U-Boot understands:

  p1  EFI system partition, GPT partition NAME "bootfs" (vendor U-Boot
      board_late_init() looks for a partition with that name), FAT, holding
      EFI/BOOT/BOOTRISCV64.EFI and the env files env_x1.txt (Orange Pi RV2,
      board "x1"), env_k1-x.txt (Milk-V Jupiter) and env_k1x.txt (spare)
  p2  Haiku BFS, last on the card

The env file is imported with "env import -t" before autoboot and makes
autoboot start our EFI loader with U-Boot's own device tree. Nothing is
ever written to SPI NOR.

Usage: beacon-k1-image.py <beacon.mmc.image> <out.image> [--esp-mib N]
Needs mtools (mcopy, mformat) on the build host. Python standard library only.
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

ESP_TYPE = uuid.UUID("c12a7328-f81f-11d2-ba4b-00a0c93ec93b")
BFS_TYPE = uuid.UUID("42465331-3ba3-10f1-802a-4861696b7521")  # Haiku BFS

ENV_NAMES = ["env_x1.txt", "env_k1-x.txt", "env_k1x.txt"]

# One U-Boot variable per line ("env import -t"). bootdelay 3 so the
# maintainer can stop autoboot with our card in. beacon_boot loads the EFI
# loader from the bootfs partition U-Boot itself found (bootfs_devname,
# boot_devnum, bootfs_part are set by vendor board code) and starts it with
# U-Boot's control device tree (M0 plan: ${fdtcontroladdr}).
ENV_TEXT = (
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


def read_mbr(path):
    with open(path, "rb") as f:
        mbr = f.read(SECTOR)
    if mbr[510:512] != b"\x55\xaa":
        sys.exit("%s: no MBR signature" % path)
    parts = []
    for i in range(4):
        e = mbr[446 + 16 * i:446 + 16 * (i + 1)]
        ptype = e[4]
        start, count = struct.unpack("<II", e[8:16])
        parts.append((ptype, start, count))
    return parts


def copy_range(src, dst, offset, length, dst_offset=0):
    with open(src, "rb") as fi, open(dst, "r+b" if os.path.exists(dst)
            else "wb") as fo:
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
        + struct.pack("<QQQ", first, last, 0)
        + n + b"\0" * (72 - len(n)))


def gpt_header(disk_uuid, current, backup, first_usable, last_usable,
        entries_lba, entries_crc):
    hdr = bytearray(struct.pack("<8sIIIIQQQQ16sQIII",
        b"EFI PART", 0x00010000, 92, 0, 0, current, backup,
        first_usable, last_usable, disk_uuid.bytes_le, entries_lba,
        128, 128, entries_crc))
    struct.pack_into("<I", hdr, 16, zlib.crc32(bytes(hdr)) & 0xffffffff)
    return bytes(hdr) + b"\0" * (SECTOR - len(hdr))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("mmc_image")
    ap.add_argument("out_image")
    ap.add_argument("--esp-start-mib", type=int, default=4)
    ap.add_argument("--esp-mib", type=int, default=64)
    args = ap.parse_args()

    if os.path.exists(args.out_image):
        sys.exit("%s exists; not overwriting" % args.out_image)

    parts = read_mbr(args.mmc_image)
    efi = parts[0]
    bfs = parts[1]
    if efi[0] != 0xef or bfs[0] != 0xeb:
        sys.exit("unexpected MBR layout: %r" % (parts,))

    work = tempfile.mkdtemp(prefix="beacon-k1-")
    loader = os.path.join(work, "BOOTRISCV64.EFI")
    src_fat = "%s@@%d" % (args.mmc_image, efi[1] * SECTOR)
    subprocess.check_call(["mcopy", "-n", "-i", src_fat,
        "::EFI/BOOT/BOOTRISCV64.EFI", loader])

    # FAT image for the ESP
    esp_sectors = args.esp_mib * MIB // SECTOR
    fat = os.path.join(work, "esp.fat")
    with open(fat, "wb") as f:
        f.truncate(args.esp_mib * MIB)
    subprocess.check_call(["mformat", "-i", fat, "-T", str(esp_sectors),
        "-h", "64", "-s", "32", "-v", "BOOTFS", "::"])
    subprocess.check_call(["mmd", "-i", fat, "::EFI", "::EFI/BOOT", "::fdt"])
    subprocess.check_call(["mcopy", "-i", fat, loader,
        "::EFI/BOOT/BOOTRISCV64.EFI"])
    for name in ENV_NAMES:
        p = os.path.join(work, name)
        with open(p, "w") as f:
            f.write(ENV_TEXT)
        subprocess.check_call(["mcopy", "-i", fat, p, "::" + name])
    readme = os.path.join(work, "BEACON.TXT")
    with open(readme, "w") as f:
        f.write("Beacon test card for SpacemiT K1 boards (Orange Pi RV2, "
            "Milk-V Jupiter).\nThe env_*.txt files make the vendor U-Boot "
            "start EFI/BOOT/BOOTRISCV64.EFI.\nNothing on this card writes "
            "SPI NOR.\n")
    subprocess.check_call(["mcopy", "-i", fat, readme, "::BEACON.TXT"])

    # Layout (LBAs)
    esp_first = args.esp_start_mib * MIB // SECTOR
    esp_last = esp_first + esp_sectors - 1
    bfs_first = (esp_last + 1 + (MIB // SECTOR) - 1) // (MIB // SECTOR) \
        * (MIB // SECTOR)
    bfs_sectors = bfs[2]
    bfs_last = bfs_first + bfs_sectors - 1
    total = bfs_last + 1 + 33 + (MIB // SECTOR)  # backup GPT + slack
    total = (total + (MIB // SECTOR) - 1) // (MIB // SECTOR) * (MIB // SECTOR)
    last_usable = total - 34

    with open(args.out_image, "wb") as f:
        f.truncate(total * SECTOR)
    copy_range(fat, args.out_image, 0, args.esp_mib * MIB,
        esp_first * SECTOR)
    copy_range(args.mmc_image, args.out_image, bfs[1] * SECTOR,
        bfs_sectors * SECTOR, bfs_first * SECTOR)

    disk_uuid = uuid.uuid4()
    entries = gpt_entry(ESP_TYPE, uuid.uuid4(), esp_first, esp_last, "bootfs")
    entries += gpt_entry(BFS_TYPE, uuid.uuid4(), bfs_first, bfs_last,
        "Beacon")
    entries += b"\0" * (128 * 128 - len(entries))
    entries_crc = zlib.crc32(entries) & 0xffffffff

    # protective MBR
    pmbr = bytearray(SECTOR)
    count = min(total - 1, 0xffffffff)
    pmbr[446:462] = struct.pack("<BBBBBBBBII", 0, 0, 2, 0, 0xee, 0xff, 0xff,
        0xff, 1, count)
    pmbr[510:512] = b"\x55\xaa"

    primary = gpt_header(disk_uuid, 1, total - 1, 34, last_usable, 2,
        entries_crc)
    backup = gpt_header(disk_uuid, total - 1, 1, 34, last_usable,
        total - 33, entries_crc)
    with open(args.out_image, "r+b") as f:
        f.seek(0)
        f.write(pmbr)
        f.write(primary)
        f.write(entries)
        f.seek((total - 33) * SECTOR)
        f.write(entries)
        f.write(backup)

    shutil.rmtree(work)
    print("K1 image %s: %d MiB; bootfs LBA %d-%d, BFS LBA %d-%d"
        % (args.out_image, total * SECTOR // MIB, esp_first, esp_last,
            bfs_first, bfs_last))


if __name__ == "__main__":
    main()
