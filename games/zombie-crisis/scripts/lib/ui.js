/* 2D UI 工具（《僵尸危机》）。
 *
 * 引擎约定：
 *   - 所有坐标用屏幕式「左上原点、y 向下」，设计分辨率 1280×720。
 *   - scn.Sprite 的 (x,y) 是矩形中心；alpha 用 node_set_opacity / ui.Image.modulate.w。
 *   - scn.Label 的 (x,y) 是排版盒左上角（引擎坐标 y 向上）；本模块统一翻转 y。
 *   - 世界层 = scn.Sprite（layer 0，受 z_index 排序）；HUD 面板 = ui.Image（layer 1，z_index≥9000）；
 *     文字永远在 layer 1，因此 HUD 文字 z=10000+、世界文字 z=0..90、覆盖层 z=21000+。
 */

export const W = 1280;
export const H = 720;

export function clamp(v, lo, hi) {
  return v < lo ? lo : v > hi ? hi : v;
}

export function lerp(a, b, t) {
  return a + (b - a) * t;
}

export function screenPointer(x, y) {
  return { x, y: H - y };
}

export function pointInRect(px, py, x, y, w, h) {
  return px >= x && px <= x + w && py >= y && py <= y + h;
}

export function hexToRgb(hex) {
  const v = parseInt(String(hex).replace('#', ''), 16);
  return [((v >> 16) & 255) / 255, ((v >> 8) & 255) / 255, (v & 255) / 255];
}

/* ------------------------------------------------------------------ */
/* 文字                                                                */
/* ------------------------------------------------------------------ */

/** 屏幕坐标 (x,y) 为文本排版盒左上角。opts:
 *  align: 'left'|'center'|'right'（center/right 以 x 为锚点，需 width，默认 360）
 *  alpha, outline: number|{size,color,alpha}, shadow: number|{dx,dy,color,alpha}
 *  bold, wrap, width, lineSpacing, z（默认 10000）
 */
export function label(x, y, size, text, rgb, opts = {}) {
  const c = rgb || [1, 1, 1];
  const align = opts.align || 'left';
  const width = opts.width || 360;
  let tx = x;
  if (align === 'center') tx = x - width * 0.5;
  else if (align === 'right') tx = x - width;

  const id = entity_spawn();
  node_add_component(id, 'scn.Transform2D');
  node_set_number(id, 'scn.Transform2D', 'x', tx);
  node_set_number(id, 'scn.Transform2D', 'y', H - y);
  node_add_component(id, 'scn.Label');
  node_set_number(id, 'scn.Label', 'font_size', size);
  node_set_string(id, 'scn.Label', 'text', text === undefined || text === null ? '' : String(text));
  node_set_number(id, 'scn.Label', 'r', c[0]);
  node_set_number(id, 'scn.Label', 'g', c[1]);
  node_set_number(id, 'scn.Label', 'b', c[2]);
  node_set_number(id, 'scn.Label', 'a', opts.alpha === undefined ? 1.0 : opts.alpha);
  node_set_number(id, 'scn.Label', 'z', opts.z === undefined ? 10000 : opts.z);
  if (opts.bold) node_set_number(id, 'scn.Label', 'bold', 1);
  if (align !== 'left' || opts.width || opts.wrap) {
    node_set_number(id, 'scn.Label', 'max_width', width);
    if (align === 'center') node_set_number(id, 'scn.Label', 'align', 1);
    else if (align === 'right') node_set_number(id, 'scn.Label', 'align', 2);
    if (opts.wrap) node_set_number(id, 'scn.Label', 'wrap', 1);
  }
  if (opts.lineSpacing) node_set_number(id, 'scn.Label', 'line_spacing', opts.lineSpacing);
  if (opts.outline) {
    const o = typeof opts.outline === 'number'
      ? { size: opts.outline, color: [0.015, 0.025, 0.028], alpha: 0.9 }
      : opts.outline;
    const oc = o.color || [0.015, 0.025, 0.028];
    node_set_number(id, 'scn.Label', 'outline_size', o.size === undefined ? 2 : o.size);
    node_set_number(id, 'scn.Label', 'outline_r', oc[0]);
    node_set_number(id, 'scn.Label', 'outline_g', oc[1]);
    node_set_number(id, 'scn.Label', 'outline_b', oc[2]);
    node_set_number(id, 'scn.Label', 'outline_a', o.alpha === undefined ? 0.9 : o.alpha);
  }
  if (opts.shadow) {
    const s = typeof opts.shadow === 'number'
      ? { dx: opts.shadow, dy: opts.shadow, color: [0, 0, 0], alpha: 0.7 }
      : opts.shadow;
    const sc = s.color || [0, 0, 0];
    node_set_number(id, 'scn.Label', 'shadow_x', s.dx === undefined ? 2 : s.dx);
    node_set_number(id, 'scn.Label', 'shadow_y', s.dy === undefined ? 2 : s.dy);
    node_set_number(id, 'scn.Label', 'shadow_r', sc[0]);
    node_set_number(id, 'scn.Label', 'shadow_g', sc[1]);
    node_set_number(id, 'scn.Label', 'shadow_b', sc[2]);
    node_set_number(id, 'scn.Label', 'shadow_a', s.alpha === undefined ? 0.7 : s.alpha);
  }
  return id;
}

export function setLabel(id, text, rgb, alpha) {
  if (id < 0) return;
  if (text !== undefined && text !== null) node_set_string(id, 'scn.Label', 'text', String(text));
  if (rgb) {
    node_set_number(id, 'scn.Label', 'r', rgb[0]);
    node_set_number(id, 'scn.Label', 'g', rgb[1]);
    node_set_number(id, 'scn.Label', 'b', rgb[2]);
  }
  if (alpha !== undefined) node_set_number(id, 'scn.Label', 'a', alpha);
}

export function setLabelColor(id, rgb, alpha) {
  if (id < 0) return;
  node_set_number(id, 'scn.Label', 'r', rgb[0]);
  node_set_number(id, 'scn.Label', 'g', rgb[1]);
  node_set_number(id, 'scn.Label', 'b', rgb[2]);
  if (alpha !== undefined) node_set_number(id, 'scn.Label', 'a', alpha);
}

export function setLabelAlpha(id, alpha) {
  if (id >= 0) node_set_number(id, 'scn.Label', 'a', alpha);
}

export function setLabelPos(id, x, y) {
  if (id < 0) return;
  node_set_number(id, 'scn.Transform2D', 'x', x);
  node_set_number(id, 'scn.Transform2D', 'y', H - y);
}

export function setLabelZ(id, z) {
  if (id >= 0) node_set_number(id, 'scn.Label', 'z', z);
}

export function setActive(id, on) {
  if (id >= 0) node_set_active(id, on ? 1 : 0);
}

export function setNodesActive(ids, on) {
  for (let i = 0; i < ids.length; i++) setActive(ids[i], on);
}

/* ------------------------------------------------------------------ */
/* 世界层精灵（scn.Sprite，layer 0）                                    */
/* ------------------------------------------------------------------ */

/** 以屏幕中心 (x,y) 创建贴图/纯色矩形精灵。opts.z → z_index；opts.opacity。 */
export function sprite(x, y, w, h, texture, rgb, opacity, opts = {}) {
  const c = rgb || [1, 1, 1];
  const id = entity_spawn();
  node_add_component(id, 'scn.Transform2D');
  node_set_number(id, 'scn.Transform2D', 'x', x);
  node_set_number(id, 'scn.Transform2D', 'y', H - y);
  node_add_component(id, 'scn.Sprite');
  node_set_number(id, 'scn.Sprite', 'width', w);
  node_set_number(id, 'scn.Sprite', 'height', h);
  node_set_number(id, 'scn.Sprite', 'r', c[0]);
  node_set_number(id, 'scn.Sprite', 'g', c[1]);
  node_set_number(id, 'scn.Sprite', 'b', c[2]);
  if (texture) node_set_string(id, 'scn.Sprite', 'texture', texture);
  node_set_opacity(id, opacity === undefined ? 1.0 : opacity);
  if (opts.z !== undefined) node_set_z_index(id, opts.z);
  if (opts.angle) node_set_angle(id, opts.angle);
  if (opts.active === false) node_set_active(id, 0);
  return id;
}

export function setSpriteRect(id, x, y, w, h) {
  if (id < 0) return;
  node_set_number(id, 'scn.Transform2D', 'x', x);
  node_set_number(id, 'scn.Transform2D', 'y', H - y);
  if (w !== undefined) node_set_number(id, 'scn.Sprite', 'width', w);
  if (h !== undefined) node_set_number(id, 'scn.Sprite', 'height', h);
}

export function setSpritePos(id, x, y) {
  if (id < 0) return;
  node_set_number(id, 'scn.Transform2D', 'x', x);
  node_set_number(id, 'scn.Transform2D', 'y', H - y);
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
  if (id >= 0 && texture) node_set_string(id, 'scn.Sprite', 'texture', texture);
}

export function setSpriteAngle(id, deg) {
  if (id >= 0) node_set_angle(id, deg);
}

export function setSpriteZ(id, z) {
  if (id >= 0) node_set_z_index(id, z);
}

/* ------------------------------------------------------------------ */
/* HUD 图片（ui.Image，layer 1；可压在文字之上/之下）                    */
/* ------------------------------------------------------------------ */

const WHITE = 'assets/ui/white.png';

/** 以屏幕左上角 (x,y) 创建 ui.Image / 九宫格面板。opts:
 *  z（默认 9000）、margin（九宫格源像素边距）、rgb + alpha（modulate）、active。
 */
export function image(x, y, w, h, texture, opts = {}) {
  const id = entity_spawn();
  node_add_component(id, 'scn.Transform2D');
  node_set_number(id, 'scn.Transform2D', 'x', x);
  node_set_number(id, 'scn.Transform2D', 'y', H - y - h);
  node_add_component(id, 'ui.Control');
  node_set_number(id, 'ui.Control', 'offset_max.x', w);
  node_set_number(id, 'ui.Control', 'offset_max.y', h);
  node_set_number(id, 'ui.Control', 'z_index', opts.z === undefined ? 9000 : opts.z);
  node_add_component(id, 'ui.Image');
  node_set_string(id, 'ui.Image', 'texture', texture);
  if (opts.margin) {
    node_set_number(id, 'ui.Image', 'nine_patch_margin.x', opts.margin);
    node_set_number(id, 'ui.Image', 'nine_patch_margin.y', opts.margin);
    node_set_number(id, 'ui.Image', 'nine_patch_margin.z', opts.margin);
    node_set_number(id, 'ui.Image', 'nine_patch_margin.w', opts.margin);
  }
  const c = opts.rgb || [1, 1, 1];
  node_set_number(id, 'ui.Image', 'modulate.x', c[0]);
  node_set_number(id, 'ui.Image', 'modulate.y', c[1]);
  node_set_number(id, 'ui.Image', 'modulate.z', c[2]);
  node_set_number(id, 'ui.Image', 'modulate.w', opts.alpha === undefined ? 1.0 : opts.alpha);
  if (opts.active === false) node_set_active(id, 0);
  return id;
}

export function setImageRect(id, x, y, w, h) {
  if (id < 0) return;
  node_set_number(id, 'scn.Transform2D', 'x', x);
  node_set_number(id, 'scn.Transform2D', 'y', H - y - h);
  node_set_number(id, 'ui.Control', 'offset_max.x', w);
  node_set_number(id, 'ui.Control', 'offset_max.y', h);
}

export function setImageColor(id, rgb, alpha) {
  if (id < 0) return;
  if (rgb) {
    node_set_number(id, 'ui.Image', 'modulate.x', rgb[0]);
    node_set_number(id, 'ui.Image', 'modulate.y', rgb[1]);
    node_set_number(id, 'ui.Image', 'modulate.z', rgb[2]);
  }
  if (alpha !== undefined) node_set_number(id, 'ui.Image', 'modulate.w', alpha);
}

export function setImageTexture(id, texture) {
  if (id >= 0 && texture) node_set_string(id, 'ui.Image', 'texture', texture);
}

export function setImageZ(id, z) {
  if (id >= 0) node_set_number(id, 'ui.Control', 'z_index', z);
}

/** 纯色 HUD 色块（ui.Image + white.png；layer 1，可稳稳盖住世界文字）。 */
export function hudRect(x, y, w, h, rgb, alpha, z) {
  return image(x, y, w, h, WHITE, { z: z === undefined ? 9100 : z, rgb: rgb || [1, 1, 1], alpha: alpha === undefined ? 1 : alpha });
}

export function setHudRect(id, x, y, w, h, rgb, alpha) {
  setImageRect(id, x, y, w, h);
  if (rgb || alpha !== undefined) setImageColor(id, rgb, alpha);
}

/** HUD 进度条：纯色硬边底槽 + 填充（white.png + modulate）。
 * 不用 16×16 圆角贴图拉伸 → 任意宽度/高度都锐利，不会出现拉伸模糊。
 * opts: z, bg, bgAlpha, pad（内边距，默认 1）。 */
export function hudBar(x, y, w, h, rgb, opts = {}) {
  const z = opts.z === undefined ? 9110 : opts.z;
  const pad = opts.pad === undefined ? 1 : opts.pad;
  const bg = image(x, y, w, h, WHITE, { z, rgb: opts.bg || [0.035, 0.058, 0.066], alpha: opts.bgAlpha === undefined ? 0.94 : opts.bgAlpha });
  const fill = image(x + pad, y + pad, Math.max(1, w - pad * 2), Math.max(1, h - pad * 2), WHITE, {
    z: z + 1, rgb: rgb || [1, 0.7, 0.35], alpha: 1,
  });
  return { bg, fill, x, y, w, h, pad, rgb: rgb || [1, 0.7, 0.35], z };
}

export function updateHudBar(bar, frac, rgb, alpha) {
  if (!bar) return;
  const f = clamp(frac, 0, 1);
  if (f <= 0.002) {
    node_set_active(bar.fill, 0);
    return;
  }
  node_set_active(bar.fill, 1);
  const pad = bar.pad || 0;
  const innerW = Math.max(1, bar.w - pad * 2);
  const innerH = Math.max(1, bar.h - pad * 2);
  setImageRect(bar.fill, bar.x + pad, bar.y + pad, Math.max(1, innerW * f), innerH);
  if (rgb) setImageColor(bar.fill, rgb, alpha === undefined ? 1 : alpha);
  else if (alpha !== undefined) setImageColor(bar.fill, null, alpha);
}

/* ------------------------------------------------------------------ */
/* 小工具                                                              */
/* ------------------------------------------------------------------ */

export function makeButtonStyle(kind, hover) {
  if (kind === 'amber') return hover ? 'assets/ui/button_amber_hover.png' : 'assets/ui/button_amber.png';
  if (kind === 'ghost') return hover ? 'assets/ui/button_ghost_hover.png' : 'assets/ui/button_ghost.png';
  return hover ? 'assets/ui/button_dark_hover.png' : 'assets/ui/button_dark.png';
}

export function formatInt(n) {
  let s = String(Math.max(0, Math.round(n)));
  let out = '';
  while (s.length > 3) {
    out = ',' + s.slice(-3) + out;
    s = s.slice(0, -3);
  }
  return s + out;
}

export function formatClock(sec) {
  const t = Math.max(0, Math.floor(sec));
  const m = Math.floor(t / 60);
  const s = t % 60;
  return (m < 10 ? '0' : '') + m + ':' + (s < 10 ? '0' : '') + s;
}

export function formatCountdown(sec) {
  return Math.max(0, sec).toFixed(1);
}
