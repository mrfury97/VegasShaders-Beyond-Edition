"""Validate bench PNG screenshots for luma, pixel/color corruption, 1-frame flicker, and sky fairness.

Checks:
  1. Luma health: BLACK (mean < 2.0) and WHITEOUT (mean > 250.0 or >50% saturated white).
  2. Pixel/color corruption (auto-skipped on debug/Pip-Boy slugs; disable with --no-color-check):
     - COLOR_GREEN: unnatural solid/neon green bucket-corruption patches (calibrated against live
       RenderPassStandardHook 0x248/0x95 captures vs 150 clean FNV bench PNGs: 100% recall, 0% FP).
     - COLOR_MAGENTA / COLOR_CYAN: missing-shader magenta or broken-constant cyan patches.
     - NAN_TILE: isolated exact-zero 32x32 tile surrounded on all 4 sides by bright (>=35) tiles.
  3. Temporal 1-frame flicker (auto-runs on any matching numeric sequence >= 3 shots such as
     burst-001..005 / motion-01..05, or across all non-waypoint frames with --sequence):
     - Flags 1-frame spikes where frame i diverges sharply from BOTH i-1 and i+1 on a 32x32 tile
       while i-1 and i+1 closely agree (catches flashing meshes and 1-frame NPC/Havok teleports
       without false-triggering on smooth camera/actor motion).
  4. Sky fairness (when two shot directories are given): sky-per-shot.json weather + hour match.

Usage:
  py -3.10 -I tools/shot_health.py <shots_dir_A> [<shots_dir_B>] [--max-hour-diff 0.05] [--sequence] [--no-color-check]
Exit: 0 = healthy; 1 = BLACK/WHITEOUT/COLOR_*/NAN_TILE/FLICKER/UNFAIR; 2 = bad arguments.
"""
import argparse
import glob
import json
import os
import re
import sys

import numpy as np
from PIL import Image

SKIP_COLOR_KEYWORDS = ("dv", "debug", "pipboy", "pip-", "cube-world")


def slug_from_png(fn: str) -> str:
    base = os.path.splitext(os.path.basename(fn))[0]
    m = re.match(r"^NeonSelfTest_\d{2}-\d{2}-\d{2}_(?:ab_)?\d+_(.+)$", base)
    return m.group(1) if m else base


def sequence_prefix(slug: str):
    """If slug ends in -<digits> (e.g. burst-001, motion-02), return prefix; else None."""
    if slug.startswith("_"):
        return None
    m = re.match(r"^(.+)-\d+$", slug)
    return m.group(1) if m else None


def analyze_image(img: np.ndarray, slug: str, check_color: bool = True) -> dict:
    """Inspect a float32 RGB image (H, W, 3) in [0, 255]."""
    h, w = img.shape[:2]
    r, g, b = img[:, :, 0], img[:, :, 1], img[:, :, 2]
    luma = 0.2126 * r + 0.7152 * g + 0.0722 * b
    mean_l = float(luma.mean())
    mn = float(luma.min())
    mx = float(luma.max())
    white_frac = float(np.mean(np.all(img >= 254.0, axis=2)))

    reasons = []
    if mean_l < 2.0:
        reasons.append("BLACK")
    elif mean_l > 250.0 or white_frac > 0.50:
        reasons.append("WHITEOUT")

    green_pct = 0.0
    green_hot = 0
    mag_pct = 0.0
    mag_hot = 0
    cyan_pct = 0.0
    cyan_hot = 0
    nan_tiles = 0

    skip_color = any(k in slug.lower() for k in SKIP_COLOR_KEYWORDS)
    if check_color and not skip_color and not reasons and h >= 64 and w >= 64:
        cmax = np.maximum(np.maximum(r, g), b)
        cmin = np.minimum(np.minimum(r, g), b)
        sat = np.where(cmax > 1.0, (cmax - cmin) / np.maximum(cmax, 1.0), 0.0)

        th, tw = (h // 32) * 32, (w // 32) * 32
        ny, nx = th // 32, tw // 32

        # Solid/neon green corruption (both bright chrome/eye green and dark solid StripWall green)
        green_bright = (g >= 90.0) & ((g - r) >= 45.0) & ((g - b) >= 55.0) & (sat >= 0.55)
        green_dark = (g >= 45.0) & ((g - r) >= 35.0) & ((g - b) >= 40.0) & (sat >= 0.78)
        green_mask = green_bright | green_dark
        green_pct = float(green_mask.mean()) * 100.0
        gtiles = green_mask[:th, :tw].reshape(ny, 32, nx, 32).mean(axis=(1, 3))
        green_hot = int(np.sum(gtiles >= 0.25))
        if green_hot >= 1 or green_pct >= 0.15:
            reasons.append(f"COLOR_GREEN({green_pct:.2f}%,hot32={green_hot})")

        # Missing-shader magenta
        mag_mask = (r >= 180.0) & (b >= 180.0) & (g <= 50.0) & (sat >= 0.65)
        mag_pct = float(mag_mask.mean()) * 100.0
        mtiles = mag_mask[:th, :tw].reshape(ny, 32, nx, 32).mean(axis=(1, 3))
        mag_hot = int(np.sum(mtiles >= 0.25))
        if mag_hot >= 1 or mag_pct >= 0.15:
            reasons.append(f"COLOR_MAGENTA({mag_pct:.2f}%,hot32={mag_hot})")

        # Solid cyan corruption
        cyan_mask = (g >= 200.0) & (b >= 200.0) & (r <= 35.0) & (sat >= 0.75)
        cyan_pct = float(cyan_mask.mean()) * 100.0
        ctiles = cyan_mask[:th, :tw].reshape(ny, 32, nx, 32).mean(axis=(1, 3))
        cyan_hot = int(np.sum(ctiles >= 0.35))
        if cyan_hot >= 2 or cyan_pct >= 0.30:
            reasons.append(f"COLOR_CYAN({cyan_pct:.2f}%,hot32={cyan_hot})")

        # Isolated exact-zero 32x32 tile surrounded by bright neighbors (NaN/corrupt tile)
        if mean_l >= 18.0 and ny >= 3 and nx >= 3:
            ltiles_max = luma[:th, :tw].reshape(ny, 32, nx, 32).max(axis=(1, 3))
            ltiles_mean = luma[:th, :tw].reshape(ny, 32, nx, 32).mean(axis=(1, 3))
            zero_inner = ltiles_max[1:-1, 1:-1] == 0.0
            bright_nbrs = (
                (ltiles_mean[:-2, 1:-1] >= 35.0)
                & (ltiles_mean[2:, 1:-1] >= 35.0)
                & (ltiles_mean[1:-1, :-2] >= 35.0)
                & (ltiles_mean[1:-1, 2:] >= 35.0)
            )
            nan_tiles = int(np.sum(zero_inner & bright_nbrs))
            if nan_tiles >= 1:
                reasons.append(f"NAN_TILE({nan_tiles})")

    status = "OK" if not reasons else ",".join(reasons)
    return {
        "w": w,
        "h": h,
        "mean_l": mean_l,
        "min_l": mn,
        "max_l": mx,
        "status": status,
        "bad": bool(reasons),
        "green_pct": green_pct,
        "green_hot": green_hot,
        "mag_pct": mag_pct,
        "nan_tiles": nan_tiles,
    }


def tile_means_32(img: np.ndarray) -> np.ndarray:
    """Return (ny, nx, 3) mean RGB per 32x32 tile with top-right overlay masked."""
    arr = img.copy()
    h, w = arr.shape[:2]
    if h >= 48 and w >= 220:
        arr[0:48, -220:] = 0.0
    th, tw = (h // 32) * 32, (w // 32) * 32
    return arr[:th, :tw].reshape(th // 32, 32, tw // 32, 32, 3).mean(axis=(1, 3))


def detect_flicker_in_sequence(frames: list[tuple[str, np.ndarray]], spike_thresh: float = 28.0, min_tiles: int = 2) -> list[dict]:
    """Detect 1-frame temporal outliers across an ordered list of (name, img) frames.

    A 1-frame flicker/teleport causes frame i to diverge sharply from BOTH i-1 and i+1
    on at least `min_tiles` 32x32 tiles while i-1 and i+1 closely agree on those tiles.
    (Requiring >= 2 tiles avoids false positives from single chasing marquee bulbs.)
    """
    if len(frames) < 3:
        return []
    tiles = [tile_means_32(im) for _, im in frames]
    spikes = []
    for i in range(1, len(frames) - 1):
        t_prev, t_cur, t_next = tiles[i - 1], tiles[i], tiles[i + 1]
        if t_prev.shape != t_cur.shape or t_cur.shape != t_next.shape:
            continue
        d_prev = np.abs(t_cur - t_prev).mean(axis=2)
        d_next = np.abs(t_cur - t_next).mean(axis=2)
        d_span = np.abs(t_next - t_prev).mean(axis=2)
        d_min = np.minimum(d_prev, d_next)
        score = d_min - 1.5 * d_span
        mask = (score >= spike_thresh) & (d_min >= 35.0) & (d_span < 18.0)
        hot_count = int(np.sum(mask))
        if hot_count >= min_tiles:
            masked_score = np.where(mask, score, -1e9)
            best_flat = int(np.argmax(masked_score))
            ty, tx = divmod(best_flat, score.shape[1])
            spikes.append(
                {
                    "frame": frames[i][0],
                    "prev": frames[i - 1][0],
                    "next": frames[i + 1][0],
                    "score": float(score[ty, tx]),
                    "d_min": float(d_min[ty, tx]),
                    "d_span": float(d_span[ty, tx]),
                    "hot_tiles": hot_count,
                    "tile_xy": (tx * 32, ty * 32),
                }
            )
    return spikes


def check_dir(shots_dir: str, check_color: bool = True, force_sequence: bool = False):
    pngs = sorted(glob.glob(os.path.join(shots_dir, "*.png")))
    results = {}
    loaded = []
    any_bad = False
    print(f"\n=== Shot Health: {shots_dir} ({len(pngs)} PNGs) ===")
    if not pngs:
        print("FAIL: no PNG files found")
        return results, True

    for p in pngs:
        img = np.asarray(Image.open(p).convert("RGB"), dtype=np.float32)
        slug = slug_from_png(p)
        info = analyze_image(img, slug, check_color=check_color)
        if info["bad"]:
            any_bad = True
        results[slug] = (
            os.path.basename(p),
            info["w"],
            info["h"],
            info["mean_l"],
            info["min_l"],
            info["max_l"],
            info["status"],
        )
        loaded.append((os.path.basename(p), slug, img))
        print(
            f"  [{info['status']:8s}] {os.path.basename(p)} ({info['w']}x{info['h']}) "
            f"luma mean={info['mean_l']:6.2f} min={info['min_l']:5.1f} max={info['max_l']:5.1f}"
        )

    # Temporal flicker check across numeric sequences (or all non-waypoint shots if --sequence)
    groups: dict[str, list[tuple[str, np.ndarray]]] = {}
    if force_sequence:
        seq_frames = [(bn, im) for bn, slug, im in loaded if not slug.startswith("_")]
        if len(seq_frames) >= 3:
            groups["sequence"] = seq_frames
    else:
        for bn, slug, im in loaded:
            pref = sequence_prefix(slug)
            if pref:
                groups.setdefault(pref, []).append((bn, im))

    seq_checked = 0
    for gname, gframes in groups.items():
        if len(gframes) < 3:
            continue
        seq_checked += 1
        spikes = detect_flicker_in_sequence(gframes)
        if spikes:
            any_bad = True
            for sp in spikes:
                print(
                    f"  [FLICKER ] {gname}: {sp['frame']} spiked at tile {sp['tile_xy']} "
                    f"(d_min={sp['d_min']:.1f}, d_span={sp['d_span']:.1f}, score={sp['score']:.1f})"
                )
        else:
            print(f"  [SEQ OK  ] {gname} ({len(gframes)} frames): 0 temporal flicker spikes")

    return results, any_bad


def load_sky(shots_dir: str):
    p = os.path.join(shots_dir, "sky-per-shot.json")
    if not os.path.isfile(p):
        return {}
    with open(p, encoding="utf-8") as f:
        data = json.load(f)
    if isinstance(data, dict) and "shots" in data:
        rows = data["shots"]
    elif isinstance(data, list):
        rows = data
    else:
        return {}
    return {r.get("shot"): r for r in rows if isinstance(r, dict) and r.get("shot")}


def main(argv) -> int:
    ap = argparse.ArgumentParser(description="Check bench screenshot luma, color-corruption, flicker, and sky fairness.")
    ap.add_argument("shots_a")
    ap.add_argument("shots_b", nargs="?", default=None)
    ap.add_argument("--max-hour-diff", type=float, default=0.05)
    ap.add_argument("--sequence", action="store_true", help="Run temporal 1-frame flicker check across all non-waypoint frames")
    ap.add_argument("--no-color-check", dest="check_color", action="store_false", default=True)
    args = ap.parse_args(argv)

    if not os.path.isdir(args.shots_a) or (args.shots_b and not os.path.isdir(args.shots_b)):
        print("ERROR: shots folder does not exist", file=sys.stderr)
        return 2

    _, bad_a = check_dir(args.shots_a, check_color=args.check_color, force_sequence=args.sequence)
    bad_b = False
    unfair = False

    if args.shots_b:
        _, bad_b = check_dir(args.shots_b, check_color=args.check_color, force_sequence=args.sequence)
        sky_a = load_sky(args.shots_a)
        sky_b = load_sky(args.shots_b)
        print("\n=== Sky Fairness (A vs B) ===")
        if not sky_a or not sky_b:
            print("  (sky-per-shot.json missing in one or both folders)")
        else:
            common = [s for s in sky_a if s in sky_b]
            for s in common:
                ra, rb = sky_a[s], sky_b[s]
                wa, wb = ra.get("weather"), rb.get("weather")
                ha, hb = ra.get("hour"), rb.get("hour")
                dh = abs(float(ha) - float(hb)) if (ha is not None and hb is not None) else 0.0
                fair = (wa == wb) and (dh <= args.max_hour_diff)
                tag = "FAIR" if fair else "UNFAIR"
                if not fair:
                    unfair = True
                print(f"  [{tag:6s}] {s}: A=({wa}, {ha}) vs B=({wb}, {hb}) dh={dh:.3f}")

    failed = bad_a or bad_b or unfair
    print("\nHEALTH:", "FAIL" if failed else "PASS")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
