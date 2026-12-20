#!/usr/bin/env python3
"""Split COLMAP bundle-adjustment wall time from a profile=1 sfm.log into
problem build (adjuster created -> Ceres summary, minus Ceres Total), Ceres
solve, and time after the BA report until the next log line (problem
teardown plus the mapper's own work)."""
import collections, re, sys

ts = re.compile(r'^\s*(\d+\.\d+) [IWE] (\S+?)\]')
for path in sys.argv[1:]:
    rows, cur, phase = [], None, 'local'
    for l in open(path, errors='replace'):
        m = ts.match(l)
        if not m:
            if cur:
                m2 = re.match(r'^Total\s+([\d.]+)', l)
                if m2: cur['ceres'] = float(m2.group(1))
            continue
        t = float(m.group(1))
        if cur and 't2' in cur:
            cur['t3'] = t; rows.append(cur); cur = None
        if 'Retriangulation and Global' in l or 'Global bundle adjustment' in l: phase = 'global'
        if 'Registering image' in l: phase = 'local'
        if 'Creating Ceres bundle adjuster' in l: cur = {'t0': t, 'phase': phase}
        elif cur and 't1' not in cur and re.search(r'bundle_adjustment_ceres\.cc:\d+\]\s*$', l): cur['t1'] = t
        elif cur and 'Bundle adjustment report' in l: cur['t2'] = t
    agg = collections.defaultdict(lambda: [0, 0.0, 0.0, 0.0])
    for r in rows:
        a = agg[r['phase']]; a[0] += 1; a[1] += r['t1'] - r['t0']
        a[2] += r.get('ceres', 0); a[3] += r['t3'] - r['t2']
    print(path)
    for k, a in sorted(agg.items()):
        print('  %-6s solves=%4d build=%6.1f ceres=%6.1f after=%6.1f'
              % (k, a[0], a[1] - a[2], a[2], a[3]))
