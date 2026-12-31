"""Shared helpers for maque_mqm_mcp: locate tools, run the CPU analyzer, cache results."""
from __future__ import annotations

import copy
import json
import os
import subprocess
import sys
import time
from pathlib import Path
from typing import Any

REPO_ROOT = Path(__file__).resolve().parents[3]


class ToolError(Exception):
    """An expected, user-facing tool failure (bad arguments, missing binary, render failure)."""

    def __init__(self, message: str, *, code: str = "error", data: dict[str, Any] | None = None):
        super().__init__(message)
        self.message = message
        self.code = code
        self.data = data or {}


def _candidates(binary: str) -> list[Path]:
    exe = binary + (".exe" if os.name == "nt" else "")
    pats = [
        f"build-win/tools/{exe}",
        f"build/tools/{exe}",
        f"build-win/tools/*/{exe}",
        f"build/tools/*/{exe}",
        f"build-*/tools/{exe}",
        f"build-*/tools/*/{exe}",
    ]
    out: list[Path] = []
    for pat in pats:
        out.extend(REPO_ROOT.glob(pat))
    return [p for p in out if p.is_file()]


def find_cli(explicit: str | None = None) -> Path:
    if explicit:
        p = resolve_path(explicit)
        if p.is_file():
            return p
        raise ToolError(f"MQM CLI not found: {p}", code="missing_cli")
    env = os.environ.get("MAQUE_MQM_CLI")
    if env:
        p = Path(env).expanduser()
        if p.is_file():
            return p
    cands = _candidates("maque_mqm_cli")
    if not cands:
        raise ToolError(
            "maque_mqm_cli not found. Build it first: "
            "cmake --build build-win --target maque_mqm_cli  (or set MAQUE_MQM_CLI)",
            code="missing_cli",
        )
    return max(cands, key=lambda p: p.stat().st_mtime_ns)


def find_player(explicit: str | None = None) -> Path:
    if explicit:
        p = resolve_path(explicit)
        if p.is_file():
            return p
        raise ToolError(f"maque_player not found: {p}", code="missing_player")
    env = os.environ.get("MAQUE_MCP_PLAYER") or os.environ.get("MAQUE_PLAYER")
    if env:
        p = Path(env).expanduser()
        if p.is_file():
            return p
    exe = "maque_player.exe" if os.name == "nt" else "maque_player"
    pats = [
        f"build-win/samples/player/{exe}",
        f"build/samples/player/{exe}",
        f"build/samples/player/Release/{exe}",
        f"build-win*/samples/player/{exe}",
        f"build-*/samples/player/{exe}",
        f"build-*/samples/player/Release/{exe}",
    ]
    out: list[Path] = []
    for pat in pats:
        out.extend(REPO_ROOT.glob(pat))
    out = [p for p in out if p.is_file()]
    if not out:
        raise ToolError(
            "maque_player not found. Build a player (cmake --build build-win --target maque_player) "
            "or set MAQUE_MCP_PLAYER.",
            code="missing_player",
        )
    return max(out, key=lambda p: p.stat().st_mtime_ns)


def resolve_path(value: str | os.PathLike[str], *, base: Path | None = None) -> Path:
    p = Path(os.path.expanduser(str(value)))
    if p.is_absolute():
        return p.resolve()
    # Prefer an existing path relative to cwd, then relative to the repo root.
    tries = []
    if base is not None:
        tries.append(base / p)
    tries += [Path.cwd() / p, REPO_ROOT / p]
    for t in tries:
        if t.exists():
            return t.resolve()
    return (base / p if base is not None else REPO_ROOT / p).resolve()


def resolve_output_dir(value: str | None, *, default_name: str = "preview") -> Path:
    if value:
        p = resolve_path(value)
    else:
        stamp = time.strftime("%Y%m%d-%H%M%S")
        p = REPO_ROOT / ".cache" / "mqm_mcp" / default_name / f"{stamp}-{os.getpid()}"
    p.mkdir(parents=True, exist_ok=True)
    return p


def params_to_json(params: Any) -> str:
    """Accept None, a JSON string, or a plain object; return the MQM params JSON string."""
    if params is None or params == "":
        return ""
    if isinstance(params, str):
        s = params.strip()
        if not s:
            return ""
        try:
            obj = json.loads(s)
        except json.JSONDecodeError as exc:
            raise ToolError(f"params is not valid JSON: {exc}", code="bad_params")
        if not isinstance(obj, dict):
            raise ToolError("params must be a JSON object", code="bad_params")
        return json.dumps(obj, ensure_ascii=False, separators=(",", ":"))
    if isinstance(params, dict):
        return json.dumps(params, ensure_ascii=False, separators=(",", ":"))
    raise ToolError("params must be a JSON object or JSON object string", code="bad_params")


def _after_cli_analyze(argv: list[str], timeout: float = 120.0) -> tuple[dict[str, Any], int]:
    env = os.environ.copy()
    # Keep engine diagnostics out of the JSON channel; CLI itself writes only JSON to stdout.
    env.setdefault("MAQUE_LOG", "0")
    try:
        res = subprocess.run(argv, capture_output=True, timeout=timeout, env=env)
    except FileNotFoundError as exc:
        raise ToolError(f"cannot execute analyzer: {exc}", code="missing_cli")
    except subprocess.TimeoutExpired:
        raise ToolError(f"analyzer timed out after {timeout:.0f}s", code="timeout")
    out = res.stdout.decode("utf-8", errors="replace").strip()
    err = res.stderr.decode("utf-8", errors="replace").strip()
    if not out:
        raise ToolError(
            f"analyzer produced no output (exit {res.returncode})" + (f": {err[:600]}" if err else ""),
            code="cli_failed",
        )
    # tolerate a stray line before/after the JSON document
    try:
        data = json.loads(out)
    except json.JSONDecodeError:
        data = None
        for line in reversed(out.splitlines()):
            try:
                data = json.loads(line.strip())
                break
            except json.JSONDecodeError:
                continue
        if data is None:
            raise ToolError(
                f"analyzer returned non-JSON output (exit {res.returncode}): {out[:400]}",
                code="cli_failed",
            )
    return data, res.returncode


_ANALYSIS_CACHE: dict[tuple[str, int, int, str, int], dict[str, Any]] = {}


def analyze_model(model: str, params: Any = None, *, use_cache: bool = True) -> dict[str, Any]:
    """Compile the model with the CPU CLI and return the full analysis JSON."""
    model_path = resolve_path(model)
    if not model_path.is_file():
        raise ToolError(f"model file not found: {model_path}", code="missing_model")
    params_json = params_to_json(params)
    cli = find_cli()
    st = model_path.stat()
    key = (str(model_path), st.st_mtime_ns, st.st_size, params_json, cli.stat().st_mtime_ns)
    if use_cache and key in _ANALYSIS_CACHE:
        return copy.deepcopy(_ANALYSIS_CACHE[key])
    argv = [str(cli), "analyze", str(model_path), "--json"]
    if params_json:
        argv += ["--params", params_json]
    data, rc = _after_cli_analyze(argv)
    if not isinstance(data, dict):
        raise ToolError("analyzer returned an unexpected payload", code="cli_failed")
    data["_cli"] = str(cli)
    data["_exit"] = rc
    if data.get("ok"):
        _ANALYSIS_CACHE[key] = copy.deepcopy(data)
    return data


def require_ok(analysis: dict[str, Any]) -> dict[str, Any]:
    if not analysis.get("ok"):
        err = analysis.get("error") or {}
        msg = err.get("message") or "MQM compile failed"
        formatted = err.get("formatted") or msg
        raise ToolError(formatted, code="compile_error", data=analysis)
    return analysis


def read_source(model: str) -> str:
    p = resolve_path(model)
    try:
        return p.read_text(encoding="utf-8", errors="replace")
    except OSError as exc:
        raise ToolError(f"cannot read model source {p}: {exc}", code="io")


def friendly_size(n: float) -> str:
    if n >= 1000:
        return f"{n:.0f}"
    return f"{n:.3g}"


def json_dumps(obj: Any) -> str:
    return json.dumps(obj, ensure_ascii=False, separators=(",", ":"))


def eprint(*args: Any) -> None:
    print(*args, file=sys.stderr, flush=True)
