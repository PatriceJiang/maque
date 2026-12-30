/* NEON BREACH 玩法数据表（武器 / 敌人 / 波次 / 调参）。纯数据，可在 node 下导入。 */

export const GAME = {
  eyeHeight: 1.62,
  playerRadius: 0.42,
  playerHalfHeight: 0.9,
  maxHp: 100,
  maxShield: 60,
  shieldDelay: 4.6,
  shieldRegen: 16,
  baseFov: 76,
  aimFov: 58,
  walkSpeed: 5.5,
  sprintSpeed: 7.0,
  aimSpeed: 3.3,
  dashSpeed: 16.5,
  dashTime: 0.19,
  dashCooldown: 1.65,
  dashIFrame: 0.24,
  autoSprintAfter: 0.85,
  mouseYaw: 0.00265,
  mousePitch: 0.00215,
  pitchLimit: 1.22,
  waveClearHeal: 22,
  waveClearPulseAmmo: 40,
  waveClearScatterAmmo: 8,
  comboStep: 0.25,
  comboMax: 3.0,
  comboTimer: 4.2,
  spawnCap: 8,
  scoreWaveBonus: 250,
  pickupLife: 26,
  pickupRadius: 1.5,
  healthPickup: 30,
  ammoPulse: 40,
  ammoScatter: 8,
  bossCoreMult: 1.5,
  assaultChance: 0.16,
};

export const WEAPONS = [
  {
    kind: 'pulse', name: 'VX-9 脉冲', tag: '脉冲卡宾枪', short: '脉冲',
    accent: [0.35, 0.92, 1.0], magMax: 36, reserveMax: 216, startMag: 36, startReserve: 144,
    damage: 17, pellets: 1, interval: 0.094, reloadDur: 1.35,
    spread: 0.0048, aimSpread: 0.0016, range: 78,
    headMult: 2.0, coreMult: 1.5, recoilPitch: 0.0036, recoilYaw: 0.0018, recoilKick: 0.8,
    tracer: [0.35, 0.9, 1.0], tracerW: 0.035, flash: [0.55, 0.95, 1.0],
    kick: 0.006,
  },
  {
    kind: 'scatter', name: 'BR-12 散射', tag: '散射炮', short: '散射',
    accent: [1.0, 0.66, 0.28], magMax: 6, reserveMax: 42, startMag: 6, startReserve: 24,
    damage: 11, pellets: 8, interval: 0.64, reloadDur: 1.7,
    spread: 0.082, aimSpread: 0.056, range: 26,
    headMult: 1.5, coreMult: 1.3, recoilPitch: 0.022, recoilYaw: 0.006, recoilKick: 1.8,
    tracer: [1.0, 0.62, 0.24], tracerW: 0.028, flash: [1.0, 0.72, 0.35],
    kick: 0.02,
  },
];

export const ENEMIES = {
  skitter: {
    name: '掠袭者', kind: 'skitter', hp: 36, speed: 4.5, radius: 0.5, height: 0.95, score: 100,
    meleeRange: 1.85, attackRange: 2.35, windup: 0.32, damage: 9, cooldown: 0.85,
    color: [1.0, 0.22, 0.48], feed: '掠袭者', pickupChance: 0.14, aggro: true,
  },
  sentinel: {
    name: '哨兵', kind: 'sentinel', hp: 82, speed: 2.45, radius: 0.55, height: 1.95, score: 160,
    keepMin: 6.6, keepMax: 12.5, windup: 0.36, damage: 9, projectileSpeed: 14.5, projectileRadius: 0.22,
    cooldown: 2.0, color: [0.42, 0.82, 1.0], feed: '哨兵', pickupChance: 0.22,
  },
  brute: {
    name: '重装巨兽', kind: 'brute', hp: 235, speed: 1.75, radius: 0.86, height: 2.85, score: 350,
    meleeRange: 3.15, slamRadius: 4.0, windup: 0.68, damage: 23, cooldown: 2.35,
    color: [1.0, 0.46, 0.2], feed: '重装巨兽', pickupChance: 1.0,
  },
  warden: {
    name: '监管者', kind: 'warden', hp: 1700, speed: 1.35, radius: 1.45, height: 4.35, score: 2500,
    windup: 0.34, color: [1.0, 0.25, 0.28], feed: '监管者', pickupChance: 0,
    orbitRadius: 8.4, orbitSpeed: 0.3,
  },
};

/* 波次：spawns 是出场顺序；boss 波在阶段转换时追加 extra。 */
export const WAVES = [
  {
    id: 1, name: '初次接触', color: [0.4, 0.93, 1.0], sub: '敌方前哨逼近 // 守住中庭',
    spawns: ['skitter', 'skitter', 'sentinel', 'skitter', 'skitter', 'sentinel', 'skitter'],
    interval: 0.62, intro: '初次接触',
  },
  {
    id: 2, name: '钳形攻势', color: [1.0, 0.72, 0.32], sub: '双线夹击 // 哨兵正在侧翼包抄',
    spawns: ['skitter', 'sentinel', 'skitter', 'skitter', 'sentinel', 'brute', 'skitter', 'sentinel', 'skitter'],
    interval: 0.56, intro: '它们学得很快',
  },
  {
    id: 3, name: '重锤降临', color: [1.0, 0.55, 0.26], sub: '重型单位入场 // 保持移动',
    spawns: ['skitter', 'sentinel', 'brute', 'skitter', 'skitter', 'sentinel', 'skitter', 'brute', 'sentinel', 'skitter', 'sentinel'],
    interval: 0.5, intro: '钢铁压境',
  },
  {
    id: 4, name: '全面超载', color: [1.0, 0.36, 0.42], sub: '收容失效 // 全部敌人压上',
    spawns: ['skitter', 'brute', 'sentinel', 'skitter', 'sentinel', 'brute', 'skitter', 'skitter', 'sentinel', 'brute', 'skitter', 'sentinel', 'sentinel', 'skitter'],
    interval: 0.44, intro: '最后防线',
  },
  {
    id: 5, name: '监管者', color: [1.0, 0.28, 0.32], sub: '监工级首领 // 摧毁核心',
    spawns: ['warden', 'skitter', 'sentinel', 'skitter', 'skitter'],
    interval: 0.8, intro: '监工苏醒', boss: true,
    phaseAdds: [
      ['skitter', 'skitter', 'sentinel'],
      ['skitter', 'skitter', 'skitter', 'sentinel', 'sentinel'],
    ],
  },
];

/* 小地图（HUD 雷达）不需要；只导出波次数量给 UI。 */
export const WAVE_COUNT = WAVES.length;

export function buildWaveQueue(waveId) {
  const w = WAVES[Math.max(0, Math.min(WAVES.length - 1, waveId - 1))];
  return w.spawns.slice();
}
