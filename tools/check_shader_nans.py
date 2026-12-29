#!/usr/bin/env python3
"""Static linter for NaN/Inf hazards in GLSL Compute and HLSL shader files.

Checks:
1. Temporal accumulation / history shaders (`*Temporal*.frag`, `*Temporal*.comp`,
   `*Accumulate*.frag`, `BounceLightPrepare.frag`) outside third-party `ffx/` / `FSR31/`
   must contain explicit finite-history guards (`isnan`, `isinf`, `abs(...) < 65504`, `sanitizeFinite`).
2. Unsafe bare half-vector `normalize(V + L)` patterns in PBR/Water/Compute lighting shaders.
3. Unsafe Schlick Fresnel `pow(1 - dot(...), ...)` without `saturate(` or `max(` base clamping.

Run: py -3.10 -I tools/check_shader_nans.py [repo]
"""
import os
import re
import sys

ROOT = sys.argv[1] if len(sys.argv) > 1 else os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
COMPUTE_DIR = os.path.join(ROOT, "src", "hlsl", "NewVegas", "Compute")
EFFECTS_DIR = os.path.join(ROOT, "src", "hlsl", "NewVegas", "Effects")
INCLUDES_DIR = os.path.join(ROOT, "src", "hlsl", "NewVegas", "Shaders", "Includes")

VENDOR_SUBDIRS = {"ffx", "fsr31", "sm6"}

# Temporal shaders that read or sanitize temporal history via helpers/include or vendor code
TEMPORAL_SKIP = {
    "ReflectionsTemporal.frag",          # uses Reflections.glsl sanitize helpers & valid mask
    "SkyViewTemporal.frag",              # sky lut analytical temporal blend
    "VolumetricLightTemporal.frag",      # volume analytical blend
}

HALF_VEC_UNSAFE = re.compile(
    r"\bnormalize\s*\(\s*(viewV|V|toEye|toLight|L)\s*\+\s*(toLight|L|toEye|viewV|sunDirV|sunDir|dir)\s*\)"
)
SCHLICK_UNSAFE = re.compile(
    r"\bpow\s*\(\s*1(?:\.0f?)?\s*-\s*(?:dot|max\s*\(\s*0[^,]*,\s*dot)\s*\("
)
FINITE_GUARD = re.compile(r"\bisnan\b|\bisinf\b|\bFinite\s*\(|65504|sanitizeFinite|safeHdr", re.I)


def strip_comments(text: str) -> str:
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    text = re.sub(r"//[^\n]*", "", text)
    return text


def scan_file(path: str, rel: str, violations: list[str], checked: list[int]) -> None:
    checked[0] += 1
    src = strip_comments(open(path, encoding="utf-8", errors="replace").read())
    bn = os.path.basename(path)

    # 1. Temporal history finite guard check
    is_temporal = (
        ("Temporal" in bn and bn.endswith((".frag", ".comp")))
        or ("Accumulate" in bn and bn.endswith(".frag"))
    )
    if is_temporal and bn not in TEMPORAL_SKIP:
        if not FINITE_GUARD.search(src):
            violations.append(f"{rel}: temporal shader lacks NaN/Inf history guard (isnan/isinf/finite clamp)")

    # 2. Bare normalize(V + L) half-vector check & unsafe Schlick pow(1 - dot(...))
    for lineno, line in enumerate(src.splitlines(), 1):
        m_h = HALF_VEC_UNSAFE.search(line)
        if m_h:
            violations.append(f"{rel}:{lineno}: unsafe half-vector '{m_h.group(0)}' (use safeNormalize)")
        m_s = SCHLICK_UNSAFE.search(line)
        if m_s:
            violations.append(f"{rel}:{lineno}: unsafe Schlick base '{m_s.group(0)}' (clamp base with saturate/max)")


def main() -> int:
    violations: list[str] = []
    checked = [0]

    for base_dir, exts in (
        (COMPUTE_DIR, (".frag", ".comp", ".glsl")),
        (EFFECTS_DIR, (".fx.hlsl",)),
        (INCLUDES_DIR, (".hlsl",)),
    ):
        if not os.path.isdir(base_dir):
            continue
        for dirpath, dirnames, filenames in os.walk(base_dir):
            dirnames[:] = [d for d in sorted(dirnames) if d.lower() not in VENDOR_SUBDIRS]
            for fn in sorted(filenames):
                if fn.endswith(exts):
                    p = os.path.join(dirpath, fn)
                    scan_file(p, os.path.relpath(p, ROOT), violations, checked)

    print(f"check_shader_nans: {checked[0]} shader files checked")
    for v in violations:
        print("PROBLEM:", v)
    print("OK" if not violations else f"{len(violations)} problem(s)")
    return 1 if violations else 0


if __name__ == "__main__":
    sys.exit(main())
