/* 2D UI 小工具（ESM）。引擎约定：
 * Label 的 (x,y) 是文字左上角（y 向上、文字向下排）；Sprite/矩形的 (x,y) 是中心。
 * 颜色为 sRGB 0..1。from games/billiards/scripts/lib/ui.js（同一引擎约定）。 */

function setLabelColor(id, rgb, alpha) {
  node_set_number(id, 'scn.Label', 'r', rgb[0]);
  node_set_number(id, 'scn.Label', 'g', rgb[1]);
  node_set_number(id, 'scn.Label', 'b', rgb[2]);
  node_set_number(id, 'scn.Label', 'a', alpha === undefined ? 1.0 : alpha);
}

export function label(x, y, size, text, rgb, opts) {
  opts = opts || {};
  const id = entity_spawn();
  node_add_component(id, 'scn.Transform2D');
  node_set_number(id, 'scn.Transform2D', 'x', x);
  node_set_number(id, 'scn.Transform2D', 'y', y);
  node_add_component(id, 'scn.Label');
  node_set_number(id, 'scn.Label', 'font_size', size);
  node_set_string(id, 'scn.Label', 'text', text);
  if (opts.maxWidth) {
    node_set_number(id, 'scn.Label', 'max_width', opts.maxWidth);
    node_set_number(id, 'scn.Label', 'align', opts.align === undefined ? 1 : opts.align);
  } else if (opts.align !== undefined) {
    node_set_number(id, 'scn.Label', 'align', opts.align);
  }
  if (opts.wrap) node_set_number(id, 'scn.Label', 'wrap', opts.wrap);
  if (opts.lineSpacing) node_set_number(id, 'scn.Label', 'line_spacing', opts.lineSpacing);
  if (opts.outline) {
    node_set_number(id, 'scn.Label', 'outline_size', opts.outline);
    const oc = opts.outlineColor || [0.02, 0.04, 0.05];
    node_set_number(id, 'scn.Label', 'outline_r', oc[0]);
    node_set_number(id, 'scn.Label', 'outline_g', oc[1]);
    node_set_number(id, 'scn.Label', 'outline_b', oc[2]);
    node_set_number(id, 'scn.Label', 'outline_a', 1.0);
  }
  if (opts.shadow) {
    const sc = opts.shadowColor || [0.0, 0.0, 0.0];
    node_set_number(id, 'scn.Label', 'shadow_x', opts.shadow);
    node_set_number(id, 'scn.Label', 'shadow_y', opts.shadow);
    node_set_number(id, 'scn.Label', 'shadow_r', sc[0]);
    node_set_number(id, 'scn.Label', 'shadow_g', sc[1]);
    node_set_number(id, 'scn.Label', 'shadow_b', sc[2]);
    node_set_number(id, 'scn.Label', 'shadow_a', opts.shadowAlpha === undefined ? 0.55 : opts.shadowAlpha);
  }
  node_set_number(id, 'scn.Label', 'z', opts.z === undefined ? 0 : opts.z);
  setLabelColor(id, rgb, opts.alpha);
  return id;
}

/** 居中标签：cx 为文字中心；boxW 为排版盒宽。 */
export function labelCentered(cx, y, size, text, rgb, boxW, opts) {
  opts = opts || {};
  const w = boxW || 1100;
  const o = Object.assign({}, opts, { maxWidth: w, align: 1 });
  return label(cx - w / 2, y, size, text, rgb, o);
}

/** 右对齐标签：rightX 为文字右边界。 */
export function labelRight(rightX, y, size, text, rgb, boxW, opts) {
  opts = opts || {};
  const w = boxW || 500;
  const o = Object.assign({}, opts, { maxWidth: w, align: 2 });
  return label(rightX - w, y, size, text, rgb, o);
}

export function setLabelText(id, text) {
  if (id >= 0) node_set_string(id, 'scn.Label', 'text', text);
}
export function setLabelColorAlpha(id, rgb, alpha) {
  if (id < 0) return;
  setLabelColor(id, rgb, alpha);
}
export function setLabelAlpha(id, alpha) {
  if (id >= 0) node_set_number(id, 'scn.Label', 'a', alpha);
}
export function setNodeActive(id, on) {
  if (id >= 0) node_set_active(id, on ? 1 : 0);
}
export function setNodesActive(ids, on) {
  for (const id of ids) if (id >= 0) node_set_active(id, on ? 1 : 0);
}
export function setLabelPos(id, x, y) {
  if (id < 0) return;
  node_set_number(id, 'scn.Transform2D', 'x', x);
  node_set_number(id, 'scn.Transform2D', 'y', y);
}

/** 贴图/纯色矩形精灵：x,y 为中心，w,h 为尺寸。texture 为空 = 纯色块。 */
export function sprite(x, y, w, h, texture, rgb, opacity, zIndex) {
  const id = entity_spawn();
  node_add_component(id, 'scn.Transform2D');
  node_set_number(id, 'scn.Transform2D', 'x', x);
  node_set_number(id, 'scn.Transform2D', 'y', y);
  node_set_number(id, 'scn.Transform2D', 'z_index', zIndex === undefined ? 0 : zIndex);
  node_add_component(id, 'scn.Sprite');
  node_set_number(id, 'scn.Sprite', 'width', w);
  node_set_number(id, 'scn.Sprite', 'height', h);
  const c = rgb || [1, 1, 1];
  node_set_number(id, 'scn.Sprite', 'r', c[0]);
  node_set_number(id, 'scn.Sprite', 'g', c[1]);
  node_set_number(id, 'scn.Sprite', 'b', c[2]);
  if (texture) node_set_string(id, 'scn.Sprite', 'texture', texture);
  node_set_opacity(id, opacity === undefined ? 1.0 : opacity);
  return id;
}

export function setSpriteRect(id, x, y, w, h) {
  if (id < 0) return;
  node_set_number(id, 'scn.Transform2D', 'x', x);
  node_set_number(id, 'scn.Transform2D', 'y', y);
  if (w !== undefined) node_set_number(id, 'scn.Sprite', 'width', w);
  if (h !== undefined) node_set_number(id, 'scn.Sprite', 'height', h);
}
export function setSpriteColor(id, rgb, opacity) {
  if (id < 0) return;
  node_set_number(id, 'scn.Sprite', 'r', rgb[0]);
  node_set_number(id, 'scn.Sprite', 'g', rgb[1]);
  node_set_number(id, 'scn.Sprite', 'b', rgb[2]);
  if (opacity !== undefined) node_set_opacity(id, opacity);
}
export function setSpriteOpacity(id, opacity) {
  if (id >= 0) node_set_opacity(id, opacity);
}
export function setSpriteTexture(id, texture) {
  if (id >= 0) node_set_string(id, 'scn.Sprite', 'texture', texture);
}

export function pointInRect(px, py, cx, cy, w, h) {
  return Math.abs(px - cx) <= w * 0.5 && Math.abs(py - cy) <= h * 0.5;
}

/** 圆形色块（scn.Sprite 不设宽高 → 按 radius 画圆）。 */
export function dot(x, y, radius, rgb, opacity) {
  const id = entity_spawn();
  node_add_component(id, 'scn.Transform2D');
  node_set_number(id, 'scn.Transform2D', 'x', x);
  node_set_number(id, 'scn.Transform2D', 'y', y);
  node_set_number(id, 'scn.Transform2D', 'z_index', 0);
  node_add_component(id, 'scn.Sprite');
  node_set_number(id, 'scn.Sprite', 'radius', radius);
  const c = rgb || [1, 1, 1];
  node_set_number(id, 'scn.Sprite', 'r', c[0]);
  node_set_number(id, 'scn.Sprite', 'g', c[1]);
  node_set_number(id, 'scn.Sprite', 'b', c[2]);
  node_set_opacity(id, opacity === undefined ? 1.0 : opacity);
  return id;
}
export function setDot(id, x, y, radius, rgb, opacity) {
  if (id < 0) return;
  node_set_number(id, 'scn.Transform2D', 'x', x);
  node_set_number(id, 'scn.Transform2D', 'y', y);
  if (radius !== undefined) node_set_number(id, 'scn.Sprite', 'radius', radius);
  if (rgb) {
    node_set_number(id, 'scn.Sprite', 'r', rgb[0]);
    node_set_number(id, 'scn.Sprite', 'g', rgb[1]);
    node_set_number(id, 'scn.Sprite', 'b', rgb[2]);
  }
  if (opacity !== undefined) node_set_opacity(id, opacity);
}

export function hexToRgb(hex) {
  const v = parseInt(hex.replace('#', ''), 16);
  return [((v >> 16) & 255) / 255, ((v >> 8) & 255) / 255, (v & 255) / 255];
}
