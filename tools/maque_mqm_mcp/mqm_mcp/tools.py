"""MCP tool declarations and dispatch for maque_mqm_mcp."""
from __future__ import annotations

from typing import Any, Callable

from .analyzer import inspect_model, validate_model
from .common import ToolError
from .compare import compare_images
from .doctor import doctor
from .preview import preview_model

PARAMS_SCHEMA = {
    "oneOf": [{"type": "object"}, {"type": "string"}],
    "description": "MQM `param` 覆盖，JSON 对象或其 JSON 文本；空/省略 = 默认值。",
}
MODEL_SCHEMA = {
    "type": "string",
    "description": "`.mqm` 文件路径（绝对路径，或相对当前目录/仓库根目录）。",
}

TOOLS: list[dict[str, Any]] = [
    {
        "name": "mqm_validate",
        "description": (
            "纯 CPU 编译并检查一个 MQM v1 模型：语法/几何编译错误（文件:行:列）、部件/材质/分组/顶点/三角形统计、"
            "包围盒、低于地面的部件、缺失贴图、以及 move→rot / move→scale 变换顺序静态提示。"
            "不启动渲染器、不需要 GPU；返回结构化 JSON（ok=false 时仍会返回诊断而不是抛错）。"
            "拿到模型后优先调用它；若 warnings 里有 below_ground，再用 mqm_inspect 或 mqm_preview 定位。"
        ),
        "inputSchema": {
            "type": "object",
            "properties": {
                "model": MODEL_SCHEMA,
                "params": PARAMS_SCHEMA,
                "ground": {
                    "type": ["number", "null"], "default": 0.0,
                    "description": "检查低于地面的部件；默认 0.0（米）。传 null 关闭地面检查。",
                },
                "lint": {"type": "boolean", "default": True, "description": "是否扫描变换顺序问题。"},
            },
            "required": ["model"],
            "additionalProperties": False,
        },
    },
    {
        "name": "mqm_inspect",
        "description": (
            "查询 MQM 模型的编译产物：分组树与枢轴、材质、按 (group, material) 合并的网格桶及其包围盒/顶点/三角形数。"
            "支持按 part/group/material 精确或通配符过滤、按关键字搜索、分页。"
            "focus 关键字可先传给 mqm_preview 的 focus 参数；用它可定位某部件是否越界/过低。"
        ),
        "inputSchema": {
            "type": "object",
            "properties": {
                "model": MODEL_SCHEMA,
                "params": PARAMS_SCHEMA,
                "part": {"type": "string", "description": "部件名过滤，支持 * ? 通配符；例如 '*' 或 'wings/*'。"},
                "group": {"type": "string", "description": "分组路径或叶名过滤（包含其子分组），例如 'fins'。"},
                "material": {"type": "string", "description": "材质名过滤，支持通配符。"},
                "query": {"type": "string", "description": "在 part/group/material 中做子串搜索。"},
                "include_materials": {"type": "boolean", "default": False, "description": "返回完整材质字段，而不只是名称。"},
                "include_groups": {"type": "boolean", "default": True, "description": "是否返回分组列表。"},
                "limit": {"type": "integer", "default": 200, "minimum": 1, "maximum": 1000},
                "offset": {"type": "integer", "default": 0, "minimum": 0},
            },
            "required": ["model"],
            "additionalProperties": False,
        },
    },
    {
        "name": "mqm_preview",
        "description": (
            "编译并用 maque_player 渲染多视角预览（同一进程批量截图并合成 contact sheet，图片可直接返回）。"
            "默认视角 hero/top/side；视角名 hero、rear、top、side、front，wire: 前缀表示线框（如 wire:top）。"
            "相机按模型/选中部件包围盒自动取景：top/side/front 为正交，hero/rear 为透视。"
            "focus 可填部件名或分组路径（如 'cockpit'、'fins'、'airframe/ram'）以渲染局部特写。"
            "可用 out_dir 指定输出目录；不指定时写到 .cache/mqm_mcp/preview/...。"
            "需要有效的 maque_player 与 WebGPU；若报算子不支持，请先重建播放器（见 mqm_doctor）。"
            "返回的 content 中带图片（默认 contact sheet）；细节 JSON 含每个视角路径、聚焦范围与耗时。"
        ),
        "inputSchema": {
            "type": "object",
            "properties": {
                "model": MODEL_SCHEMA,
                "views": {
                    "type": "array", "items": {"type": "string"}, "default": ["hero", "top", "side"],
                    "description": "视角列表，如 ['hero','top','side','wire:top']；最多 9 个。wire: 前缀为线框。",
                },
                "params": PARAMS_SCHEMA,
                "focus": {
                    "type": "string",
                    "description": "可选：部件名或分组路径（如 'cockpit'、'fins'、'wings'）；相机自动聚焦其包围盒。",
                },
                "width": {"type": "integer", "default": 1280, "minimum": 160, "maximum": 3840},
                "height": {"type": "integer", "default": 800, "minimum": 120, "maximum": 2400},
                "ground": {
                    "type": "boolean", "default": False,
                    "description": "是否加地面（只在 hero/rear 透视画面显示并启用阴影；正交视角自动隐藏）。",
                },
                "contact_sheet": {"type": "boolean", "default": True, "description": "多个视角时是否合成 contact sheet。"},
                "inline": {
                    "type": "string", "enum": ["sheet", "all", "none"], "default": "sheet",
                    "description": "返回给 MCP 的图片：sheet=仅 contact sheet（或单图），all=所有视角，none=不返回图片。",
                },
                "out_dir": {"type": "string", "description": "输出目录（可选）；默认 .cache/mqm_mcp/preview/<时间>-<pid>/。"},
            },
            "required": ["model"],
            "additionalProperties": False,
        },
    },
    {
        "name": "mqm_compare",
        "description": (
            "图像比对。mode=overlay：把 image_b 的内容剪影按指定轴（auto 取较长轴）等比缩放到 image_a 的内容包围盒并居中，"
            "叠加到 image_a 上（b 品红、a 轮廓青色），输出叠加图与 bbox、缩放比、mask IoU。"
            "适合把参考三视图裁剪后的某一视图叠到模型的顶/侧视正交渲染上。可用 crop_a/crop_b 先裁剪、"
            "rotate_b 以顺时针角度旋转 b（如把侧视参考转为机头朝右）。"
            "参考拼版裁剪后若混入相邻视图，设 component='largest' 只保留图 B 的最大连通域。"
            "mode=diff：比较两张同尺寸渲染图，输出平均绝对差、变化像素比例、变化 bbox 与热力图（基线回归）。"
            "返回图片（inline=true 时）。"
        ),
        "inputSchema": {
            "type": "object",
            "properties": {
                "image_a": {"type": "string", "description": "图 A 路径（overlay 模式下作为底图与对齐基准；diff 模式下作为基线）。"},
                "image_b": {"type": "string", "description": "图 B 路径（参考图/新渲染）。"},
                "mode": {"type": "string", "enum": ["overlay", "diff"], "default": "overlay"},
                "crop_a": {"type": "array", "items": {"type": "integer"}, "minItems": 4, "maxItems": 4,
                           "description": "可选，先裁剪 A：[x0,y0,x1,y1]。"},
                "crop_b": {"type": "array", "items": {"type": "integer"}, "minItems": 4, "maxItems": 4,
                           "description": "可选，先裁剪 B：[x0,y0,x1,y1]（参考图拼版时可先裁出目标视图）。"},
                "rotate_b": {"type": "number", "default": 0, "description": "顺时针旋转 B 的角度（支持任意角度，常用 90/180/270）。"},
                "align": {"type": "string", "enum": ["auto", "x", "y", "none"], "default": "auto",
                          "description": "overlay 对齐轴：auto=按 A 较长轴等比缩放 B；x/y=指定轴；none=不缩放只居中。"},
                "opacity": {"type": "number", "default": 0.48, "minimum": 0, "maximum": 1},
                "threshold": {"type": "integer", "default": 12, "description": "overlay 前景 mask 阈值（与角点背景色的通道差）。"},
                "diff_threshold": {"type": "integer", "default": 16, "description": "diff 模式变化像素阈值。"},
                "component": {
                    "type": "string", "enum": ["all", "largest"], "default": "all",
                    "description": "overlay 模式对图 B 的前景处理：all=全部前景；largest=只保留最大连通域（参考拼版裁剪后若混入相邻视图，可用它只取主体）。",
                },
                "inline": {"type": "boolean", "default": True, "description": "是否把结果图作为 MCP image content 返回。"},
                "out_dir": {"type": "string", "description": "输出目录（可选）；默认 .cache/mqm_mcp/compare/<时间>-<pid>/。"},
            },
            "required": ["image_a", "image_b"],
            "additionalProperties": False,
        },
    },
    {
        "name": "mqm_doctor",
        "description": (
            "检查建模工具链是否可用：maque_mqm_cli 与 maque_player 路径/时间、MQM 文档与 J-20 场景、Python/Pillow 版本、git 状态；"
            "并用一个包含 loft/bevel/extrude2d/inst 的探针模型实际编译与渲染一次，验证当前播放器确实支持最新 MQM 算子。"
            "遇到“不支持 bevel/loft”或渲染失败时先调用本工具。"
        ),
        "inputSchema": {
            "type": "object",
            "properties": {
                "probe_render": {"type": "boolean", "default": True, "description": "是否执行探针渲染（需要 GPU/播放器）。"},
            },
            "additionalProperties": False,
        },
    },
]

_TOOL_MAP: dict[str, Callable[[dict[str, Any]], dict[str, Any]]] = {}


def _require_str(args: dict[str, Any], name: str) -> str:
    v = args.get(name)
    if not isinstance(v, str) or not v.strip():
        raise ToolError(f"missing required string argument: {name}", code="bad_arguments")
    return v


def _bool_arg(args: dict[str, Any], name: str, default: bool) -> bool:
    if name not in args or args[name] is None:
        return default
    v = args[name]
    if isinstance(v, bool):
        return v
    raise ToolError(f"argument '{name}' must be boolean", code="bad_arguments")


def _num_arg(args: dict[str, Any], name: str, default: float, *, minv: float | None = None,
             maxv: float | None = None) -> float:
    v = args.get(name, default)
    if isinstance(v, bool) or not isinstance(v, (int, float)):
        raise ToolError(f"argument '{name}' must be a number", code="bad_arguments")
    f = float(v)
    if minv is not None and f < minv:
        raise ToolError(f"argument '{name}' must be >= {minv}", code="bad_arguments")
    if maxv is not None and f > maxv:
        raise ToolError(f"argument '{name}' must be <= {maxv}", code="bad_arguments")
    return f


def _int_arg(args: dict[str, Any], name: str, default: int, *, minv: int | None = None,
             maxv: int | None = None) -> int:
    v = args.get(name, default)
    if isinstance(v, bool) or not isinstance(v, (int, float)) or int(v) != v:
        raise ToolError(f"argument '{name}' must be an integer", code="bad_arguments")
    i = int(v)
    if minv is not None and i < minv:
        raise ToolError(f"argument '{name}' must be >= {minv}", code="bad_arguments")
    if maxv is not None and i > maxv:
        raise ToolError(f"argument '{name}' must be <= {maxv}", code="bad_arguments")
    return i


def _handle_validate(args: dict[str, Any]) -> dict[str, Any]:
    model = _require_str(args, "model")
    ground = 0.0
    if "ground" in args:
        g = args["ground"]
        if g is None:
            ground = None  # type: ignore[assignment]
        elif isinstance(g, bool) or not isinstance(g, (int, float)):
            raise ToolError("argument 'ground' must be a number or null", code="bad_arguments")
        else:
            ground = float(g)
    return validate_model(model, args.get("params"), ground=ground, do_lint=_bool_arg(args, "lint", True))


def _handle_inspect(args: dict[str, Any]) -> dict[str, Any]:
    model = _require_str(args, "model")
    return inspect_model(
        model, args.get("params"),
        part=args.get("part"), group=args.get("group"), material=args.get("material"), query=args.get("query"),
        include_materials=_bool_arg(args, "include_materials", False),
        include_groups=_bool_arg(args, "include_groups", True),
        limit=_int_arg(args, "limit", 200, minv=1, maxv=1000),
        offset=_int_arg(args, "offset", 0, minv=0),
    )


def _handle_preview(args: dict[str, Any]) -> dict[str, Any]:
    model = _require_str(args, "model")
    views = args.get("views")
    if views is not None and not isinstance(views, list):
        raise ToolError("argument 'views' must be an array of strings", code="bad_arguments")
    inline = args.get("inline", "sheet")
    if inline not in ("sheet", "all", "none"):
        raise ToolError("argument 'inline' must be sheet|all|none", code="bad_arguments")
    return preview_model(
        model,
        views=views,
        params=args.get("params"),
        focus=args.get("focus"),
        width=_int_arg(args, "width", 1280, minv=160, maxv=3840),
        height=_int_arg(args, "height", 800, minv=120, maxv=2400),
        ground=_bool_arg(args, "ground", False),
        contact_sheet=_bool_arg(args, "contact_sheet", True),
        inline=inline,
        out_dir=args.get("out_dir"),
    )


def _handle_compare(args: dict[str, Any]) -> dict[str, Any]:
    a = _require_str(args, "image_a")
    b = _require_str(args, "image_b")
    mode = args.get("mode", "overlay")
    if mode not in ("overlay", "diff"):
        raise ToolError("argument 'mode' must be overlay or diff", code="bad_arguments")
    return compare_images(
        a, b, mode=mode,
        out_dir=args.get("out_dir"),
        crop_a=args.get("crop_a"), crop_b=args.get("crop_b"),
        rotate_b=_num_arg(args, "rotate_b", 0.0),
        align=args.get("align", "auto"),
        opacity=_num_arg(args, "opacity", 0.48, minv=0.0, maxv=1.0),
        threshold=_int_arg(args, "threshold", 12, minv=0),
        diff_threshold=_int_arg(args, "diff_threshold", 16, minv=0),
        component=args.get("component", "all"),
        inline=_bool_arg(args, "inline", True),
    )


def _handle_doctor(args: dict[str, Any]) -> dict[str, Any]:
    return doctor(probe_render=_bool_arg(args, "probe_render", True))


_TOOL_MAP.update({
    "mqm_validate": _handle_validate,
    "mqm_inspect": _handle_inspect,
    "mqm_preview": _handle_preview,
    "mqm_compare": _handle_compare,
    "mqm_doctor": _handle_doctor,
})


def tool_names() -> list[str]:
    return [t["name"] for t in TOOLS]


def call_tool(name: str, args: dict[str, Any] | None) -> tuple[dict[str, Any], list[str]]:
    """Run a tool; returns (payload_without_inline_images, image_paths)."""
    if name not in _TOOL_MAP:
        raise ToolError(f"unknown tool: {name}", code="unknown_tool")
    if args is None:
        args = {}
    if not isinstance(args, dict):
        raise ToolError("tool arguments must be an object", code="bad_arguments")
    payload = _TOOL_MAP[name](args)
    images = payload.pop("_images", []) or []
    return payload, [str(p) for p in images]
