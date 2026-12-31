/* 2D 流场寻路（网格 Dijkstra），供尸潮绕开围栏/集装箱/仓库墙。
 * 纯逻辑，可在 Node 中单测。坐标：屏幕式 x 右、y 下。
 */

const SQRT2 = Math.SQRT2;
const DX = [1, -1, 0, 0, 1, 1, -1, -1];
const DY = [0, 0, 1, -1, 1, -1, 1, -1];

function segmentHitsRect(x0, y0, x1, y1, rx0, ry0, rx1, ry1) {
  const dx = x1 - x0, dy = y1 - y0;
  let t0 = 0, t1 = 1;
  for (let axis = 0; axis < 2; axis++) {
    const p = axis === 0 ? x0 : y0;
    const d = axis === 0 ? dx : dy;
    const lo = axis === 0 ? rx0 : ry0;
    const hi = axis === 0 ? rx1 : ry1;
    if (Math.abs(d) < 1e-9) {
      if (p < lo || p > hi) return false;
    } else {
      let a = (lo - p) / d, b = (hi - p) / d;
      if (a > b) { const t = a; a = b; b = t; }
      if (a > t0) t0 = a;
      if (b < t1) t1 = b;
      if (t0 > t1) return false;
    }
  }
  return true;
}

export class FlowField {
  constructor(width, height, cell = 40, margin = 8) {
    this.width = width;
    this.height = height;
    this.cell = cell;
    this.margin = margin;
    this.cols = Math.ceil(width / cell);
    this.rows = Math.ceil(height / cell);
    this.n = this.cols * this.rows;
    this.blocked = new Uint8Array(this.n);
    this.dist = new Float32Array(this.n);
    this.target = { x: 0, y: 0, cx: 0, cy: 0 };
    this.version = 0;
    this.heap = [];
    this.ready = false;
    this.obstacles = [];
  }

  index(cx, cy) { return cy * this.cols + cx; }
  cellOf(x, y) {
    return {
      cx: Math.max(0, Math.min(this.cols - 1, Math.floor(x / this.cell))),
      cy: Math.max(0, Math.min(this.rows - 1, Math.floor(y / this.cell))),
    };
  }
  inGrid(cx, cy) { return cx >= 0 && cy >= 0 && cx < this.cols && cy < this.rows; }

  /** 从当前格到邻居格心的直线是否不穿过任何其它阻挡格（当前格本身可能是贴墙的阻挡格）。 */
  _clearExit(x0, y0, x1, y1, startCx, startCy) {
    const dx = x1 - x0, dy = y1 - y0;
    const len = Math.hypot(dx, dy);
    const steps = Math.max(2, Math.ceil(len / (this.cell * 0.4)));
    for (let i = 1; i <= steps; i++) {
      const px = x0 + dx * i / steps, py = y0 + dy * i / steps;
      const c = this.cellOf(px, py);
      if (c.cx === startCx && c.cy === startCy) continue;
      if (this.blocked[this.index(c.cx, c.cy)]) return false;
    }
    // 采样可能整段落在起始格内，故再与障碍矩形本体做精确线段求交（不按 margin 扩张，避免贴墙单位起点落入扩张区而被拒掉全部邻居）。
    const obs = this.obstacles;
    for (let i = 0; i < obs.length; i++) {
      const rc = obs[i];
      if (segmentHitsRect(x0, y0, x1, y1, rc.x, rc.y, rc.x + rc.w, rc.y + rc.h)) return false;
    }
    return true;
  }

  setObstacles(rects) {
    this.blocked.fill(0);
    this.obstacles = rects;
    const m = this.margin;
    const cell = this.cell;
    for (let r = 0; r < rects.length; r++) {
      const rc = rects[r];
      const x0 = rc.x - m, x1 = rc.x + rc.w + m;
      const y0 = rc.y - m, y1 = rc.y + rc.h + m;
      const c0 = Math.max(0, Math.floor(x0 / cell));
      const c1 = Math.min(this.cols - 1, Math.floor((x1 - 0.001) / cell));
      const r0 = Math.max(0, Math.floor(y0 / cell));
      const r1 = Math.min(this.rows - 1, Math.floor((y1 - 0.001) / cell));
      // 保守标记：任何与扩张障碍相交的格子都算阻挡。
      // 旧实现只测格心，薄墙（<一个格宽）会整段漏掉，导致流场引导敌人穿墙后卡死。
      for (let cy = r0; cy <= r1; cy++) {
        for (let cx = c0; cx <= c1; cx++) {
          this.blocked[this.index(cx, cy)] = 1;
        }
      }
    }
    this.version++;
    this.ready = false;
    return this.version;
  }

  _push(d, idx) {
    const h = this.heap;
    let i = h.length;
    h.push({ d, i: idx });
    while (i > 0) {
      const p = (i - 1) >> 1;
      if (h[p].d <= h[i].d) break;
      const t = h[p]; h[p] = h[i]; h[i] = t;
      i = p;
    }
  }

  _pop() {
    const h = this.heap;
    if (!h.length) return null;
    const top = h[0];
    const last = h.pop();
    if (h.length) {
      h[0] = last;
      let i = 0;
      for (;;) {
        const l = i * 2 + 1, r = l + 1;
        let s = i;
        if (l < h.length && h[l].d < h[s].d) s = l;
        if (r < h.length && h[r].d < h[s].d) s = r;
        if (s === i) break;
        const t = h[s]; h[s] = h[i]; h[i] = t;
        i = s;
      }
    }
    return top;
  }

  /** 以目标点（玩家）计算距离场。 */
  compute(tx, ty) {
    this.target.x = tx; this.target.y = ty;
    const { cx, cy } = this.cellOf(tx, ty);
    this.target.cx = cx; this.target.cy = cy;
    const dist = this.dist;
    dist.fill(Infinity);
    this.heap.length = 0;
    const start = this.index(cx, cy);
    dist[start] = 0;
    this._push(0, start);
    const cols = this.cols, rows = this.rows, blocked = this.blocked;
    while (this.heap.length) {
      const cur = this._pop();
      if (cur.d > dist[cur.i] + 1e-6) continue;
      const x = cur.i % cols, y = (cur.i / cols) | 0;
      for (let k = 0; k < 8; k++) {
        const nx = x + DX[k], ny = y + DY[k];
        if (nx < 0 || ny < 0 || nx >= cols || ny >= rows) continue;
        const ni = ny * cols + nx;
        if (ni !== start && blocked[ni]) continue;
        if (k >= 4) {
          // 禁止穿角
          if (blocked[y * cols + nx] || blocked[ny * cols + x]) continue;
        }
        const nd = cur.d + (k >= 4 ? SQRT2 : 1);
        if (nd + 1e-6 < dist[ni]) {
          dist[ni] = nd;
          this._push(nd, ni);
        }
      }
    }
    this.ready = true;
    return this;
  }

  /** 返回朝目标移动的方向（单位向量）或 null。若当前就在目标格则指向目标点。 */
  directionAt(x, y) {
    if (!this.ready) return null;
    const cols = this.cols;
    const { cx, cy } = this.cellOf(x, y);
    let start = this.index(cx, cy);
    let d0 = this.dist[start];
    if (!isFinite(d0)) {
      // 当前格不可达（可能贴墙/被挡）：取周围可达邻居中最好的
      let best = -1, bd = Infinity;
      for (let k = 0; k < 8; k++) {
        const nx = cx + DX[k], ny = cy + DY[k];
        if (!this.inGrid(nx, ny)) continue;
        const ni = this.index(nx, ny);
        if (this.blocked[ni] || !isFinite(this.dist[ni])) continue;
        if (this.dist[ni] >= bd) continue;
        // 必须能从当前位置走出当前阻挡格、且不穿过墙对侧的阻挡格，避免贴墙时被引向墙内。
        const bx = nx * this.cell + this.cell * 0.5;
        const by = ny * this.cell + this.cell * 0.5;
        if (!this._clearExit(x, y, bx, by, cx, cy)) continue;
        bd = this.dist[ni];
        best = ni;
      }
      if (best < 0) {
        // 完全阻断：回退为朝目标的单位方向，保证调用方始终有可用的追击方向。
        const tx = this.target.x - x, ty = this.target.y - y;
        const l = Math.hypot(tx, ty);
        return l > 1e-6 ? { x: tx / l, y: ty / l } : { x: 0, y: 0 };
      }
      const bx = (best % cols) * this.cell + this.cell * 0.5;
      const by = ((best / cols) | 0) * this.cell + this.cell * 0.5;
      const l = Math.hypot(bx - x, by - y) || 1;
      return { x: (bx - x) / l, y: (by - y) / l };
    }
    if (start === this.index(this.target.cx, this.target.cy)) {
      const dx = this.target.x - x, dy = this.target.y - y;
      const l = Math.hypot(dx, dy);
      if (l < 1e-6) return null;
      return { x: dx / l, y: dy / l };
    }
    let best = -1, bd = d0;
    for (let k = 0; k < 8; k++) {
      const nx = cx + DX[k], ny = cy + DY[k];
      if (!this.inGrid(nx, ny)) continue;
      const ni = this.index(nx, ny);
      if (this.blocked[ni]) continue;
      if (k >= 4 && (this.blocked[cy * cols + nx] || this.blocked[ny * cols + cx])) continue;
      if (this.dist[ni] < bd - 1e-4) { bd = this.dist[ni]; best = ni; }
    }
    if (best < 0) {
      const dx = this.target.x - x, dy = this.target.y - y;
      const l = Math.hypot(dx, dy);
      return l > 1e-6 ? { x: dx / l, y: dy / l } : null;
    }
    const bx = (best % cols) * this.cell + this.cell * 0.5;
    const by = ((best / cols) | 0) * this.cell + this.cell * 0.5;
    const dx = bx - x, dy = by - y;
    const l = Math.hypot(dx, dy) || 1;
    return { x: dx / l, y: dy / l };
  }
}
