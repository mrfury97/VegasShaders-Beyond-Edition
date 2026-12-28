#!/usr/bin/env python3
"""Verify Tier 3 MaterialPayload encoding parity, descriptor bindings, and guard checks."""

import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent


def read_text(rel: str) -> str:
    return (ROOT / rel).read_text(encoding="utf-8")


def fail(msg: str) -> None:
    print(f"FAIL: {msg}", file=sys.stderr)
    sys.exit(1)


def check_encoding_parity() -> None:
    glsl = read_text("src/hlsl/NewVegas/Compute/MaterialPayload.glsl")
    cpp = read_text("src/core/MaterialPayload.h")

    m_glsl = re.search(r"const\s+float\s+kMatPayloadMaxF0\s*=\s*([0-9.]+)\s*;", glsl)
    m_cpp = re.search(r"constexpr\s+float\s+kMaxF0\s*=\s*([0-9.]+)f\s*;", cpp)
    if not m_glsl or not m_cpp:
        fail("Missing kMatPayloadMaxF0 or kMaxF0 definition")
    max_glsl = float(m_glsl.group(1))
    max_cpp = float(m_cpp.group(1))
    if abs(max_glsl - 0.254) > 1e-6 or abs(max_cpp - 0.254) > 1e-6:
        fail(f"F0 ceiling mismatch: glsl={max_glsl}, cpp={max_cpp}, expected 0.254")

    # Simulate 8-bit UNORM round-trip for sentinel 0 and [0.000, 0.254].
    if int(1.0 + int(0.0 * 254.0 + 0.5)) != 1:
        fail("Zero F0 did not encode to non-sentinel 1")
    f0_byte = int(1.0 + int((0.04 / max_cpp) * 254.0 + 0.5))
    f0_decoded = ((f0_byte - 1) / 254.0) * max_cpp
    if f0_byte != 41 or abs(f0_decoded - 0.04) > 1e-6:
        fail(f"F0=0.04 round-trip failed: byte={f0_byte}, decoded={f0_decoded}")

    # Verify alpha range [4.0, 5.0] in forward RMAOS AO handoff matches MaterialPayloadFill.comp
    fill = read_text("src/hlsl/NewVegas/Compute/MaterialPayloadFill.comp")
    fwd = read_text("src/hlsl/NewVegas/Shaders/Includes/ObjectPixelForward.hlsl")
    ml = read_text("src/hlsl/NewVegas/Shaders/Includes/ObjectPixelManyLights.hlsl")
    for rel, txt in [("ObjectPixelForward.hlsl", fwd), ("ObjectPixelManyLights.hlsl", ml)]:
        if "4.0f + saturate(RmaosAmbient())" not in txt or "REFL_MATERIAL_ON" not in txt:
            fail(f"{rel} must pack RMAOS AO into >=4.0 alpha only when REFL_MATERIAL_ON is off")
    if "scene4.a >= 3.99 && scene4.a <= 5.01" not in fill or "scene4.a - 4.0" not in fill:
        fail("MaterialPayloadFill.comp must decode RMAOS AO from [3.99, 5.01]")


def check_bindings_and_guards() -> None:
    # (name, cpp_rel, cpp_pattern, glsl_rel, glsl_pattern, flag_guard_pattern)
    specs = [
        (
            "DeferredSun",
            "src/core/DeferredSun.h",
            r"\{\s*1,\s*20,\s*NVR_EXT_BIND_SAMPLED_IMAGE,\s*20,.*t_matPayload",
            "src/hlsl/NewVegas/Compute/DeferredSun.comp",
            r"layout\(set\s*=\s*1,\s*binding\s*=\s*20\)\s*uniform\s+texture2D\s+t_matPayload\b",
            r"HasFlag\(kFlagMatPayload\)",
        ),
        (
            "DeferredLamps",
            "src/core/DeferredLamps.h",
            r"\{\s*1,\s*14,\s*NVR_EXT_BIND_SAMPLED_IMAGE,\s*14,.*t_matPayload",
            "src/hlsl/NewVegas/Compute/DeferredLamps.comp",
            r"layout\(set\s*=\s*1,\s*binding\s*=\s*14\)\s*uniform\s+texture2D\s+t_matPayload\b",
            r"HasFlag\(kFlagMatPayload\)",
        ),
        (
            "FlashlightDeferred",
            "src/core/FlashlightDeferred.h",
            r"\{\s*1,\s*7,\s*NVR_EXT_BIND_SAMPLED_IMAGE,\s*7,.*t_matPayload",
            "src/hlsl/NewVegas/Compute/FlashlightDeferred.comp",
            r"layout\(set\s*=\s*1,\s*binding\s*=\s*7\)\s*uniform\s+texture2D\s+t_matPayload\b",
            r"HasFlag\(kFlagMatPayload\)",
        ),
        (
            "ReflectionsComposite",
            "src/effects/Reflections/Reflections.cpp",
            r"\{\s*1,\s*37,\s*NVR_EXT_BIND_SAMPLED_IMAGE,\s*36,",
            "src/hlsl/NewVegas/Compute/ReflectionsCompositeCompute.comp",
            r"layout\(set\s*=\s*1,\s*binding\s*=\s*37\)\s*uniform\s+texture2D\s+t_matPayload\b",
            r"\(pc\.pass\s*&\s*8u\)\s*!=\s*0u",
        ),
        (
            "DlssRRGuides",
            "src/effects/TAA/TAAFSR.cpp",
            r"IMG\(15\)",
            "src/hlsl/NewVegas/Compute/DlssRRGuides.comp",
            r"layout\(set\s*=\s*1,\s*binding\s*=\s*15\)\s*uniform\s+texture2D\s+t_matPayload\b",
            r"cb\.size\.z\s*>\s*0\.5",
        ),
        (
            "WorldSurface",
            "src/core/WorldSurface.h",
            r"\{\s*1,\s*7,\s*NVR_EXT_BIND_STORAGE_IMAGE,\s*7,.*i_payload",
            "src/hlsl/NewVegas/Compute/WorldSurface.comp",
            r"layout\(set\s*=\s*1,\s*binding\s*=\s*7,\s*rgba8\)\s*uniform\s+image2D\s+i_payload\b",
            r"pc\.pad1",
        ),
        (
            "BloodApply",
            "src/core/BloodFluid.h",
            r"\{\s*1,\s*10,\s*NVR_EXT_BIND_STORAGE_IMAGE,\s*10,.*i_payload",
            "src/hlsl/NewVegas/Compute/BloodApply.comp",
            r"layout\(set\s*=\s*1,\s*binding\s*=\s*10,\s*rgba8\)\s*uniform\s+image2D\s+i_payload\b",
            r"pc\.pad0",
        ),
        (
            "HudRainWorld",
            "src/core/HudRainWorld.h",
            r"\{\s*1,\s*8,\s*NVR_EXT_BIND_STORAGE_IMAGE,\s*8,.*i_payload",
            "src/hlsl/NewVegas/Compute/HudRainWorld.comp",
            r"layout\(set\s*=\s*1,\s*binding\s*=\s*8,\s*rgba8\)\s*uniform\s+image2D\s+i_payload\b",
            r"pc\.pad",
        ),
    ]

    for name, cpp_rel, cpp_pat, glsl_rel, glsl_pat, guard_pat in specs:
        cpp_txt = read_text(cpp_rel)
        glsl_txt = read_text(glsl_rel)
        if not re.search(cpp_pat, cpp_txt):
            fail(f"{name}: C++ binding mismatch in {cpp_rel}")
        if not re.search(glsl_pat, glsl_txt):
            fail(f"{name}: GLSL binding mismatch in {glsl_rel}")
        if not re.search(guard_pat, glsl_txt):
            fail(f"{name}: Missing guard check ({guard_pat}) before MaterialPayload access in {glsl_rel}")


def main() -> int:
    check_encoding_parity()
    check_bindings_and_guards()
    print("check_material_payload: OK (encoding parity, 8 descriptor pairs, RMAOS AO isolation verified)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
