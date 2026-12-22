# Texture Extractor

Android app (Kotlin, no extra libraries yet) that scans real surfaces into high resolution
textures with normal and height maps. Target phone: Galaxy S26 Ultra.

## Decisions
- All processing runs on the phone. No external lights or rigs.
- The user sweeps the phone over the surface with the flash on. The flash moves with the phone, so
  parallax gives large shapes and changing shading gives fine normals.
- Main lens (camera 0) at about 15 cm: 12.5 MP RAW, focal length about 2829 px, only 3-4 mm depth of field.
  Samsung gives apps no full resolution RAW. RAW runs at about 17 ms per frame.
- Close-up mode (`ScanMode.CLOSE`) uses the ultrawide (camera 2) at about 5 cm: about 1.7x finer detail, a third of the area.
  Experimental, because the phone may shade part of the picture that close. A scan never mixes modes.
- Move, pause, move. Refocus at every position (hand drift exceeds the depth of field). Exposure is locked at the
  first shot and only lowered if highlights clip. RAW is linear, so exposure and ISO are recorded per frame.
- Each position: 6 torch frames, sharpest 3 kept, plus one flash-off frame when room light matters.
- Any number of shots is allowed. The app recommends an amount and shows quality and coverage, never forces it.
- Reject blurry shots. Keep the RAW files so scans can be reprocessed, with an easy way to delete them.

## Roadmap
Camera check (done) -> guided capture (done) -> merge of the whole area (done) -> normals, height, smart crop, 3D viewer (done) -> roughness, close-up mode, lens correction (0.7) -> shine sweep capture and test data export (0.8) ->
roughness from the sweep, flat floors stay flat, no steps at shot edges, sharper color (0.9) -> seamless tiling

## Merge (app/src/main/cpp)
`merge.cpp` is plain C++ with no Android code, so it can be compiled and tested on a computer.
The shot with the most neighbours sets the viewpoint, and the canvas grows to cover everything the placed shots saw
(up to 6 frames of area and about 100 MP). Uncovered corners stay black.
Steps: match neighbouring shots pairwise -> settle all homographies together -> align each shot to the growing mosaic
with local flow on a 16 px grid at half resolution (its leftover shift is parallax, which the height step can use) ->
trust map against the median view -> separate flash falloff from surface color, one gain map per frame -> RAW pixels
from all frames gathered straight into the output -> sharpening.
Output is up to 2x per side from 6 positions, 1.5x from 2, 1x from one.
Color: if the DNG has no usable white point (0.3 scans store 1,1,1), white is computed for a 5000 K torch.
Raise `ENGINE` in MergeJob.kt when results improve, so old merges are redone on opening.
Tested on simulated scans: detail just past a single shot's pixel limit matched the truth 0.71 vs 0.39.

## Normals and height (measureRelief in merge.cpp)
Camera positions come from the homographies. Broad height comes from parallax (the local flow), fine slopes from how each
pixel's brightness changes with flash position, and `integrate` joins both into one height map. Normals are its gradient,
OpenGL style (green up). Maps are at half the RAW resolution. Under 3 positions relief is only guessed from brightness.
Simulated stone: fine relief matched the truth 0.97, at about 0.8 of true depth. Fabric weave near the pixel limit: 0.62.

## Lens correction (Bend in merge.cpp)
The phone's reported distortion is applied when mapping the canvas to RAW, but only if the shots then fit each other
better (`lensCorrected`). Without it, distortion passes for relief: broad height matched the truth 0.42 vs 0.87.

## Roughness (measureRoughness in merge.cpp)
Glare is strong when the phone is right above a spot, and matte light only follows the flash's falloff. Distance and angle
falloff are computed from the poses (they follow the surface, not the picture), the beam and lens falloff are a low order
polynomial fixed in the picture, and what remains is fitted with the GGX lobe the viewer uses. Coarse cells first, then
pixels. Spots no shot caught near the mirror angle borrow from similar looking cells (`roughness_measured` is the share
measured). Glare is then taken out of the shading and relief is solved again. The flash's position is found by the fit.
Simulated: true 0.80 / 0.70 / 0.50 / 0.35 / 0.30 read 0.75 / 0.66 / 0.54 / 0.41 / 0.37 in well covered areas. Very glossy
surfaces still hurt fine relief (0.97 matte, 0.89 satin, about 0.7 glossy). Metals are not handled: they read as glossy.

**On the first real scan (a flat painted concrete floor, 0.7) this failed:** roughness showed one blob per shot, height showed
false hills and steps at shot edges, normals were weak with noisy corners, and color looked soft with a few smeared
patches. The simulations are too clean, so tune on exported real scans.

## Shine sweep (Sweep.kt, sweepStep in ScanCamera.kt, shrink.h)
Optional, after at least 3 photos. While the phone moves, dark short RAW frames are taken every 0.45 brush widths, averaged
down (green 1020x765, red and blue 510x382) and stored as `255*sqrt(level)`, 255 = blown out. The merge does not use them yet.

## Test data export (ExportJob.kt)
Zip parts of at most about 24 MB in Download/Texture Extractor: the json files, `pNNN_lit1.jpg` and `pNNN_dark.jpg` (each 2x2 RAW
group is one pixel, same coding) and `sweep-NNNN.jpg` (NNNN is the line in sweep.jsonl). A RAW mosaic rebuilt from the photos
merges almost identically (fine relief 0.998), so real scans can be tested on a computer.

## Smart crop (findTexture in merge.cpp)
Finds clear borders on a 32 px grid (color, brightness, grain, height), takes the largest region as the texture, joins
similar regions (bricks), and returns the largest rectangle without anything else. It is a stored rectangle, so the
option switches instantly and applies to viewing, 3D and saving.

## 3D viewer
`Models.kt` builds the shapes and `assets/model.*` are the shaders, both testable off the phone (WebGL2 runs the shaders).
Repeats are mirrored in the shader to hide seams.

## Scan files
`<external files>/scans/<yyyyMMdd-HHmmss>/`: `scan.json` (lens data), `shots.jsonl` (one line per position),
`pNNN_litN.dng`, `pNNN_dark.dng`, `thumb.jpg`,
`merged.jpg`, `single.jpg` (one frame per spot, same size), `normal.png`, `roughness.png`, `height.r16` (16 bit) and `merge.json`,
`sweep.bin`, `sweep.jsonl`, `sweep.json` if swept. Tracked x/y are rough cm, right and up as seen on screen.

## How testing works
Push to `main` -> GitHub Actions (`.github/workflows/build.yml`) builds a signed APK and
publishes release `v0.<run number>` -> the owner updates it on their phone with Obtainium.

Push to a `check/*` branch first to compile without publishing.

## Rules
- The repo is public: never commit keys, passwords or the signing keystore.
- Signing uses the repo secrets KEYSTORE_BASE64 and KEYSTORE_PASSWORD (key alias `app`). Never replace the key,
  or installed copies can no longer update.
