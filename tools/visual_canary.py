#!/usr/bin/env python3
"""Deprecated shim for legacy visual_canary.py (replaced by tools/bench_canary.py).

Forwards to bench_canary.py on F:\\NVR-bench so older scripts/muscle memory still work
without touching dead H:\\ or G:\\ paths.
"""
import os
import subprocess
import sys

TOOLS_DIR = os.path.dirname(os.path.abspath(__file__))


def main() -> int:
    print(
        "[visual_canary.py] Deprecated: forwarding to tools/bench_canary.py "
        "(use `py -3.10 -I tools/bench_canary.py --sync ...` directly).",
        file=sys.stderr,
    )
    cmd = [sys.executable, "-I", os.path.join(TOOLS_DIR, "bench_canary.py")] + sys.argv[1:]
    return subprocess.run(cmd, check=False).returncode


if __name__ == "__main__":
    sys.exit(main())
