# Stage 3: CLI on the phone, compared with the desktop

All numbers measured on 2026-12-20.

## Setup

| | |
|---|---|
| Device | POCO F7 (25053PC47G), Snapdragon 8s Gen 4 (SM8735), 8 cores, 11.5 GB RAM (6.1 GB available) |
| OS | Android 17 (API 37), HyperOS `OS4.0.2.0.XOLMIXM`, 4 KB pages |
| Power / temp | on charger, battery 100 %, battery 22.0 °C at start |
| Binary | `out/arm64-v8a/libsfm.so` sha256 `323b5326…bf361fb9`, `sfm_cli` sha256 `64e2be2d…27477e80` |
| How | `tools/phone_run.sh` (adb shell, `/data/local/tmp/sfm` only; nothing installed) |
| Options | `overlap=100 loop_max=0 seed=1` (all pairs), `pixel_origin=opencv`, other options at their defaults; same as the desktop runs in `stage1_rerun.md` |
| Threads | phone 8 (all cores), desktop 10 (Apple M4 Mac, 16 GB) |
| Data | the five ETH3D sets from Stage 1 (resized to 1080 px high, distortion added) |

The phone runs were not throttled: the Android thermal status stayed at 0 (none) in all 51 samples, and the hottest skin sensor reached 40.5 °C.

## Accuracy

The **vs GT** columns show the error of each pose after a sim3 alignment to ETH3D ground truth. The **phone vs desktop** columns compare the phone poses with the desktop poses from the same options. Positions in those columns are converted to metres with the desktop-to-GT scale.

| Scene | Mapper | Registered | Models | Reproj px | Phone vs GT, median/max | Desktop vs GT, median | Phone vs desktop, median/max |
|---|---|---|---|---|---|---|---|
| office | incremental | 26/26 | 2 (6, 26)* | 0.447 | 0.152°/1.57°, 3.0/58.8 mm | 0.149°, 3.8 mm | 0.029°/0.03°, 1.1/2.8 mm |
| office | global | 26/26 | 1 | 0.477 | 0.089°/0.41°, 2.3/11.7 mm | 0.089°, 2.3 mm | 0.001°/0.01°, 0.0/0.2 mm |
| kicker | incremental | 30/31 | 1 | 0.389 | 0.092°/0.24°, 3.1/14.9 mm | 0.295°, 144.8 mm (4 images wrong) | 0.315°/18.6°, 129/1389 mm |
| kicker | global | 30/31 | 1 | 0.416 | 0.041°/0.11°, 1.6/8.5 mm | 0.042°, 1.6 mm | 0.010°/0.07°, 0.4/6.2 mm |
| delivery_area | incremental | 44/44 | 1 | 0.302 | 0.038°/0.06°, 4.8/8.6 mm | 0.037°, 4.7 mm | 0.002°/0.00°, 0.1/0.5 mm |
| delivery_area | global | 44/44 | 1 | 0.306 | 0.041°/0.08°, 4.1/8.5 mm | 0.043°, 4.1 mm | 0.001°/0.00°, 0.1/0.2 mm |
| relief | incremental | 31/31 | 1 | 0.293 | 0.030°/0.11°, 1.7/9.9 mm | 0.029°, 1.8 mm | 0.003°/0.01°, 0.1/0.5 mm |
| relief | global | 31/31 | 1 | 0.348 | **1.60°/88.7°, 80.5/1279 mm (failed)** | 170.9° (failed) | 173° (both wrong, differently) |
| pipes | incremental | 14/14 | 1 | 0.335 | 0.078°/0.12°, 2.6/5.6 mm | 0.116°, 3.0 mm | 0.065°/0.09°, 0.7/2.5 mm |
| pipes | global | 14/14 | 1 | 0.385 | 0.039°/0.09°, 1.7/3.7 mm | 0.040°, 1.7 mm | 0.002°/0.00°, 0.1/0.1 mm |

\* COLMAP's incremental mapper also built a separate 6-image model from images that are all in the 26-image model. The desktop run did the same. `images.txt` holds the largest model.

### What this shows

- **The phone build gives the same answers as the desktop build.** On 8 of 10 runs, phone and desktop poses agree to 0.07° and 6 mm or better. The poses are not bit-identical: the thread counts differ (8 vs 10) and COLMAP's parallel RANSAC and matching are not deterministic across thread counts.
- **Kicker, incremental: the phone run is correct and the desktop seed-1 run is not.** The desktop run put 4 images about 18° off (see `stage1_rerun.md`, where seeds 2–4 were correct). This is the same run-to-run fragility as before, not a phone defect. Kicker has many repeated textures and only 31 photos, taken far apart.
- **The global mapper still fails on relief**, as on the desktop with every seed. Incremental stays the default.
- **Incremental mapper against the room-scale target** (median ≤ 0.2° and ≤ 10 mm): all five scenes pass on the phone. Kicker registered 30/31 (96.8 %).

## Time and memory on the phone

All pairs are matched (`overlap=100`), so these times are not comparable with Stage 4's sequential matching.

| Scene | Images | Mapper | Features s | Matching s | Mapping s | Total s | Desktop total s | Phone / desktop | Peak RSS MB |
|---|---|---|---|---|---|---|---|---|---|
| office | 26 | incremental | 14.8 | 2.8 | 1.0 | 18.7 | 7.7 | 2.4× | 1988 |
| office | 26 | global | 15.6 | 3.0 | 1.8 | 20.5 | 8.1 | 2.5× | 1989 |
| kicker | 31 | incremental | 21.0 | 21.3 | 18.1 | 60.5 | 21.1 | 2.9× | 1994 |
| kicker | 31 | global | 21.0 | 21.1 | 10.5 | 52.7 | 16.0 | 3.3× | 1995 |
| delivery_area | 44 | incremental | 30.0 | 49.6 | 12.9 | 92.7 | 25.8 | 3.6× | 1994 |
| delivery_area | 44 | global | 32.6 | 49.8 | 20.7 | 103.3 | 26.2 | 3.9× | 1993 |
| relief | 31 | incremental | 24.8 | 34.4 | 24.5 | 84.0 | 21.7 | 3.9× | 1999 |
| relief | 31 | global | 24.6 | 34.4 | 27.1 | 86.3 | 20.2 | 4.3× | 1999 |
| pipes | 14 | incremental | 8.8 | 3.2 | 1.4 | 13.5 | 5.4 | 2.5× | 1984 |
| pipes | 14 | global | 9.0 | 3.4 | 1.8 | 14.3 | 5.4 | 2.6× | 1984 |

Peak memory is about 2.0 GB on every scene. It is set by SIFT extraction: 4 threads, each with an upsampled (`first_octave=-1`) 1080p image pyramid. The scenes are too small for the reconstruction to add much.

## Verdict

Stage 3 passes. The library runs as a plain arm64 process on the phone and needs nothing on the phone beyond the two pushed files. Its poses match the desktop build's, and its accuracy against ground truth meets the target on every scene with the incremental mapper. On these sets the phone takes 2.4–4.3× as long as the desktop Mac.
