"""Environment / toolchain diagnostics for maque_mqm_mcp."""
from __future__ import annotations

import platform
import subprocess
import sys
import time
from pathlib import Path
from typing import Any

from PIL import __version__ as PILLOW_VERSION

from .analyzer import validate_model
from .common import (
    REPO_ROOT,
    ToolError,
    find_cli,
    find_player,
    resolve_output_dir,
)
from .preview import preview_model

VERSION = "0.1.0"

PROBE_SOURCE = """# mqm_cli doctor probe - exercises loft / bevel / extrude2d / inst
version 1
mat("probe", color="#5a86b8", metallic=0.30, roughness=0.42)
mat("probe_gold", color="#d8a23e", metallic=0.80, roughness=0.30)
base = box(1.6, 0.24, 1.2, y0=0) | bevel(vertical, 0.05) | mat("probe") | group("body")
dome = sphere(0.38, segs=24, rings=12, y0=0.24) | mat("probe_gold") | group("body")
wing = extrude2d([(-0.80, -0.50), (0.80, -0.50), (0.55, 0.50), (-0.55, 0.50)], 0.74, 0.82, plane="xz")
       | bevel(all, 0.02) | mat("probe") | group("body")
nose = loft([(0.0, [(0.22, 0), (0, 0.22), (-0.22, 0), (0, -0.22)]),
             (0.60, [(0.10, 0), (0, 0.10), (-0.10, 0), (0, -0.10)])])
       | rot(90, 0, 0) | move(0, 0.72, 0.60) | mat("probe_gold") | group("body")
_peg = cyl(0.05, 0.40, segs=12) | mat("probe_gold")
inst(_peg, at=[(-0.60, 0.24, 0.30), (0.60, 0.24, 0.30)], group="body")
"""


def _git_info() -> dict[str, Any]:
    info: dict[str, Any] = {}
    try:
        head = subprocess.run(["git", "-C", str(REPO_ROOT), "rev-parse", "--short", "HEAD"],
                              capture_output=True, text=True, timeout=5)
        branch = subprocess.run(["git", "-C", str(REPO_ROOT), "rev-parse", "--abbrev-ref", "HEAD"],
                                capture_output=True, text=True, timeout=5)
        dirty = subprocess.run(["git", "-C", str(REPO_ROOT), "status", "--porcelain"],
                               capture_output=True, text=True, timeout=5)
        if head.returncode == 0:
            info["commit"] = head.stdout.strip()
        if branch.returncode == 0:
            info["branch"] = branch.stdout.strip()
        if dirty.returncode == 0:
            info["dirty"] = bool(dirty.stdout.strip())
            info["changed_files"] = len([l for l in dirty.stdout.splitlines() if l.strip()])
    except Exception:
        pass
    return info


def _stamp(path: Path | None) -> dict[str, Any]:
    if path is None:
        return {"path": None, "exists": False}
    try:
        st = path.stat()
        return {
            "path": str(path),
            "exists": True,
            "size": st.st_size,
            "mtime": time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(st.st_mtime)),
        }
    except OSError:
        return {"path": str(path), "exists": False}


def doctor(probe_render: bool = True) -> dict[str, Any]:
    report: dict[str, Any] = {
        "ok": True,
        "server": {"name": "maque-mqm-mcp", "version": VERSION},
        "python": sys.version.split()[0],
        "platform": platform.platform(),
        "pillow": PILLOW_VERSION,
        "repo_root": str(REPO_ROOT),
        "git": _git_info(),
        "docs": {
            "mqm_dsl": (REPO_ROOT / "docs" / "40-运行时模型DSL.md").is_file(),
            "j20_scene": (REPO_ROOT / "scenes" / "j20" / "j20.scn").is_file(),
        },
        "cli": {"path": None, "exists": False},
        "player": {"path": None, "exists": False},
        "probe": {"compile_ok": False, "render_ok": None, "issues": []},
        "hints": [],
    }
    issues: list[str] = []
    cli = None
    player = None
    try:
        cli = find_cli()
        report["cli"] = _stamp(cli)
        ver = subprocess.run([str(cli), "--version"], capture_output=True, text=True, timeout=10)
        if ver.returncode == 0:
            try:
                import json
                report["cli"]["version"] = json.loads(ver.stdout.strip())
            except Exception:
                report["cli"]["version"] = ver.stdout.strip()
    except ToolError as exc:
        issues.append(exc.message)
        report["hints"].append("构建离线分析器：cmake -S . -B build-win && cmake --build build-win --target maque_mqm_cli")

    try:
        player = find_player()
        report["player"] = _stamp(player)
    except ToolError as exc:
        issues.append(exc.message)
        report["hints"].append("构建播放器：cmake --build build-win --target maque_player")

    if cli is not None:
        probe_dir = resolve_output_dir(None, default_name="doctor")
        probe_path = probe_dir / "probe.mqm"
        probe_path.write_text(PROBE_SOURCE, encoding="utf-8")
        try:
            v = validate_model(str(probe_path), ground=0.0)
            report["probe"]["compile_ok"] = bool(v.get("ok"))
            if not v.get("ok"):
                issues.append("probe compile failed: " + str(v.get("error")))
            else:
                report["probe"]["stats"] = v.get("stats")
                report["probe"]["probe_model"] = str(probe_path)
                if probe_render and player is not None:
                    t0 = time.time()
                    try:
                        p = preview_model(
                            str(probe_path), views=["hero"], params=None,
                            width=640, height=480, ground=False, contact_sheet=False,
                            inline="none", out_dir=str(probe_dir / "render"),
                        )
                        report["probe"]["render_ok"] = True
                        report["probe"]["render_seconds"] = round(time.time() - t0, 2)
                        report["probe"]["render_image"] = p["views"][0]["path"]
                        report["probe"]["renderer"] = p["renderer"]
                    except ToolError as exc:
                        report["probe"]["render_ok"] = False
                        report["probe"]["issues"].append(exc.message)
                        issues.append("probe render failed: " + exc.message.split("\n")[0])
                elif not probe_render:
                    report["probe"]["render_ok"] = None
        except Exception as exc:  # defensive: doctor must report, not crash
            report["probe"]["issues"].append(f"{type(exc).__name__}: {exc}")
            issues.append(f"probe failed: {type(exc).__name__}: {exc}")

    report["probe"]["issues"] = issues
    report["ok"] = bool(report["cli"].get("exists") and report["player"].get("exists")
                        and report["probe"].get("compile_ok")
                        and (report["probe"].get("render_ok") in (True, None)))
    if not report["cli"].get("exists"):
        report["hints"].append("MAQUE_MQM_CLI 环境变量可显式指定 maque_mqm_cli 路径")
    if not report["player"].get("exists"):
        report["hints"].append("MAQUE_MCP_PLAYER 环境变量可显式指定 maque_player 路径")
    elif report["probe"].get("render_ok") is False:
        report["hints"].append(
            "如果渲染报 MQM 算子不支持：当前播放器比源码旧，重新执行 cmake --build build-win --target maque_player"
        )
    if report["probe"].get("render_ok") is False:
        report["hints"].append("若为无显示/无 GPU 环境，可只用 mqm_validate / mqm_inspect（纯 CPU，不依赖播放器）")
    return report
