<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright 2026, The Beacon Project. -->

# Third-party sources: wave511_h264

Every file in this directory is Beacon's own code under the MIT licence.
No source lines were copied from another project.

| File | Licence | Written from |
|------|---------|--------------|
| `Wave511Plugin.cpp`, `.h` | MIT (Beacon) | Haiku's media plug-in headers (`headers/private/media/DecoderPlugin.h`, `ReaderPlugin.h`, MIT) and the Beacon driver header `wave511_ioctl.h`. |
| `Wave511Decoder.cpp`, `.h` | MIT (Beacon) | The same headers; the call order of Beacon's own ffmpeg wrapper (`local-build/ffmpeg-wave511_v3/libavcodec/wave511dec.c`, same authors). avcC layout from ISO/IEC 14496-15. |
| `Mp4Reader.cpp`, `.h` | MIT (Beacon) | Box layouts from ISO/IEC 14496-12 (ISO base media file format). |
| `YuvConvert.cpp`, `.h` | MIT (Beacon) | Published BT.601 / BT.709 coefficients. |
| `Jamfile`, `README.md`, `THIRD_PARTY.md` | MIT (Beacon) | — |

## Credits (ideas, no code)

* **air/OS** (`airos-works/haiku`, MIT): the `nvdec` and `sunxi_cedar`
  media add-ons, and X512's NvDecPlugin port of `nvdec`, showed the shape
  of a hardware decoder add-on on Haiku: list a codec only where the device
  node exists (Haiku gives a format to one decoder and does not fall back),
  use the ffmpeg add-on's `B_MISC_FORMAT_FAMILY` / `'ffmp'` / codec-id
  description so the formats match its reader, and convert pictures in row
  bands on a pool of threads that lives as long as the decoder. Read at
  air/OS commit `4d0d7377` (see `~/beacon/refs/airos-media-plugins-2026-12-04/SOURCE.txt`
  on the build machine) and NvDecPlugin's README; NvDecPlugin's own
  repository was not found publicly.
* The software fallback that loads the ffmpeg add-on's decoder, the chunk
  replay, the MP4 reader and the lazy device open are Beacon designs.

Haiku's media kit and the ffmpeg add-on are MIT; nothing of them is copied
here (the add-on links against `libmedia` as every media add-on does, and
loads the ffmpeg add-on at run time only when it is installed).
