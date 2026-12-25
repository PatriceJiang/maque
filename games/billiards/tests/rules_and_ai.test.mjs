#!/usr/bin/env node
/* 纯逻辑单测：8 球规则判定 + CPU 击球规划 + 袋口几何。
 * 运行：node games/billiards/tests/rules_and_ai.test.mjs
 */
import assert from 'node:assert/strict';
import { resolveShotRules } from '../scripts/lib/rules.js';
import { planShot } from '../scripts/ai.js';
import { RACK_POS, POCKETS, RULES, AI, TABLE } from '../scripts/gen/config.js';
import { R, pocketAt, groupOf } from '../scripts/lib/geom.js';

let passed = 0;
function test(name, fn) {
  try { fn(); passed += 1; }
  catch (e) { console.error('FAIL:', name); console.error(e); process.exitCode = 1; }
}

/* ---------------- 规则 ---------------- */
function base(over) {
  return Object.assign({
    shooter: 0, groupsBefore: [null, null], openBefore: true, onEightBefore: false,
    remainingBefore: [-1, -1], wasBreak: false, firstContact: 1, railAfter: true,
    scratch: false, potted: [], onlyEightBefore: false,
  }, over || {});
}

test('开放球台：合法进实心球 → 定组、续杆', () => {
  const r = resolveShotRules(base({ potted: [1] }));
  assert.equal(r.foul, false);
  assert.equal(r.assignedGroup, 'solid');
  assert.deepEqual(r.groupsAfter, ['solid', 'stripe']);
  assert.equal(r.openAfter, false);
  assert.equal(r.keep, true);
  assert.equal(r.nextTurn, 0);
});

test('开放球台：进条纹球 → 定条纹', () => {
  const r = resolveShotRules(base({ firstContact: 9, potted: [9] }));
  assert.equal(r.assignedGroup, 'stripe');
  assert.deepEqual(r.groupsAfter, ['stripe', 'solid']);
  assert.equal(r.keep, true);
});

test('开放球台：同时进两组（平票）取先落袋的球', () => {
  assert.equal(resolveShotRules(base({ potted: [2, 9] })).assignedGroup, 'solid');
  assert.equal(resolveShotRules(base({ potted: [9, 2] })).assignedGroup, 'stripe');
});

test('开放球台：同时进两组取多者', () => {
  assert.equal(resolveShotRules(base({ potted: [2, 3, 9] })).assignedGroup, 'solid');
  assert.equal(resolveShotRules(base({ potted: [9, 10, 2] })).assignedGroup, 'stripe');
});

test('开放球台：先碰 8 号 → 犯规、不定组', () => {
  const r = resolveShotRules(base({ firstContact: 8, potted: [2] }));
  assert.equal(r.foul, true);
  assert.equal(r.reasonKey, 'first_eight');
  assert.equal(r.assignedGroup, null);
  assert.equal(r.keep, false);
  assert.equal(r.nextTurn, 1);
});

test('未碰库：碰球后无球碰库且无球落袋 → 犯规', () => {
  const r = resolveShotRules(base({ potted: [], railAfter: false }));
  assert.equal(r.foul, true);
  assert.equal(r.reasonKey, 'no_rail');
  assert.equal(r.nextTurn, 1);
  const ok = resolveShotRules(base({ potted: [], railAfter: true }));
  assert.equal(ok.foul, false);
  assert.equal(ok.nextTurn, 1);
});

test('空杆 / 白球落袋', () => {
  const a = resolveShotRules(base({ firstContact: -1, potted: [], railAfter: false }));
  assert.equal(a.foul, true);
  assert.equal(a.reasonKey, 'no_contact');
  const b = resolveShotRules(base({ scratch: true, potted: [1] }));
  assert.equal(b.foul, true);
  assert.equal(b.reasonKey, 'scratch');
  assert.equal(b.respawnCue, true);
  assert.equal(b.assignedGroup, null);
});

test('已定组：先碰对方球 → first_wrong 犯规', () => {
  const r = resolveShotRules(base({
    groupsBefore: ['solid', 'stripe'], openBefore: false, remainingBefore: [2, 3],
    firstContact: 9, potted: [2], pottedOrder: [2],
  }));
  assert.equal(r.foul, true);
  assert.equal(r.reasonKey, 'first_wrong');
  assert.equal(r.keep, false);
  assert.equal(r.nextTurn, 1);
});

test('已定组：先碰 8 号（未清组）→ first_eight 犯规', () => {
  const r = resolveShotRules(base({
    groupsBefore: ['solid', 'stripe'], openBefore: false, remainingBefore: [2, 3],
    firstContact: 8, potted: [],
  }));
  assert.equal(r.foul, true);
  assert.equal(r.reasonKey, 'first_eight');
});

test('已定组：进本组球续杆；同时进对方球不影响', () => {
  const r = resolveShotRules(base({
    groupsBefore: ['solid', 'stripe'], openBefore: false, remainingBefore: [2, 3],
    firstContact: 2, potted: [2, 9],
  }));
  assert.equal(r.foul, false);
  assert.equal(r.keep, true);
  assert.equal(r.nextTurn, 0);
  assert.deepEqual(r.pottedNon8, [2, 9]);
});

test('已定组：进对方球但未进本组 → 换人（不犯规）', () => {
  const r = resolveShotRules(base({
    groupsBefore: ['solid', 'stripe'], openBefore: false, remainingBefore: [2, 3],
    firstContact: 2, potted: [9], railAfter: true,
  }));
  assert.equal(r.foul, false);
  assert.equal(r.keep, false);
  assert.equal(r.nextTurn, 1);
});

test('清台后合法打进 8 号 → 胜', () => {
  const r = resolveShotRules(base({
    groupsBefore: ['solid', 'stripe'], openBefore: false, remainingBefore: [0, 3],
    onEightBefore: true, firstContact: 8, potted: [8],
  }));
  assert.equal(r.gameover.winner, 0);
  assert.equal(r.gameover.reasonKey, 'eight_legal');
  assert.equal(r.foul, false);
  assert.equal(r.respawnCue, false);
});

test('打 8 号时白球落袋 → 负', () => {
  const r = resolveShotRules(base({
    groupsBefore: ['solid', 'stripe'], openBefore: false, remainingBefore: [0, 3],
    onEightBefore: true, firstContact: 8, potted: [8], scratch: true,
  }));
  assert.equal(r.gameover.winner, 1);
  assert.equal(r.gameover.reasonKey, 'eight_foul');
  assert.equal(r.foul, true);
});

test('提前打进 8 号 → 负；抢先碰 8 号也算犯规并负', () => {
  const a = resolveShotRules(base({ firstContact: 2, potted: [2, 8] }));
  assert.equal(a.gameover.winner, 1);
  assert.equal(a.gameover.reasonKey, 'eight_early');
  const b = resolveShotRules(base({
    groupsBefore: ['solid', 'stripe'], openBefore: false, remainingBefore: [1, 3],
    firstContact: 1, potted: [8],
  }));
  assert.equal(b.gameover.winner, 1);
  assert.equal(b.gameover.reasonKey, 'eight_early');
  const c = resolveShotRules(base({
    groupsBefore: ['solid', 'stripe'], openBefore: false, remainingBefore: [0, 3],
    onEightBefore: true, firstContact: 1, potted: [8],
  }));
  assert.equal(c.gameover.winner, 1);
  assert.equal(c.gameover.reasonKey, 'eight_foul');
  assert.equal(c.foul, true);
});

test('清台后打 8 号未进且未碰库 → 犯规，继续对局', () => {
  const r = resolveShotRules(base({
    groupsBefore: ['solid', 'stripe'], openBefore: false, remainingBefore: [0, 3],
    onEightBefore: true, firstContact: 8, potted: [], railAfter: false,
  }));
  assert.equal(r.foul, true);
  assert.equal(r.reasonKey, 'no_rail');
  assert.equal(r.gameover, null);
  assert.equal(r.keep, false);
  assert.equal(r.nextTurn, 1);
});

test('开球：碰球且碰库不进球 → 不犯规，换人', () => {
  const r = resolveShotRules(base({ wasBreak: true, potted: [], railAfter: true }));
  assert.equal(r.foul, false);
  assert.equal(r.keep, false);
  assert.equal(r.nextTurn, 1);
  assert.equal(r.assignedGroup, null);
});

test('开球：进球且不犯规 → 续杆、球台仍开放', () => {
  const r = resolveShotRules(base({ wasBreak: true, potted: [1, 9] }));
  assert.equal(r.foul, false);
  assert.equal(r.assignedGroup, null);
  assert.equal(r.openAfter, true);
  assert.equal(r.keep, true);
  assert.equal(r.nextTurn, 0);
});

test('开球：空杆 → 犯规换人', () => {
  const r = resolveShotRules(base({ wasBreak: true, firstContact: -1, potted: [], railAfter: false }));
  assert.equal(r.foul, true);
  assert.equal(r.reasonKey, 'no_contact');
  assert.equal(r.nextTurn, 1);
});

test('开球：8 号落袋只重摆，不判负', () => {
  const a = resolveShotRules(base({ wasBreak: true, potted: [8], railAfter: true }));
  assert.equal(a.gameover, null);
  assert.equal(a.respotEight, true);
  assert.equal(a.foul, false);
  assert.equal(a.keep, true);
  assert.equal(a.assignedGroup, null);
  assert.equal(a.openAfter, true);
  const b = resolveShotRules(base({ wasBreak: true, potted: [1, 9, 8], railAfter: true }));
  assert.equal(b.gameover, null);
  assert.equal(b.respotEight, true);
  assert.equal(b.keep, true);
  const c = resolveShotRules(base({ wasBreak: true, potted: [8], scratch: true }));
  assert.equal(c.foul, true);
  assert.equal(c.respotEight, true);
  assert.equal(c.respawnCue, true);
  assert.equal(c.keep, false);
  assert.equal(c.nextTurn, 1);
});

test('开球时先碰 8 号仍合法（开球任意目标球）', () => {
  const r = resolveShotRules(base({ wasBreak: true, firstContact: 8, potted: [1], railAfter: true }));
  assert.equal(r.foul, false);
  assert.equal(r.keep, true);
});

test('开放球台但台面只剩 8 号：允许合法打 8 并获胜', () => {
  const r = resolveShotRules(base({
    openBefore: true, onlyEightBefore: true, onEightBefore: false, firstContact: 8, potted: [8],
  }));
  assert.equal(r.foul, false);
  assert.equal(r.gameover.winner, 0);
  assert.equal(r.gameover.reasonKey, 'eight_legal');
  assert.equal(r.assignedGroup, null);
});

/* ---------------- 几何 / 袋口 ---------------- */
test('袋口捕获区：角袋与中袋位置敏感', () => {
  assert.ok(pocketAt(-1.2 + 0.05, 0.6 - 0.03) !== null, '近左角袋应落袋');
  assert.ok(pocketAt(0.0, 0.6 - 0.03) !== null, '近侧中袋应落袋');
  assert.equal(pocketAt(0, 0), null);
  assert.equal(pocketAt(-0.9, 0.3), null);
});

test('分组函数', () => {
  assert.equal(groupOf(1), 'solid'); assert.equal(groupOf(7), 'solid');
  assert.equal(groupOf(9), 'stripe'); assert.equal(groupOf(15), 'stripe');
  assert.equal(groupOf(8), null); assert.equal(groupOf(0), null);
});

/* ---------------- AI 规划 ---------------- */
function ballsFrom(list) {
  const out = [];
  for (let n = 0; n < 16; ++n) out.push({ num: n, active: false, x: 0, z: 0 });
  for (const [n, x, z] of list) out[n] = { num: n, active: true, x: x, z: z };
  return out;
}
function rackBalls() {
  return ballsFrom(Object.keys(RACK_POS).map((k) => [Number(k), RACK_POS[k].x, RACK_POS[k].z]));
}
const prettyDir = (d) => Math.abs(d.x * d.x + d.z * d.z - 1) < 1e-9;

test('AI 开球：瞄准 rack 顶点、高力度', () => {
  const cue = RACK_POS[0];
  const plan = planShot({ cue, balls: rackBalls(), isBreak: true, open: true, group: null, onEight: false, pockets: POCKETS });
  assert.equal(plan.kind, 'break');
  assert.equal(plan.target, 1);
  assert.ok(plan.power > 0.9);
  assert.ok(prettyDir(plan.dir));
  assert.ok(plan.dir.x > 0.99);
});

test('AI 开放球台：找到直球并瞄准幽灵球', () => {
  const balls = ballsFrom([[0, -0.6, 0], [1, 0.25, 0], [8, 0.6, 0.35]]);
  const plan = planShot({ cue: { x: -0.6, z: 0 }, balls, isBreak: false, open: true, group: null, onEight: false, pockets: POCKETS });
  assert.equal(plan.kind, 'pot');
  assert.equal(plan.target, 1);
  assert.ok(prettyDir(plan.dir));
  const pocket = POCKETS.find((p) => p.id === plan.pocket);
  const ux = pocket.x - 0.25, uz = pocket.z - 0;
  const ul = Math.hypot(ux, uz);
  const contact = R * 2 + 0.0008; // AI 用 0.8mm 安全间隙避免刚体初始重叠
  const gx = 0.25 - (ux / ul) * contact, gz = 0 - (uz / ul) * contact;
  const vx = gx - (-0.6), vz = gz - 0;
  const vl = Math.hypot(vx, vz);
  assert.ok(Math.abs(plan.dir.x - vx / vl) < 1e-6);
  assert.ok(Math.abs(plan.dir.z - vz / vl) < 1e-6);
  assert.ok(plan.cut >= AI.min_cut_dot);
  assert.ok(plan.power >= AI.power_min - 1e-9 && plan.power <= AI.power_max + 1e-9);
});

test('AI 开放球台不会把 8 号当目标', () => {
  const balls = ballsFrom([[0, -0.6, 0], [1, 0.2, -0.2], [8, 0.2, 0.1]]);
  // 只让 8 号有清晰线路、其他球被自己的位置挡住也不可能：目标集合必须排除 8 号
  const plan = planShot({ cue: { x: -0.6, z: 0 }, balls, isBreak: false, open: true, group: null, onEight: false, pockets: POCKETS });
  assert.notEqual(plan.target, 8);
});

test('AI 无进球线路时打安全球', () => {
  // 已定实心组，只剩 1 号；用 6 颗条纹球挡住 1 号到全部袋口的射线
  const [cl, sl] = [RULES.solids, RULES.stripes];
  const balls = ballsFrom([[0, -0.55, 0.32], [1, 0, 0], [8, 0.55, -0.35]]);
  const blockers = [
    [sl[0], 0.107, 0.0536], [sl[1], -0.107, 0.0536], [sl[2], 0.107, -0.0536],
    [sl[3], -0.107, -0.0536], [sl[4], 0.0, 0.12], [sl[5], 0.0, -0.12],
  ];
  for (const [n, x, z] of blockers) balls[n] = { num: n, active: true, x: x, z: z };
  const plan = planShot({
    cue: { x: -0.55, z: 0.32 }, balls, isBreak: false, open: false, group: 'solid', onEight: false, pockets: POCKETS,
  });
  assert.equal(plan.kind, 'safety');
  assert.equal(plan.target, 1);
  assert.equal(plan.power, AI.safety_power);
  assert.ok(prettyDir(plan.dir));
  void cl;
});

test('AI 清台后打 8 号：目标只剩 8 号', () => {
  const balls = ballsFrom([[0, -0.4, 0.25], [8, 0.3, 0.08]]);
  const plan = planShot({
    cue: { x: -0.4, z: 0.25 }, balls, isBreak: false, open: false, group: 'solid', onEight: true, pockets: POCKETS,
  });
  assert.equal(plan.target, RULES.eight);
  assert.equal(plan.kind, 'pot');
});

test('AI 确定性：同输入两次规划完全一致', () => {
  const balls = rackBalls();
  const a = planShot({ cue: RACK_POS[0], balls, isBreak: true, open: true, group: null, onEight: false, pockets: POCKETS });
  const b = planShot({ cue: RACK_POS[0], balls, isBreak: true, open: true, group: null, onEight: false, pockets: POCKETS });
  assert.deepEqual(a, b);
});

/* geometry sanity */
test('台面关键尺寸与配置一致', () => {
  assert.ok(TABLE.length > TABLE.width);
  assert.ok(Math.abs(TABLE.length / TABLE.width - 2.0) < 1e-9);
  assert.equal(POCKETS.length, 6);
  assert.ok(POCKETS.filter((p) => p.kind === 'corner').length === 4);
  assert.ok(POCKETS.filter((p) => p.kind === 'side').length === 2);
});

if (process.exitCode) console.error(`rules_and_ai: FAILED (${passed} passed)`);
else console.log(`rules_and_ai: PASS (${passed} tests)`);
