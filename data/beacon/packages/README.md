<!-- SPDX-License-Identifier: MIT -->
# Extra HaikuPorts packages for Beacon images

Binary packages from the official HaikuPorts riscv64 repository
(https://eu.hpkg.haiku-os.org/haikuports/master/riscv64/current), unmodified.
They are not in Haiku's riscv64 *build-packages* set, so the image build cannot
fetch them; `libmidi` (Media preferences, MidiPlayer) needs `libvorbisfile`.

| File | SHA-256 (matches the repository index) | Licence |
|---|---|---|
| libogg-1.3.6-2-riscv64.hpkg | ae39fb57547126d39af1823a305cbd739ecf8f1410ac14037fde811fabc26ae3 | BSD-3-Clause (Xiph.Org Foundation) |
| libvorbis-1.3.7-1-riscv64.hpkg | 3208ed14f0e0e36fc41ec854547f07bb94962c39ed487edda758d72130773a71 | BSD-3-Clause (Xiph.Org Foundation) |
| dav1d-1.5.4-2-riscv64.hpkg | 9cc74b538e06d73811684ce272a45494b7b2afb08576ed4d8b857d0cb171820d | BSD-2-Clause (VideoLAN and dav1d authors); AV1 for Beacon's FFmpeg, only with BEACON_FFMPEG_HPKG_DIR |
| qoitranslator-1.0.0-1-riscv64.hpkg | 05a9a9a54ac793453cc6de6859a1ff21f156d10cca76a3a0d4a522d153961c55 | BSD-2-Clause (https://github.com/dospuntos/QOITranslator) |

The packages declare "BSD (3-clause)" with the Xiph.Org copyright; the licence
text ships in every image as `/system/data/licenses/BSD (3-clause)`. Sources:
https://downloads.xiph.org/releases/ogg/ and https://downloads.xiph.org/releases/vorbis/

## Rebuilt by Beacon

| File | SHA-256 | Licence |
|---|---|---|
| wpa_supplicant-2.10.haiku.3-5-riscv64.hpkg | 3d4f001b04c77dcb3537c587bdcbc7d8c82cf3eb9cf4dbaf44f9844be30ed6c4 | BSD (2-clause) or GPL v2, as the original |
| wpa_supplicant-e952d309-source.tar.gz | ad0a8a99e086236085af021330c4d3802befa8ddf466fa81a874da9abe8fd622 | its source (github.com/haiku/wpa_supplicant e952d309dfd57cf04cb9b461bd7f62d0537eaa3f, the commit HaikuPorts 2.10.haiku.3-3 is built from) |
| wpa_supplicant-beacon-persist_v2.patch | 7eb6b658c326a7a73b2c9ac50be11505344ebcddb418876dba73aae78fe30a9e | Beacon's changes (same licence) |

HaikuPorts wpa_supplicant 2.10.haiku.3 rebuilt from that source with its
committed `.config` and two changes:
1. In the password dialog "Store this configuration" starts ticked (the
   user's choice is kept when the dialog comes back after an error).
2. A network joined through `IEEE80211_IOC_HAIKU_JOIN` (all OpenBSD wlan
   drivers, e.g. broadcomfullmac) is also added to net_server's stored
   networks (`BNetworkRoster::AddPersistentNetwork()`). At e952d309 that path
   returned after saving the password to the keystore, so
   `wireless_networks` was never written. The later upstream fork has the same
   change (github.com/haiku/wpa_supplicant, present at 025a7eb).

On riscv64 it **replaces** the HaikuPorts package in the image
(`BeaconAddWpaSupplicant` in `build/jam/DefaultBuildProfiles`; both have the
package name `wpa_supplicant`). Built with the riscv64 cross compiler against
`~/beacon/qt5/sysroot`; build tree `~/beacon/local-build/wpa-persist_v3`.

**Packing pitfall:** a package packed on Linux from a plainly extracted tree
has no Haiku file attributes (BEOS:APP_SIG, BEOS:TYPE, the MIME entry's icons
and preferred app), and on the board the Deskbar then says "Application could
not be found" for wpa_supplicant. 3-4 had that problem at first. To keep them,
extract the HaikuPorts package with the build-host `package` tool (its
libroot_build stores attributes in the build's attribute emulation folder,
keyed by inode), overwrite the files **in place** (`cat new > old`, same
inode), then `package create`; check with `package list -a` against the
original. See docs/beacon/FINDINGS.md, "not joined again after a restart".
