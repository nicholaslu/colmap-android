# colmap-android

Structure from motion on your phone: [COLMAP](https://github.com/colmap/colmap) 4.2.1 as an Android library. It works out the
camera pose of every image of a video, on the phone itself.

![Camera path and points of a simulated room, reconstructed on a phone](docs/images/room.png)

It is one file, `libcolmap_android.so` (arm64-v8a, Android 8.0 or later), with a small C and Kotlin interface. It gives **camera
poses only**: no dense reconstruction, mesh or viewer. COLMAP is patched to build for Android and trimmed to what this needs.
**This is not an official COLMAP project.**

## How fast and how exact

| On a POCO F7, 1080p | Time | Peak memory | Median error |
|---|---|---|---|
| 300 images | 6.8 min | 2.28 GB | 0.024°, 0.62 mm |
| 300 images, CPU only | 10.4 min | 2.36 GB | 0.022°, 0.81 mm |
| 300 images, `first_octave=0` | 2.9 min | 0.64 GB | 0.037°, 1.83 mm |

Measured with version 0.1.0 on rendered images of a room ([study](docs/study/RESULTS.md)). Other phones have different speeds.

**Real video is harder.** On two drone flights over an indoor floor, checked against motion capture on a computer, the positions
were within about 2 to 3 cm (median) with 240 images. Two things went wrong there:

- **Repeating patterns.** On a floor of equal mats, whole groups of images were placed one mat too far when the images were few
  and far apart. Nothing in the report shows this.
- **Broken paths.** One flight came out in two pieces, with 165 of 240 images in the larger one. With rough start poses all
  240 were placed, though a few of them more than 10 cm off.

## Which way to run it

| You have | Use |
|---|---|
| A video, 200 to 300 images | The default |
| Rough poses of any kind | `priors`: they help to pick image pairs |
| Good rough poses of 30 to 100 images | `mapper=given_poses`: refines them, without searching for the poses |

Rough poses can come from [loopmap-android](https://github.com/nicholaslu/loopmap-android), a neural network that copes better with
repeating patterns. Inside an app, both steps together took 1.9 minutes on a POCO F7 and 4.2 minutes on a Pixel 7a, for 60 images at
1080p. Its licence allows only noncommercial research; this library does not need it.

## Use it in an app

Add `colmap-android.aar` and call `sfm.engine.SfmNative` on a worker thread:

```kotlin
val job = SfmNative.create()
val code = SfmNative.run(job, options) { stage, fraction, message -> /* progress */ }  // blocks for minutes
if (code != SfmNative.OK) Log.e(TAG, SfmNative.lastError(job))
SfmNative.destroy(job)
```

`options` is text, one `key=value` per line.

- **Input:** a folder of JPEGs from one camera, named `<time stamp in ns>.jpg`, and the camera's intrinsics (OpenCV model).
- **Output:** `images.txt`, one pose per image in COLMAP's text format (world-to-camera, OpenCV axes), and `report.json`. The scale
  is not metric.
- `focal_check=1` also estimates the focal length, to notice wrong intrinsics.

[docs/integration.md](docs/integration.md) has a full example and what to watch for: memory, its own process, cancelling, licences.

## Build

**On macOS only**, with JDK 17 and the Android SDK (NDK 27.3.13750724, CMake 3.31.6, build-tools 35.0.0, platform 35) and a few GB of
disk space:

```bash
./build_android.sh
```

This downloads the pinned sources (SHA-256 checked), builds everything, checks the result and writes it to `out/`:

| Output | What it is |
|---|---|
| `colmap-android.aar` | The library for an app: `.so`, Kotlin class, R8 rules, licence texts |
| `arm64-v8a/libcolmap_android.so` | The library on its own |
| `arm64-v8a/sfm_cli` | Command-line program for `adb shell` |
| `colmap-android-test.apk` | Test app |

`python3 tests/test_tools.py` tests the tools (needs numpy), and `tests/phone_test.sh` the library on a phone over `adb`, without
installing anything.

## Status

A research project, made for calibrating drone cameras. It has run on two phones, a POCO F7 and a Pixel 7a. Bug reports are welcome,
but there is no guaranteed support. The history is in [CHANGELOG.md](CHANGELOG.md).

## Licence and citation

[Apache License 2.0](LICENSE). The COLMAP patch and the GPU shaders are derived from COLMAP and VLFeat and keep their BSD licences;
see [NOTICE](NOTICE). [LICENSES.md](LICENSES.md) lists everything that is linked in, with no GPL or LGPL code. An app that uses the
library must ship `THIRD_PARTY_NOTICES.txt`.

If you use this for research, please cite COLMAP:

```bibtex
@inproceedings{schoenberger2016sfm,
  author    = {Sch\"{o}nberger, Johannes Lutz and Frahm, Jan-Michael},
  title     = {Structure-from-Motion Revisited},
  booktitle = {Conference on Computer Vision and Pattern Recognition (CVPR)},
  year      = {2016},
}
```
