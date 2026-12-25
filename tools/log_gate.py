"""Shader, log, and render-pipeline health gate for a Vegas Shaders build.

Compares two VegasShaders_*.log files (the previous build's and the new build's, same scene and settings) and fails when the new one has
a compile failure, a shader made again without a feature, a record that did not load, a [D3-FALLBACK] line, an INSTALL warning, an [ERROR],
a bindless/pipeline failure, or an OLD reflection shader hash that the old log did not have.
Also verifies render-pipeline invariants:
  - DXVK runtime / Vegas Shaders DXVK extension presence
  - GpuDrivenWorld initialization (including motion=ready under --strict --require-gpudriven)
  - GpuDrivenWorld / ReflCube claim-collapse detection (claimed=0 with high fallback)
  - NVActorPerf.dll Phase 4 FaceGen-freeze bridge activation whenever NVActorPerf.dll is loaded
Optionally inspects the shader cache (<binary>.failed.hlsl) and DXVK's FalloutNV_d3d9.log.

usage: py -3.10 -I tools/log_gate.py <old.log> <new.log>
         [--old-cache <Cache dir>] [--new-cache <Cache dir>]
         [--strict] [--require-gpudriven] [--d3d9-log <FalloutNV_d3d9.log>]
exit 0 = passed; 1 = failed; 2 = bad arguments.
"""
import argparse
import os
import re
import sys

PATTERNS = [
    r"did not compile",
    r"\bX4505\b",
    r"error X\d{4}",
    r"made again without",
    r"did not load",
    r"compiled without it",
    r"deferred record only",
    r"\[D3-FALLBACK\]",
    r"out of temp registers",
    r"\bFAILED\b",
    r"failed to compile",
    r"INSTALL warning",
    r"Reflections shader files.*\bOLD\b",
    r"\[ERROR\]",
    r"DrawBindlessIndirectCount failed",
    r"buffer upload failed",
    r"could not be created",
    r"pipeline .* failed",
]
RX = re.compile("|".join(PATTERNS), re.I)

# Lines that match a pattern word but report zero failures.
IGNORE = re.compile(r"DEFERRED RENDERER [0-9]+ frames|[^0-9]0 did not load|[^0-9]0 failed", re.I)

D3D9_ERR_RX = re.compile(r"(?:^|\s)err:\s|\bVK_ERROR_|Validation Error", re.I)
CLAIM_FB_RX = re.compile(r"\bclaimed=(\d+)\s+fallback=(\d+)\b")


def normalize(line: str) -> str:
    line = re.sub(r"^\[[^\]]*\]\s*", "", line.strip())
    line = re.sub(r"\(\s*\d+(\.\d+)? ms[^)]*\)", "", line)
    line = re.sub(r"\bf\d+\b", "f#", line)
    line = re.sub(r"0x[0-9A-Fa-f]+", "0x#", line)
    line = re.sub(r"\(known from an earlier start, or now\)", "", line)
    line = re.sub(r"known from an earlier start \(out of temp registers\): not compiled again", "(out of temp registers)", line)
    line = re.sub(r"this exact text did not compile at an earlier start \((X\d+)[^)]*\): not compiled again.*", r"did not compile (\1)", line)
    return re.sub(r"\s+", " ", line).strip()


def problems(path: str) -> dict:
    out = {}
    prev = ""
    with open(path, encoding="utf-8", errors="replace") as f:
        for raw in f:
            if RX.search(raw) and not IGNORE.search(raw):
                n = normalize(raw)
                key = (prev + " -> " + n) if re.match(r"^error X\d+", n) else n
                out[key] = out.get(key, 0) + 1
            if not re.match(r"^\s*$", raw):
                prev = normalize(raw)[:160]
    return out


def failed_records(cache: str) -> set:
    found = set()
    for root, _, files in os.walk(cache):
        for fn in files:
            if fn.endswith(".failed.hlsl"):
                found.add(os.path.relpath(os.path.join(root, fn[:-len(".failed.hlsl")]), cache).replace("\\", "/"))
    return found


def summarize_health(new_log: str) -> dict:
    dxvk_loader_line = None
    d3d9_runtime_line = None
    dxvk_ext_line = None
    refl_line = None
    gpu_init_line = None
    refl_cube_line = None
    refl_cube_claims = None
    gdw_claims = None
    actorperf_loaded = False
    actorperf_bridge_active = False
    install_warnings = []
    error_lines = []

    with open(new_log, encoding="utf-8", errors="replace") as f:
        for raw in f:
            s = raw.strip()
            if "DxvkLoader:" in s and "loaded" in s:
                dxvk_loader_line = normalize(s)
            if "D3D9 runtime:" in s and d3d9_runtime_line is None:
                d3d9_runtime_line = normalize(s)
            if "Vegas Shaders DXVK extension" in s and "compute paths available" in s and dxvk_ext_line is None:
                dxvk_ext_line = normalize(s)
            if "Reflections shader files" in s:
                refl_line = normalize(s)
            if "GpuDrivenWorld: initialized" in s:
                gpu_init_line = normalize(s)
            if "GpuDrivenWorld: ReflCube pass active" in s:
                refl_cube_line = normalize(s)
                m = CLAIM_FB_RX.search(s)
                if m:
                    refl_cube_claims = (int(m.group(1)), int(m.group(2)))
            elif ("GpuDrivenWorld" in s or "GPU DRIVEN WORLD" in s) and "ReflCube" not in s:
                m = CLAIM_FB_RX.search(s)
                if m:
                    gdw_claims = (int(m.group(1)), int(m.group(2)))
            if "SESSION xNVSE plugins:" in s and "NVActorPerf.dll" in s:
                actorperf_loaded = True
            if "NVActorPerf.dll Phase 4 FaceGen-freeze bridge active" in s:
                actorperf_bridge_active = True
            if "INSTALL warning" in s:
                install_warnings.append(normalize(s))
            if "[ERROR]" in s:
                error_lines.append(normalize(s))

    dxvk_summary = dxvk_loader_line
    if not dxvk_summary:
        parts = [p for p in (d3d9_runtime_line, dxvk_ext_line) if p]
        if parts:
            dxvk_summary = " | ".join(parts)

    return {
        "dxvk": dxvk_summary,
        "dxvk_loader": dxvk_loader_line,
        "d3d9_runtime": d3d9_runtime_line,
        "refl_files": refl_line,
        "gpu_init": gpu_init_line,
        "refl_cube": refl_cube_line,
        "refl_cube_claims": refl_cube_claims,
        "gdw_claims": gdw_claims,
        "actorperf_loaded": actorperf_loaded,
        "actorperf_bridge_active": actorperf_bridge_active,
        "install_warnings": install_warnings,
        "errors": error_lines,
    }


def scan_d3d9_log(path: str) -> list:
    hits = []
    with open(path, encoding="utf-8", errors="replace") as f:
        for raw in f:
            if D3D9_ERR_RX.search(raw):
                hits.append(raw.strip())
    return hits


def parse_args(argv):
    ap = argparse.ArgumentParser(description="Compare VegasShaders logs and check build health.")
    ap.add_argument("old_log")
    ap.add_argument("new_log")
    ap.add_argument("--old-cache", dest="old_cache", default=None)
    ap.add_argument("--new-cache", dest="new_cache", default=None)
    ap.add_argument("--strict", action="store_true", help="Fail on any INSTALL warning, [ERROR], OLD reflection shader hash, or pipeline invariant failure")
    ap.add_argument("--require-gpudriven", action="store_true", help="Fail if GpuDrivenWorld: initialized is missing from new_log")
    ap.add_argument("--d3d9-log", dest="d3d9_log", default=None, help="Optional FalloutNV_d3d9.log path to check for DXVK/Vulkan errors")
    return ap.parse_args(argv)


def main(argv) -> int:
    try:
        args = parse_args(argv)
    except SystemExit as e:
        return int(e.code) if e.code else 2

    if not os.path.isfile(args.old_log) or not os.path.isfile(args.new_log):
        print(f"ERROR: missing log file ({args.old_log} or {args.new_log})", file=sys.stderr)
        return 2

    old, new = problems(args.old_log), problems(args.new_log)
    added = sorted(k for k in new if k not in old)
    gone = sorted(k for k in old if k not in new)
    bad = bool(added)
    print(f"old: {sum(old.values())} problem lines ({len(old)} kinds) | new: {sum(new.values())} ({len(new)} kinds)")
    for k in added:
        print("NEW   ", k)
    for k in gone:
        print("gone  ", k)

    if args.new_cache:
        nf = failed_records(args.new_cache)
        of = failed_records(args.old_cache) if args.old_cache else set()
        for r in sorted(nf - of):
            print("NEW failed record (cache):", r)
            bad = True
        for r in sorted(of - nf):
            print("gone failed record (cache):", r)

    health = summarize_health(args.new_log)
    print("HEALTH SUMMARY:")
    print("  DXVK runtime:", health["dxvk"] or "(not logged)")
    if health["refl_files"]:
        refl_status = "all this build's" if "all this build's" in health["refl_files"] else health["refl_files"]
    else:
        refl_status = "(not logged)"
    print("  Reflections shaders:", refl_status)
    print("  GpuDrivenWorld:", health["gpu_init"] or "(not initialized)")
    if health["refl_cube"]:
        print("  GpuDrivenWorld ReflCube:", health["refl_cube"])
    if health["actorperf_loaded"]:
        ap_status = "active" if health["actorperf_bridge_active"] else "MISSING (NVActorPerf.dll loaded)"
        print("  NVActorPerf bridge:", ap_status)
    print(f"  INSTALL warnings: {len(health['install_warnings'])} | [ERROR] lines: {len(health['errors'])}")

    if args.strict:
        if health["install_warnings"]:
            print("STRICT FAIL: INSTALL warnings present in new log")
            for w in health["install_warnings"]:
                print(" ", w)
            bad = True
        if health["errors"]:
            print("STRICT FAIL: [ERROR] lines present in new log")
            for e in health["errors"]:
                print(" ", e)
            bad = True
        if health["refl_files"] and ("all this build's" not in health["refl_files"] or re.search(r"\bOLD\b", health["refl_files"])):
            print("STRICT FAIL: Reflections shader files not all this build's")
            bad = True

    if args.require_gpudriven:
        if not health["gpu_init"]:
            print("FAIL: --require-gpudriven set, but GpuDrivenWorld: initialized not found in new log")
            bad = True
        else:
            if args.strict and "motion=ready" not in health["gpu_init"]:
                print("STRICT FAIL: GpuDrivenWorld initialized without motion=ready")
                bad = True
            if health["actorperf_loaded"] and not health["actorperf_bridge_active"]:
                print("FAIL: NVActorPerf.dll is loaded, but GDW Phase 4 FaceGen-freeze bridge did not activate")
                bad = True
            if args.strict and health["refl_cube_claims"] is not None:
                rc_claimed, rc_fb = health["refl_cube_claims"]
                if rc_claimed == 0 and rc_fb >= 20:
                    print(f"STRICT FAIL: ReflCube GDW claim collapse (claimed=0, fallback={rc_fb})")
                    bad = True
            if args.strict and health["gdw_claims"] is not None:
                g_claimed, g_fb = health["gdw_claims"]
                if g_claimed == 0 and g_fb >= 50:
                    print(f"STRICT FAIL: GpuDrivenWorld claim collapse (claimed=0, fallback={g_fb})")
                    bad = True

    if args.d3d9_log:
        if not os.path.isfile(args.d3d9_log):
            print(f"ERROR: d3d9 log not found: {args.d3d9_log}", file=sys.stderr)
            return 2
        d3_errs = scan_d3d9_log(args.d3d9_log)
        print(f"  DXVK d3d9 log errors: {len(d3_errs)}")
        for e in d3_errs[:10]:
            print(" ", e)
        if d3_errs:
            bad = True

    print("GATE:", "FAIL" if bad else "PASS")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
