#!/usr/bin/env python3
"""Stage or verify a synced Vegas Shaders bench tree under F:\\NVR-bench\\work\\<tree>.

Prevents stale-tree bench failures (e.g. mismatched VegasShaders.defaults.toml, OLD reflection
shaders, or missing Compute/*.spv) by syncing DLL/PDB, vcxproj, resource/, and src/hlsl/NewVegas/
together and recording a manifest. Also verifies the staged DLL is a TEST build (has NVR test
tools compiled in) unless --allow-release is passed.

Usage:
  py -3.10 -I tools/stage_bench_tree.py [--tree VS-main]
  py -3.10 -I tools/stage_bench_tree.py --tree VS-main --check
"""
import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
import time

DEFAULT_REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_BENCH_WORK = r"F:\NVR-bench\work"
DEFAULT_DLL = r"F:\VS-build\VegasShaders.dll"
TEST_BUILD_MARKER = b"NVRAutoTest.shots.txt"


def sha256_file(path: str) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while True:
            chunk = f.read(1 << 20)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


def is_test_build_dll(dll_path: str) -> bool:
    """Return True if VegasShaders.dll was built without ReleaseBuild.h (contains test tools)."""
    with open(dll_path, "rb") as f:
        data = f.read()
    return TEST_BUILD_MARKER in data


def tree_inventory(root: str, skip_rel_dirs=()) -> dict:
    """Return {rel_posix_path: (size, sha256)} for all files under root."""
    skip_norm = {d.replace("\\", "/").strip("/").lower() for d in skip_rel_dirs}
    inv = {}
    if not os.path.isdir(root):
        return inv
    for dp, dn, fn in os.walk(root):
        rel_dp = os.path.relpath(dp, root).replace("\\", "/")
        if rel_dp == ".":
            rel_dp = ""
        # Prune skipped dirs
        keep_dn = []
        for d in dn:
            sub = f"{rel_dp}/{d}".strip("/").lower()
            if sub not in skip_norm:
                keep_dn.append(d)
        dn[:] = keep_dn
        for f in fn:
            rel = f"{rel_dp}/{f}".strip("/")
            full = os.path.join(dp, f)
            inv[rel] = (os.path.getsize(full), sha256_file(full))
    return inv


def sync_dir_mirror(src: str, dst: str, skip_rel_dirs=()) -> tuple[int, int]:
    """Incrementally mirror src -> dst (skipping skip_rel_dirs). Returns (copied, removed)."""
    skip_norm = {d.replace("\\", "/").strip("/").lower() for d in skip_rel_dirs}
    os.makedirs(dst, exist_ok=True)
    src_rels = set()
    copied = 0
    for dp, dn, fn in os.walk(src):
        rel_dp = os.path.relpath(dp, src).replace("\\", "/")
        if rel_dp == ".":
            rel_dp = ""
        dn[:] = [d for d in dn if f"{rel_dp}/{d}".strip("/").lower() not in skip_norm]
        for f in fn:
            rel = f"{rel_dp}/{f}".strip("/")
            src_rels.add(rel.lower())
            s = os.path.join(dp, f)
            d = os.path.join(dst, rel.replace("/", os.sep))
            os.makedirs(os.path.dirname(d), exist_ok=True)
            if (
                not os.path.isfile(d)
                or os.path.getsize(s) != os.path.getsize(d)
                or int(os.path.getmtime(s)) != int(os.path.getmtime(d))
            ):
                shutil.copy2(s, d)
                copied += 1

    removed = 0
    for dp, dn, fn in os.walk(dst, topdown=False):
        rel_dp = os.path.relpath(dp, dst).replace("\\", "/")
        if rel_dp == ".":
            rel_dp = ""
        for f in fn:
            rel = f"{rel_dp}/{f}".strip("/")
            if rel.lower() not in src_rels:
                os.remove(os.path.join(dp, f))
                removed += 1
        if rel_dp and not os.listdir(dp):
            os.rmdir(dp)
    return copied, removed


def git_info(repo: str) -> tuple[str, str]:
    try:
        sha = subprocess.check_output(
            ["git", "-C", repo, "rev-parse", "--short", "HEAD"], text=True, stderr=subprocess.DEVNULL
        ).strip()
        branch = subprocess.check_output(
            ["git", "-C", repo, "rev-parse", "--abbrev-ref", "HEAD"], text=True, stderr=subprocess.DEVNULL
        ).strip()
        return branch, sha
    except Exception:
        return "unknown", "unknown"


def check_tree(tree_dir: str, repo: str, dll_path: str = "", allow_release: bool = False) -> list[str]:
    """Return list of staleness/integrity problems (empty list = clean & synced)."""
    problems = []
    staged_dll = os.path.join(tree_dir, "build", "optimized", "VegasShaders.dll")
    staged_proj = os.path.join(tree_dir, "NewVegasReloaded", "NewVegasReloaded.vcxproj")
    if not os.path.isdir(tree_dir):
        return [f"tree directory does not exist: {tree_dir}"]
    if not os.path.isfile(staged_dll):
        problems.append(f"missing staged DLL: {staged_dll}")
    else:
        if not allow_release and not is_test_build_dll(staged_dll):
            problems.append("staged VegasShaders.dll appears to be a Release build (missing NVRAutoTest.shots.txt marker)")
        if dll_path and os.path.isfile(dll_path):
            if sha256_file(staged_dll) != sha256_file(dll_path):
                problems.append(f"staged DLL differs from {dll_path}")
    if not os.path.isfile(staged_proj):
        problems.append(f"missing vcxproj: {staged_proj}")

    # Verify defaults.toml & materials
    for rel in ("VegasShaders.defaults.toml", "VegasShaders.materials.txt"):
        s = os.path.join(repo, "resource", rel)
        d = os.path.join(tree_dir, "resource", rel)
        if os.path.isfile(s):
            if not os.path.isfile(d):
                problems.append(f"missing resource/{rel} in tree")
            elif sha256_file(s) != sha256_file(d):
                problems.append(f"stale resource/{rel} in tree (differs from repo)")

    # Verify src/hlsl/NewVegas (excluding Shaders/Cache)
    src_hlsl = tree_inventory(os.path.join(repo, "src", "hlsl", "NewVegas"), skip_rel_dirs=("Shaders/Cache",))
    dst_hlsl = tree_inventory(os.path.join(tree_dir, "src", "hlsl", "NewVegas"), skip_rel_dirs=("Shaders/Cache",))
    missing = sorted(set(src_hlsl) - set(dst_hlsl))
    extra = sorted(set(dst_hlsl) - set(src_hlsl))
    changed = sorted(k for k in (set(src_hlsl) & set(dst_hlsl)) if src_hlsl[k] != dst_hlsl[k])
    if missing:
        problems.append(f"src/hlsl/NewVegas missing {len(missing)} file(s), e.g. {missing[0]}")
    if extra:
        problems.append(f"src/hlsl/NewVegas has {len(extra)} stale extra file(s), e.g. {extra[0]}")
    if changed:
        problems.append(f"src/hlsl/NewVegas has {len(changed)} outdated file(s), e.g. {changed[0]}")

    return problems


def stage_tree(tree_dir: str, repo: str, dll_path: str, allow_release: bool = False) -> dict:
    if not os.path.isfile(dll_path):
        raise FileNotFoundError(f"DLL not found: {dll_path}")
    if not allow_release and not is_test_build_dll(dll_path):
        raise RuntimeError(
            f"{dll_path} appears to be a Release build (missing NVRAutoTest.shots.txt test-tools marker). "
            "Build a TEST DLL without src/core/ReleaseBuild.h first, or pass --allow-release."
        )

    opt_dir = os.path.join(tree_dir, "build", "optimized")
    proj_dir = os.path.join(tree_dir, "NewVegasReloaded")
    os.makedirs(opt_dir, exist_ok=True)
    os.makedirs(proj_dir, exist_ok=True)

    dst_dll = os.path.join(opt_dir, "VegasShaders.dll")
    shutil.copy2(dll_path, dst_dll)
    pdb_src = os.path.splitext(dll_path)[0] + ".pdb"
    if os.path.isfile(pdb_src):
        shutil.copy2(pdb_src, os.path.join(opt_dir, "VegasShaders.pdb"))

    shutil.copy2(
        os.path.join(repo, "NewVegasReloaded", "NewVegasReloaded.vcxproj"),
        os.path.join(proj_dir, "NewVegasReloaded.vcxproj"),
    )

    res_copied, res_removed = sync_dir_mirror(
        os.path.join(repo, "resource"),
        os.path.join(tree_dir, "resource"),
    )
    hlsl_copied, hlsl_removed = sync_dir_mirror(
        os.path.join(repo, "src", "hlsl", "NewVegas"),
        os.path.join(tree_dir, "src", "hlsl", "NewVegas"),
        skip_rel_dirs=("Shaders/Cache",),
    )

    branch, sha = git_info(repo)
    dll_hash = sha256_file(dst_dll)
    defaults_path = os.path.join(tree_dir, "resource", "VegasShaders.defaults.toml")
    defaults_hash = sha256_file(defaults_path) if os.path.isfile(defaults_path) else ""
    now_str = time.strftime("%Y-%m-%d %H:%M:%S")

    with open(os.path.join(tree_dir, "TREE-INFO.txt"), "w", encoding="ascii") as f:
        f.write(f"VegasShaders {branch}+{sha} staged {now_str} dll={dll_hash[:16]}\n")

    manifest = {
        "branch": branch,
        "commit": sha,
        "staged_at": now_str,
        "dll_sha256": dll_hash,
        "defaults_sha256": defaults_hash,
        "resource_synced": {"copied": res_copied, "removed": res_removed},
        "hlsl_synced": {"copied": hlsl_copied, "removed": hlsl_removed},
    }
    with open(os.path.join(tree_dir, ".stage-manifest.json"), "w", encoding="utf-8") as f:
        json.dump(manifest, f, indent=2)
    return manifest


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--tree", default="VS-main", help="Tree name under F:\\NVR-bench\\work (default: VS-main)")
    ap.add_argument("--bench-work", default=DEFAULT_BENCH_WORK, help="Bench work directory")
    ap.add_argument("--repo", default=DEFAULT_REPO, help="VegasShaders repo root")
    ap.add_argument("--dll", default=DEFAULT_DLL, help="Path to built TEST VegasShaders.dll")
    ap.add_argument("--check", action="store_true", help="Verify tree sync without modifying it")
    ap.add_argument("--check-dll", action="store_true", help="With --check, also require DLL to match --dll")
    ap.add_argument("--allow-release", action="store_true", help="Skip TEST-build marker verification")
    a = ap.parse_args(argv)

    tree_dir = a.tree if os.path.isabs(a.tree) else os.path.join(a.bench_work, a.tree)

    if a.check:
        probs = check_tree(tree_dir, a.repo, a.dll if a.check_dll else "", allow_release=a.allow_release)
        if probs:
            print(f"STAGE CHECK FAIL ({tree_dir}):")
            for p in probs:
                print(f"  - {p}")
            return 1
        print(f"STAGE CHECK PASS ({tree_dir})")
        return 0

    try:
        m = stage_tree(tree_dir, a.repo, a.dll, allow_release=a.allow_release)
    except Exception as e:
        print(f"STAGE FAIL: {e}", file=sys.stderr)
        return 1

    print(
        f"STAGED {tree_dir} ({m['branch']}+{m['commit']}, dll={m['dll_sha256'][:16]}, "
        f"resource +{m['resource_synced']['copied']}/-{m['resource_synced']['removed']}, "
        f"hlsl +{m['hlsl_synced']['copied']}/-{m['hlsl_synced']['removed']})"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
