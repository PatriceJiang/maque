"""Image comparison helpers: reference overlay (silhouette alignment) and render diff."""
from __future__ import annotations

import time
from pathlib import Path
from typing import Any

import numpy as np
from PIL import Image, ImageDraw

from .common import ToolError, resolve_output_dir, resolve_path

TINT_B = (236, 64, 168)  # magenta for the second image / reference


def _load(path: str, crop: list[int] | None = None) -> Image.Image:
    p = resolve_path(path)
    if not p.is_file():
        raise ToolError(f"image not found: {p}", code="missing_image")
    try:
        im = Image.open(p).convert("RGB")
    except OSError as exc:
        raise ToolError(f"cannot read image {p}: {exc}", code="bad_image")
    if crop is not None:
        if not isinstance(crop, (list, tuple)) or len(crop) != 4:
            raise ToolError("crop must be [x0, y0, x1, y1]", code="bad_crop")
        x0, y0, x1, y1 = [int(v) for v in crop]
        if x1 <= x0 or y1 <= y0:
            raise ToolError("crop must satisfy x1>x0 and y1>y0", code="bad_crop")
        im = im.crop((x0, y0, min(x1, im.width), min(y1, im.height)))
    if im.width < 2 or im.height < 2:
        raise ToolError("image is empty after crop", code="bad_image")
    return im


def _mask(im: Image.Image, threshold: int) -> tuple[np.ndarray, tuple[int, int, int, int]]:
    arr = np.asarray(im).astype(np.int16)
    # use the median of the four corners as the background color; robust to rounded corners
    corners = np.array([arr[0, 0], arr[0, -1], arr[-1, 0], arr[-1, -1]], dtype=np.int16)
    bg = np.median(corners, axis=0)
    m = np.abs(arr - bg).max(axis=2) > threshold
    ys, xs = np.where(m)
    if len(xs) == 0:
        raise ToolError("image appears to be empty (no content above threshold)", code="empty_image")
    bbox = (int(xs.min()), int(ys.min()), int(xs.max()) + 1, int(ys.max()) + 1)
    return m, bbox


def _largest_component(mask: np.ndarray) -> np.ndarray:
    """Keep only the largest 8-connected foreground component (pure numpy/python)."""
    h, w = mask.shape
    visited = np.zeros_like(mask, dtype=bool)
    best: list[tuple[int, int]] = []
    ys, xs = np.where(mask)
    for y0, x0 in zip(ys.tolist(), xs.tolist()):
        if visited[y0, x0]:
            continue
        stack = [(y0, x0)]
        visited[y0, x0] = True
        comp: list[tuple[int, int]] = []
        while stack:
            y, x = stack.pop()
            comp.append((y, x))
            for dy in (-1, 0, 1):
                yy = y + dy
                if yy < 0 or yy >= h:
                    continue
                for dx in (-1, 0, 1):
                    if dx == 0 and dy == 0:
                        continue
                    xx = x + dx
                    if 0 <= xx < w and mask[yy, xx] and not visited[yy, xx]:
                        visited[yy, xx] = True
                        stack.append((yy, xx))
        if len(comp) > len(best):
            best = comp
    out = np.zeros_like(mask, dtype=bool)
    if best:
        by = np.fromiter((p[0] for p in best), dtype=np.int32, count=len(best))
        bx = np.fromiter((p[1] for p in best), dtype=np.int32, count=len(best))
        out[by, bx] = True
    return out


def _bbox_str(b) -> list[int]:
    return [int(v) for v in b]


def compare_images(image_a: str, image_b: str, *, mode: str = "overlay",
                   out_dir: str | None = None, crop_a: list[int] | None = None,
                   crop_b: list[int] | None = None, rotate_b: float = 0.0,
                   align: str = "auto", opacity: float = 0.48, threshold: int = 12,
                   diff_threshold: int = 16, component: str = "all",
                   inline: bool = True) -> dict[str, Any]:
    if mode not in ("overlay", "diff"):
        raise ToolError("mode must be 'overlay' or 'diff'", code="bad_mode")
    if align not in ("auto", "x", "y", "none"):
        raise ToolError("align must be auto|x|y|none", code="bad_align")
    if component not in ("all", "largest"):
        raise ToolError("component must be 'all' or 'largest'", code="bad_component")
    if not (0.0 <= float(opacity) <= 1.0):
        raise ToolError("opacity must be in 0..1", code="bad_opacity")
    threshold = max(0, int(threshold))
    diff_threshold = max(0, int(diff_threshold))

    a = _load(image_a, crop_a)
    b = _load(image_b, crop_b)
    if abs(float(rotate_b)) > 1e-6:
        # PIL's positive angle is counter-clockwise; document rotate_b as clockwise degrees.
        b = b.rotate(-float(rotate_b), expand=True, resample=Image.Resampling.BICUBIC)

    out_path = resolve_output_dir(out_dir, default_name="compare")
    t0 = time.time()
    result: dict[str, Any] = {
        "ok": True,
        "mode": mode,
        "image_a": {"path": str(resolve_path(image_a)), "width": a.width, "height": a.height},
        "image_b": {"path": str(resolve_path(image_b)), "width": b.width, "height": b.height},
        "out_dir": str(out_path),
    }
    images: list[str] = []

    if mode == "diff":
        if (a.width, a.height) != (b.width, b.height):
            b = b.resize((a.width, a.height), Image.Resampling.LANCZOS)
        aa = np.asarray(a).astype(np.float32)
        bb = np.asarray(b).astype(np.float32)
        absdiff = np.abs(aa - bb)
        changed = absdiff.max(axis=2) > diff_threshold
        mean_abs = float(absdiff.mean())
        frac = float(changed.mean())
        ys, xs = np.where(changed)
        bbox = [int(xs.min()), int(ys.min()), int(xs.max()) + 1, int(ys.max()) + 1] if len(xs) else None
        # heat map: dim reference A, tint changed pixels orange
        out = (aa * 0.35).astype(np.float32)
        if changed.any():
            out[changed] = out[changed] * 0.25 + np.array([255.0, 112.0, 40.0], dtype=np.float32) * 0.75
        out_im = Image.fromarray(np.clip(out, 0, 255).astype("uint8"), "RGB")
        diff_path = out_path / "diff_heatmap.png"
        out_im.save(diff_path, optimize=True)
        result.update({
            "mean_abs_diff": round(mean_abs, 4),
            "changed_fraction": round(frac, 6),
            "changed_pixels": int(changed.sum()),
            "total_pixels": int(changed.size),
            "changed_bbox": bbox,
            "diff_threshold": diff_threshold,
            "output": str(diff_path),
            "seconds": round(time.time() - t0, 3),
        })
        images = [str(diff_path)] if inline else []
        result["_images"] = images
        return result

    # ---- overlay ----
    ma, ba = _mask(a, threshold)
    mb, bb = _mask(b, threshold)
    if component == "largest":
        # intended for reference sheets: drop neighbouring views that intrude into the crop
        mb = _largest_component(mb)
        ys, xs = np.where(mb)
        if len(xs) == 0:
            raise ToolError("image B has no connected foreground", code="empty_image")
        bb = (int(xs.min()), int(ys.min()), int(xs.max()) + 1, int(ys.max()) + 1)
    ax0, ay0, ax1, ay1 = ba
    bx0, by0, bx1, by1 = bb
    aw, ah = ax1 - ax0, ay1 - ay0
    bw, bh = bx1 - bx0, by1 - by0

    if align == "auto":
        axis = "x" if aw >= ah else "y"
    elif align == "none":
        axis = "none"
    else:
        axis = align

    if axis == "x":
        scale = aw / float(bw)
    elif axis == "y":
        scale = ah / float(bh)
    else:
        scale = 1.0

    tw = max(1, int(round(bw * scale)))
    th = max(1, int(round(bh * scale)))
    bc = mb[by0:by1, bx0:bx1].astype(np.uint8) * 255
    bm = Image.fromarray(bc, "L").resize((tw, th), Image.Resampling.NEAREST)
    bmask_resized = np.asarray(bm) > 0

    # center the scaled B content on A's content center
    cx = (ax0 + ax1) / 2.0
    cy = (ay0 + ay1) / 2.0
    px = int(round(cx - tw / 2.0))
    py = int(round(cy - th / 2.0))

    h, w = ma.shape
    placed = np.zeros((h, w), dtype=bool)
    x_start, y_start = max(0, px), max(0, py)
    x_end, y_end = min(w, px + tw), min(h, py + th)
    if x_end > x_start and y_end > y_start:
        placed[y_start:y_end, x_start:x_end] = bmask_resized[
            y_start - py: y_end - py, x_start - px: x_end - px
        ]

    inter = int(np.count_nonzero(ma & placed))
    union = int(np.count_nonzero(ma | placed))
    iou = inter / union if union else 0.0
    area_a = int(ma.sum())
    area_b = int(placed.sum())

    # crop display to A bbox + 8% padding
    pad = int(max(aw, ah) * 0.08) + 6
    cx0 = max(0, ax0 - pad)
    cy0 = max(0, ay0 - pad)
    cx1 = min(w, ax1 + pad)
    cy1 = min(h, ay1 + pad)

    canvas = np.asarray(a).astype(np.float32).copy()
    overlay = canvas.copy()
    overlay[placed] = overlay[placed] * (1.0 - float(opacity)) + np.array(TINT_B, dtype=np.float32) * float(opacity)
    out_im = Image.fromarray(np.clip(overlay, 0, 255).astype("uint8"), "RGB")
    draw = ImageDraw.Draw(out_im)
    # cyan A bounds, magenta B (scaled/centered) bounds
    draw.rectangle([ax0, ay0, ax1 - 1, ay1 - 1], outline=(65, 205, 245), width=2)
    if tw > 1 and th > 1:
        draw.rectangle([px, py, px + tw - 1, py + th - 1], outline=TINT_B, width=2)
    out_im = out_im.crop((cx0, cy0, cx1, cy1))
    overlay_path = out_path / "overlay.png"
    out_im.save(overlay_path, optimize=True)

    result.update({
        "align": axis,
        "scale_b_to_a": round(scale, 5),
        "bbox_a": _bbox_str(ba),
        "bbox_b": _bbox_str(bb),
        "placed_b_bbox": [px, py, px + tw, py + th],
        "a_extent": [aw, ah],
        "b_extent": [bw, bh],
        "mask_iou": round(float(iou), 4),
        "overlap_pixels": inter,
        "area_a": area_a,
        "area_b": area_b,
        "opacity": float(opacity),
        "threshold": threshold,
        "rotate_b": float(rotate_b),
        "component": component,
        "output": str(overlay_path),
        "seconds": round(time.time() - t0, 3),
        "note": "overlay aligns B's content bbox to A along the chosen axis (uniform scale) and centers it; "
                "mask_iou is silhouette overlap after alignment, not a pixel-perfect semantic score.",
    })
    images = [str(overlay_path)] if inline else []
    result["_images"] = images
    return result
