<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright 2026, The Beacon Project. -->

# Audio on Beacon (JH7110 boards)

| Board | 3.5 mm jack | HDMI audio | Jack detect |
|---|---|---|---|
| Orange Pi RV | yes (PWM-DAC) | yes (confirmed 0.6) | none found (DT; schematic not checked) |
| VisionFive 2 | yes (PWM-DAC) | yes (confirmed 0.6) | none (schematic V1.2A: J4 switch pins not wired to a GPIO) |
| VisionFive 2 Lite | no jack | yes (confirmed) | n/a |

One driver, `pwmdac_jh7110`, gives one device (`/dev/audio/hmulti/pwmdac/1`)
with both outputs and an on-the-fly Output selector. Details, settings and
serial lines: `src/add-ons/kernel/drivers/audio/pwmdac_jh7110/README.md`.

## Choosing the output

* **Deskbar:** right-click the speaker icon > **Output** > Headphones or
  HDMI. The check mark shows the current output; one that cannot be used
  (e.g. no display, or the jack on the Lite) is greyed out. Playback goes
  on without restarting the app (a short click).
* **Media preferences:** the device > Output pop-up (same control).
* **Terminal:** `audio_output`, `audio_output hdmi`, `audio_output jack`.

All three set the driver's "Output" mux, and the driver writes
`output headphones|hdmi` to `~/config/settings/kernel/drivers/pwmdac_jh7110`,
so the choice survives a reboot, also after a power cut. The media add-on
(hmulti_audio) does not replay its own saved copy of this one control at
start (`MultiAudioNode::_DriverKeepsParameter()`): it is written only on a
clean media_server quit, so it can be older than the driver's file. Default:
headphones (HDMI on the Lite).

The Deskbar submenu appears for any audio device whose driver exposes a
two-or-more-way mux named "Output"; other devices just don't show it.

## Automatic switching on plug/unplug

Not possible on these boards: none has a headphone-detect signal (see
FINDINGS.md, "Choosing headphones vs HDMI from the Deskbar volume icon").
If a future board or codec HAT has one, the place for it is the driver: on a
detect change, call `SetOutput(headphones|hdmi, false)` (don't overwrite the
user's saved choice) and let desklink show the new state the next time its
menu opens.

## Known limitations

* Clicks from late timer ticks (no DMA yet), see the driver README.
