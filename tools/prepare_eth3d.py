#!/usr/bin/env python3
"""Turn an ETH3D 'dslr_undistorted' scene into a drone-like test set.

* resize to 1080 px height (INTER_AREA), keep aspect ratio
* add a known OpenCV distortion (k1 k2 p1 p2 k3), so the SfM input is
  distorted like a real camera and the engine must use the model
* rename images to <stamp in ns>.jpg in the original name order
* write intrinsics.json and ground-truth gt_images.txt (COLMAP text,
  world-to-camera, OpenCV axes) with the new names

usage: prepare_eth3d.py <eth3d_scene_dir> <out_dir>
"""
import json
import os
import sys

import cv2
import numpy as np

# Fixed synthetic distortion (barrel, mild tangential), similar in size to a
# small drone camera. Part of the test definition: do not change silently.
DIST = dict(k1=-0.085, k2=0.052, p1=0.00045, p2=-0.00032, k3=-0.011)
TARGET_H = 1080
STAMP0 = 1_734_000_000_000_000_000  # ns
STAMP_STEP = 400_000_000  # 0.4 s


def read_cameras(path):
    for line in open(path):
        if line.startswith("#") or not line.strip():
            continue
        p = line.split()
        assert p[1] == "PINHOLE", p[1]
        return int(p[2]), int(p[3]), [float(v) for v in p[4:8]]
    raise RuntimeError("no camera")


def read_images(path):
    out = {}
    lines = [l for l in open(path) if not l.startswith("#")]
    for i in range(0, len(lines), 2):
        p = lines[i].split()
        if not p:
            continue
        out[p[9]] = [float(v) for v in p[1:8]]  # qw qx qy qz tx ty tz
    return out


def main(scene, out):
    w0, h0, (fx0, fy0, cx0, cy0) = read_cameras(
        os.path.join(scene, "dslr_calibration_undistorted", "cameras.txt"))
    poses = read_images(
        os.path.join(scene, "dslr_calibration_undistorted", "images.txt"))
    s = TARGET_H / h0
    w, h = int(round(w0 * s)), TARGET_H
    sx, sy = w / w0, h / h0
    # source K is COLMAP convention (first pixel centre 0.5); output uses
    # OpenCV (first pixel centre 0). cv2.resize maps x -> (x + 0.5) * s - 0.5.
    fx, fy = fx0 * sx, fy0 * sy
    cx, cy = cx0 * sx - 0.5, cy0 * sy - 0.5
    Ks = np.array([[fx, 0, cx], [0, fy, cy], [0, 0, 1]], np.float64)  # source
    d = np.array([DIST[k] for k in ("k1", "k2", "p1", "p2", "k3")], np.float64)
    crit = (cv2.TERM_CRITERIA_COUNT | cv2.TERM_CRITERIA_EPS, 50, 1e-10)

    def src_coords(pix, z):
        """Output (distorted) pixels -> source (pinhole) pixels, zoom z."""
        Kt = Ks.copy()
        Kt[0, 0] *= z
        Kt[1, 1] *= z
        return cv2.undistortPointsIter(pix, Kt, d, None, Ks, crit), Kt

    # Smallest focal zoom so that every output pixel samples real image data
    # (no black borders, which would create fake features).
    border = np.concatenate([
        np.stack([np.arange(w), np.zeros(w)], 1),
        np.stack([np.arange(w), np.full(w, h - 1)], 1),
        np.stack([np.zeros(h), np.arange(h)], 1),
        np.stack([np.full(h, w - 1), np.arange(h)], 1)]).astype(np.float64)
    lo, hi = 0.8, 1.5
    for _ in range(40):
        z = 0.5 * (lo + hi)
        b, _ = src_coords(border.reshape(-1, 1, 2), z)
        b = b.reshape(-1, 2)
        inside = (b[:, 0].min() >= 1 and b[:, 1].min() >= 1 and
                  b[:, 0].max() <= w - 2 and b[:, 1].max() <= h - 2)
        lo, hi = (lo, z) if inside else (z, hi)
    zoom = hi

    # For every output (distorted) pixel find the source pixel.
    uu, vv = np.meshgrid(np.arange(w, dtype=np.float64),
                         np.arange(h, dtype=np.float64))
    pts = np.stack([uu.ravel(), vv.ravel()], 1).reshape(-1, 1, 2)
    und, K = src_coords(pts, zoom)
    und = und.reshape(h, w, 2).astype(np.float32)
    # check: re-distorting with the target camera must give back the grid
    rd, _ = cv2.projectPoints(
        np.concatenate([(und.reshape(-1, 2) - [cx, cy]) / [fx, fy],
                        np.ones((w * h, 1))], 1),
        np.zeros(3), np.zeros(3), K, d)
    err = np.abs(rd.reshape(-1, 2) - pts.reshape(-1, 2)).max()
    assert err < 1e-3, f"undistort inversion error {err}"
    fx, fy = K[0, 0], K[1, 1]  # target intrinsics written to intrinsics.json

    os.makedirs(os.path.join(out, "images"), exist_ok=True)
    names = sorted(poses)
    mapping, gt_lines = {}, []
    for i, name in enumerate(names):
        src = cv2.imread(os.path.join(scene, "images", name), cv2.IMREAD_COLOR)
        assert src.shape[:2] == (h0, w0), (name, src.shape)
        small = cv2.resize(src, (w, h), interpolation=cv2.INTER_AREA)
        dist = cv2.remap(small, und[..., 0], und[..., 1], cv2.INTER_CUBIC,
                         borderMode=cv2.BORDER_CONSTANT, borderValue=0)
        new = f"{STAMP0 + i * STAMP_STEP}.jpg"
        cv2.imwrite(os.path.join(out, "images", new), dist,
                    [cv2.IMWRITE_JPEG_QUALITY, 95])
        mapping[new] = name
        q = poses[name]
        gt_lines.append(f"{i + 1} " + " ".join(f"{v:.9f}" for v in q) +
                        f" 1 {new}\n\n")
    with open(os.path.join(out, "gt_images.txt"), "w") as f:
        f.write("# ground truth, world-to-camera, from ETH3D\n")
        f.writelines(gt_lines)
    intr = dict(width=w, height=h, fx=fx, fy=fy, cx=cx, cy=cy, **DIST)
    json.dump(intr, open(os.path.join(out, "intrinsics.json"), "w"), indent=1)
    json.dump(mapping, open(os.path.join(out, "name_map.json"), "w"), indent=1)
    print(f"{os.path.basename(scene.rstrip('/'))}: {len(names)} images "
          f"{w}x{h} zoom={zoom:.4f} fx={fx:.2f} fy={fy:.2f} "
          f"max_inv_err={err:.1e}px")


if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2])
