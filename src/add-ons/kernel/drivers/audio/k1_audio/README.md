<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright 2026, The Beacon Project. -->

# k1_audio: SpacemiT K1 audio (Orange Pi RV2 3.5 mm jack + HDMI)

One multi_audio device, stereo, 16-bit, playback only, with an "Output"
selector (Headphones: 44.1 / 48 kHz; HDMI: 48 kHz), as Beacon's
pwmdac_jh7110 driver:

    fdt node at 0xd4026000 (ky,ky-i2s0 | spacemit,k1-i2s | U-Boot: ky,x1-spi spi0)
      -> drivers/audio/hmulti/k1_audio/driver_v1        (this driver, K1 only)
        -> /dev/audio/hmulti/k1_audio/1                   (multi_audio API)
          -> media_addon_server: hmulti_audio.media_addon -> mixer -> apps
    data:  multi_audio buffers (one contiguous area < 2 GiB, cached)
           -> PDMA pdma0 channel 6, request 21, cyclic 4 KiB descriptors
           -> SSPA0 FIFO (I2S master, 32-bit frame word = L/R S16, 32 fs BCLK)
           -> ES8323 (slave, I2S 16-bit, MCLK 256 fs on GPIO122) -> jack
    control: TWSI2 (0xd4012000, GPIO84/85) polled I2C -> ES8323 @ 0x11

Status: written 2026-12-08 (Beacon M5). First hardware run 2026-12-08 13:31
(Orange Pi RV2, image m3c, which happened to contain this driver): attached,
published, bring-up done (pads, TWSI2, ES8323 ACK at 0x11, clocks, PDMA
idle), and the user reports sound on the 3.5 mm jack (Netfarer
confirmation pending). Image m5 = same driver + a supports_device() trace.

## Design notes

* **Bring-up off the boot path.** `init_driver` only reads settings and
  publishes the device. Pads, clocks, I2C, the codec and the PDMA are
  touched on the first streaming ioctl (normally the media server after
  login). If a register access hangs the bus, the desktop is already up and
  the last `K1: audio:` line on serial names the step.
* **Non-coherent DMA (K1).** The media node writes the buffers through a
  cached mapping; at every buffer exchange the driver writes back the buffer
  the node has just filled (`riscv_cache_flush_physical_range`, Zicbom)
  before the DMA reaches it. The descriptor page is mapped non-cacheable
  (`riscv_dma_area_uncached`, Svpbmt NC). Buffers and descriptors are below
  2 GiB (the K1 DMA window, 1:1).
* **No interrupt.** The position is the channel's current source address
  (DSADR), polled with snooze() sized to the time left in the buffer.
* **PIO fallback** (`dma off`, or automatic when the PDMA channel is busy or
  its clock does not come up): a real-time kernel thread fills the FIFO
  while STATUS.TNF is set. Expect clicks; it is a diagnostic path.
* The vendor U-Boot DT has neither the codec nor i2s0, so the Orange Pi RV2
  facts (pins, codec address, earphone switch GPIO 79) are built in. GPIO 79
  is also a USB VBUS line (dwc3_k1 drives it high); this driver only drives
  it high if it is not already an output-high, never low.
* GPL-free: see THIRD_PARTY.md (OpenBSD ISC, RT-Thread and NuttX Apache-2.0).

## Settings: ~/config/settings/kernel/drivers/k1_audio

    k1_audio off            # do not attach at all
    dma off                 # PIO feeder instead of the PDMA
    dma_channel 6           # PDMA channel (0..14)
    pins off                # leave the pad mux as firmware set it
    i2c_timing off          # keep the firmware TWSI2 clock mux / ILCR / IWCR
    codec_addr 0x11
    earphone_gpio 79        # or "none"
    attenuation 12          # DAC attenuation in 0.5 dB steps (12 = -6 dB)
    isccr_x2 on             # halve MCLK/BCLK (if the measured rate is 2x)
    swap_lr on              # swap left/right (TX FIFO 16-bit endian swap)
    verbose on              # log every codec register write
    codec_reg 0x00 0x36     # extra codec writes after init (any number)

Since 0.7.1 `verbose on` also turns on the step-by-step TRACE_K1 lines; by
default only the summary lines print.

### Boards (0.7.1, M9)

The headphone jack path (ES8323 on TWSI, GPIO79 amplifier, i2s0) is Orange
Pi RV2 only. On any other K1 board (Milk-V Jupiter has an ES8316 at i2c2
0x11, spk-ctl GPIO127) the jack is not touched and the default output is
HDMI; one `K1: audio:` line says so. Jupiter jack support is future work.

## Serial trace (expected order)

    K1: audio: i2s0@d4026000: driver attached (board "ky x1 orangepi-rv2 board", DT node disabled: attaching anyway); hardware bring-up deferred to the first open; data path DMA, PDMA channel 6
    K1: audio: i2s0@d4026000: multi_audio device published: /dev/audio/hmulti/k1_audio/1
    ... (after login, media server opens the device)
    K1: audio: i2s0@d4026000: bring-up start (settings: ...)
    K1: audio: firmware state: APBC SSPA0 ... TWSI2 ... | ISCCR1 ... | APMU DMA ...
    K1: audio: pad GPIO84 (i2c2 scl, MFPR +0x154): ... (mux 4)   (x2), GPIO118..122 (mux 3) (x5)
    K1: audio: clock: APBC TWSI2 ... -> ... ; clock: APBC TWSI2 now ...; touching TWSI2 next
    K1: audio: i2c: before reset / after reset: ICR ISR ILCR 0x82c469f IWCR 0x142a IBMR 0x3 (SDA 1 SCL 1)
    K1: audio: i2c: ES8323 at 0x11 ACK                              <- MILESTONE 1
    K1: audio: codec regs (as found): 00=.. 01=.. ...
    K1: audio: GPIO79 (earphone switch): output/1 -> output/1 (already high, untouched)
    K1: audio: clock: APBC SSPA0 ... -> writing ...7b ; clock: APBC SSPA0 now ...
    K1: audio: clock: ISCCR1 ... -> ... (48000 Hz: MCLK 153.6 MHz x 16/200, BCLK = MCLK/8); ISCCR1 now ... (sysclk on, bclk on)
    K1: audio: i2s: clock on; reading SSPA0 registers next ; i2s: firmware state / configure / configured
    K1: audio: codec: ES8323 initialised (...)                      <- MILESTONE 2
    K1: audio: dma: APMU DMA ...; channel 6 DCSR 0x8 (idle) ...
    K1: audio: i2s0@d4026000: bring-up done: ES8323 ready, SSPA0 DMA (PDMA), 48000 Hz
    K1: audio: 2 buffers x 1024 frames at phys 0x..., descriptors at 0x...
    K1: audio: dma: ring of N descriptors ...; dma: starting channel 6 ...; dma: started: ch 6 DCSR 0x8000.... DSADR moving
    K1: audio: i2s: enabling SSPA0 (SSE); codec: outputs on, unmuted; stream started   <- MILESTONE 3
    K1: audio: measured rate 48000 Hz (nominal 48000), 0 late buffers               <- MILESTONE 4

Failure shapes:
* Freeze right after a `clock:` / `touching TWSI2 next` / `reading SSPA0
  registers next` line: that block's clock/reset is wrong (bus hang).
  `k1_audio off` gets the desktop back.
* `no ACK from address 0x11`: pins (try `pins off`), I2C timing (try
  `i2c_timing off`), or the codec is elsewhere (`codec_addr`).
* `no buffer completed in 1 s` with DSADR not moving: DMA request/clock;
  try `dma off` (PIO) to separate the DMA from the I2S/codec path.
* Measured rate about 2x nominal: `isccr_x2 on`. Plays but silent: try
  `codec_reg 0x00 0x36` (Linux vendor CONTROL1 value, reference on) and
  check `attenuation`.

## HDMI audio (M8, 2026-12-08)

    data:  multi_audio buffers (DDR, cached; the CPU reads them)
           -> "k1 audio hdmi" kernel thread: S16 -> hdmi-sample words
           -> audio SRAM 0xc08d0400 (4 blocks x 480 frames x 2 x 32 bit)
           -> ADMA 0xc0883800 (cyclic descriptors in SRAM 0xc08d0000)
           -> HDMI SSPA FIFO 0xc0883980 -> HDMI TX (audio enable 0xc0400530 bit 0)

**The RCPU firmware is not needed.** The vendor Linux (`adma-ky.c`) and
RT-Thread (`spacemit-snd-sspa.c`) boot `esos.elf` on the RCPU and do an RPMsg
"startup" / "startup-ok" exchange before starting the ADMA. The esos.elf
that RT-Thread embeds (sha256 d643349c...8f9f, from Bianbu's
/lib/firmware) is not stripped; its `rpmsg_adma_service` does exactly this:

* on "startup": write 1 to 0xc0883880 (ADMA interrupt enable), register
  RCPU IRQ 55 (= `SPACEMIT_K1X_RCPU_IRQ_HDMI_ADMA` in Apache NuttX's RCPU
  port), reply "startup-ok";
* in the IRQ handler: read 0xc08838a0 (ADMA interrupt status), write 0,
  and if bit 0 was set send "#" to the AP (one message per period).

Nothing else in esos touches the ADMA, the HDMI SSPA, the HDMI TX or the
HDMI audio clock (its own DT has no such nodes). So the RCPU is only an
interrupt forwarder: the ADMA interrupt is wired to the RCPU, not to the
AP's PLIC. Beacon programs everything from the AP and polls the ADMA's live
source address (SAR, Marvell TDMA layout) instead of waiting for "#".

What the AP has to do instead of the remoteproc driver (K1Hdmi.cpp, each
step read first, written only if needed, traced before/after):

1. HDMI TX must be clocked (APMU 0x1b8 gate bit 0 + reset bit 9), i.e. the
   display set up by U-Boot; otherwise HDMI audio is reported unavailable.
2. Audio power domain (APMU 0x378, hardware mode: auto_pwr_on | hw_mode,
   status APMU 0xf0 bit 3 / 11) if it is off.
3. APB_SPARE2 (0xd4090104) bits 10/11: PLL1 245.76 / 24.576 MHz taps.
4. APMU_AUDIO_CLK_RES (0x14c): gate bit 12, then audio subsystem out of reset
   (bits 0, 2, 3). The RCPU core stays held: AUDPMU 0xc088c030 (BOOTUP) is
   0 after reset and never written.
5. AUDPMU 0x2c = 0xff (AON peripheral clocks, as both remoteproc drivers do;
   `hdmi_aon off` skips it); audio APB /2 (122.88 MHz) if it is undivided.
6. RCPU_HDMI_CLK_RST (0xc0882044) = div 511, mux 0 (24.576 MHz / 512 =
   48 kHz), gates 0x6, then reset bit 0; ready = (value & 7) == 7.
7. Per stream: ADMA ctrl 0xc0882050 = 1 (hdmi-sample mode), descriptors,
   DCR = 32-bit samples | ABORT | dst hold | src increment, then
   FETCH_NEXT | CH_EN; HDMI TX 0x30 bit 0 on.

No N/CTS, ACR or audio infoframe is programmed: neither the vendor Linux
HDMI driver nor RT-Thread writes any (only the 0x30 enable bit), so the HDMI
TX handles them in hardware. Sample word (vendor `hdmi_reformat()` layout):
S16 in bits 23..8, V bit 24 (set, as the vendor does; `hdmi_vbit off`
clears it), channel status bit 26 in frames 25 (48 kHz) and 32 (24-bit max
word), even parity bit 27 over bits 26..0, block start bit 30 every 192
frames, sample present bit 31.

Position: SAR; if it does not move for 100 ms, the current descriptor
pointer; if that does not move either, the clock (the trace then says the
ADMA is stuck and the stream keeps time for the media node, silently).
The feeder keeps `hdmi_lead` frames (default 480 = 10 ms) ahead.

Output selection: Media preferences (the device's "Output" parameter),
`audio_output hdmi` / `audio_output jack` (it falls back to
/dev/audio/hmulti/k1_audio/1), or `output hdmi` in the settings file; every
switch is saved there. Default: headphones. If HDMI cannot come up (no
display, power domain stuck), the driver plays on the jack instead (not
saved) so the media node stays usable. 44.1 kHz streams cannot switch to
HDMI.

HDMI settings (same file):

    output hdmi             # or headphones (written by the driver)
    hdmi off                # HDMI output unavailable, nothing in the audio domain is touched
    hdmi_power off          # never power the audio domain (fail if it is off)
    hdmi_aon off            # leave AUDPMU 0x2c alone
    hdmi_vbit off           # clear bit 24 in every sample word
    hdmi_lead 480           # frames written ahead of the ADMA (96..960)

Expected HDMI trace (after `audio_output hdmi` or with `output hdmi`):

    K1: audio: i2s0@d4026000: HDMI bring-up start (settings: hdmi_power on, hdmi_aon on, hdmi_vbit on, hdmi_lead 480); RCPU firmware not used
    K1: audio: hdmi: firmware state: APMU power status ... (audio on|off, HDMI on) | AUDIO_PWR_CTRL ... | AUDIO_CLK_RES ... | HDMI_CLK_RES ... | SPARE2 ...
    K1: audio: hdmi: HDMI TX clocked; reading it next
    K1: audio: hdmi: TX status ... (HPD connected), audio ..., mode ...
    [K1: audio: hdmi: power: AUDIO_PWR_CTRL a -> b ; power: status now ...]      (only if the domain was off)
    [K1: audio: hdmi: clock: SPARE2 / AUDIO_CLK_RES (gate) / reset: ... (audio subsystem out of reset)]
    K1: audio: hdmi: clock: AUDIO_CLK_RES now ... (245760 kHz); touching AUDPMU next   <- freeze here = audio domain not accessible
    K1: audio: hdmi: AUDPMU: AON ... BOOTUP 0 BUS ... (RCPU held)
    K1: audio: hdmi: touching the rcpu CCU next
    K1: audio: hdmi: clock: RCPU_HDMI_CLK_RST x -> 0x1ff6 -> 0x1ff7 ...; now 0x1ff7
    K1: audio: hdmi: reading the ADMA and HDMI SSPA next
    K1: audio: hdmi: ADMA firmware state: BCR .. SAR .. DCR .. | ctrl .. clk 0x1ff7 | TX audio .. status ..
    K1: audio: i2s0@d4026000: HDMI bring-up done: audio domain on, 48 kHz HDMI audio clock, ADMA idle, HPD connected
    K1: audio: hdmi: TX audio 0x0 -> 0x1
    K1: audio: hdmi: ADMA desc[0]: BCR 0xf00 SAR 0xc08d0400 DAR 0xc0883980 NDR 0xc08d0100 (4 x 3840 bytes)
    K1: audio: hdmi: ADMA enabling channel (DCR 0x1400020; 0x1500020 if ABORT did not self-clear)
    K1: audio: hdmi: ADMA started: ... DCR 0x1403020 or 0x1407020 (CH_EN, +ACTIVE) ...
    K1: audio: stream started: HDMI, 48000 Hz, 2 x 1024 frames, lead 480 frames
    K1: audio: hdmi: first second: ~48000 frames played (position from SAR, ...), 0 underruns   <- MILESTONE
    K1: audio: measured rate 48000 Hz (nominal 48000), 0 late buffers

Failure shapes: "ADMA SAR ... not moving for 100 ms" (then CUR_DESC, then
clock): the ADMA does not run, look at its DCR/BCR in the "not moving"
line. Plays (rate 48000 from SAR) but the TV is silent: try `hdmi_vbit off`;
check the TV's input is HDMI with audio (DVI sinks have none).
