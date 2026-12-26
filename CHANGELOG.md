# Changelog

## 0.5.0

- New option `focal_check=1`: after the poses, for any mapper, `report.json` also says which focal length fits
  the images best (`focal_check`), see `docs/integration.md`. The poses are the same with and without it.
- `tests/test_focal_check.py` tests it on the computer.

Checked on 2026-12-26 on a Mac. On four rendered sets of 50 images, given the
true focal length or one 4.5 % too short, the estimate was within 0.2 % of the true one, also with `incremental` and
`global` (one set each). On five sets from two real flights it varied by up to 2 % between sets of the same camera.

On 2026-12-26 and 2026-12-27 it ran inside an app on a POCO F7 and a Pixel 7a, on a simulated flight: `mapper=given_poses` with 60
images at 1080p took 67 and 118 s, and the default mapper with 300 images also gave a good result on both.

| File | SHA-256 |
|---|---|
| `libcolmap_android.so` | `47bd116502f4946b1bfa366320e3edf302f9e127d1821f6a9da4fb56a5d88bc4` |
| `sfm_cli` | `07dd5df262185f4e5ee358e801994aae50928990a2ceee4c8c658244f80a7247` |
| `colmap-android.aar` | `d368cc992d74109d709a73616b5f57bd84b66541a2d3eb1aa6da5e3813286c87` |

## 0.4.0

- `mapper=given_poses` matches images 1.4 to 7 times faster, most with many features per image. It compares all
  SIFT descriptors exactly, with the processor's dot product or i8mm instructions if it has them, and uses
  only the 6,000 largest features of an image (`match_features`). The other two mappers are unchanged.
- An image that shares points with only one other image keeps its distance to that one from the start pose
  (`distance_from_start` in `report.json`). A few wrong matches used to decide it.
- The attempt that leaves images out is used only if it brings at least half of them in order.
- `report.json` has a `matching` block. `native/host/` has a profiling tool and a test for the matcher.

Checked on 2026-12-26 on a Mac; **this version has not been run on a phone**. Matching 50 images with many
features took 10.7 s instead of 36 s. Six rendered sets had medians of 0.28 to 0.41 mm (0.3.0: 0.29 to 0.43 mm).
In 30 runs on two real flights with little overlap, 1 run had an image over 10 cm off, against 12 with
0.3.0. A processor without the dot product instructions compares descriptors about three times slower.

| File | SHA-256 |
|---|---|
| `libcolmap_android.so` | `329554f94a9f169b7cc6dd69c9a14ae2fa318449d9ae1b3e3db9641372841055` |
| `sfm_cli` | `07dd5df262185f4e5ee358e801994aae50928990a2ceee4c8c658244f80a7247` |
| `colmap-android.aar` | `5a6d5c813fa8faea5ee48529a10eb7bd3184278a3434b3c486a4b6812c5e786f` |

## 0.3.0

- New `mapper=given_poses`: refines the poses in `priors` instead of searching for poses. `report.json`
  tells whether the matches support the result (`given_poses`), see `docs/integration.md`.
- An unusable pose (not a number, zero quaternion) in `priors` is an error now, for every mapper.
- `tools/build_host.sh` builds the same patched sources for macOS, for tests, and
  `tests/test_given_poses.py` tests the new mapper with it.

Checked on 2026-12-26 on a Mac, and once inside an app on a POCO F7. On six rendered sets of 50
images, starting from exact poses, the median error after refinement was 0.29 to 0.40 mm and 0.012° to
0.017°. With 30 % of the images moved by 1.1 m independently, all six sets were as good, or nearly (0.44 mm).
With 30 % moved together, two of the six were wrong (medians 107 and 169 mm), and `doubtful_images` named
images in both. Shuffled poses gave `looks_wrong` every time. The other two mappers give the same poses as 0.2.0
(compared in one thread; with more, each run differs a little, as before).

| File | SHA-256 |
|---|---|
| `libcolmap_android.so` | `050fee9585e3224a41e70041594a43e03bfa1da126f433c09f9841f10d9ebb83` |
| `sfm_cli` | `07dd5df262185f4e5ee358e801994aae50928990a2ceee4c8c658244f80a7247` |
| `colmap-android.aar` | `db78afe65a75bb154201307214884d2b76d3e1bb5c7c288f0a5036e9b3301f6e` |

## 0.2.0

- Renamed the project from `sfm-android` to `colmap-android`, and the library from `libsfm.so` to
  `libcolmap_android.so`. The functions (`sfm_*`) and the Kotlin class (`sfm.engine.SfmNative`)
  keep their names.
- The library also comes as an AAR, with its Kotlin class, R8 rules and licence texts.
- Full licence texts in `THIRD_PARTY_NOTICES.txt`, shipped in the AAR and the test app.
- Unusable input (no images, unreadable priors file) returns `SFM_ERR_INPUT`, as `sfm_api.h`
  says. It returned `SFM_ERR_ARGS`.
- Licensed under the Apache License 2.0.
- The version comes from one place, the `VERSION` file.
- Tests: the tools and packaging on the computer, and the library on a phone.
- New layout: `android/` (was `app-test/`), `experiments/gpu-benchmark/` (was `gpu/`) and
  `docs/study/` (was `RESULTS.md` and `reports/`).

Checked on 2026-12-21: two clean builds in different folders gave byte-identical files. On the
POCO F7 with `gpu=1`, the command-line program placed 300/300 images of the study's test set in
one model, with a median error of 0.026° and 0.58 mm, in 395 s with a peak of 2.28 GB. The test
app builds, but this version of it has not been run on a phone.

| File | SHA-256 |
|---|---|
| `libcolmap_android.so` | `09c7ff4be3a931cba14e11afba96eea59444632f31c0e950dc23c3bd36a1fcbb` |
| `sfm_cli` | `07dd5df262185f4e5ee358e801994aae50928990a2ceee4c8c658244f80a7247` |
| `colmap-android.aar` | `8db0c4ec49b59263b1507d6fb6b2d7523c938547a9b8e1221daeb4d1b4334cda` |

## 0.1.0

The feasibility study, 2026-12-19 to 2026-12-21: COLMAP 4.2.1 built for Android and measured on a
POCO F7. See `docs/study/RESULTS.md`.
