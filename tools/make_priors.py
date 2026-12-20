#!/usr/bin/env python3
"""Approximate pose priors from ground truth, like a drone's GPS/IMU log:
random-walk drift on position plus white noise, small attitude noise.
usage: make_priors.py <gt_images.txt> <out priors.txt> [pos_sigma_m] [rot_sigma_deg] [seed]"""
import sys
import numpy as np
from scipy.spatial.transform import Rotation as R

gt, out = sys.argv[1], sys.argv[2]
ps = float(sys.argv[3]) if len(sys.argv) > 3 else 0.15
rs = float(sys.argv[4]) if len(sys.argv) > 4 else 2.0
rng = np.random.default_rng(int(sys.argv[5]) if len(sys.argv) > 5 else 3)
rows = [l.split() for l in open(gt) if l.strip() and not l.startswith("#")]
drift = np.zeros(3)
lines = ["# approximate priors (synthetic: GT + noise), world-to-camera\n"]
for p in rows:
    q = np.array([float(v) for v in p[1:5]])
    t = np.array([float(v) for v in p[5:8]])
    Rcw = R.from_quat([q[1], q[2], q[3], q[0]])
    C = -Rcw.inv().apply(t)
    drift += rng.normal(0, ps / 10, 3)
    C2 = C + drift + rng.normal(0, ps, 3)
    R2 = R.from_rotvec(np.radians(rng.normal(0, rs, 3))) * Rcw
    t2 = -R2.apply(C2)
    x, y, z, w = R2.as_quat()
    lines.append(f"{p[0]} {w:.9f} {x:.9f} {y:.9f} {z:.9f} {t2[0]:.6f} {t2[1]:.6f} {t2[2]:.6f} 1 {p[9]}\n\n")
open(out, "w").writelines(lines)
print(len(rows), "priors, final drift", np.round(drift, 3))
