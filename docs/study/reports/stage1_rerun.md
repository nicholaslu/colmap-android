# Stage 1 re-run after the pixel-origin fix (desktop, ETH3D, 1080p, synthetic distortion)

Fix: OpenCV intrinsics put the first pixel centre at 0, COLMAP at 0.5. libsfm now adds 0.5 to
cx, cy (`pixel_origin=opencv`, default); `desktop_colmap.sh` does the same; `prepare_eth3d.py`
now converts ETH3D's COLMAP-convention principal point correctly. Data sets were regenerated.

All pairs matched (exhaustive / `overlap=100`), intrinsics fixed. Median / max after sim3
alignment of all registered cameras. "robust" = median position error after re-fitting the
alignment on the best 80 % of cameras (diagnostic only, not the target metric).

| Scene (images) | Stock COLMAP incremental | libsfm incremental (seed 1) | libsfm global (seed 1) | Stock COLMAP global |
|---|---|---|---|---|
| office (26) | 26, 0.101° / 1.9 mm (max 0.60° / 18.8 mm) | 26, 0.149° / 3.8 mm (max 1.59° / 58.5 mm) | 26, 0.089° / 2.3 mm | 26, 0.098° / 2.3 mm |
| kicker (31) | 30, 0.061° / 2.6 mm | 30, **0.295° / 144.8 mm – 4 images misregistered (~18°)** | 30, 0.042° / 1.6 mm | 30, 0.039° / 1.5 mm |
| delivery_area (44) | 44, 0.037° / 4.8 mm | 44, 0.037° / 4.7 mm | 44, 0.043° / 4.1 mm | 44, 0.042° / 4.0 mm |
| relief (31) | 31, 0.092° / 2.3 mm | 31, 0.029° / 1.8 mm | 31, **170.9° – wrong model** | 31, **1.51° / 81.7 mm (max 89°)** |
| pipes (14) | 14, 0.082° / 2.6 mm | 14, 0.116° / 3.0 mm | 14, 0.040° / 1.7 mm | 14, 0.040° / 1.7 mm |

Seed sensitivity (libsfm, desktop):
* kicker incremental, seeds 2/3/4: 30 registered, 0.061° / 2.1 mm, 0.069° / 2.9 mm, 0.022° / 1.8 mm – the
  seed-1 failure is a RANSAC outcome on a hard, repetitive, wide-baseline set.
* relief global, seeds 2/3/4: 37.5° / 1626 mm, 1.52° / 80 mm, 3.93° / 454 mm – the global mapper fails on
  this scene whatever the seed (as stock COLMAP's global mapper does).

Conclusion unchanged: the incremental mapper is the default. These ETH3D sets are 14–44 photos with
wide baselines, much harder than ordered video frames (see Stage 4 `room300`, where both mappers
register 300/300 with sub-0.1° errors). Occasional misregistration on repetitive scenes is a real
risk on real data; the report's reprojection error and registration count do not reveal it.
