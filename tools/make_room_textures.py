#!/usr/bin/env python3
"""Shrink ETH3D photos into textures for the synthetic room (render_room.py).
usage: make_room_textures.py <eth3d_raw dir> <out dir>"""
import glob, os, sys
import cv2
src, out = sys.argv[1], sys.argv[2]
os.makedirs(out, exist_ok=True)
files = sorted(glob.glob(os.path.join(src, "*", "images", "dslr_images_undistorted", "*.JPG")))
for i, f in enumerate(files):
    im = cv2.imread(f, cv2.IMREAD_COLOR)
    s = 1536 / im.shape[1]
    im = cv2.resize(im, None, fx=s, fy=s, interpolation=cv2.INTER_AREA)
    cv2.imwrite(os.path.join(out, f"tex_{i:03d}.jpg"), im, [cv2.IMWRITE_JPEG_QUALITY, 92])
print(len(files), "textures")
