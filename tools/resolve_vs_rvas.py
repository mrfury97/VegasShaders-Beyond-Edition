#!/usr/bin/env python3
"""Offline PDB symbolizer for DeepProbe Section 7b/7c VegasShaders.dll RVAs.

Uses Windows dbghelp.dll via ctypes (works from 64-bit Python against 32-bit x86 PDBs).

Examples:
    py -3.10 -I tools\\resolve_vs_rvas.py DeepProbe_2026-12-22.txt
    py -3.10 -I tools\\resolve_vs_rvas.py DeepProbe_2026-12-22.txt --release --in-place
    py -3.10 -I tools\\resolve_vs_rvas.py --rvas 0x57295F 0x1A2B3C --release
"""

import argparse
import ctypes
from ctypes import wintypes
import os
import re
import struct
import sys


SYMOPT_UNDNAME = 0x00000002
SYMOPT_DEFERRED_LOADS = 0x00000004
SYMOPT_LOAD_LINES = 0x00000010
SYMOPT_EXACT_SYMBOLS = 0x00000400

RVA_LINE_RE = re.compile(
    r"(?P<prefix>.*\b(?:VegasShaders|NewVegasReloaded)\.dll\+0x(?P<rva>[0-9A-Fa-f]+)\b.*?)(?:\s+->\s+.*)?$"
)


class SYMBOL_INFOW(ctypes.Structure):
    _fields_ = [
        ("SizeOfStruct", wintypes.ULONG),
        ("TypeIndex", wintypes.ULONG),
        ("Reserved", ctypes.c_uint64 * 2),
        ("Index", wintypes.ULONG),
        ("Size", wintypes.ULONG),
        ("ModBase", ctypes.c_uint64),
        ("Flags", wintypes.ULONG),
        ("Value", ctypes.c_uint64),
        ("Address", ctypes.c_uint64),
        ("Register", wintypes.ULONG),
        ("Scope", wintypes.ULONG),
        ("Tag", wintypes.ULONG),
        ("NameLen", wintypes.ULONG),
        ("MaxNameLen", wintypes.ULONG),
        ("Name", wintypes.WCHAR * 512),
    ]


class IMAGEHLP_LINEW64(ctypes.Structure):
    _fields_ = [
        ("SizeOfStruct", wintypes.DWORD),
        ("Key", ctypes.c_void_p),
        ("LineNumber", wintypes.DWORD),
        ("FileName", wintypes.LPCWSTR),
        ("Address", ctypes.c_uint64),
    ]


def read_pe_size_of_image(dll_path: str) -> int:
    with open(dll_path, "rb") as f:
        hdr = f.read(4096)
    if len(hdr) < 0x40 or hdr[:2] != b"MZ":
        raise RuntimeError(f"Not a valid PE file: {dll_path}")
    e_lfanew = struct.unpack_from("<I", hdr, 0x3C)[0]
    if e_lfanew + 0x54 > len(hdr) or hdr[e_lfanew : e_lfanew + 4] != b"PE\x00\x00":
        raise RuntimeError(f"Invalid PE header in: {dll_path}")
    return struct.unpack_from("<I", hdr, e_lfanew + 0x50)[0]


def short_source_path(path: str) -> str:
    if not path:
        return ""
    low = path.lower()
    idx = low.rfind("\\src\\")
    if idx != -1:
        return path[idx + 1 :]
    return os.path.basename(path)


class PdbSession:
    def __init__(self, dll_path: str, pdb_path: str | None = None, exact: bool = False):
        self.dll_path = os.path.abspath(dll_path)
        if not os.path.isfile(self.dll_path):
            raise FileNotFoundError(f"DLL not found: {self.dll_path}")
        self.pdb_path = os.path.abspath(pdb_path) if pdb_path else os.path.splitext(self.dll_path)[0] + ".pdb"
        if not os.path.isfile(self.pdb_path):
            raise FileNotFoundError(f"PDB not found: {self.pdb_path}")

        self.size_of_image = read_pe_size_of_image(self.dll_path)
        self.dbg = ctypes.WinDLL("dbghelp")
        self._bind()

        self.proc = ctypes.c_void_p(0x56535256)  # 'VSRV' fake handle
        opts = SYMOPT_UNDNAME | SYMOPT_LOAD_LINES
        if exact:
            opts |= SYMOPT_EXACT_SYMBOLS
        self.dbg.SymSetOptions(opts)

        search_dirs = [os.path.dirname(self.pdb_path), os.path.dirname(self.dll_path)]
        search_path = ";".join(dict.fromkeys(search_dirs))
        if not self.dbg.SymInitializeW(self.proc, search_path, False):
            raise RuntimeError(f"SymInitializeW failed (err={ctypes.get_last_error()})")

        self.base = self.dbg.SymLoadModuleExW(
            self.proc, None, self.dll_path, None, 0x10000000, self.size_of_image, None, 0
        )
        if not self.base:
            self.dbg.SymCleanup(self.proc)
            raise RuntimeError(f"SymLoadModuleExW failed for {self.dll_path}")

    def _bind(self):
        d = self.dbg
        d.SymSetOptions.argtypes = [wintypes.DWORD]
        d.SymSetOptions.restype = wintypes.DWORD
        d.SymInitializeW.argtypes = [ctypes.c_void_p, wintypes.LPCWSTR, wintypes.BOOL]
        d.SymInitializeW.restype = wintypes.BOOL
        d.SymLoadModuleExW.argtypes = [
            ctypes.c_void_p, ctypes.c_void_p, wintypes.LPCWSTR, wintypes.LPCWSTR,
            ctypes.c_uint64, wintypes.DWORD, ctypes.c_void_p, wintypes.DWORD,
        ]
        d.SymLoadModuleExW.restype = ctypes.c_uint64
        d.SymFromAddrW.argtypes = [
            ctypes.c_void_p, ctypes.c_uint64,
            ctypes.POINTER(ctypes.c_uint64), ctypes.POINTER(SYMBOL_INFOW),
        ]
        d.SymFromAddrW.restype = wintypes.BOOL
        d.SymGetLineFromAddrW64.argtypes = [
            ctypes.c_void_p, ctypes.c_uint64,
            ctypes.POINTER(wintypes.DWORD), ctypes.POINTER(IMAGEHLP_LINEW64),
        ]
        d.SymGetLineFromAddrW64.restype = wintypes.BOOL
        d.SymCleanup.argtypes = [ctypes.c_void_p]
        d.SymCleanup.restype = wintypes.BOOL

    def resolve(self, rva: int) -> str:
        addr = self.base + (rva & 0xFFFFFFFF)
        si = SYMBOL_INFOW()
        si.SizeOfStruct = 88  # offsetof(SYMBOL_INFOW, Name)
        si.MaxNameLen = 512
        disp = ctypes.c_uint64(0)
        if not self.dbg.SymFromAddrW(self.proc, addr, ctypes.byref(disp), ctypes.byref(si)):
            return "(unresolved)"
        name = si.Name
        ln = IMAGEHLP_LINEW64()
        ln.SizeOfStruct = ctypes.sizeof(IMAGEHLP_LINEW64)
        ldisp = wintypes.DWORD(0)
        loc = ""
        if self.dbg.SymGetLineFromAddrW64(self.proc, addr, ctypes.byref(ldisp), ctypes.byref(ln)) and ln.FileName:
            loc = f" ({short_source_path(ln.FileName)}:{ln.LineNumber})"
        return f"{name}+0x{disp.value:X}{loc}"

    def close(self):
        if self.proc:
            self.dbg.SymCleanup(self.proc)
            self.proc = None

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.close()


def resolve_report_lines(lines: list[str], sym: PdbSession) -> tuple[list[str], int]:
    out = []
    hits = 0
    for line in lines:
        raw = line.rstrip("\r\n")
        m = RVA_LINE_RE.match(raw)
        if m:
            rva = int(m.group("rva"), 16)
            resolved = sym.resolve(rva)
            out.append(f"{m.group('prefix')} -> {resolved}\n")
            hits += 1
        else:
            out.append(line)
    return out, hits


def main() -> int:
    ap = argparse.ArgumentParser(description="Resolve VegasShaders.dll+0xRVA entries using a local PDB via dbghelp.dll.")
    ap.add_argument("report", nargs="?", help="Path to a DeepProbe_*.txt or report.txt file.")
    ap.add_argument("--dll", help="Path to VegasShaders.dll (default: F:\\VS-build\\VegasShaders.dll).")
    ap.add_argument("--pdb", help="Path to VegasShaders.pdb (default: beside --dll).")
    ap.add_argument("--release", action="store_true", help="Default to F:\\VS-build\\release\\VegasShaders.dll.")
    ap.add_argument("--exact", action="store_true", help="Require exact PDB GUID/age match (SYMOPT_EXACT_SYMBOLS).")
    ap.add_argument("--rvas", nargs="+", help="Resolve one or more hex RVAs directly (e.g. 0x57295F).")
    ap.add_argument("--all", action="store_true", help="Print the full annotated report instead of just Sections 7b/7c.")
    ap.add_argument("--in-place", action="store_true", help="Overwrite the report file in place with resolved symbols.")
    ap.add_argument("--out", help="Write the full annotated report to this path.")
    args = ap.parse_args()

    dll_path = args.dll or (r"F:\VS-build\release\VegasShaders.dll" if args.release else r"F:\VS-build\VegasShaders.dll")

    if not args.report and not args.rvas:
        ap.error("Provide a DeepProbe report file or --rvas <hex ...>.")

    with PdbSession(dll_path, args.pdb, exact=args.exact) as sym:
        if args.rvas:
            for tok in args.rvas:
                rva = int(tok, 16)
                print(f"VegasShaders.dll+0x{rva:06X} -> {sym.resolve(rva)}")
            return 0

        with open(args.report, "r", encoding="utf-8", errors="replace") as f:
            lines = f.readlines()

        annotated, hits = resolve_report_lines(lines, sym)

        if args.in_place or args.out:
            dst = args.report if args.in_place else args.out
            with open(dst, "w", encoding="utf-8", newline="") as f:
                f.writelines(annotated)
            print(f"Resolved {hits} RVAs using {sym.pdb_path} -> {dst}")
            return 0

        if args.all:
            sys.stdout.writelines(annotated)
            return 0

        # Print only Sections 7b and 7c (plus any standalone matched lines)
        in_vs_sec = False
        printed_any = False
        for line in annotated:
            if line.startswith("--- 7b.") or line.startswith("--- 7c."):
                in_vs_sec = True
            elif line.startswith("--- "):
                in_vs_sec = False
            if in_vs_sec or RVA_LINE_RE.match(line.rstrip("\r\n")):
                sys.stdout.write(line)
                printed_any = True
        if not printed_any:
            print(f"No VegasShaders.dll+0xRVA entries found in {args.report}.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
