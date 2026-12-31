"""Single-process multi-view preview renderer for MQM models.

Generates a temporary scene/script next to the .mqm source (so relative textures
keep working), then asks maque_player to capture all selected views in one run
using --shot-seq.  Cameras are auto-framed from the CPU analyzer's bounds.
"""
from __future__ import annotations

import json
import math
import os
import shutil
import subprocess
import time
import uuid
from pathlib import Path
from typing import Any

from PIL import Image, ImageDraw, ImageFont

from .analyzer import select_bounds
from .common import (
    REPO_ROOT,
    ToolError,
    analyze_model,
    find_player,
    params_to_json,
    resolve_output_dir,
    resolve_path,
)

BASE_VIEWS = ("hero", "rear", "top", "side", "front")
# direction from target to camera, in model space (X right, Y up, Z nose/forward)
VIEW_DIRS = {
    "hero": (0.56, 0.28, 0.78),
    "rear": (0.55, 0.28, -0.78),
    "top": (0.0, 1.0, 0.0),
    "side": (-1.0, 0.0, 0.0),
    "front": (0.0, 0.0, 1.0),
}
BASE_AZ = math.atan2(VIEW_DIRS["hero"][0], VIEW_DIRS["hero"][2])
LIGHT_BASE = [
    ("key_light", -0.75, 0.50, 0.0, 3.65, (1.0, 0.98, 0.955), 10),
    ("fill_light", -0.28, -0.95, 0.0, 1.65, (0.64, 0.76, 1.0), 5),
    ("rim_light", -0.34, 2.58, 0.0, 1.25, (1.0, 0.74, 0.52), 6),
    ("port_fill", -0.50, -0.90, 0.0, 0.78, (0.66, 0.78, 1.0), 4),
]
BACKGROUND = (16, 22, 31)


def _norm(v):
    n = math.sqrt(sum(c * c for c in v))
    if n < 1e-12:
        return (0.0, 0.0, 1.0)
    return tuple(c / n for c in v)


def _dot(a, b):
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]


def _cross(a, b):
    return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])


def _corners(bounds):
    lo, hi = bounds["min"], bounds["max"]
    return [(x, y, z) for x in (lo[0], hi[0]) for y in (lo[1], hi[1]) for z in (lo[2], hi[2])]


def _fit_view(base: str, bounds: dict[str, Any], width: int, height: int, *, parts: list[dict[str, Any]] | None = None,
              margin: float = 1.12, free_margin: float = 1.06) -> dict[str, Any]:
    """Fit one camera to the given bounds. Returns camera metadata for JS."""
    aspect = width / height
    center = list(bounds["center"])
    size = bounds["size"]
    diag = math.sqrt(sum(s * s for s in size)) or 1.0
    vdir = _norm(VIEW_DIRS[base])
    ortho = base in ("top", "side", "front")
    fov = 34.0
    if not ortho:
        fwd = (-vdir[0], -vdir[1], -vdir[2])
        up_world = (0.0, 1.0, 0.0)
        right = _norm(_cross(fwd, up_world))
        up = _cross(right, fwd)
        tan_v = math.tan(math.radians(fov) * 0.5)
        tan_h = tan_v * aspect
        d = 0.0
        # Fit the part boxes, not the empty corners of the overall bbox: for a
        # wide aircraft the near wingtip and the nose are box corners that do not
        # exist, and fitting them pushes the camera far too far back.
        fit_points: list[tuple[float, float, float]] = []
        if parts:
            for p in parts:
                fit_points.extend(_corners(p["bounds"]))
        if not fit_points:
            fit_points = _corners(bounds)
        for c in fit_points:
            rel = (c[0] - center[0], c[1] - center[1], c[2] - center[2])
            x = abs(_dot(rel, right))
            y = abs(_dot(rel, up))
            f = _dot(rel, fwd)
            d = max(d, x / tan_h - f, y / tan_v - f)
        d = max(0.1, d * free_margin)
        pos = [center[i] + vdir[i] * d for i in range(3)]
        near = max(0.02, d * 0.005)
        far = d + diag * 3.0 + 20.0
        ortho_h = 0.0
    else:
        d = max(20.0, diag * 2.0 + 10.0)
        pos = [center[i] + vdir[i] * d for i in range(3)]
        if base == "top":
            # tiny Z offset fixes the look-at up vector without changing the framing
            pos[2] -= max(1e-4, d * 0.002)
            ext_v = size[2]
            ext_h = size[0]
        elif base == "side":
            ext_v = size[1]
            ext_h = size[2]
        else:  # front
            ext_v = size[1]
            ext_h = size[0]
        ortho_h = max(ext_v, ext_h / aspect) * margin
        near = 0.05
        far = d + diag * 3.0 + 20.0

    # rotate the studio light rig so every view gets the same relative key/fill/rim
    if base == "top":
        delta = 0.0
    else:
        az = math.atan2(vdir[0], vdir[2])
        delta = az - BASE_AZ
    lights = [[rx, ry + delta, rz] for _, rx, ry, rz, *_ in LIGHT_BASE]
    return {
        "base": base,
        "ortho": ortho,
        "pos": [round(v, 6) for v in pos],
        "target": [round(v, 6) for v in center],
        "fov": fov,
        "ortho_height": round(ortho_h, 6),
        "near": round(near, 5),
        "far": round(far, 4),
        "lights": lights,
    }


# ---------------------------------------------------------------------------
# Temporary scene/script emitted next to the .mqm (keeps relative textures valid)
# ---------------------------------------------------------------------------
def _scene_json(width: int, height: int, cfg: dict[str, Any], ground: dict[str, Any] | None) -> dict[str, Any]:
    diag = cfg["diag"]
    key = LIGHT_BASE[0]
    ground_entities = []
    if ground is not None:
        gx, gy, gz = ground["position"]
        gs = ground["scale"]
        ground_entities.append({
            "name": "ground",
            "components": [
                {"type": "scene.Transform3D", "local": {
                    "position": {"x": gx, "y": gy, "z": gz},
                    "scale": {"x": gs[0], "y": gs[1], "z": gs[2]}}},
                {"type": "render.MeshRenderer", "cast_shadow": 0, "receive_shadow": True},
                {"type": "asset.PbrMaterial",
                 "base_color": {"r": 0.045, "g": 0.052, "b": 0.064, "a": 1.0},
                 "metallic": 0.18, "roughness": 0.45},
            ],
        })
    first = cfg["views"][0]
    return {
        "title": f"MQM preview - {cfg['title']}",
        "script": cfg["script"],
        "width": width,
        "height": height,
        "views": 1,
        "seed": 2011,
        "tone_mapping": 4,
        "msaa_samples": 4,
        "env_color": {"r": 0.125, "g": 0.155, "b": 0.215, "a": 1.0},
        "env_intensity": 0.72,
        "env_sky_color": {"r": 0.38, "g": 0.46, "b": 0.62, "a": 1.0},
        "env_ground_color": {"r": 0.055, "g": 0.052, "b": 0.050, "a": 1.0},
        "env_highlight": 1.35,
        "env_rotation": 25.0,
        "entities": [
            {
                "name": "camera",
                "components": [
                    {"type": "scene.Transform3D", "local": {"position": {"x": first["pos"][0], "y": first["pos"][1], "z": first["pos"][2]}}},
                    {"type": "render.Camera3D", "active": True, "fov_y": first["fov"],
                     "near": first["near"], "far": first["far"], "clear_mode": 1,
                     "clear_color": {"r": 0.020, "g": 0.027, "b": 0.040, "a": 1.0},
                     "exposure": 1.15, "orbit_controls": False, "occlusion_culling": False},
                ],
            },
            *[
                {
                    "name": name,
                    "components": [
                        {"type": "scene.Transform3D", "local": {
                            "rotation": {"x": rx, "y": ry, "z": rz}}},
                        {"type": "render.Light", "type": 0, "intensity": intensity,
                         "color": {"r": col[0], "g": col[1], "b": col[2], "a": 1.0},
                         "shadow_mode": 2 if (name == "key_light" and ground is not None) else 0,
                         **({"shadow_distance": max(30.0, diag * 3.0), "shadow_resolution": 1024,
                             "shadow_cascades": 3, "shadow_split_lambda": 0.65, "shadow_cascade_blend": 0.15,
                             "shadow_normal_bias": 0.018, "shadow_fade_distance": 0.12}
                            if name == "key_light" and ground is not None else {}),
                         "priority": prio},
                    ],
                }
                for (name, rx, ry, rz, intensity, col, prio) in LIGHT_BASE
            ],
            *ground_entities,
        ],
    }


_SCRIPT = r"""
const CFG = __CFG__;
let cam = -1, root = -1, groundEnt = -1;
let lightEnts = [];

function apply_view(v) {
  if (cam < 0) return;
  node_set_local_position(cam, v.pos[0], v.pos[1], v.pos[2]);
  node_set_number(cam, "render.Camera3D", "projection", v.ortho ? 1 : 0);
  node_set_number(cam, "render.Camera3D", "fov_y", v.fov);
  node_set_number(cam, "render.Camera3D", "ortho_height", v.ortho_height);
  node_set_number(cam, "render.Camera3D", "near", v.near);
  node_set_number(cam, "render.Camera3D", "far", v.far);
  node_look_at(cam, v.target[0], v.target[1], v.target[2]);
  for (let i = 0; i < lightEnts.length && i < v.lights.length; i++) {
    const l = v.lights[i];
    node_set_local_rotation(lightEnts[i], l[0], l[1], l[2]);
  }
  if (groundEnt >= 0) node_set_active(groundEnt, (CFG.ground && !v.ortho) ? 1 : 0);
}

function on_start() {
  cam = entity_find("camera");
  groundEnt = entity_find("ground");
  for (const name of ["key_light", "fill_light", "rim_light", "port_fill"]) {
    const e = entity_find(name);
    if (e >= 0) lightEnts.push(e);
  }
  const h = model.load(CFG.model, CFG.params);
  if (h < 1) { log("[mqm_mcp] FAIL load " + model.last_error()); return; }
  root = model.instantiate(h, -1, 0.0, 0.0, 0.0);
  if (root < 0) { log("[mqm_mcp] FAIL instantiate " + model.last_error()); return; }
  log("[mqm_mcp] loaded parts=" + model.instance_part_count(root));
  apply_view(CFG.views[0]);
}

function update(dt) {
  // Shots are taken at frames 2..N+1; update() for frame f runs before the shot.
  const idx = director_frame() - 2;
  if (idx >= 0 && idx < CFG.views.length) apply_view(CFG.views[idx]);
}
"""


def _run_player(player: Path, scene: Path, frames: list[int], outdir: Path, *, wireframe: bool, timeout: float) -> str:
    env = os.environ.copy()
    env["MAQUE_WINDOW"] = "0x0"
    for key in ("MAQUE_SHOT", "MAQUE_SHOT_FRAME", "MAQUE_SHOT_SEQ", "MAQUE_SHOT_FRAMES",
                "MAQUE_SHOT_EVERY", "MAQUE_SHOT_COUNT", "MAQUE_MAX_FRAMES", "MAQUE_ENGINE_OPTIONS",
                "MAQUE_CAPTURE", "MAQUE_CAPTURE_WGPU"):
        env.pop(key, None)
    if wireframe:
        env["MAQUE_ENGINE_OPTIONS"] = "mode=wireframe"
    template = str(outdir / "raw_{}.png")
    cmd = [str(player), "--shot-seq", template, "--shot-frames", ",".join(str(f) for f in frames), str(scene)]
    try:
        res = subprocess.run(cmd, env=env, capture_output=True, timeout=timeout)
    except subprocess.TimeoutExpired:
        raise ToolError(f"preview render timed out after {timeout:.0f}s", code="render_timeout")
    out = (res.stdout or b"").decode("utf-8", errors="replace")
    err = (res.stderr or b"").decode("utf-8", errors="replace")
    log = out + ("\n" + err if err.strip() else "")
    if res.returncode != 0 or "[mqm_mcp] FAIL" in log or "script] exception" in log:
        tail = "\n".join(log.splitlines()[-24:])
        raise ToolError(
            f"preview render failed (exit {res.returncode}). "
            "If the log says an MQM operator is unsupported, rebuild maque_player from current sources "
            "(cmake --build build-win --target maque_player).\n" + tail,
            code="render_failed",
            data={"log_tail": tail},
        )
    return log


def _font(size: int):
    for p in (r"C:\Windows\Fonts\consola.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
              "/System/Library/Fonts/Menlo.ttc"):
        try:
            return ImageFont.truetype(p, size)
        except OSError:
            continue
    return ImageFont.load_default()


def _make_sheet(shots: list[dict[str, Any]], out_path: Path, model_name: str) -> Path:
    """Compose a labelled contact sheet (max 3 columns) from rendered shots."""
    n = len(shots)
    cols = 2 if n <= 4 else 3
    rows = math.ceil(n / cols)
    tile_w = 760 if n <= 4 else 600
    gap = 16
    label_h = 36
    max_img_h = 560 if n <= 4 else 460
    tiles = []
    for s in shots:
        im = Image.open(s["path"]).convert("RGB")
        scale = min(tile_w / im.width, (max_img_h - label_h) / im.height)
        nw, nh = max(1, round(im.width * scale)), max(1, round(im.height * scale))
        im = im.resize((nw, nh), Image.Resampling.LANCZOS)
        tile = Image.new("RGB", (tile_w, max_img_h), (11, 17, 25))
        tile.paste(im, ((tile_w - nw) // 2, (max_img_h - label_h - nh) // 2))
        d = ImageDraw.Draw(tile)
        d.rectangle([0, max_img_h - label_h, tile_w, max_img_h], fill=(8, 13, 19))
        d.line([(0, max_img_h - label_h), (tile_w, max_img_h - label_h)], fill=(34, 48, 62), width=1)
        d.text((12, max_img_h - label_h + 9), s["label"], font=_font(17), fill=(196, 212, 226))
        tiles.append(tile)
    sheet = Image.new("RGB", (cols * tile_w + (cols - 1) * gap, rows * max_img_h + (rows - 1) * gap), BACKGROUND)
    for i, tile in enumerate(tiles):
        r, c = divmod(i, cols)
        sheet.paste(tile, (c * (tile_w + gap), r * (max_img_h + gap)))
    sheet.save(out_path, optimize=True)
    return out_path


def preview_model(model: str, *, views: list[str] | None = None, params: Any = None,
                  focus: str | None = None, width: int = 1280, height: int = 800,
                  ground: bool = False, contact_sheet: bool = True,
                  inline: str = "sheet", out_dir: str | None = None,
                  margin: float = 1.12, timeout: float = 120.0) -> dict[str, Any]:
    model_path = resolve_path(model)
    if not model_path.is_file():
        raise ToolError(f"model file not found: {model_path}", code="missing_model")
    analysis = analyze_model(model, params)
    if not analysis.get("ok"):
        err = analysis.get("error") or {}
        raise ToolError(err.get("formatted") or err.get("message") or "MQM compile failed",
                        code="compile_error", data=analysis)
    params_json = params_to_json(params)

    if width < 160 or height < 120 or width > 3840 or height > 2400:
        raise ToolError("width must be 160..3840 and height 120..2400", code="bad_size")
    width, height = int(width), int(height)

    if views is None:
        views = ["hero", "top", "side"]
    if isinstance(views, str):
        views = [views]
    if not isinstance(views, list) or not views:
        raise ToolError("views must be a non-empty list", code="bad_views")
    if inline not in ("sheet", "all", "none"):
        raise ToolError("inline must be 'sheet', 'all' or 'none'", code="bad_inline")

    parsed: list[dict[str, Any]] = []
    for raw in views:
        if not isinstance(raw, str):
            raise ToolError("views must be strings like 'hero' or 'wire:top'", code="bad_views")
        wire = raw.startswith("wire:")
        base = raw[5:] if wire else raw
        if base not in BASE_VIEWS:
            raise ToolError(f"unknown view '{raw}'; allowed: {', '.join(BASE_VIEWS)} (prefix wire:)",
                            code="bad_views")
        parsed.append({"raw": raw, "base": base, "wire": wire})
    if len(parsed) > 9:
        raise ToolError("at most 9 views per preview call", code="bad_views")

    sub_bounds, matched_parts, focus_label = select_bounds(analysis, focus)

    player = find_player()
    out_path = resolve_output_dir(out_dir, default_name="preview")
    model_name = analysis.get("name") or model_path.stem
    diag = math.sqrt(sum((sub_bounds["max"][i] - sub_bounds["min"][i]) ** 2 for i in range(3))) or 1.0

    views_cfg: list[dict[str, Any]] = []
    used_names: set[str] = set()
    for i, p in enumerate(parsed):
        vc = _fit_view(p["base"], sub_bounds, width, height, parts=matched_parts, margin=margin)
        name = ("wire_" if p["wire"] else "") + p["base"]
        if name in used_names:
            k = 2
            while f"{name}_{k}" in used_names:
                k += 1
            name = f"{name}_{k}"
        used_names.add(name)
        vc.update({
            "idx": i,
            "name": name,
            "raw": p["raw"],
            "mode": "wire" if p["wire"] else "shaded",
            "label": f"{i + 1:02d}  {p['raw']}" + (f"  ·  focus: {focus_label}" if focus else ""),
            "out": str(out_path / f"{name}.png"),
        })
        views_cfg.append(vc)

    # ground plane spans the whole model, not just the focus
    gb = analysis["bounds"]
    g_diag = math.sqrt(sum((gb["max"][i] - gb["min"][i]) ** 2 for i in range(3))) or 1.0
    ground_cfg = None
    if ground:
        ext = max(g_diag * 8.0, 60.0)
        ground_cfg = {
            "position": [0.0, float(gb["min"][1]) - 0.06, 0.0],
            "scale": [ext / 1.2, 0.1, ext / 1.2],
        }

    cfg = {
        "title": str(model_name),
        "model": model_path.name,
        "params": params_json,
        "script": "",  # filled later
        "views": [{k: v[k] for k in ("pos", "target", "ortho", "fov", "ortho_height", "near", "far", "lights")}
                  for v in views_cfg],
        "ground": bool(ground),
        "diag": diag,
    }
    scene_path = js_path = None
    t0 = time.time()
    logs: list[str] = []
    stage = None
    try:
        uid = uuid.uuid4().hex[:10]
        stem = f"mqm_mcp_preview_{os.getpid()}_{uid}"
        scene_path = model_path.parent / f"{stem}.scn"
        js_path = model_path.parent / f"{stem}.js"
        cfg["script"] = js_path.name
        scene = _scene_json(width, height, cfg, ground_cfg)
        js = _SCRIPT.replace("__CFG__", json.dumps(cfg, ensure_ascii=False))
        scene_path.write_text(json.dumps(scene, ensure_ascii=False, indent=2), encoding="utf-8")
        js_path.write_text(js, encoding="utf-8")
        # The player is often launched from a Low-integrity workspace (see AGENTS.md),
        # so it may be unable to write to %TEMP% or other Medium-integrity output dirs.
        # Always render into a staging dir inside the repo, then let Python (which
        # usually has wider access) move the files to the requested out_dir.
        stage = REPO_ROOT / ".cache" / "mqm_mcp" / "_stage" / f"{os.getpid()}_{uuid.uuid4().hex[:8]}"
        stage.mkdir(parents=True, exist_ok=True)

        for wire in (False, True):
            group = [v for v in views_cfg if v["mode"] == ("wire" if wire else "shaded")]
            if not group:
                continue
            frames = [v["idx"] + 2 for v in group]
            log = _run_player(player, scene_path, frames, stage, wireframe=wire, timeout=timeout)
            logs.append(log)
            for v in group:
                raw = stage / f"raw_{v['idx'] + 2}.png"
                if not raw.is_file():
                    tail = "\n".join(log.splitlines()[-16:])
                    raise ToolError(f"render finished but '{raw.name}' was not written.\n{tail}",
                                    code="render_failed")
                if raw.resolve() != Path(v["out"]).resolve():
                    shutil.move(str(raw), v["out"])
    finally:
        for p in (scene_path, js_path):
            try:
                if p is not None:
                    p.unlink()
            except OSError:
                pass
        if stage is not None:
            shutil.rmtree(stage, ignore_errors=True)

    elapsed = time.time() - t0
    shots = []
    for v in views_cfg:
        if not Path(v["out"]).is_file():
            raise ToolError(f"expected render missing: {v['out']}", code="render_failed")
        shots.append({
            "name": v["name"], "view": v["raw"], "mode": v["mode"],
            "focus": focus_label if focus else None,
            "width": width, "height": height,
            "path": v["out"],
            "label": v["label"],
        })

    sheet_path = None
    if contact_sheet and len(shots) > 1:
        sheet_path = _make_sheet(shots, out_path / "contact_sheet.png", str(model_name))
    elif contact_sheet and len(shots) == 1:
        sheet_path = Path(shots[0]["path"])

    images: list[str] = []
    if inline == "all":
        images = [s["path"] for s in shots]
        if sheet_path is not None and str(sheet_path) not in images:
            images.append(str(sheet_path))
    elif inline == "sheet":
        if sheet_path is not None:
            images = [str(sheet_path)]
        elif shots:
            images = [shots[0]["path"]]

    log_path = out_path / "render.log"
    log_path.write_text("\n\n".join(logs), encoding="utf-8")

    payload = {
        "ok": True,
        "model": str(model_path),
        "name": model_name,
        "focus": focus_label if focus else None,
        "focus_parts": [p["name"] for p in matched_parts][:20] if focus else None,
        "stats": analysis["stats"],
        "bounds": analysis["bounds"],
        "focus_bounds": sub_bounds,
        "views": shots,
        "contact_sheet": str(sheet_path) if sheet_path else None,
        "inline": inline,
        "width": width,
        "height": height,
        "ground": bool(ground),
        "render_seconds": round(elapsed, 2),
        "renderer": str(player),
        "render_log": str(log_path),
        "output_dir": str(out_path),
        "_images": images,
    }
    return payload
