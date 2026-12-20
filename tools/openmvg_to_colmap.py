#!/usr/bin/env python3
"""OpenMVG sfm_data.json (views, intrinsics, extrinsics, structure) ->
COLMAP text model (cameras.txt, images.txt, points3D.txt), plus the mean
reprojection error in pixels of the (pinhole) camera used for SfM.

usage: openmvg_to_colmap.py <sfm_data.json> <out_dir>
"""
import json
import os
import sys

import numpy as np


def R_to_q(R):
    tr = np.trace(R)
    if tr > 0:
        s = 0.5 / np.sqrt(tr + 1.0)
        q = [0.25 / s, (R[2, 1] - R[1, 2]) * s, (R[0, 2] - R[2, 0]) * s,
             (R[1, 0] - R[0, 1]) * s]
    else:
        i = int(np.argmax(np.diag(R)))
        j, k = (i + 1) % 3, (i + 2) % 3
        s = 2.0 * np.sqrt(1.0 + R[i, i] - R[j, j] - R[k, k])
        q = [0.0] * 4
        q[0] = (R[k, j] - R[j, k]) / s
        q[1 + i] = 0.25 * s
        q[1 + j] = (R[j, i] + R[i, j]) / s
        q[1 + k] = (R[k, i] + R[i, k]) / s
    q = np.array(q)
    return q * (1 if q[0] >= 0 else -1)


d = json.load(open(sys.argv[1]))
out = sys.argv[2]
os.makedirs(out, exist_ok=True)
intr = {}
for it in d["intrinsics"]:
    data = it["value"]["ptr_wrapper"]["data"]
    assert it["value"].get("polymorphic_name", "pinhole") == "pinhole"
    intr[it["key"]] = data
poses = {e["key"]: e["value"] for e in d["extrinsics"]}
views = {}
for v in d["views"]:
    data = v["value"]["ptr_wrapper"]["data"]
    views[v["key"]] = data
obs = {k: [] for k in views}  # view -> [(x, y, point_id)]
errs = []
pts_lines = []
for p in d["structure"]:
    pid = p["key"] + 1
    X = np.array(p["value"]["X"])
    track = []
    for o in p["value"]["observations"]:
        vid = o["key"]
        x = np.array(o["value"]["x"])
        idx = len(obs[vid])
        obs[vid].append((x[0], x[1], pid))
        track.append(f"{vid + 1} {idx}")
        v = views[vid]
        pose = poses[v["id_pose"]]
        R = np.array(pose["rotation"])
        C = np.array(pose["center"])
        Xc = R @ (X - C)
        K = intr[v["id_intrinsic"]]
        f = K["focal_length"]
        pp = K["principal_point"]
        proj = np.array([f * Xc[0] / Xc[2] + pp[0], f * Xc[1] / Xc[2] + pp[1]])
        errs.append(np.linalg.norm(proj - x))
    pts_lines.append(f"{pid} {X[0]} {X[1]} {X[2]} 128 128 128 0 " +
                     " ".join(track) + "\n")
with open(os.path.join(out, "cameras.txt"), "w") as f:
    for k, K in intr.items():
        f.write(f"{k + 1} PINHOLE {K['width']} {K['height']} "
                f"{K['focal_length']} {K['focal_length']} "
                f"{K['principal_point'][0]} {K['principal_point'][1]}\n")
n_reg = 0
with open(os.path.join(out, "images.txt"), "w") as f:
    f.write("# IMAGE_ID QW QX QY QZ TX TY TZ CAMERA_ID NAME (world-to-camera)\n")
    for vid in sorted(views):
        v = views[vid]
        if v["id_pose"] not in poses:
            continue
        n_reg += 1
        R = np.array(poses[v["id_pose"]]["rotation"])
        C = np.array(poses[v["id_pose"]]["center"])
        t = -R @ C
        q = R_to_q(R)
        f.write(f"{vid + 1} {q[0]:.12f} {q[1]:.12f} {q[2]:.12f} {q[3]:.12f} "
                f"{t[0]:.12f} {t[1]:.12f} {t[2]:.12f} "
                f"{v['id_intrinsic'] + 1} {v['filename']}\n")
        f.write(" ".join(f"{x:.3f} {y:.3f} {p}" for x, y, p in obs[vid]) + "\n")
with open(os.path.join(out, "points3D.txt"), "w") as f:
    f.writelines(pts_lines)
errs = np.array(errs) if errs else np.zeros(1)
summary = dict(registered=n_reg, views=len(views), points=len(pts_lines),
               observations=int(len(errs)),
               reproj_px_mean=float(errs.mean()),
               reproj_px_median=float(np.median(errs)))
json.dump(summary, open(os.path.join(out, "summary.json"), "w"), indent=1)
print(json.dumps(summary))
