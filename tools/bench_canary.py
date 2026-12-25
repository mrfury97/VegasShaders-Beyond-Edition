#!/usr/bin/env python3
"""Local multi-scene bench canary runner for Vegas Shaders on F:\\NVR-bench.

Runs selected vanilla scenes via F:\\NVR-bench\\work\\bench\\deep-roadmap\\multirun\\run_slot.sh,
auto-verifies (or --sync stages) the bench tree via stage_bench_tree.py, checks log_gate.py
(--strict, optional --require-gpudriven) and shot_health.py (including pixel-corruption and
temporal flicker checks), and prints a concise pass/fail summary table.

Usage:
  py -3.10 -I tools/bench_canary.py [--sync] [--tree VS-main] [--list install-check] [--only v-saloon,v-water1]
  py -3.10 -I tools/bench_canary.py --sync --crowd [--extra actorperf|live-parity]
"""
import argparse
import glob
import os
import re
import shlex
import subprocess
import sys
import time

TOOLS_DIR = os.path.dirname(os.path.abspath(__file__))
if TOOLS_DIR not in sys.path:
    sys.path.insert(0, TOOLS_DIR)

import stage_bench_tree  # noqa: E402

GIT_BASH = r"E:\Git\bin\bash.exe"
BENCH_WORK = r"F:\NVR-bench\work"
RUN_SLOT_SH = "bench/deep-roadmap/multirun/run_slot.sh"
BUILD_EXTRA_PY = os.path.join(BENCH_WORK, "bench", "deep-roadmap", "multirun", "build_extra_profile.py")
EXTRA_PROFILES_DIR = os.path.join(BENCH_WORK, "bench", "extra-profiles")
DEFAULT_SNAPSHOT = "snap-mo2-20261120-2257"
DEFAULT_SCENES = ["v-saloon", "v-water1", "v-reflection1", "v-strip-night"]
CROWD_SCENES = ["v-strip-night", "v-reflection1"]
MO2_LIVE_TOML = r"E:\Mod Organizer 2 (Archive)-6194-2-1-5 (1)\overwrite\NVSE\Plugins\VegasShaders.toml"
MO2_FALLBACK_TOML = r"E:\Mod Organizer 2 (Archive)-6194-2-1-5 (1)\mods\VegasShaders-1.1.0\NVSE\Plugins\VegasShaders.toml"
KNOWN_EXTRA_PROFILES = {
    "fov",
    "pbr",
    "fov+pbr",
    "actorperf",
    "render-dlls",
    "fov+pbr+actorperf",
    "fov+pbr+render-dlls",
    "live-parity",
}


def pick_run_toml(explicit: str) -> str:
    if explicit:
        return explicit
    for p in (MO2_LIVE_TOML, MO2_FALLBACK_TOML):
        if os.path.isfile(p):
            return p
    return ""


def resolve_extra_dir(extra_arg: str, dry_run: bool = False) -> str:
    if not extra_arg:
        return ""
    if os.path.isdir(extra_arg):
        return extra_arg
    prof_dir = os.path.join(EXTRA_PROFILES_DIR, extra_arg)
    if extra_arg in KNOWN_EXTRA_PROFILES:
        if not dry_run and os.path.isfile(BUILD_EXTRA_PY):
            rc = subprocess.run([sys.executable, "-I", BUILD_EXTRA_PY, extra_arg], check=False).returncode
            if rc != 0:
                raise RuntimeError(f"build_extra_profile.py failed for profile '{extra_arg}' (rc={rc})")
        return prof_dir
    return prof_dir if os.path.isdir(prof_dir) else extra_arg


def parse_result(output: str):
    wall = "-"
    run_dir = ""
    shots_dir = ""
    gate_line = ""
    shot_line = ""
    verdict = "FAIL"
    for line in output.splitlines():
        m_w = re.search(r"WALL:\s*(\d+\s*s)", line)
        if m_w:
            wall = m_w.group(1)
        if line.startswith("GATE:"):
            gate_line = line
        elif line.startswith(("SHOTS:", "HEALTH:")):
            shot_line = line
        elif line.startswith("RESULT:"):
            if "RESULT: FAILED" in line or "RESULT: WAIT" in line:
                verdict = line
            else:
                parts = line.split()
                if len(parts) >= 3:
                    run_dir, shots_dir = parts[1], parts[2]
                verdict = "PASS"
    return verdict, wall, run_dir, shots_dir, gate_line, shot_line


def run_one(scene: str, args, run_toml: str) -> dict:
    tag = f"canary-{int(time.time())}-{scene}"
    env_vars = [
        f"LOCKTAG={tag}",
        f"SLOT={args.slot}",
        "SLOT_NO_RETRY=1",
        f"SNAPSHOT={args.snapshot}",
        f"STRICT_GATE={1 if args.strict else 0}",
        f"REQUIRE_GPUDRIVEN={1 if args.require_gpudriven else 0}",
    ]
    if run_toml:
        env_vars.append(f"RUN_TOML={shlex.quote(run_toml.replace(chr(92), '/'))}")
    if args.extra_dir:
        env_vars.append(f"SLOT_EXTRA={shlex.quote(args.extra_dir.replace(chr(92), '/'))}")
    label = f"canary-{scene}"
    sh_cmd = (
        "cd /f/NVR-bench/work && "
        + " ".join(env_vars)
        + f" sh {RUN_SLOT_SH} {scene} {args.list} {label} {args.tree}"
    )
    if args.dry_run:
        print(f"[DRY-RUN] {GIT_BASH} -c \"{sh_cmd}\"")
        return {"scene": scene, "verdict": "DRY-RUN", "wall": "-", "gate": "-", "shots": "-", "run_dir": "-"}

    r = subprocess.run([GIT_BASH, "-c", sh_cmd], capture_output=True, text=True)
    combined = (r.stdout or "") + "\n" + (r.stderr or "")
    verdict, wall, run_dir, shots_dir, gate_line, shot_line = parse_result(combined)
    if r.returncode != 0 and verdict == "PASS":
        verdict = f"FAIL (rc={r.returncode})"

    if not gate_line and run_dir and os.path.isdir(run_dir):
        logs = sorted(glob.glob(os.path.join(run_dir, "VegasShaders_*.log")))
        if logs:
            cmd = [sys.executable, "-I", os.path.join(TOOLS_DIR, "log_gate.py"), logs[-1], logs[-1], "--strict"]
            if args.require_gpudriven:
                cmd.append("--require-gpudriven")
            d3d = os.path.join(run_dir, "FalloutNV_d3d9.log")
            if os.path.isfile(d3d):
                cmd += ["--d3d9-log", d3d]
            gr = subprocess.run(cmd, capture_output=True, text=True)
            gate_line = next((l for l in gr.stdout.splitlines() if l.startswith("GATE:")), f"rc={gr.returncode}")
    if not shot_line and shots_dir and os.path.isdir(shots_dir):
        sh_cmd_py = [sys.executable, "-I", os.path.join(TOOLS_DIR, "shot_health.py"), shots_dir]
        if args.sequence:
            sh_cmd_py.append("--sequence")
        sr = subprocess.run(sh_cmd_py, capture_output=True, text=True)
        shot_line = next((l for l in sr.stdout.splitlines() if l.startswith(("SHOTS:", "HEALTH:"))), f"rc={sr.returncode}")

    return {
        "scene": scene,
        "verdict": verdict,
        "wall": wall,
        "gate": gate_line or "-",
        "shots": shot_line or "-",
        "run_dir": run_dir or "-",
    }


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--tree", default="VS-main", help="Staged tree under F:\\NVR-bench\\work (default: VS-main)")
    ap.add_argument("--list", default="", help="Shot list name without .txt (default: install-check, or actor-stress with --crowd)")
    ap.add_argument("--crowd", action="store_true", help="Run the NPC/FaceGen/envmap/motion stress list (actor-stress) on Strip + Goodsprings")
    ap.add_argument("--only", default="", help="Comma-separated scene subset")
    ap.add_argument("--slot", default="auto", help="Bench slot letter A/D/E or auto (default: auto)")
    ap.add_argument("--snapshot", default=DEFAULT_SNAPSHOT)
    ap.add_argument("--run-toml", default="")
    ap.add_argument("--extra", default="", help="Extra profile name (fov, pbr, fov+pbr, actorperf, render-dlls, live-parity) or directory path")
    ap.add_argument("--sync", action="store_true", help="Sync --tree from repo + --dll before running via stage_bench_tree.py")
    ap.add_argument("--dll", default=stage_bench_tree.DEFAULT_DLL, help="TEST DLL path when --sync is set")
    ap.add_argument("--skip-stage-check", action="store_true", help="Skip pre-launch tree staleness verification")
    ap.add_argument("--sequence", action="store_true", help="Force shot_health.py --sequence temporal flicker check")
    ap.add_argument("--no-strict", dest="strict", action="store_false", default=True)
    ap.add_argument("--no-require-gpudriven", dest="require_gpudriven", action="store_false", default=True)
    ap.add_argument("--dry-run", action="store_true")
    a = ap.parse_args(argv)

    if not a.list:
        a.list = "actor-stress" if a.crowd else "install-check"
    if a.crowd:
        a.sequence = True

    tree_dir = a.tree if os.path.isabs(a.tree) else os.path.join(BENCH_WORK, a.tree)
    repo_root = stage_bench_tree.DEFAULT_REPO

    if a.sync and not a.dry_run:
        m = stage_bench_tree.stage_tree(tree_dir, repo_root, a.dll)
        print(
            f"[sync] STAGED {tree_dir} ({m['branch']}+{m['commit']}, dll={m['dll_sha256'][:16]}, "
            f"resource +{m['resource_synced']['copied']}/-{m['resource_synced']['removed']}, "
            f"hlsl +{m['hlsl_synced']['copied']}/-{m['hlsl_synced']['removed']})"
        )
    elif not a.skip_stage_check and not a.dry_run:
        probs = stage_bench_tree.check_tree(tree_dir, repo_root)
        if probs:
            print(f"REFUSED: bench tree '{a.tree}' is stale or incomplete (re-run with --sync):", file=sys.stderr)
            for p in probs:
                print(f"  - {p}", file=sys.stderr)
            return 2

    if a.only:
        scenes = [s.strip() for s in a.only.split(",") if s.strip()]
    else:
        scenes = list(CROWD_SCENES if a.crowd else DEFAULT_SCENES)

    run_toml = pick_run_toml(a.run_toml)
    a.extra_dir = resolve_extra_dir(a.extra, dry_run=a.dry_run)

    rows = [run_one(sc, a, run_toml) for sc in scenes]
    print("\n=== bench_canary summary ===")
    any_fail = False
    for r in rows:
        if r["verdict"] not in ("PASS", "DRY-RUN"):
            any_fail = True
        print(f"  {r['scene']:15s} | {r['wall']:6s} | {r['verdict']} | {r['gate']} | {r['shots']} | {r['run_dir']}")
    return 1 if any_fail else 0


if __name__ == "__main__":
    sys.exit(main())
