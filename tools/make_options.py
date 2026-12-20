#!/usr/bin/env python3
"""Write a libcolmap_android options file: make_options.py <intrinsics.json> <image_dir>
<output_dir> [key=value ...] > options.txt"""
import json
import sys

d = json.load(open(sys.argv[1]))
print(f"image_dir={sys.argv[2]}")
print(f"output_dir={sys.argv[3]}")
for k in ("fx", "fy", "cx", "cy", "k1", "k2", "p1", "p2", "k3"):
    print(f"{k}={d[k]!r}")
for kv in sys.argv[4:]:
    print(kv)
