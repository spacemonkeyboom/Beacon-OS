<!-- SPDX-License-Identifier: MIT -->
# Beacon games: source patches

Apply with `patch -p1` in the unpacked upstream source, after the HaikuPorts
patchset named in ../THIRD_PARTY.md where there is one. Each patch keeps the
licence of the program it changes.

* `libsdl2-2.32.10-haiku-pi-combined.patch`: haiku-pi SDL2 patches (gles,
  modes, event-thread, swap-interval, glview-core, gl-thread-context,
  window-placement, vulkan) on top of the HaikuPorts patchset, as one diff.
* `sdl12-compat-1.2.68-haiku.patch`: POSIX dlopen path on Haiku.
* `chocolate-doom-3.1.1-beacon-render-flags.patch`: `-swrender`,
  `-nosmoothscale`, `-novsync` per-run flags.
* `chocolate-doom-3.1.1-beacon-menu-arrows.patch`: arrow keys navigate menus
  as a fallback when the menu keys are rebound (Beacon: W/A/S/D).
* `eduke32-20200907-beacon-haiku-riscv64.patch`: no stdout redirect on Haiku;
  `-lFLAC` only with FLAC; `-lexecinfo -lnetwork`.
* `emilia-pinball-haiku.patch`: `base/Private.h` treats Haiku as POSIX. Also
  needed: `acinclude.m4` = SDL2's `sdl2.m4` plus
  `AC_DEFUN([AM_PATH_ALLEGRO],[AC_MSG_ERROR([Allegro is not supported])])`,
  a `README` file for automake, `CPPFLAGS=-DRZR_LIBSTATIC`, `-lltdl` removed
  from the Makefiles, `-lSDL2_image` in LIBS, and `EM_DATADIR "data"` in
  `pinconfig.h` after configure.
* `emilia-pinball-beacon-quit.patch`: window close, Deskbar Quit and
  `hey quit` (SDL_QUIT) end the game like the menu's exit (config and high
  scores saved); before, the event poll swallowed SDL_QUIT (emilia 101).
* `emilia-pinball-beacon-window-banner.patch`: centre the window after it
  gets its size (it is created at 0x0 and ended up lower right), and show the
  menu's web address without `https://` (35 characters did not fit the 33
  the font allows, so the first and last letters were clipped) (emilia 102).
* `openttd-14.1-haiku-ini.patch`: include fcntl.h/unistd.h on Haiku.
* `openttd-14.1-survey-default-no.patch`: `network.participate_survey`
  defaults to "no", so the first run does not ask and nothing is sent; it
  can still be enabled in Settings (openttd 102).
* `openttd-14.1-gl21-vao-check.patch`: the OpenGL driver demanded BOTH the
  ARB and the APPLE vertex-array-object extensions below GL 3.0; either is
  enough. Lets sdl-opengl run on Zink's GL 2.1 (openttd 14.1-101).
* `supertux-glm-headeronly-glmConfig.cmake`: pass its folder as `glm_DIR`.

Build scripts and launchers: ../scripts/ (environment in `env.sh`).
* JFTekWar (jftekwar 102), `patch -p1` in the jftekwar checkout with its
  submodules, in this order:
  `jftekwar-20260603-jfaudiolib-beacon-haiku-midi.patch` (JFAudioLib
  "Haiku MIDI" driver: BMidiSynth, own tick thread, -lmidi -lbe),
  `jftekwar-20260603-beacon-haiku-paths.patch` (data in data/tekwar,
  settings in ~/config/settings/JFTekWar),
  `jftekwar-20260603-beacon-klseek-sizeof.patch`,
  `jftekwar-20260603-beacon-menu-wasd.patch` (W/A/S/D in menus),
  `jftekwar-20260603-data-0001-shareware-mode.patch` (plays the 1995 demo
  data: level, sound order, guns, pickups, end screens),
  `jftekwar-20260603-data-0002-quit-and-savegame-fixes.patch` (quit on
  window close / SIGTERM, savegames created readable),
  `jftekwar-20260603-video-modes-fullscreen.patch` (Options > Video mode,
  Alt+Enter, 960x540 standard mode; touches three JFBuild files). Build with
  `CPPFLAGS=-fsigned-char WITHOUT_GTK=1` (script:
  `~/beacon/games/tekwar/port_v1/tools/build.sh`).
* Taradino (Rise of the Triad) 2026.11.29, git `f549423e`, in this order:
  `taradino-2026.11.29-beacon-haiku-paths.patch` (settings, saves and
  screenshots in ~/config/settings/ROTT; data from $ROTT_DATA_DIR and the
  user/system `data/rott` folders),
  `taradino-2026.11.29-beacon-defaults-wasd.patch` (W/A/S/D + mouse defaults,
  mouse look on, windowed start, W/A/S/D in menus),
  `taradino-2026.11.29-beacon-resolution-option.patch` (Ext User Options >
  HIGH RES (RESTART): 640x400 or 320x200, saved to config.rot),
  `taradino-2026.11.29-beacon-quit-saves.patch` (window close, Deskbar Quit and
  SIGTERM save the settings and exit 0; upstream did exit(42) without saving),
  `taradino-2026.11.29-beacon-mouse-capture.patch` (in a window the mouse is
  captured while a level is played, released in menus, pause and on focus
  loss; Ctrl+G switches it off/on; rott 101).
  Build with `-DCMAKE_C_FLAGS=-fsigned-char -DCMAKE_SKIP_RPATH=ON` (script:
  `~/beacon/games/rott/port_v1/tools/build.sh`).
* `sdl2_mixer-2.8.1-beacon-haiku-native-midi.patch` (sdl2_mixer 101): Haiku
  native MIDI rewritten (own sequencer thread, ticks converted with division
  and tempo, direct BMidiSynth calls, loops/pause/stop, no CC 120, synth
  deleted at unload); native MIDI is the default on Haiku (`music.c`).
* `libsdl2-2.32.10-beacon-relative-mouse-capture.patch` (libsdl2 103, on top
  of the haiku-pi patches and the warp-loop patch): relative mode falls back
  to the keyboard focus, centres and hides the pointer on capture, shows it on
  release; `HAIKU_WarpMouse`.
