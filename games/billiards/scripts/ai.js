/* CPU 击球规划：解析几何找「能进的球」→ 幽灵球瞄准点 → 力度。
 * 纯函数、无随机、遍历顺序固定（确定性）。 */
import { AI, RULES } from './gen/config.js';
import {
  R, MAX_BALL_X, MAX_BALL_Z, clamp, len2, dist2, pocketAimPoint,
  pointSegDist2, firstBlockerOnSegment, groupNums, groupOf,
} from './lib/geom.js';

function norm(x, z) {
  const l = len2(x, z);
  if (l < 1e-9) return null;
  return { x: x / l, z: z / l };
}

function allObjectNums() {
  const out = [];
  for (let n = 1; n <= 15; ++n) out.push(n);
  return out;
}

/** 规划一杆。
 * opts: { cue:{x,z}, balls:[{num,x,z,active}], isBreak, open, group, onEight }
 * 返回 { kind:'break'|'pot'|'safety', dir:{x,z}, power, target, pocket, ghost, cut, score }
 */
export function planShot(opts) {
  const cue = opts.cue;
  const balls = opts.balls;
  const active = balls.filter((b) => b.active);
  const targetByNum = {};
  for (const b of active) targetByNum[b.num] = b;

  // 开球：正碰最靠前的目标球（离白球最近/ rack 顶点），全力但留一点余量。
  if (opts.isBreak) {
    let target = null;
    for (const n of allObjectNums()) {
      const b = targetByNum[n];
      if (!b) continue;
      if (!target || b.x < target.x) target = b;
    }
    if (target) {
      const d = norm(target.x - cue.x, target.z - cue.z);
      if (d) return { kind: 'break', dir: d, power: 0.97, target: target.num, pocket: null, ghost: null, cut: 1, score: 0 };
    }
  }

  // 合法目标集合
  let targets;
  if (opts.onEight) targets = [RULES.eight];
  else if (opts.open) targets = allObjectNums().filter((n) => n !== RULES.eight);
  else targets = groupNums(opts.group);

  let bestPot = null;
  const clearDist = R * 2 + AI.clear_margin;
  const ghostMargin = AI.ghost_margin;

  for (const n of targets) {
    const tgt = targetByNum[n];
    if (!tgt) continue;
    for (const pocket of opts.pockets) {
      const aim = pocketAimPoint(pocket);
      const u = norm(aim.x - tgt.x, aim.z - tgt.z);
      if (!u) continue;
      const contact = R * 2 + 0.0008;
      const gx = tgt.x - u.x * contact, gz = tgt.z - u.z * contact;
      if (gx < -MAX_BALL_X + ghostMargin || gx > MAX_BALL_X - ghostMargin) continue;
      if (gz < -MAX_BALL_Z + ghostMargin || gz > MAX_BALL_Z - ghostMargin) continue;
      // 白球到幽灵球
      const vx = gx - cue.x, vz = gz - cue.z;
      const dCue = len2(vx, vz);
      if (dCue < 0.02) continue;
      const v = { x: vx / dCue, z: vz / dCue };
      const cut = v.x * u.x + v.z * u.z;
      if (cut < AI.min_cut_dot) continue;
      // 白球路径遮挡（忽略白球与目标球）
      if (firstBlockerOnSegment(cue.x, cue.z, gx, gz, active, [0, n], clearDist)) continue;
      // 目标球到袋口路径遮挡（忽略白球与目标球）
      const dBall = len2(aim.x - tgt.x, aim.z - tgt.z);
      if (firstBlockerOnSegment(tgt.x, tgt.z, aim.x, aim.z, active, [0, n], clearDist)) continue;
      // 袋口附近目标球自身不能被库角卡住：用捕获区边界再验一次（aim 点本身在袋口中心，无需额外）。
      const score = 3.0 - dCue * 0.55 - dBall * 0.85 - (1.0 - cut) * 1.55;
      if (!bestPot || score > bestPot.score + 1e-9) {
        const power = clamp(
          AI.power_base + (dCue + dBall) * AI.power_dist_gain + (1.0 - cut) * AI.power_cut_gain,
          AI.power_min, AI.power_max);
        bestPot = {
          kind: 'pot', dir: v, power, target: n, pocket: pocket.id,
          ghost: { x: gx, z: gz }, cut, score,
          distCue: dCue, distBall: dBall,
        };
      }
    }
  }
  if (bestPot) return bestPot;

  // 安全球：找最近、且线路无遮挡的合法目标球，正面轻推。
  let safety = null;
  for (const n of targets) {
    const tgt = targetByNum[n];
    if (!tgt) continue;
    const vx = tgt.x - cue.x, vz = tgt.z - cue.z;
    const d = len2(vx, vz);
    if (d < 0.02) continue;
    const blocked = firstBlockerOnSegment(cue.x, cue.z, tgt.x, tgt.z, active, [0, n], R * 2 + 0.003);
    const score = -d - (blocked ? 50.0 : 0.0);
    if (!safety || score > safety.score + 1e-9) {
      const v = { x: vx / d, z: vz / d };
      safety = { kind: 'safety', dir: v, power: AI.safety_power, target: n, pocket: null, ghost: null, cut: 1, score, dist: d };
    }
  }
  if (safety) return safety;

  // 极端兜底：朝台面中心轻推（几乎不会走到这里）。
  const d = norm(-cue.x, -cue.z) || { x: 1, z: 0 };
  return { kind: 'safety', dir: d, power: AI.safety_power, target: -1, pocket: null, ghost: null, cut: 1, score: -999 };
}
