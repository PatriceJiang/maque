"""MQM validation, source lint, and part/group/material inspection."""
from __future__ import annotations

import fnmatch
import re
from pathlib import Path
from typing import Any

from .common import (
    ToolError,
    analyze_model,
    params_to_json,
    read_source,
    resolve_path,
)

GROUND_TOL = 0.002  # metres; float noise from lofts/bevels should not count as underground


# ---------------------------------------------------------------------------
# Source lint
# ---------------------------------------------------------------------------
def _strip_comment(line: str) -> str:
    in_str = False
    esc = False
    for i, ch in enumerate(line):
        if in_str:
            if esc:
                esc = False
            elif ch == "\\":
                esc = True
            elif ch == '"':
                in_str = False
        else:
            if ch == '"':
                in_str = True
            elif ch == "#":
                return line[:i]
    return line


def _split_top_level(text: str, sep: str) -> list[str]:
    """Split on sep outside (), [], {} and string literals."""
    parts: list[str] = []
    depth = 0
    in_str = False
    esc = False
    start = 0
    for i, ch in enumerate(text):
        if in_str:
            if esc:
                esc = False
            elif ch == "\\":
                esc = True
            elif ch == '"':
                in_str = False
            continue
        if ch == '"':
            in_str = True
        elif ch in "([{":
            depth += 1
        elif ch in ")]}":
            depth = max(0, depth - 1)
        elif ch == sep and depth == 0:
            parts.append(text[start:i])
            start = i + 1
    parts.append(text[start:])
    return parts


_STAGE_RE = re.compile(r"^\s*([A-Za-z_][A-Za-z0-9_]*)\s*\(")


def _statements(source: str) -> list[tuple[int, str]]:
    result: list[tuple[int, str]] = []
    cur: str | None = None
    cur_line = 0
    for lineno, raw in enumerate(source.splitlines(), 1):
        clean = _strip_comment(raw).rstrip()
        if not clean.strip():
            if cur is not None:
                result.append((cur_line, cur))
                cur = None
            continue
        stripped = clean.lstrip()
        if raw[:1].isspace() or stripped.startswith("|"):
            if cur is None:
                # orphan continuation or top-level pipe; treat as its own statement
                cur = stripped
                cur_line = lineno
            else:
                cur += " " + stripped
        else:
            if cur is not None:
                result.append((cur_line, cur))
            cur = stripped
            cur_line = lineno
    if cur is not None:
        result.append((cur_line, cur))
    return result


def lint_source(source: str) -> list[dict[str, Any]]:
    """Cheap semantic lints that the compiler cannot know about.

    The main one is transformation order: `move(...) | rot(...)` rotates around the
    model origin (almost always a bug when the author intended a local rotation).
    """
    out: list[dict[str, Any]] = []
    for line, stmt in _statements(source):
        for piece in _split_top_level(stmt, ";"):
            piece = piece.strip()
            if not piece:
                continue
            stages = _split_top_level(piece, "|")
            if len(stages) < 2:
                continue
            ops: list[str] = []
            for stage in stages[1:]:
                m = _STAGE_RE.match(stage)
                if m:
                    ops.append(m.group(1))
            first_move = next((i for i, op in enumerate(ops) if op == "move"), None)
            if first_move is None:
                continue
            for later in ops[first_move + 1 :]:
                if later == "rot":
                    out.append({
                        "severity": "warning",
                        "code": "transform_order",
                        "line": line,
                        "message": "move() 后面的 rot() 会绕模型原点旋转；若想绕部件自身旋转，应写 rot() 再 move()。",
                        "ops": ops,
                    })
                elif later == "scale":
                    out.append({
                        "severity": "warning",
                        "code": "transform_order",
                        "line": line,
                        "message": "move() 后面的 scale() 会从模型原点缩放；通常应先 scale() 再 move()。",
                        "ops": ops,
                    })
    return out


# ---------------------------------------------------------------------------
# Validation
# ---------------------------------------------------------------------------
def _texture_checks(analysis: dict[str, Any]) -> tuple[list[dict[str, Any]], list[dict[str, Any]]]:
    warnings: list[dict[str, Any]] = []
    refs: list[dict[str, Any]] = []
    base = Path(analysis.get("base_dir") or ".")
    for mat in analysis.get("materials", []):
        for slot, value in (mat.get("textures") or {}).items():
            if not value:
                continue
            raw = str(value)
            external = raw.startswith(("http://", "https://", "builtin:", "pkg:", "asset://", "runtime://")) or (
                len(raw) > 1 and raw[1] == ":"
            )
            p = Path(raw) if external else (base / raw)
            exists = True if external else p.is_file()
            refs.append({"material": mat["name"], "slot": slot, "path": raw, "exists": exists})
            if not exists:
                warnings.append({
                    "severity": "warning",
                    "code": "missing_texture",
                    "message": f"材质 {mat['name']} 的 {slot} 贴图不存在: {p}",
                })
    return warnings, refs


def validate_model(model: str, params: Any = None, *, ground: float | None = 0.0,
                   do_lint: bool = True) -> dict[str, Any]:
    model_path = resolve_path(model)
    params_json = params_to_json(params)
    analysis = analyze_model(model, params)
    base = {
        "model": str(model_path),
        "name": Path(analysis.get("name") or model_path.stem).name if analysis.get("name") else model_path.stem,
        "params": params_json or "{}",
    }
    if not analysis.get("ok"):
        err = analysis.get("error") or {}
        diag = {
            "severity": "error",
            "code": err.get("code", "compile"),
            "line": err.get("line"),
            "column": err.get("column"),
            "message": err.get("message", "MQM compile failed"),
        }
        if err.get("formatted"):
            diag["formatted"] = err["formatted"]
        return {
            "ok": False,
            **base,
            "error": err,
            "diagnostics": [diag],
            "checks": [],
            "warnings": [],
        }

    stats = analysis["stats"]
    bounds = analysis["bounds"]
    diagnostics: list[dict[str, Any]] = []
    checks: list[dict[str, Any]] = []

    # ---- ground / floor check ----
    if ground is not None:
        g = float(ground)
        below: list[dict[str, Any]] = []
        min_y = float(bounds["min"][1])
        for p in analysis["parts"]:
            pmin = float(p["bounds"]["min"][1])
            if pmin < g - GROUND_TOL:
                below.append({
                    "part": p["name"],
                    "group": p["group"],
                    "material": p["material"],
                    "min_y": round(pmin, 5),
                    "depth": round(g - pmin, 5),
                })
        below.sort(key=lambda d: d["depth"], reverse=True)
        clearance = min_y - g
        if below:
            msg = f"{len(below)} 个网格桶低于地面 y={g:g}；最低点在 y={min_y:.4f}（低于地面 {-clearance:.4f} m）。"
            diagnostics.append({
                "severity": "warning",
                "code": "below_ground",
                "message": msg,
                "count": len(below),
                "parts": below[:20],
            })
            checks.append({"id": "ground", "status": "warn", "message": msg, "ground": g, "below": below[:20]})
        else:
            status = "grounded" if abs(clearance) <= 0.01 else ("above" if clearance > 0 else "below")
            note = f"最低 y={min_y:.4f}，地面 y={g:g}，净空 {clearance:+.4f} m"
            checks.append({"id": "ground", "status": "ok", "message": note, "ground": g,
                           "min_y": round(min_y, 5), "clearance": round(clearance, 5), "contact": status})

    # ---- missing textures ----
    tex_warnings, tex_refs = _texture_checks(analysis)
    diagnostics.extend(tex_warnings)
    checks.append({
        "id": "textures",
        "status": "warn" if tex_warnings else "ok",
        "message": f"{len(tex_refs)} 个贴图引用全部存在" if not tex_warnings else f"{len(tex_warnings)} 个贴图引用缺失",
        "refs": len(tex_refs),
        "missing": len(tex_warnings),
    })

    # ---- transform-order lint ----
    lint_findings: list[dict[str, Any]] = []
    if do_lint:
        try:
            lint_findings = lint_source(read_source(model))
        except ToolError:
            lint_findings = []
        diagnostics.extend(lint_findings)
        checks.append({
            "id": "lint",
            "status": "warn" if lint_findings else "ok",
            "message": f"{len(lint_findings)} 条变换顺序提示" if lint_findings
            else "未发现 move→rot / move→scale 变换顺序问题",
            "count": len(lint_findings),
        })

    # ---- budgets (informational; compiler enforces hard limits) ----
    checks.append({
        "id": "budget",
        "status": "ok",
        "message": f"source {analysis['source']['bytes']}/{analysis['limits']['source_bytes']} B · "
                   f"{stats['vertices']}/500000 verts · {stats['triangles']}/1000000 tris",
        "source_bytes": analysis["source"]["bytes"],
        "source_limit": analysis["limits"]["source_bytes"],
        "vertices": stats["vertices"],
        "triangles": stats["triangles"],
    })

    warnings = [d for d in diagnostics if d.get("severity") == "warning"]
    return {
        "ok": True,
        **base,
        "stats": stats,
        "bounds": bounds,
        "source": analysis["source"],
        "checks": checks,
        "warnings": warnings,
        "diagnostics": diagnostics,
        "offground": next((c.get("below", []) for c in checks if c.get("id") == "ground"), []),
        "lint": lint_findings,
        "texture_refs": tex_refs,
    }


# ---------------------------------------------------------------------------
# Inspection
# ---------------------------------------------------------------------------
def _matches(value: str, pattern: str | None) -> bool:
    if not pattern:
        return True
    return fnmatch.fnmatchcase(value, pattern)


def select_bounds(analysis: dict[str, Any], focus: str | None = None) -> tuple[dict[str, Any], list[dict[str, Any]], str]:
    """Return union bounds for all parts / one part / one group (or group subtree)."""
    parts = analysis["parts"]
    groups = analysis["groups"]
    if not focus:
        return analysis["bounds"], parts, "model"

    matched = [p for p in parts if p["name"] == focus]
    if matched:
        selected = matched
        label = f"part:{focus}"
    else:
        group_paths = [g["path"] for g in groups]
        gp = focus if focus in group_paths else None
        if gp is None:
            # allow the leaf segment when it uniquely identifies a group
            leaf = [g["path"] for g in groups if g["name"] == focus]
            if len(leaf) == 1:
                gp = leaf[0]
        if gp is not None:
            selected = [p for p in parts if p["group"] == gp or p["group"].startswith(gp + "/")]
            label = f"group:{gp}"
        else:
            globbed = [p for p in parts if fnmatch.fnmatchcase(p["name"], focus)]
            if globbed:
                selected = globbed
                label = f"parts:{focus}"
            else:
                raise ToolError(
                    f"focus '{focus}' matched no part or group. "
                    f"Groups: {', '.join(group_paths[:20])}; example parts: {', '.join(p['name'] for p in parts[:8])}",
                    code="focus_not_found",
                )
    if not selected:
        raise ToolError(f"focus '{focus}' matched no mesh parts", code="focus_empty")
    lo = [min(float(p["bounds"]["min"][i]) for p in selected) for i in range(3)]
    hi = [max(float(p["bounds"]["max"][i]) for p in selected) for i in range(3)]
    return {
        "min": lo,
        "max": hi,
        "size": [hi[i] - lo[i] for i in range(3)],
        "center": [(hi[i] + lo[i]) * 0.5 for i in range(3)],
    }, selected, label


def inspect_model(model: str, params: Any = None, *, part: str | None = None, group: str | None = None,
                  material: str | None = None, query: str | None = None,
                  include_materials: bool = False, include_groups: bool = True,
                  limit: int = 200, offset: int = 0) -> dict[str, Any]:
    model_path = resolve_path(model)
    params_json = params_to_json(params)
    analysis = analyze_model(model, params)
    if not analysis.get("ok"):
        err = analysis.get("error") or {}
        raise ToolError(err.get("formatted") or err.get("message") or "MQM compile failed",
                        code="compile_error", data=analysis)

    all_parts = analysis["parts"]
    all_groups = analysis["groups"]
    if group:
        g = group.rstrip("/")
        groups_sel = [gp for gp in all_groups if gp["path"] == g or gp["path"].startswith(g + "/") or gp["name"] == g]
        if not groups_sel:
            raise ToolError(f"group '{group}' not found", code="group_not_found")
        group_paths = {gp["path"] for gp in groups_sel}
        parts_sel = [p for p in all_parts
                     if p["group"] in group_paths or any(p["group"].startswith(gp + "/") for gp in group_paths)]
        groups_view = groups_sel
    else:
        parts_sel = list(all_parts)
        groups_view = all_groups

    if part:
        parts_sel = [p for p in parts_sel if _matches(p["name"], part)]
    if material:
        parts_sel = [p for p in parts_sel if _matches(p["material"], material)]
    if query:
        q = query.lower()
        parts_sel = [p for p in parts_sel
                     if q in p["name"].lower() or q in p["group"].lower() or q in p["material"].lower()]

    total = len(parts_sel)
    offset = max(0, int(offset))
    limit = max(1, min(int(limit), 1000)) if limit else 1000
    page = parts_sel[offset: offset + limit]

    result: dict[str, Any] = {
        "ok": True,
        "model": str(model_path),
        "name": analysis.get("name"),
        "params": params_json or "{}",
        "stats": analysis["stats"],
        "bounds": analysis["bounds"],
        "source": analysis["source"],
        "filters": {"part": part, "group": group, "material": material, "query": query},
        "groups": groups_view if include_groups else [],
        "materials": analysis["materials"] if include_materials else [m["name"] for m in analysis["materials"]],
        "parts_total": len(all_parts),
        "parts_matched": total,
        "offset": offset,
        "limit": limit,
        "parts": page,
    }
    return result
