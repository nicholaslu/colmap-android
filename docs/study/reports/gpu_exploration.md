# GPU acceleration on Android: exploration

This is separate from the library: `libsfm.so` stays CPU-only. The benchmark `vk_bench` (`gpu/`, built by `./build_android.sh gpu`) measures the two stages that suit a GPU. It ran on the POCO F7 on 2026-12-20, on the charger, between Stage 5 runs. Every number is measured unless it is marked as an **estimate**.

## Which API

| API | On the POCO F7 | On Android in general |
|---|---|---|
| **Vulkan compute** | Vulkan 1.3.284, Adreno 825, subgroup 64, 32 KB shared memory per workgroup, fp16 and int8 in shaders | `libvulkan.so` is an NDK library (API 24+). Vulkan 1.1 is required on 64-bit devices that launch with Android 10 or later. Older devices, within your minSdk 26, may have no Vulkan driver, so a GPU path would need a CPU fallback. |
| OpenCL | Qualcomm ships a vendor `libOpenCL.so`, but it isn't in the NDK. | Not part of Android. Apps can't rely on it, and on some devices apps are blocked from loading vendor libraries. |
| CUDA (COLMAP's GPU path) | – | Not available on Android. |

So Vulkan is the only portable choice. COLMAP's own GPU code (SiftGPU, CUDA matcher, CUDA bundle adjustment) can't be reused. Every GPU stage has to be written again as Vulkan compute shaders.

## What was built

- `match.comp`: brute-force descriptor matching. Dot products as a tiled 64×64 GEMM, then the best two matches per query for Lowe's ratio test. fp32 and fp16 variants.
- `blur.comp`, `dog.comp`: the SIFT scale space. A separable Gaussian blur per level, the difference of Gaussians, 2× downsampling per octave and the 2× upsampled first octave. Sizes and sigmas are the same as VLFeat's, which COLMAP uses.
- Not ported: keypoint detection and refinement, orientation, descriptors, geometric verification (RANSAC), bundle adjustment.

## Matching (per image pair)

These are real descriptors from two room300 frames; "8192" pads them to COLMAP's maximum of 8192 features. CPU numbers use 8 threads. Times are medians of 5 repetitions after one warm-up.

| Descriptors | GPU fp32 | GPU fp16 | CPU exact (BLAS) | CPU, COLMAP default: faiss IVF-SQ8 search (+ index build) | Matches GPU / exact / IVF |
|---|---|---|---|---|---|
| 5,084 × 5,175 (`first_octave=-1`) | 0.102 s | 0.100 s | 0.474 s | **0.046 s** (+ 0.366 s) | 2440 / 2440 / 2436 |
| 8,192 × 8,192 | 0.247 s | 0.245 s | 1.068 s | **0.090 s** (+ 0.681 s) | 2322 / 2322 / 2326 |
| 1,897 × 2,039 (`first_octave=0`) | 0.015 s | 0.015 s | 0.070 s | **0.013 s** (+ 0.089 s) | 1155 / 1155 / 1152 |

- The GPU is 4.3–4.7× faster than an exact CPU search and gives exactly the same matches in fp32.
- COLMAP doesn't use exact search on the CPU. Its default faiss index searches 2.2× faster than this GPU kernel and loses almost nothing (2436 vs 2440 matches). The index build cost is paid once per image, not once per pair.
- fp16 gave no speedup, so the kernel is not limited by arithmetic. It reaches about 67 GFLOP/s, a small fraction of the GPU's peak; this is an **estimate**, as Qualcomm doesn't publish Adreno 825 peak figures. A better kernel could be several times faster (**estimate**).
- On the phone, the whole matching stage (3,022 pairs + RANSAC) took 107 s of 658 s. At 0.10 s per pair, this GPU kernel would take about 300 s for the same pairs, 3× slower than today (**estimate** from the measured per-pair time). Even a perfect GPU matcher could save at most the descriptor-search part of those 107 s.

**Verdict for matching: no gain.** The CPU approximate matcher is already faster than this GPU kernel, and matching is only 16 % of the job.

## SIFT scale space (one 1920×1080 image)

| | CPU, VLFeat, 1 thread: scale space only | CPU, VLFeat, 1 thread: full SIFT (all keypoints + descriptors) | GPU: scale space | GPU buffers |
|---|---|---|---|---|
| `first_octave=-1` (default) | 1.966 s | 4.747 s (30,321 keypoints) | **0.069 s** (28×) | 506 MB |
| `first_octave=0` | 0.436 s | 1.159 s (7,531 keypoints) | **0.017 s** (25×) | 127 MB |

- The GPU builds the pyramid about 25–28× faster than one CPU core. In the library 4 images are processed at once, so the real gain over the current stage is smaller (**estimate**).
- The scale space is 41 % of single-thread full SIFT here (38 % at `first_octave=0`). The library's run computes fewer descriptors, because COLMAP keeps at most 8,192 features, so the pyramid's share there is likely larger (**estimate**).
- **Not verified:** I only timed the GPU pyramid; I didn't compare it with VLFeat's pyramid pixel by pixel. Before any use, the GPU path must give the same keypoints, or the Stage 1–4 accuracy results no longer apply.
- On a phone, GPU memory is shared with the CPU. At `first_octave=-1` each image needs 506 MB of GPU buffers, so images must go through the GPU one at a time to stay under 3 GB.

## What GPU acceleration could achieve (estimate)

| Change | Work | Effect on the 300-image job (now 11.0 min) |
|---|---|---|
| GPU pyramid, rest of SIFT on CPU | moderate: also read the pyramid back on the CPU and check equivalence with VLFeat | features 202 s → about 80–140 s; total about 9–10 min (**estimate**) |
| Full GPU SIFT (detection, orientation, descriptors as well) | large: a new SIFT that has to match COLMAP's SIFT closely enough to keep accuracy | features → about 20–40 s; total about 8 min (**estimate**) |
| GPU matching | moderate | none (see above) |
| GPU bundle adjustment | large; sparse solvers map poorly to mobile GPUs | not assessed; mapping (348 s) is the largest stage and stays on the CPU |

For comparison, a measured lever needs no GPU at all. `first_octave=0` brought the same job from 11.0 to 2.9 min and from 2.36 to 0.64 GB, and accuracy stayed inside the targets (Stage 4).

## Recommendation

GPU acceleration is technically possible on Android, through Vulkan compute. It isn't worth doing now:

1. The CPU library already meets the 30-minute target with a large margin (11 min).
2. The only stage that clearly benefits is SIFT extraction, and getting real value means rewriting most of SIFT and re-checking accuracy.
3. The largest stage, incremental mapping, is bundle-adjustment and RANSAC work that stays on the CPU.
4. `first_octave=0` gives a bigger, measured, already-validated speedup with no new code.

Revisit only if real flights need much more speed: for example, many more images, or an on-site result within a few minutes. If you do, start with a GPU pyramid behind an option, and accept it only if the poses match the CPU path on the Stage 1 and Stage 4 sets.
