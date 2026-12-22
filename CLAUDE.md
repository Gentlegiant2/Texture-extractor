# Texture Extractor

Android app (Kotlin, no extra libraries yet) that scans real surfaces into high resolution
textures with normal and height maps. Target phone: Galaxy S26 Ultra.

## Decisions
- All processing runs on the phone. No external lights or rigs.
- The user sweeps the phone over the surface with the flash on. The flash moves with the phone, so
  parallax gives large shapes and changing shading gives fine normals.
- Main lens (camera 0) at about 15 cm: 12.5 MP RAW, focal length about 2829 px, only 3-4 mm depth of field.
  Samsung gives apps no full resolution RAW. RAW runs at about 17 ms per frame.
- Move, pause, move. Refocus at every position (hand drift exceeds the depth of field). Exposure is locked at the
  first shot and only lowered if highlights clip. RAW is linear, so exposure and ISO are recorded per frame.
- Each position: 6 torch frames, sharpest 3 kept, plus one flash-off frame when room light matters.
- Any number of shots is allowed. The app recommends an amount and shows quality and coverage, never forces it.
- Reject blurry shots. Keep the RAW files so scans can be reprocessed, with an easy way to delete them.

## Roadmap
Camera check (done) -> guided capture (done) -> merge of the whole area (done) -> normals, height, smart crop, 3D viewer (0.6) -> seamless tiling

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
`merged.jpg`, `single.jpg` (one frame per spot, same size), `normal.png`, `height.r16` (16 bit) and `merge.json`. Tracked x/y are rough cm, right and up as seen on screen.

## How testing works
Push to `main` -> GitHub Actions (`.github/workflows/build.yml`) builds a signed APK and
publishes release `v0.<run number>` -> the owner updates it on their phone with Obtainium.

Push to a `check/*` branch first to compile without publishing.

## Rules
- The repo is public: never commit keys, passwords or the signing keystore.
- Signing uses the repo secrets KEYSTORE_BASE64 and KEYSTORE_PASSWORD (key alias `app`). Never replace the key,
  or installed copies can no longer update.
