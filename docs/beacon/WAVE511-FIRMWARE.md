# Wave511 firmware: chagall.bin

Playback firmware for the JH7110 Chips&Media Wave511 decoder is one file, `chagall.bin`. It is not in linux-firmware. Nothing on this machine is a copy of it.

## File

| | |
|---|---|
| Name the loader opens | `chagall.bin` |
| Path in the vendor tree | `wave511/firmware/chagall.bin` |
| Install path the OMX decoder uses | `/lib/firmware/chagall.bin` |
| Size | 949120 bytes |
| Built-in C array | none. This tree has no `chagall.h` |

GitHub shows that object as a real blob of 949120 bytes (`Content-Range: bytes 0-180/949120` is binary, not a Git LFS pointer). The same repo's README says big packages use Git LFS; the GPU tarballs are the 130-byte pointers. This file is not one of them.

`wave511/code/config.h` defines `CORE_6_BIT_CODE_FILE_PATH` as `"chagall.bin"`. The comment on that macro says "for wave521". Both `PRODUCT_ID_511` and `PRODUCT_ID_521` select it. The only `chagall.bin` in the repo is the one under `wave511/firmware/`.

- Blob: https://github.com/starfive-tech/soft_3rdpart/blob/JH7110_VisionFive2_devel/wave511/firmware/chagall.bin
- Macro: https://github.com/starfive-tech/soft_3rdpart/blob/JH7110_VisionFive2_devel/wave511/code/config.h

## Who ships it

`starfive-tech/soft_3rdpart`, branch `JH7110_VisionFive2_devel` (the only branch on that repo). The top README calls the tree the third-party soft for the JH7110 SDK and names the WAVE511 package as the VPU decoder.

https://github.com/starfive-tech/soft_3rdpart/blob/JH7110_VisionFive2_devel/README.md

Not linux-firmware. `WHENCE` in linux-firmware lists two other Chips&Media files, and neither is this blob:

- `cnm/wave521c_k3_codec_fw.bin` for the mainline `wave5` driver (TI J721S2 WAVE521C)
- `cnm/wave633c_imx9_codec_fw.bin` for `wave6`

https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git/tree/WHENCE#n8041

Not a closed SDK-only drop. The same tree is the public vendor package the JH7110 buildroot SDK builds.

## License

Proprietary Chips&Media, and binary redistribution is allowed if the notice travels with the file. It is not "all rights reserved, no redistribution," and it is not an open-source license.

`wave511/firmware/LICENSE.txt` (1175 bytes, Copyright (C) 2022 Chips&Media, Inc.):

https://github.com/starfive-tech/soft_3rdpart/blob/JH7110_VisionFive2_devel/wave511/firmware/LICENSE.txt

The grant is "redistribution and use in binary form," only if:

1. The copyright notice, the conditions, and the disclaimer are reproduced in the documentation or other materials shipped with it.
2. The same, restated for binary form.
3. No reverse engineering, decompilation, or disassembly.

No source grant and no patent grant. The disclaimer is "as is," including no warranty of non-infringement.

Beacon can commit `chagall.bin` only with that license text beside it. Do not commit the blob alone. Do not treat it as free software. Do not disassemble it.

The same 1175-byte text is also `wave420l/firmware/LICENSE.txt` and `codaj12/LICENSE.txt`. linux-firmware's `LICENCE.cnm` (what `WHENCE` cites for the TI WAVE521C file) was not compared; that is a different blob.

## On this machine

None. A search under the home folder (skipping buildtools and gcc trees) found no `chagall.bin`, no `monet.bin`, and no `soft_3rdpart` checkout.

The StarFive 6.12 `wave5` driver requests a different name, `wave511_dec_fw.bin`. A 2026-11-28 VisionFive 2 report says a symlink of this 949120-byte `chagall.bin` to that name finished short streams and hung a 120-frame 1080p60 stream, and a 952768-byte file from Debian package `wave511-firmware` finished it. That report, the probe order, and the register offsets are in `WAVE511-LINUX.md`. Do not treat the two names as one file until both are hashed. Do not download either blob until a decode step needs it. The license rule above still applies to whichever blob is committed.

## How Linux loads it

The vendor kernel does not call `request_firmware` for this blob, and the device tree has no `firmware-name` for it. Userspace opens the file and the VPU API copies it into the codec.

The kernel module is `vpu.ko`, built from `wave511/code/vdi/linux/driver/vdec.c`. Compatible strings are `c&m,cm511-vpu` and `starfive,vdec`. The JH7110 node is the second one: `vpu_dec@130a0000` in `arch/riscv/boot/dts/starfive/jh7110.dtsi` on `starfive-tech/linux` `JH7110_VisionFive2_6.12.y_devel`. That node has no `firmware-name`. The `firmware-name` properties in the same dtsi are `hifi4_elf` and `e24_elf`, which are other coprocessors.

https://github.com/starfive-tech/linux/blob/JH7110_VisionFive2_6.12.y_devel/arch/riscv/boot/dts/starfive/jh7110.dtsi

What does load `chagall.bin`:

1. OpenMAX decoder components `OMX.sf.video_decoder.hevc` and `OMX.sf.video_decoder.avc` in `omx-il/component/video/wave5/dec/SF_OMX_Vdec_decoder.c` set `.fwPath = "/lib/firmware/chagall.bin"`. `InitDecoder` reads the product id. For `PRODUCT_ID_511` and `PRODUCT_ID_521` it passes that path to `LoadFirmware` (from `libsfdec.so`). `PRODUCT_ID_517` would use `CORE_7_BIT_CODE_FILE_PATH` (`vincent.bin`) instead. The JH7110 part is 511.
2. `LoadFirmware` in `wave511/code/sample_v2/helper/main_helper.c` `fopen`s the path and reads the whole file. Wave-series images are raw binary; the size passed down is `(bytes + 1) / 2` words.
3. `VPU_InitWithBitcode` hands that buffer to `Wave5VpuInit` in `wave511/code/vpuapi/wave/wave5.c`, which writes it with `VpuWriteMem` and `vdi_set_bit_firmware_to_pm`. The kernel driver maps the registers and the DMA memory. It does not contain the image.
4. The sample `dec_test` (`main_dec_test.c`) does the same read, but from a relative `chagall.bin` in the working directory (`CORE_6_BIT_CODE_FILE_PATH`). It parses `--fw-path` into `testConfig.fwPath` and then ignores it; the switch above overwrites the local `fwPath`. The README's bring-up list also names `chagall.bin` as the file to copy onto the board.

`vdec.c` does accept a `vpu_bit_firmware_info_t` write (512 `uint16` values) and can poke the old Coda `BIT_CODE_DOWN` registers. That struct is not `chagall.bin`. The Wave path in the same file skips that download.

Mainline `drivers/media/platform/chips-media/wave5/wave5-vpu.c` does call `request_firmware`, but only for `cnm/wave521c_k3_codec_fw.bin`, and only on compatible `ti,j721s2-wave521c`. The match table has no `starfive,vdec` and no `chagall.bin`. `WAVE511_CODE` (`0x5110`) exists in `wave5-vpuconfig.h` and is not wired to a firmware name. That mainline driver will not bind the JH7110 node and will not load this file. The StarFive 6.12 copy of `wave5` does match `starfive,vdec` and requests `wave511_dec_fw.bin`. See `WAVE511-LINUX.md`.

https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/drivers/media/platform/chips-media/wave5/wave5-vpu.c

## VisionFive 2 and VisionFive 2 Lite

No separate firmware for JH7110S shows up.

`soft_3rdpart` has one branch and one `chagall.bin`. The Lite board file `jh7110s-starfive-visionfive-2-lite.dts` on `JH7110_VisionFive2_6.12.y_devel` includes `jh7110-starfive-visionfive-2-v1.3b.dts`, which includes `jh7110-starfive-visionfive-2.dtsi`. That dtsi sets `&vpu_dec { status = "okay"; }` and does not set a firmware name. The Lite file does not delete `vpu_dec` and does not name another blob. The local `linux-starfive` checkout is `JH7110_VisionFive2_6.6.y_devel` and has no Lite dts; its `jh7110.dtsi` is the same Wave511 node, still with no firmware name.

https://github.com/starfive-tech/linux/blob/JH7110_VisionFive2_6.12.y_devel/arch/riscv/boot/dts/starfive/jh7110s-starfive-visionfive-2-lite.dts

## Not for playback

Do not load the Wave420L encoder firmware (`monet.bin`) or the CODAJ12 JPEG firmware for playback.
