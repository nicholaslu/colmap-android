#!/usr/bin/env python3
"""Test focal_check=1 on the computer: test_focal_check.py <dataset> [sfm_cli]
<dataset>: images/ (about 50), intrinsics.json with the true lens, gt_images.txt with exact poses.
Default program: build/host/native/sfm_cli from tools/build_host.sh. Takes a few minutes."""
import json, subprocess, sys, tempfile
from pathlib import Path
data = Path(sys.argv[1]).resolve(); root = Path(__file__).resolve().parent.parent
cli = sys.argv[2] if len(sys.argv) > 2 else str(root / "build/host/native/sfm_cli")
lens = json.load(open(data / "intrinsics.json")); failed = 0
def check(name, good):
    global failed; failed += not good; print(("ok    " if good else "FAIL  ") + name, flush=True)
def run(scale, focal_check=1):
    k = {n: lens[n] * (scale if n in ("fx", "fy") else 1) for n in "fx fy cx cy k1 k2 p1 p2 k3".split()}
    with tempfile.TemporaryDirectory() as out:
        p = subprocess.run([cli, f"image_dir={data/'images'}", f"output_dir={out}", "mapper=given_poses", f"priors={data/'gt_images.txt'}",
                            f"focal_check={focal_check}"] + [f"{n}={v!r}" for n, v in k.items()], capture_output=True, text=True)
        return json.loads(p.stdout) if p.returncode == 0 else {}
for scale in (1.0, 0.955, 1.03):
    f = run(scale).get("focal_check", {})
    v = [f.get(n, 0) * scale for n in ("ratio", "first_half", "second_half")]
    check("given focal length x %.3f: found %.4f, halves %.4f and %.4f of the true one" % (scale, *v), abs(v[0] - 1) < .005 and all(abs(x - 1) < .02 for x in v[1:]))
check("no focal_check in the report unless asked", bool(r := run(1.0, 0)) and "focal_check" not in r)
print("all passed" if not failed else f"{failed} failed"); sys.exit(bool(failed))
