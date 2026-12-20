# Stage 4: 300 ordered 1080p images on the phone

All numbers below were measured on 2026-12-20 on the POCO F7, except the desktop columns, which come from `stage4_desktop_reference.md`.

## Setup

| | |
|---|---|
| Device | POCO F7 (25053PC47G), SM8735, 8 cores, Android 17, HyperOS OS4.0.2.0; on the charger, battery 100 %, battery 32.8–33.9 °C at the start of each run |
| Library | same `libsfm.so` as Stage 3 (sha256 `323b5326…bf361fb9`), run by `sfm_cli` through `tools/phone_run.sh` |
| Data | `room300`: 300 synthetic 1920×1080 JPEGs of a 7×5×3 m room, a 2-minute drone-like flight (1.25 laps), FULL_OPENCV distortion, exact ground truth (Blender render; see `stage4_desktop_reference.md`) |
| Pairs | each image with its next 10 (2,945 pairs) + loop-closing pairs: 77 from the image order (no priors) or 73 chosen from the approximate poses (priors) |
| Priors | `priors_noisy.txt`: GT + 0.15 m noise + 0.28 m drift + 2° attitude noise. Used only to choose loop pairs; never held fixed |
| Threads | 8 (all cores); SIFT extraction 4 threads (default) |
| Sequence | The six runs ran back to back from 12:17 to 13:23, with a 3-minute pause between runs. The phone was not cooled in between. |

## Results

Accuracy is measured against ground truth after a sim3 alignment that uses all registered images, with no outlier rejection.

| Run | Registered | Models | Rot median / max (°) | Pos median / max (mm) | Reproj (px) | Features (s) | Matching (s) | Mapping (s) | **Total** | **Peak RSS (MB)** | Max thermal status / skin |
|---|---|---|---|---|---|---|---|---|---|---|---|
| incremental, no priors (default) | 300/300 | 1 | 0.025 / 0.066 | 0.74 / 2.35 | 0.284 | 202 | 107 | 348 | **658 s (11.0 min)** | **2357** | 0 / 43.5 °C |
| incremental, priors | 300/300 | 1 | 0.012 / 0.032 | 0.29 / 0.75 | 0.293 | 207 | 108 | 352 | **668 s (11.1 min)** | **2363** | 0 / 43.9 °C |
| global, no priors | 300/300 | 1 | 0.015 / 0.062 | 0.56 / 1.64 | 0.308 | 209 | 112 | 336 | **658 s (11.0 min)** | **2548** | 0 / 43.7 °C |
| global, priors | 300/300 | 1 | 0.009 / 0.023 | 0.27 / 0.66 | 0.312 | 215 | 111 | 367 | **694 s (11.6 min)** | **2500** | 0 / 43.9 °C |
| incremental, `first_octave=0` | 300/300 | 1 | 0.037 / 0.143 | 1.83 / 6.98 | 0.367 | 50 | 26 | 100 | **176 s (2.9 min)** | **644** | 0 / 41.8 °C |
| global, `first_octave=0` | 300/300 | 1 | 0.068 / 0.139 | 2.18 / 10.44 | 0.372 | 48 | 26 | 108 | **183 s (3.0 min)** | **929** | 0 / 40.9 °C |

Thermal status is Android's `PowerManager` thermal status: 0 means none. It was sampled every 10 s. Skin is the hottest skin sensor that `dumpsys thermalservice` reports.

### Phone vs desktop (same options, Apple M4, 10 threads)

| Run | Phone vs desktop poses, median / max | Desktop total | Phone / desktop time | Desktop peak MB |
|---|---|---|---|---|
| incremental, no priors | 0.002° / 0.012°, 0.10 / 0.29 mm | 197 s | 3.3× | 2711 |
| incremental, priors | 0.001° / 0.004°, 0.03 / 0.12 mm | 194 s | 3.4× | 2722 |
| global, no priors | 0.001° / 0.002°, 0.03 / 0.09 mm | 173 s | 3.8× | 2832 |
| global, priors | 0.001° / 0.002°, 0.02 / 0.05 mm | 174 s | 4.0× | 2829 |
| incremental, `first_octave=0` | 0.005° / 0.012°, 0.29 / 0.61 mm | 56 s | 3.1× | 869 |
| global, `first_octave=0` | 0.003° / 0.026°, 0.09 / 0.73 mm | 47 s | 3.9× | 1054 |

Phone peak memory is 0.3 GB lower than the desktop's. The cause has not been measured; the thread counts (8 vs 10) are the likely reason.

## Targets

| Target | Default run (incremental, no priors) | Status |
|---|---|---|
| ≥ 95 % registered | 300/300 (100 %) | met (all six runs) |
| single model | 1 | met (all six runs) |
| median rotation ≤ 0.2° after sim3 | 0.025° | met (all six runs; worst 0.068°) |
| median position ≤ 10 mm after sim3 | 0.74 mm | met (all six runs; worst 2.18 mm) |
| 300 images ≤ 30 min | 11.0 min | met (all six runs; worst 11.6 min) |
| peak memory < 3 GB | 2.36 GB | met (all six runs; worst 2.55 GB) |
| no crash or thermal shutdown | rc 0, thermal status 0, max skin 43.5 °C | met (all six runs, 66 min back to back) |

## What this does not show

- **These are clean renders.** There is no motion blur, rolling shutter, sensor noise, JPEG artefacts from a real encoder, or changing exposure. Real drone frames will produce fewer and noisier features. Expect lower accuracy than these numbers and a different speed. The accuracy margin is large: the default run is 8× below the rotation target and 13× below the position target. That margin still has to be checked on real flights.
- **Memory headroom with default SIFT is about 0.45 GB** below 3 GB. Real images with more texture produce up to `max_features` = 8192 features per image either way, so the extraction peak should not grow much. Matching and mapping hold more data when images have more features, which is an estimate, not a measurement. `first_octave=0` gives a 4× margin (0.64 GB) at about 2.5× the error, still well inside the targets on this data.
- **The phone was on the charger.** On battery, HyperOS may cap CPU clocks; that has not been measured here.

## Recommended setting

Keep `mapper=incremental` and pass the approximate poses as priors when they exist: on the phone this gave 0.012° / 0.29 mm in 11.1 min and 2.36 GB. The global mapper is no better here and failed on one ETH3D scene (Stages 1 and 3). If memory or time on real footage gets tight, set `first_octave=0`: 2.9 min and 0.64 GB.
