#!/usr/bin/env python3
"""
Blender Headless CLI Discovery & Runner for GameCreationKit.

Auto-discovers blender.exe across PATH, BLENDER_PATH env var, standard Windows
install directories (selecting the newest version), Steam, and Scoop, then runs
any bpy script headlessly with arguments passed after `--`.
"""

from __future__ import annotations

import argparse
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path
from typing import List, Optional, Tuple


def _version_sort_key(path: Path) -> Tuple[int, ...]:
    nums = [int(x) for x in re.findall(r"\d+", str(path))]
    return tuple(nums) if nums else (0,)


def find_blender(explicit: Optional[str] = None) -> Optional[Path]:
    if explicit:
        p = Path(explicit)
        return p if p.is_file() else None

    env_path = os.environ.get("BLENDER_PATH")
    if env_path:
        p = Path(env_path)
        if p.is_dir():
            p = p / "blender.exe"
        if p.is_file():
            return p

    which = shutil.which("blender")
    if which:
        return Path(which)

    search_roots = [
        Path(r"C:\Program Files\Blender Foundation"),
        Path(r"C:\Program Files (x86)\Steam\steamapps\common\Blender"),
        Path(r"D:\SteamLibrary\steamapps\common\Blender"),
        Path(r"F:\SteamLibrary\steamapps\common\Blender"),
        Path(os.environ.get("LOCALAPPDATA", "")) / "Programs" / "Blender Foundation",
        Path.home() / "scoop" / "apps" / "blender",
    ]

    found: List[Path] = []
    for root in search_roots:
        if not root or not root.exists():
            continue
        direct = root / "blender.exe"
        if direct.is_file():
            found.append(direct)
        for cand in root.glob("*/blender.exe"):
            if cand.is_file():
                found.append(cand)
        for cand in root.glob("current/blender.exe"):
            if cand.is_file():
                found.append(cand)

    if not found:
        return None
    found.sort(key=_version_sort_key, reverse=True)
    return found[0]


def get_blender_version(blender_exe: Path) -> str:
    try:
        out = subprocess.check_output([str(blender_exe), "--version"], text=True, stderr=subprocess.STDOUT)
        return out.splitlines()[0].strip() if out.strip() else "unknown"
    except Exception as exc:
        return f"error: {exc}"


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Find Blender and run bpy scripts headlessly for GameCreationKit.",
        usage="%(prog)s [--check] [--blender PATH] [script.py -- script_args...]",
    )
    parser.add_argument("--check", action="store_true", help="Check Blender installation and print version.")
    parser.add_argument("--blender", help="Explicit path to blender.exe.")
    parser.add_argument("--blend", help="Optional .blend file to open before running the script.")
    parser.add_argument("script", nargs="?", help="Path to Python script to run inside Blender.")
    parser.add_argument("script_args", nargs=argparse.REMAINDER, help="Arguments forwarded to script after `--`.")
    args = parser.parse_args()

    blender_exe = find_blender(args.blender)
    if args.check:
        if blender_exe:
            ver = get_blender_version(blender_exe)
            print(f"Blender OK: {ver}")
            print(f"Path: {blender_exe}")
            return 0
        print("Blender NOT FOUND.")
        print("Install on Windows with:  winget install BlenderFoundation.Blender")
        print("Or set BLENDER_PATH=C:\\path\\to\\blender.exe")
        return 1

    if not blender_exe:
        print("[ERROR] Blender executable not found.", file=sys.stderr)
        print("Install with:  winget install BlenderFoundation.Blender", file=sys.stderr)
        print("Or pass --blender C:\\path\\to\\blender.exe", file=sys.stderr)
        return 2

    if not args.script:
        parser.error("Provide a bpy script path (or use --check).")

    script_path = Path(args.script).resolve()
    if not script_path.is_file():
        print(f"[ERROR] Script not found: {script_path}", file=sys.stderr)
        return 2

    skill_scripts = str(Path(__file__).resolve().parent)
    inject_expr = f"import sys; sys.path.insert(0, {skill_scripts!r})"

    cmd = [str(blender_exe), "--background", "--factory-startup"]
    if args.blend:
        cmd.append(str(Path(args.blend).resolve()))
    cmd.extend(["--python-exit-code", "1", "--python-expr", inject_expr, "--python", str(script_path)])

    extra = list(args.script_args)
    if extra and extra[0] == "--":
        extra = extra[1:]
    if extra:
        cmd.append("--")
        cmd.extend(extra)

    proc = subprocess.run(cmd)
    return int(proc.returncode)


if __name__ == "__main__":
    sys.exit(main())
