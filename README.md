# colmap-android

[COLMAP](https://github.com/colmap/colmap) 4.2.1 for Android: a native library that works out the
camera pose of every image of a video, on the phone itself.

It is one file, `libcolmap_android.so` (arm64-v8a, Android 8.0 or later), with a small C and Kotlin
interface. It gives **camera poses only**: no dense reconstruction, mesh or viewer. COLMAP is
patched to build for Android and trimmed to what this needs. This is not an official COLMAP project.

| 300 images, 1080p, on a POCO F7 | CPU only | With the phone's GPU |
|---|---|---|
| Time | 10.4 min | 6.8 min |
| Peak memory | 2.36 GB | 2.28 GB |
| Median error | 0.022°, 0.81 mm | 0.024°, 0.62 mm |

Measured with version 0.1.0 on rendered images of a room ([study](docs/study/RESULTS.md)).
**Real drone video has not been tested yet**, and it will be harder: motion blur, rolling shutter,
plain walls.

## Use it in an app

Add `out/colmap-android.aar` and call `sfm.engine.SfmNative`:

```kotlin
val job = SfmNative.create()
val code = SfmNative.run(job, options) { stage, fraction, message -> /* progress */ }  // blocks
if (code != SfmNative.OK) Log.e(TAG, SfmNative.lastError(job))
SfmNative.destroy(job)
```

`options` is text, one `key=value` per line. [docs/integration.md](docs/integration.md) has a full
example and what to watch for (memory, its own process, cancelling, licences).

**Input:** a folder of JPEGs from one camera, named `<time stamp in ns>.jpg`, and the camera's
intrinsics (OpenCV model). Approximate poses are optional: they help to pick image pairs, or are
refined directly with `mapper=given_poses`.

**Output**, in the folder you choose:

- `images.txt`: one pose per image, in COLMAP's text format (world-to-camera, OpenCV axes)
- `report.json`: images registered, number of models, reprojection error, time and memory
- `sfm.log`: the detailed log

## Build

```bash
./build_android.sh
```

This downloads the pinned sources (SHA-256 checked), builds everything, checks the result and
writes it to `out/`. It needs macOS, JDK 17 and the Android SDK with NDK 27.3.13750724 (r27d),
CMake 3.31.6, build-tools 35.0.0 and platform 35, plus a few GB of disk space. The other commands
are listed at the top of the script.

| Output | What it is |
|---|---|
| `out/colmap-android.aar` | The library for an app: `.so`, Kotlin class, R8 rules, licence texts |
| `out/arm64-v8a/libcolmap_android.so` | The library on its own |
| `out/arm64-v8a/sfm_cli` | Command-line program for `adb shell` |
| `out/colmap-android-test.apk` | Test app |

The build fails if the library exports anything but its interface, takes C++ symbols from another
library, needs `libc++_shared.so` or OpenCV, or isn't aligned for 16 KB pages.

## Test

```bash
python3 tests/test_tools.py
```

```bash
tests/phone_test.sh
```

The first needs only numpy. To test `mapper=given_poses` on the computer, with a dataset folder that has
`images/`, `intrinsics.json` and exact poses in `gt_images.txt`:

```bash
tools/build_host.sh && python3 tests/test_given_poses.py <dataset>
```

The phone test runs the library on a phone over `adb` without installing
anything; give it a dataset folder to test a full reconstruction too.

## Layout

| Folder | Contents |
|---|---|
| `native/` | C interface (`include/sfm_api.h`), the engine on top of COLMAP, JNI, GPU shaders |
| `android/` | Gradle project: `colmap` (the AAR) and `test-app` |
| `patches/` | The changes to COLMAP |
| `tests/`, `tools/` | Tests; phone runner, pose evaluation, dataset and desktop tools |
| `docs/` | Integration guide, and the study with all measurements |
| `experiments/` | The GPU benchmark behind the decision to run SIFT on the GPU |

`deps.lock` pins every dependency, `VERSION` holds the version, and `CHANGELOG.md` the history.

## Licences

This project is licensed under the [Apache License 2.0](LICENSE). The COLMAP patch and the GPU
shaders are derived from COLMAP and VLFeat and keep their BSD licences; see [NOTICE](NOTICE).

[LICENSES.md](LICENSES.md) lists everything that is linked in: all permissive, no GPL or LGPL code.
`THIRD_PARTY_NOTICES.txt` has the full texts, which must ship with any app that uses the library.
