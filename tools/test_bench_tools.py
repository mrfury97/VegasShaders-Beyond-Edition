#!/usr/bin/env python3
"""Unit tests for Vegas Shaders bench harness tools:
  - stage_bench_tree.py (TEST vs Release DLL marker, stale resource/shader detection)
  - shot_health.py (luma, neon/dark green & magenta/cyan corruption, NaN tile, 1-frame flicker vs smooth pan)
  - log_gate.py (NVActorPerf bridge invariant, GDW/ReflCube claim collapse, motion=ready, DXVK runtime summary)
  - abcmp.py (worst-64x64 tile diff catches localized regression hidden in whole-image mean)

Usage:
  py -3.10 -I tools/test_bench_tools.py
"""
import os
import shutil
import sys
import tempfile
import unittest

import numpy as np
from PIL import Image

TOOLS_DIR = os.path.dirname(os.path.abspath(__file__))
if TOOLS_DIR not in sys.path:
    sys.path.insert(0, TOOLS_DIR)

import log_gate  # noqa: E402
import shot_health  # noqa: E402
import stage_bench_tree  # noqa: E402

ABCMP_DIR = r"F:\NVR-bench\work\bench\autotest\tools"
if os.path.isdir(ABCMP_DIR) and ABCMP_DIR not in sys.path:
    sys.path.insert(0, ABCMP_DIR)
import abcmp  # noqa: E402


def make_scene_img(h=256, w=256, base_rgb=(95, 88, 78)):
    rng = np.random.default_rng(42)
    arr = np.empty((h, w, 3), dtype=np.float32)
    for c in range(3):
        arr[:, :, c] = base_rgb[c]
    arr += rng.uniform(-6.0, 6.0, size=arr.shape).astype(np.float32)
    return np.clip(arr, 0.0, 255.0)


class ShotHealthTests(unittest.TestCase):
    def test_clean_image_passes(self):
        img = make_scene_img()
        res = shot_health.analyze_image(img, "settle")
        self.assertFalse(res["bad"], res)
        self.assertEqual(res["status"], "OK")

    def test_neon_green_corruption_flagged(self):
        img = make_scene_img()
        # Simulate Lucky 38 chrome / Gambler eyes solid green patch (40x40)
        img[80:120, 80:120] = (18.0, 220.0, 22.0)
        res = shot_health.analyze_image(img, "burst-01")
        self.assertTrue(res["bad"], res)
        self.assertIn("COLOR_GREEN", res["status"])

    def test_dark_solid_green_wall_flagged(self):
        img = make_scene_img()
        # Simulate dark solid green StripWall (0x95 bucket corruption)
        img[64:160, 64:160] = (4.0, 68.0, 6.0)
        res = shot_health.analyze_image(img, "burst-01")
        self.assertTrue(res["bad"], res)
        self.assertIn("COLOR_GREEN", res["status"])

    def test_magenta_missing_shader_flagged(self):
        img = make_scene_img()
        img[32:72, 32:72] = (230.0, 12.0, 230.0)
        res = shot_health.analyze_image(img, "settle")
        self.assertTrue(res["bad"], res)
        self.assertIn("COLOR_MAGENTA", res["status"])

    def test_nan_black_tile_in_bright_scene_flagged(self):
        img = make_scene_img(base_rgb=(120, 115, 110))
        img[64:96, 64:96] = (0.0, 0.0, 0.0)
        res = shot_health.analyze_image(img, "settle")
        self.assertTrue(res["bad"], res)
        self.assertIn("NAN_TILE", res["status"])

    def test_debug_view_skips_color_check(self):
        img = make_scene_img()
        img[64:128, 64:128] = (0.0, 255.0, 0.0)
        res = shot_health.analyze_image(img, "cube-dv3")
        self.assertFalse(res["bad"], res)

    def test_one_frame_flicker_detected(self):
        f0 = make_scene_img()
        f1 = f0.copy()
        f2 = f0.copy()
        # 1-frame teleport / bright patch on frame 1 only (64x64 = 4 tiles)
        f1[96:160, 96:160] = (210.0, 200.0, 190.0)
        spikes = shot_health.detect_flicker_in_sequence([("f0.png", f0), ("f1.png", f1), ("f2.png", f2)])
        self.assertEqual(len(spikes), 1, spikes)
        self.assertEqual(spikes[0]["frame"], "f1.png")
        self.assertGreaterEqual(spikes[0]["hot_tiles"], 4)

    def test_single_marquee_bulb_ignored(self):
        f0 = make_scene_img()
        f1 = f0.copy()
        f2 = f0.copy()
        # Single isolated 32x32 tile (chasing neon bulb) should not false-trigger
        f1[64:96, 64:96] = (210.0, 200.0, 190.0)
        spikes = shot_health.detect_flicker_in_sequence([("f0.png", f0), ("f1.png", f1), ("f2.png", f2)])
        self.assertEqual(len(spikes), 0, spikes)

    def test_smooth_motion_not_flagged_as_flicker(self):
        # Monotonic linear brightness/pan shift across frames -> d_span ~= 2 * d_prev
        base = make_scene_img(base_rgb=(70, 70, 70))
        frames = []
        for i in range(5):
            f = np.clip(base + i * 20.0, 0.0, 255.0)
            frames.append((f"burst-0{i+1}.png", f))
        spikes = shot_health.detect_flicker_in_sequence(frames)
        self.assertEqual(len(spikes), 0, spikes)


class LogGateTests(unittest.TestCase):
    def _write_log(self, tmp, name, lines):
        p = os.path.join(tmp, name)
        with open(p, "w", encoding="utf-8") as f:
            f.write("\n".join(lines) + "\n")
        return p

    def test_actorperf_bridge_required_when_loaded(self):
        with tempfile.TemporaryDirectory() as tmp:
            base_lines = [
                "[13:00:01] D3D9 runtime: DXVK (<GAME>\\d3d9.dll)",
                "[13:00:01] UNOFFICIAL Vegas Shaders DXVK:Vegas Shaders DXVK extension 1.7 on DXVK v3.0.1-39-g06217f91 (push 240 bytes, subgroup 32): compute paths available",
                "[13:00:02] SESSION xNVSE plugins: NVActorPerf.dll, VegasShaders.dll",
                "[13:00:03] UNOFFICIAL GpuDrivenWorld: initialized (maxTextures=8192, indirectCount=yes, grass=ready, grassShadow=ready, leaves=ready, motion=ready)",
                "[13:00:03] UNOFFICIAL GpuDrivenWorld: ReflCube pass active (claimed=54 fallback=89 cmds=54 | vt=0 skin=0 noPpl=0 tex=0 mesh=89 cap=0)",
            ]
            bad_log = self._write_log(tmp, "bad.log", base_lines)
            good_log = self._write_log(
                tmp,
                "good.log",
                base_lines + ["[13:00:03] GPU DRIVEN WORLD: NVActorPerf.dll Phase 4 FaceGen-freeze bridge active"],
            )
            self.assertEqual(log_gate.main([bad_log, bad_log, "--strict", "--require-gpudriven"]), 1)
            self.assertEqual(log_gate.main([good_log, good_log, "--strict", "--require-gpudriven"]), 0)

    def test_reflcube_claim_collapse_fails_strict(self):
        with tempfile.TemporaryDirectory() as tmp:
            lines = [
                "[13:00:01] D3D9 runtime: DXVK (<GAME>\\d3d9.dll)",
                "[13:00:03] UNOFFICIAL GpuDrivenWorld: initialized (maxTextures=8192, indirectCount=yes, grass=ready, grassShadow=ready, leaves=ready, motion=ready)",
                "[13:00:03] UNOFFICIAL GpuDrivenWorld: ReflCube pass active (claimed=0 fallback=89 cmds=0 | vt=0 skin=0 noPpl=0 tex=0 mesh=89 cap=0)",
            ]
            p = self._write_log(tmp, "collapse.log", lines)
            self.assertEqual(log_gate.main([p, p, "--strict", "--require-gpudriven"]), 1)


class StageBenchTreeTests(unittest.TestCase):
    def test_stage_and_stale_detection(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo = os.path.join(tmp, "repo")
            tree = os.path.join(tmp, "tree")
            os.makedirs(os.path.join(repo, "NewVegasReloaded"))
            os.makedirs(os.path.join(repo, "resource"))
            os.makedirs(os.path.join(repo, "src", "hlsl", "NewVegas", "Compute"))
            with open(os.path.join(repo, "NewVegasReloaded", "NewVegasReloaded.vcxproj"), "w") as f:
                f.write("<TargetName>VegasShaders</TargetName>")
            with open(os.path.join(repo, "resource", "VegasShaders.defaults.toml"), "w") as f:
                f.write("SettingsVersion = 123\n")
            with open(os.path.join(repo, "src", "hlsl", "NewVegas", "Compute", "GpuWorld.spv"), "wb") as f:
                f.write(b"SPV1")

            test_dll = os.path.join(tmp, "VegasShaders.dll")
            with open(test_dll, "wb") as f:
                f.write(b"MZ...NVRAutoTest.shots.txt...")
            rel_dll = os.path.join(tmp, "VegasShaders_rel.dll")
            with open(rel_dll, "wb") as f:
                f.write(b"MZ...release-only...")

            self.assertTrue(stage_bench_tree.is_test_build_dll(test_dll))
            self.assertFalse(stage_bench_tree.is_test_build_dll(rel_dll))
            with self.assertRaises(RuntimeError):
                stage_bench_tree.stage_tree(tree, repo, rel_dll)

            stage_bench_tree.stage_tree(tree, repo, test_dll)
            self.assertEqual(stage_bench_tree.check_tree(tree, repo, test_dll), [])

            # Mutate repo shader -> check_tree must detect staleness
            with open(os.path.join(repo, "src", "hlsl", "NewVegas", "Compute", "GpuWorld.spv"), "wb") as f:
                f.write(b"SPV2_CHANGED")
            probs = stage_bench_tree.check_tree(tree, repo, test_dll)
            self.assertTrue(any("outdated" in p for p in probs), probs)


class AbCmpTileTests(unittest.TestCase):
    def test_localized_tile_diff_detected(self):
        a = make_scene_img(256, 256)
        b = a.copy()
        # Corrupt one 64x64 tile -> whole-image mean diff is small (~6.25), tile diff is ~100
        b[64:128, 128:192] = (10.0, 230.0, 10.0)
        td, tx, ty = abcmp.max_tile_diff(a, b, 64)
        self.assertGreater(td, 60.0)
        self.assertEqual((tx, ty), (128, 64))


if __name__ == "__main__":
    unittest.main(verbosity=2)
