# Speeding up the pipeline: GPU SIFT and faster mapping

Follow-up to `gpu_exploration.md`. Measured on the POCO F7 (Adreno 825, Vulkan 1.3.284) on 2026-12-20, on the charger, with the room300 set (300 frames, 1920×1080, next 10 + loop pairs, incremental mapper, no priors). Every number is measured unless it is marked as an **estimate**.

## 1. SIFT scale space on the GPU (`gpu=1`)

### What runs where

COLMAP's CPU SIFT (VLFeat) spent 84 % of its time building the scale space: the Gaussian pyramid (74 %) and the gradient images (11 %), single thread, one frame. That part now runs as Vulkan compute shaders inside `libsfm.so`. Detection, orientation and descriptors stay in VLFeat on the CPU and read the GPU's results directly.

| Step | Where | Notes |
|---|---|---|
| 2× upsampling (first octave −1), base smoothing, 5 blur levels per octave, 2× downsampling | GPU (`native/shaders/ss_*.comp`) | VLFeat's kernels and border rules, same coefficients |
| Gradient magnitude and angle per level | GPU (`ss_grad.comp`) | VLFeat's fast `atan2`/`sqrt` approximations, ported bit for bit |
| DoG, keypoint detection and refinement, orientation, descriptors | CPU (VLFeat, unchanged) | reads the GPU's levels and gradients through host-cached, mapped memory |

Implementation notes:
- **No new dependency.** `libvulkan.so` is opened with `dlopen` at run time, so `NEEDED` is still only `liblog`, `libm`, `libdl` and `libc`, and the library still loads on a device without Vulkan. Shaders are compiled at build time by the NDK's `glslc` into C arrays. Symbol and 16 KB alignment checks pass unchanged.
- **Hook into COLMAP.** The patch adds a small scale-space hook to COLMAP's `SiftCPUFeatureExtractor` (`SetSiftScaleSpaceHookFactory`). Without the hook, COLMAP behaves exactly as before.
- **CPU fallback per image.** If Vulkan is missing, the driver fails, or a configuration isn't supported (for example a custom octave range), that image goes through VLFeat on the CPU. `report.json` → `gpu` counts octaves done on each side and the errors.
- **Off by default.** `gpu=1` turns it on. Both the CLI and the app's `options_extra.txt` accept it.

### Same features as the CPU

The GPU differs from VLFeat only in floating-point rounding. VLFeat's blur is a fused multiply-add per tap; the Adreno compiler doesn't fuse, so pyramid values differ by about 1 ulp (57 % of pixels identical, max difference 3·10⁻⁷). Per image (`vk_bench siftcmp`):

| | Keypoints GPU / CPU | Descriptors identical after COLMAP's uint8 quantisation | Mean L1 difference of the rest |
|---|---|---|---|
| `first_octave=-1` | 4346 / 4345 | 4775 of 5011 | 0.053 |
| `first_octave=0` | 1726 / 1726 | 1841 of 1961 | – |

### Speed

Benchmark, one 1920×1080 frame (`vk_bench siftprof`), images per second:

| | CPU VLFeat | GPU scale space | Speed-up |
|---|---|---|---|
| `first_octave=-1`, 4 threads | 1.21 | 5.08 | 4.2× |
| `first_octave=-1`, 6 threads | – | 5.9–6.1 | – |
| `first_octave=0`, 4 threads | 5.41 | 14.1 | 2.6× |

Full 300-image run on the phone (`work/runs/phone/room300_inc_gpu`):

| | CPU SIFT (Stage 4) | GPU SIFT (`gpu=1`) |
|---|---|---|
| Registered | 300/300, 1 model | 300/300, 1 model |
| Median rot / pos after sim3 | 0.025° / 0.74 mm | 0.025° / 0.62 mm |
| Max rot / pos | 0.066° / 2.35 mm | 0.060° / 1.84 mm |
| Features stage | 202 s | **36.6 s** |
| Total | 658 s (11.0 min) | 451 s (7.5 min) |
| Peak memory (process RSS, includes GPU buffers) | 2.36 GB | 2.28 GB |

On Android the GPU's buffers are ordinary process memory: `dumpsys meminfo` counts them as "Graphics" inside the process RSS. The peak above is therefore the real total. The Vulkan buffers peaked at 1.68 GB (4 images in flight at `first_octave=-1`), in place of the CPU pyramids they replace.

With the scale space on the GPU, what's left of SIFT is descriptors (about half) and detection on the CPU. Features are now 8 % of the job, so the next gains have to come from mapping and matching.

## 2. Mapping

### Where the time went

With `profile=1` the library writes every Ceres solver report to `sfm.log`. `tools/mapping_profile.py` and `tools/ba_overhead.py` split the log by phase. Baseline with GPU SIFT and COLMAP's default mapper settings: mapping took 346 s.

| Part of mapping (baseline) | Time |
|---|---|
| Local bundle adjustment, 596 solves (2 per new image) | 102 s in Ceres + 35 s building the problems |
| Global bundle adjustment, 44 solves | 117 s in Ceres (of which 49 s Ceres preprocessing) + 22 s building the problems |
| After each BA: problem teardown, triangulation, filtering, next image's 2D–3D search | about 50 s |
| Pose estimation of new images (RANSAC PnP) | about 11 s |

Two findings drove the changes:
- **Ceres searched for the Schur elimination order on every solve.** That accounted for most of its "preprocessing" time in the big global solves. In bundle adjustment the answer is always "points first", so it can be passed in directly.
- **Building a Ceres problem cost a third as much as solving it.** Per observation, Ceres inserts the cost function into a `std::map` (to know what to delete later) and runs safety checks. With up to 1 million observations per global BA this adds up.

GPU bundle adjustment was considered and rejected: Ceres has no Vulkan backend, the phone GPU shares the CPU's memory bandwidth, and the iterative solvers GPUs rely on converge badly here (experiment E4 below).

### Experiments (room300, `gpu=1`, `profile=1`, each change added to the previous one)

The phone's speed depends on its temperature: a run started warm (40 °C skin) was 16 % slower in matching, which none of these changes touch. E3, E5, E6 and E7 were therefore started only once the skin temperature was below 34 °C. E1–E4 started at 33–36 °C.

| Run | Change | Mapping | Total | Median rot / pos | Max rot / pos |
|---|---|---|---|---|---|
| baseline | COLMAP defaults | 345.6 s | 484.8 s | 0.025° / 0.60 mm | 0.061° / 1.91 mm |
| E1 | points-first Schur ordering (`ba_points_first`) | 313.8 s | 454.1 s | 0.025° / 0.60 mm | 0.055° / 1.83 mm |
| E2 | + multi-thread solves from 5,000 residuals (COLMAP: 50,000) | 306.4 s | 450.1 s | 0.025° / 0.63 mm | 0.061° / 1.96 mm |
| E3 | + dense Schur up to 400 images (COLMAP: 50) | 301.9 s | 448.3 s | 0.025° / 0.60 mm | 0.059° / 1.83 mm |
| E4 | E2 + iterative Schur from 100 images | **1746.0 s** | 1895.3 s | 0.024° / 0.61 mm | 0.061° / 2.03 mm |
| E5 | E3 + fast problem build (`ba_fast_build`, a COLMAP patch) | 277.4 s | 422.8 s | 0.025° / 0.60 mm | 0.060° / 1.90 mm |
| E6 | + global BA each 25 % growth (COLMAP: 10 %) | 224.1 s | 369.5 s | 0.025° / 0.66 mm | 0.061° / 2.20 mm |
| E7 | + one local BA pass per image (COLMAP: 2) | **192.3 s** | **339.1 s** | 0.027° / 0.61 mm | 0.058° / 2.03 mm |

All runs registered 300/300 images in 1 model, with 0.28 px reprojection error. A first E3 run, started at 35.6 °C, gave 293.9 s.

- **E1–E3 and E5 don't change the maths**: same cost function, same solver type family, same stopping rules. They change how the problem is handed to Ceres. Together: 346 → 277 s.
- **E4, the iterative solver, is rejected.** Its 15 global solves took 1,416 s, 1,271 s of it in the linear solver: about 2 s per Levenberg–Marquardt iteration against about 0.25 s for the direct dense solver, because preconditioned conjugate gradients converge slowly on this problem. This is also the kind of solver a GPU implementation would have to use.
- **E6 and E7 change COLMAP's schedule**: fewer global BAs, and one local BA pass per new image instead of two. On room300 they save another 85 s with the same accuracy, but on real images they cost accuracy (ETH3D below). **They are not the default**; they stay available as options.
- **Global mapper:** the solver settings don't help it. Mapping took 350.7 s, against 335.7 s for the earlier CPU-SIFT run; the difference is within run-to-run variation. Its time goes to rotation averaging and global positioning, not bundle adjustment. Accuracy 0.015° / 0.55 mm median, peak 2.58 GB.

### What the patch adds to COLMAP (`patches/colmap-4.2.1-android.patch`)

- `CeresSolverTuning` (`SetCeresSolverTuning`): process-wide overrides of the solver heuristics in `CeresBundleAdjustmentOptions::CreateSolverOptions`, plus the points-first ordering. It falls back to Ceres' own search if any residual touches two points, for example with extra residual types. With the default value, COLMAP behaves exactly as before.
- `fast_problem_build`: the default bundle adjuster keeps its cost functions in a vector that lives as long as the `ceres::Problem` (it is released by the problem's deleter), instead of Ceres' per-residual reference-count map, and sets `disable_all_safety_checks`. COLMAP never adds the same parameter block twice to one residual, which is what those checks look for. The pose-prior adjuster registers its prior cost functions the same way.

### Validation on real images (ETH3D, phone, incremental, all pairs)

Same five scenes and settings as Stages 1–3; ETH3D's ground truth, sim3-aligned. "Before" is the Stage 3 phone run with COLMAP's settings and CPU SIFT.

| Scene | Before: median rot / pos (max pos) | Solver changes only (the new default), CPU SIFT | Solver + faster schedule, CPU SIFT | Solver + faster schedule, GPU SIFT |
|---|---|---|---|---|
| office (26) | 0.152° / 3.0 mm (58.8 mm) | 0.142° / 3.0 mm (19.9 mm) | 0.132° / 3.2 mm (58.5 mm) | 0.148° / 2.6 mm (20.1 mm) |
| kicker (31) | 0.092° / 3.1 mm (14.9 mm) | 0.064° / 2.0 mm (5.3 mm) | **0.127° / 6.6 mm (47.9 mm)** | 0.025° / 1.9 mm (14.4 mm) |
| delivery_area (44) | 0.038° / 4.8 mm (8.6 mm) | 0.038° / 4.8 mm (8.6 mm) | 0.040° / 4.8 mm (8.6 mm) | 0.043° / 5.0 mm (9.1 mm) |
| relief (31) | 0.030° / 1.7 mm (9.9 mm) | 0.030° / 1.7 mm (9.9 mm) | **0.071° / 2.0 mm (17.2 mm)** | **0.074° / 2.0 mm (16.6 mm)** |
| pipes (14) | 0.078° / 2.6 mm (5.6 mm) | 0.078° / 2.6 mm (5.6 mm) | 0.078° / 2.6 mm (5.6 mm) | 0.093° / 2.9 mm (6.4 mm) |

Registered images and model counts were the same in every column: 26/26, 30/31, 44/44, 31/31, 14/14.

- **The solver changes reproduce the old results** on delivery_area, relief and pipes to the printed digit. On office and kicker, whose results vary from run to run (Stage 1), they came out slightly better.
- **The faster schedule doubled the rotation error on relief** (0.030° → 0.071–0.074°, with CPU or GPU SIFT). On kicker it raised the CPU run's maximum position error to 48 mm. Everything is still inside the targets, but the schedule is the cause: solver-only runs don't show it. So the defaults keep COLMAP's schedule.
- **GPU SIFT on ETH3D:** same registrations. Accuracy moved both ways (kicker better, relief and pipes slightly worse), within the variation already seen between runs of the same configuration. Features were 2.9–3.3× faster on these 14–44-image scenes (same settings otherwise) (for example delivery_area 24.8 s → 8.1 s).

## 3. Final library (`3f126446…`), room300, default settings

The current library, `6b0ad905…`, only changes how peak memory is measured (per job; `stage5_app.md`, section 8). Its regression run on 2026-12-21 (`gpu=1`, CLI) matched: 300/300 in 1 model, 0.024° / 0.58 mm vs GT, 0.0013° / 0.12 mm vs the `3f126446…` run, peak 2,279.5 MB, total 386 s.

Each run was started below 34 °C skin temperature. Thermal status stayed 0.

| | Stage 4 library, CPU | Final, CPU only (default) | Final, `gpu=1` | Final, `gpu=1` + faster schedule (not default) |
|---|---|---|---|---|
| Registered | 300/300, 1 model | 300/300, 1 model | 300/300, 1 model | 300/300, 1 model |
| Median rot / pos | 0.025° / 0.74 mm | 0.022° / 0.81 mm | 0.024° / 0.62 mm | 0.026° / 0.61 mm |
| Max rot / pos | 0.066° / 2.35 mm | 0.064° / 2.39 mm | 0.061° / 1.93 mm | 0.057° / 2.02 mm |
| Features | 202 s | 214 s | 39 s | 39 s |
| Matching | 107 s | 110 s | 102 s | 102 s |
| Mapping | 348 s | 299 s | 265 s | 182 s |
| Total | 658 s (11.0 min) | 624 s (10.4 min) | 407 s (6.8 min) | 324 s (5.4 min) |
| Peak memory | 2.36 GB | 2.36 GB | 2.28 GB | 2.28 GB |

The CPU-only run's mapping (299 s) is slower than the GPU run's (265 s) with the same mapping settings. It ran right after the GPU run, and its 214 s of CPU SIFT heated the phone (skin 43.9 °C by the end against 42.3 °C). Mapping on a cool phone with these settings measured 277 s (E5).

## 4. What's left

- **Matching (about 100 s) is now the second-largest stage.** The GPU didn't help it (`gpu_exploration.md`). Options, not measured: fewer sequential pairs (`overlap`), or fewer features per image.
- **Mapping:** local bundle adjustment and the work around it (triangulation, filtering) dominate. The faster schedule is the remaining big lever, at some accuracy cost on real images.
- **`first_octave=0`** remains the largest single lever (Stage 4: 2.9 min, 0.64 GB, still inside the targets). It wasn't re-measured with the final library.
- **Tested in the app on 2026-12-21:** `gpu=1` with the screen off (426 s), `gpu=0` (564 s), and cancel during mapping (under 0.5 s). Poses matched the CLI runs (`stage5_app.md`, section 7).
- **Test on real flights first.** As in `RESULTS.md`, none of this replaces a check on real drone footage.
