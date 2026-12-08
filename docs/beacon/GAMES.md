<!-- SPDX-License-Identifier: MIT -->
# Beacon 0.7 games

Duke Nukem 3D (EDuke32 + shareware) was dropped from the image on 2026-12-07
(maintainer decision; packages and patches archived in
`~/beacon/archive/games_2026-12-06/duke3d/`). TekWar (JFTekWar + the 1995 demo data) ships
instead (maintainer decision 2026-12-07; see "TekWar" below).

Games that show Beacon's GPU support on the JH7110 PowerVR (Vulkan 1.2 through
Mesa pvr; OpenGL through Zink when `/dev/gpu/powervr_jh7110` exists, softpipe
otherwise). All are cross-built on the laptop as ordinary hpkgs; credits,
sources and licences are in [games/THIRD_PARTY.md](games/THIRD_PARTY.md), the
source patches in [games/patches/](games/patches/).

Status: work in progress. Board checks of Emilia, OpenTTD and SuperTux done
on 2026-12-07 (test-scanout-2026-12-07); values marked TBD are still open.

## Packages

Built by `~/beacon/games/notes/make-games-packages.py` into
`~/beacon/games/pkg_v11/` (pkg_v10 with the Deskbar entries moved to the top-level Games menu; pkg_v10 = pkg_v9 + TekWar, built by `~/beacon/games/tekwar/port_v1/tools/make-tekwar-pkg_v2.py`; with `SHA256SUMS`, `IMAGE_PACKAGES.txt`, `IMAGE_PACKAGES_full.txt`
and `IMAGE_PACKAGES_nouzdoom.txt`).

| Package | What | Deskbar (top-level Games menu) |
|---|---|---|
| libsdl2 2.32.10 | SDL2 with native Haiku video/audio, GL core/ES contexts and Vulkan through Mesa's Haiku WSI (haiku-pi patches) | - |
| sdl2_mixer, sdl2_net, sdl2_image, sdl2_ttf | SDL2 add-on libraries (mixer without fluidsynth) | - |
| openal 1.21.1, glu 9.0.0, glew 2.2.0 | libraries for the games | - |
| sdl12_compat 1.2.68 | built, not put on the image (no game needs it) | - |
| chocolate_doom 3.1.1-104 | light, faithful Doom engine (SDL2 renderer) | DOOM shareware episode / Freedoom Phase 1 / Phase 2 (Chocolate Doom) |
| uzdoom 4.14.4 (git 584dd1d1) -101 | modern Doom engine, Vulkan and OpenGL renderers | DOOM shareware episode / Freedoom Phase 1 / Phase 2 (UZDoom) |
| doom_shareware_data 1.9 | id's doom1.wad v1.9, unmodified, with id's licence | - |
| freedoom 0.13.0 | Freedoom Phase 1 + 2 IWADs | - |
| emilia_pinball 0.3 (git 7f6887d8) -103 | 3D pinball (OpenGL); Beacon patches: Quit / window close end it cleanly, window opens centred, menu web address not clipped | Emilia Pinball |
| openttd 14.1-103 + openttd_gfx/sfx/msx | transport simulation, SDL2 + OpenGL video driver (Beacon patch for GL 2.1); automated survey off by default, no first-run prompt; OpenMSX ships extracted (OpenTTD never reads music from .tar) | OpenTTD |
| supertux 0.7.0-102 | 2D platformer; 286 MB and only 2.5-9 fps on this GPU, so only in `IMAGE_PACKAGES_full.txt` (pending the maintainer); the launcher picks the `opengl20` renderer on first run | SuperTux |
| jftekwar 20260603-104 | JFTekWar: Build engine port of Capstone's TekWar (1995); SDL2, classic 8-bit renderer shown through GL 2.1 or SDL software; music through the Midi Kit soft synth | TekWar |
| tekwar_shareware_data 1.0 | the 1995 playable demo's data (level CITY.MAP), unmodified | - |

Unmodified HaikuPorts runtime packages added to the image for these games:
`zmusic` (UZDoom), `glib2` + `libffi` + `libpcre2` 10.45 (needed by zmusic; the image's libpcre2 10.43 is too old for glib2), `libvpx` (UZDoom),
`lzo` (OpenTTD), `timgmsoundfont` (General MIDI soundfont, public domain, in `data/synth`: the Midi Kit's built-in fluidsynth needs one for OpenTTD's music), `physfs` (SuperTux only). Everything else the games link
(libogg, libvorbis, freetype, libpng, curl, icu74, xz, bzip2, zlib,
libexecinfo, Vulkan/GL) is already on the image. All package requires were
checked against the test image's package list.

Sizes (hpkg): about 91 MB without SuperTux (`IMAGE_PACKAGES.txt`), about
380 MB with it (`IMAGE_PACKAGES_full.txt`). The 2048 MB image has about
1 GB free.

`IMAGE_PACKAGES_nouzdoom.txt` (prepared, not applied) leaves out UZDoom and
the packages only it needs: zmusic, glib2, libffi, libvpx and libpcre2 10.45.
On the test image nothing else requires them (git needs `libpcre2_8 >= 0.12`,
which the image's own libpcre2 10.43 provides). About 61 MB instead of 97 MB.

OpenTTD's OpenMSX music plays through the Midi Kit (bemidi driver ->
BSoftSynth, fluidsynth built into libmidi.so), which needs a soundfont in
`data/synth`; without one it is silent. With timgmsoundfont the MIDI path is
active (checked 2026-12-07); whether it sounds right is still to be heard.

Icons (pkg_v12, 2026-12-07, approved by the maintainer): each game now
carries its own project's icon as an HVIF vector icon, in place of the
Prefs_Joystick placeholder. Chocolate Doom's chocolate-bar icon goes on the
app and "DOOM shareware episode". Freedoom's official Phase 1/2 icons go on
the Freedoom launchers (Chocolate Doom and UZDoom). Emilia Pinball, OpenTTD,
JFTekWar and Taradino use their shipped icons, and SuperTux uses HaikuPorts'
vector icon. UZDoom's app and DOOM launcher keep the placeholder.
Repackaged: chocolate_doom 105, uzdoom 102, emilia_pinball 104, openttd 104,
supertux 103; jftekwar 103 brings its own. The icons, their sources and the
apply script are in `~/beacon/games/icons_v1` (SOURCES.md). Why HVIF: see
FINDINGS, "BEOS:ICON takes only HVIF". Board check pending.

Launchers (pkg_v13, 2026-12-07): doom-launch.sh (Chocolate Doom, UZDoom) and
the SuperTux launcher run the game as a child (`"$engine" ...; exit $?`)
instead of `exec`, like JFTekWar 104. A script started from a Deskbar
symlink is pre-registered by the roster, and exec into a BApplication can
lose B_READY_TO_RUN and hang (FINDINGS). pkg_v13 also puts the current
THIRD_PARTY.md into every package that carries a copy (revisions +1).

pkg_v14 (2026-12-07): libsdl2 2.32.10-104 (mouse fixes) and sdl2_mixer
2.8.1-102 (native MIDI rewrite) are the ROTT agent's code packages, first built
as -103 / -101 and renumbered because pkg_v13 had already used those numbers
for doc-only repacks. rott 2026.11.29-101 (Taradino, no game data) is in all
three image lists for now; whether it ships in 0.7 is the user's decision. The
other doc-carrying packages got the current THIRD_PARTY.md again (+1).

pkg_v17 (2026-12-07): openttd 14.1-107. The Deskbar entry now points at a
launcher script (`apps/OpenTTD/OpenTTD launcher`), because OpenTTD finds its
data next to argv[0] and a symlink to the binary made it fail with "No
available language packs" (RC2 board). The script runs the game as a child
from its own folder. pkg_v15/v16 swapped libsdl2 105 (message boxes in front
of full screen) and 106 (no exit hang with audio open). Beacon 0.7 image list:
`IMAGE_PACKAGES_0.7.txt` = the nouzdoom list without Emilia Pinball (dropped
from 0.7 by the user).

Deskbar: Games is its own top-level Deskbar menu (`data/deskbar/menu/Games`,
next to Applications, Demos, Desktop applets and Preferences; maintainer
decision 2026-12-07). Since pkg_v11 every games package puts its entries
there (chocolate_doom 104, uzdoom 101, emilia_pinball 103, openttd 103,
supertux 102; jftekwar from 102). Nothing in the Beacon tree itself uses an
Applications > Games folder (Haiku's own demos are in the top-level Demos
menu), so this is the only Games menu. The folder has no localised-name
attribute (unlike Haiku's four menus, `src/data/directory_attrs/deskbar-*.rdef`),
so it shows as "Games" in every language.

Data and engines are separate packages. The Doom launchers search
`~/config/non-packaged/data/doomdata`, `~/config/data/doomdata` and
`/boot/system/data/doomdata` for the IWAD.

## Renderers, speed, sound, input (Orange Pi RV)

| Game | Renderer | fps | Sound | Input | Screenshot |
|---|---|---|---|---|---|
| Chocolate Doom | SDL2 render (GL via Zink / software) | timedemo 1080p `-nosmoothscale`: 51.8 fullscreen (scan-out), 55.8 window; 35 (cap) in play, flat over 10 min | TBD | TBD | TBD |
| UZDoom | Vulkan / OpenGL | not usable yet (2026-12-07): the Vulkan backend rejects the pvr device ("No Vulkan device found supports the minimum requirements"; it needs samplerAnisotropy, fragmentStoresAndAtomics, multiDrawIndirect, independentBlend) and falls back to GL; Zink on pvr offers only GL 2.1 / GLSL 1.20: 1.5 fps; `+vid_preferbackend 0` exits with rc 255 after creating the window | TBD | TBD | TBD |
| Emilia Pinball | OpenGL 2.1 (Zink) | Tux table, 1024x768 window: 18.6 (image GPU libs hpkg_v7), 29.0 (hpkg_v9 libs) | audio opens (22050 Hz); not yet heard | not yet tested | `~/beacon/games/shots/emilia_tux_2026-12-07.png` |
| OpenTTD | sdl-opengl (GL 2.1) | 1280x720 window, in game: 13.7 swaps/s (hpkg_v7), 16.6 (hpkg_v9) | OpenSFX loads; music see above | not yet tested | `~/beacon/games/shots/openttd_2026-12-07.png` |
| SuperTux | `opengl20` / `sdl` (the default `opengl` needs GLSL 3.30: fatal on GL 2.1) | title screen, 1280x720 window: gl20 2.5 (hpkg_v7) / 4.2 (hpkg_v9), sdl 3.2; 640x400 gl20 9 (hpkg_v9) | not judged | not tested | `~/beacon/games/shots/supertux_gl20_2026-12-07.png` |

Quitting (2026-12-07): Emilia (101) and SuperTux quit cleanly on window close,
Deskbar Quit or `hey <app> quit`. OpenTTD quits at once from the main menu; in
a game it shows its own "Exit?" dialog, as upstream does on every desktop
system (Windows WM_CLOSE, macOS applicationShouldTerminate, SDL_QUIT all call
`HandleExitGameRequest()`), and SDL turns SIGTERM into the same request. Left
as upstream. `autosave_on_exit = true` in openttd.cfg makes it save and exit
without asking.

Privacy (OpenTTD, checked in the 14.1 source): with the survey set to "no"
(Beacon default since 102; upstream asks on first run) nothing is sent on exit
or on a crash (`NetworkSurveyHandler::Transmit` returns unless the setting is
"yes"). Other network use is only on request: online content (the content
service and `binaries.openttd.org` mirror), multiplayer (game coordinator,
TURN relay, which itself asks first). There is no update check. A user config
written by an older build that still says `participate_survey = ask` keeps
asking once; fresh installs do not.

Emilia's window position (centred, 102) is built and packaged but not yet
checked on the board.

## TekWar

JFTekWar (github.com/jonof/jftekwar `b1cd0c8`, JFBuild `40a98be`,
JFAudioLib `68be97f`), cross-built with six patches
(`games/patches/jftekwar-20260603-*`) and `-fsigned-char` (riscv64 char is
unsigned; libsmacker's `char` -1 errors were never seen). Port notes:
`~/beacon/games/tekwar/port_v1/NOTES.md`; demo data notes:
`~/beacon/games/tekwar/data_v1/NOTES.md`.

- Data: `tekwar_shareware_data` installs the demo files lower-case in
  `/boot/system/data/tekwar` (JFBuild looks names up case-sensitively).
  Search order, highest first: `~/config/settings/JFTekWar`,
  `~/config/non-packaged/data/tekwar`, `~/config/data/tekwar`,
  `/boot/system/data/tekwar`. With the demo data (city.map, no city1.map)
  the game starts straight into the demo level; retail files placed in
  `~/config/non-packaged/data/tekwar` switch it back to the full game.
- Settings, saves and `tekwar.log`: `~/config/settings/JFTekWar`.
- Controls: on first run the launcher copies `beacon-defaults/tekwar.ini`
  (upstream's "modern" set): W/S forward/back, A/D strafe, arrows turn,
  mouse turns and looks (mouse look on, U toggles), left button / Ctrl
  fire, right button / E use, Space jump, left Alt crouch, Shift run.
  Menus: W/S/A/D as well as the arrows. Existing settings are never changed.
- Video: full screen, drawn at 960x540 by the 8-bit renderer and scaled up
  (exactly 2x on 1080p, aspect kept) by a GLSL 1.10 palette shader (GL 2.1,
  Zink). Options > Video mode: size (standard modes from 640x400 up to the
  desktop size, 1280x720 and 1920x1080 included), full screen or window,
  Apply; saved to `tekwar.ini`. Alt+Enter switches full screen/window.
  `showfps 1` in the console (the ` key) shows the frame rate. Without
  `/dev/gpu/powervr_jh7110` the launcher sets `BUILD_NOGL=1` (SDL software
  surface) and the first-run default is a 640x480 window. Settings from an
  earlier jftekwar (101) are kept: use the menu or Alt+Enter there.
- Deskbar: Games > TekWar (`data/deskbar/menu/Games/TekWar`, from 102).
- Sound: effects through SDL audio; music (HMP songs converted to MIDI)
  through a Beacon JFAudioLib driver on BMidiSynth (libmidi's FluidSynth
  with timgmsoundfont).
- Quitting: window close, Deskbar Quit and SIGTERM end the game; ESC menu
  "Quit" shows the demo's end screens first.
- Board status: TBD (laptop: cross build, symbol check, Linux run of the
  same patches with the packaged file set: demo level renders, W/D move,
  mouse turns and looks, ESC menu navigates with W/S).

## Rise of the Triad

Taradino (github.com/fabiangreffrath/taradino `f549423e`, version
2026.11.29), the SDL2 port of Apogee's 1994 Rise of the Triad, cross-built
with five patches (`games/patches/taradino-2026.11.29-*`), `-fsigned-char` and
no RPATH. Package `rott 2026.11.29-101` (pkg_work_v1/pkg_v4); it needs
`libsdl2 2.32.10-103` and `sdl2_mixer 2.8.1-101` (pkg_libfix_v1) and libmidi
with the soft-synth lock (see FINDINGS) for working mouse capture and music. Port notes:
`~/beacon/games/rott/port_v1/NOTES.md`; packaging and launcher notes:
`~/beacon/games/rott/pkg_work_v1/NOTES.md`.

- Data: **none shipped** (maintainer decision 2026-12-07: Apogee's VENDOR.DOC
  forbids bundles and Apogee still sells the game). On first start the
  launcher (`apps/ROTT/Rise of the Triad`) asks with `alert` whether to
  download the official, unmodified shareware zip (1rott13.zip, v1.3,
  SHA-256 `eea67a85…1ad1e`) with curl, checks the checksum, unzips it and
  its inner ROTTSW13.SHR, and copies only HUNTBGIN.WAD/RTL/RTC, REMOTE1.RTS
  and VENDOR.DOC into `~/config/non-packaged/data/rott`. Offline, a bad
  checksum or a failed unpack each show an alert, and nothing is installed.
  Search order: current folder, `$ROTT_DATA_DIR`,
  `~/config/non-packaged/data/rott`, `~/config/data/rott`,
  `/boot/system/non-packaged/data/rott`, `/boot/system/data/rott`, then the
  app folder. The full game (darkwar.wad etc.) found anywhere there is used
  before the shareware.
- Settings, saves and screenshots: `~/config/settings/ROTT/huntbgin/`
  (or `darkwar/` for the full game).
- Mouse: during play the game captures the mouse (pointer hidden, also in a
  window); menus, pause and switching windows let it go. Ctrl+G turns the
  capture in a window off and on.
- Controls (defaults): W/S forward/back, A/D strafe, arrows turn, mouse turns
  and looks (mouse look on), left button / Ctrl fire, right button / E use,
  left Shift run, Alt strafe, Q aim, Tab map. Menus: W/A/S/D as well as the
  arrows (letters W/A/S/D no longer jump to menu items).
- Video: 640x400, software renderer, starts in a window. Options > Ext User
  Options: FULLSCREEN (also Alt+Enter) and HIGH RES (RESTART) (640x400 or
  320x200, used at the next start); both are saved in `config.rot`.
- Sound: effects through SDL audio; music (MIDI) through SDL2_mixer's native
  MIDI (Beacon rewrite in sdl2_mixer 101), i.e. the Midi Kit soft synth with
  timgmsoundfont (the package requires it). Upstream's native MIDI played
  nothing (see FINDINGS). No libADLMIDI, so Ext User Options has no ADLIB
  MUSIC item.
- Quitting: the menu's Quit shows the shareware end screen. Window close,
  Deskbar Quit and SIGTERM save the settings and exit at once (status 0).
- Deskbar: Games > Rise of the Triad (`data/deskbar/menu/Games/Rise of the Triad`).
- Board status (2026-12-07): rott 100 (pkg_v3) installed and played by the
  maintainer: runs from Deskbar, sound effects; no music and an uncaptured
  mouse in a window, both fixed (debug runs 1-4 with the new libraries loaded
  through LIBRARY_PATH: the maintainer hears the music, mouse captured and
  released, clean exit). Packages 101/103/101 not yet installed on the board.

## Image build

In the release build environment:

```
BEACON_GAMES_HPKG_DIR=$HOME/beacon/games/pkg_v11
BEACON_GAMES_HPKGS="$(cat $HOME/beacon/games/pkg_v11/IMAGE_PACKAGES.txt)"
# or IMAGE_PACKAGES_full.txt to add SuperTux
```

`build/jam/images/HaikuImage` adds each named package to `system/packages`
(the block after the Vulkan one; empty names are skipped). The games need the
Vulkan/GL packages (`BEACON_VULKAN_HPKGS`) too.

## Controls

Chocolate Doom starts with modern controls: on its first run (no
`~/config/settings/chocolate-doom/default.cfg` yet) the launcher copies
`default.cfg` and `chocolate-doom.cfg` from `apps/ChocolateDoom/beacon-defaults/`.
WASD to move (W 17, S 31, A 30, D 32 as AT scancodes), E to use (18), left
Shift to run (42); arrows still turn, Ctrl fires, Alt strafes. Mouse: left
button fires, right button uses, wheel up = previous weapon (button 3), wheel
down = next weapon (button 4), the same as UZDoom (`mwheelup weapprev`), no forward/strafe/run on mouse buttons, and
`novert 1` (no vertical mouse movement). Menus use W/A/S/D too
(`key_menu_up/down/left/right` 17/31/30/32); a small patch keeps the arrow
keys working in menus as a fallback, while savegame names and y/n prompts
still take W/A/S/D as letters. Existing configs are never
overwritten; delete both files to get the defaults again. UZDoom already
defaults to WASD (`cl_defaultconfiguration 0`, `engine/defbinds.txt`).

## Chocolate Doom presentation path

Chocolate Doom draws 320x200 in software and presents it through SDL's
renderer. By default it renders that into an upscaled texture (up to the
screen size) and then scales again with linear filtering. That costs
an extra full-screen GPU pass: with the 2026-12-07 Mesa fixes about 23-24 fps
at 1080p vs about 49-56 with `-nosmoothscale` (see POWERVR.md, part 3). Beacon adds three per-run flags that
are never written to its cfg file: `-nosmoothscale` (one nearest-neighbour
copy, no intermediate texture), `-swrender` (SDL software renderer) and
`-novsync`. The Deskbar launchers pass `-nosmoothscale` when
`/dev/gpu/powervr_jh7110` exists and `-swrender` otherwise (softpipe only,
e.g. VF2 Lite); `BEACON_CHOCOLATE_ARGS` overrides this.

## Porting notes

See the "Games and SDL ports" section of [FINDINGS.md](FINDINGS.md).
