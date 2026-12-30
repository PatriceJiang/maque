/* 回声盲道 · 纯逻辑模型（无引擎依赖，Node 单测与游戏脚本共用）。
 *
 * 坐标约定：
 *   - 网格坐标 (gx, gy) 以“格”为单位，格 (cx,cy) 覆盖 [cx,cx+1) × [cy,cy+1)，中心在 (cx+0.5, cy+0.5)。
 *   - 世界坐标：x = (gx - cols/2) * cell，z = (gy - rows/2) * cell；y 向上（地面 y=0）。
 *   - 朝向 yaw：0 面向北 (-Z / -gy)，左转为正；forward = (-sin yaw, -cos yaw)。
 *   - 声音到达方位：右向量 = (cos yaw, -sin yaw)。
 */

export const TAU = Math.PI * 2;
export const DIR_ORDER = ['N', 'E', 'S', 'W'];
export const DIRS = {
  N: { dx: 0, dy: -1, yaw: 0.0 },
  E: { dx: 1, dy: 0, yaw: -Math.PI / 2 },
  S: { dx: 0, dy: 1, yaw: Math.PI },
  W: { dx: -1, dy: 0, yaw: Math.PI / 2 },
};

export function clamp(v, a, b) { return v < a ? a : v > b ? b : v; }
export function lerp(a, b, t) { return a + (b - a) * t; }
export function smoothstep(t) { t = clamp(t, 0, 1); return t * t * (3 - 2 * t); }
export function wrapAngle(a) {
  while (a > Math.PI) a -= TAU;
  while (a < -Math.PI) a += TAU;
  return a;
}

export function yawForDir(name) { return DIRS[name] ? DIRS[name].yaw : 0.0; }
export function forwardFromYaw(yaw) { return { x: -Math.sin(yaw), y: -Math.cos(yaw) }; }
export function rightFromYaw(yaw) { return { x: Math.cos(yaw), y: -Math.sin(yaw) }; }

export function cellOf(gx, gy) { return [Math.floor(gx), Math.floor(gy)]; }
export function cellKey(cx, cy) { return cx + ',' + cy; }
export function isWall(level, cx, cy) {
  if (cx < 0 || cy < 0 || cx >= level.cols || cy >= level.rows) return true;
  return level.grid[cy][cx] === '#';
}
export function isFloor(level, cx, cy) { return !isWall(level, cx, cy); }

export function gridToWorld(level, gx, gy) {
  const cell = level.cell;
  return { x: (gx - level.cols * 0.5) * cell, z: (gy - level.rows * 0.5) * cell };
}
export function cellCenterWorld(level, cx, cy) { return gridToWorld(level, cx + 0.5, cy + 0.5); }
export function worldToGrid(level, wx, wz) {
  const cell = level.cell;
  return { x: wx / cell + level.cols * 0.5, y: wz / cell + level.rows * 0.5 };
}

/** 打开的相邻格，固定顺序 N,E,S,W（确定性）。 */
export function openNeighbors(level, cx, cy) {
  const out = [];
  for (const name of DIR_ORDER) {
    const d = DIRS[name];
    const nx = cx + d.dx, ny = cy + d.dy;
    if (isFloor(level, nx, ny)) out.push({ x: nx, y: ny, dir: name });
  }
  return out;
}

/** BFS 最短路：返回不含起点的格列表（目标不可达 → null）。 */
export function findPath(level, from, to) {
  if (!to) return null;
  const fx = from[0], fy = from[1], tx = to[0], ty = to[1];
  if (isWall(level, tx, ty)) return null;
  if (fx === tx && fy === ty) return { cells: [], dist: 0 };
  const startKey = cellKey(fx, fy);
  const prev = new Map();
  prev.set(startKey, null);
  const q = [[fx, fy]];
  let head = 0;
  let found = false;
  while (head < q.length) {
    const [cx, cy] = q[head++];
    for (const name of DIR_ORDER) {
      const d = DIRS[name];
      const nx = cx + d.dx, ny = cy + d.dy;
      if (isWall(level, nx, ny)) continue;
      const k = cellKey(nx, ny);
      if (prev.has(k)) continue;
      prev.set(k, cellKey(cx, cy));
      if (nx === tx && ny === ty) { found = true; break; }
      q.push([nx, ny]);
    }
    if (found) break;
  }
  const goal = cellKey(tx, ty);
  if (!prev.has(goal)) return null;
  const cells = [];
  let cur = goal;
  while (cur && cur !== startKey) {
    const parts = cur.split(',');
    cells.push([Number(parts[0]), Number(parts[1])]);
    cur = prev.get(cur);
  }
  cells.reverse();
  return { cells, dist: cells.length };
}

/** 圆 vs 墙格 AABB（格坐标，半径单位 = 格）。 */
export function collides(level, gx, gy, radiusCells) {
  const r = radiusCells;
  const x0 = Math.floor(gx - r), x1 = Math.floor(gx + r);
  const y0 = Math.floor(gy - r), y1 = Math.floor(gy + r);
  for (let cy = y0; cy <= y1; ++cy) {
    for (let cx = x0; cx <= x1; ++cx) {
      if (!isWall(level, cx, cy)) continue;
      const nx = clamp(gx, cx, cx + 1), ny = clamp(gy, cy, cy + 1);
      const dx = gx - nx, dy = gy - ny;
      if (dx * dx + dy * dy < r * r - 1e-12) return true;
    }
  }
  return false;
}

/** 一帧移动：turn +1 左转；forward +1 前进；strafe +1 向右。返回新状态与移动距离（米）。 */
export function moveStep(level, player, yaw, inp, dt, cfg) {
  const p = cfg.player;
  const cell = level.cell;
  const y = wrapAngle(yaw + clamp(inp.turn || 0, -1, 1) * p.turn_speed * dt);
  const fwd = clamp(inp.forward || 0, -1, 1);
  const str = clamp(inp.strafe || 0, -1, 1);
  let vx = 0, vy = 0;
  if (fwd !== 0 || str !== 0) {
    const f = forwardFromYaw(y), r = rightFromYaw(y);
    vx = f.x * fwd + r.x * str;
    vy = f.y * fwd + r.y * str;
    const l = Math.hypot(vx, vy);
    if (l > 1e-9) {
      const s = Math.min(1, l) / l;
      vx *= s; vy *= s;
    }
  }
  const dx = vx * p.speed * dt / cell;
  const dy = vy * p.speed * dt / cell;
  const rCells = p.radius / cell;
  let nx = player.x, ny = player.y;
  if (dx !== 0 || dy !== 0) {
    if (!collides(level, nx + dx, ny + dy, rCells)) {
      nx += dx; ny += dy;
    } else {
      if (dx !== 0 && !collides(level, nx + dx, ny, rCells)) nx += dx;
      if (dy !== 0 && !collides(level, nx, ny + dy, rCells)) ny += dy;
    }
  }
  return { x: nx, y: ny, yaw: y, moved: Math.hypot(nx - player.x, ny - player.y) * cell };
}

/** 网格 DDA：从 (ox,oy) 沿 (dx,dy) 找第一个墙格；返回 t（格）与命中格/法线。 */
export function raycastGrid(level, ox, oy, dx, dy) {
  const len = Math.hypot(dx, dy);
  if (!(len > 1e-12)) return null;
  dx /= len; dy /= len;
  let cx = Math.floor(ox), cy = Math.floor(oy);
  if (isWall(level, cx, cy)) return { t: 0, cx, cy, nx: 0, ny: 0 };
  const stepX = dx > 0 ? 1 : -1, stepY = dy > 0 ? 1 : -1;
  const tDeltaX = dx !== 0 ? Math.abs(1 / dx) : Infinity;
  const tDeltaY = dy !== 0 ? Math.abs(1 / dy) : Infinity;
  let tMaxX = dx > 0 ? (cx + 1 - ox) / dx : (dx < 0 ? (cx - ox) / dx : Infinity);
  let tMaxY = dy > 0 ? (cy + 1 - oy) / dy : (dy < 0 ? (cy - oy) / dy : Infinity);
  let nx = 0, ny = 0;
  for (let i = 0; i < 4096; ++i) {
    let t;
    if (tMaxX <= tMaxY) {
      t = tMaxX; tMaxX += tDeltaX;
      cx += stepX; nx = -stepX; ny = 0;
    } else {
      t = tMaxY; tMaxY += tDeltaY;
      cy += stepY; nx = 0; ny = -stepY;
    }
    if (isWall(level, cx, cy)) return { t, cx, cy, nx, ny };
  }
  return null;
}

export function taskTitle(task) {
  return task === 'key_exit' ? '找到钥匙，再找到出口' : '找到出口';
}

export function zoneOfPower(power, cfg) {
  const z = cfg.cane.zones;
  if (power <= z.light_max) return { key: 'light', label: '轻敲', hint: '近墙 / 细听' };
  if (power <= z.mid_max) return { key: 'mid', label: '中敲', hint: '走廊 / 回声' };
  return { key: 'heavy', label: '重敲', hint: '远处 / 门与钥匙' };
}

export function rangeForPower(power, cfg) {
  return cfg.cane.range_min + cfg.cane.range_gain * clamp(power, 0, 1);
}

export function materialProps(cfg, name) {
  return cfg.materials[name] || cfg.materials.concrete;
}

/** 实时环境回声求解：一阶 24 射线 + 二阶 12 射线 + 门/钥匙可视线地标。 */
export function computeEchoes(level, px, py, power, cfg, state) {
  state = state || {};
  const cane = cfg.cane, cell = level.cell, c = cane.speed_of_sound;
  const p = clamp(power, cane.min_power, 1.0);
  const range = rangeForPower(p, cfg);
  const sg = cane.echo_gain * (cane.strength_floor + (1 - cane.strength_floor) * p);
  const events = [];
  let seq = 0;
  /* distM = 听者到回声点的直线距离（给 3D 声像/距离衰减用）；
   * pathM = 实际声程（延迟 = pathM / 声速；吸收按声程算）。 */
  const pushEcho = (kind, material, order, hx, hy, distM, pathM) => {
    const m = materialProps(cfg, material);
    let gain = sg * m.reflectivity * Math.exp(-m.absorb * pathM);
    if (order === 2) gain *= cane.second_gain;
    if (kind === 'door') gain *= cane.door_boost;
    if (kind === 'key') gain *= cane.key_boost;
    events.push({
      seq: seq++, kind, material, order,
      hx, hy,
      dist: distM,
      path: pathM,
      delay: pathM / c,
      voiceGain: Math.min(4, gain),
    });
  };
  const materialOf = (cx, cy) => {
    const row = level.mats && level.mats[cy];
    return (row && row[cx]) || 'concrete';
  };

  /* 一阶：地板上的拐杖声 → 最近墙面 → 听者。 */
  const n1 = cane.rays | 0;
  for (let i = 0; i < n1; ++i) {
    const ang = TAU * (i + cane.ray_phase) / n1;
    const dx = Math.cos(ang), dy = Math.sin(ang);
    const hit = raycastGrid(level, px, py, dx, dy);
    if (!hit) continue;
    const dM = hit.t * cell;
    if (dM < cane.min_echo_dist || dM > range) continue;
    pushEcho('wall', materialOf(hit.cx, hit.cy), 1, px + dx * hit.t, py + dy * hit.t, dM, 2 * dM);
  }

  /* 二阶：玩家 → 墙1（镜面反射）→ 墙2（漫反射）→ 听者。
   * 到达方向取墙2反射点，声程 = d1 + d2 + d3，音色取墙2；这是可实时求解的漫反射近似。 */
  const n2 = cane.second_rays | 0;
  const eps = 1e-3;
  for (let i = 0; i < n2; ++i) {
    const ang = TAU * (i + 0.5 + cane.second_phase) / n2;
    const dx = Math.cos(ang), dy = Math.sin(ang);
    const h1 = raycastGrid(level, px, py, dx, dy);
    if (!h1) continue;
    const d1M = h1.t * cell;
    if (d1M < cane.min_echo_dist || d1M > range) continue;
    const dot = dx * h1.nx + dy * h1.ny;
    let rx = dx - 2 * dot * h1.nx, ry = dy - 2 * dot * h1.ny;
    const rl = Math.hypot(rx, ry);
    if (!(rl > 1e-9)) continue;
    rx /= rl; ry /= rl;
    const hx = px + dx * h1.t, hy = py + dy * h1.t;
    const h2 = raycastGrid(level, hx + rx * eps, hy + ry * eps, rx, ry);
    if (!h2) continue;
    const d2M = h2.t * cell + eps * cell;
    const p2x = hx + rx * (eps + h2.t);
    const p2y = hy + ry * (eps + h2.t);
    const d3M = Math.hypot(p2x - px, p2y - py) * cell;
    const totalM = d1M + d2M + d3M;
    if (totalM > 2 * range * cane.path_limit) continue;
    pushEcho('wall', materialOf(h2.cx, h2.cy), 2, p2x, p2y, d3M, totalM);
  }

  /* 出口门：射线指向门所在墙格，若第一面墙就是它 → 门可见（专属“咚”声）。 */
  if (level.door) {
    const dcx = level.door[0], dcy = level.door[1];
    const tx = dcx + 0.5, ty = dcy + 0.5;
    const vx = tx - px, vy = ty - py;
    const len = Math.hypot(vx, vy);
    if (len > 1e-6) {
      const hit = raycastGrid(level, px, py, vx, vy);
      if (hit && hit.cx === dcx && hit.cy === dcy) {
        const dM = hit.t * cell;
        if (dM >= cane.min_echo_dist && dM <= range) {
          pushEcho('door', 'door', 1, px + vx / len * hit.t, py + vy / len * hit.t, dM, 2 * dM);
        }
      }
    }
  }

  /* 钥匙（仅 key_exit 且尚未拾取）：到钥匙格中心的视线无遮挡 → 清脆“叮”。 */
  if (level.task === 'key_exit' && level.key && state.hasKey !== true) {
    const tx = level.key[0] + 0.5, ty = level.key[1] + 0.5;
    const vx = tx - px, vy = ty - py;
    const len = Math.hypot(vx, vy);
    if (len > 1e-6) {
      const hit = raycastGrid(level, px, py, vx, vy);
      if (hit && hit.t >= len - 1e-3) {
        const dM = len * cell;
        if (dM <= range) pushEcho('key', 'key', 1, tx, ty, dM, 2 * dM);
      }
    }
  }

  events.sort((a, b) => a.delay - b.delay || a.seq - b.seq);
  let nearest = null;
  const specials = [];
  for (const e of events) {
    if (nearest === null || e.dist < nearest) nearest = e.dist;
    if (e.kind !== 'wall') specials.push(e.kind);
  }
  return {
    power: p, range, zone: zoneOfPower(p, cfg),
    count: events.length, events, nearest, specials,
  };
}

export function gradeFor(run, level, cfg) {
  const parT = level.par_time, parN = level.par_noise;
  const factor = cfg.grade || { a_time: 1.5, a_noise: 1.6 };
  if (run.time <= parT && run.noise <= parN) return 'S';
  if (run.time <= parT * factor.a_time && run.noise <= parN * factor.a_noise) return 'A';
  return 'B';
}

export function formatTime(sec) {
  if (!(sec > 0)) return '00:00';
  const s = Math.floor(sec);
  const m = Math.floor(s / 60);
  const r = s % 60;
  return (m < 10 ? '0' : '') + m + ':' + (r < 10 ? '0' : '') + r;
}
