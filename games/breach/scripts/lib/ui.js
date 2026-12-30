/* 2D UI 低层工具（NEON BREACH 专用）。
 *
 * 引擎坐标约定（实测）：
 *   - scn.Transform2D.x / y 是**左下原点、y 向上**的屏幕世界坐标，且 y=0 在屏幕底边。
 *   - scn.Sprite 的 (x,y) 是**矩形中心**；width/height 是整段尺寸；alpha 必须用 node_set_opacity。
 *   - scn.Label 的 (x,y) 是文本块左下角（y 向上）；x 是排版盒左缘，右/居中对齐要靠
 *     max_width + align=2/1，且 x 仍是盒左缘（因此右对齐要传 x = 右缘 - width）。
 * 本模块对上层暴露「左上原点、y 向下」的屏幕坐标（1280x720 设计坐标），避免每个 HUD
 * 调用点都手工翻 y。
 */
export const VIEW_W = 1280;
export const VIEW_H = 720;

export const UI_FONT = 'scenes/fonts/AlibabaPuHuiTi-3-55-Regular.ttf';

/* 创建文本。坐标 (x, y) 是屏幕左上原点。align: 'left'|'center'|'right' 时 x 是锚点，
 * center/right 需要 width（排版盒宽）。返回节点 id。 */
export function label(x, y, size, text, rgb, opts = {}) {
  const align = opts.align || 'left';
  const width = opts.width || 320;
  let tx = x;
  if (align === 'center') tx = x - width * 0.5;
  else if (align === 'right') tx = x - width;

  const id = entity_spawn();
  node_add_component(id, 'scn.Transform2D');
  node_set_number(id, 'scn.Transform2D', 'x', tx);
  node_set_number(id, 'scn.Transform2D', 'y', VIEW_H - y + 0.31 * size);
  node_add_component(id, 'scn.Label');
  node_set_number(id, 'scn.Label', 'font_size', size);
  node_set_number(id, 'scn.Label', 'r', rgb[0]);
  node_set_number(id, 'scn.Label', 'g', rgb[1]);
  node_set_number(id, 'scn.Label', 'b', rgb[2]);
  node_set_number(id, 'scn.Label', 'a', opts.alpha === undefined ? 1.0 : opts.alpha);
  node_set_string(id, 'scn.Label', 'text', text);

  const lz = opts.z === undefined ? 0 : opts.z;
  if (lz !== 0) node_set_number(id, 'scn.Label', 'z', lz);
  if (opts.bold) node_set_number(id, 'scn.Label', 'bold', 1);
  if (opts.outline) {
    node_set_number(id, 'scn.Label', 'outline_size', opts.outline);
    node_set_number(id, 'scn.Label', 'outline_r', 0.0);
    node_set_number(id, 'scn.Label', 'outline_g', 0.0);
    node_set_number(id, 'scn.Label', 'outline_b', 0.0);
    node_set_number(id, 'scn.Label', 'outline_a', opts.outlineAlpha === undefined ? 0.82 : opts.outlineAlpha);
  }
  if (opts.shadow) {
    const d = typeof opts.shadow === 'number' ? opts.shadow : 2;
    node_set_number(id, 'scn.Label', 'shadow_x', d);
    node_set_number(id, 'scn.Label', 'shadow_y', d);
    node_set_number(id, 'scn.Label', 'shadow_a', 0.75);
  }
  if (opts.wrap || align !== 'left') {
    node_set_number(id, 'scn.Label', 'max_width', width);
    if (opts.wrap) node_set_number(id, 'scn.Label', 'wrap', 1);
    if (align === 'center') node_set_number(id, 'scn.Label', 'align', 1);
    else if (align === 'right') node_set_number(id, 'scn.Label', 'align', 2);
  }
  if (opts.lineSpacing) node_set_number(id, 'scn.Label', 'line_spacing', opts.lineSpacing);
  return id;
}

export function setText(id, text) {
  if (id >= 0) node_set_string(id, 'scn.Label', 'text', text);
}
export function setLabelColor(id, rgb) {
  if (id < 0) return;
  node_set_number(id, 'scn.Label', 'r', rgb[0]);
  node_set_number(id, 'scn.Label', 'g', rgb[1]);
  node_set_number(id, 'scn.Label', 'b', rgb[2]);
}
export function setLabelAlpha(id, a) {
  if (id >= 0) node_set_number(id, 'scn.Label', 'a', a);
}
export function setLabelZ(id, z) {
  if (id >= 0) node_set_number(id, 'scn.Label', 'z', z);
}
export function setVisible(id, on) {
  if (id >= 0) node_set_active(id, on ? 1 : 0);
}

/* 实心/贴图矩形。 (cx, cy) 是屏幕左上原点的**中心**；w/h 为整段尺寸。 */
export function rect(cx, cy, w, h, rgb, opts = {}) {
  const id = entity_spawn();
  node_add_component(id, 'scn.Transform2D');
  node_set_number(id, 'scn.Transform2D', 'x', cx);
  node_set_number(id, 'scn.Transform2D', 'y', VIEW_H - cy);
  node_add_component(id, 'scn.Sprite');
  node_set_number(id, 'scn.Sprite', 'width', w);
  node_set_number(id, 'scn.Sprite', 'height', h);
  node_set_number(id, 'scn.Sprite', 'r', rgb[0]);
  node_set_number(id, 'scn.Sprite', 'g', rgb[1]);
  node_set_number(id, 'scn.Sprite', 'b', rgb[2]);
  if (opts.texture) node_set_string(id, 'scn.Sprite', 'texture', opts.texture);
  if (opts.z) node_set_z_index(id, opts.z);
  if (opts.visible === false) node_set_active(id, 0);
  node_set_opacity(id, opts.alpha === undefined ? 1.0 : opts.alpha);
  return id;
}

/* 贴图精灵：tint 乘在贴图上（RGBA 贴图自带 alpha）。 */
export function image(cx, cy, w, h, texture, tint, opts = {}) {
  return rect(cx, cy, w, h, tint || [1, 1, 1], Object.assign({}, opts, { texture }));
}

export function setRect(id, cx, cy, w, h, alpha) {
  if (id < 0) return;
  node_set_number(id, 'scn.Transform2D', 'x', cx);
  node_set_number(id, 'scn.Transform2D', 'y', VIEW_H - cy);
  node_set_number(id, 'scn.Sprite', 'width', w);
  node_set_number(id, 'scn.Sprite', 'height', h);
  if (alpha !== undefined) node_set_opacity(id, alpha);
}

export function setRectColor(id, rgb) {
  if (id < 0) return;
  node_set_number(id, 'scn.Sprite', 'r', rgb[0]);
  node_set_number(id, 'scn.Sprite', 'g', rgb[1]);
  node_set_number(id, 'scn.Sprite', 'b', rgb[2]);
}

export function setOpacity(id, a) {
  if (id >= 0) node_set_opacity(id, a);
}

export function setAngle(id, deg) {
  if (id >= 0) node_set_angle(id, deg);
}

/* 左对齐填充条：给定左缘 x0、垂直中心 yc、满宽 w，按 frac 更新。用两条 sprite 实现。 */
export function makeBar(x0, yc, w, h, rgb, opts = {}) {
  const bg = rect(x0 + w * 0.5, yc, w, h, opts.bg || [0.10, 0.15, 0.20], { alpha: opts.bgAlpha === undefined ? 0.9 : opts.bgAlpha });
  const fill = rect(x0 + w * 0.5, yc, Math.max(1, w * 0.001), Math.max(1, h - (opts.pad === undefined ? 2 : opts.pad)), rgb, { alpha: opts.alpha === undefined ? 1 : opts.alpha });
  return { bg, fill, x0, yc, w, h, rgb, pad: opts.pad === undefined ? 2 : opts.pad };
}

export function updateBar(bar, frac, rgb, alpha) {
  const f = frac < 0 ? 0 : frac > 1 ? 1 : frac;
  const w = Math.max(0.001, bar.w * f);
  const h = Math.max(1, bar.h - bar.pad);
  setRect(bar.fill, bar.x0 + w * 0.5, bar.yc, w, h, alpha === undefined ? 1 : alpha);
  if (rgb) setRectColor(bar.fill, rgb);
  node_set_active(bar.fill, f > 0.0005 ? 1 : 0);
  return bar;
}
