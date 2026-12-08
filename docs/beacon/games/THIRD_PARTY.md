<!-- SPDX-License-Identifier: MIT -->
# Beacon games and game libraries: third-party code, data and credits

Cross-built for Haiku riscv64 on the Linux laptop (gcc 13.3 cross tools, sysroot
`~/beacon/games/sysroot`). Build notes and scripts: `docs/beacon/games/` and
`~/beacon/games/notes/`. Beacon's own scripts (launchers, packaging) are MIT.
Each package carries its licence texts in `documentation/packages/<name>/`.
The GPL/LGPL programs are distributed with their complete corresponding
source: the upstream archives listed here plus the patches in
`docs/beacon/games/patches/`.

Not affiliated: DOOM is a trademark of id Software; Duke Nukem is a
trademark of Gearbox Software; TekWar is a trademark of its owners; Rise of
the Triad is a trademark of Apogee Software, Ltd. These packages are not made,
endorsed or supported by id Software, ZeniMax, 3D Realms, Gearbox, Capstone,
IntraCorp, the TekWar rights holders or Apogee.

## Libraries

| Component | Version / source (sha256) | Licence | Changes |
|---|---|---|---|
| GLU | 9.0.0, archive.mesa3d.org (`4387476a…e264`) | SGI Free Software License B 2.0 | HaikuPorts patchset |
| GLEW | 2.2.0, sourceforge (`d4fc8289…53e1`) | BSD-3 / MIT (GLEW-LICENSE.txt) | HaikuPorts patchset |
| SDL | 2.32.10, libsdl.org (`5f5993c5…5165`) | Zlib | HaikuPorts patchset; haiku-pi project patches (github.com/haiku-pi/haiku-rpi commit `e5a41c89dd99`, `patches/libsdl2/`: Vulkan through Mesa's Haiku WSI, GL core/ES contexts, swap interval, per-thread GL context, event thread, display modes, window placement; under SDL's licence); Beacon: relative-mouse warp loop (102), relative mode with the pointer outside the window + WarpMouse (104; first built as 103, renumbered because 103 was used by a doc-only repack); message boxes always in front of full-screen SDL windows (105, `src/video/haiku/SDL_bmessagebox.cc`); no hang at exit when a program quits with audio open without SDL_Quit: SDL_AudioQuit also runs from a static destructor (106) |
| SDL_mixer | 2.8.1 (`63804b4b…b2bb`) | Zlib; bundled minimp3 CC0, dr_flac public domain/MIT-0, Timidity Artistic | Beacon (102; first built as 101, renumbered likewise): Haiku native MIDI rewritten (`native_midi_haiku.cpp`, own sequencer thread + BMidiSynth), native MIDI default on Haiku (`music.c`) |
| SDL_net | 2.2.0 (`4e4a8919…7feb`) | Zlib | none (linked with -lnetwork) |
| SDL_image | 2.8.12 (`393f5efb…5381`) | Zlib | none |
| SDL_ttf | 2.24.0 (`2c45241a…41a2`) | Zlib | none |
| sdl12-compat | 1.2.68 (`63c6e4dc…d02d`) | Zlib | Haiku uses the POSIX dlopen path (`__HAIKU__`) |
| fmt | 11.2.0 (`bc23066d…c6af`), static, inside SuperTux only | MIT | none |
| OpenAL Soft | 1.21.1 (`8ac17e4e…467f`) | LGPL-2.0+ | HaikuPorts patchset (Haiku BSoundPlayer backend) |

## Games

| Component | Version / source (sha256) | Licence | Changes |
|---|---|---|---|
| Chocolate Doom | 3.1.1 (`1edcc412…da23`) | GPL-2.0+ | HaikuPorts paths patch; Beacon: per-run `-swrender`, `-nosmoothscale`, `-novsync`; arrow keys as menu fallback |
| UZDoom | git `584dd1d1ae30` (`71fa51eb…f2b`) | GPL-3.0+ (see its docs/licenses); brightmaps/game_support/widescreen pk3s: free, not for sale (their license.md); logo CC BY-SA 4.0 | HaikuPorts patchset |
| PrBoom+ | 2.6.66 (`4b647b4b…3438`), built for comparison only | GPL-2.0+ | HaikuPorts patchset |
| EDuke32 | 20200907-r9257 (`97263005…bf9`) | GPL-2.0 + BUILD engine licence (BUILDLIC.TXT) | HaikuPorts patch; Beacon: no stdout redirect on Haiku, FLAC optional |
| JFTekWar | git `b1cd0c8d0470` (tag 20260603), github.com/jonof/jftekwar; JFBuild git `40a98be571e3`, JFAudioLib git `68be97f6d33d` | TekWar game code (Capstone 1995, released by Les Bird): **no licence stated** (upstream: "not licensed under any discernable terms"); JFBuild: BUILD engine licence (BUILDLIC.TXT, Ken Silverman: free of charge, Internet distribution only, no commercial use); JFAudioLib: GPL-2.0+; libsmacker LGPL-2.1; libsquish MIT; rg_etc1 Zlib | Beacon: Haiku data/settings folders; JFAudioLib "Haiku MIDI" driver (Midi Kit soft synth); W/A/S/D in menus; klseek sizeof fix; shareware mode (demo level, demo sound order, guns, pickups, end screens); quit on window close / SIGTERM; savegames readable; built with -fsigned-char (jftekwar 101) |
| Taradino (Rise of the Triad) | git `f549423e1337` (version 2026.11.29), github.com/fabiangreffrath/taradino | GPL-2.0+ (COPYING); `rott/vgatext.*` MIT; `rott/vgafont.h` public domain (Joseph Gil) | Beacon: Haiku settings/data folders; W/A/S/D + mouse defaults, windowed start, W/A/S/D in menus; HIGH RES option (640x400/320x200); window close / SIGTERM save settings and exit 0; built with -fsigned-char (rott 100); mouse captured in a window during play, no RPATH (rott 101). No game data in any package |
| Emilia Pinball | adoptware/pinball git `7f6887d8` (`dc768724…3517`) | GPL-2.0 | Beacon: Haiku treated as POSIX, Allegro macro stub, table modules built in (RZR_LIBSTATIC); SDL_QUIT ends the game cleanly (`base/Keyboard.cpp`, 101); window centred, menu web address shown without scheme (`base/TextureUtil.cpp`, `src/Pinball.cpp`, 102) |
| OpenTTD | 14.1 (`2c14c8f0…3494`) | GPL-2.0 | Beacon: `ini.cpp` includes fcntl.h/unistd.h on Haiku; OpenGL driver accepts either VAO extension below GL 3.0 (`src/video/opengl.cpp`, 101); automated survey defaults to "no" (`src/table/settings/network_private_settings.ini`, 102) |
| SuperTux | 0.7.0 (SuperTux-v0.7.0-Source.tar.gz) | GPL-3.0+ (code); data under several free licences (data/AUTHORS, ACKNOWLEDGEMENTS.txt) | HaikuPorts patch; glm used header-only; launcher sets SUPERTUX2_DATA_DIR |
| OpenGFX / OpenSFX / OpenMSX | 7.1 / 1.0.3 / 0.4.2 (cdn.openttd.org) | GPL-2.0 / CC BY-SA 3.0 (its license.txt) / GPL-2.0 | unmodified; OpenGFX/OpenSFX as release tars, OpenMSX extracted from its tar (OpenTTD reads music only from plain files) |

Licence notes for JFTekWar, stated plainly: (1) the TekWar game code has
no licence; the maintainer decided to ship it (2026-12-07). (2) The BUILD
licence allows only free, non-commercial distribution over the Internet, so
the image may be downloaded free of charge but not sold or put on physical
media for sale. (3) JFAudioLib is GPL-2.0, and the GPL forbids extra
restrictions such as the BUILD licence's; the combined program does not
strictly satisfy both. All Build engine ports ship like this (EDuke32 was
accepted in Beacon on the same terms). The jftekwar package carries
BUILDLIC.TXT, the GPL text, the other licences and its patches in
`documentation/packages/jftekwar/`.

"Build Engine & Tools" Copyright (c) 1993-1997 Ken Silverman
Ken Silverman's official web site: "http://www.advsys.net/ken"
See the included license file "BUILDLIC.TXT" for license info.

## Unmodified HaikuPorts packages added to the image

| Package | Version | Licence | Needed by |
|---|---|---|---|
| zmusic | 1.3.0-1 | GPL-3.0 | UZDoom |
| glib2 | 2.90.1-9 | LGPL | zmusic (bundled fluidsynth) |
| libpcre2 | 10.45-1 | PCRE (BSD-style) | glib2 (needs libpcre2_8 >= 0.14; the image has 10.43) |
| libffi | 3.4.6-1 | MIT | glib2 |
| libvpx | 1.13.1-1 | BSD-3 | UZDoom (movie playback) |
| lzo | 2.10-3 | GPL-2.0 | OpenTTD |
| physfs | 3.2.0-1 | PhysicsFS licence (zlib-style) | SuperTux |
| timgmsoundfont | 2011.12.11-1 (any) | Public Domain (package metadata: (c) 2004 Tim Brechbill, 2011 Pete Goodeve; https://goodeveca.net/haiku/sounds.html). The HaikuPorts package ships no licence text file; the public-domain grant is in its .PackageInfo | OpenTTD music (Midi Kit soft synth soundfont, `data/synth/TimGM6mb.sf2`) |

These are copied as released by HaikuPorts (riscv64 repository, 2026-12-06);
they carry their own licence texts.

## Icons

Each game carries its own project's icon as an HVIF vector icon (`BEOS:ICON`
attribute and `VICN` resource). The project's raster frames were converted
pixel for pixel by Beacon's `pix2hvif.py`; nothing was redrawn. Sources and
checksums: `~/beacon/games/icons_v1/SOURCES.md` (pkg_v12).

| Package / launcher | Icon source | Licence |
|---|---|---|
| chocolate_doom (app, "DOOM shareware episode") | Chocolate Doom 3.1.1 `data/doom.ico` | GPL-2.0 |
| chocolate_doom and uzdoom "Freedoom Phase 1" / "Phase 2" | Freedoom 0.13.0 official desktop icons (`dist/Makefile`: sprites `playa2a8`, `heada1`) | BSD-3-Clause |
| emilia_pinball | Emilia Pinball git 7f6887d8 `data/pinball.xpm` | GPL-2.0 |
| openttd | OpenTTD 14.1 `media/openttd.{16,32,64}.png` | GPL-2.0 |
| jftekwar | JFTekWar b1cd0c8d `rsrc/game_icon.ico`, `rsrc/game.png` | no licence stated, the same as the JFTekWar code (licence note 1) |
| taradino (Rise of the Triad) | Taradino f549423e `misc/taradino.ico` | GPL-2.0 |
| supertux | HaikuPorts `games-arcade/supertux` vector icon (Handmaus, PR #7493) | MIT (HaikuPorts); SuperTux artwork GPL-3.0 / CC-BY-SA |

UZDoom's app and its DOOM shareware launcher still carry the placeholder,
Haiku's `Prefs_Joystick` vector icon (`data/artwork/icons`, MIT).

## Game data

| Data | Source (sha256) | Licence | Notes |
|---|---|---|---|
| DOOM shareware doom1.wad v1.9 | archive.org DoomsharewareEpisode (zip `63ad7609…45f7`, WAD `1d7d43be…c771`) | id Software Limited Use Software License; "The DOOM shareware wad is freely distributable" (John Carmack, 1999, quoted in Debian's doom-wad-shareware copyright file) | unmodified, free of charge only |
| Freedoom | 0.13.0 (`3f9b264f…8f59`) | BSD-3 | unmodified |
| Duke Nukem 3D shareware 1.3D | archive.org `3dduke13` (3dduke13.zip `c67efd17…3d0e`, sha1 `72b83273…aeb3`) | 3D Realms shareware LICENSE.TXT | the release zip shipped unmodified (all files as released); unpacked into the user's folder on first run |
| TekWar playable demo (1995) | tekwar.zip, DOS Games Archive (`6f65cfad…c3c0`) | released for free distribution; the archive has no licence text. Bundled by the maintainer's decision; the retail game is not included | CITY.MAP, TILES000-008.ART, PALETTE.DAT, LOOKUP.DAT, TABLES.DAT, SOUNDS, SONGS byte-identical, lower-case in `data/tekwar`; the demo's own README (MANUAL.TXT, its only text file) and SOURCE.txt in `documentation/packages/tekwar_shareware_data/`; DOS programs and FLIC intros left out |
| Rise of the Triad shareware 1.3 ("The HUNT Begins") | 1rott13.zip (`eea67a85…1ad1e`), fetched by the rott launcher from classicdosgames.com | Apogee shareware licence (VENDOR.DOC): free to copy unmodified, **no bundling without Apogee's permission** | **never in the image or any Beacon package** (maintainer decision 2026-12-07; Apogee still sells the game). On first start the launcher offers to download the official zip, checks its SHA-256 and unpacks only HUNTBGIN.WAD/RTL/RTC, REMOTE1.RTS, VENDOR.DOC into `~/config/non-packaged/data/rott`. Retail files (darkwar.wad etc.) placed there are used instead |
