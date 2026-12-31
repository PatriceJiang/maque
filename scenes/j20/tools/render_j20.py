#!/usr/bin/env python3
"""Render all showcase views of scenes/j20/j20.scn with maque_player.

Writes raw 1600x1000 renders into scenes/j20/renders/raw/:
  beauty:  hero, rear, detail, top, side, front
  wire:    wire_top, wire_side, wire_hero (clean background)

Usage (repo root):
    python scenes/j20/tools/render_j20.py
    python scenes/j20/tools/render_j20.py --player build-win/samples/player/maque_player.exe
"""
from __future__ import annotations

import argparse
import os
import subprocess
import sys
from pathlib import Path

from PIL import Image

ROOT = Path(__file__).resolve().parents[3]
SCENE = ROOT / "scenes" / "j20" / "j20.scn"
RAW = ROOT / "scenes" / "j20" / "renders" / "raw"

# name, J20_VIEW, engine mode, clean background, extra env
VIEWS = [
    ("hero", "hero", "", False),
    ("rear", "rear", "", False),
    ("detail", "detail", "", False),
    ("top", "top", "", False),
    ("side", "side", "", False),
    ("front", "front", "", False),
    ("wire_top", "top", "wireframe", False),
    ("wire_side", "side", "wireframe", False),
    ("wire_hero", "hero", "wireframe", True),
]


def find_player(arg: str | None) -> Path:
    if arg:
        p = Path(arg).resolve()
        if not p.exists():
            raise SystemExit(f"player not found: {p}")
        return p
    candidates = [
        ROOT / "build-win" / "samples" / "player" / "maque_player.exe",
        ROOT / "build" / "samples" / "player" / "Release" / "maque_player.exe",
        ROOT / "build" / "samples" / "player" / "maque_player",
        ROOT / "build-win" / "samples" / "player" / "maque_player",
    ]
    for p in candidates:
        if p.exists():
            return p
    raise SystemExit("maque_player not found; pass --player <path>")


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--player", help="path to maque_player")
    ap.add_argument("--only", help="comma-separated subset of view names")
    args = ap.parse_args()

    player = find_player(args.player)
    RAW.mkdir(parents=True, exist_ok=True)
    only = set(args.only.split(",")) if args.only else None
    print(f"player: {player}")
    print(f"scene : {SCENE}")

    for name, view, mode, clean in VIEWS:
        if only is not None and name not in only:
            continue
        env = os.environ.copy()
        env["MAQUE_WINDOW"] = "0x0"
        env["J20_VIEW"] = view
        env.pop("MAQUE_ENGINE_OPTIONS", None)
        env.pop("J20_CLEAN", None)
        if mode:
            env["MAQUE_ENGINE_OPTIONS"] = f"mode={mode}"
        if clean:
            env["J20_CLEAN"] = "1"
        ppm = RAW / f"{name}.ppm"
        png = RAW / f"{name}.png"
        cmd = [str(player), "--shot", str(ppm), "--shot-frame", "4", "--frames", "5", str(SCENE)]
        res = subprocess.run(cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                             text=True, encoding="utf-8", errors="replace")
        out = res.stdout or ""
        if res.returncode != 0 or "FAIL" in out:
            print(out)
            raise SystemExit(f"[{name}] render failed (exit {res.returncode})")
        if not ppm.exists():
            print(out)
            raise SystemExit(f"[{name}] no screenshot written")
        Image.open(ppm).convert("RGB").save(png)
        ppm.unlink()
        print(f"[{name}] {view}{' + wireframe' if mode else ''} -> {png.relative_to(ROOT)}")


if __name__ == "__main__":
    main()
