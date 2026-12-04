# Wave511 (JH7110) Linux bring-up

Search: `Wave511`, `starfive,vdec`, `0x130a0000`, `0x1044`, `WAVE511_CODE`, `wave511_dec_fw.bin`, `chagall.bin`, `wave5_vpu_probe`, `vpu_probe`, `JH7110_PD_VDEC`, `dma-noncoherent`, `JH7110S`.

This note is a paraphrase of Linux sources and one forum report so a Haiku driver can be written without rereading those trees. It is not a driver. Haiku must not paste any of the Linux files in. Offsets below are copied from the named file. Nothing here was read back from silicon on this machine.

Dates of the upstream trees as fetched on 2026-11-30: `torvalds/linux` branch `master`, `starfive-tech/linux` branch `JH7110_VisionFive2_6.12.y_devel` (and the 6.6 branch where noted), `starfive-tech/soft_3rdpart` branch `JH7110_VisionFive2_devel`.

## Do not paste these files into Haiku

SPDX tags, not a single license:

| File | SPDX / MODULE_LICENSE |
|---|---|
| `drivers/clk/starfive/clk-starfive-jh7110-sys.c` | `GPL-2.0` |
| `drivers/reset/starfive/reset-starfive-jh7110.c`, `reset-starfive-jh71x0.c` | `GPL-2.0-or-later` |
| `drivers/pmdomain/starfive/jh71xx-pmu.c` | `GPL-2.0-or-later` |
| `arch/riscv/boot/dts/starfive/jh7110.dtsi` and the VisionFive 2 dtsi | `GPL-2.0 OR MIT` |
| `include/dt-bindings/clock/starfive,jh7110-crg.h` and the reset binding | `GPL-2.0 OR MIT` |
| `include/dt-bindings/power/starfive,jh7110-pmu.h` | `GPL-2.0-only OR BSD-2-Clause` |
| Mainline and StarFive `drivers/media/platform/chips-media/wave5/*` | file headers `(GPL-2.0 OR BSD-3-Clause)`. `wave5-vpu.c` ends with `MODULE_LICENSE("Dual BSD/GPL")`. `Kconfig` is `GPL-2.0`. |
| `soft_3rdpart` `wave511/code/vdi/linux/driver/vdec.c` | `GPL-2.0+ OR BSD-3-Clause`. `MODULE_LICENSE("Dual BSD/GPL")`. |
| `vdec-starfive.h` | `GPL-2.0` |
| Userspace `vpuapi.c`, `wave/wave5.c`, `sample_v2/helper/main_helper.c` | `LGPL-2.1 OR BSD-3-Clause` |
| `wave511/firmware/LICENSE.txt` | Chips&Media binary redistribution. It forbids reverse engineering. Not a GPL source license. |

Haiku must not copy these sources in, including the dual-licensed wave5 and vdec files. Paraphrase the sequence. Do not vendor `chagall.bin` or `wave511_dec_fw.bin` into the Haiku tree from those repos without reading that firmware license.

## Two kernel drivers, one node

Both match `compatible = "starfive,vdec"`. Only one can bind.

1. V4L2 memory-to-memory module built from `chips-media/wave5`. This is what a November 2026 VisionFive 2 report calls the vendor-adapted `wave5` / `wave5v` module. It is the path that decoded a full frame. Probe, clocks, firmware load, and the first picture command are in this driver.
2. Character device `vdec` (`/dev/vdec`), built as `vpu.ko` / `vdec.ko` from `soft_3rdpart` `wave511/code/vdi/linux/driver/vdec.c`. OpenMAX talks to this. The same report measured this path at about 10.3 fps for 1080p H.264, slower than software, and it drops the tail of small clips. Do not start Haiku here.

JPEG is a different block: `jpu@13090000`, CODAJ12, interrupt 14, same `JH7110_PD_VDEC`. Encode is `vpu_enc@130b0000`, Wave420L, interrupt 15, `JH7110_PD_VENC`. Neither is this decoder.

## Device tree that Linux actually uses

Local vendor Linux, not a different map:

`~/beacon/refs/vf2lite-wifi-2026-11-26/linux-starfive-6.12/arch/riscv/boot/dts/starfive/jh7110.dtsi` node `vpu_dec: vpu_dec@130a0000`:

- `compatible = "starfive,vdec"`
- `reg = <0x0 0x130a0000 0x0 0x10000>`
- `interrupts = <13>`. The `soc` node sets `interrupt-parent = <&plic>`. The PLIC is `starfive,jh7110-plic` at `0xc000000`, `#interrupt-cells = <1>`, `riscv,ndev = <136>`. So 13 is a PLIC external source number.
- `dma-coherent` is set on this node in that dtsi. See DMA below. The working 2026-11-28 report removed that and set `dma-noncoherent` instead.
- clocks, in order, from `<&syscrg>`: `JH7110_SYSCLK_WAVE511_AXI`, `WAVE511_BPU`, `WAVE511_VCE`, `WAVE511_APB`, `NOC_BUS_VDEC_AXI`, `VDEC_MAIN`.
- clock-names: `axi_clk`, `bpu_clk`, `vce_clk`, `apb_clk`, `noc_bus`, `main_clk`.
- resets: `JH7110_SYSRST_WAVE511_AXI`, `WAVE511_BPU`, `WAVE511_VCE`, `WAVE511_APB`, `AXIMEM0_AXI`.
- reset-names: `rst_axi`, `rst_bpu`, `rst_vce`, `rst_apb`, `rst_sram`.
- boolean `starfive,vdec_noc_ctrl` (no value).
- `power-domains = <&pwrc JH7110_PD_VDEC>`.
- `status = "disabled"` in the SoC dtsi.

`JH7110_PD_VDEC` is `3` in `include/dt-bindings/power/starfive,jh7110-pmu.h`. The PMU node is `pwrc: power-controller@17030000`, `compatible = "starfive,jh7110-pmu"`, `reg` size `0x10000`, interrupt 111, `#power-domain-cells = <1>`.

Binding indices, same in the local `refs/jh7110/linux` headers and in `refs/vf2lite-2026-11-26/linux-mainline`:

- clocks: `VDEC_AXI` 69, `WAVE511_AXI` 70, `WAVE511_BPU` 71, `WAVE511_VCE` 72, `WAVE511_APB` 73, `VDEC_JPG` 74 (JPEG, not on this node), `VDEC_MAIN` 75, `NOC_BUS_VDEC_AXI` 76.
- resets: `WAVE511_AXI` 47, `BPU` 48, `VCE` 49, `APB` 50, `VDEC_JPG` 51, `VDEC_MAIN` 52, `AXIMEM0_AXI` 53. `NOC_BUS_VDEC_AXI` reset is 31 and is not in the `vpu_dec` reset list.

Who enables the node:

- Vendor U-Boot `refs/vf2lite-2026-11-26/u-boot-starfive/arch/riscv/dts/jh7110.dtsi` `vpu_dec@130A0000` is `status = "disabled"`. It has the same `reg` and interrupt 13, five clocks (no `vdec_main`), the same five reset names, and `starfive,vdec_noc_ctrl`. It has no `power-domains` and no `dma-coherent`. Linux will not probe a disabled node.
- Linux `jh7110-starfive-visionfive-2.dtsi` has `&vpu_dec { status = "okay"; }`. So does `jh7110-evb.dtsi`.
- Include chain for VisionFive 2 v1.3B: `jh7110-starfive-visionfive-2-v1.3b.dts` includes `jh7110-starfive-visionfive-2.dtsi`, which includes `jh7110-common.dtsi`, which includes `jh7110.dtsi`.

`soft_3rdpart/wave511/README.md` shows an example node at `0x118F0000`, interrupt 23, one clock named `vcodec`. That is not the JH7110 node. The same numbers are the fallbacks in `vdec.c` (`VPU_REG_BASE_ADDR` `0x118F0000`, `VPU_IRQ_NUM` 23), used only if `platform_get_resource` / `platform_get_irq` fail. Ignore them for JH7110.

## Clocks

Local tables, vdec lines identical (the rest of the two `.c` files is not identical):

- `~/beacon/refs/jh7110/linux/drivers/clk/starfive/clk-starfive-jh7110-sys.c` lines 140-148
- `~/beacon/refs/vf2lite-2026-11-26/linux-mainline/drivers/clk/starfive/clk-starfive-jh7110-sys.c` same lines

Parents, from those lines and the root clocks just above them:

| Clock | Kind | Parent | Divider limit |
|---|---|---|---|
| `bus_root` | mux | `osc` or `pll2_out` | |
| `vdec_axi` | divider | `bus_root` | `max` 7, so `max_div` 7 |
| `wave511_axi` | gate | `vdec_axi` | |
| `wave511_bpu` | gate+divider | `bus_root` | `max_div` 7 |
| `wave511_vce` | gate+divider | `pll0_out` | `max_div` 7 |
| `apb_bus` | divider | `stg_axiahb` (from `axi_cfg0` from `bus_root`) | `max` 8 |
| `wave511_apb` | gate | `apb_bus` | |
| `vdec_main` | gate | `vdec_axi` | |
| `noc_bus_vdec_axi` | gate | `vdec_axi` | |
| `vdec_jpg` | gate | `jpegc_axi` | not a `vpu_dec` clock |

`max_div` is `max & JH71X0_CLK_DIV_MASK` in `clk-starfive-jh7110-sys.c`. For `JH71X0_GDIV(..., 7, ...)` that mask is 7. The divider register is not given a rate by this table. No `assigned-clocks` for these WAVE511 clocks was found in the vendor VisionFive 2 dtsi. The rate after boot is whatever the CRG already holds. The SYS CRG is `syscrg: clock-controller@13020000`, size `0x10000`, `compatible = "starfive,jh7110-syscrg"`. It takes `pll0_out` from `pllclk` (`starfive,jh7110-pll` inside `sys_syscon@13030000`). The 1000 MHz fixed-factor in `jh7110_syscrg_probe` (`24 MHz * 125 / 3`) is only if `pll0_out` is missing from the DT. This dts provides it, so that fallback is not the board rate.

The reset helper comment in `reset-starfive-jh71x0.c` says deassert can hang forever if the clock is still gated. Enable the WAVE511 clocks before releasing resets.

VCE must be measured per board. One VisionFive 2 v1.2A running Linux 7.3.6 reported `wave511_vce` at 750 MHz. That number is not a Lite or Orange Pi RV measurement. See the report section.

## Resets

In-tree reset driver `reset-starfive-jh7110.c`: SYS assert block starts at CRG offset `0x2F8`, status block at `0x308`. `reset-starfive-jh71x0.c` `jh71x0_reset_update`: with a NULL asserted-polarity table (what the JH7110 SYS reset passes), assert sets the bit and waits for the status bit to read 0; deassert clears the bit and waits for the status bit to read 1. Index 47 is word 1, bit 15, so the AXI reset bit lives at assert `0x2FC` and status `0x30C`.

`vdec.c` has the same bit masks, but only in the `#ifndef STARFIVE_VPU_SUPPORT_CLOCK_CONTROL` branch, which is not compiled: line 84 of that file `#define STARFIVE_VPU_SUPPORT_CLOCK_CONTROL`. Quoted anyway because it matches the clock indices times 4 and the reset map above. From `vdec.c`, base they ioremap is `SAIF_BD_APBS_BASE` `0x13020000`:

- `WAVE511_CLK_AXI_CTRL` `0x118` (clock index 70 * 4)
- `WAVE511_CLK_BPU_CTRL` `0x11c` (71 * 4)
- `WAVE511_CLK_VCE_CTRL` `0x120` (72 * 4)
- `WAVE511_CLK_APB_CTRL` `0x124` (73 * 4)
- `WAVE511_CLK_NOCBUS_CTRL` `0x130` (clock index 76 * 4)
- clock enable is bit 31 (`CLK_EN_SHIFT` 31, `CLK_EN_MASK` `0x80000000`)
- `RSTGEN_SOFTWARE_RESET_ASSERT1` `0x2FC`, `RSTGEN_SOFTWARE_RESET_STATUS1` `0x30C`
- masks: AXI bit 15, BPU bit 16, VCE bit 17, APB bit 18, 128-bit aximem bit 21 (reset index 53 = 32+21)

The compiled `vdec.c` path does not touch these addresses. It uses `devm_clk_bulk_get_all` and `devm_reset_control_array_get_shared`.

## Power domain

`jh7110_power_domains[]` in `drivers/pmdomain/starfive/jh71xx-pmu.c`: `JH7110_PD_VDEC` name `"VDEC"`, `.bit = 3`. Not always-on (unlike SYSTOP and CPU).

Turn-on sequence in `jh7110_pmu_set_state`, called from `jh71xx_pmu_on`. PMU base is `0x17030000`. Offsets from that file:

1. Write `BIT(3)` to `JH71XX_PMU_SW_TURN_ON_POWER` (`0x0C`). Other bits written 0.
2. Write `JH71XX_PMU_SW_ENCOURAGE_ON` (`0xFF`) to `JH71XX_PMU_SW_ENCOURAGE` (`0x44`).
3. Write `JH71XX_PMU_SW_ENCOURAGE_EN_LO` (`0x05`) to `0x44`.
4. Write `JH71XX_PMU_SW_ENCOURAGE_EN_HI` (`0x50`) to `0x44`.
5. Poll `JH71XX_PMU_CURR_POWER_MODE` (`0x80`) until bit 3 is set. Timeout `JH71XX_PMU_TIMEOUT_US` is 100.

Off uses `SW_TURN_OFF_POWER` (`0x10`), encourage bytes `0x0A` then `0xA0`, and waits for bit 3 to clear.

`wave5_vpu_probe` in the StarFive 6.12 tree does not call `jh71xx_pmu_on` or `pm_runtime_*`. The `power-domains` property is there for the kernel PM core. A Haiku driver has no genpd, so it has to run this PMU sequence itself before register access. `vdec.c`'s `vpu_pmu_enable` is only `pm_runtime_set_active` plus `pm_runtime_enable`. It does not write `0x17030000`.

## Registers inside the VPU window

All of these are byte offsets from `0x130a0000`. Sources: mainline `wave5-regdefine.h` and `wave5-vdi.h`, same numbers in the StarFive 6.12 copies. `vdec.c` defines `BIT_BASE` as `0x0000` and `VPU_PRODUCT_CODE_REGISTER` as `(BIT_BASE + 0x1044)`.

| Offset | Name | File |
|---|---|---|
| `0x0000` | `W5_PO_CONF` | `wave5-regdefine.h` |
| `0x0004` | `W5_VCPU_CUR_PC` | same. Firmware is running if this is not 0 (`wave5_vpu_is_init`). |
| `0x0034` | `W5_VPU_VINT_REASON_CLR` | same |
| `0x003C` | `W5_VPU_VINT_CLEAR` | same |
| `0x0044` | `W5_VPU_VPU_INT_STS` | same |
| `0x0048` | `W5_VPU_VINT_ENABLE` | same |
| `0x004C` | `W5_VPU_VINT_REASON` | same |
| `0x0050` | `W5_VPU_RESET_REQ` | same |
| `0x0060` | `W5_VPU_REMAP_CTRL` | same |
| `0x0064` | `W5_VPU_REMAP_VADDR` | same |
| `0x0068` | `W5_VPU_REMAP_PADDR` | same |
| `0x006C` | `W5_VPU_REMAP_CORE_START` | same |
| `0x0070` | `W5_VPU_BUSY_STATUS` | same |
| `0x0100` | `W5_COMMAND` | same. Command block runs through `0x01FC` (`W5_CMD_REG_END` `0x200`). |
| `0x0104` | `W5_COMMAND_OPTION` | same |
| `0x0108` | `W5_RET_SUCCESS` | same |
| `0x0110` | `W5_ADDR_CODE_BASE` | same. Comment in that file: align to 4 KiB. |
| `0x0114` | `W5_CODE_SIZE` | same |
| `0x0118` | `W5_BS_RD_PTR` | same |
| `0x1044` | `VPU_PRODUCT_CODE_REGISTER` and `W5_PRODUCT_NUMBER` | `wave5-vdi.h` line `VPU_PRODUCT_CODE_REGISTER 0x1044`. `wave5-regdefine.h` `W5_PRODUCT_NUMBER (W5_REG_BASE + 0x1044)`. |

`wave5-vpuconfig.h` (mainline and the StarFive 6.12 copy) defines `WAVE511_CODE` as `0x5110`. That is the value the driver compares against the register. It is not a value read from a board for this note. Other constants in the same list: `WAVE515_CODE` `0x5150`, `WAVE521_CODE` `0x5210`, `WAVE521C_CODE` `0x521c`, `WAVE521C_DUAL_CODE` `0x521d`, `WAVE521E1_CODE` `0x5211`, `WAVE517_CODE` `0x5170`, `WAVE537_CODE` `0x5370`.

Host commands from `enum W5_VPU_COMMAND` in `wave5-regdefine.h`: `W5_INIT_VPU` `0x0001`, `W5_WAKEUP_VPU` `0x0002`, `W5_SLEEP_VPU` `0x0004`, `W5_CREATE_INSTANCE` `0x0008`, `W5_FLUSH_INSTANCE` `0x0010`, `W5_DESTROY_INSTANCE` `0x0020`, `W5_INIT_SEQ` `0x0040`, `W5_SET_FB` `0x0080`, `W5_DEC_ENC_PIC` `0x0100`, `W5_ENC_SET_PARAM` `0x0200`, `W5_QUERY` `0x4000`. The userspace header `soft_3rdpart/.../wave/wave5_regdefine.h` names `0x0100` `W5_DEC_PIC` instead of `W5_DEC_ENC_PIC`. Same value.

Interrupt reason bits, mainline `wave5-vpuapi.h`: `INT_WAVE5_INIT_SEQ` = 6, `INT_WAVE5_DEC_PIC` = 8. The driver tests `BIT(INT_WAVE5_...)` in `W5_VPU_VINT_REASON`.

Remap control value written by StarFive `wave5-hw.c` `remap_page`:

```
REMAP_CTRL_MAX_SIZE_BITS = ((W5_REMAP_MAX_SIZE >> 12) & 0x1ff)
REMAP_CTRL_REGISTER_VALUE(index) = BIT(31) | (index << 12) | BIT(11) | REMAP_CTRL_MAX_SIZE_BITS
```

`W5_REMAP_MAX_SIZE` is `1024 * 1024` (`wave5-vpuconfig.h`). Two pages are programmed, index 0 and index 1. Virtual address is `index * 1 MiB`. Physical address is `code_base + index * 1 MiB`.

## Codecs

This block is H.264 and H.265 only.

StarFive `wave5-hw.c` `setup_wave5_properties`, when `product_code == WAVE511_CODE`:

- `support_decoders = (1 << STD_AVC) | (1 << STD_HEVC)`
- `support_hevc10bit_dec = 1`

`STD_AVC` is 0 and `STD_HEVC` is 12 in mainline `wave5-vpuapi.h`. Codec modes used when opening a decoder instance: `W_HEVC_DEC` `0x00`, `W_AVC_DEC` `0x02`. Any other `inst->std` makes `wave5_vpu_build_up_dec_param` return `-EINVAL`.

V4L2 formats in StarFive `wave5-vpu-dec.c` `dec_fmt_list`: coded formats are only `V4L2_PIX_FMT_HEVC` and `V4L2_PIX_FMT_H264`. Raw formats listed there are `YUV420M`, `NV12M`, `NV21M`, `YUV420`, `NV12`, `NV21`. There is no VP9 or AV1 pixel format in that table. Mainline `Kconfig` help text says the driver supports HEVC and H.264. Do not add VP9 or AV1 for this block.

Mainline `wave5_vpu_get_product_id` in current `torvalds/linux` `wave5-hw.c` does not accept `WAVE511_CODE`. The switch returns `PRODUCT_ID_515` or `PRODUCT_ID_521` only. `WAVE511_CODE` falls into the `dev_err("Unsupported product id")` path and returns `PRODUCT_ID_NONE`. `PRODUCT_CODE_W_SERIES()` in `wave5-vpuconfig.h` still includes `0x5110`, so `wave5_vdi_init` does not reject the chip at that check. Probe does not test the `get_product_id` result. The StarFive 6.12 `wave5_vpu_get_product_id` returns `PRODUCT_ID_511` for `WAVE511_CODE`.

## Mainline wave5 (not the JH7110 driver)

Tree: https://github.com/torvalds/linux/tree/master/drivers/media/platform/chips-media/wave5

Files: `Kconfig`, `Makefile`, `wave5-helper.c`, `wave5-helper.h`, `wave5-hw.c`, `wave5-regdefine.h`, `wave5-vdi.c`, `wave5-vdi.h`, `wave5-vpu-dec.c`, `wave5-vpu-enc.c`, `wave5-vpu.c`, `wave5-vpu.h`, `wave5-vpuapi.c`, `wave5-vpuapi.h`, `wave5-vpuconfig.h`, `wave5-vpuerror.h`, `wave5.h`.

`Kconfig` `VIDEO_WAVE_VPU` depends on `ARCH_K3 || COMPILE_TEST`. A riscv build does not enable it unless `COMPILE_TEST` is on or the dependency is patched. The only `of_device_id` is `ti,j721s2-wave521c`. Match data `ti_wave521c_data`: flags encode and decode, `fw_name = "cnm/wave521c_k3_codec_fw.bin"`, `sram_size = 64 * 1024`. There is no `starfive,vdec` match in this tree. That firmware name is the TI J721S2 blob, not the JH7110 blob.

Function names:

| Step | Function | File |
|---|---|---|
| probe | `wave5_vpu_probe` | `wave5-vpu.c` |
| clocks | `clk_bulk_prepare_enable` on `devm_clk_bulk_get_all` | `wave5-vpu.c` |
| resets | `reset_control_deassert` on `devm_reset_control_array_get_optional_exclusive` | `wave5-vpu.c` |
| power | `pm_runtime_enable` at the end of probe, plus `wave5_pm_suspend` / `wave5_pm_resume`. No PMU call. | `wave5-vpu.c` |
| firmware | `wave5_vpu_load_firmware` -> `request_firmware` -> `wave5_vpu_init_with_bitcode` -> `wave5_initialize_vpu` -> `wave5_vpu_reset` then `wave5_vpu_init` | load in `wave5-vpu.c`, init in `wave5-vpuapi.c` and `wave5-hw.c` |
| first picture | ioctl table `wave5_vpu_dec_ioctl_ops`; streaming `wave5_vpu_dec_start_streaming`; job `wave5_vpu_dec_device_run`; `start_decode` -> `wave5_vpu_dec_start_one_frame` -> `wave5_vpu_decode` | `wave5-vpu-dec.c`, `wave5-vpuapi.c`, `wave5-hw.c` |

Mainline probe order, which differs from the StarFive 6.12 order:

1. `dma_set_mask_and_coherent` 32-bit.
2. ioremap resource 0.
3. Deassert the reset array.
4. Then enable every clock. This is the opposite of the JH7110 reset driver's warning.
5. Optional SRAM gen-pool from an `sram` phandle. JH7110 `vpu_dec` has no `sram` phandle.
6. Read product code at `0x1044`. `wave5_vdi_init` allocates the common DMA buffer (`WAVE521_SIZE_COMMON` unless the code is `WAVE515_CODE`).
7. IRQ, or a poll timer if the IRQ is missing.
8. `wave5_vpu_dec_register_device` and the encoder device.
9. Load `cnm/wave521c_k3_codec_fw.bin`.
10. `pm_runtime_enable`, then `wave5_vpu_sleep_wake(..., true, ...)` which puts the block to sleep.

`wave5_vpu_init` copies the blob into the common DMA buffer at offset 0 (`wave5_vdi_write_memory`), not into the on-chip SRAM window. It then programs remap and writes `W5_INIT_VPU` to `W5_COMMAND` and 1 to `W5_VPU_REMAP_CORE_START`.

## Vendor wave5 on JH7110 (use this sequence)

Tree: https://github.com/starfive-tech/linux/tree/JH7110_VisionFive2_6.12.y_devel/drivers/media/platform/chips-media/wave5

Same filenames as mainline. The 6.6 branch `JH7110_VisionFive2_6.6.y_devel` has the same `starfive,vdec` match and the same firmware name. Its TI compatible string is `ti,k3-j721s2-wave521c` rather than `ti,j721s2-wave521c`. The 6.12 `Kconfig` still says `depends on ARCH_K3 || COMPILE_TEST`, so an unmodified JH7110 defconfig does not build this module. The 2026-11-28 report built it out of tree as `wave5v`.

`of_device_id` in 6.12 `wave5-vpu.c`:

- `ti,j721s2-wave521c` -> `cnm/wave521c_k3_codec_fw.bin`, `sram_size` 64 KiB, encode and decode.
- `starfive,vdec` -> `sfdec_match_data`: `flags = WAVE5_IS_DEC` only, `fw_name = "wave511_dec_fw.bin"`. No directory prefix. `request_firmware` looks that name up under the firmware search path.

There is no `pm` ops pointer on the 6.12 platform driver.

### Probe, in order (`wave5_vpu_probe` in that `wave5-vpu.c`)

1. `device_get_match_data`. Fail if missing.
2. `dma_set_mask_and_coherent(..., DMA_BIT_MASK(32))`. The comment says physical addresses are limited to 32 bits.
3. `devm_platform_ioremap_resource` of `reg` 0 (`0x130a0000`, `0x10000`).
4. `devm_reset_control_array_get_optional_exclusive` for the five resets. Not deasserted yet.
5. `devm_clk_bulk_get_all`. A failure is only a warning. Zero clocks is allowed.
6. Set `sram_buf.daddr = VDI_SRAM_BASE_ADDR` (`0x00000000`) and `sram_buf.size = VDI_WAVE511_SRAM_SIZE` (`0x2D000`, 184320 bytes). Those macros are in StarFive `wave5-vpu.h`. This is the secondary-AXI window the firmware is told about. It is not a kernel SRAM allocation and it is not where the firmware file is copied. `sram_pool` is not set, so `wave5_vdi_allocate_sram` will not allocate a gen-pool.
7. `clk_bulk_prepare_enable` of every clock on the node (the six names above).
8. `reset_control_deassert` of the reset array (`rst_axi`, `rst_bpu`, `rst_vce`, `rst_apb`, `rst_sram`).
9. Read `VPU_PRODUCT_CODE_REGISTER` (`0x1044`) into `product_code`.
10. `wave5_vdi_init` (`wave5-vdi.c`): allocate `common_mem`. If `product_code != WAVE515_CODE`, size is `WAVE521_SIZE_COMMON` = `WAVE521_MAX_CODE_BUF_SIZE + WAVE5_TEMPBUF_SIZE` = `(2 * 1024 * 1024) + (1024 * 1024)`. There is no separate WAVE511 common-buffer size in this file. If `W5_VCPU_CUR_PC` (`0x4`) is 0, write 0 to 64 registers at `(i * 4) + 0x100`. `dma_alloc_coherent` is used. After the alloc, `wave5_flush_l2_cache` runs.
11. `wave5_vpu_get_product_id` (`wave5-hw.c`): read `W5_PRODUCT_NUMBER` (`0x1044`) again. `0x5110` returns `PRODUCT_ID_511`.
12. `platform_get_irq` 0. On JH7110 that is PLIC 13. Request a threaded IRQ, name `"vpu_irq"`, hardirq handler NULL, thread `wave5_vpu_irq_thread`, `IRQF_ONESHOT`. If the IRQ is missing, a 5 ms hrtimer polls `W5_VPU_VPU_INT_STS`.
13. `v4l2_device_register`.
14. `wave5_vpu_dec_register_device` because `WAVE5_IS_DEC` is set. Encoder registration is skipped for `starfive,vdec`.
15. `wave5_vpu_load_firmware` with `"wave511_dec_fw.bin"`.
16. `of_find_matching_node` for `compatible = "starfive,jh7110-ccache"`. Read `cache-size`. On failure, use `0x200000`. The local dts `ccache: cache-controller@2010000` has `cache-size = <2097152>` and compatible `starfive,jh7110-ccache`. That size is only used later to decide when to call `wave5_flush_l2_cache` on a frame buffer.

`starfive,vdec_noc_ctrl` is not read by this wave5 driver. `clk_bulk` still enables the `noc_bus` clock because it is in the `clocks` list.

### Firmware load (`wave5_vpu_load_firmware`, `wave5_initialize_vpu`, `wave5_vpu_init`)

The blob is not copied to the `0x2D000` secondary-AXI window.

1. `request_firmware("wave511_dec_fw.bin")`.
2. `wave5_vpu_init_with_bitcode` rejects a NULL or zero-length blob.
3. If `W5_VCPU_CUR_PC != 0`, it calls `wave5_vpu_re_init` and returns `-EBUSY`.
4. `wave5_vpu_reset(dev, SW_RESET_ON_BOOT)`.
5. `wave5_vdi_write_memory` copies the file to `common_mem` at offset 0, then `wave5_flush_l2_cache` on that range.
6. Code area is the start of that buffer. For a non-515 product, `code_size = WAVE521_MAX_CODE_BUF_SIZE` (2 MiB) aligned down to 4 KiB. If `code_size < firmware_bytes * 2`, init returns `-EINVAL`. Both blobs named below are under 1 MiB, so they pass. Temp buffer is the next `WAVE5_TEMPBUF_SIZE` (1 MiB) bytes.
7. Write `W5_PO_CONF` = 0. Zero the command registers from `0x100` through `0x1FC`.
8. `remap_page` for index 0 and index 1, as above.
9. Write `W5_ADDR_CODE_BASE`, `W5_CODE_SIZE`, `W5_CODE_PARAM`, `W5_ADDR_TEMP_BASE`, `W5_TEMP_SIZE`, `W5_HW_OPTION` = 0.
10. For non-515, program backbone AXI id registers through the FIO window. The 6.12 init does not write `sram_buf` into the init command for non-515. The `0x2D000` window is written later, at instance open, as `W5_CMD_ADDR_SEC_AXI` / `W5_CMD_SEC_AXI_SIZE` when `sram_buf.size` is non-zero, and `use_bit_enable`, `use_ip_enable`, and `use_lf_row_enable` are set.
11. Write `W5_VPU_BUSY_STATUS` = 1, `W5_COMMAND` = `W5_INIT_VPU` (`0x1`), `W5_VPU_REMAP_CORE_START` = 1. Wait until `W5_VPU_BUSY_STATUS` is 0.
12. `wave5_vpu_firmware_command_queue_error_check`, then `setup_wave5_properties` (`W5_QUERY` / `GET_VPU_INFO`). That reads the product name, `W5_RET_PRODUCT_VERSION` (`0x120` in the regdefine header), `W5_RET_FW_VERSION`, and the feature registers. For `0x5110` it forces AVC+HEVC decode and HEVC 10-bit, as above.
13. `wave5_vpu_get_version_info` reads the firmware revision.

`wave5_flush_l2_cache` in StarFive `wave5-vdi.c`: if `len >= 0x80000`, `sifive_ccache_flush_entire()`, else `sifive_l2_flush64_range`. The 2026-11-28 report replaced this private L2 flush with `dma_sync_single_for_device()`.

### One decoded frame

There is no custom decode ioctl. The table is `wave5_vpu_dec_ioctl_ops` in `wave5-vpu-dec.c`. The hardware picture command is issued from the mem2mem job, not from `vidioc_qbuf` itself (`vidioc_qbuf` is `v4l2_m2m_ioctl_qbuf`).

1. Userspace sets the output format to H.264 or HEVC and the capture format to one of the raw formats above. `wave5_vpu_dec_s_fmt_out` / `wave5_vpu_dec_s_fmt_cap`.
2. `VIDIOC_REQBUFS` and queue buffers. Output and capture are both mplane. Capture planes use `vb2_dma_contig_plane_dma_addr`.
3. `VIDIOC_STREAMON` on the output queue calls `wave5_vpu_dec_start_streaming`. If state is `VPU_INST_STATE_NONE`:
   - `wave5_vpu_dec_allocate_ring_buffer`: size `ALIGN(sizeimage, 1024) * 4`, `wave5_vdi_allocate_dma_memory`.
   - `wave5_vpu_dec_open` (`wave5-vpuapi.c`) with that ring address and size. That leads to `wave5_vpu_build_up_dec_param`, which allocates a work buffer of `WAVE521DEC_WORKBUF_SIZE` (`1784 * 1024`) when `product != PRODUCT_ID_515`.
   - State becomes `VPU_INST_STATE_OPEN`.
4. `VIDIOC_STREAMON` on capture, and queued source bytes, let the m2m scheduler call `wave5_vpu_dec_device_run`.
5. `fill_ringbuffer` copies source bytes into the ring (`wave5_vpu_dec_update_bitstream_buffer` -> `wave5_vdi_write_memory`, which flushes).
6. State `OPEN`: `initialize_sequence` issues sequence init and waits up to `VPU_DEC_TIMEOUT` (60000 ms in `wave5-vpuconfig.h`) for `INT_WAVE5_INIT_SEQ`. Then `wave5_vpu_dec_complete_seq_init`. State becomes `INIT_SEQ`.
7. Next `device_run`, state `INIT_SEQ`: `wave5_prepare_fb` calls `wave5_vpu_dec_register_frame_buffer_ex`. State becomes `PIC_RUN`. Then `start_decode`.
8. `start_decode` calls `wave5_vpu_dec_start_one_frame` (`wave5-vpuapi.c`), which calls `wave5_vpu_decode` (`wave5-hw.c`).
9. `wave5_vpu_decode` writes `W5_BS_RD_PTR`, `W5_BS_WR_PTR`, `W5_BS_OPTION`, `W5_USE_SEC_AXI` (`0x150`), `W5_COMMAND_OPTION` = `DEC_PIC_NORMAL`, then `send_firmware_command(inst, W5_DEC_ENC_PIC, ...)` which is the value `0x0100` written as the VPU command. The job stays active until the IRQ.
10. IRQ bit `INT_WAVE5_DEC_PIC` (bit 8) is queued. The thread calls `finish_process`. For the decoder that is `wave5_vpu_dec_finish_decode`, which calls `wave5_vpu_dec_get_output_info` -> `wave5_vpu_dec_get_result` (`W5_QUERY` / `GET_RESULT`). The capture buffer is then ready for `VIDIOC_DQBUF`.

While registering frame buffers, if `frame->size < l2_cache_size` the 6.12 driver calls `wave5_flush_l2_cache(frame->buf_y, frame->size)`.

## Reference `vdec` module (OpenMAX path)

Tree: https://github.com/starfive-tech/soft_3rdpart/tree/JH7110_VisionFive2_devel/wave511

Kernel module sources:

- `wave511/code/vdi/linux/driver/vdec.c` — `vpu_probe`, `vpu_ioctl`, `vpu_write`, `vpu_mmap`, `vpu_suspend`, `vpu_resume`, `vpu_clk_get`, `vpu_clk_enable`, `vpu_pmu_enable`, `vpu_hw_reset`
- `wave511/code/vdi/linux/driver/vpu.h`
- `wave511/code/vdi/linux/driver/load.sh` does `insmod ./vdec.ko` and `mknod /dev/vdec`
- `wave511/code/WaveDecDriver.mak` builds `vdec.o` as `obj-m`. README calls the output `vpu.ko` as well. The module name in the makefile is `vdec`.
- `wave511/code/vdi/linux/driver/vdec-starfive.h` is not included by `vdec.c` (no reference in that `.c`). Its clock names are `vdecbrg_main`, `vdec_axi`, `vdec_bclk`, `vdec_cclk`, `vdec_apb`. Those names are not the JH7110 `clock-names`. Do not use that header for the JH7110 node.

Userspace, same repo:

- `wave511/code/vpuapi/vpuapi.c`: `VPU_Init`, `VPU_InitWithBitcode`, `VPU_DecStartOneFrame`
- `wave511/code/vpuapi/wave/wave5.c`: `Wave5VpuInit`, `Wave5VpuDecode`
- `wave511/code/sample_v2/helper/main_helper.c`: `LoadFirmware` opens a path and reads the file
- `wave511/code/config.h` `CORE_6_BIT_CODE_FILE_PATH` is `"chagall.bin"` with the comment "for wave521". The WAVE511 section of that header does not name a file.
- OpenMAX tree: https://github.com/starfive-tech/soft_3rdpart/tree/JH7110_VisionFive2_devel/omx-il . Function names inside it were not read for this note.

Compiled probe order in `vpu_probe`, with `STARFIVE_VPU_SUPPORT_CLOCK_CONTROL` defined:

1. Force `coherent_dma_mask = 0xffffffff`.
2. `platform_get_resource` mem 0 and `ioremap` it. On a real JH7110 DT that is `0x130a0000` size `0x10000`. The `0x118F0000` fallback is only if there is no resource.
3. Register char dev `vdec` and create `/dev/vdec` (`VPU_DEV_NAME`).
4. `vpu_clk_get` -> `vpu_of_clk_get`: `devm_reset_control_array_get_shared`, `devm_clk_bulk_get_all`, and if `starfive,vdec_noc_ctrl` is present set `noc_ctrl`. The compiled `vpu_clk_enable` does not look at `noc_ctrl`. The NOC gate still toggles if it is one of the bulk clocks.
5. `vpu_pmu_enable`: `pm_runtime_set_active` and `pm_runtime_enable` only.
6. `vpu_clk_enable`: `clk_bulk_prepare_enable`.
7. `reset_control_deassert` on the shared reset array.
8. `platform_get_irq` and `request_irq` (`vpu_irq_handler`) if `VPU_SUPPORT_ISR` is set, which it is.
9. `VPU_SUPPORT_RESERVED_VIDEO_MEMORY` is not defined in the copy read, so probe does not require a `memory-region`. The README says defining that macro plus a reserved-memory node switches off the CMA path.

This probe does not load firmware and does not decode.

Firmware reaches the chip from userspace:

1. `LoadFirmware` reads the file.
2. `VPU_InitWithBitcode` / `VPU_Init` keep the words and call `ProductVpuInit`.
3. `Wave5VpuInit` takes the common DMA buffer from `vdi_get_common_memory` (allocated earlier through `VDI_IOCTL_GET_COMMON_MEMORY`) and treats its physical address as `codeBase`. The kernel side learns the words when userspace `write()`s a `vpu_bit_firmware_info_t` (`vpu_write` in `vdec.c`). That copy is what `vpu_resume` replays. `vpu_resume` for a W-series product sets remap from `s_common_memory.phys_addr`, writes `W5_ADDR_CODE_BASE`, issues `W5_CMD_WAKEUP_VPU`, and writes `W5_VPU_REMAP_CORE_START` = 1. It does not itself `memcpy` the file on the initial boot. The initial copy into the common buffer is on the userspace side of `Wave5VpuInit` (the function continues past the `codeBase = vb.phys_addr` line; the full copy loop was not re-quoted here).

First picture, userspace, not a decode ioctl: `VPU_DecStartOneFrame` in `vpuapi.c` calls `ProductVpuDecode`. `Wave5VpuDecode` writes `W5_BS_RD_PTR` and then `Wave5BitIssueCommand(instance, W5_DEC_PIC)` with `W5_DEC_PIC` = `0x0100`. The kernel ioctl switch in `vpu_ioctl` is memory and IRQ only: `VDI_IOCTL_ALLOCATE_PHYSICAL_MEMORY`, `VDI_IOCTL_GET_COMMON_MEMORY`, `VDI_IOCTL_GET_INSTANCE_POOL`, `VDI_IOCTL_WAIT_INTERRUPT`, `VDI_IOCTL_GET_REGISTER_INFO`, `VDI_IOCTL_FLUSH_DCACHE`, and the open/close/reset cases. `vpu_mmap` maps registers and DMA buffers into the process. Userspace then writes the VPU registers itself.

`VDI_IOCTL_FLUSH_DCACHE` is the reference driver's explicit cache flush ioctl. The V4L2 driver has no such ioctl. It flushes inside `wave5_vdi_write_memory`.

## Firmware file name

The name the JH7110 `wave5` driver requests is `wave511_dec_fw.bin`.

What is actually in git, and what the 2026-11-28 board report measured:

| Blob | Size | Where |
|---|---|---|
| `chagall.bin` | 949120 bytes (GitHub listing of `wave511/firmware/chagall.bin`) | `soft_3rdpart` `JH7110_VisionFive2_devel`. `config.h` comment says this name is for wave521. The firmware directory listing contains this one bin and a license, nothing else. |
| `wave511_dec_fw.bin` | 952768 bytes, dated 2024-02-04 in the report | Not in `soft_3rdpart`. The report says it comes from Debian package `wave511-firmware` 1.0. |

The report says the 949120-byte `chagall.bin` had been symlinked to `wave511_dec_fw.bin`. Short streams decoded. A 120-frame 1080p60 stream hung around frame 52 with `wave5_vpu_firmware_command_queue_error_check: still running: 0x1000`. `W5_VCPU_CUR_PC` kept changing, and `VPU_INT_STS`, `VINT_REASON`, and `RET_QUEUE_CMD_DONE_INST` were 0: firmware alive, no more interrupts. Replacing it with the 952768-byte file made that stream match a software decode byte for byte. `request_firmware` during probe returns `-2` if the file is not in the initramfs, and `/dev/video0` never appears. This note did not download either blob and does not have a sha256.

Do not point Haiku at `cnm/wave521c_k3_codec_fw.bin`. That string is only the TI match data.

## DMA, green frames, top lines

Vendor `jh7110.dtsi` marks `vpu_dec` `dma-coherent` and the 6.12 wave5 driver then flushes the SiFive L2 by hand. Mainline `wave5-vdi.c` uses `dma_alloc_coherent` and does not call `dma_sync_single_*` or the L2 flush.

https://forum.rvspace.org/t/visionfive-2-linux-7-3-6/6612 (zint, 2026-11-28, VisionFive 2 v1.2A, mainline 7.3.6) separates two failures:

- Green / uninitialized output: they fixed it by marking `vpu_dec`, `vpu_enc`, and `jpu` `dma-noncoherent` and syncing with `dma_sync_single_for_device()`. After that, VDEC matched software byte for byte on their vendor-adapted module, and VENC PSNR was about 30 dB.
- Top of frame only: upstream `wave5` decoded without crashing but only the top ten-plus lines were right (PSNR about 5 dB). The vendor 6.12 `wave5` sources, patched onto 7.3.6, decoded the whole frame. The patch list includes replacing the private L2 flush with `dma_sync_single_for_device()`. So `dma-noncoherent` alone is not what they credit for the full picture. The full picture was the vendor wave5 logic plus explicit DMA sync, on a node marked non-coherent.

Same post, other numbers, all from that one VF2, not from the Orange Pi RV or the Lite:

- OpenMAX `vdec` + OMX, 1080p H.264: 10.3 fps, slower than software. `vdec` is blacklisted when `wave5v` is loaded because both match `starfive,vdec`.
- `wave511_vce` measured at 750 MHz. They say the WAVE511 IP can do 4K60 at 450 MHz. The shortfall they measured (4K H.264 about 19.1 fps, 4K HEVC about 23.1 fps, 1080p60 H.264 about 59.6 fps to `-f null`) is blamed on the per-frame copy inside v4l2m2m, not on the VCE clock. Do not retune a board to 750 or to 450 from this paragraph.
- OMX drops the last 8 to 10 frames of 320x240 and 640x480 clips because userspace sets EOS before the pipeline drains. 720p and 1080p were complete on that path. `wave5v` returned every frame.

For a Haiku port: treat the bus as non-coherent, sync every buffer the VPU reads or writes, and do not set a coherent DMA flag just because the vendor dts has `dma-coherent`. The JH7110 has no IOMMU (stated in that post). The wave5 DMA mask is 32-bit, so buffers have to sit in the low 4 GiB.

## VisionFive 2 Lite (JH7110S)

Local `jh7110s-starfive-visionfive-2-lite.dts` includes `jh7110-starfive-visionfive-2-v1.3b.dts` and sets `compatible = "starfive,visionfive-2-lite", "starfive,jh7110s"`. It does not mention `vpu_dec`. v1.3b includes `jh7110-starfive-visionfive-2.dtsi`, which sets `&vpu_dec { status = "okay"; }` and which includes the SoC dtsi. Same node, same `reg`, same interrupt, same clock and reset names. No source read for this note shows a different register map for JH7110S.

The Lite dts does set `&syscrg { assigned-clock-rates = <500000000>, <1250000000>; }`. This file has no `assigned-clocks` property next to those rates, and the VF2 dtsi grep did not show `assigned-clocks` on `&syscrg`. Do not treat 500 MHz or 1250 MHz as `wave511_vce`. Measure `wave511_vce` on the Lite. The parent is `pll0_out` through a divider of at most 7, and the boot divider is not programmed by the clock table.

## What is not known

- The value actually sitting in `0x130a0000 + 0x1044` on an Orange Pi RV, a VisionFive 2, or a Lite. `0x5110` is the driver's expected constant, not a board read.
- `wave511_vce` Hz on the RV and on the Lite. 750 MHz is one VF2 v1.2A under one kernel.
- The CRG divider reset values after vendor U-Boot. Not dumped.
- A sha256 for either firmware blob. The 952768-byte file was not in the git tree that was listed, and it was not downloaded.
- Whether current mainline `PRODUCT_ID_NONE` for `0x5110` aborts later in open, or only prints the error and continues with WAVE521 buffer sizes. Probe itself does not check the return.
- The body of OpenMAX in `omx-il/` (which component sets EOS, which ioctl it uses). Only the kernel `vdec` ioctl list and the userspace `VPU_DecStartOneFrame` name were read.
- Whether `vdec-starfive.h` is built by some other makefile. `vdec.c` does not reference it.
- How far `Wave5VpuInit` copies the file versus what `vpu_resume` replays. The kernel probe of `vdec.c` does not call `request_firmware`.
- A Haiku-side fact: which clocks and which PMU bits vendor U-Boot has already toggled before the kernel. The U-Boot dts leaves the node disabled and does not list `vdec_main` or a power domain. That does not prove the CRG bits are off.
