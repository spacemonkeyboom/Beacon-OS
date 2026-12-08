<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright 2026, The Beacon Project. -->

# Third-party sources: wave511_jh7110

Most of this directory is Beacon's own MIT code. Two files use facts and
the command order from the Chips&Media `wave5` driver as shipped in the
StarFive Linux tree (`starfive-tech/linux`, branch
`JH7110_VisionFive2_6.12.y_devel`, commit
`4cecf169f38eb94b40e307f5f870055e4d9d64f1`,
`drivers/media/platform/chips-media/wave5`). Those files are dual
licensed `GPL-2.0 OR BSD-3-Clause`; Beacon takes them under
**BSD-3-Clause**, keeps the notice `Copyright (C) 2021-2023 CHIPS&MEDIA
INC`, and carries the full BSD-3-Clause text in `decode.cpp`. Nothing GPL
is used. No source lines were pasted; register offsets, command values,
buffer-size formulas and the command order were rewritten as new code
(polling instead of an IRQ thread, Haiku areas, SiFive Flush64).

| File | License | Why |
|------|---------|-----|
| `kernel_interface.cpp` | MIT (Beacon) | Device-manager and FDT glue, ioctl dispatch. No third-party code. |
| `syscrg.cpp`, `syscrg.h` | MIT (Beacon) | PMU, clocks and resets. Beacon constants. The SYS resets go through the `jh7110_clock_reset` module (RenkuOS, MIT; `headers/private/drivers/fdt_clock_reset.h`) when it is present, so they share its lock with the other drivers. |
| `firmware.cpp` | MIT (Beacon), init offsets from wave5 (BSD-3-Clause) | chagall.bin load. `write_init_params()` and the remap write order follow `wave5_vpu_init()` / `remap_page()` in `wave5-hw.c`. |
| `firmware.h` | MIT (Beacon) | Declarations. |
| `decode.cpp` | MIT AND BSD-3-Clause | H.264 decode proof. Offsets from `wave5-regdefine.h`; sizes from `wave5-vpuconfig.h`, `wave5-vpuapi.h`, `wave5-vpu.h`; command order from `wave5-hw.c`, `wave5-vpuapi.c`, `wave5-vpu-dec.c`, `wave5-vpu.c`. The bitstream ring (free-space rule, wrap, `W5_UPDATE_BS` 0x8000 after a refill, end flag only at the real end) follows `wave5_vpu_dec_update_bitstream_buffer()`, `wave5_vpu_dec_set_bitstream_flag()` and `write_to_ringbuffer()`. The version-2 diagnostics take two facts from wave5: `BSOPTION_RD_PTR_VALID_FLAG` is bit 31 (`wave5.h`), and StarFive flushes buffers of 512 KiB and more with `sifive_ccache_flush_entire()` rather than per-line Flush64 (`wave5_flush_l2_cache()`, `wave5-vdi.c`); the `--flush-l2` option imitates that by reading 4 MiB through the 2 MiB L2. The version-3 stall diagnostics use the wave5 offsets `W5_RET_DEC_NOTIFICATION` (0x144), `W5_RET_DEC_PIC_POC` (0x164), `W5_RET_DEC_REALLOC_INDEX` (0x178), `W5_RET_QUERY_DEBUG_PRI_REASON` (0x114), `W5_GDI_BUS_CTRL`/`STATUS` (0x88f0/0x88f4), the query `GET_DEBUG_INFO` (0x61), and the clear/set mask use of `UPDATE_DISP_FLAG` from `wave5_dec_clr_disp_flag()` / `wave5_dec_set_disp_flag()` (`wave5-hw.c`). The task-buffer size `vlc_buf_size × VLC_BUF_NUM + param_buf_size × WAVE521_COMMAND_QUEUE_DEPTH` follows `wave5_vpu_dec_register_framebuffer()`; the version-4 `--task-pct` / `--vlc-num` options and the high-water scan are Beacon code. The version-6 streaming session takes from wave5: the command `W5_FLUSH_INSTANCE` (0x10) for a seek (`wave5_vpu_hw_flush_instance()`, `wave5_vpu_flush_instance()`), `W5_RET_DEC_NOTIFICATION` read as the sequence-change flags (`wave5_vpu_dec_get_result()`), display index -1 as the sequence end (`DISPLAY_IDX_FLAG_SEQ_END`, `wave5-vpuapi.h`), and the planar 4:2:0 linear-buffer layout (`cbcr_interleave` / `nv21` 0, chroma `stride/2`, `wave5-vpu-dec.c`). The feed/decode/get-frame split, PTS FIFO, display queue and NV12/I420 copy-out are Beacon code. Version 7 (`GET_FRAME_PLANES`, the unrolled copy-out, the `WAVE511_OPEN_FLUSH_ONE_FENCE` test switch, length-based `GET_INFO`) uses no further vendor facts; it is Beacon code. |
| `decode.cpp`, `firmware.cpp` (2026-12-06 additions) | MIT AND BSD-3-Clause | Seek: the ring continues at `GET_BS_RD_PTR` after `W5_FLUSH_INSTANCE` with wr = rd, as `streamoff_output()` (`wave5-vpu-dec.c`). Decoded index -2 = `DECODED_IDX_FLAG_SKIP` (`wave5-vpuapi.h`). Recovery: the order and values of `wave5_vpu_reset()` (`wave5-hw.c`): `W5_VPU_BUSY_STATUS` cleared, `W5_VPU_RET_VPU_CONFIG0` bits 16/22/28 select the backbone, `W5_BACKBONE_BUS_CTRL_VCPU` (0xfe10) 0xff / status 0xfe14 = 0, `W5_BACKBONE_BUS_CTRL_VCORE0` (0x8e10) 0x7 / status 0x8e14 = 0x3f, `W5_COMBINED_BACKBONE_BUS_CTRL` (0xfe10) 0x7, or `W5_GDI_BUS_CTRL` (0x88f0) 0x100 / status 0x88f4 = 0x3f, then `W5_VPU_RESET_REQ` (0x50) = `W5_RST_BLOCK_ALL` 0x3fffffff until `W5_VPU_RESET_STATUS` (0x54) = 0, then the bus control registers back to 0; FIO read through `W5_VPU_FIO_CTRL_ADDR`/`W5_VPU_FIO_DATA` (`wave5_wait_fio_readl()`); firmware copied again and reset before the remap as `wave5_vpu_init()`. Rewritten as new code, no lines pasted. |
| `decode.h`, `wave511_ioctl.h` | MIT (Beacon) | Declarations and the ioctl contract. |
| `run.cpp`, `run.h` | MIT (Beacon) | Old remap sketch. Not built. |
| `Jamfile`, `README.md`, `THIRD_PARTY.md` | MIT (Beacon) | Build file and notes. |

`chagall.bin` is not in this tree. It is the Chips&Media binary from
`starfive-tech/soft_3rdpart` (`wave511/firmware`), redistributed only with
its own `LICENSE.txt`.

## StarFive vendor SDK constants (2026-12-03)

The task-buffer layout values VLC_BUF_NUM = 3 and COMMAND_QUEUE_DEPTH = 4
(task buffer = vlc_buf_size * 3 + param_buf_size * 4, W5_CMD_NUM_CQ_DEPTH_M1
= 3) are facts taken from the Chips&Media / StarFive vendor SDK
(`starfive-tech/soft_3rdpart`, branch JH7110_VisionFive2_devel,
`wave511/code/vpuapi/vpuconfig.h` and `wave511/code/vpuapi/wave/wave5.c`),
which is the SDK that ships `chagall.bin`. That code is
`LGPL-2.1 OR BSD-3-Clause`, Copyright (c) 2019, Chips&Media; Beacon takes
the BSD-3-Clause option. No source lines were copied.
