/* 池化 2D 特效覆盖层（绘制在 3D 场景之上）：
 * 弹道、枪口焰、粒子、辉光、漂浮文字；地面贴花是 3D 地面网格（参与深度测试，会被角色遮挡）。
 * 所有特效以玩法世界坐标（旧 px）保存，每帧通过 setProjector 提供的正交投影映射到屏幕；
 * 粒子在屏幕空间短程模拟，贴合 3D 角色与镜头。
 */
import {
  sprite, setSpriteRect, setSpriteColor, setSpriteTexture, setSpriteOpacity,
  setSpriteAngle, setSpriteZ, setActive, label, setLabel, setLabelPos, setLabelAlpha,
  clamp,
} from './ui.js';
import { screenAngleDeg, mulberry32 } from './mathx.js';
import { createMeshEntity, PX_PER_M } from './render3d.js';

/* 地面贴花：3D 平面网格（1m = 100px）。略微抬离地面避免 z-fighting；
 * 默认寿命 12s，按寿命最后一段淡出，避免爆炸焦痕长期留在地面。 */
const DECAL_POOL = 96;
const DECAL_LIFT = 0.018;
const DECAL_DEFAULT_LIFE = 12;

export function createFx() {
  const fx = {
    built: false, tracers: [], particles: [], glows: [], flashes: [], floats: [], decals: [], streaks: [], heads: [],
    rng: mulberry32(0x51ed270b), floatCursor: 0, streakCount: 0, headCount: 0,
    projector: (wx, wy, h) => ({ x: wx, y: wy }),
  };
  const n = fx;
  const proj = (wx, wy, h) => n.projector(wx, wy, h || 0);

  n.setProjector = function setProjector(fn) { n.projector = fn; };

  function makeDecalEntity() {
    const id = createMeshEntity('', { cast: 0, receive: false, base: [1, 1, 1], metallic: 0, roughness: 1 });
    node_set_number(id, 'render.MeshRenderer', 'geometry', 2);        // Plane（XY，法线 +Z）
    node_set_number(id, 'render.MeshRenderer', 'geometry_size.x', 1);
    node_set_number(id, 'render.MeshRenderer', 'geometry_size.y', 1);
    node_set_number(id, 'render.MeshRenderer', 'geometry_size.z', 1);
    node_set_number(id, 'render.MeshRenderer', 'geometry_segments.x', 1);
    node_set_number(id, 'render.MeshRenderer', 'geometry_segments.y', 1);
    node_set_number(id, 'asset.PbrMaterial', 'shading_model', 2);     // Basic：无光照
    node_set_number(id, 'asset.PbrMaterial', 'alpha_mode', 2);        // Blend：透明贴花
    setActive(id, 0);
    return id;
  }

  n.build = function build() {
    if (n.built) return;
    n.built = true;
    for (let i = 0; i < 36; i++) {
      const id = sprite(0, 0, 12, 4, 'assets/fx/particle.png', [1, 0.9, 0.65], 1, { z: 6500, active: false });
      n.tracers.push({ id, t: 0, dur: 0.085, active: false, w: 4, wx0: 0, wy0: 0, wx1: 0, wy1: 0, h: 0.95 });
    }
    for (let i = 0; i < 16; i++) {
      const id = sprite(0, 0, 48, 32, 'assets/fx/muzzle_flash.png', [1, 0.9, 0.65], 1, { z: 6700, active: false });
      n.flashes.push({ id, t: 0, dur: 0.07, active: false, size: 64, h: 1.02 });
    }
    for (let i = 0; i < 40; i++) {
      const id = sprite(0, 0, 64, 64, 'assets/fx/glow_amber.png', [1, 1, 1], 1, { z: 6400, active: false });
      n.glows.push({ id, t: 0, dur: 0.3, active: false, wx: 0, wy: 0, h: 0.5, size0: 32, size1: 64, rgb: [1, 1, 1], alpha0: 1, texture: 'assets/fx/glow_amber.png' });
    }
    for (let i = 0; i < 320; i++) {
      const id = sprite(0, 0, 8, 8, 'assets/fx/particle.png', [1, 1, 1], 1, { z: 6600, active: false });
      n.particles.push({ id, active: false, x: 0, y: 0, vx: 0, vy: 0, t: 0, dur: 1, size: 8, rgb: [1, 1, 1], texture: 'assets/fx/particle.png', curTex: 'assets/fx/particle.png', gravity: 0, drag: 0, alpha: 1, rot: 0, rotSpeed: 0 });
    }
    for (let i = 0; i < 48; i++) {
      const id = label(0, 0, 18, '', [1, 0.95, 0.8], { align: 'center', width: 220, z: 86, shadow: 1 });
      setActive(id, 0);
      n.floats.push({ id, t: 0, dur: 0.7, active: false, size: 18, rise: 36 });
    }
    for (let i = 0; i < DECAL_POOL; i++) {
      const id = makeDecalEntity();
      n.decals.push({ id, active: false, wx: 0, wy: 0, w: 64, h: 48, angle: 0, opacity: 1, age: 0, life: 0, fade: 0 });
    }
    for (let i = 0; i < 144; i++) {
      const id = sprite(0, 0, 8, 4, 'assets/fx/particle.png', [1, 1, 1], 1, { z: 6530, active: false });
      n.streaks.push({ id, on: false });
    }
    for (let i = 0; i < 144; i++) {
      const id = sprite(0, 0, 16, 16, 'assets/fx/glow_white.png', [1, 1, 1], 1, { z: 6540, active: false });
      n.heads.push({ id, on: false });
    }
  };

  /* ---- 逐帧重建的弹道拖尾（子弹/火箭/火球每帧调用；由 begin/end 归零） ---- */
  n.beginStreaks = function beginStreaks() { n.streakCount = 0; n.headCount = 0; };

  n.streak = function streak(wx0, wy0, wx1, wy1, rgb, width, alpha, opts = {}) {
    const h = opts.h === undefined ? 0.95 : opts.h;
    const a = proj(wx0, wy0, h), b = proj(wx1, wy1, h);
    const dx = b.x - a.x, dy = b.y - a.y;
    const dist = Math.hypot(dx, dy);
    if (dist < 0.6 || n.streakCount >= n.streaks.length) return;
    const s = n.streaks[n.streakCount++];
    s.on = true;
    setActive(s.id, 1);
    setSpriteTexture(s.id, 'assets/fx/particle.png');
    setSpriteColor(s.id, rgb || [1, 0.9, 0.6], alpha === undefined ? 1 : alpha);
    setSpriteRect(s.id, (a.x + b.x) * 0.5, (a.y + b.y) * 0.5, dist, width || 6);
    setSpriteAngle(s.id, screenAngleDeg(dx, dy));
    setSpriteZ(s.id, opts.z === undefined ? 6530 : opts.z);
  };

  n.endStreaks = function endStreaks() {
    for (let i = n.streakCount; i < n.streaks.length; i++) {
      const s = n.streaks[i];
      if (s.on) { s.on = false; setActive(s.id, 0); }
    }
    for (let i = n.headCount; i < n.heads.length; i++) {
      const s = n.heads[i];
      if (s.on) { s.on = false; setActive(s.id, 0); }
    }
  };

  /** 子弹/弹体头部辉光（逐帧重建池；投影到世界坐标 + 高度）。 */
  n.head = function head(wx, wy, rgb, size, alpha, texture, opts = {}) {
    if (n.headCount >= n.heads.length) return;
    const s = n.heads[n.headCount++];
    s.on = true;
    const p = proj(wx, wy, opts.h === undefined ? 0.95 : opts.h);
    setActive(s.id, 1);
    setSpriteTexture(s.id, texture || 'assets/fx/glow_white.png');
    setSpriteColor(s.id, rgb || [1, 1, 1], alpha === undefined ? 1 : alpha);
    setSpriteRect(s.id, p.x, p.y, size, size);
    setSpriteZ(s.id, opts.z === undefined ? 6540 : opts.z);
  };

  n.clearStreaks = function clearStreaks() {
    for (let i = 0; i < n.streaks.length; i++) {
      const s = n.streaks[i];
      if (s.on) { s.on = false; setActive(s.id, 0); }
    }
    for (let i = 0; i < n.heads.length; i++) {
      const s = n.heads[i];
      if (s.on) { s.on = false; setActive(s.id, 0); }
    }
    n.streakCount = 0;
    n.headCount = 0;
  };

  /** 弹道：世界坐标起止 + 高度（m）。宽度 screen px（更大更清晰）。 */
  n.tracer = function tracer(wx0, wy0, wx1, wy1, rgb, width, life, h) {
    if (Math.hypot(wx1 - wx0, wy1 - wy0) < 2) return;
    let slot = null;
    for (const t of n.tracers) if (!t.active) { slot = t; break; }
    if (!slot) slot = n.tracers[0];
    slot.active = true; slot.t = 0; slot.dur = life || 0.085; slot.w = width || 4;
    slot.wx0 = wx0; slot.wy0 = wy0; slot.wx1 = wx1; slot.wy1 = wy1; slot.h = h === undefined ? 0.95 : h;
    setActive(slot.id, 1);
    setSpriteTexture(slot.id, 'assets/fx/particle.png');
    setSpriteColor(slot.id, rgb || [1, 0.9, 0.68], 1);
    setSpriteZ(slot.id, 6500);
    n._drawTracer(slot);
  };

  n._drawTracer = function (t) {
    const a = proj(t.wx0, t.wy0, t.h);
    const b = proj(t.wx1, t.wy1, t.h);
    const dx = b.x - a.x, dy = b.y - a.y;
    const dist = Math.hypot(dx, dy);
    if (dist < 1) { setSpriteOpacity(t.id, 0); return; }
    setSpriteRect(t.id, (a.x + b.x) * 0.5, (a.y + b.y) * 0.5, dist, t.w);
    setSpriteAngle(t.id, screenAngleDeg(dx, dy));
  };

  /** 枪口焰：世界坐标 (wx,wy) + 高度（m）+ 屏幕角度。 */
  n.flash = function flash(wx, wy, angleDeg, scale, rgb, life, h) {
    let slot = null;
    for (const f of n.flashes) if (!f.active) { slot = f; break; }
    if (!slot) slot = n.flashes[0];
    slot.active = true; slot.t = 0; slot.dur = life || 0.07; slot.h = h === undefined ? 1.02 : h;
    const p = proj(wx, wy, slot.h);
    setActive(slot.id, 1);
    setSpriteRect(slot.id, p.x, p.y, 64 * scale, 42 * scale);
    setSpriteAngle(slot.id, angleDeg);
    setSpriteColor(slot.id, rgb || [1, 0.88, 0.62], 1);
    setSpriteZ(slot.id, 6700);
  };

  /** 辉光/冲击环：世界坐标 + 高度；size 为屏幕像素（1m≈100px）。 */
  n.glow = function glow(wx, wy, size0, size1, texture, rgb, alpha0, dur, z, h) {
    let slot = null;
    for (const g of n.glows) if (!g.active) { slot = g; break; }
    if (!slot) slot = n.glows[0];
    slot.active = true; slot.t = 0; slot.dur = dur || 0.3; slot.size0 = size0; slot.size1 = size1;
    slot.rgb = rgb || [1, 1, 1]; slot.alpha0 = alpha0 === undefined ? 1 : alpha0;
    slot.texture = texture || 'assets/fx/glow_amber.png';
    slot.h = h === undefined ? 0.35 : h;
    slot.wx = wx; slot.wy = wy;
    setActive(slot.id, 1);
    setSpriteTexture(slot.id, slot.texture);
    setSpriteColor(slot.id, slot.rgb, slot.alpha0);
    setSpriteZ(slot.id, z === undefined ? 6400 : z);
    n._drawGlow(slot);
  };

  n._drawGlow = function (g) {
    const p = proj(g.wx, g.wy, g.h);
    setSpriteRect(g.id, p.x, p.y, g.size0, g.size0);
  };

  /** 屏幕空间粒子（由 burst 从世界坐标投影后生成）。 */
  n.particle = function particle(x, y, vx, vy, life, size, rgb, opts = {}) {
    let slot = null;
    for (const p of n.particles) if (!p.active) { slot = p; break; }
    if (!slot) slot = n.particles[0];
    slot.active = true; slot.t = 0; slot.dur = life; slot.size = size;
    slot.x = x; slot.y = y; slot.vx = vx; slot.vy = vy;
    slot.rgb = rgb || [1, 1, 1];
    slot.texture = opts.texture || 'assets/fx/particle.png';
    slot.gravity = opts.gravity || 0; slot.drag = opts.drag === undefined ? 2.2 : opts.drag;
    slot.alpha = opts.alpha === undefined ? 1 : opts.alpha;
    slot.rot = opts.rot || 0; slot.rotSpeed = opts.rotSpeed || 0;
    setActive(slot.id, 1);
    if (slot.curTex !== slot.texture) { slot.curTex = slot.texture; setSpriteTexture(slot.id, slot.texture); }
    // 粒子坐标为屏幕坐标；ui.sprite 的 y 用屏幕向下，直接 setSpriteRect。
    setSpriteRect(slot.id, x, y, size, size);
    setSpriteColor(slot.id, slot.rgb, slot.alpha);
    setSpriteAngle(slot.id, slot.rot * 180 / Math.PI);
    setSpriteZ(slot.id, opts.z === undefined ? 6600 : opts.z);
    return slot;
  };

  /** 世界坐标喷发粒子（opts.h 指定高度，默认 0.9m）。 */
  n.burst = function burst(wx, wy, opts = {}) {
    const o = proj(wx, wy, opts.h === undefined ? 0.9 : opts.h);
    const count = opts.count || 8;
    const speed = opts.speed || 160;
    const life = opts.life || 0.45;
    const size = opts.size || 6;
    const spread = opts.spread === undefined ? Math.PI * 2 : opts.spread;
    const base = opts.angle === undefined ? 0 : opts.angle;
    const rgb = opts.rgb || [1, 0.85, 0.55];
    for (let i = 0; i < count; i++) {
      const a = base + (n.rng() * 2 - 1) * spread * 0.5;
      const sp = speed * (0.35 + n.rng() * 0.8);
      n.particle(
        o.x + (n.rng() * 2 - 1) * (opts.jitter || 4),
        o.y + (n.rng() * 2 - 1) * (opts.jitter || 4),
        Math.cos(a) * sp, Math.sin(a) * sp * 0.82,
        life * (0.6 + n.rng() * 0.8),
        size * (0.65 + n.rng() * 0.8),
        rgb,
        { texture: opts.texture || 'assets/fx/particle.png', gravity: opts.gravity || 0, drag: opts.drag === undefined ? 2.4 : opts.drag, alpha: opts.alpha === undefined ? 1 : opts.alpha, rot: n.rng() * 6.28, rotSpeed: (n.rng() * 2 - 1) * 5, z: opts.z },
      );
    }
  };

  /** 爆炸：世界坐标 (wx,wy)，半径（旧 px）。 */
  n.explosion = function explosion(wx, wy, radius, opts = {}) {
    const warm = opts.rgb || [1.0, 0.62, 0.3];
    // 多层爆闪 + 冲击波 + 火焰碎屑 + 烟尘 + 残骸
    n.glow(wx, wy, radius * 0.8, radius * 4.0, 'assets/fx/glow_amber.png', [1.0, 0.72, 0.36], 0.95, 0.42, 6450, 0.3);
    n.glow(wx, wy, radius * 0.35, radius * 1.9, 'assets/fx/glow_white.png', [1.0, 0.95, 0.8], 1.0, 0.16, 6462, 0.4);
    n.glow(wx, wy, radius * 0.9, radius * 2.9, 'assets/fx/ring.png', [1.0, 0.88, 0.66], 0.92, 0.36, 6474, 0.16);
    n.glow(wx, wy, radius * 1.4, radius * 4.6, 'assets/fx/ring.png', [1.0, 0.54, 0.28], 0.62, 0.62, 6468, 0.1);
    n.glow(wx, wy, radius * 1.1, radius * 2.6, 'assets/fx/glow_red.png', warm, 0.55, 0.5, 6440, 0.5);
    n.burst(wx, wy, { count: 34, rgb: [1.0, 0.76, 0.4], speed: radius * 4.2, life: 0.62, size: 8.5, texture: 'assets/fx/spark.png', drag: 2.8, z: 6650, h: 0.7 });
    n.burst(wx, wy, { count: 10, rgb: [1.0, 0.6, 0.26], speed: radius * 1.8, life: 0.42, size: 24, texture: 'assets/fx/glow_white.png', drag: 2.4, alpha: 0.85, z: 6545, h: 0.55 });
    n.burst(wx, wy, { count: 18, rgb: [0.36, 0.34, 0.3], speed: radius * 1.45, life: 1.15, size: 38, texture: 'assets/fx/smoke.png', drag: 1.8, alpha: 0.55, z: 6550, h: 0.6 });
    n.burst(wx, wy, { count: 20, rgb: [0.32, 0.29, 0.25], speed: radius * 3.4, life: 0.72, size: 6, texture: 'assets/fx/particle.png', gravity: 230, drag: 1.0, z: 6620, h: 0.5 });
  };

  /** 世界坐标漂浮文字（opts.h 默认 1.8m）。 */
  n.floater = function floater(wx, wy, text, rgb, opts = {}) {
    let slot = n.floats[n.floatCursor % n.floats.length];
    n.floatCursor++;
    const p = proj(wx, wy, opts.h === undefined ? 1.8 : opts.h);
    // 屏幕外（或紧贴顶部 HUD）的伤害数字不显示，避免在画面上缘被裁成半截。
    if (p.x < 24 || p.x > 1256 || p.y < 52 || p.y > 712) {
      slot.active = false;
      setActive(slot.id, 0);
      return;
    }
    slot.active = true; slot.t = 0; slot.dur = opts.life || 0.72;
    slot.size = opts.size || 18; slot.rise = opts.rise === undefined ? 38 : opts.rise;
    slot.x = p.x; slot.y = p.y;
    const id = slot.id;
    node_set_number(id, 'scn.Label', 'font_size', slot.size);
    setActive(id, 1);
    setLabel(id, text, rgb || [1, 0.95, 0.82], 1);
    setLabelPos(id, slot.x - 110, slot.y - slot.size);
    node_set_number(id, 'scn.Label', 'z', opts.z === undefined ? 86 : opts.z);
    setLabelAlpha(id, 1);
  };

  /** 地面贴花：3D 地面网格（wx/wy 世界 px，w/h 地面尺寸 px，angleDeg 绕竖轴旋转）。
   *  opts.opacity / opts.rgb / opts.life（秒，<=0 永久）/ opts.fade（秒，默认寿命的 40%）。 */
  n.decal = function decal(texture, wx, wy, w, h, angleDeg, opts = {}) {
    let slot = null;
    for (const d of n.decals) if (!d.active) { slot = d; break; }
    if (!slot) {
      slot = n.decals[0];
      for (const d of n.decals) if (d.age > slot.age) slot = d;
    }
    const life = opts.life === undefined ? DECAL_DEFAULT_LIFE : opts.life;
    slot.active = true;
    slot.age = 0;
    slot.life = life;
    slot.fade = opts.fade === undefined ? Math.max(0, life) * 0.4 : opts.fade;
    slot.opacity = opts.opacity === undefined ? 1 : opts.opacity;
    slot.wx = wx; slot.wy = wy; slot.w = w; slot.h = h; slot.angle = angleDeg || 0;
    const id = slot.id;
    const rgb = opts.rgb || [1, 1, 1];
    setActive(id, 1);
    node_set_number(id, 'asset.PbrMaterial', 'base_color.r', rgb[0]);
    node_set_number(id, 'asset.PbrMaterial', 'base_color.g', rgb[1]);
    node_set_number(id, 'asset.PbrMaterial', 'base_color.b', rgb[2]);
    node_set_number(id, 'asset.PbrMaterial', 'base_color.a', slot.opacity);
    node_set_string(id, 'asset.PbrMaterial', 'base_color_texture', texture);
    // Plane 的 +Z 法线绕 X 轴 -90° 放平到地面，再绕 Y 轴旋转；局部 y 缩放对应地面纵深。
    node_set_local_position(id, wx / PX_PER_M, DECAL_LIFT, wy / PX_PER_M);
    node_set_local_rotation(id, -Math.PI / 2, slot.angle * Math.PI / 180, 0);
    node_set_local_scale(id, w / PX_PER_M, h / PX_PER_M, 1);
    return slot;
  };

  n.update = function update(dt) {
    if (!n.built) return;
    for (const t of n.tracers) {
      if (!t.active) continue;
      t.t += dt;
      const k = 1 - clamp(t.t / t.dur, 0, 1);
      if (k <= 0.001) { t.active = false; setActive(t.id, 0); continue; }
      n._drawTracer(t);
      setSpriteOpacity(t.id, k * 0.98);
    }
    for (const f of n.flashes) {
      if (!f.active) continue;
      f.t += dt;
      const k = 1 - clamp(f.t / f.dur, 0, 1);
      if (k <= 0.001) { f.active = false; setActive(f.id, 0); continue; }
      setSpriteOpacity(f.id, k);
    }
    for (const g of n.glows) {
      if (!g.active) continue;
      g.t += dt;
      const k = clamp(g.t / g.dur, 0, 1);
      if (k >= 1) { g.active = false; setActive(g.id, 0); continue; }
      const size = g.size0 + (g.size1 - g.size0) * (1 - (1 - k) * (1 - k));
      const p = proj(g.wx, g.wy, g.h);
      setSpriteRect(g.id, p.x, p.y, size, size);
      setSpriteOpacity(g.id, g.alpha0 * (1 - k * k));
    }
    for (const p of n.particles) {
      if (!p.active) continue;
      p.t += dt;
      if (p.t >= p.dur) { p.active = false; setActive(p.id, 0); continue; }
      p.x += p.vx * dt; p.y += p.vy * dt;
      p.vx += p.vx * -p.drag * dt;
      p.vy += p.vy * -p.drag * dt + p.gravity * dt;
      p.rot += p.rotSpeed * dt;
      const k = 1 - p.t / p.dur;
      const sz = p.size * (0.45 + 0.55 * k);
      setSpriteRect(p.id, p.x, p.y, sz, sz);
      setSpriteAngle(p.id, p.rot * 180 / Math.PI);
      setSpriteOpacity(p.id, p.alpha * Math.min(1, k * 1.8));
    }
    for (const f of n.floats) {
      if (!f.active) continue;
      f.t += dt;
      if (f.t >= f.dur) { f.active = false; setActive(f.id, 0); continue; }
      const k = f.t / f.dur;
      f.y -= (f.rise / f.dur) * dt;
      const fy = Math.max(46, Math.min(700, f.y));
      setLabelPos(f.id, f.x - 110, fy - f.size);
      if (k >= 0.62) setLabelAlpha(f.id, Math.max(0, (1 - k) / 0.38));
    }
    for (const d of n.decals) {
      if (!d.active) continue;
      if (d.life <= 0) continue;
      d.age += dt;
      if (d.age >= d.life) { d.active = false; setActive(d.id, 0); continue; }
      if (d.fade > 0 && d.age > d.life - d.fade) {
        const k = clamp((d.life - d.age) / d.fade, 0, 1);
        node_set_number(d.id, 'asset.PbrMaterial', 'base_color.a', d.opacity * k);
      }
    }
  };

  return n;
}
