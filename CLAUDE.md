# Texture Extractor

Android app (Kotlin; one extra library, only for the AI normals) that scans real surfaces into high resolution
textures with normal and height maps. Target phone: Galaxy S26 Ultra.

## Decisions
- All processing runs on the phone. No external lights or rigs.
- The user sweeps the phone over the surface with the flash on. The flash moves with the phone, so
  parallax gives large shapes and changing shading gives fine normals.
- Main lens (camera 0) at about 15 cm: 12.5 MP RAW, focal length about 2829 px, only 3-4 mm depth of field.
  Samsung gives apps no full resolution RAW. RAW runs at about 17 ms per frame.
- The two modes are shown as Normal and Macro. In Normal no automatic shot is taken until the user holds the phone where
  they want it and taps Set height (12 cm to 2 m, read from focus). `ScanSetup` scales spacing, coverage map and advice with it,
  and `scan.json` keeps it as `height_cm`.
- Macro (`ScanMode.CLOSE`) uses the ultrawide (camera 2) at about 5 cm: about 1.7x finer detail, a third of the area.
  Experimental, because the phone may shade part of the picture that close. A scan never mixes modes.
- Move, pause, move. Refocus at every position (hand drift exceeds the depth of field). Exposure is locked at the
  first shot and only lowered if highlights clip. RAW is linear, so exposure and ISO are recorded per frame.
- Each position: 6 torch frames, sharpest 3 kept, plus one flash-off frame when room light matters.
- Any number of shots is allowed. The app recommends an amount and shows quality and coverage, never forces it.
- Reject blurry shots. Keep the RAW files so scans can be reprocessed, with an easy way to delete them.

## Roadmap
Camera check (done) -> guided capture (done) -> merge of the whole area (done) -> normals, height, smart crop, 3D viewer (done) -> roughness, close-up mode, lens correction (0.7) -> shine sweep capture and test data export (0.8) ->
roughness and relief from the sweep, room light and glare removed, flat stays flat, sharper color (0.9) -> purple glare fix,
video-style sweep, photographed surroundings in 3D, seamless tiling (0.10) -> new look and Layers icon, manual crop,
repeat slider, rotate and blur the surroundings (0.11, works on the phone) -> 3D menu that swipes away,
seamless switch in the 3D view (0.12) -> chosen scan height, Normal and Macro names (0.14) -> color settings in the 3D view (0.15) ->
level guide, far scans in a lit room (0.16) -> New method and AI normals switches (0.17) ->
shape from the shots' angles in a lit room, AI normals build on it, sturdier tracking ->
roughness from look-alike spots, Grain detail switch, scans from up to 2 m ->
Export material: Blender, Maya, Unity, glTF, MaterialX -> Flash on/off switch, less light on glossy surfaces ->
the sweep no longer flattens relief it cannot judge (paintings) ->
new seamless tiling (bigger tile from many patches), smoothing slider, rotate on the crop screen, twist in the 3D view

## Level guide (Level.kt, LevelView.kt)
A spirit level over the preview, from the game rotation vector. The way to hold the phone is taken at Set height (Macro:
first shot) and made exactly level or upright when within 15 degrees. Tilted more than 15 degrees, no shot is taken by
itself. `shots.jsonl` keeps `tilt_deg` and `twist_deg`. `Level` is plain Kotlin and testable off the phone.

## Room light and height
The flash weakens with the square of the height, the room light does not. A real scan at 40 cm in a lit room had 80-90% of
its light from the room: shine came out as blobs and relief as streaks. Since 0.16:
- Above 20 cm the torch is set to its strongest level, if the phone offers levels (`torch_level`, `torch_max` in scan.json).
- Sweep frames were four times darker than photos. Higher up they get up to the same light, and up to 2.7 ms.
- The app warns while scanning when a flash-off frame is over 0.55 as bright as a lit one.
- The merge measures the room's share (`room_light` in merge.json). From 0.5 to 0.75 it fades shine to one value and calms
  fine relief. Close scans (share about 0.2) are unaffected.

## Shape from the shots' angles (angleShape in merge.cpp)
For rooms that drown the flash, where shading and glare say nothing. Each shot sees the surface from another place, so
height comes from parallax alone: a plane sweep over +-12 half resolution pixels around the flow based grid, on tiles,
with the leftover lens error solved as a pattern fixed in the picture (`fitSlides`, shared with `broadShape`). The outer 48 px
of each picture are ignored (the lens error is wildest there). Then a confidence weighted, outlier rejecting surface fit,
broad bends removed, and fade to flat where few shots looked. Used with the New method when `flashTrust` is below 1, mixed
by `1 - flashTrust` (`shape_from_angles` in merge.json). Good light is untouched: byte identical to before.
Real diamond plate (room 0.89): treads came out, about 1.2 mm and the right way up, where the maps had been empty.
Simulated tread plate: match with truth 0.63 -> 0.93, depth 0.06 -> 0.71 of true. Flat concrete stays flat. About +4 s.
Needs 3 shots from different places. Fine grain and roughness still cannot be measured in such light.
When it is in use, AI normals take the shape from it and add only the network's fine detail (`underShape` in ai.h): the
network reads color, so it took dark or shaded things for dents. Where the measured surface is steep, its detail counts
only as far as it leans the same way.

## New method switch (0.17)
Per scan, in the result screen's menu, on unless a file `old_method` is there. Off measures exactly as 0.16 did (maps were
byte for byte the same on the real scans). On:
- The flash-off photos give the share of each spot's light that was the flash's (`flashMaps`, smooth). Brightness
  differences are compared with that part alone (`shading`). Simulated with 45% room light: fine relief 0.73 of true depth
  instead of 0.44.
- Where the room drowns the flash (share over 0.75) measured fine relief is left out altogether, not just calmed.
- The height picture and view never stretch less than 1 mm over black to white.
The maps of the other method are kept in `method_new/` or `method_old/`, so switching back is instant (`MergeJob`).
The first real far scan (room 0.86) comes out flat: its shading was reflections and the phone's shadow, two halves of its
photos agreed only 0.1 to 0.16 (0.93 on a clean simulation).

## AI normals (0.17), and how to take them out
Off by default. DeepBump (Hugo Tini) guesses normals from the color picture, `ai.h` joins the 256 px tiles (rims thrown
away, the network's per-tile lean removed) and integrates heights with a strong pull to flat, or they drift into hills.
Writes `ai_normal.png`, `ai_height.r16`, `ai.json`, never over the measured maps. A marker file `ai_on` is the switch.
It is a guess: stains and print can turn into dents.

License: DeepBump and its model are GPL-3.0. Neither is in this repo or in the APK: the phone downloads the model from a
fixed commit on DeepBump's GitHub on first use (size and SHA-256 checked). None of its code is used. ONNX Runtime is MIT.
So nothing GPL needs removing for the code to go private. (Not legal advice.) Keep it that way: never commit the model.

To remove the AI part:
1. Delete `AiNormals.kt`, `cpp/ai.h`, `cpp/ai_jni.cpp`, `res/drawable/ic_ai.xml`.
2. `CMakeLists.txt`: take `ai_jni.cpp` out of `add_library`. `merge.h` and `merge.cpp`: delete `integrateSlopes`.
3. `app/build.gradle.kts`: delete the `dependencies` block. `AndroidManifest.xml`: delete the INTERNET permission.
4. Everything else is marked `AI normals` or uses `ai` / `AiNormals`: `ResultActivity.kt` (menu row, `switchAi`, `makeAi`,
   `aiTick`, subtitle, details, save name), `ScanResult.kt` (`aiMaps`, `ai`), `Seamless.kt` (`ai_maps`).
5. Phones still hold `files/deepbump256.onnx` and the `ai_*` files in scans: have one version delete them on start.

## Tracker (Tracker.kt)
Translation only, on 160x120 preview pictures. It lost track in 8-23% of frames on a real plate because the key picture
went stale with a little twist or height change, and the repeating pattern made it jump a period. Now: the frame before
takes over as key when the key scores under 0.8, the search is centred on the expected shift, and nearer peaks are
preferred. Simulated on real scans: nearly no losses. Not yet confirmed on the phone.

## To do
- Tracker: if it still drops on the phone, use the gyro, and log match scores during scans.
- Sweep frames are unused in a lit room. They could add viewpoints to the shape from angles.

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
Blown out spots: green clips first under the flash and white balance then lifts red and blue, which showed as purple.
Clipped pixels get no vote, other shots fill them, and spots no shot saw turn white. The camera also darkens later shots
as soon as 0.3% of a picture clips (never below a third of the first exposure).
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
Optional, after at least 3 photos. It runs like a video: one repeating request (preview, tracking frames and RAW) with fixed
settings and the torch on, so nothing blinks. The preview is brightened by a tone curve, which leaves RAW alone. A RAW frame is
picked from the stream every 0.45 brush widths, averaged down (green 1020x765, red and blue 510x382) and stored as
`255*sqrt(level)`, 255 = blown out.

## Relief and roughness from the sweep (measureFromSweep in merge.cpp, 0.9)
Runs after `measureRelief` when at least 15 sweep frames found their place. Grid: 2 x 2 canvas half pixels. Uses green only.
- `separate`: light = room (from the flash-off photos) + flash beam (both fixed in the picture) x falloff, one level per frame,
  and glare. The glare spot gives the flash's place and corrects each frame's tilt. Pose tilt from homographies alone is too rough.
- `evenColor`: the even-lit color of every spot.
- `shine`: roughness, see below.
- `fineRelief`: slopes from detail against its own surroundings, so light errors and frame edges cannot make hills or steps. The
  sweep also tells how much of the photo relief is true (`share`: about 0.9 on matte stone, about 0 on glossy paint). Sharp color
  edges slide with parallax exactly like slopes do, which averaging never removes, hence the fixed doubt there.
- `broadShape`: parallax with the leftover lens error solved as a pattern fixed in the picture. A gentle bend over the whole scan
  cannot be told from lens error and is removed. Only what two halves of the frames agree on is kept.
- `cleanColor`: photos lose their vote where they glare, and glare left over is subtracted.
Normals are calculated from the 16 bit height at 1, 2, 4 or 8 times the real slope (`normal_strength`), chosen from the usual
slope: 8 bits round slopes under about 0.01 to flat, and glossy paint pebbles lean only about 0.01.
Built with `-DMERGE_LOG`, the environment variable `SHINE=1` prints the measurements.
First real scan (glossy white door): height range 3.5 mm -> 0.26 mm, flash spots and lamp reflections gone from the color.
When the sweep confirms next to nothing (`share` under 0.4) it may be the sweep that cannot judge: a real painting's sharp
color changes made it reject brush strokes and canvas weave, leaving flat maps and one false blob. `agreement` measures the
photo slopes from each half of the positions and compares them (correlation, shapes of 4-64 half pixels). From 0.40 to 0.52
the photos' own relief is taken back (and the sweep keeps shine and color). Painting 0.55; flat door, floors and macro
scan -0.03 to 0.21; simulations either have high `share` or agree under 0.30. Those outputs are byte for byte unchanged.
The painting's maps still show faint straight lines where photos meet.
Simulated with room light and sweep, relief fine/mid/broad: matte 0.92/0.97/0.94, rough 0.30 0.68/0.88/0.91 (photos alone
0.66/0.84/0.69). Weak spots: bumpy glossy surfaces read too rough (0.30 reads 0.55), relief is 0.4-0.7 of true depth, fine weave is weak.

## Roughness from the sweep (alike, fitCurve, shine in merge.cpp)
The glare spot is tiny (on a desk scan only 18% of the area ever got within 5 mm of it), so a value per place only drew the
sweep path: a waffle of blobs. Now spots that look alike are pooled (up to 3 lightness levels, and darker or lighter than
their surroundings by 8% or more), and their excess light over their own color is collected against the angle from the
mirror direction. One GGX lobe, perhaps with a broad one under it, is fitted to that curve. The excess is relative to what
the far views showed (they gave the color), so the model is taken relative to the same views; there is no free level.
The strength of the glare is what tells rough surfaces apart (the shape hardly differs), so a strength far from 1 must
explain the curve much better (`fitCurve`). A real desk needed about 6, a real door and the simulations about 1.
A group with too little near-mirror data takes the value of all spots together. With `flashTrust` 0 the first estimate
stands. A second round runs if the first guess (from `separate`) was off by 0.06 or more. At most 130 sweep frames are used.
Simulated: true 0.20 / 0.30 / 0.50 / 0.60 / 0.70 / 0.85 read 0.26 / 0.32 / 0.54 / 0.64 / 0.68 / 0.70, a matte tape strip
0.59-0.68 (true 0.6) on glossy 0.30. Real desk: an even 0.30. Real dirty white door: paint 0.18, smudges about 0.4.
Two finishes of the same color cannot be told apart and average. Color, height and normals do not depend on this step.

## Grain detail (Grain.kt, addGrain in shrink.h)
A switch per scan on the result screen (a file `grain_on`). Writes `roughness_grain.png` beside the measured map: spots
lighter than their surroundings in the color picture read rougher (wood pores, pits). It is a guess from color.

## Flash switch and glossy surfaces (ScanCamera.kt)
Flash on/off on the scan screen, fixed once the first shot is saved (`flash` in scan.json, on for every new scan). Off: no
flash-off frames, no sweep, the camera's own exposure time halved until it is at most 10.5 ms (keeps lamps from
flickering into the picture). The merge (`Merger::flash`) reads nothing from brightness: shape only from the shots' angles,
roughness an even 0.8, the camera's white balance. Tested with a real scan's flash-off photos: color and tread shape came
out nearly as with flash.
Glossy: if the first photo has over 0.3% of its middle burnt out, nothing is saved, the light is lowered (torch level
halved where the phone has lower levels, else a shorter exposure) and the shot is taken again, up to 3 times. The level
stays for the whole scan (`torch_level`, `torch_usual`). This keeps the reflection from burning white; the reflection
itself dims along with everything else. Not yet tried on the phone.

## Far scans
Up to 2 m, for big areas where fine detail does not matter. The flash is about 150 times weaker at 1 m than at 8 cm, so
shine can only be measured in a dim room; in a lit one the whole surface gets one value. Not yet tried on the phone.

## Test data export (ExportJob.kt)
Zip parts of at most about 24 MB in Download/Texture Extractor: the json files, `pNNN_lit1.jpg` and `pNNN_dark.jpg` (each 2x2 RAW
group is one pixel, same coding) and `sweep-NNNN.jpg` (NNNN is the line in sweep.jsonl). A RAW mosaic rebuilt from the photos
merges almost identically (fine relief 0.998), so real scans can be tested on a computer.

## Smart crop (findTexture in merge.cpp)
Finds clear borders on a 32 px grid (color, brightness, grain, height), takes the largest region as the texture, joins
similar regions (bricks), and returns the largest rectangle without anything else. It is a stored rectangle, so it
applies to viewing, 3D, tiling and saving.

## Manual crop (CropActivity.kt, CropBox.kt)
A box picked by hand replaces the smart crop one. It is stored in `crop.json` as fractions, so it survives a new merge;
choosing "Auto crop" deletes the file. Always take the area from `ScanResult.area()`. `setCrop` also drops `card.jpg`, the
library's cached square picture. `CropBox` and `Turned` are plain Kotlin and testable off the phone.

## Rotated crop (Turn.kt, turn.h)
The crop screen has a slider (45 degrees either way) and a 90 degree button. The picture turns under an upright box,
which always stays on the picture (`Turned`). `crop.json` then also has `angle` (clockwise), and left/top/right/bottom
describe the box before turning, which may reach past 0 or 1. With an angle, `Turn` cuts `turned_*` copies of color,
unmerged color, normals (their directions turned too), roughness and height, and `ScanResult` uses them as if they were
the scan (area = everything). Cut from the merge (or AI and grain maps), before smoothing and tiling.
`ScanResult(dir, asMerged = true)` is the unturned view, used by the crop screen. `prepared()` makes whatever is missing;
call it (off the main thread) before reading maps of a result that is `pending`.

## Smoothing (Smooth.kt, smooth.h)
A slider per scan in the 3D menu (`smooth.txt`, 0 to 100). An edge keeping filter (domain transform) on the normal map's
slopes; height and roughness are averaged with the very same weights, so all maps stay in step. Color is not touched.
Writes `smooth_*` files, with `smooth.json` saying what from; they are made again when a source file changes. The seamless
tile is cut from the smooth maps. Off is byte for byte the measured maps.

## 3D viewer
`Models.kt` builds the shapes and `assets/model.*` are the shaders, both testable off the phone (WebGL2 runs the shaders).
Repeats are mirrored in the shader to hide seams, except for a seamless tile (`uTiled`). One finger turns or moves the light,
two fingers pinch, move the view and, after a clear twist of 9 degrees, roll the shape.
Surroundings are CC0 HDRIs from Poly Haven, converted by `tools/make_env.cpp` into `assets/env/*.env` (reflections
prefiltered by roughness, matte light as spherical harmonics, the brightest spot as the key light). `assets/sky.*` draws them
blurred behind the shape.

Texture size is a slider from 10% to 1000% and only shader uniforms. At 100% the scan spans one side of the cube, and it grows
from the front of each shape (`Models.center`). A seamless tile is wider than the scan and takes that much more room
(`span` in Maps), so switching Seamless never changes the size. Round shapes use a whole number around (`Models.around`)
until less than one fits; joins are at the back. The viewer loads at most 4096 px, so very large sizes look soft.
Surroundings can be turned and the background blurred (`uSoft` in `sky.frag`). The HDRIs are small, so even 0% is soft.

Shapes: cube, sphere, plane, vase (closed inside, floor included) and Suzanne. `assets/monkey.mesh` is made by
`tools/make_monkey.py` (Blender 5.0 module) from the CC0 Suzanne in Khronos glTF-Sample-Assets, unwrapped again for even
texture size into Face, Head, Ears and Eyes, with the eye sockets closed. `Models.build` splits its triangles once more.
The part sizes in `Models.kt` must match what the script prints.

The Lighting tab has Sun (far away) or Spotlight (`uSpot`: a cone aimed at the shape's middle, size, distance), and for
both hardness (soft light wraps round and widens highlights), brightness, warmth and ambient (kept apart for the two;
it dims the background too). Kept in the `lamp` preference. At the defaults the sun renders as before this existed.

The menu is a `PullSheet` lying over the full screen 3D view: swipe it down to leave only its tab. Its handle is as wide
as the menu while up, and nothing fades. `Renderer.raise` moves the
shape up to stay clear of it. Its pages have one fixed, low height (`PAGE`) and scroll; the owner wants the menu small. Seamless On/Off, at the top of Material, is the same stored setting as the result screen's button.

## UV editor (UvMap.kt, UvView.kt)
The 3D menu's UV tab shows the texture with the outlines of the shape's parts (`Models.parts`: six cube faces, the vase's
outside, inside and base, the monkey's four pieces, one each for sphere and plane). A part is moved, resized and turned as a whole, and its corners
(or a side, both of its corners) can be dragged anywhere (the owner asked for this). `Place` per part, kept per scan in
`uv.json`; offsets are in scan widths, so they survive Seamless on/off, and `warp` is each corner's drag as parts of the
outline's own width and height. `UvMap.matrix` gives the one bilinear transform that both the vertex shader and the editor
use. The mesh is drawn part by part (`Mesh.ends`), and the shader turns and stretches the normal map and relief with the
texture (`vLean`). Preview only: exports don't use it.
`UvMap` is plain Kotlin and testable off the phone.

## Color settings (ColorLook.kt, color.h)
Brightness, contrast, saturation, warmth and sharpness, set under Color in the 3D menu and kept per scan in `color.json`.
The scan's files never change. The same matrix runs in `model.frag`, on the result screen (a color filter, without the
sharpening) and natively when the color picture is saved. Normals, roughness and height are saved as they are.

## Look (Ui.kt)
Screens are built in code from the colors and controls in `Ui.kt` (`pill`, `Segmented`, `Slider`, `Tool`, `Sheet`). Rarely
used actions go in the ⋯ menus. Inside `apply` blocks on a view, a field named like a view property (`rotation`, `shape`,
`alpha`) silently means the view's own.

## Seamless tiling (app/src/main/cpp/tile.h, Seamless.kt)
Plain C++, testable off the phone. The tile is up to twice as wide and tall as the area (about 100 MP at most), put
together from many overlapping patches of it, so it repeats far less than the old single cut out period did.
`planTile` works on a copy with a long side of 768 px: evens out broad light, finds a repeating pattern (autocorrelation)
and straightens it so whole periods fit, marks standout places (color outliers, lines, gaps) and places the normal map
shows as unmeasured, so they aren't copied around, then lays patches on a torus with minimum cost seams. Plain textures
keep their one-off marks once. In regular patterns one-off damage is healed with clean copies whole periods away, so a
chip or a gap line disappears from the tile. The same plan cuts color, normals (turned with the straightening), roughness
and height at full size; seam steps are corrected (Poisson) on each. The tile is cut on demand into `seamless_*` files;
`seamless.json` says what it was cut from, so it is made again after a new merge, crop, smoothing or normal strength.
Raise `VERSION` in Seamless.kt when tiling improves.

## Export material (MaterialFiles.kt, MaterialExport.kt)
In the result screen's menu. Writes the shown texture (crop, color settings, seamless, AI and grain maps) to
Download/Texture Extractor, at full size or with a long side of 8K, 4K or 2K. `MaterialFiles` is plain Kotlin and testable
off the phone; `MaterialExport` cuts and sizes the pictures. Normals are OpenGL style, height is 16 bit with mid gray as
the middle.
- Blender (.blend): `assets/export/template.blend` with its four stand-in pictures, size, depth and names swapped. Made by
  `tools/make_blend.py` with Blender 4.2; the stand-in values there and in `MaterialFiles` must match. The material uses the
  normal map and bump displacement. Tested: opens and renders in Blender.
- glTF (.glb): a plane at real size in meters. No height map. Tested: the Khronos validator and Blender's importer.
- MaterialX (zip): standard_surface with displacement, in meters. Tested: MaterialX's own validator only.
- Maya (zip): a project folder with a .ma (standardSurface, tangent space bump2d, displacement). Not tried in Maya.
- Unity (.unitypackage): textures with import settings and a URP and a Built-in material; smoothness in alpha. Not tried
  in Unity.

## Scan files
`<external files>/scans/<yyyyMMdd-HHmmss>/`: `scan.json` (lens data), `shots.jsonl` (one line per position),
`pNNN_litN.dng`, `pNNN_dark.dng`, `thumb.jpg`,
`merged.jpg`, `single.jpg` (one frame per spot, same size), `normal.png`, `roughness.png`, `height.r16` (16 bit) and `merge.json`,
`crop.json` if cropped by hand, `card.jpg`,
`sweep.bin`, `sweep.jsonl`, `sweep.json` if swept. Tracked x/y are rough cm, right and up as seen on screen.

## How testing works
Push to `main` -> GitHub Actions (`.github/workflows/build.yml`) builds a signed APK and
publishes release `v0.<run number>` -> the owner updates it on their phone with Obtainium.

Push to a `check/*` branch first to compile without publishing.

## Rules
- The repo is public: never commit keys, passwords or the signing keystore.
- Signing uses the repo secrets KEYSTORE_BASE64 and KEYSTORE_PASSWORD (key alias `app`). Never replace the key,
  or installed copies can no longer update.
