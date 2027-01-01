/* 《僵尸危机》共享数据（单一真相）。
 * menu.js（难度/手册/最高分）、game.js（战斗/波次/掉落）、verify 与单测都从这里读取。
 * 纯数据 + 纯函数，不访问引擎全局；可在 Node 中直接 import 做单测。
 */

export const VIEW = Object.freeze({ w: 1280, h: 720 });
export const GAME = Object.freeze({
  title: '僵尸危机',
  subtitle: 'ZOMBIE CRISIS',
  place: '夜间物流园 · 03号仓',
  maxAlive: 88,
  prepTime: 2.2,
  prepTimeSkip: 0.8,
  bossEvery: 5,
  comboWindow: 2.6,
  comboStep: 0.12,
  comboMax: 4.0,
  dropLifetime: 26,
  pickupMagnet: 145,
  pickupRadius: 30,
  killMilestones: [
    { kills: 4, weapon: 'shotgun' },
    { kills: 9, weapon: 'uzi' },
    { kills: 15, weapon: 'mg' },
    { kills: 22, weapon: 'rocket' },
    { kills: 30, weapon: 'grenade' },
    { kills: 38, weapon: 'mine' },
  ],
  ammoPityKills: 7,
  medkitBelowHp: 42,
});

export const PLAYER = Object.freeze({
  hp: 100,
  speed: 345,
  radius: 16,
  hitRadius: 30,
  height: 1.91,
  dashSpeed: 830,
  dashTime: 0.17,
  dashCooldown: 1.55,
  dashInvuln: 0.30,
  hurtInvuln: 0.42,
  fireArc: 0.55,
});

export const DIFFICULTIES = Object.freeze([
  {
    id: 'easy', name: '入门', en: 'ROOKIE',
    baseCount: 18, countStep: 6, spawnGap: 0.80, intermission: 7.0,
    gapDecay: 0.90, interDecay: 0.40, hpMul: 0.85, dmgMul: 0.75, speedMul: 0.95,
    scoreMul: 0.80, ammoMul: 1.25,
    blurb: '尸潮较稀，补给充足。第一次守夜推荐。',
  },
  {
    id: 'normal', name: '进阶', en: 'VETERAN',
    baseCount: 32, countStep: 9, spawnGap: 0.62, intermission: 6.0,
    gapDecay: 0.90, interDecay: 0.40, hpMul: 1.0, dmgMul: 1.0, speedMul: 1.0,
    scoreMul: 1.0, ammoMul: 1.0,
    blurb: '标准节奏：武器要省着用，薄墙上有惊喜。',
  },
  {
    id: 'expert', name: '专家', en: 'EXPERT',
    baseCount: 48, countStep: 12, spawnGap: 0.50, intermission: 5.0,
    gapDecay: 0.90, interDecay: 0.40, hpMul: 1.15, dmgMul: 1.20, speedMul: 1.08,
    scoreMul: 1.25, ammoMul: 0.95,
    blurb: '更硬、更快、更密。别让裂爪猎手近身。',
  },
  {
    id: 'nightmare', name: '噩梦', en: 'NIGHTMARE',
    baseCount: 82, countStep: 16, spawnGap: 0.32, intermission: 4.0,
    gapDecay: 0.90, interDecay: 0.40, hpMul: 1.30, dmgMul: 1.45, speedMul: 1.15,
    scoreMul: 1.60, ammoMul: 0.90,
    blurb: '首波就是 82 个敌人。每一秒都要计算。',
  },
]);

/* 武器：hitscan 枪械（pistol/uzi/shotgun/mg）与火箭筒（projectile）。
 * pierce = 单发最多命中的敌人数；shotgun 每颗弹丸最多命中 1 人。 */
export const WEAPONS = Object.freeze([
  {
    id: 'pistol', slot: 1, name: '守夜手枪', short: '手枪', en: 'NIGHT WATCH',
    icon: 'assets/items/icon_pistol.png', pickupIcon: 'assets/items/pickup_shotgun.png',
    unlimited: true, maxAmmo: 0, pickupAmmo: 0,
    damage: 26, fireRate: 4.6, pellets: 1, spread: 0.012, range: 1840,
    pierce: 1, knockback: 64, color: [0.96, 0.82, 0.52], sfx: 'pistol',
    bulletSpeed: 3300, bulletLen: 150, bulletW: 8.2, bulletColor: [1.0, 0.86, 0.52],
    desc: '无限弹药 · 稳定单发',
    manual: '随身配枪，无限弹药；伤害可靠，适合点杀落单的感染者。',
  },
  {
    id: 'uzi', slot: 2, name: '乌兹冲锋枪', short: '乌兹', en: 'UZI',
    icon: 'assets/items/icon_uzi.png', pickupIcon: 'assets/items/pickup_uzi.png',
    unlimited: false, maxAmmo: 210, pickupAmmo: 60,
    damage: 13, fireRate: 11.0, pellets: 1, spread: 0.085, range: 1560,
    pierce: 1, knockback: 42, color: [0.55, 0.86, 1.0], sfx: 'uzi',
    bulletSpeed: 2900, bulletLen: 100, bulletW: 6.0, bulletColor: [0.62, 0.88, 1.0],
    desc: '高射速 · 压制近中距离',
    manual: '倾泻弹雨压制近中距离的怪群；散布较大，注意弹药消耗。',
  },
  {
    id: 'shotgun', slot: 3, name: '防暴霰弹枪', short: '霰弹', en: 'RIOT SHOTGUN',
    icon: 'assets/items/icon_shotgun.png', pickupIcon: 'assets/items/pickup_shotgun.png',
    unlimited: false, maxAmmo: 36, pickupAmmo: 12,
    damage: 16, fireRate: 1.42, pellets: 9, spread: 0.34, range: 1000,
    pierce: 1, knockback: 122, color: [1.0, 0.68, 0.38], sfx: 'shotgun',
    bulletSpeed: 2350, bulletLen: 90, bulletW: 5.8, bulletColor: [1.0, 0.72, 0.36],
    desc: '9 枚弹丸 · 强力击退尸群',
    manual: '近距离喷出 9 枚弹丸，每一枚都能把感染者轰退；开路与救场首选。',
  },
  {
    id: 'mg', slot: 4, name: '重机枪', short: '重机', en: 'HEAVY MG',
    icon: 'assets/items/icon_mg.png', pickupIcon: 'assets/items/pickup_mg.png',
    unlimited: false, maxAmmo: 260, pickupAmmo: 80,
    damage: 23, fireRate: 11.5, pellets: 1, spread: 0.028, range: 2040,
    pierce: 2, knockback: 56, color: [1.0, 0.8, 0.42], sfx: 'mg',
    bulletSpeed: 3800, bulletLen: 170, bulletW: 9.2, bulletColor: [1.0, 0.82, 0.46],
    desc: '高射速 · 每发贯穿两名敌人',
    manual: '重火力持续扫射；每一发都能贯穿并命中路径上的至多两名敌人。',
  },
  {
    id: 'rocket', slot: 5, name: '火箭筒', short: '火箭', en: 'RPG',
    icon: 'assets/items/icon_rocket.png', pickupIcon: 'assets/items/pickup_rocket.png',
    unlimited: false, maxAmmo: 10, pickupAmmo: 3,
    damage: 150, fireRate: 0.85, pellets: 1, spread: 0.006, range: 2200,
    pierce: 1, knockback: 420, color: [1.0, 0.48, 0.32], sfx: 'rocket_fire',
    projectile: true, projectileSpeed: 660, explosionRadius: 272, splashDamage: 110,
    breaksWalls: true, color2: [1.0, 0.42, 0.22],
    desc: '范围爆炸 · 可炸穿仓库薄墙',
    manual: '火箭弹范围爆炸并炸穿带警示条的仓库薄墙；补给间里藏着弹药与增益。',
  },
  {
    id: 'grenade', slot: 6, name: '破片手雷', short: '手雷', en: 'FRAG GRENADE',
    icon: 'assets/items/icon_grenade.png', pickupIcon: 'assets/items/pickup_grenade.png',
    unlimited: false, maxAmmo: 12, pickupAmmo: 4,
    damage: 185, fireRate: 1.25, pellets: 1, spread: 0.02, range: 960,
    pierce: 1, knockback: 360, color: [0.58, 0.92, 0.48], sfx: 'dash',
    throwable: true, projectileSpeed: 680, fuse: 0.95, explosionRadius: 304, splashDamage: 140,
    breaksWalls: true,
    desc: '抛物线投掷 · 延时大范围爆破',
    manual: '按瞄准方向抛掷手雷，越过低矮障碍并在落地延时后引爆，同样可炸开仓库薄墙。',
  },
  {
    id: 'mine', slot: 7, name: '感应地雷', short: '地雷', en: 'PROX MINE',
    icon: 'assets/items/icon_mine.png', pickupIcon: 'assets/items/pickup_mine.png',
    unlimited: false, maxAmmo: 10, pickupAmmo: 3,
    damage: 220, fireRate: 1.5, pellets: 1, spread: 0.0, range: 120,
    pierce: 1, knockback: 380, color: [1.0, 0.42, 0.36], sfx: 'pickup',
    deployable: true, armTime: 0.45, triggerRadius: 68, explosionRadius: 164, splashDamage: 165,
    breaksWalls: true,
    desc: '脚下布设 · 感染者踩踏触发巨爆',
    manual: '在脚下埋设感应地雷，0.45 秒武装就绪，尸潮经过时自动引爆清场。',
  },
]);

export const WEAPON_BY_ID = Object.fromEntries(WEAPONS.map((w) => [w.id, w]));

/* 敌人：基础值在运行时按波次/难度缩放；level = wave*2 + levelOffset。 */
export const ENEMIES = Object.freeze([
  {
    id: 'walker', name: '泄漏感染者', short: '感染者', en: 'LEAKER',
    hp: 42, speed: 78, radius: 16, hitRadius: 38, damage: 11, score: 100, knockResist: 0.15,
    sprite: 'walker', display: { w: 104, h: 125 }, footFrac: 222 / 240,
    height: 1.93,
    levelOffset: -1, color: [0.96, 0.62, 0.28], blood: 'blood_1',
    desc: '数量最多的基础感染者，行动迟缓但会成群扑来。',
  },
  {
    id: 'hunter', name: '裂爪猎手', short: '猎手', en: 'CLAW HUNTER',
    hp: 28, speed: 126, radius: 13, hitRadius: 32, damage: 8, score: 140, knockResist: 0.05,
    sprite: 'hunter', display: { w: 104, h: 125 }, footFrac: 222 / 240,
    height: 1.93,
    levelOffset: 0, color: [1.0, 0.35, 0.72], blood: 'blood_2', lunge: true,
    desc: '高速突进，从侧翼撕开缺口；优先击杀。',
  },
  {
    id: 'priest', name: '双焰祭司', short: '祭司', en: 'TWINFLAME PRIEST',
    hp: 58, speed: 62, radius: 15, hitRadius: 42, damage: 10, score: 170, knockResist: 0.20,
    sprite: 'priest', display: { w: 108, h: 130 }, footFrac: 222 / 240,
    height: 2.16,
    levelOffset: 1, color: [1.0, 0.42, 0.28], blood: 'blood_2', ranged: true,
    fireRate: 2.25, fireballSpeed: 335, fireballDamage: 12, attackRange: 345,
    desc: '保持距离投掷双焰火球，记得走位躲避。',
  },
  {
    id: 'brute', name: '覆甲搬运工', short: '搬运工', en: 'ARMORED PORTER',
    hp: 150, speed: 54, radius: 22, hitRadius: 58, damage: 18, score: 240, knockResist: 0.65,
    sprite: 'brute', display: { w: 132, h: 158 }, footFrac: 222 / 240,
    height: 2.34,
    levelOffset: 2, color: [0.92, 0.5, 0.25], blood: 'blood_1',
    desc: '重甲厚血、击退抗性高；霰弹也很难推开。',
  },
  {
    id: 'king', name: '猩红狂王', short: '狂王', en: 'CRIMSON KING',
    hp: 1400, speed: 58, radius: 38, hitRadius: 96, damage: 28, score: 2500, knockResist: 0.9,
    sprite: 'king', display: { w: 240, h: 288 }, footFrac: 354 / 384,
    height: 3.72,
    levelOffset: 10, color: [1.0, 0.3, 0.22], blood: 'blood_3', boss: true,
    slamCooldown: 6.5, slamRadius: 155, slamDamage: 26, summonEvery: 0.25,
    desc: '每 5 波现身一次的首领：震地重击并召唤感染者。',
  },
]);

export const ENEMY_BY_ID = Object.fromEntries(ENEMIES.map((e) => [e.id, e]));

/* 限时增益（医疗包/弹药箱是非限时消耗品，不在表内）。 */
export const BUFFS = Object.freeze([
  {
    id: 'damage', name: '伤害强化', short: '伤害', en: 'DAMAGE',
    duration: 12, icon: 'assets/items/pickup_damage.png', color: [1.0, 0.56, 0.3],
    desc: '造成的所有伤害 +50%',
  },
  {
    id: 'rapid', name: '急速射击', short: '射速', en: 'RAPID',
    duration: 10, icon: 'assets/items/pickup_rapid.png', color: [0.45, 0.86, 1.0],
    desc: '射速 +60%',
  },
  {
    id: 'speed', name: '疾跑', short: '疾跑', en: 'SPRINT',
    duration: 12, icon: 'assets/items/pickup_speed.png', color: [0.45, 1.0, 0.72],
    desc: '移动速度 +35%',
  },
  {
    id: 'boost', name: '加速包', short: '加速', en: 'TURBO PACK',
    duration: 10, icon: 'assets/items/pickup_boost.png', color: [0.38, 1.0, 0.88],
    desc: '高频掉落 · 移动速度 +45%',
  },
  {
    id: 'lifesteal', name: '吸血', short: '吸血', en: 'LEECH',
    duration: 12, icon: 'assets/items/pickup_lifesteal.png', color: [1.0, 0.36, 0.48],
    desc: '造成伤害的 15% 回复生命',
  },
  {
    id: 'shield', name: '应急护盾', short: '无敌', en: 'AEGIS',
    duration: 6, icon: 'assets/items/pickup_shield.png', color: [0.48, 0.78, 1.0],
    desc: '6 秒内免疫所有伤害',
  },
]);

export const BUFF_BY_ID = Object.fromEntries(BUFFS.map((b) => [b.id, b]));

export const SUPPLIES = Object.freeze({
  ammo: {
    id: 'ammo', name: '弹药补给', icon: 'assets/items/pickup_ammo.png',
    color: [1.0, 0.78, 0.42], desc: '为所有已拥有的限制弹药武器补充弹药',
  },
  medkit: {
    id: 'medkit', name: '医疗包', icon: 'assets/items/pickup_medkit.png',
    color: [0.5, 1.0, 0.65], heal: 35, desc: '立即回复 35 点生命',
  },
});

/* 掉落权重（普通击杀）。保底逻辑在 game.js。 */
export const DROP_WEIGHTS = Object.freeze([
  { kind: 'ammo', weight: 0.30 },
  { kind: 'boost', weight: 0.24 },
  { kind: 'medkit', weight: 0.14 },
  { kind: 'damage', weight: 0.08 },
  { kind: 'rapid', weight: 0.08 },
  { kind: 'speed', weight: 0.06 },
  { kind: 'lifesteal', weight: 0.05 },
  { kind: 'shield', weight: 0.05 },
]);

export const TIPS = Object.freeze([
  '击杀 4 / 9 / 15 / 22 个感染者会依次掉落霰弹枪、乌兹、重机枪与火箭筒。',
  '带黄黑警示条的仓库薄墙只有火箭能炸开；补给间里有弹药和限时增益。',
  '霰弹枪能把怪群整体轰退；被围住时它比手枪更能救命。',
  '重机枪每一发都能贯穿至多两名敌人——把怪群拉成一条线再开火。',
  '靠近掉落的战利品会自动吸附拾取；武器第一次拾取会立即装备。',
  '按 1–5 或滚动鼠标滚轮切换武器；空格闪避期间短暂无敌。',
]);

/* 固定调色板（供脚本 UI 使用，与 docs/ART_BRIEF.md 对齐）。 */
export const COLORS = Object.freeze({
  bg: [0.055, 0.085, 0.09],
  ink: [0.028, 0.05, 0.056],
  white: [0.95, 0.92, 0.84],
  cream: [0.98, 0.95, 0.87],
  dim: [0.57, 0.66, 0.64],
  faint: [0.36, 0.45, 0.44],
  amber: [1.0, 0.76, 0.35],
  amberHot: [1.0, 0.86, 0.55],
  amberDeep: [0.72, 0.44, 0.18],
  teal: [0.42, 0.86, 0.82],
  tealDim: [0.35, 0.6, 0.58],
  green: [0.42, 0.92, 0.6],
  red: [1.0, 0.34, 0.28],
  redDeep: [0.62, 0.18, 0.16],
  magenta: [1.0, 0.38, 0.68],
  violet: [0.72, 0.56, 1.0],
  darkText: [0.105, 0.075, 0.035],
  shadow: [0.02, 0.03, 0.032],
});

/* ------------------------------------------------------------------ */
/* 波次纯函数                                                          */
/* ------------------------------------------------------------------ */

export function waveCount(wave, diff) {
  return diff.baseCount + (wave - 1) * diff.countStep;
}

export function spawnGapForWave(wave, diff) {
  return Math.max(0.12, diff.spawnGap * Math.pow(diff.gapDecay, wave - 1));
}

export function intermissionForWave(wave, diff) {
  return Math.max(2.2, diff.intermission - diff.interDecay * (wave - 1));
}

/** 第 1 波（首轮）出怪总时长（秒）——“首轮 26 秒，逐波缩短”的来源。 */
export function waveSpawnSeconds(wave, diff) {
  return Math.max(1, Math.round(waveCount(wave, diff) * spawnGapForWave(wave, diff)));
}

export function waveHasBoss(wave) {
  return wave > 0 && wave % GAME.bossEvery === 0;
}

/** 每波构成：返回 { total, count(不含首领), boss, walkers, hunters, priests, brutes }。 */
export function waveComposition(wave, diff) {
  const total = waveCount(wave, diff);
  const boss = waveHasBoss(wave) ? 1 : 0;
  const normals = Math.max(1, total - boss);
  const hunters = wave >= 1 ? Math.round(normals * (wave >= 2 ? 0.20 : 0.12)) : 0;
  const priests = wave >= 2 ? Math.round(normals * 0.10) : 0;
  const brutes = wave >= 3 ? Math.round(normals * 0.10) : 0;
  const walkers = Math.max(0, normals - hunters - priests - brutes);
  return { total, normals, boss, walkers, hunters, priests, brutes };
}

/** 构筑本波出怪队列（已洗牌；boss 不在此队列）。纯函数，rng 为 () => [0,1)。 */
export function buildWaveQueue(wave, diff, rng) {
  const c = waveComposition(wave, diff);
  const q = [];
  for (let i = 0; i < c.walkers; i++) q.push('walker');
  for (let i = 0; i < c.hunters; i++) q.push('hunter');
  for (let i = 0; i < c.priests; i++) q.push('priest');
  for (let i = 0; i < c.brutes; i++) q.push('brute');
  // Fisher-Yates（确定性）
  for (let i = q.length - 1; i > 0; i--) {
    const j = Math.floor(rng() * (i + 1));
    const t = q[i]; q[i] = q[j]; q[j] = t;
  }
  return q;
}

export function enemyLevel(typeId, wave) {
  const e = ENEMY_BY_ID[typeId];
  return Math.max(1, wave * 2 + (e ? e.levelOffset : 0));
}

export function enemyStats(typeId, wave, diff) {
  const base = ENEMY_BY_ID[typeId];
  const hpMul = (1 + 0.11 * (wave - 1)) * diff.hpMul;
  const dmgMul = (1 + 0.05 * (wave - 1)) * diff.dmgMul;
  const speedMul = Math.min(1.25, diff.speedMul * (1 + 0.012 * (wave - 1)));
  const scoreMul = diff.scoreMul * (1 + 0.12 * (wave - 1));
  return {
    hp: Math.round(base.hp * hpMul),
    damage: Math.max(1, Math.round(base.damage * dmgMul)),
    speed: base.speed * speedMul,
    score: Math.round(base.score * scoreMul),
    level: enemyLevel(typeId, wave),
  };
}

export function waveClearBonus(wave, diff) {
  return Math.round((280 + 120 * wave) * diff.scoreMul);
}

export function difficultyBlurbLine(diff, bestScore) {
  const best = bestScore > 0 ? `最高 ${fmtInt(bestScore)} 分` : '尚无最高分';
  return `首波 ${waveCount(1, diff)} 个敌人 · 首轮 ${waveSpawnSeconds(1, diff)} 秒，逐波缩短 · ${best}`;
}

export function fmtInt(n) {
  let s = String(Math.max(0, Math.round(n)));
  let out = '';
  while (s.length > 3) {
    out = ',' + s.slice(-3) + out;
    s = s.slice(0, -3);
  }
  return s + out;
}

export function fmtTime(sec) {
  const t = Math.max(0, Math.floor(sec));
  const m = Math.floor(t / 60);
  const s = t % 60;
  return (m < 10 ? '0' : '') + m + ':' + (s < 10 ? '0' : '') + s;
}

export function ownerDefaultWeaponLoadout() {
  return ['pistol'];
}
