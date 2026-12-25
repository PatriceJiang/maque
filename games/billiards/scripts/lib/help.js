/* 操作说明 / 规则面板（菜单与对局共用）。显示时由调用方隐藏自己的主 UI。 */
import { ASSETS, COLORS } from '../gen/config.js';
import { label, labelCentered, sprite, setNodeActive } from './ui.js';

function c(name) { return COLORS[name].srgb; }

export function createHelpOverlay() {
  const ids = [];
  const add = (id) => { ids.push(id); return id; };
  const white = c('ui_text'), dim = c('ui_dim'), gold = c('ui_gold'), teal = c('ui_teal');

  add(sprite(640, 360, 1280, 720, null, [0.008, 0.016, 0.022], 0.74));
  add(sprite(640, 360, 900, 596, ASSETS.helpPanel, [1, 1, 1], 1.0));
  add(label(250, 604, 36, '操作说明  ·  HOW TO PLAY', gold, { shadow: 2 }));
  add(sprite(640, 584, 780, 1.5, null, teal, 0.32));

  add(label(250, 546, 22, '操作', teal, {}));
  const controls = [
    ['移动鼠标 / 拖拽', '瞄准'],
    ['按住左键', '蓄力，松开击球'],
    ['A / D  或  ← / →', '微调角度'],
    ['按住空格', '蓄力，松开击球'],
    ['V', '切换转播 / 杆后视角'],
    ['M  ·  R  ·  Esc', '静音 · 重开 · 返回菜单'],
    ['H', '打开 / 关闭本页'],
  ];
  for (let i = 0; i < controls.length; ++i) {
    const y = 506 - i * 36;
    add(label(252, y, 18, controls[i][0], white, {}));
    add(label(398, y, 18, controls[i][1], dim, {}));
  }

  add(label(250, 246, 18, '小贴士', teal, {}));
  const tips = [
    '· 力度 35%–60% 适合中短距离进球；开球用大力度。',
    '· 按 V 切到杆后视角，方向随球杆转动，更直观。',
    '· 白球落袋后重摆回开球点，被占时自动找空位。',
  ];
  for (let i = 0; i < tips.length; ++i) add(label(250, 220 - i * 25, 15, tips[i], dim, {}));

  add(sprite(598, 362, 1.4, 430, null, teal, 0.25));

  add(label(630, 546, 22, '规则（简版 8 球）', teal, {}));
  const rules = [
    '· 开球后球台开放；此后首次合法进球确定花色。',
    '   实心 1–7 / 条纹 9–15；同时进两组取多者，',
    '   相同则取先进袋的球。',
    '· 进本组球可继续击球；未进球换对手。',
    '· 犯规：白球落袋、空杆、先碰非目标球或 8 号、',
    '   碰球后无球碰库且无球落袋。',
    '· 犯规后换对手；白球落袋则重摆回开球点。',
    '· 清完本组后合法打进 8 号球获胜；提前打进 8 号',
    '   或打 8 号时犯规判负。',
    '· 开球时打进 8 号：重摆 8 号球，不判负。',
  ];
  for (let i = 0; i < rules.length; ++i) {
    add(label(630, 506 - i * 27, 17, rules[i], i % 4 === 0 || i === 9 ? white : dim, {}));
  }
  add(labelCentered(640, 96, 16, '按 H / Esc 或点击任意位置关闭', dim, 900, {}));

  function setActive(on) {
    for (let i = 0; i < ids.length; ++i) setNodeActive(ids[i], on);
  }
  setActive(false);
  return { ids, setActive };
}
