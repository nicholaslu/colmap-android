#!/usr/bin/env python3
"""Test mapper=given_poses on the computer: test_given_poses.py <dataset> [sfm_cli]
<dataset>: images/ (about 50), intrinsics.json, gt_images.txt with exact poses. Default program:
build/host/native/sfm_cli from tools/build_host.sh. Needs numpy; takes a few minutes."""
import json, random, signal, subprocess, sys, tempfile, time
from pathlib import Path
import numpy as np
ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import eval_poses  # noqa: E402
data = Path(sys.argv[1]).resolve(); cli = sys.argv[2] if len(sys.argv) > 2 else str(ROOT / "build/host/native/sfm_cli")
lens = json.load(open(data / "intrinsics.json")); gt = eval_poses.read_images_txt(str(data / "gt_images.txt"))
gt = {k: v for k, v in gt.items() if (data / "images" / k).exists()}; names = sorted(gt); failed = 0
def check(name, good):
    global failed; failed += not good; print(("ok    " if good else "FAIL  ") + name, flush=True)
def quat(R):
    K = np.array([[R[0,0]-R[1,1]-R[2,2], 0, 0, 0], [R[0,1]+R[1,0], R[1,1]-R[0,0]-R[2,2], 0, 0],
                  [R[0,2]+R[2,0], R[1,2]+R[2,1], R[2,2]-R[0,0]-R[1,1], 0], [R[2,1]-R[1,2], R[0,2]-R[2,0], R[1,0]-R[0,1], R.trace()]])
    x, y, z, w = np.linalg.eigh(K / 3)[1][:, 3]; return w, x, y, z
def run(tmp, poses, stop_after=None):
    """poses: dict, or the text of the priors file. -> exit code, report or None, output folder, stderr, seconds"""
    out = Path(tempfile.mkdtemp(dir=tmp))
    text = poses if isinstance(poses, str) else "".join("%d %.12g %.12g %.12g %.12g %.12g %.12g %.12g 1 %s\n\n" % (i + 1, *quat(R), *t, n) for i, (n, (R, t)) in enumerate(poses.items()))
    (out / "start.txt").write_text(text)
    p = subprocess.Popen([cli, f"image_dir={data/'images'}", f"output_dir={out}", "mapper=given_poses", f"priors={out/'start.txt'}"]
                         + [f"{k}={lens[k]!r}" for k in "fx fy cx cy k1 k2 p1 p2 k3".split()], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    t = 0.0
    if stop_after:
        for line in p.stderr:  # cancel in the given stage
            if line.startswith(f"[{stop_after}"): p.send_signal(signal.SIGINT); t = time.time(); break
    so, se = p.communicate(); return p.returncode, json.loads(so) if p.returncode == 0 else None, out, se, time.time() - t
def error(out): return eval_poses.evaluate(str(data / "gt_images.txt"), [str(out / "images.txt")])
with tempfile.TemporaryDirectory() as tmp:
    line = "1 %s 0 0 0 0 0 0 1 " + names[0] + "\n\n"
    for what, text in (("no pose for any image", "1 1 0 0 0 0 0 0 1 other.jpg\n\n"), ("not a number", line % "nan"), ("a zero quaternion", line % "0"),
                       ("all poses at one place", "".join(f"{i} 1 0 0 0 0 0 0 1 {n}\n\n" for i, n in enumerate(names)))):
        rc, _, _, err, _ = run(tmp, text); check(f"{what}: input error ({err.strip().splitlines()[-1]})", rc == 2)
    r = random.Random(1); center = lambda p: -p[0].T @ p[1]
    size = float(np.linalg.norm(np.ptp([center(p) for p in gt.values()], axis=0)))
    moved = dict(gt); bad = r.sample(names, len(names) // 10)
    for n in bad: d = np.array([r.gauss(0, 1) for _ in range(3)]); moved[n] = (gt[n][0], gt[n][1] - gt[n][0] @ (d / np.linalg.norm(d) * size / 5))
    few = {n: gt[n] for n in names if n not in bad}
    for what, start in (("exact start", gt), (f"{len(bad)} images moved", moved), (f"{len(bad)} images without a pose", few)):
        rc, j, out, err, _ = run(tmp, start)
        if rc: check(f"{what}: exit code {rc} {err[-200:]}", False); continue
        e = error(out); g = j["given_poses"]
        check(f"{what}: median {e['rot_deg_median']:.3f} deg {e['pos_mm_median']:.2f} mm, {j['images_registered']} images, {len(g['placed_anew'])} placed anew",
              e["rot_deg_median"] < .1 and e["pos_mm_median"] < 3 and j["images_registered"] == len(names) and not g["looks_wrong"])
    m = names[:]; r.shuffle(m); rc, j, out, err, _ = run(tmp, {a: gt[b] for a, b in zip(names, m)})
    check(f"shuffled start: looks_wrong, exit code {rc}", rc == 0 and j["given_poses"]["looks_wrong"])
    rc, _, _, _, t = run(tmp, gt, "mapping"); check(f"cancelled while mapping, after {t:.1f} s", rc == 4 and t < 5)
print("all passed" if not failed else f"{failed} failed"); sys.exit(bool(failed))
