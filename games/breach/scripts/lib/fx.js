/* NEON BREACH 3D 特效池：枪口焰 / 曳光 / 命中火花 / 击杀爆散 / 震荡环 / 弹丸 / 拾取物。
 *
 * 全部对象在 init() 时预建并复用（透明/隐藏），避免战斗热路径反复创建节点。
 * 粒子用 render.ParticleEmitter3D（additive），环用 Torus 图元，曳光用发光 Cube。
 * 颜色参数均为线性 RGB（调用方用 color.js 的 srgb3/hex3 转换）。
 */
const TAU = Math.PI * 2;

function setNum(id, comp, field, v) { node_set_number(id, comp, field, v); }
function setBool(id, comp, field, v) { node_set_bool(id, comp, field, v); }

function addTransform(id, x, y, z) {
  node_add_component(id, 'scene.Transform3D');
  node_set_local_position(id, x || 0, y || 0, z || 0);
}

function addMesh(id, geometry, sx, sy, sz, opts = {}) {
  node_add_component(id, 'render.MeshRenderer');
  setNum(id, 'render.MeshRenderer', 'geometry', geometry);
  setNum(id, 'render.MeshRenderer', 'geometry_size.x', sx);
  setNum(id, 'render.MeshRenderer', 'geometry_size.y', sy);
  setNum(id, 'render.MeshRenderer', 'geometry_size.z', sz);
  setNum(id, 'render.MeshRenderer', 'cast_shadow', 0);
  node_set_bool(id, 'render.MeshRenderer', 'receive_shadow', false);
  if (opts.noCull) setNum(id, 'render.MeshRenderer', 'max_draw_distance', 0);
  return id;
}

export function setPbr(id, color, opts = {}) {
  node_add_component(id, 'asset.PbrMaterial');
  const em = opts.emissive || [0, 0, 0];
  setNum(id, 'asset.PbrMaterial', 'base_color.r', opts.base ? opts.base[0] : 0.02);
  setNum(id, 'asset.PbrMaterial', 'base_color.g', opts.base ? opts.base[1] : 0.02);
  setNum(id, 'asset.PbrMaterial', 'base_color.b', opts.base ? opts.base[2] : 0.03);
  setNum(id, 'asset.PbrMaterial', 'metallic', opts.metallic === undefined ? 0.05 : opts.metallic);
  setNum(id, 'asset.PbrMaterial', 'roughness', opts.roughness === undefined ? 0.45 : opts.roughness);
  setNum(id, 'asset.PbrMaterial', 'emissive.x', em[0] || 0);
  setNum(id, 'asset.PbrMaterial', 'emissive.y', em[1] || 0);
  setNum(id, 'asset.PbrMaterial', 'emissive.z', em[2] || 0);
  setNum(id, 'asset.PbrMaterial', 'emissive_intensity', opts.intensity === undefined ? 1.0 : opts.intensity);
  if (opts.shading !== undefined) setNum(id, 'asset.PbrMaterial', 'shading_model', opts.shading);
  if (opts.alpha !== undefined) {
    setNum(id, 'asset.PbrMaterial', 'alpha_mode', 2);
    setNum(id, 'asset.PbrMaterial', 'opacity', opts.alpha);
    setNum(id, 'asset.PbrMaterial', 'side', 2);
  }
  return id;
}

export function createFx() {
  const fx = {
    sparks: [],
    smokes: [],
    tracers: [],
    rings: [],
    flashRoot: -1,
    flashT: 0,
    cam: -1,
    built: false,
  };

  function makeEmitter(pool, additive, count, base) {
    for (let i = 0; i < count; ++i) {
      const id = entity_spawn();
      addTransform(id, 0, -50, 0);
      node_add_component(id, 'render.ParticleEmitter3D');
      const c = 'render.ParticleEmitter3D';
      setBool(id, c, 'emitting', false);
      setNum(id, c, 'rate', 100);
      setNum(id, c, 'lifetime', 0.4);
      setNum(id, c, 'speed', 4);
      setNum(id, c, 'spread', 0.8);
      setNum(id, c, 'direction.x', 0); setNum(id, c, 'direction.y', 1); setNum(id, c, 'direction.z', 0);
      setNum(id, c, 'gravity.x', 0); setNum(id, c, 'gravity.y', base.gravity || -6); setNum(id, c, 'gravity.z', 0);
      setNum(id, c, 'size_start', 0.2); setNum(id, c, 'size_end', 0.02);
      setNum(id, c, 'color_start.r', 1); setNum(id, c, 'color_start.g', 0.7); setNum(id, c, 'color_start.b', 0.3); setNum(id, c, 'color_start.a', 1);
      setNum(id, c, 'color_end.r', 1); setNum(id, c, 'color_end.g', 0.2); setNum(id, c, 'color_end.b', 0.1); setNum(id, c, 'color_end.a', 0);
      setNum(id, c, 'rotation_speed', 0.8);
      setNum(id, c, 'max_count', base.maxCount || 160);
      setNum(id, c, 'blend', additive ? 1 : 0);
      setNum(id, c, 'facing', 0);
      setBool(id, c, 'sort', false);
      node_set_string(id, c, 'texture', 'builtin:/textures/particle_soft');
      pool.push({ id, offT: 0, active: false, busyT: 0 });
    }
  }

  fx.init = function init(cam) {
    if (fx.built) return;
    fx.built = true;
    fx.cam = cam;
    // 火花池（additive）
    makeEmitter(fx.sparks, true, 8, { gravity: -7, maxCount: 180 });
    // 烟尘池（alpha）
    makeEmitter(fx.smokes, false, 2, { gravity: 0.5, maxCount: 96 });

    // 曳光池
    for (let i = 0; i < 10; ++i) {
      const id = entity_spawn();
      addTransform(id, 0, -50, 0);
      addMesh(id, 0, 1.0, 1.0, 1.0);
      setPbr(id, null, { emissive: [0.4, 0.9, 1.0], intensity: 5.0, base: [0.02, 0.02, 0.03], metallic: 0, roughness: 0.4 });
      node_set_bool(id, 'render.MeshRenderer', 'visible', false);
      fx.tracers.push({ id, t: 0 });
    }

    // 地面环池（Torus 横放）
    for (let i = 0; i < 6; ++i) {
      const id = entity_spawn();
      addTransform(id, 0, 0.09, 0);
      node_set_local_rotation(id, 1.5707963, 0, 0);
      addMesh(id, 5, 1.0, 0.035, 1.0);
      setPbr(id, null, { emissive: [1, 0.4, 0.2], intensity: 4.0, base: [0.03, 0.03, 0.04], alpha: 0.85 });
      node_set_bool(id, 'render.MeshRenderer', 'visible', false);
      fx.rings.push({ id, age: 0, life: 0, r0: 0.2, r1: 1, alpha: 0.9, color: [1, 0.5, 0.2], active: false });
    }

    // 枪口闪光（挂在相机上的两片交叉菱形 + 光球）
    fx.flashRoot = entity_spawn();
    node_add_component(fx.flashRoot, 'scene.Transform3D');
    node_set_parent(fx.flashRoot, cam);
    node_set_local_position(fx.flashRoot, 0.3, -0.18, -0.9);
    const f1 = entity_spawn();
    addTransform(f1, 0, 0, 0);
    node_set_parent(f1, fx.flashRoot);
    addMesh(f1, 0, 0.085, 0.085, 0.012);
    node_set_local_rotation(f1, 0, 0, 0.785);
    setPbr(f1, null, { emissive: [0.5, 0.9, 1.0], intensity: 2.2, base: [0.05, 0.05, 0.06] });
    const f2 = entity_spawn();
    addTransform(f2, 0, 0, 0);
    node_set_parent(f2, fx.flashRoot);
    addMesh(f2, 0, 0.14, 0.042, 0.012);
    node_set_local_rotation(f2, 0, 0, -0.35);
    setPbr(f2, null, { emissive: [0.5, 0.9, 1.0], intensity: 1.8, base: [0.05, 0.05, 0.06] });
    fx.flashParts = [f1, f2];
    node_set_active(fx.flashRoot, 0);
  };

  function pickEmitter(pool) {
    let best = null;
    for (let i = 0; i < pool.length; ++i) {
      const e = pool[i];
      if (e.offT <= 0) return e;
      if (!best || e.offT < best.offT) best = e;
    }
    return best || pool[0];
  }

  /* 火花爆发。opts: { color:[r,g,b], dir:[x,y,z], rate, onT, lifetime, speed, spread, size0, size1, gravity, count } */
  fx.burst = function burst(x, y, z, opts = {}) {
    if (!fx.built) return;
    const e = pickEmitter(fx.sparks);
    const c = 'render.ParticleEmitter3D';
    const col = opts.color || [1.0, 0.7, 0.35];
    const onT = opts.onT || 0.05;
    const rate = opts.rate || (opts.count ? Math.max(40, opts.count / onT) : 420);
    node_set_local_position(e.id, x, y, z);
    const dir = opts.dir || [0, 0.5, 0];
    setNum(e.id, c, 'direction.x', dir[0]); setNum(e.id, c, 'direction.y', dir[1]); setNum(e.id, c, 'direction.z', dir[2] || 0);
    setNum(e.id, c, 'rate', rate);
    setNum(e.id, c, 'lifetime', opts.lifetime || 0.34);
    setNum(e.id, c, 'speed', opts.speed || 6.2);
    setNum(e.id, c, 'spread', opts.spread === undefined ? 0.9 : opts.spread);
    const g = opts.gravity === undefined ? -8.0 : opts.gravity;
    setNum(e.id, c, 'gravity.x', 0); setNum(e.id, c, 'gravity.y', g); setNum(e.id, c, 'gravity.z', 0);
    setNum(e.id, c, 'size_start', opts.size0 === undefined ? 0.18 : opts.size0);
    setNum(e.id, c, 'size_end', opts.size1 === undefined ? 0.02 : opts.size1);
    setNum(e.id, c, 'color_start.r', col[0]); setNum(e.id, c, 'color_start.g', col[1]); setNum(e.id, c, 'color_start.b', col[2]); setNum(e.id, c, 'color_start.a', opts.alpha === undefined ? 1.0 : opts.alpha);
    setNum(e.id, c, 'color_end.r', col[0] * 0.8); setNum(e.id, c, 'color_end.g', col[1] * 0.25); setNum(e.id, c, 'color_end.b', col[2] * 0.2); setNum(e.id, c, 'color_end.a', 0);
    setNum(e.id, c, 'rotation_speed', opts.spin === undefined ? 1.2 : opts.spin);
    setBool(e.id, c, 'emitting', true);
    e.offT = onT;
  };

  /* 烟尘：用于重击/首领爆炸，alpha 混合。 */
  fx.smoke = function smoke(x, y, z, opts = {}) {
    if (!fx.built) return;
    const e = pickEmitter(fx.smokes);
    const c = 'render.ParticleEmitter3D';
    const col = opts.color || [0.28, 0.32, 0.4];
    const onT = opts.onT || 0.1;
    node_set_local_position(e.id, x, y, z);
    setNum(e.id, c, 'direction.x', 0); setNum(e.id, c, 'direction.y', 1); setNum(e.id, c, 'direction.z', 0);
    setNum(e.id, c, 'rate', opts.rate || 90);
    setNum(e.id, c, 'lifetime', opts.lifetime || 1.25);
    setNum(e.id, c, 'speed', opts.speed || 1.5);
    setNum(e.id, c, 'spread', 0.8);
    setNum(e.id, c, 'gravity.x', 0); setNum(e.id, c, 'gravity.y', 0.5); setNum(e.id, c, 'gravity.z', 0);
    setNum(e.id, c, 'size_start', opts.size0 || 0.45);
    setNum(e.id, c, 'size_end', opts.size1 || 1.5);
    setNum(e.id, c, 'color_start.r', col[0]); setNum(e.id, c, 'color_start.g', col[1]); setNum(e.id, c, 'color_start.b', col[2]); setNum(e.id, c, 'color_start.a', 0.32);
    setNum(e.id, c, 'color_end.r', col[0] * 0.6); setNum(e.id, c, 'color_end.g', col[1] * 0.6); setNum(e.id, c, 'color_end.b', col[2] * 0.6); setNum(e.id, c, 'color_end.a', 0);
    setNum(e.id, c, 'rotation_speed', 0.5);
    setBool(e.id, c, 'emitting', true);
    e.offT = onT;
  };

  fx.tracer = function tracer(fx0, fy0, fz0, tx, ty, tz, color, width) {
    let slot = null;
    for (let i = 0; i < fx.tracers.length; ++i) if (!fx.tracers[i].t) { slot = fx.tracers[i]; break; }
    if (!slot) { slot = fx.tracers[0]; }
    const dx = tx - fx0, dy = ty - fy0, dz = tz - fz0;
    const len = Math.hypot(dx, dy, dz);
    if (len < 0.15) return;
    node_set_local_position(slot.id, fx0 + dx * 0.5, fy0 + dy * 0.5, fz0 + dz * 0.5);
    node_look_at(slot.id, tx, ty, tz);
    node_set_local_scale(slot.id, width || 0.03, width || 0.03, Math.max(0.2, len - 0.3));
    setNum(slot.id, 'asset.PbrMaterial', 'emissive.x', color[0]);
    setNum(slot.id, 'asset.PbrMaterial', 'emissive.y', color[1]);
    setNum(slot.id, 'asset.PbrMaterial', 'emissive.z', color[2]);
    node_set_bool(slot.id, 'render.MeshRenderer', 'visible', true);
    slot.t = 0.055;
  };

  fx.muzzle = function muzzle(local, color, sizeScale) {
    if (!fx.built || fx.flashRoot < 0) return;
    node_set_local_position(fx.flashRoot, local.x, local.y, local.z);
    node_set_number(fx.flashRoot, 'scene.Transform3D', 'local.rotation.z', 0);
    const sp = sizeScale || 1.0;
    node_set_local_scale(fx.flashRoot, sp, sp, sp);
    for (let i = 0; i < fx.flashParts.length; ++i) {
      const p = fx.flashParts[i];
      setNum(p, 'asset.PbrMaterial', 'emissive.x', color[0]);
      setNum(p, 'asset.PbrMaterial', 'emissive.y', color[1]);
      setNum(p, 'asset.PbrMaterial', 'emissive.z', color[2]);
    }
    node_set_active(fx.flashRoot, 1);
    fx.flashT = 0.05;
  };

  /* 地面环：mode 'tele' 预警圈（从小扩到目标半径并脉冲），'wave' 冲击波（快速扩张后淡出）。 */
  fx.ring = function ring(x, z, radius, color, mode, duration) {
    let slot = null;
    for (let i = 0; i < fx.rings.length; ++i) if (!fx.rings[i].active) { slot = fx.rings[i]; break; }
    if (!slot) slot = fx.rings[0];
    slot.active = true;
    slot.age = 0;
    slot.life = duration || (mode === 'tele' ? 0.7 : 0.45);
    slot.r0 = mode === 'tele' ? radius * 0.2 : radius * 0.35;
    slot.r1 = mode === 'tele' ? radius : radius;
    slot.color = color;
    slot.mode = mode || 'wave';
    slot.alpha = mode === 'tele' ? 0.85 : 0.95;
    node_set_local_position(slot.id, x, 0.09, z);
    setNum(slot.id, 'asset.PbrMaterial', 'emissive.x', color[0]);
    setNum(slot.id, 'asset.PbrMaterial', 'emissive.y', color[1]);
    setNum(slot.id, 'asset.PbrMaterial', 'emissive.z', color[2]);
    node_set_bool(slot.id, 'render.MeshRenderer', 'visible', true);
    node_set_active(slot.id, 1);
  };

  fx.update = function update(dt) {
    if (!fx.built) return;
    for (let i = 0; i < fx.sparks.length; ++i) {
      const e = fx.sparks[i];
      if (e.offT > 0) {
        e.offT -= dt;
        if (e.offT <= 0) { node_set_bool(e.id, 'render.ParticleEmitter3D', 'emitting', false); e.offT = 0; }
      }
    }
    for (let i = 0; i < fx.smokes.length; ++i) {
      const e = fx.smokes[i];
      if (e.offT > 0) {
        e.offT -= dt;
        if (e.offT <= 0) { node_set_bool(e.id, 'render.ParticleEmitter3D', 'emitting', false); e.offT = 0; }
      }
    }
    for (let i = 0; i < fx.tracers.length; ++i) {
      const t = fx.tracers[i];
      if (t.t > 0) {
        t.t -= dt;
        if (t.t <= 0) { t.t = 0; node_set_bool(t.id, 'render.MeshRenderer', 'visible', false); }
      }
    }
    for (let i = 0; i < fx.rings.length; ++i) {
      const r = fx.rings[i];
      if (!r.active) continue;
      r.age += dt;
      const u = r.age / r.life;
      if (u >= 1) {
        r.active = false;
        node_set_bool(r.id, 'render.MeshRenderer', 'visible', false);
        node_set_active(r.id, 0);
        continue;
      }
      let rad, alpha;
      if (r.mode === 'tele') {
        rad = r.r0 + (r.r1 - r.r0) * Math.min(1, u / 0.7);
        alpha = (0.35 + 0.45 * u) * (0.7 + 0.3 * Math.sin(r.age * 24.0));
      } else {
        const e = 1 - (1 - u) * (1 - u);
        rad = r.r0 + (r.r1 - r.r0) * e;
        alpha = (1 - u) * r.alpha;
      }
      node_set_local_scale(r.id, rad, rad, rad);
      setNum(r.id, 'asset.PbrMaterial', 'opacity', Math.max(0, Math.min(1, alpha)));
    }
    if (fx.flashT > 0) {
      fx.flashT -= dt;
      if (fx.flashT <= 0 && fx.flashRoot >= 0) node_set_active(fx.flashRoot, 0);
    }
  };

  /* 弹丸：核心自发光球 + 半透明光晕球。返回 root，光晕作为子节点随动。 */
  fx.makeOrb = function makeOrb(x, y, z, color, radius) {
    const root = entity_spawn();
    addTransform(root, x, y, z);
    addMesh(root, 1, radius * 2.0, radius * 2.0, radius * 2.0);
    setPbr(root, null, { emissive: color, intensity: 7.0, base: [0.03, 0.02, 0.02], metallic: 0, roughness: 0.3 });
    const halo = entity_spawn();
    addTransform(halo, 0, 0, 0);
    node_set_parent(halo, root);
    addMesh(halo, 1, radius * 4.4, radius * 4.4, radius * 4.4);
    setPbr(halo, null, { emissive: color, intensity: 2.2, base: [0.02, 0.02, 0.02], metallic: 0, roughness: 0.5, alpha: 0.22 });
    return { root, halo };
  };

  fx.destroyOrb = function destroyOrb(orb) {
    if (!orb) return;
    entity_destroy(orb.root);
  };

  /* 拾取物：Sculta CAD 水密 GLB 模型（医疗能量罐 / 军用弹药箱）。kind 'health' | 'ammo'。 */
  fx.makePickup = function makePickup(kind, x, z) {
    const health = kind === 'health';
    const root = entity_spawn();
    addTransform(root, x, 0.95, z);
    node_add_component(root, 'render.MeshRenderer');
    node_set_string(root, 'render.MeshRenderer', 'mesh_path', health ? 'assets/models/pickup_health.glb' : 'assets/models/pickup_ammo.glb');
    node_set_number(root, 'render.MeshRenderer', 'cast_shadow', 1);
    node_set_bool(root, 'render.MeshRenderer', 'receive_shadow', true);
    return root;
  };

  return fx;
}
