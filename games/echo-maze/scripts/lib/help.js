/* 回声盲道 · 操作说明覆盖层（菜单与对局共用）。创建后默认隐藏；标签全部最后创建，
 * 因此位于面板与暗幕之上。打开时调用方需隐藏底层页面标签（引擎按 精灵 < 文字 排序）。 */
import { label, labelCentered, labelRight, sprite, setNodesActive } from './ui.js';

export function createHelpOverlay(C) {
  const col = C.COLORS, assets = C.ASSETS;
  const touch = env('MAQUE_TOUCH_UI') === '1';
  const white = [1, 1, 1];
  const ids = [];
  const add = (id) => { ids.push(id); return id; };

  /* 触屏模式：面板整体上移并压缩行距，避开 Android 底部场景栏（约 240 世界像素高）。 */
  const panelY = touch ? 470 : 360;
  const panelH = touch ? 480 : 540;
  add(sprite(640, 360, 1280, 720, null, [0.0, 0.0, 0.0], 0.88));
  add(sprite(640, panelY, 760, panelH, assets.helpPanel, white, 1.0));
  add(label(290, touch ? 632 : 558, touch ? 32 : 36, '操作说明', col.gold, { shadow: 2 }));
  add(labelRight(990, touch ? 638 : 566, touch ? 12 : 14, 'HOW TO LISTEN', col.dim, 300, {}));

  const rows = [
    ['移动', touch ? '左下方向按钮：左转 / 前进 / 右转 / 左移 / 后退 / 右移' : 'W / S 前进后退 · A / D 左右平移 · Q / E 或 ← / → 转身'],
    ['探测', touch ? '按住右下角大按钮蓄力，松开敲击地板；这是你唯一感知场景的方式' : '按住 空格 或 鼠标左键蓄力，松开敲击地板；这是你唯一感知场景的方式'],
    ['力度', '轻敲听近墙 · 中敲探走廊 · 重敲听远处与门 / 钥匙（力度条分 轻 / 中 / 重 三段）'],
    ['回声', '墙越近回声越响、越早；混凝土闷，木板暖，金属亮，玻璃脆，织物轻'],
    ['地标', '出口门是一记低沉的「咚」，钥匙是清脆的「叮—铃」；够重才听得远'],
    ['任务', '寄存间：找到出口 · 旧物仓：先找钥匙，再找出口 · 车库：找到出口'],
    ['听觉', touch ? '建议戴耳机；转动身体可分辨前后；画面不会给地图，只给状态' : '建议戴耳机；左右转头可分辨前后；画面不会给地图，只给状态'],
    ['按键', touch ? '顶部按钮：帮助 / 声音 / 调试 / 重开；Android 底部 Home 返回场景列表' : 'M 静音 · H 帮助 · V 调试视角 · R 重开 · Esc 返回菜单 · 结算 Enter / N'],
  ];
  let y = touch ? 582 : 500;
  const step = touch ? 37 : 43;
  for (const [head, body] of rows) {
    add(label(300, y, 16, head, col.teal, {}));
    add(label(388, y, 16, body, col.text, { alpha: 0.92 }));
    y -= step;
  }
  add(labelCentered(640, touch ? 266 : 128, touch ? 12 : 14,
    touch ? '点击任意处关闭' : '按 H / Esc / Enter 或点击任意处关闭', col.dim, 620, {}));

  setNodesActive(ids, false);
  return {
    ids,
    setActive(on) { setNodesActive(ids, on); },
  };
}
