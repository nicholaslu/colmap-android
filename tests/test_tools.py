#!/usr/bin/env python3
"""Tests of the project's tools and packaging; no phone or build needed.
Needs numpy:  python3 tests/test_tools.py
"""
import json
import pathlib
import re
import subprocess
import sys
import tempfile
import unittest

import numpy as np

ROOT = pathlib.Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import eval_poses  # noqa: E402


def rot(rng):
    q = rng.normal(size=4)
    return eval_poses.qvec_to_R(q), q / np.linalg.norm(q)


def rot_x(deg):
    a = np.radians(deg)
    return np.array([[1, 0, 0], [0, np.cos(a), -np.sin(a)], [0, np.sin(a), np.cos(a)]])


def qvec(R):
    w = np.sqrt(max(0, 1 + np.trace(R))) / 2
    return np.array([w, (R[2, 1] - R[1, 2]) / (4 * w), (R[0, 2] - R[2, 0]) / (4 * w),
                     (R[1, 0] - R[0, 1]) / (4 * w)])


def write(path, poses):
    """poses: name -> (R world-to-camera, camera centre)"""
    with open(path, "w") as f:
        f.write("# test\n")
        for i, (name, (R, c)) in enumerate(poses.items(), 1):
            q, t = qvec(R), -R @ c
            f.write(" ".join([str(i), *(f"{v:.12f}" for v in (*q, *t)), "1", name]) + "\n\n")


class EvalPoses(unittest.TestCase):
    """The accuracy figures in docs/study rest on tools/eval_poses.py."""

    def setUp(self):
        rng = np.random.default_rng(1)
        self.ref = {f"{i:019d}.jpg": (rot(rng)[0], rng.uniform(-2, 2, 3)) for i in range(40)}
        # Keep away from the 180 degree case the small qvec() above can't write.
        self.ref = {n: (R, c) for n, (R, c) in self.ref.items() if np.trace(R) > -0.8}
        S = rot(rng)[0]
        self.moved = {n: (R @ S.T, 0.37 * S @ c + [1, -2, 3]) for n, (R, c) in self.ref.items()}
        self.moved = {n: p for n, p in self.moved.items() if np.trace(p[0]) > -0.8}

    def run_eval(self, est):
        with tempfile.TemporaryDirectory() as d:
            write(f"{d}/ref.txt", self.ref)
            write(f"{d}/est.txt", est)
            return eval_poses.evaluate(f"{d}/ref.txt", [f"{d}/est.txt"])

    def test_other_frame_and_scale_is_no_error(self):
        r = self.run_eval(self.moved)
        self.assertEqual(r["registered"], len(self.moved))
        self.assertLess(r["rot_deg_max"], 1e-3)
        self.assertLess(r["pos_mm_max"], 1e-3)
        self.assertAlmostEqual(r["sim3_scale"], 1 / 0.37, places=6)

    def test_a_turned_camera_is_reported(self):
        name = next(iter(self.moved))
        R, c = self.moved[name]
        r = self.run_eval({**self.moved, name: (rot_x(5) @ R, c)})
        self.assertAlmostEqual(r["rot_deg_max"], 5, places=2)
        self.assertLess(r["rot_deg_median"], 1e-3)


class Tools(unittest.TestCase):
    def test_make_options(self):
        keys = ("fx", "fy", "cx", "cy", "k1", "k2", "p1", "p2", "k3")
        with tempfile.TemporaryDirectory() as d:
            p = pathlib.Path(d, "intrinsics.json")
            p.write_text(json.dumps({k: i + 0.5 for i, k in enumerate(keys)}))
            out = subprocess.check_output([sys.executable, str(ROOT / "tools/make_options.py"), str(p),
                                           "/img", "/out", "gpu=1"], text=True)
        opts = dict(line.split("=", 1) for line in out.split())
        self.assertEqual(opts["image_dir"], "/img")
        self.assertEqual(opts["gpu"], "1")
        self.assertEqual([float(opts[k]) for k in keys], [i + 0.5 for i in range(9)])


class Packaging(unittest.TestCase):
    def test_every_linked_component_has_its_licence_text(self):
        notices = (ROOT / "THIRD_PARTY_NOTICES.txt").read_text().lower()
        for line in (ROOT / "deps.lock").read_text().splitlines():
            name = line.split("|")[0]
            if line.startswith("#") or not line.strip() or name == "gradle":  # a build tool
                continue
            self.assertIn(name, notices)
        for other in ("vlfeat", "llvm", "lapack", "independent jpeg group"):
            self.assertIn(other, notices)

    def test_kotlin_jni_and_exports_agree(self):
        kt = (ROOT / "android/colmap/src/main/java/sfm/engine/SfmNative.kt").read_text()
        jni = (ROOT / "native/src/sfm_jni.cc").read_text()
        self.assertEqual(set(re.findall(r"external fun (\w+)", kt)),
                         set(re.findall(r"Java_sfm_engine_SfmNative_(\w+)", jni)))
        self.assertIn('loadLibrary("colmap_android")', kt)

    def test_error_codes_agree(self):
        kt = (ROOT / "android/colmap/src/main/java/sfm/engine/SfmNative.kt").read_text()
        h = (ROOT / "native/include/sfm_api.h").read_text()
        self.assertEqual(dict(re.findall(r"const val (OK|ERR_\w+) = (\d)", kt)),
                         dict(re.findall(r"SFM_(OK|ERR_\w+) = (\d)", h)))

    def test_version_is_in_the_changelog(self):
        version = (ROOT / "VERSION").read_text().strip()
        self.assertRegex(version, r"^\d+\.\d+\.\d+$")
        self.assertIn(f"## {version}", (ROOT / "CHANGELOG.md").read_text())


if __name__ == "__main__":
    unittest.main()
