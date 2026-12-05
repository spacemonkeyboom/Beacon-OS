# Beacon Christmas wallpapers v1 (2026-12-04)

Five snowy Christmas street scenes with no people, for the Beacon 0.6 release.
All five are blue hour with warm lights and falling or fresh snow.
**Not part of 0.5.2:** nothing in the build files references them until the
patch below is applied.

| File | Scene |
|---|---|
| final/beacon-wallpaper-xmas-01.bmp | European canal: lit arched bridge with a Christmas tree, gabled houses, moored boats |
| final/beacon-wallpaper-xmas-02.bmp | Curved canal with stepped-gable brick houses strung with lights, reflections |
| final/beacon-wallpaper-xmas-03.bmp | Small-town square: big lit tree, gazebo, brick shopfronts, red-bow lamps (**proposed default**) |
| final/beacon-wallpaper-xmas-04.bmp | Alpine village square: painted chalets, stone fountain, lit tree, mountains |
| final/beacon-wallpaper-xmas-05.bmp | Residential street: Victorian porches with lights, wreaths, picket fences |

Format: 1792x1008, 24-bit BMP (BITMAPINFOHEADER, 54-byte header, 3780 px/m),
byte-for-byte the same layout and size (5,419,062 bytes) as
`../beacon-wallpaper-14.bmp`. No other metadata: each image is rebuilt from
pixels only. Checksums are in `final/SHA256SUMS`. Contact sheet:
`final/beacon-wallpaper-xmas-contact-sheet.png` (same as
`previews/contact-sheet.png`).

## Why 03 is the proposed default

* It is the most clearly "Christmas" picture: a big lit tree in the centre,
  wreaths, red bows and a gazebo, and it reads at a glance even when scaled down.
* It has a wide, calm starry sky across the top centre and right, where
  Deskbar sits. The left icon column falls on an even brick wall and the shop
  awning, and Tracker's text outline (on in the default) keeps labels
  readable there.
* It is bright and warm without being busy, unlike the dark, high-contrast
  canal scenes (01, 02).
* Runner-up: 04 (Alpine square). It has the calmest sky of all and needed
  no retouching, but it has fewer Christmas lights.

## How the default desktop wallpaper is set

There is exactly one place: `src/kits/tracker/BackgroundImage.cpp`,
`BackgroundImage::GetBackgroundImage()`. When Tracker opens the Desktop and
it has no `B_BACKGROUND_INFO` attribute yet (first boot / new user), Beacon
code writes a normal Backgrounds setting with these values:
the image path under `B_SYSTEM_DATA_DIRECTORY` (`/boot/system/data/artwork/...`),
all workspaces, mode `kScaledToFit`, text outline on. Because it is stored as a
normal setting, the Backgrounds preferences show it and can change it.
It does not change existing installs that already have a background.
No first-login script or Backgrounds-preferences default references a
wallpaper (checked with grep for `beacon-wallpaper` across `src`, `data`,
`build`, `docs`).

The patch changes that code to try `artwork/beacon-wallpaper-xmas-03.bmp`
first. If that file is missing, it falls back to
`artwork/beacon-wallpaper-6.bmp` (the 0.5 default), so a package without
the new files still gets a wallpaper.
To pick a different default later, edit the first entry of
`kDefaultWallpapers` (and the comment in `build/jam/packages/Haiku` + the
"0.6 default desktop" note in CREDITS.md).

## The 0.6 integration patch (not applied)

`beacon-0.6-xmas-wallpapers.patch` (unified diff, `a/` `b/` paths from the
tree root) touches:

1. `build/jam/packages/Haiku`: a `SEARCH on` block for the five files
   (`data/artwork/beacon`) and the five names added to the existing
   `AddFilesToPackage data artwork : beacon-wallpaper.bmp ...` list (same
   pattern as wallpapers 7..14). They install to
   `/boot/system/data/artwork/`.
2. `src/kits/tracker/BackgroundImage.cpp`: the new default, with the fallback
   described above.
3. `data/artwork/beacon/CREDITS.md`: five rows in the existing wallpaper table
   ("AI-generated with Grok (xAI), supplied by the Beacon maintainer; no real
   person depicted", 2026-12-04, 1792x1008, short description) plus a
   "Christmas wallpapers v1" section for the raw Grok files.

It was made against the working tree as of 2026-12-04 ~16:50, including
its uncommitted changes. Base checksums are in `patch-base.sha256`.
`git apply --check` passed then.

Apply it for 0.6 (after the 0.5.2 respin is built), from `~/beacon/haiku`:

```sh
cd ~/beacon/haiku
git apply --check data/artwork/beacon/christmas_v1/beacon-0.6-xmas-wallpapers.patch
git apply data/artwork/beacon/christmas_v1/beacon-0.6-xmas-wallpapers.patch
cp data/artwork/beacon/christmas_v1/final/beacon-wallpaper-xmas-0[1-5].bmp data/artwork/beacon/
```

The BMPs are not inside the patch (binary, 5.4 MB each), so the `cp` step is
required: jam's `SEARCH` looks in `data/artwork/beacon/`, the same
folder as the other wallpapers. Then rebuild the Haiku package/image as usual
(`jam -q @nightly-raw` or the board image target). Each wallpaper adds
~5.4 MB to the image before package compression (~27 MB for five). To check on
a fresh image: boot with a new user or a clean Desktop. Tracker should show
the town square, and Backgrounds should list
`/boot/system/data/artwork/beacon-wallpaper-xmas-03.bmp`.
To revert: `git apply -R` the patch and delete the five copied BMPs.

## Grok calls (3, no 402)

The method follows `../splash_v1/NOTES.md`. Each call ran through grok-bridge in a new,
empty scratch folder that held only the prompt (plus inputs for edits). After
each call I checked the changed files and the inputs' SHA-256 (unchanged), and
viewed every image at full size plus 2x, 4x and 8x zooms. Only then was it
copied here and logged in `~/beacon/netfarer/art/credit_log.txt`.
Grok's replies were screened and contained no hidden instructions.

1. `grok_raw/set_v1/`: one batched generation of all five (prompt.txt).
   Grok retried once after a network error from the image service, and on its
   own regenerated xmas2 because of a person on the quay.
   Review: 2, 4, 5 passed. **Rejected: xmas1** had two head-and-shoulders
   silhouettes in the lit windows of the left quay. **Rejected: xmas3**
   had dark person-like shapes in the shop windows.
2. `grok_raw/fix_v1/`: an edit of xmas1 + xmas3. xmas3's shop windows became
   clean shelves of gifts, but a red-and-white Santa-like shape (~8x15 px)
   was left in the red door glass. xmas1 **still had both silhouettes**
   (the whole-image edit ignored them).
3. `grok_raw/fix2_v1/`: an edit of two close-up crops (made by
   Claude from the fix_v1 images, enlarged 5x / 8x; see INPUTS.txt). Both
   came back clean. `src/make_wallpapers.py` scales them back down and pastes
   only the inner area over the old figures with a feathered (Gaussian) mask:
   xmas1 box (166,340)-(252,432), xmas3 box (206,446)-(250,519), in
   1280x720 coordinates. I checked the seams at 4x in the final BMPs: none
   visible.

Final review of all five: no people or figures (windows, quays, bridges,
porches, gazebo checked), no doubled objects, no warped geometry, no text (the
hanging sign boards in 01 and 03 are blank), no logos, no watermarks, no cars.

## Files

* `grok_raw/set_v1`, `grok_raw/fix_v1`, `grok_raw/fix2_v1`: raw Grok PNGs +
  `prompt.txt` + `SHA256SUMS` (+ `INPUTS.txt` for edits). Rejected originals
  are kept for the record.
* `src/make_wallpapers.py`: compositing, 16:9 crop (a no-op for 1280x720),
  1.4x Lanczos scale to 1792x1008, BMP writer, previews, contact sheet. Run:
  `python3 -I src/make_wallpapers.py`.
* `previews/`: 960x540 previews, 1280x720 composites of 01 and 03, contact
  sheet.
* `beacon-0.6-xmas-wallpapers.patch`, `patch-base.sha256`: see above.

## Licence

Artwork generated with Grok (xAI) image generation and editing from the
prompts stored next to each output, then processed by Claude. The processing
script is Beacon's own work, MIT. No real person, place name, brand or
logo is depicted. The canal and Alpine scenes are generic, not real
landmarks.
