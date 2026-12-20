#!/usr/bin/env python3
"""Compare estimated poses with reference poses (both COLMAP images.txt).

Aligns the estimated camera centres to the reference with a least-squares
similarity transform (rotation, translation, scale; Umeyama, all registered
images, no outlier rejection), then reports per-image rotation error (deg)
and camera-centre error (in reference units, printed as mm when the
reference is metric).

usage: eval_poses.py <reference images.txt> <estimate images.txt> [more
       estimate models ...]  [--json out.json]
The largest estimate model is evaluated; all models are counted.
"""
import json
import sys

import numpy as np


def qvec_to_R(q):
    w, x, y, z = q / np.linalg.norm(q)
    return np.array([
        [1 - 2 * (y * y + z * z), 2 * (x * y - w * z), 2 * (x * z + w * y)],
        [2 * (x * y + w * z), 1 - 2 * (x * x + z * z), 2 * (y * z - w * x)],
        [2 * (x * z - w * y), 2 * (y * z + w * x), 1 - 2 * (x * x + y * y)]])


def read_images_txt(path):
    """name -> (R_w2c, t_w2c). Validates the two-lines-per-image layout."""
    with open(path) as f:
        lines = [l.rstrip("\n") for l in f if not l.startswith("#")]
    out = {}
    i = 0
    while i < len(lines):
        if not lines[i].strip():  # tolerate a trailing blank line
            i += 1
            continue
        p = lines[i].split()
        assert len(p) >= 10, f"{path}: bad image line {i}: {lines[i]!r}"
        q = np.array([float(v) for v in p[1:5]])
        t = np.array([float(v) for v in p[5:8]])
        out[" ".join(p[9:])] = (qvec_to_R(q), t)
        assert i + 1 < len(lines), f"{path}: missing 2D-points line"
        i += 2
    return out


def umeyama(src, dst):
    """dst ~= s * R @ src + t"""
    mu_s, mu_d = src.mean(0), dst.mean(0)
    xs, xd = src - mu_s, dst - mu_d
    cov = xd.T @ xs / len(src)
    U, D, Vt = np.linalg.svd(cov)
    S = np.eye(3)
    if np.linalg.det(U) * np.linalg.det(Vt) < 0:
        S[2, 2] = -1
    R = U @ S @ Vt
    var_s = (xs ** 2).sum() / len(src)
    s = np.trace(np.diag(D) @ S) / var_s
    t = mu_d - s * R @ mu_s
    return s, R, t


def evaluate(ref_path, est_paths, csv_path=None):
    ref = read_images_txt(ref_path)
    models = [read_images_txt(p) for p in est_paths]
    models.sort(key=len, reverse=True)
    est = models[0] if models else {}
    names = sorted(set(ref) & set(est))
    extra = set(est) - set(ref)
    assert not extra, f"estimate has unknown images: {sorted(extra)[:3]}"
    res = dict(images=len(ref), registered=len(names),
               registered_pct=100.0 * len(names) / len(ref),
               models=len(models), model_sizes=[len(m) for m in models])
    if len(names) < 3:
        return res
    C_ref = np.array([-ref[n][0].T @ ref[n][1] for n in names])
    C_est = np.array([-est[n][0].T @ est[n][1] for n in names])
    s, R, t = umeyama(C_est, C_ref)
    pos_err = np.linalg.norm((s * (R @ C_est.T)).T + t - C_ref, axis=1)
    rot_err = []
    for n in names:
        Rc2w_ref = ref[n][0].T
        Rc2w_est = R @ est[n][0].T
        dR = Rc2w_ref.T @ Rc2w_est
        c = np.clip((np.trace(dR) - 1) / 2, -1, 1)
        rot_err.append(np.degrees(np.arccos(c)))
    rot_err = np.array(rot_err)
    pos_mm = pos_err * 1000.0
    if csv_path:
        with open(csv_path, "w") as f:
            f.write("name,rot_deg,pos_mm\n")
            for n, r_, p_ in zip(names, rot_err, pos_mm):
                f.write(f"{n},{r_:.5f},{p_:.3f}\n")
    # diagnostic only: alignment re-fitted on the 80% best-fitting cameras
    keep = np.argsort(pos_err)[:max(3, int(0.8 * len(names)))]
    s2, R2, t2 = umeyama(C_est[keep], C_ref[keep])
    pos2 = np.linalg.norm((s2 * (R2 @ C_est.T)).T + t2 - C_ref, axis=1) * 1000.0
    res.update(robust80_pos_mm_median=float(np.median(pos2)),
               robust80_pos_mm_max=float(pos2.max()))
    res.update(
        rot_deg_median=float(np.median(rot_err)),
        rot_deg_mean=float(rot_err.mean()),
        rot_deg_max=float(rot_err.max()),
        pos_mm_median=float(np.median(pos_mm)),
        pos_mm_mean=float(pos_mm.mean()),
        pos_mm_max=float(pos_mm.max()),
        scene_extent_m=float(np.linalg.norm(C_ref.max(0) - C_ref.min(0))),
        sim3_scale=float(s))
    return res


if __name__ == "__main__":
    args = sys.argv[1:]
    out_json = None
    if "--json" in args:
        k = args.index("--json")
        out_json = args[k + 1]
        del args[k:k + 2]
    csv_path = None
    if "--csv" in args:
        k = args.index("--csv")
        csv_path = args[k + 1]
        del args[k:k + 2]
    r = evaluate(args[0], args[1:], csv_path)
    print(json.dumps(r, indent=1))
    if out_json:
        json.dump(r, open(out_json, "w"), indent=1)
