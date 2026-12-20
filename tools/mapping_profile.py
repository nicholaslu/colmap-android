#!/usr/bin/env python3
"""Mapping-time breakdown from an sfm.log written with profile=1.

Phases come from the elapsed-time stamps: 'local' runs from one
"Registering image" line to the next mapper step (registration, triangulation,
local BA), 'global' from "Retriangulation and Global bundle adjustment" to the
next step. Ceres time is summed from the full solver reports, per phase and
linear solver.
usage: mapping_profile.py sfm.log
"""
import json, re, sys
from collections import defaultdict

STAMP = re.compile(r"^\s*(\d+\.\d+) ([IWEF]) (\S+)\] (.*)$")
lines = open(sys.argv[1], errors="replace").read().splitlines()
events, reports = [], []
cur = None
for ln in lines:
    m = STAMP.match(ln)
    if m:
        t, msg = float(m.group(1)), m.group(4)
        if "Registering image #" in msg or "Registering initial image pair" in msg:
            events.append((t, "local"))
        elif "Retriangulation and Global bundle adjustment" in msg or msg.startswith("Global bundle adjustment"):
            events.append((t, "global"))
        elif "Loading database" in msg or "Finding good initial image pair" in msg or "Keeping successful" in msg:
            events.append((t, "other"))
        if "Solver Summary" in msg or msg == "":
            cur = {"t": t, "phase": events[-1][1] if events else "other"}
            reports.append(cur)
        continue
    if cur is None:
        continue
    s = ln.strip()
    for key, pat in (("solver", r"^Linear solver\s+(\S+)\s+(\S+)"), ("threads", r"^Threads\s+(\d+)\s+(\d+)"),
                     ("residuals", r"^Residuals\s+(\d+)"), ("iters", r"^Minimizer iterations\s+(\d+)"),
                     ("total", r"^Total\s+([\d.e+-]+)"), ("linear", r"^Linear solver\s+([\d.e+-]+) \("),
                     ("jac", r"^Jacobian & residual evaluation\s+([\d.e+-]+)"),
                     ("res", r"^Residual only evaluation\s+([\d.e+-]+)"),
                     ("pre", r"^Preprocessor\s+([\d.e+-]+)"),
                     ("order", r"^Linear solver ordering\s+\S+\s+(\S+)")):
        m = re.match(pat, s)
        if m and key not in cur:
            cur[key] = m.groups()[-1]
reports = [r for r in reports if "total" in r]

wall = defaultdict(float)
for (t0, ph), (t1, _) in zip(events, events[1:]):
    wall[ph] += t1 - t0
agg = defaultdict(lambda: defaultdict(float))
for r in reports:
    k = f'{r["phase"]}:{r.get("solver", "?")}:threads={r.get("threads", "?")}'
    a = agg[k]
    a["count"] += 1
    for f in ("total", "pre", "linear", "jac", "res"):
        a[f + "_s"] += float(r.get(f, 0))
    a["iters"] += int(r.get("iters", 0))
    a["max_residuals"] = max(a["max_residuals"], int(r.get("residuals", 0)))
big = sorted(reports, key=lambda r: -float(r["total"]))[:8]
print(json.dumps({
    "mapping_wall_by_phase_s": {k: round(v, 1) for k, v in wall.items()},
    "ceres_by_phase_solver": {k: {f: (round(v, 2) if isinstance(v, float) else v) for f, v in a.items()} for k, a in agg.items()},
    "largest_solves": [{f: r.get(f) for f in ("t", "phase", "solver", "threads", "residuals", "iters", "total", "linear", "jac", "order")} for r in big],
}, indent=1))
