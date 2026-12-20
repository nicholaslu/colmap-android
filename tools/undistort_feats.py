#!/usr/bin/env python3
"""Desktop stand-in for what the Android library does in C++: move OpenMVG
keypoints from the distorted image (OpenCV model, fx != fy allowed) into an
ideal pinhole camera with f = fx, principal point (cx, cy), no distortion.

OpenMVG cameras have a single focal length, so this is how fx != fy and the
OpenCV k1 k2 p1 p2 k3 model are honoured exactly.

usage: undistort_feats.py <matches_dir with *.feat> <intrinsics.json>
Originals are kept as *.feat.orig (re-running starts from them).
"""
import glob
import json
import os
import shutil
import sys

import cv2
import numpy as np

d = json.load(open(sys.argv[2]))
K = np.array([[d["fx"], 0, d["cx"]], [0, d["fy"], d["cy"]], [0, 0, 1.0]])
P = np.array([[d["fx"], 0, d["cx"]], [0, d["fx"], d["cy"]], [0, 0, 1.0]])
D = np.array([d[k] for k in ("k1", "k2", "p1", "p2", "k3")])
crit = (cv2.TERM_CRITERIA_COUNT | cv2.TERM_CRITERIA_EPS, 50, 1e-10)
n = 0
for f in sorted(glob.glob(os.path.join(sys.argv[1], "*.feat"))):
    orig = f + ".orig"
    if not os.path.exists(orig):
        shutil.copyfile(f, orig)
    a = np.loadtxt(orig, ndmin=2)
    if len(a):
        u = cv2.undistortPointsIter(a[:, :2].reshape(-1, 1, 2), K, D, None, P,
                                    crit).reshape(-1, 2)
        a[:, :2] = u
    np.savetxt(f, a, fmt="%.6f")
    n += len(a)
print(f"undistorted {n} keypoints")
