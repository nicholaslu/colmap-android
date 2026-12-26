# Structure-from-motion on an Android phone: results and recommendation

> **This is the record of the feasibility study (version 0.1.0, 2026-12-19 to 2026-12-21).** The
> project was renamed afterwards, so the names and hashes below are the old ones:
> `libsfm.so` is now `libcolmap_android.so`, `out/sfm-test.apk` is `out/colmap-android-test.apk`,
> `app-test/` is `android/` and `gpu/` is `experiments/gpu-benchmark/`. See `CHANGELOG.md`.
>
> **Correction to risk 1 below:** the image count and the reprojection error do *not* reveal
> misplaced images (measured in `reports/stage1_rerun.md`). Check the poses against something
> independent, such as motion capture.

Measured on 2026-12-19/20. The phone was a POCO F7 (Snapdragon 8s Gen 4, Android 17, HyperOS 4.0.2), on the charger. The desktop reference was an Apple M4 Mac. Every number is measured unless it is marked as an estimate. Details are in `reports/`.

## Recommendation

**Use it.** COLMAP 4.2.1 (incremental mapper), built as one static `libsfm.so`, meets every target on the phone. On a 300-image, 1080p, room-sized flight it registers all images in one model with sub-millimetre median error. CPU only, it takes 10.4 minutes and 2.4 GB. With the optional Vulkan SIFT (`gpu=1`) it takes 6.8 minutes:

| Target | Measured on the phone, final library, default settings (CPU only) | With `gpu=1` | |
|---|---|---|---|
| ≥ 95 % registered, single model | 300/300, 1 model | 300/300, 1 model | met |
| median ≤ 0.2° after sim3 | 0.022° (Stage 4: 0.025°; 0.012° with priors) | 0.024° | met |
| median ≤ 10 mm after sim3 | 0.81 mm (Stage 4: 0.74 mm; 0.29 mm with priors) | 0.62 mm | met |
| 300 images ≤ 30 min | 10.4 min (Stage 4 library: 11.0–12.4 min) | 6.8 min | met |
| peak memory < 3 GB | 2.36 GB (2.36–2.55 GB, all settings) | 2.28 GB, GPU buffers included | met |
| no crash, no thermal shutdown | 0 crashes; thermal status 0 over 66 min of back-to-back runs, skin ≤ 43.9 °C; again over the 3 h of speed-up runs | | met |

The speed-ups since Stage 4 are in `reports/gpu_sift_and_mapping.md`: bundle-adjustment solver settings plus a small COLMAP patch (mapping 348 → 299 s on the CPU-only run, same results on ETH3D), and SIFT's scale space on the GPU (features 202 → 39 s).

**Before relying on it, test it on real flights.** The 300-image test set is a synthetic render with exact ground truth. Real drone frames have motion blur, rolling shutter, noise and changing exposure, none of which this test covers. The accuracy margin is large (8× on rotation, 13× on position), but it has not been checked on real footage. Do one real flight with ground truth, for example a survey-grade pose source, or the result compared with the desktop COLMAP on the same frames, before trusting the numbers for calibration.

### Recommended settings
- `mapper=incremental` (default). The global mapper is about as accurate on the room set, but it failed on one ETH3D scene with every seed (Stages 1 and 3).
- Pass the approximate poses as `priors=` when you have them. They only choose loop-closing pairs and are never held fixed. On the phone this halved the error at no extra time.
- `gpu=1` if a Vulkan GPU path is acceptable for you (the study was planned for the CPU only, so it is off by default). It falls back to the CPU per image when Vulkan is missing or fails, gives the same results within run-to-run variation, and takes the 300-image job from 10.4 to 6.8 min.
- `overlap=10` (default) with loop pairs. If real footage hits the memory or time limits, set `first_octave=0`: on the phone 2.9 min and 0.64 GB, with 0.037° / 1.83 mm median.

### Known risks
1. **Run-to-run variation on weak image sets.** On ETH3D "kicker" (31 wide-baseline images with repeated textures), the desktop seed-1 run misplaced 4 images by about 18°; the phone run and three other seeds were correct. A 2-minute drone video has dense, ordered overlap, which makes this much less likely, but the library doesn't detect it. Check `report.json` (reprojection error, model count) and the residuals your calibration gets.
2. **Memory headroom with default SIFT is 0.45–0.64 GB** under 3 GB. More features per image on real footage would raise the matching and mapping memory (estimate). `first_octave=0` is the fallback.
3. **The phone was on the charger.** Clocks on battery, and time with the drone app running at the same time, were not measured.
4. **Peak memory in the app is about 180 MB above the CLI** (2,541 MB for a CPU-only run), because the app process carries the Android runtime. The library now reports each job's own peak, even when a cached process runs several jobs (`report.json` `peak_rss_method`). That was verified with the command-line runner only: the two-jobs-in-one-app-process check was skipped, so it isn't known yet whether Android lets the app reset the counter or the library falls back to 100 ms sampling (`reports/stage5_app.md`, section 8).
5. **HyperOS needs "Install via USB"** for `adb install` during development. This doesn't affect your app's normal installation.

## Deliverables

| What | Where |
|---|---|
| Source + one-script build | `build_android.sh` (`all`, `deps`, `colmap`, `native`, `check`, `app`, `gpu`), `deps.lock` (every download pinned by SHA-256; COLMAP by commit), `patches/colmap-4.2.1-android.patch`, `native/` |
| The library | `out/arm64-v8a/libsfm.so`: 12,658,432 bytes, sha256 `6b0ad905f0545e64fa76e5ab25687d2cda8b75735825b892510971b0bfceabea` (reproducible, see below) |
| C interface / JNI | `native/include/sfm_api.h` (C), `sfm.engine.SfmNative` (JNI, `app-test/app/src/main/java/sfm/engine/SfmNative.kt`) |
| CLI for adb | `out/arm64-v8a/sfm_cli`, `tools/phone_run.sh` |
| Test app | `out/sfm-test.apk` (`sfm.engine.test`), source in `app-test/` |
| Licence list | `LICENSES.md` |
| Reports | `reports/stage1_rerun.md`, `stage2_build.md`, `stage3_phone_cli.md`, `stage4_desktop_reference.md`, `stage4_phone_timing.md`, `stage5_app.md`, `gpu_exploration.md`, `gpu_sift_and_mapping.md` |
| Tools | `tools/` (ETH3D preparation, Blender room renderer, priors generator, pose evaluation with sim3, desktop baselines, mapping profile from `profile=1` logs) |

## Library rules (Stage 2)

- **One `.so`, C/JNI interface, no exceptions across it.** Still true with the Vulkan SIFT: `libvulkan.so` is opened with `dlopen` only when `gpu=1`, so it is not a NEEDED entry.
- **Interface.** 15 exported symbols: `sfm_*`, `Java_sfm_engine_SfmNative_*`, `JNI_OnLoad`. `nm -D` is checked on every build.
- **Everything static, with hidden symbols.** libc++, libc++abi, libunwind and libomp are linked in. NEEDED lists only `liblog`, `libm`, `libdl` and `libc`. No `libc++_shared.so` and no OpenCV.
- **16 KB pages.** All three LOAD segments have `Align 0x4000`. The APK stores the `.so` uncompressed and 16 KB-aligned (`zipalign -c -P 16`).
- **Licences.** No GPL, AGPL or LGPL code. SuiteSparse and CGAL aren't linked: Ceres uses Eigen's sparse solvers, and `EIGEN_MPL2_ONLY` is set. libjpeg-turbo's IJG licence asks for an acknowledgement in the documentation.

## Accuracy

### ETH3D (5 real scenes, 14–44 images, resized to 1080 px high, all pairs; incremental mapper, phone)

| Scene | Registered | Median rot / pos vs GT | Phone vs desktop |
|---|---|---|---|
| office | 26/26 | 0.152° / 3.0 mm | 0.029° / 1.1 mm |
| kicker | 30/31 | 0.092° / 3.1 mm | desktop seed-1 run misplaced 4 images (see risks) |
| delivery_area | 44/44 | 0.038° / 4.8 mm | 0.002° / 0.1 mm |
| relief | 31/31 | 0.030° / 1.7 mm | 0.003° / 0.1 mm |
| pipes | 14/14 | 0.078° / 2.6 mm | 0.065° / 0.7 mm |

### room300 (300 synthetic 1080p frames, 2-minute flight in a 7×5×3 m room, next 10 + loop pairs; phone)

| Setting | Registered | Median rot / pos | Max rot / pos | Total | Peak |
|---|---|---|---|---|---|
| incremental | 300/300, 1 | 0.025° / 0.74 mm | 0.066° / 2.35 mm | 11.0 min | 2.36 GB |
| incremental + priors | 300/300, 1 | 0.012° / 0.29 mm | 0.032° / 0.75 mm | 11.1 min | 2.36 GB |
| global | 300/300, 1 | 0.015° / 0.56 mm | 0.062° / 1.64 mm | 11.0 min | 2.55 GB |
| global + priors | 300/300, 1 | 0.009° / 0.27 mm | 0.023° / 0.66 mm | 11.6 min | 2.50 GB |
| incremental, `first_octave=0` | 300/300, 1 | 0.037° / 1.83 mm | 0.143° / 6.98 mm | 2.9 min | 0.64 GB |
| global, `first_octave=0` | 300/300, 1 | 0.068° / 2.18 mm | 0.139° / 10.44 mm | 3.0 min | 0.93 GB |

On all six settings, the phone's poses match the desktop's to within 0.005° and 0.3 mm median, and 0.026° and 0.73 mm at most.

## Time per stage (room300, incremental, no priors)

| Stage | Phone, Stage 4 library | Phone, final library, CPU only | Phone, final library, `gpu=1` | Desktop (M4), Stage 4 |
|---|---|---|---|---|
| SIFT features (4 threads) | 202 s | 214 s | 39 s | 85 s |
| matching + geometric verification (3,022 pairs) | 107 s | 110 s | 102 s | 20 s |
| incremental mapping | 348 s | 299 s | 265 s | 92 s |
| total | 658 s (11.0 min) | 624 s (10.4 min) | 407 s (6.8 min) | 197 s |

Repeated runs of the same configuration on the phone varied by up to about 10 %, from 658 to 742 s, depending on how warm the phone was. The final-library runs were each started below 34 °C skin temperature; the CPU-only run followed the GPU run and was warmer by its end (43.9 °C).

Optional, not default: `ba_global_ratio=1.25 ba_local_refinements=1` brought mapping to 182–192 s (total 324 s with `gpu=1`, 510 s CPU only), with the same accuracy on room300 but up to twice the rotation error on one ETH3D scene (still inside the targets).

## Background job (Stage 5)

The test app runs the engine in a foreground service in its own process.

- **Background, screen off:** a full run with the screen off finished normally: 11.2 min, same poses as the CLI run to 0.005°.
- **Cancel:** measured times were 2–3 s in feature extraction, 0.4 s in incremental mapping, and 7.5 s in global mapping after a fix to the library. Before the fix, global mapping took 151 s to cancel, because COLMAP's global positioning solve had no stop check.
- **Crash isolation:** killing the engine process left the UI running with a clear message. The next job started normally.
- **Final library (2026-12-21):** in the app, `gpu=1` with the screen off finished in 7.1 min, and `gpu=0` in 9.4 min. Both gave the same poses as the final CLI runs (0.0006° and 0.005° median). Cancel during mapping with `gpu=1` stopped the job in under 0.5 s (`reports/stage5_app.md`, section 7).

## GPU (`gpu=1`, optional)

Vulkan compute works on the phone (Adreno 825, Vulkan 1.3). Measured:
- **SIFT scale space, now in the library behind `gpu=1`:** Gaussian pyramid and gradients run as compute shaders; detection and descriptors stay in VLFeat. Keypoints match the CPU's (4346 vs 4345 per frame), most descriptors are identical, and accuracy on room300 and ETH3D is unchanged within run-to-run variation. Features 202 → 37–39 s, total job 10.4 → 6.8 min. Details and tables: `reports/gpu_sift_and_mapping.md`.
- **Matching:** the GPU kernel is 4.5× faster than exact CPU search, but 2.2× slower than the approximate CPU matcher COLMAP already uses. No gain (`reports/gpu_exploration.md`).
- **Bundle adjustment:** not on the GPU. The phone GPU shares the CPU's memory bandwidth, Ceres has no Vulkan backend, and the iterative solver a GPU would need took about 8× longer per iteration than the direct solver in a CPU test (global mapping 1,416 s instead of about 70 s). The mapping gains came from CPU-side solver settings instead.

## Build reproducibility

`./build_android.sh` builds everything from pinned sources in one run. Every archive is checked against its SHA-256 in `deps.lock`, COLMAP is pinned to commit `bd1fcf65` plus `patches/`, and the toolchain is fixed (NDK r27d, CMake 3.31.6, JDK 17, Gradle 8.9). A clean build takes about 6 minutes on an M4 Mac and needs about 13 GB of disk.

**Peak-memory fix, 2026-12-21 (`6b0ad905…`):** only `native/src/sfm_core.cc` and `sfm_api.h` changed. A rebuild from an empty native build folder gave the same `libsfm.so` twice, and `sfm_cli` stayed `41407b07…`. The dependencies and the COLMAP patch are unchanged from the full clean check below, which wasn't repeated.

**Checked again on 2026-12-20 for the previous final library** (with the Vulkan SIFT, the shaders and the bundle-adjustment patch): a clean build in a fresh folder with a space in its path, every source downloaded again and the COLMAP patch applied from scratch, gave a byte-identical `libsfm.so` (`3f126446…`) and `sfm_cli` (`41407b07…`).

**First check, 2026-12-20, Stage 2–5 library:** a full rebuild of every stage in the project folder and a fresh clean build in a second folder (empty, path with a space, all sources downloaded again) produced **byte-identical** `libsfm.so` (sha256 `265fc53a…`, stripped and unstripped) and `sfm_cli`.

Three fixes to the build script were needed to get there. They change no code:
- `-ffile-prefix-map` for the project, build and NDK folders, under both spellings macOS uses for `/tmp`. COLMAP's and glog's check macros embed `__FILE__`.
- `-g0` for C, C++ and assembly. The shipped library is stripped anyway, but with debug info clang writes absolute paths into OpenMP location strings. OpenBLAS's assembly kernels also put the build folder into the build ID.
- Each stage's "done" marker now records the full toolchain arguments, so a flag change rebuilds that stage instead of reusing old objects.

The library last measured on the phone (`f0213cd5…`, built before the assembly fix) differs from the final one only in the 20-byte build ID. Its default 300-image run gave 300/300 images in 1 model, 0.024° / 0.67 mm median, 11.3 min, 2.36 GB peak and thermal status 0, matching the Stage 4 run to 0.005° and 0.3 mm. Earlier stages used builds `323b5326…` (Stages 3–4) and `73f9809a…` (cancel fix); their code differs from the final library only in the cancel fix and in embedded path strings.

The APK is signed with the local debug key, so the APK file itself differs between machines; the `libsfm.so` inside it is identical.
