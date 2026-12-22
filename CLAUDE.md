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
Camera check (done) -> guided capture (0.3) -> merge -> normals and height -> larger areas, tiling, export

## Scan files
`<external files>/scans/<yyyyMMdd-HHmmss>/`: `scan.json` (lens data), `shots.jsonl` (one line per position),
`pNNN_litN.dng`, `pNNN_dark.dng`, `thumb.jpg`. Tracked x/y are rough cm, right and up as seen on screen.

## How testing works
Push to `main` -> GitHub Actions (`.github/workflows/build.yml`) builds a signed APK and
publishes release `v0.<run number>` -> the owner updates it on their phone with Obtainium.

Push to a `check/*` branch first to compile without publishing.

## Rules
- The repo is public: never commit keys, passwords or the signing keystore.
- Signing uses the repo secrets KEYSTORE_BASE64 and KEYSTORE_PASSWORD (key alias `app`). Never replace the key,
  or installed copies can no longer update.
