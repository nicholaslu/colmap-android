# Using the library in an app

## Add it

Copy `out/colmap-android.aar` into the app, for example to `app/libs/`:

```groovy
android {
    defaultConfig { ndk { abiFilters "arm64-v8a" } }
    packagingOptions { jniLibs { keepDebugSymbols += "**/libcolmap_android.so" } } // already stripped
}
dependencies {
    implementation files("libs/colmap-android.aar")
}
```

The AAR adds no `libc++_shared.so` and no OpenCV, and the library hides everything but its own
functions. That is meant to let it load beside other native libraries that bring their own C++
runtime. **Loading it in the same app as the DJI SDK or ROS 2 has not been tested.**

## Run a job

`SfmNative.run()` blocks for minutes, so call it from a worker thread:

```kotlin
val options = """
    image_dir=${images.absolutePath}
    output_dir=${output.absolutePath}
    fx=$fx
    fy=$fy
    cx=$cx
    cy=$cy
    k1=$k1
    k2=$k2
    p1=$p1
    p2=$p2
    k3=$k3
    gpu=1
""".trimIndent()

val job = SfmNative.create()
val code = SfmNative.run(job, options) { stage, fraction, message ->
    // at most about 5 times a second, on this thread; stage indexes SfmNative.STAGES
}
val report = SfmNative.report(job)     // JSON, also in output_dir/report.json
val error = SfmNative.lastError(job)
SfmNative.destroy(job)
```

`cx` and `cy` are as OpenCV gives them (the first pixel's centre is 0). All options are described
in [`sfm_api.h`](../native/include/sfm_api.h).

| Code | Meaning |
|---|---|
| `OK` | Done: read `images.txt` |
| `ERR_ARGS` | An option is missing or wrong |
| `ERR_INPUT` | No usable images, or an unreadable priors file |
| `ERR_FAILED` | No model could be reconstructed, or an error in COLMAP |
| `ERR_CANCELLED` | `cancel()` was called |
| `ERR_INTERNAL` | Unexpected error, or the job is already running |

To cancel, call `SfmNative.cancel(job)` from any thread. Measured: 2 to 3 s while finding features,
under 1 s in mapping (7.5 s with `mapper=global`).

## Run it safely

[`SfmService.kt`](../android/test-app/src/main/java/sfm/engine/test/SfmService.kt) in the test app
does all of this and is a good starting point.

- **Its own process** (`android:process=":sfm"`). A job uses about 2.5 GB, so Android may kill it;
  in its own process, that doesn't take the app down. Bind to the service to notice when it dies.
- **A foreground service** of type `dataSync`, with a partial wake lock, so it keeps running with
  the screen off. Android 15 limits this type to 6 hours a day.
- **Not during a flight.** It uses every core for minutes.

If memory or time is short, `first_octave=0` took 2.9 min and 0.64 GB for 300 images, with about
twice the error (0.037°, 1.83 mm).

## Start from poses you already have

If another method gives rough poses quickly, `mapper=given_poses` refines them instead of searching for
the poses. It triangulates points, then adjusts points and poses in several rounds, from coarse to fine.

```
mapper=given_poses
priors=/path/to/rough/images.txt
```

- `priors` is a COLMAP `images.txt` (world-to-camera, OpenCV axes) with the same file names as in
  `image_dir`. The scale is free; the result keeps about the scale and frame of the start.
- The poses may come from undistorted images: they are the same for the original ones, as long as the
  undistortion did not rotate the view. `image_dir` gets the originals, with their intrinsics.
- By default every image is matched with every other, which suits up to about 100 images. For more, set
  `overlap`; on repetitive scenes that cost accuracy in our tests.
- Images without a pose, or with one that does not fit, are placed from the others.
- Only the 6,000 largest features of an image are matched. `match_features` changes that. On the four
  sets we compared, 4,000 and 8,000 were as exact, and 2,500 was less exact.
- An image that overlaps with only one other keeps its distance to that one from the start, because
  matches cannot measure it. `distance_from_start` in `report.json` lists such images.

**Look at `given_poses` in `report.json` before using the poses.** If `looks_wrong` is true, don't use them.
`doubtful_images` lists single images that disagree with their neighbours, or have too few matches to
tell. The reprojection error can be excellent with completely wrong start poses.

The check is not perfect. In 60 tests with deliberately wrong starts, 3 results had 1 to 4 images more than
10 cm off and nothing in `doubtful_images`. In all three, at least a quarter of the images were in
`placed_anew`, so treat more than a fifth there as a reason for doubt too.

## Check the result

## Checking the focal length

The poses are always found with the intrinsics you give. With `focal_check=1` the library then also
estimates the focal length from the images, for any mapper, and writes it to `report.json`:

```json
"focal_check": {"ratio": 1.0302, "first_half": 1.0365, "second_half": 1.0209, "images": 50, "reprojection_error_px": 0.280}
```

`ratio` is the focal length that fits best, divided by the given one. `first_half` and `second_half` are
the same from only the first and the last half of the images (by name); 0 means that it could not be
calculated. If they differ much, the images don't tell the focal length, for example when every camera
looks straight at a flat floor. Lens distortion and principal point are taken as given. The poses in
`images.txt` are not changed. There is no `focal_check` with fewer than 20 placed images.

Good numbers in `report.json` don't prove that the poses are right. With few, widely spaced
images, a run placed 4 of 31 images about 18° off, and neither the image count nor the reprojection
error showed it. Compare the poses with something independent, such as motion capture.

## Licences

The AAR brings the licence texts as the asset `colmap-android/THIRD_PARTY_NOTICES.txt`. Show them
in the app's licences screen.
