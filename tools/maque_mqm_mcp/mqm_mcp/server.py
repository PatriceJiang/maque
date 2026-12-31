"""Minimal stdio MCP server for maque MQM modelling (JSON-RPC 2.0, newline-delimited)."""
from __future__ import annotations

import base64
import json
import os
import sys
import traceback
from pathlib import Path
from typing import Any

from .common import REPO_ROOT, ToolError, eprint
from .doctor import VERSION
from .tools import TOOLS, call_tool, tool_names

SERVER_NAME = "maque-mqm-mcp"
SUPPORTED_PROTOCOLS = ("2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05")
DEBUG = os.environ.get("MQM_MCP_DEBUG") == "1"
TRACE = os.environ.get("MQM_MCP_TRACE", "")


def _trace(text: str) -> None:
    if not TRACE:
        return
    try:
        with open(TRACE, "a", encoding="utf-8") as fh:
            fh.write(text + "\n")
    except OSError:
        pass

INSTRUCTIONS = """maque MQM modelling tools. Typical loop:
1) mqm_validate(model) — CPU compile + errors + stats + below-ground/texture/lint warnings.
2) mqm_inspect(model, group="fins") — locate buckets/bounds/materials.
3) mqm_preview(model, views=["hero","top","side","wire:top"]) — one-shot multi-view contact sheet.
   Add focus="cockpit" (part or group) for a tight close-up. Add ground=true for perspective views.
4) mqm_compare(image_a=render, image_b=reference, mode="overlay", crop_b=..., rotate_b=...) to check proportions;
   mode="diff" for baseline regressions.
Call mqm_doctor first when a player is missing or an operator is reported unsupported.
Do not use MCP tools as a per-primitive modelling API: write MQM text/generator, use these tools for feedback.
"""

GUIDE = """# maque MQM quick reference (for tool users)

MQM v1 is a self-contained, Y-up, metre, sRGB runtime model DSL. Full docs:
`docs/40-运行时模型DSL.md` (also exposed as resource `mqm://docs/runtime-model-dsl`).

## Fast loop
1. **validate** first — it is CPU-only and fast. Fix compile errors; review `warnings`.
2. **inspect** filters parts by group/part/material. `focus` in preview accepts a part name,
   a group path or a group leaf name (e.g. `cockpit`, `fins`, `wings`).
3. **preview** renders selected views in one player process; use `wire:top`, `wire:side` for silhouette checks.
   Camera auto-framing: top/side/front are orthographic, hero/rear perspective.
   Side camera sits at -X so +Z (nose) points right; top camera sits above so +Z points up.
4. **compare**: crop/rotate a reference view, then overlay it on the preview's orthographic image.
   `align="auto"` matches the longer bbox axis with uniform scale and centers it; inspect the magenta
   reference vs cyan model bounds and `mask_iou`.
5. **doctor** checks the CLI/player build and runs a loft/bevel/extrude/inst probe.

## MQM pitfalls that compilers cannot catch
- `move(...) | rot(...)` rotates around the **model origin**, not the moved part. Usually write `rot | move`.
- `mirror(x)` copies geometry; it does not re-layout text. Serial numbers/stencils need independent
  placement on both sides if they must read normally from each side.
- Overlay strips (LE colors, panel seams, stars) must be slightly proud of their base surface and start
  outside intersecting bodies; otherwise thin triangles peek through the fuselage.
- Materials are a first-definition-wins palette; a part belongs to one (group, material) bucket.
- `loft` sections are in XZ at ascending Y stations; use `rot(-90,0,0)` + `move(0,0,offset)` to align
  a fuselage-like loft with +Z.
- `bevel` is one segment, equal width; avoids holes on non-convex shapes. Part overlaps are allowed;
  overall watertightness is not guaranteed.

## Environment
- `maque_mqm_cli` (built from `tools/maque_mqm_mcp/cpp`) compiles without GPU.
- `maque_player` (headless `MAQUE_WINDOW=0x0`) renders previews with WebGPU.
- Stale player builds fail with "MQM v1 不支持 CAD 算子 'bevel'"; rebuild (`cmake --build build-win --target maque_player`).
"""


def _resource_list() -> list[dict[str, Any]]:
    return [
        {
            "uri": "mqm://guide/quickstart",
            "name": "MQM modelling quickstart",
            "description": "Tool loop, camera conventions and pitfalls learned while modelling the J-20.",
            "mimeType": "text/markdown",
        },
        {
            "uri": "mqm://docs/runtime-model-dsl",
            "name": "MQM runtime model DSL docs",
            "description": "Repository docs/40-运行时模型DSL.md (full MQM v1 reference).",
            "mimeType": "text/markdown",
        },
        {
            "uri": "mqm://docs/j20-example",
            "name": "J-20 example README",
            "description": "How the J-20 showcase asset and wireframe comparison were built.",
            "mimeType": "text/markdown",
        },
    ]


def _resource_read(uri: str) -> dict[str, Any]:
    if uri == "mqm://guide/quickstart":
        text = GUIDE
    elif uri == "mqm://docs/runtime-model-dsl":
        p = REPO_ROOT / "docs" / "40-运行时模型DSL.md"
        if not p.is_file():
            raise ToolError(f"resource missing on disk: {p}", code="missing_resource")
        text = p.read_text(encoding="utf-8")
    elif uri == "mqm://docs/j20-example":
        p = REPO_ROOT / "scenes" / "j20" / "README.md"
        if not p.is_file():
            raise ToolError(f"resource missing on disk: {p}", code="missing_resource")
        text = p.read_text(encoding="utf-8")
    else:
        raise ToolError(f"unknown resource: {uri}", code="missing_resource")
    return {"contents": [{"uri": uri, "mimeType": "text/markdown", "text": text}]}


def _send(obj: dict[str, Any]) -> None:
    data = json.dumps(obj, ensure_ascii=False, separators=(",", ":")) + "\n"
    _trace(f"send id={obj.get('id')!r} bytes={len(data)}")
    sys.stdout.buffer.write(data.encode("utf-8"))
    sys.stdout.buffer.flush()
    _trace("sent")


def _result(req_id: Any, result: Any) -> None:
    _send({"jsonrpc": "2.0", "id": req_id, "result": result})


def _error(req_id: Any, code: int, message: str, data: Any = None) -> None:
    err: dict[str, Any] = {"code": code, "message": message}
    if data is not None:
        err["data"] = data
    _send({"jsonrpc": "2.0", "id": req_id, "error": err})


def _text_payload(payload: Any) -> str:
    return json.dumps(payload, ensure_ascii=False, indent=2)


def _tool_error_payload(exc: ToolError) -> dict[str, Any]:
    out: dict[str, Any] = {"ok": False, "error": {"code": exc.code, "message": exc.message}}
    if isinstance(exc.data, dict):
        if isinstance(exc.data.get("error"), dict):
            out["error_detail"] = exc.data["error"]
        if isinstance(exc.data.get("log_tail"), str):
            out["log_tail"] = exc.data["log_tail"]
    return out


def _handle_tools_call(req_id: Any, params: dict[str, Any]) -> None:
    name = params.get("name")
    args = params.get("arguments")
    if not isinstance(name, str):
        _error(req_id, -32602, "tools/call requires params.name")
        return
    try:
        payload, images = call_tool(name, args if args is not None else {})
        content: list[dict[str, Any]] = [{"type": "text", "text": _text_payload(payload)}]
        for p in images:
            path = Path(p)
            try:
                raw = path.read_bytes()
            except OSError as exc:
                if DEBUG:
                    eprint(f"image read failed: {p}: {exc}")
                continue
            if len(raw) > 20 * 1024 * 1024:
                if DEBUG:
                    eprint(f"image too large to inline: {p} ({len(raw)} bytes)")
                continue
            content.append({
                "type": "image",
                "data": base64.b64encode(raw).decode("ascii"),
                "mimeType": "image/png",
            })
        _result(req_id, {"content": content, "isError": False})
    except ToolError as exc:
        res = {"content": [{"type": "text", "text": _text_payload(_tool_error_payload(exc))}], "isError": True}
        _result(req_id, res)
    except Exception as exc:  # internal error: keep the server alive, report a useful message
        if DEBUG:
            eprint(traceback.format_exc())
        payload = {"ok": False, "error": {"code": "internal_error", "message": f"{type(exc).__name__}: {exc}"}}
        _result(req_id, {"content": [{"type": "text", "text": _text_payload(payload)}], "isError": True})


def handle_message(msg: Any) -> None:
    if not isinstance(msg, dict):
        _error(None, -32600, "Invalid Request")
        return
    method = msg.get("method")
    is_notification = "id" not in msg
    req_id = msg.get("id")
    params = msg.get("params") or {}

    if not isinstance(method, str):
        if not is_notification:
            _error(req_id, -32600, "Invalid Request: missing method")
        return
    _trace(f"recv {method} id={req_id!r}")

    # notifications never get a response
    if is_notification:
        if method == "notifications/cancelled" and DEBUG:
            eprint(f"cancelled: {params}")
        return

    try:
        if method == "initialize":
            requested = params.get("protocolVersion") if isinstance(params, dict) else None
            proto = requested if requested in SUPPORTED_PROTOCOLS else SUPPORTED_PROTOCOLS[0]
            result = {
                "protocolVersion": proto,
                "capabilities": {
                    "tools": {"listChanged": False},
                    "resources": {"subscribe": False, "listChanged": False},
                },
                "serverInfo": {"name": SERVER_NAME, "version": VERSION},
                "instructions": INSTRUCTIONS,
            }
            _result(req_id, result)
        elif method == "ping":
            _result(req_id, {})
        elif method == "shutdown":
            _result(req_id, {})
        elif method == "tools/list":
            _result(req_id, {"tools": TOOLS})
        elif method == "tools/call":
            _handle_tools_call(req_id, params if isinstance(params, dict) else {})
        elif method == "resources/list":
            _result(req_id, {"resources": _resource_list()})
        elif method == "resources/read":
            uri = params.get("uri") if isinstance(params, dict) else None
            if not isinstance(uri, str):
                _error(req_id, -32602, "resources/read requires params.uri")
            else:
                _result(req_id, _resource_read(uri))
        elif method in ("prompts/list", "logging/setLevel", "completion/complete"):
            _error(req_id, -32601, f"Method not found: {method}")
        else:
            _error(req_id, -32601, f"Method not found: {method}")
    except ToolError as exc:
        _error(req_id, -32602, exc.message, {"code": exc.code})
    except Exception as exc:
        if DEBUG:
            eprint(traceback.format_exc())
        _error(req_id, -32603, f"Internal error: {type(exc).__name__}: {exc}")


def main() -> None:
    # Ensure binary-clean UTF-8 JSON on Windows pipes.
    try:
        sys.stdout.reconfigure(encoding="utf-8", newline="\n")
        sys.stderr.reconfigure(encoding="utf-8")
    except Exception:
        pass
    eprint(f"{SERVER_NAME} {VERSION} ready (tools: {', '.join(tool_names())})")
    _trace(f"ready pid={os.getpid()} exe={sys.executable}")
    for raw in sys.stdin.buffer:
        line = raw.decode("utf-8", errors="replace").strip()
        _trace(f"line bytes={len(line)}")
        if not line:
            continue
        try:
            msg = json.loads(line)
        except json.JSONDecodeError as exc:
            _error(None, -32700, f"Parse error: {exc}")
            continue
        handle_message(msg)
        if isinstance(msg, dict) and msg.get("method") == "exit":
            break


if __name__ == "__main__":
    main()
