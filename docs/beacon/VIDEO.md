# Hardware video: Orange Pi RV first, VisionFive 2 and Lite later

Search this file for: `Wave511`, `0x130a0000`, `starfive,vdec`, `Orange Pi RV`, `VisionFive 2`, `JH7110S`, `dma-noncoherent`.

User, 2026-11-30: optimize playback for the Orange Pi RV. Keep notes for the VisionFive 2 and the VisionFive 2 Lite, and do not make those boards block the RV. Netfarer stays out of a Beacon image until a video plays at a watchable rate on the hardware decoder. The slow software YouTube release does not qualify.

Nebula and `NvDecPlugin` are X512's (https://github.com/X547/nvidia-haiku, branch `nvdec-plugin`). NVIDIA acceleration on the Milk-V Titan is his (`X547/haiku`, branch `riscv-milkv-titan`). If this project uses that code, keep his copyright header in the file. The JH7110 decoder is the Wave511, which does not do VP9. Do not describe his decoder as ours.

Beacon always ships WebPositive. HaikuWebKit 1.10.0 and WebPositive are already enabled for riscv64 in `build/jam/DefaultBuildProfiles` (see `WEBKIT.md`). Do not remove them to make room for Netfarer. Once Netfarer is integrated, Netfarer is the default browser and WebPositive stays installed. Integration is the watchable hardware decode. It has not happened.

The test board is the Orange Pi RV on the bench. On 2026-11-30 its syslog still identified itself as that board: `jh7110_gpio` logged GPIO62 as `WL_REG_ON on Orange Pi RV`. Do not reboot it to try a decoder. Do not flash a VisionFive image onto its card.

## What is the same

The decoder is on the SoC, not on the board.

| Item | Orange Pi RV | VisionFive 2 | VisionFive 2 Lite |
|---|---|---|---|
| SoC | JH7110, 4x U74 up to 1.5 GHz | JH7110, same | JH7110S, same die and IP, CPU max 1.25 GHz |
| Decoder | Chips&Media Wave511, H.264 and H.265, not VP9, not AV1 | same block | same block. StarFive's Lite product page claims the same 4K decode |
| Vendor node | `vpu_dec@130a0000`, compatible `starfive,vdec`, size `0x10000`, interrupt 13 | same node in `jh7110.dtsi` | vendor `starfive_visionfive2_lite.dts` includes the VF2 dts and does not delete this node |
| Clocks | WAVE511 AXI, BPU, VCE, APB, plus the VDEC NOC clock | same names | same names in the JH7110 clock driver. Recheck the VCE rate; do not copy a number measured on the RV |
| Resets | `rst_axi`, `rst_bpu`, `rst_vce`, `rst_apb`, `rst_sram` | same | same, until a Lite boot log says a reset line is missing |
| JPEG | CODAJ12 at `0x13090000`. Not the playback path | same | same |
| Encoder | Wave420L at `0x130b0000`. Not the playback path | same | same |
| GPU | Imagination BXE-4-32. Not the video decoder. Mesa on the RV is softpipe | same GPU | same GPU. A Lite page lists 400 MHz default and 600 MHz max. Ignore that until decode works |
| Display | DC8200 + HDMI, uncached frame buffer | same IP | same IP. The loader already matches `starfive,jh7110s` for the uncached alias |

One driver, matched on `starfive,vdec` and the physical address `0x130a0000`. No board `#ifdef` and no second copy of the driver. Board differences are probed and written down here.

Vendor U-Boot leaves `vpu_dec` at `status = "disabled"` in `jh7110.dtsi`. The Orange Pi U-Boot tree's `starfive_visionfive2.dts` does not turn it on, and the Lite file includes that dts without turning it on either. The Linux VisionFive 2 board dtsi does set `&vpu_dec { status = "okay"; }`. Haiku boots the vendor U-Boot device tree, so the node is present and disabled on the RV. `pwmdac_jh7110` already attaches a disabled node on purpose (`kernel_interface.cpp`, `pwmdac_supports_device`). The decoder driver does the same for `starfive,vdec`. A disabled status means the firmware did not open the node. It does not mean the block is missing.

## Orange Pi RV, do this

1. Attach to `starfive,vdec` at `0x130a0000` even when the node says disabled. Log the status, the five clock names, and interrupt 13.
2. On the first image that contains the probe, the probe only reads and logs the SYSCRG clock words (69–73, 75, 76) and the reset status (47–50 and 53). That read is in the add-on now. It has not been booted, so the log does not exist yet. Do not gate a clock or pulse a reset until that log exists. The enable order after that log is the VDEC power domain, then the six clocks, then the five resets. The register sequence is paraphrased in [WAVE511-LINUX.md](WAVE511-LINUX.md). Do not paste the Linux sources. The JH7110 display and the Ethernet block are already non-coherent on this chip. Linux on a VisionFive 2 got a green picture from the mainline `wave5` driver until the node was marked `dma-noncoherent` and every buffer was synced with `dma_sync_single_for_device()`. Do that from the first RV frame. Do not wait to rediscover it.
3. Prove one local H.264 file on the HDMI display, then one YouTube video that `isTypeSupported` reports as `avc1` rather than VP9. The 2026-11-30 Action Retro frame was software WebM. The Wave511 cannot decode it. Leave WebM available until the H.264 hardware path paints; forcing WebM off earlier left YouTube on a black advertisement.
4. Netfarer learns about the decoder only after that H.264 frame moves. Firefox on Haiku has no VA-API and no V4L2. The integration is a Haiku decoder add-on or a small buffer handoff, chosen after the kernel driver paints. Do not start with a Firefox rebuild.

Linux reference, not code to drop in: [WAVE511-LINUX.md](WAVE511-LINUX.md). Two drivers match `starfive,vdec`. The StarFive `wave5` V4L2 path is the one that painted a full frame. The OpenMAX `vdec` path was about 10 fps for 1080p H.264, slower than software. Mainline `wave5` matches only `ti,j721s2-wave521c` and does not accept product code `0x5110`. Prefer the path that produces a full frame on the RV. Haiku has neither driver today. The OpenMAX blob name is `chagall.bin`. The StarFive `wave5` name is `wave511_dec_fw.bin`. Do not treat those as the same file until both are hashed.

## VisionFive 2, later

Same JH7110 and the same register block. No new decoder code is expected. When a VF2 is on the bench:

- Confirm the booted device tree still has `vpu_dec@130a0000` and whether that board's U-Boot leaves it disabled.
- Play the same H.264 file used on the RV. A second YouTube check only after the file moves.
- The second Ethernet port, the VL805 USB controller, and the SD slot on sdio1 do not change the decoder.
- Measure `wave511_vce`. One Linux report on a VF2 saw 750 MHz, and the IP is specified to decode 4K60 at 450 MHz. Record the RV's rate beside it. Do not retune the RV to match.

## VisionFive 2 Lite, later

JH7110S. Beacon already treats it as the same die with a lower CPU clock and a different board device tree (`~/beacon/vf2lite/PLAN.md`). The vendor Lite dts sets `model = "StarFive VisionFive V2 Lite"` and `compatible = "starfive,jh7110s"` only, then includes the VF2 dts. The decoder node comes along. Mainline lists `starfive,visionfive-2-lite`, `starfive,jh7110s`, `starfive,jh7110`.

Before calling Lite done, check these and write the result here:

- The booted tree still contains `starfive,vdec` at `0x130a0000`. A future Lite U-Boot could drop the included VF2 node.
- The WAVE511 clock and reset names still resolve. The Lite device tree changes CPU operating points (312, 417, 625, 1250 MHz) and some assigned system-clock rates. That can change the VCE divider. Measure it. Do not assume the RV's rate.
- DMA is still non-coherent. The green-frame bug is a property of the JH7110 bus, and the Lite uses that bus.
- Do not touch GPIO62 from the video driver. On the Lite it is the USB switch. On the RV it is Wi-Fi reset. The video driver has no GPIO.
- HDMI audio and the missing headphone jack are the audio driver's problem (`pwmdac_jh7110` skips the jack when the root compatible is `starfive,jh7110s`). They are not part of decode.
- USB is the on-chip Cadence controller, SD is sdio0, and Wi-Fi is an AIC8800 on sdio1. None of those are the decoder.

## Not in this work

- No Beacon image that contains Netfarer. WebPositive stays in every image. Netfarer becomes the default browser only after it is integrated.
- No VisionFive 2 or Lite flash, and no second copy of the driver "just in case."
- No VP9 or AV1 hardware path. Those stay on the CPU until a different chip shows up.
- The Wave420L encoder and the JPEG block stay off.
- K1 stays parked. Its video block is a different chip and is not this driver.
