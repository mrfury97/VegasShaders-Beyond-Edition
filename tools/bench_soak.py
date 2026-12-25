#!/usr/bin/env python3
"""Multi-scene 32-bit VA & VRAM soak checker using F:\\NVR-bench memsample.py + run_slot.sh.

Runs a multi-scene sequence back-to-back against a staged Vegas Shaders build while
`memsample.py` samples FalloutNV.exe `PrivateUsage` (32-bit commit) and `WorkingSetSize`
every 2s, asserting zero crashes / log-gate errors and peak 32-bit private commit < 3.40 GB.

Usage:
  py -3.10 -I tools/bench_soak.py [--tree VS-audit-p13] [--scenes v-saloon,v-water1,v-strip-night,v-puddle1,v-reflection1]
"""
import argparse
import csv
import glob
import os
import re
import shlex
import subprocess
import sys
import time

GIT_BASH = r"E:\Git\bin\bash.exe"
BENCH_WORK = r"F:\NVR-bench\work"
RUN_SLOT_SH = "bench/deep-roadmap/multirun/run_slot.sh"
MEMSAMPLE_PY = os.path.join(BENCH_WORK, "bench", "deep-roadmap", "multirun", "memsample.py")
DEFAULT_SNAPSHOT = "snap-mo2-20261120-2257"
DEFAULT_SCENES = ["v-saloon", "v-water1", "v-strip-night", "v-puddle1", "v-reflection1"]
MO2_LIVE_TOML = r"E:\Mod Organizer 2 (Archive)-6194-2-1-5 (1)\overwrite\NVSE\Plugins\VegasShaders.toml"
MO2_FALLBACK_TOML = r"E:\Mod Organizer 2 (Archive)-6194-2-1-5 (1)\mods\VegasShaders-1.1.0\NVSE\Plugins\VegasShaders.toml"
TOOLS_DIR = os.path.dirname(os.path.abspath(__file__))
if TOOLS_DIR not in sys.path:
    sys.path.insert(0, TOOLS_DIR)
import stage_bench_tree  # noqa: E402
SCRATCH_DIR = r"F:\VS-scratch"
MAX_VA_GB = 3.40


def pick_run_toml(explicit: str) -> str:
    if explicit:
        return explicit
    for p in (MO2_LIVE_TOML, MO2_FALLBACK_TOML):
        if os.path.isfile(p):
            return p
    return ""


def parse_result(output: str):
    wall, run_dir, shots_dir, gate_line, verdict = "-", "", "", "", "FAIL"
    for line in output.splitlines():
        m_w = re.search(r"WALL:\s*(\d+\s*s)", line)
        if m_w:
            wall = m_w.group(1)
        if line.startswith("GATE:"):
            gate_line = line
        elif line.startswith("RESULT:"):
            if "RESULT: FAILED" in line or "RESULT: WAIT" in line:
                verdict = line
            else:
                parts = line.split()
                if len(parts) >= 3:
                    run_dir, shots_dir = parts[1], parts[2]
                verdict = "PASS"
    return verdict, wall, run_dir, shots_dir, gate_line


def parse_memsample_csv(csv_path: str) -> tuple[float, float, float, int]:
    """Return (first_pb_gb, peak_pb_gb, last_pb_gb, sample_count)."""
    samples: list[float] = []
    if not os.path.isfile(csv_path):
        return 0.0, 0.0, 0.0, 0
    with open(csv_path, encoding="utf-8", errors="replace", newline="") as f:
        r = csv.DictReader(f)
        for row in r:
            games = row.get("games", "")
            for m in re.finditer(r"private\s+([0-9]+(?:\.[0-9]+)?)", games):
                samples.append(float(m.group(1)))
    if not samples:
        return 0.0, 0.0, 0.0, 0
    return samples[0], max(samples), samples[-1], len(samples)


def run_soak_scene(scene: str, args, run_toml: str) -> dict:
    tag = f"soak-{int(time.time())}-{scene}"
    env_vars = [
        f"LOCKTAG={tag}",
        f"SLOT={args.slot}",
        "SLOT_NO_RETRY=1",
        f"SNAPSHOT={args.snapshot}",
        "STRICT_GATE=1",
        f"REQUIRE_GPUDRIVEN={1 if args.require_gpudriven else 0}",
    ]
    if run_toml:
        env_vars.append(f"RUN_TOML={shlex.quote(run_toml.replace(chr(92), '/'))}")
    label = f"soak-{scene}"
    sh_cmd = (
        "cd /f/NVR-bench/work && "
        + " ".join(env_vars)
        + f" sh {RUN_SLOT_SH} {scene} {args.list} {label} {args.tree}"
    )
    os.makedirs(SCRATCH_DIR, exist_ok=True)
    csv_path = os.path.join(SCRATCH_DIR, f"soak-mem-{scene}.csv")

    if args.dry_run:
        print(f"[DRY-RUN] memsample -> {csv_path}")
        print(f"[DRY-RUN] {GIT_BASH} -c \"{sh_cmd}\"")
        return {"scene": scene, "verdict": "DRY-RUN", "wall": "-", "gate": "-", "peak_gb": 0.0, "delta_gb": 0.0, "samples": 0}

    mem_proc = None
    if os.path.isfile(MEMSAMPLE_PY):
        mem_proc = subprocess.Popen(
            [sys.executable, "-I", MEMSAMPLE_PY, str(args.sample_secs), csv_path],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
    try:
        r = subprocess.run([GIT_BASH, "-c", sh_cmd], capture_output=True, text=True)
    finally:
        if mem_proc is not None and mem_proc.poll() is None:
            mem_proc.terminate()
            try:
                mem_proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                mem_proc.kill()

    combined = (r.stdout or "") + "\n" + (r.stderr or "")
    verdict, wall, run_dir, _, gate_line = parse_result(combined)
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
            if gr.returncode != 0 and verdict == "PASS":
                verdict = "FAIL (log_gate)"

    first_pb, peak_pb, last_pb, count = parse_memsample_csv(csv_path)
    if peak_pb > args.max_va_gb and verdict == "PASS":
        verdict = f"FAIL (VA {peak_pb:.2f}GB > {args.max_va_gb:.2f}GB)"
    return {
        "scene": scene,
        "verdict": verdict,
        "wall": wall,
        "gate": gate_line or "-",
        "peak_gb": peak_pb,
        "delta_gb": last_pb - first_pb,
        "samples": count,
        "run_dir": run_dir or "-",
    }


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--tree", default="VS-main", help="Staged tree under F:\\NVR-bench\\work")
    ap.add_argument("--list", default="install-check", help="Shot list name without .txt")
    ap.add_argument("--scenes", default="", help="Comma-separated scene list")
    ap.add_argument("--slot", default="auto")
    ap.add_argument("--snapshot", default=DEFAULT_SNAPSHOT)
    ap.add_argument("--run-toml", default="")
    ap.add_argument("--sample-secs", type=int, default=600)
    ap.add_argument("--max-va-gb", type=float, default=MAX_VA_GB)
    ap.add_argument("--no-require-gpudriven", dest="require_gpudriven", action="store_false", default=True)
    ap.add_argument("--sync", action="store_true", help="Sync --tree from repo + --dll before soaking")
    ap.add_argument("--dll", default=stage_bench_tree.DEFAULT_DLL)
    ap.add_argument("--skip-stage-check", action="store_true")
    ap.add_argument("--dry-run", action="store_true")
    a = ap.parse_args()

    tree_dir = a.tree if os.path.isabs(a.tree) else os.path.join(BENCH_WORK, a.tree)
    if a.sync and not a.dry_run:
        m = stage_bench_tree.stage_tree(tree_dir, stage_bench_tree.DEFAULT_REPO, a.dll)
        print(f"[sync] STAGED {tree_dir} ({m['branch']}+{m['commit']}, dll={m['dll_sha256'][:16]})")
    elif not a.skip_stage_check and not a.dry_run:
        probs = stage_bench_tree.check_tree(tree_dir, stage_bench_tree.DEFAULT_REPO)
        if probs:
            print(f"REFUSED: bench tree '{a.tree}' is stale (re-run with --sync):", file=sys.stderr)
            for p in probs:
                print(f"  - {p}", file=sys.stderr)
            return 2

    scenes = [s.strip() for s in a.scenes.split(",") if s.strip()] if a.scenes else list(DEFAULT_SCENES)
    run_toml = pick_run_toml(a.run_toml)

    rows = [run_soak_scene(sc, a, run_toml) for sc in scenes]
    print("\n=== bench_soak summary ===")
    any_fail = False
    for r in rows:
        if r["verdict"] not in ("PASS", "DRY-RUN"):
            any_fail = True
        print(
            f"  {r['scene']:15s} | {r['wall']:6s} | {r['verdict']} | "
            f"peakVA={r['peak_gb']:.2f}GB delta={r['delta_gb']:+.2f}GB ({r['samples']} samples) | {r['gate']}"
        )
    return 1 if any_fail else 0


if __name__ == "__main__":
    sys.exit(main())
