<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright 2026, The Beacon Project. -->

# Third-party sources: k1_audio (SpacemiT K1 / Orange Pi RV2 headphone jack + HDMI)

## License of this add-on

No GPL code. Files keep their own licences; the linked add-on as a whole is
distributed under the **Apache License 2.0** (the strongest of the three;
full text: `data/system/data/licenses/Apache v2` in the Beacon tree, or
http://www.apache.org/licenses/LICENSE-2.0). The ISC and MIT notices below
must be kept with it.

| File | License | Origin |
|------|---------|--------|
| `K1I2c.cpp` | ISC | Port of OpenBSD `sys/arch/riscv64/dev/smtiic.c` rev 1.2 (Patrick Wildt 2019, Mark Kettenis 2026): unit reset/defaults, START/byte/STOP sequencing, ITE/IRF/ACKNAK handling. Beacon: Haiku types, register read/write helpers, vendor-DT bus timing, master abort after a NAK, traces. |
| `Es8323.cpp` | Apache-2.0 | Adapted from Apache NuttX `drivers/audio/es8388.c` / `es8388.h` (ES8388 and ES8323 share the register map): register names, `es8388_reset()` DAC-mode init order and values (computed from the NuttX macros), `es8388_start()` start sequence, `es8388_setmute()`/`setvolume()` registers. |
| `K1Sspa.cpp` | Apache-2.0 | Adapted from RT-Thread `bsp/spacemit/dm/audio/spacemit-snd-i2s.c` (RT-Thread Development Team, GuEe-GUI 2024): APBC audio-mode bit, ISCCR1 programming, SSPA I2S setup and enable/disable. |
| `K1Pdma.cpp` | Apache-2.0 | Adapted from RT-Thread `bsp/spacemit/dm/dma/dma-mmp-pdma.c`: channel enable/disable/stop, MEM_TO_DEV command word, cyclic descriptor ring. |
| `K1AudioRegs.h` | Apache-2.0 AND ISC | Register facts from the RT-Thread files above (SSPA, clocks, PDMA) and OpenBSD smtiic.c (TWSI). |
| `K1Hdmi.cpp` | Apache-2.0 | Adapted from RT-Thread `bsp/spacemit/dm/audio/spacemit-snd-sspa.c` (HDMI audio clock/reset/ready check, TX audio enable, ADMA start/abort/descriptor ring order), `pmdomain/pm-domain-k1x.c` (hardware-mode power-on), `soc/k1x-rproc.c` (RCPU held with BOOTUP 0, AON 0xff, audio APB rate). Beacon (M8): no RCPU/RPMsg, polled SAR position, traces, settings skips; sample-word layout and parity range are facts from the vendor Linux `ky-snd-pcm-dma.c` (GPL-2.0, no code). |
| `K1HdmiRegs.h` | Apache-2.0 | Register facts from the RT-Thread files above plus `include/k1-cru.h`, `clk/ccu-spacemit-k1x.c`, `reset/reset-spacemit-k1x.c`; addresses from the vendor DTs (GPL-2.0 OR MIT). |
| `K1Board.cpp` | MIT (Beacon) | From Beacon's `busses/mmc/sdhci_k1/K1Board.cpp` (pads, GPIO). |
| `K1Audio.h`, `Engine.cpp` | MIT (Beacon) | New: device class, settings, bring-up order, buffers, DMA/PIO stream, position polling, HDMI feeder thread; output selector and `_SaveOutputSetting()` copied from Beacon's `pwmdac_jh7110/Engine.cpp` (MIT). |
| `multi.cpp`, `kernel_interface.cpp` | MIT (Beacon) | From Beacon's `pwmdac_jh7110` (hmulti glue; FDT attach), trimmed. Structure follows Haiku's `null_audio`/`hda`/`virtio_sound` (MIT). |
| `Jamfile`, `README.md`, `THIRD_PARTY.md` | MIT (Beacon) | |

Apache-2.0 section 4 notice: `K1Sspa.cpp`, `K1Pdma.cpp`, `Es8323.cpp`,
`K1AudioRegs.h`, `K1Hdmi.cpp` and `K1HdmiRegs.h` were modified by the Beacon project (2026); each file says
what was changed.

## Sources (local copies with SHA256SUMS and SOURCES.md)

* `~/beacon/jupiter/upstream/rtthread-k1-audio_v1`: RT-Thread
  github.com/RT-Thread/rt-thread @ 46587195ef37c5208eafcec66be52f9441d3f7ad,
  bsp/spacemit/dm/{audio,dma,i2c,clk,reset} (Apache-2.0).
* `~/beacon/jupiter/upstream/rtthread-k1-rproc_v1`: same RT-Thread commit,
  bsp/spacemit/dm/{soc/k1x-rproc.c, mailbox, pmdomain, clk/ccu_mix.*,
  include/k1-cru.h}, components/drivers/rpmsg (Apache-2.0), and the RCPU
  firmware esos.elf RT-Thread embeds (no licence text; reference only: it
  was disassembled to learn what its adma service does; Beacon neither
  uses nor ships it).
* `~/beacon/jupiter/upstream/nuttx-k1rcpu_v1`: Apache NuttX
  spacemit-k1x-rcpu port (Apache-2.0; fact: RCPU IRQ 55 = HDMI ADMA).
* `~/beacon/jupiter/upstream/bsd-nuttx-audio_v1`: OpenBSD smtiic.c @
  08dead4468fd9850b361a8cbaf58e47383b5cc8b (ISC); Apache NuttX es8388.[ch],
  esxxxx_common.h @ bfa8deb3b58d1b23ff7bf0b4ec269a761b1c4603 (Apache-2.0).
* Facts only (no code copied), GPL-2.0 / dual-licensed:
  `~/beacon/jupiter/upstream/linux-audio-k1_v1` (Orange Pi vendor Linux
  orange-pi-6.6-ky @ ae9e974d: ky-snd-i2s.c, es8323.c, mmp_pdma_x1.c,
  adma-ky.c, ky-snd-sspa.c, i2c-x1.c, ccu-ky-x1.c) and the vendor DTs
  `rv2-linux-vendor_v1` (x1.dtsi, x1_orangepi-rv2.dts, x1_pinctrl.dtsi;
  GPL-2.0 OR MIT): block addresses, DMA request 21 (i2s0 tx), pins
  GPIO84/85 mux 4 and GPIO118-122 mux 3, codec at 0x11 on i2c2,
  earphone-sw-gpio 79 high, mclk-fs 256, ISCCR1 16/200 + bit clock /8,
  i2c2 lcr/wcr, dram_range4 (DMA sees the low 2 GiB 1:1).
  M8 (HDMI): `~/beacon/jupiter/upstream/linux-hdmiaudio-k1_v1` (vendor
  ky_hdmi.c, x1-rproc.c, x1-mailbox.c, x1-hdmi.dtsi; Bianbu 6.6 k1-x.dtsi /
  k1-x-hdmi.dtsi): HDMI SSPA at 0xc0883900, ADMA ctrl 0xc0882050, audio SRAM
  0xc08d0000/0x400 + 0xc08d0400/0x3c00, AUDPMU 0xc088c000, audio power
  domain bits, sample word layout.

All downloads were screened for embedded instructions (none found).
