# Texture Extractor

Android app (Kotlin, no extra libraries yet) that scans real surfaces into high resolution
textures with normal and height maps. Target phone: Galaxy S26 Ultra.

## Decisions
- All processing runs on the phone. No external lights or rigs.
- The user sweeps the phone over the surface with the flash on. The flash moves with the phone, so
  parallax gives large shapes and changing shading gives fine normals.
- Shoot RAW with locked focus, exposure and white balance.
- Any number of shots is allowed. The app recommends an amount and shows quality and coverage, never forces it.
- Reject blurry shots. Keep the RAW files so scans can be reprocessed, with an easy way to delete them.

## Roadmap
Camera check (0.2) -> guided RAW sweep -> merge -> normals and height -> larger areas, tiling, export

## How testing works
Push to `main` -> GitHub Actions (`.github/workflows/build.yml`) builds a signed APK and
publishes release `v0.<run number>` -> the owner updates it on their phone with Obtainium.

## Rules
- The repo is public: never commit keys, passwords or the signing keystore.
- Signing uses the repo secrets KEYSTORE_BASE64 and KEYSTORE_PASSWORD (key alias `app`). Never replace the key,
  or installed copies can no longer update.
