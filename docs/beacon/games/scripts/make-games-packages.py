#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Beacon games: build the game/library hpkgs from the stage and build trees.
# Usage: make-games-packages.py <new tree dir> <out dir> [package names...]
# Every package gets its licence texts and Beacon's games THIRD_PARTY.md in
# documentation/packages/<name>/. Deskbar entries are relative symlinks in
# data/deskbar/menu/Games (a top-level Deskbar menu), so the packages also work from
# ~/config/packages.
import os, shutil, subprocess, sys, glob

H = os.path.expanduser('~')
G = H + '/beacon/games'
ST = G + '/stage'
SRC = G + '/src'
B = G + '/build'
LIC = G + '/notes/licenses'
LAUNCH = G + '/notes/launchers'
PKGTOOL = H + '/beacon/haiku/generated.riscv64/objects/linux/x86_64/release/tools/package/package'
TOOLS = H + '/beacon/haiku/generated.riscv64/objects/linux/x86_64/release/tools'
# Build-host tools store Haiku attributes through libroot_build's emulation
# (generated.riscv64/attributes); package create must run with the same lib.
TOOLENV = dict(os.environ, LD_LIBRARY_PATH=H + '/beacon/haiku/generated.riscv64/objects/linux/lib')
MIMEDB = H + '/beacon/haiku/generated.riscv64/objects/common/data/mime_db/mime_db'
# Placeholder icon until Grok makes the real ones: Haiku's Joystick icon (MIT).
ICON = H + '/beacon/haiku/data/artwork/icons/Prefs_Joystick'
STRIP = H + '/beacon/haiku/generated.riscv64/cross-tools-riscv64/bin/riscv64-unknown-haiku-strip'
THIRD = H + '/beacon/haiku/docs/beacon/games/THIRD_PARTY.md'
HAIKU_REQ = 'haiku >= r1~beta6_hrev60441'
PACKAGER = '"Beacon <https://github.com/spacemonkeyboom/Beacon-OS>"'
# Beacon 0.7: Games is its own top-level Deskbar menu (maintainer, 2026-12-07)
GAMES_MENU = 'data/deskbar/menu/Games'
SYSLIC = set(os.listdir(H + '/beacon/haiku/data/system/data/licenses'))
# Licences Haiku does not ship: their text goes into data/licenses/<name>.
LICFILE = {
    'SGI Free Software License B': 'GLU-SGI-FreeB-2.0.txt',
    'CC0': 'SDL2_mixer-minimp3-LICENSE.txt',
    'id Software Limited Use Software License (shareware)': 'doom-shareware-id-licence-debian-copyright.txt',
    'Duke Nukem 3D shareware licence (LICENSE.TXT)': '../../dl/duke3d_sw/x/LICENSE.TXT',
    'BUILD engine licence': 'eduke32-BUILDLIC.TXT',
    'CC BY-SA 3.0 (OpenSFX license.txt)': 'opensfx-1.0.3-license.txt',
}

def q(s):
    return '"' + s.replace('\\', '\\\\').replace('"', '\\"') + '"'

def lst(items):
    return '{ ' + ' '.join(q(i) for i in items) + ' }'

def libs(stage, pattern='*.so*'):
    """(src, dst) for the runtime libraries of a stage tree (links kept)."""
    out = []
    for f in sorted(glob.glob('%s/%s/boot/system/lib/%s' % (ST, stage, pattern))):
        out.append((f, 'lib/' + os.path.basename(f)))
    return out

def tree(srcdir, dst):
    out = []
    for root, dirs, files in os.walk(srcdir):
        for f in files:
            p = os.path.join(root, f)
            out.append((p, dst + '/' + os.path.relpath(p, srcdir)))
    return out

PKGS = {}
def pkg(name, **kw):
    kw['name'] = name
    PKGS[name] = kw

SDL_URL = 'https://www.libsdl.org/'
# ---- libraries -----------------------------------------------------------
pkg('glu', version='9.0.0-100', summary='Mesa GLU (OpenGL utility library), riscv64 build by Beacon',
    description='GLU 9.0.0 from Mesa with the HaikuPorts patch, linked against Beacon\'s libglvnd libGL.',
    copyrights=['1991-2000 Silicon Graphics, Inc.'], licenses=['SGI Free Software License B'],
    urls=['https://archive.mesa3d.org/glu/'],
    provides=['glu = 9.0.0', 'lib:libGLU = 1.3.1 compat >= 1'],
    requires=[HAIKU_REQ, 'lib:libGL >= 1', 'lib:libstdc++ >= 6'],
    files=libs('glu'), lic=['GLU-SGI-FreeB-2.0.txt'])
pkg('glew', version='2.2.0-100', summary='OpenGL Extension Wrangler library, riscv64 build by Beacon',
    description='GLEW 2.2.0 with the HaikuPorts patch.',
    copyrights=['2002-2008 Milan Ikits', '2002-2008 Marcelo E. Magallon', '2002 Lev Povalahev', '2007 The Khronos Group Inc.'],
    licenses=['BSD (3-clause)', 'MIT'], urls=['https://glew.sourceforge.net/'],
    provides=['glew = 2.2.0', 'lib:libGLEW = 2.2.0 compat >= 2.2'],
    requires=[HAIKU_REQ, 'lib:libGL >= 1'],
    files=libs('glew'), lic=['GLEW-LICENSE.txt'])
pkg('libsdl2', version='2.32.10-100', summary='Simple DirectMedia Layer 2 with OpenGL and Vulkan on Haiku (Beacon)',
    description='SDL 2.32.10 with the HaikuPorts patchset and the haiku-pi project\'s Haiku patches (Vulkan surfaces through Mesa\'s Haiku WSI, core/ES GL contexts, swap interval, per-thread GL contexts, event thread, mode list and window placement fixes). OpenGL through libglvnd (Zink on the JH7110 GPU, softpipe elsewhere).',
    copyrights=['1997-2025 Sam Lantinga'], licenses=['Zlib'], urls=[SDL_URL, 'https://github.com/haiku-pi/haiku-rpi'],
    provides=['libsdl2 = 2.32.10 compat >= 2.0', 'lib:libSDL2_2.0 = 0.3200.10 compat >= 0'],
    requires=[HAIKU_REQ, 'lib:libGL >= 1', 'lib:libiconv', 'lib:libstdc++ >= 6'],
    files=libs('sdl2_vk', 'libSDL2-2.0.so*'), lic=['SDL2-LICENSE.txt'])
pkg('sdl2_mixer', version='2.8.1-100', summary='SDL2_mixer audio mixer library (Beacon)',
    description='SDL_mixer 2.8.1: WAV, Ogg Vorbis (libvorbisfile), FLAC (dr_flac), MP3 (minimp3), MIDI (built-in Timidity and Haiku native MIDI). No FluidSynth, Opus, WavPack or MOD.',
    copyrights=['1997-2024 Sam Lantinga'], licenses=['Zlib', 'CC0', 'Artistic'], urls=[SDL_URL],
    provides=['sdl2_mixer = 2.8.1 compat >= 2.0', 'lib:libSDL2_mixer_2.0 = 0.800.1 compat >= 0'],
    requires=[HAIKU_REQ, 'lib:libSDL2_2.0', 'lib:libvorbisfile', 'lib:libvorbis', 'lib:libogg'],
    files=libs('sdl2_mixer', 'libSDL2_mixer-2.0.so*'),
    lic=['SDL2_mixer-LICENSE.txt', 'SDL2_mixer-minimp3-LICENSE.txt', 'SDL2_mixer-dr_flac-LICENSE.txt', 'SDL2_mixer-timidity-COPYING-Artistic.txt'])
pkg('sdl2_net', version='2.2.0-100', summary='SDL2_net networking library (Beacon)',
    description='SDL_net 2.2.0.', copyrights=['1997-2022 Sam Lantinga'], licenses=['Zlib'], urls=[SDL_URL],
    provides=['sdl2_net = 2.2.0 compat >= 2.0', 'lib:libSDL2_net_2.0 = 0.200.0 compat >= 0'],
    requires=[HAIKU_REQ, 'lib:libSDL2_2.0'],
    files=libs('sdl2_net', 'libSDL2_net-2.0.so*'), lic=['SDL2_net-LICENSE.txt'])
pkg('sdl2_image', version='2.8.12-100', summary='SDL2_image image loading library (Beacon)',
    description='SDL_image 2.8.12 with PNG, JPEG, WebP and the built-in formats (BMP, GIF, TGA, PCX, XPM, ...).',
    copyrights=['1997-2025 Sam Lantinga'], licenses=['Zlib'], urls=[SDL_URL],
    provides=['sdl2_image = 2.8.12 compat >= 2.0', 'lib:libSDL2_image_2.0 = 0.800.12 compat >= 0'],
    requires=[HAIKU_REQ, 'lib:libSDL2_2.0', 'lib:libpng16', 'lib:libjpeg', 'lib:libwebp'],
    files=libs('sdl2_image', 'libSDL2_image-2.0.so*'), lic=['SDL2_image-LICENSE.txt'])
pkg('sdl2_ttf', version='2.24.0-100', summary='SDL2_ttf TrueType font library (Beacon)',
    description='SDL_ttf 2.24.0 on the system FreeType (no HarfBuzz).',
    copyrights=['1997-2025 Sam Lantinga'], licenses=['Zlib'], urls=[SDL_URL],
    provides=['sdl2_ttf = 2.24.0 compat >= 2.0', 'lib:libSDL2_ttf_2.0 = 0.2400.0 compat >= 0'],
    requires=[HAIKU_REQ, 'lib:libSDL2_2.0', 'lib:libfreetype'],
    files=libs('sdl2_ttf', 'libSDL2_ttf-2.0.so*'), lic=['SDL2_ttf-LICENSE.txt'])
pkg('sdl12_compat', version='1.2.68-100', summary='SDL 1.2 API on top of SDL2 (Beacon)',
    description='sdl12-compat 1.2.68: runs SDL 1.2 programs on SDL2 (loads libSDL2-2.0.so.0 at run time).',
    copyrights=['1997-2025 Sam Lantinga'], licenses=['Zlib'], urls=['https://github.com/libsdl-org/sdl12-compat'],
    provides=['sdl12_compat = 1.2.68', 'lib:libSDL_1.2 = 1.2.68 compat >= 0'],
    requires=[HAIKU_REQ, 'lib:libSDL2_2.0'],
    files=libs('sdl12compat', 'libSDL-1.2.so*'), lic=['sdl12-compat-LICENSE.txt'])
pkg('openal', version='1.21.1-100', summary='OpenAL Soft 3D audio library with the Haiku backend (Beacon)',
    description='OpenAL Soft 1.21.1 with the HaikuPorts patchset (BSoundPlayer backend), HRTF data and AmbDec presets.',
    copyrights=['1999-2000 Loki Software', '2005-2021 OpenAL Soft team'], licenses=['GNU LGPL v2'],
    urls=['https://openal-soft.org/'],
    provides=['openal = 1.21.1', 'lib:libopenal = 1.21.1 compat >= 1'],
    requires=[HAIKU_REQ, 'lib:libstdc++ >= 6'],
    files=libs('openal') + tree(ST + '/openal/boot/system/data/openal', 'data/openal'),
    lic=['openal-soft-COPYING-LGPL-2.txt'])

# ---- Doom ----------------------------------------------------------------
DOOM_NOTE = ' DOOM is a trademark of id Software; this package is not affiliated with or endorsed by id Software.'
pkg('chocolate_doom', version='3.1.1-104', summary='Chocolate Doom: the classic Doom engine, software rendered (Beacon)',
    description='Chocolate Doom 3.1.1, a faithful Doom engine (HaikuPorts paths patch). Light: runs on boards without the GPU driver too. Deskbar: Games > "DOOM shareware episode (Chocolate Doom)", "Freedoom: Phase 1/2 (Chocolate Doom)". On first run the launcher sets modern controls (WASD to move, E to use, Shift to run, mouse to turn and fire, right click to use, wheel to change weapons (up = previous, down = next, as in UZDoom), W/A/S/D also in menus with the arrow keys still working, no vertical mouse movement); existing settings are never changed.' + DOOM_NOTE,
    copyrights=['1993-1996 Id Software, Inc.', '2005-2019 Simon Howard and the Chocolate Doom authors'],
    licenses=['GNU GPL v2'], urls=['https://www.chocolate-doom.org/'],
    provides=['chocolate_doom = 3.1.1', 'cmd:chocolate_doom = 3.1.1', 'engine:doom'],
    requires=[HAIKU_REQ, 'lib:libSDL2_2.0', 'lib:libSDL2_mixer_2.0', 'lib:libSDL2_net_2.0', 'lib:libpng16', 'lib:libsamplerate?'],
    files=[(B + '/chocolate/src/chocolate-doom', 'bin/chocolate-doom'),
           (LAUNCH + '/doom-launch.sh', 'apps/ChocolateDoom/doom-launch.sh'),
           (G + '/notes/chocolate-templates/default.cfg', 'apps/ChocolateDoom/beacon-defaults/default.cfg'),
           (G + '/notes/chocolate-templates/chocolate-doom.cfg', 'apps/ChocolateDoom/beacon-defaults/chocolate-doom.cfg')],
    links=[(GAMES_MENU + '/DOOM shareware episode (Chocolate Doom)', 'apps/ChocolateDoom/DOOM shareware episode'),
           (GAMES_MENU + '/Freedoom Phase 1 (Chocolate Doom)', 'apps/ChocolateDoom/Freedoom Phase 1'),
           (GAMES_MENU + '/Freedoom Phase 2 (Chocolate Doom)', 'apps/ChocolateDoom/Freedoom Phase 2')],
    scripts={'apps/ChocolateDoom/DOOM shareware episode': 'doom-launch.sh chocolate-doom doom1.wad',
             'apps/ChocolateDoom/Freedoom Phase 1': 'doom-launch.sh chocolate-doom freedoom1.wad',
             'apps/ChocolateDoom/Freedoom Phase 2': 'doom-launch.sh chocolate-doom freedoom2.wad'},
    strip=['bin/chocolate-doom'], lic=['chocolate-doom-COPYING.md'])
pkg('doom_shareware_data', version='1.9-100', arch='any',
    summary='DOOM shareware episode data (doom1.wad v1.9, id Software), unmodified',
    description='The shareware episode of DOOM (Knee-Deep in the Dead), doom1.wad v1.9 exactly as released by id Software in 1995 (sha256 1d7d43be...c771), with the release\'s text files and id Software\'s licence. Freely distributable free of charge (John Carmack, 1999). Needs a Doom engine.' + DOOM_NOTE,
    copyrights=['1993-1995 id Software, Inc.'], licenses=['id Software Limited Use Software License (shareware)'],
    urls=['https://archive.org/details/DoomsharewareEpisode'],
    provides=['doom_shareware_data = 1.9'], requires=[],
    files=[(G + '/data_src/doom_sw/DOOM1.WAD', 'data/doomdata/doom1.wad')] +
          [(G + '/data_src/doom_sw/' + f, 'documentation/packages/doom_shareware_data/' + f)
           for f in ['README.TXT', 'HELPME.TXT', 'ORDER.FRM', 'file_id.diz']],
    lic=['doom-shareware-id-licence-debian-copyright.txt'])
pkg('freedoom', version='0.13.0-100', arch='any', summary='Freedoom: Phase 1 and Phase 2, free Doom-compatible game data',
    description='Freedoom 0.13.0: complete free game data (levels, graphics, sounds, music) for Doom engines. freedoom1.wad (Phase 1) and freedoom2.wad (Phase 2).',
    copyrights=['2001-2024 The Freedoom contributors'], licenses=['BSD (3-clause)'], urls=['https://freedoom.github.io/'],
    provides=['freedoom = 0.13.0'], requires=[],
    files=[(G + '/data_src/freedoom/freedoom-0.13.0/freedoom1.wad', 'data/doomdata/freedoom1.wad'),
           (G + '/data_src/freedoom/freedoom-0.13.0/freedoom2.wad', 'data/doomdata/freedoom2.wad')] +
          [(G + '/data_src/freedoom/freedoom-0.13.0/' + f, 'documentation/packages/freedoom/' + f)
           for f in ['CREDITS.txt', 'CREDITS-MUSIC.txt', 'README.html', 'freedoom-manual-en.pdf']],
    lic=['freedoom-COPYING.txt'])

# ---- Duke Nukem 3D -------------------------------------------------------
pkg('eduke32', version='20200907-100', summary='EDuke32: Duke Nukem 3D engine with the Polymost OpenGL renderer (Beacon)',
    description='EDuke32 20200907 (r9257) with the HaikuPorts patch; Polymost OpenGL renderer (Zink on the JH7110 GPU). Deskbar: Games > "Duke Nukem 3D shareware episode (EDuke32)" with the duke3d_shareware_data package. Duke Nukem is a trademark of Gearbox Software; not affiliated with or endorsed by Gearbox or 3D Realms.',
    copyrights=['1993-1997 Ken Silverman', '1996 3D Realms Entertainment', '2006-2020 EDuke32 team (Richard Gobeille and contributors)'],
    licenses=['GNU GPL v2', 'BUILD engine licence'], urls=['https://www.eduke32.com/'],
    provides=['eduke32 = 20200907', 'cmd:eduke32 = 20200907'],
    requires=[HAIKU_REQ, 'lib:libSDL2_2.0', 'lib:libvorbisfile', 'lib:libvorbis', 'lib:libogg', 'lib:libexecinfo', 'lib:libGL >= 1', 'lib:libstdc++ >= 6'],
    files=[(SRC + '/eduke32_20200907-9257-93f62bbad/eduke32', 'bin/eduke32'),
           (LAUNCH + '/duke3d-shareware.sh', 'apps/EDuke32/Duke Nukem 3D shareware episode')],
    links=[(GAMES_MENU + '/Duke Nukem 3D shareware episode (EDuke32)', 'apps/EDuke32/Duke Nukem 3D shareware episode')],
    strip=['bin/eduke32'], lic=['eduke32-gpl-2.0.txt', 'eduke32-BUILDLIC.TXT'])
pkg('duke3d_shareware_data', version='1.3d-100', arch='any',
    summary='Duke Nukem 3D shareware episode v1.3D (3D Realms), original release archive unmodified',
    description='3dduke13.zip exactly as released by 3D Realms (sha256 c67efd17...3d0e: LICENSE.TXT, INSTALL.EXE, DN3DSW13.SHR, FILE_ID.DIZ; all game files as released, inside DN3DSW13.SHR). The EDuke32 launcher unpacks it into the user\'s data folder on first start. Distribution terms: LICENSE.TXT (also in the documentation folder). Duke Nukem is a trademark of Gearbox Software; not affiliated with or endorsed by Gearbox or 3D Realms.',
    copyrights=['1996 3D Realms Entertainment, a division of Apogee Software, Ltd.'],
    licenses=['Duke Nukem 3D shareware licence (LICENSE.TXT)'], urls=['https://archive.org/details/3dduke13'],
    provides=['duke3d_shareware_data = 1.3d'], requires=[],
    files=[(G + '/dl/duke3d_sw/3dduke13.zip', 'data/duke3d_shareware/3dduke13.zip'),
           (G + '/dl/duke3d_sw/x/LICENSE.TXT', 'documentation/packages/duke3d_shareware_data/LICENSE.TXT')],
    lic=[])

# ---- Emilia Pinball ------------------------------------------------------
pkg('emilia_pinball', version='0.3.20241114-103', summary='Emilia Pinball: OpenGL pinball with two tables (Beacon)',
    description='Emilia Pinball (adoptware fork, git 7f6887d8 of 2024-11-14), SDL2 + OpenGL, tables "Tux" and "Professor". Beacon patch: Deskbar Quit / window close / hey quit end the game cleanly (config and high scores saved); the window opens centred; the menu shows the web address without https:// so it is not clipped. Deskbar: Games > "Emilia Pinball".',
    copyrights=['2000-2003 Henrik Enqvist', '2003-2024 Philippe Coval and contributors'], licenses=['GNU GPL v2'],
    urls=['https://github.com/adoptware/pinball', 'https://pinball.sourceforge.net/'],
    provides=['emilia_pinball = 0.3.20241114', 'app:emilia_pinball'],
    requires=[HAIKU_REQ, 'lib:libSDL2_2.0', 'lib:libSDL2_mixer_2.0', 'lib:libSDL2_image_2.0', 'lib:libGL >= 1', 'lib:libstdc++ >= 6'],
    files=[(B + '/emilia/src/pinball', 'apps/EmiliaPinball/EmiliaPinball')] + tree(ST + '/emilia/boot/system/data/pinball', 'apps/EmiliaPinball/data'),
    links=[(GAMES_MENU + '/Emilia Pinball', 'apps/EmiliaPinball/EmiliaPinball')],
    strip=['apps/EmiliaPinball/EmiliaPinball'], lic=['emilia-pinball-COPYING'])

UZ = SRC + '/UZDoom-584dd1d1ae300597e8462d3edb10a6b007d45683'
UZST = ST + '/uzdoom/boot/system'
UZARGS = '+snd_mididevice -3 +queryiwad 0'
pkg('uzdoom', version='4.14.4~git584dd1d1-101', summary='UZDoom: modern Doom engine with Vulkan and OpenGL renderers (Beacon)',
    description='UZDoom (GZDoom successor, git 584dd1d1) with the HaikuPorts patchset. Hardware renderers: Vulkan (PowerVR through Mesa\'s Haiku WSI via SDL2) and OpenGL (Zink). Music through ZMusic (OPL by default). Deskbar: Games > "DOOM shareware episode (UZDoom)", "Freedoom Phase 1/2 (UZDoom)". Some bundled assets (brightmaps, game support, widescreen graphics) may not be sold; see documentation.' + DOOM_NOTE,
    copyrights=['1993-1996 id Software', '1998-2025 ZDoom + GZDoom teams and contributors', '2025 The UZDoom Team'],
    licenses=['GNU GPL v3', 'GNU LGPL v3', 'BSD (3-clause)'], urls=['https://github.com/UZDoom/UZDoom'],
    provides=['uzdoom = 4.14.4~git584dd1d1', 'app:UZDoom', 'engine:doom'],
    requires=[HAIKU_REQ, 'lib:libSDL2_2.0', 'lib:libzmusic', 'lib:libvpx', 'lib:libbz2', 'lib:libexecinfo', 'lib:libGL >= 1', 'lib:libvulkan >= 1', 'lib:libstdc++ >= 6'],
    files=[(B + '/uzdoom/uzdoom', 'apps/UZDoom/UZDoom'), (LAUNCH + '/doom-launch.sh', 'apps/UZDoom/doom-launch.sh')] +
          [(UZST + '/data/games/uzdoom/' + f, 'apps/UZDoom/' + f) for f in
           ['uzdoom.pk3', 'brightmaps.pk3', 'lights.pk3', 'game_support.pk3', 'game_widescreen_gfx.pk3']] +
          [(UZ + '/soundfont/uzdoom.sf2', 'apps/UZDoom/soundfonts/uzdoom.sf2')] +
          [(UZ + '/fm_banks/' + f, 'apps/UZDoom/fm_banks/' + f) for f in os.listdir(UZ + '/fm_banks')] +
          [(UZ + '/docs/licenses/' + f, 'documentation/packages/uzdoom/licenses/' + f) for f in os.listdir(UZ + '/docs/licenses')] +
          [(UZ + '/' + f + '/static/license.md', 'documentation/packages/uzdoom/licenses/' + f + '-license.md') for f in ['wadsrc_bm', 'wadsrc_extra', 'wadsrc_widepix']] +
          [(UZ + '/branding/BRANDING-LICENSE.md', 'documentation/packages/uzdoom/licenses/BRANDING-LICENSE.md'),
           (UZ + '/LICENSE', 'documentation/packages/uzdoom/LICENSE')],
    links=[(GAMES_MENU + '/DOOM shareware episode (UZDoom)', 'apps/UZDoom/DOOM shareware episode'),
           (GAMES_MENU + '/Freedoom Phase 1 (UZDoom)', 'apps/UZDoom/Freedoom Phase 1'),
           (GAMES_MENU + '/Freedoom Phase 2 (UZDoom)', 'apps/UZDoom/Freedoom Phase 2')],
    scripts={'apps/UZDoom/DOOM shareware episode': 'doom-launch.sh @HERE@/UZDoom doom1.wad ' + UZARGS,
             'apps/UZDoom/Freedoom Phase 1': 'doom-launch.sh @HERE@/UZDoom freedoom1.wad ' + UZARGS,
             'apps/UZDoom/Freedoom Phase 2': 'doom-launch.sh @HERE@/UZDoom freedoom2.wad ' + UZARGS},
    strip=['apps/UZDoom/UZDoom'], lic=[])

TTD = ST + '/openttd/boot/system'
TD = G + '/data_src/openttd'
TTDDATA = G + '/stage/openttd-data'  # lang, ai, game, scripts, media, baseset (from the OpenTTD build)
pkg('openttd', version='14.1-103', summary='OpenTTD: transport business simulation (SDL2 + OpenGL) (Beacon)',
    description='OpenTTD 14.1, an open source simulation game based on Transport Tycoon Deluxe; SDL2 video driver with OpenGL (sdl-opengl; Beacon patch: runs on OpenGL 2.1 with GL_ARB_vertex_array_object, as Zink offers on the PowerVR GPU; the automated survey defaults to "no" and is never asked about; it can still be enabled in Settings). Needs the openttd_gfx/sfx/msx base sets. Deskbar: Games > "OpenTTD".',
    copyrights=['2004-2024 The OpenTTD team'], licenses=['GNU GPL v2'], urls=['https://www.openttd.org/'],
    provides=['openttd = 14.1', 'app:OpenTTD'],
    requires=[HAIKU_REQ, 'openttd_gfx', 'lib:libSDL2_2.0', 'lib:libpng16', 'lib:libfreetype', 'lib:liblzma', 'lib:liblzo2',
              'lib:libz', 'lib:libicuuc', 'lib:libicui18n', 'lib:libcurl', 'lib:libGL >= 1', 'lib:libstdc++ >= 6'],
    files=[(B + '/openttd/openttd', 'apps/OpenTTD/OpenTTD')] + (tree(TTDDATA, 'apps/OpenTTD') if os.path.isdir(TTDDATA) else []),
    links=[(GAMES_MENU + '/OpenTTD', 'apps/OpenTTD/OpenTTD')],
    strip=['apps/OpenTTD/OpenTTD'], lic=['openttd-COPYING.md'])
for nm, ver, tarn, lname, desc in [
        ('openttd_gfx', '7.1', 'opengfx-7.1', ['GNU GPL v2'], 'OpenGFX 7.1: free base graphics set for OpenTTD.'),
        ('openttd_sfx', '1.0.3', 'opensfx-1.0.3', ['CC BY-SA 3.0 (OpenSFX license.txt)'], 'OpenSFX 1.0.3: free base sound set for OpenTTD.'),
        ('openttd_msx', '0.4.2', 'openmsx-0.4.2', ['GNU GPL v2'], 'OpenMSX 0.4.2: free base music set for OpenTTD (MIDI).')]:
    pkg(nm, version=ver + '-100', arch='any', summary=desc.split(':')[0] + ' for OpenTTD', description=desc + ' Original release tar, unmodified.',
        copyrights=['The OpenTTD content authors (see readme)'], licenses=lname, urls=['https://www.openttd.org/'],
        provides=[nm + ' = ' + ver], requires=[],
        files=[(TD + '/' + tarn + '.tar', 'apps/OpenTTD/baseset/' + tarn + '.tar')], lic=[tarn + '-license.txt'])
# OpenTTD never reads music sets from .tar files (BaseSet<MusicSet, ..., false>),
# so OpenMSX ships extracted. MIDI plays through the Midi Kit's built-in
# fluidsynth, which needs a soundfont in data/synth: HaikuPorts timgmsoundfont.
PKGS['openttd_msx'].update(version='0.4.2-101', requires=['timgmsoundfont'],
    description='OpenMSX 0.4.2: free base music set for OpenTTD (MIDI). Original release files, unmodified, extracted (OpenTTD does not read music from .tar). Played through the Midi Kit soft synth with the timgmsoundfont soundfont.',
    files=tree(TD + '/openmsx-0.4.2-x/openmsx-0.4.2', 'apps/OpenTTD/baseset/openmsx-0.4.2'))

STX = SRC + '/SuperTux-v0.7.0-Source'
pkg('supertux', version='0.7.0-102', summary='SuperTux: classic 2D jump\'n run with Tux (OpenGL) (Beacon)',
    description='SuperTux 0.7.0 with the HaikuPorts patch; OpenGL renderer through GLEW (Zink on the PowerVR GPU), SDL2 + OpenAL sound. Deskbar: Games > "SuperTux".',
    copyrights=['2003-2025 SuperTux Devel Team and contributors'], licenses=['GNU GPL v3', 'MIT'],
    urls=['https://www.supertux.org/'], provides=['supertux = 0.7.0', 'app:SuperTux'],
    requires=[HAIKU_REQ, 'lib:libSDL2_2.0', 'lib:libSDL2_image_2.0', 'lib:libSDL2_ttf_2.0', 'lib:libopenal', 'lib:libGLEW',
              'lib:libphysfs', 'lib:libvorbisfile', 'lib:libogg', 'lib:libpng16', 'lib:libfreetype', 'lib:libcurl', 'lib:libz', 'lib:libGL >= 1', 'lib:libstdc++ >= 6'],
    files=[(B + '/supertux/supertux2', 'apps/SuperTux/SuperTux'), (LAUNCH + '/supertux-launch.sh', 'apps/SuperTux/SuperTux launcher')] + tree(ST + '/supertux/boot/system/apps/SuperTux/share/games/supertux2', 'apps/SuperTux/data'),
    links=[(GAMES_MENU + '/SuperTux', 'apps/SuperTux/SuperTux launcher')],
    strip=['apps/SuperTux/SuperTux'], lic=['supertux-LICENSE.txt', 'supertux-ACKNOWLEDGEMENTS.txt', 'supertux-AUTHORS', 'fmt-LICENSE'])

def set_attributes(name, p, t):
    """Give the package what Haiku expects: app resources (signature, flags,
    version, icon) on each game executable, turned into BEOS:* attributes by
    mimeset, file types on every file, and an icon on each Deskbar target."""
    icon_hex = open(ICON, 'rb').read().hex().upper()
    camel = ''.join(x.capitalize() for x in name.split('_'))
    ver = p['version'].split('-')[0]
    nums = [int(x) for x in __import__('re').findall(r'\d+', ver)[:3]] + [0, 0, 0]
    for rel in p.get('strip', []):
        exe = os.path.join(t, rel)
        base = os.path.basename(rel)
        sig = 'application/x-vnd.Beacon-' + camel
        work = os.path.join(t, '..', '.rsrc-' + name + '-' + base)
        os.makedirs(work, exist_ok=True)
        rdef = os.path.join(work, 'app.rdef')
        lines = ['resource app_signature "%s";' % sig,
                 'resource app_flags B_MULTIPLE_LAUNCH;',
                 'resource app_version {',
                 '\tmajor = %d, middle = %d, minor = %d, variety = 5, internal = 0,' % (min(nums[0], 4294967295), min(nums[1], 15), min(nums[2], 15)),
                 '\tshort_info = "%s",' % p['summary'].split(':')[0],
                 '\tlong_info = "%s (Beacon package)"' % p['summary'].split(':')[0],
                 '};', 'resource vector_icon {']
        lines += ['\t$"%s"' % icon_hex[i:i + 64] for i in range(0, len(icon_hex), 64)]
        lines += ['};']
        open(rdef, 'w').write('\n'.join(lines) + '\n')
        rsrc = os.path.join(work, 'app.rsrc')
        subprocess.run([TOOLS + '/rc/rc', '-o', rsrc, rdef], check=True, env=TOOLENV)
        subprocess.run([TOOLS + '/xres', '-o', exe, rsrc], check=True, env=TOOLENV)
    # file types for everything (apps get BEOS:APP_SIG etc. from resources)
    subprocess.run([TOOLS + '/mimeset', '-f', '--mimedb', MIMEDB, t], check=True, env=TOOLENV)
    # an icon on each Deskbar target that is not an app executable (scripts)
    for link, target in p.get('links', []):
        tp = os.path.join(t, target)
        if os.path.isfile(tp) and target not in p.get('strip', []):
            subprocess.run([TOOLS + '/addattr/addattr', '-f', ICON, '-c', 'VICN', 'BEOS:ICON', tp], check=True, env=TOOLENV)

def build(name, T, O):
    p = PKGS[name]
    t = os.path.join(T, name)
    os.makedirs(t)
    for src, dst in p.get('files', []):
        d = os.path.join(t, dst)
        os.makedirs(os.path.dirname(d), exist_ok=True)
        if os.path.islink(src):
            os.symlink(os.readlink(src), d)
        else:
            shutil.copy2(src, d)
    for dst, body in p.get('scripts', {}).items():
        d = os.path.join(t, dst)
        os.makedirs(os.path.dirname(d), exist_ok=True)
        launcher = body.split()[0]
        with open(d, 'w') as f:
            f.write('#!/bin/sh\n# SPDX-License-Identifier: MIT\n# Beacon games launcher\n'
                    'here=$(dirname "$(readlink -f "$0")")\nexec "$here/%s" %s "$@"\n' % (launcher, ' '.join(body.split()[1:]).replace('@HERE@', '"$here"')))
        os.chmod(d, 0o755)
    for link, target in p.get('links', []):
        d = os.path.join(t, link)
        os.makedirs(os.path.dirname(d), exist_ok=True)
        os.symlink(os.path.relpath(target, os.path.dirname(link)), d)
    libdir = os.path.join(t, 'lib')
    if os.path.isdir(libdir):
        for f in os.listdir(libdir):
            fp = os.path.join(libdir, f)
            if os.path.isfile(fp) and not os.path.islink(fp) and open(fp, 'rb').read(4) == b'\x7fELF':
                subprocess.run([STRIP, '--strip-unneeded', fp], check=True)
    for s in p.get('strip', []):
        subprocess.run([STRIP, os.path.join(t, s)], check=True)
    set_attributes(name, p, t)
    docdir = os.path.join(t, 'documentation/packages', name)
    os.makedirs(docdir, exist_ok=True)
    for l in p.get('lic', []):
        shutil.copy2(os.path.join(LIC, l), docdir)
    shutil.copy2(THIRD, os.path.join(docdir, 'THIRD_PARTY.md'))
    for l in p['licenses']:
        if l not in SYSLIC:
            ld = os.path.join(t, 'data/licenses')
            os.makedirs(ld, exist_ok=True)
            shutil.copy2(os.path.join(LIC, LICFILE[l]), os.path.join(ld, l))
    arch = p.get('arch', 'riscv64')
    reqs = [r for r in p.get('requires', []) if not r.endswith('?')]
    info = ['name\t\t\t%s' % name, 'version\t\t\t%s' % p['version'], 'architecture\t%s' % arch,
            'summary\t\t\t%s' % q(p['summary']), 'description\t\t%s' % q(p['description']),
            'packager\t\t%s' % PACKAGER, 'vendor\t\t\t"Beacon"',
            'copyrights\t\t%s' % lst(p['copyrights']), 'licenses\t\t%s' % lst(p['licenses']),
            'urls\t\t\t%s' % lst(p['urls'] + ['https://github.com/spacemonkeyboom/Beacon-OS']),
            'provides {'] + ['\t' + x for x in p['provides']] + ['}']
    if reqs:
        info += ['requires {'] + ['\t' + x for x in reqs] + ['}']
    with open(os.path.join(t, '.PackageInfo'), 'w') as f:
        f.write('\n'.join(info) + '\n')
    shutil.copy2(os.path.join(t, '.PackageInfo'), os.path.join(G, 'notes/pkginfo', name + '.PackageInfo'))
    out = os.path.join(O, '%s-%s-%s.hpkg' % (name, p['version'], arch))
    subprocess.run([PKGTOOL, 'create', '-C', t, out], check=True, env=TOOLENV)
    print('built', out)

if __name__ == '__main__':
    T, O = sys.argv[1], sys.argv[2]
    names = sys.argv[3:] or list(PKGS)
    if os.path.exists(T):
        sys.exit('tree dir must be new: ' + T)
    os.makedirs(T); os.makedirs(O, exist_ok=True)
    os.makedirs(os.path.join(G, 'notes/pkginfo'), exist_ok=True)
    for n in names:
        build(n, T, O)
