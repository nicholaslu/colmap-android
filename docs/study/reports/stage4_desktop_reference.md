# Stage 4 – 300-image test set and desktop reference (phone numbers pending)

## Test set `room300` (synthetic, exact ground truth)
* Rendered with Blender 5.3.1 Eevee (`tools/render_room.py`, fixed seed): 7 × 5 × 3 m room,
  walls/furniture covered with ETH3D photos (`tools/make_room_textures.py`), camera flies
  1.25 laps of a 4.6 × 2.9 m ellipse at 1.15–1.75 m, looking outwards with yaw/pitch/roll wobble.
  300 frames = 2 min at 0.4 s, names `<stamp ns>.jpg`.
* Then `tools/prepare_eth3d.py`: same synthetic OpenCV distortion as Stage 1
  (k1 −0.085, k2 0.052, p1 0.00045, p2 −0.00032, k3 −0.011), 1920 × 1080, JPEG q95.
  fx = fy = 1159.60, cx = 952.78, cy = 535.47 (OpenCV pixel origin).
* Priors (`tools/make_priors.py`): GT + 0.15 m white noise + random-walk drift (0.28 m at the end) + 2° attitude noise.
* **Limitation:** clean renders — no motion blur, rolling shutter, noise, exposure changes or
  moving objects. Real drone video will be harder; treat these numbers as an upper bound on quality.

## Desktop reference (MacBook, Apple M-series, 10 threads; same libsfm code built for macOS)
Pairs: each image with its next 10 (2,945 pairs) + loop pairs (77 without priors, 73 from priors).

| Config | Registered | Models | Rot median / max (°) | Pos median / max (mm) | Reproj (px) | Features s | Matching s | Mapping s | Total s | Peak RSS MB |
|---|---|---|---|---|---|---|---|---|---|---|
| incremental, no priors | 300/300 | 1 | 0.023 / 0.066 | 0.76 / 2.31 | 0.284 | 84.7 | 20.2 | 91.9 | 197 | 2711 |
| global, no priors | 300/300 | 1 | 0.015 / 0.062 | 0.55 / 1.71 | 0.296 | 84.6 | 19.5 | 68.5 | 173 | 2832 |
| incremental, priors | 300/300 | 1 | 0.012 / 0.032 | 0.27 / 0.75 | 0.292 | 84.6 | 19.8 | 88.6 | 194 | 2722 |
| global, priors | 300/300 | 1 | 0.009 / 0.023 | 0.26 / 0.65 | 0.313 | 84.5 | 19.8 | 69.3 | 174 | 2829 |
| incremental, no priors, `first_octave=0` | 300/300 | 1 | 0.042 / 0.142 | 1.94 / 7.47 | 0.367 | 22.4 | 5.7 | 27.3 | 56 | 869 |
| global, no priors, `first_octave=0` | 300/300 | 1 | 0.068 / 0.145 | 2.28 / 10.56 | 0.368 | 22.7 | 5.7 | 18.3 | 47 | 1054 |

Errors after sim3 alignment of all registered camera centres (no outlier rejection).
Desktop timings are not phone timings.
