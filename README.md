# sfm-android – camera poses from drone images on the phone

Standalone feasibility project: COLMAP 4.2.1 structure-from-motion built as **one**
Android library (`libsfm.so`, arm64-v8a, minSdk 26) with a small C/JNI interface, a
command-line runner for `adb shell`, and a minimal test app. Poses only: no dense
reconstruction, meshing or viewer.

## Build (one script)
```
./build_android.sh          # deps -> COLMAP -> libsfm.so + sfm_cli -> checks -> test APK
./build_android.sh native   # only libsfm.so / sfm_cli (+ checks)
./build_android.sh app      # only out/sfm-test.apk
```
Needs: Android SDK with NDK 27.3.13750724 (r27d), CMake 3.31.6, build-tools 35.0.0,
platform android-35; JDK 17; curl, git, unzip. Every download is pinned with SHA-256
in `deps.lock`; COLMAP is pinned by commit and patched by `patches/colmap-4.2.1-android.patch`.

Outputs: `out/arm64-v8a/libsfm.so`, `out/arm64-v8a/sfm_cli`, `out/arm64-v8a/checks.txt`
(`nm -D`, NEEDED, ELF LOAD alignment – the build fails if a check fails), `out/sfm-test.apk`.

## Interface
C: `native/include/sfm_api.h` (options documented there). Kotlin/JNI: `sfm.engine.SfmNative`
(`app-test/app/src/main/java/sfm/engine/SfmNative.kt`). Exported symbols: `sfm_*`,
`Java_sfm_engine_SfmNative_*`, `JNI_OnLoad` – nothing else. libc++ and all dependencies
are linked statically; the library needs only `libc`, `libm`, `libdl`, `liblog`.

Input: folder of `<stamp ns>.jpg`, one camera, intrinsics `fx fy cx cy k1 k2 p1 p2 k3`
(OpenCV model and pixel origin), optional approximate poses (COLMAP `images.txt`) used only
to pick loop-closing pairs. Output: `images.txt` (COLMAP text, world-to-camera, OpenCV axes,
original names, each image line followed by its 2D-point line), `report.json`, `sfm.log`.
`report.json` `peak_rss_mb` is the job's own peak memory, also when one process runs several jobs.

## Speed options
`gpu=1` builds SIFT's scale space with Vulkan compute (shaders in `native/shaders/`, compiled
by the NDK's `glslc` during the build; `libvulkan.so` is opened at run time, so the library
still loads and runs on the CPU without Vulkan). Off by default, because the original target
was CPU only. The bundle-adjustment solver defaults are tuned for the phone and give the same results
as COLMAP's; `ba_global_ratio=1.25 ba_local_refinements=1` trades some accuracy for ~30 %
faster mapping (not the default).
`profile=1` writes every Ceres report to `sfm.log` (`tools/mapping_profile.py`,
`tools/ba_overhead.py`). Details: `reports/gpu_sift_and_mapping.md`.

## Test app
`app-test/` (AGP 8.7.3, Kotlin 2.1.0, compileSdk 35, application id `sfm.engine.test`).
Copy a dataset to `/sdcard/Android/data/sfm.engine.test/files/datasets/<name>/`
(`images/`, `intrinsics.json`, optional `priors.txt`, `options_extra.txt`), press Start.
Open the app once first so Android creates that folder. Files that `adb push` puts there
belong to the shell user and are owner-only, so make them readable for the app:
```
D=/sdcard/Android/data/sfm.engine.test/files/datasets/room300
adb shell am start -W -n sfm.engine.test/.MainActivity
adb shell mkdir -p $D && adb push images intrinsics.json $D/ && adb shell chmod -R 777 $D
```
Results go to `<dataset>/out_<mapper>_<time>/` (`images.txt`, `report.json`, `sfm.log`,
`progress.csv`, `app_summary.json`); the test app makes them readable for `adb pull`.
The job runs in a foreground service in its own process (`:sfm`), so a native crash cannot
take down the UI; progress, thermal status and cancel are in the app and the notification.

## Tools
`tools/` – dataset preparation (ETH3D, synthetic Blender room), desktop baselines
(COLMAP, OpenMVG), pose evaluation (sim3 alignment), phone runner (`phone_run.sh`).

Results and recommendation: `RESULTS.md`. Licences: `LICENSES.md`. Reports: `reports/`.
