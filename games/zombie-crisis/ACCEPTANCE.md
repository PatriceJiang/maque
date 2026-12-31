# 《僵尸危机》验收单 · v2.0（3D 大世界版）

> 目标：在 `games/zombie-crisis/` 交付一款可独立运行的 maque 俯视角方块人生存射击游戏。
> 本版相对 v1.0 的主要变更：**实时 3D 场景与 3D 体素角色**、**4×4 货场大世界 9600×6400**、**紧凑 HUD（约 −25%）**、**更大的弹道/弹体**、**纯色硬边进度条**、**卡死/残敌修复**。

## 1. 交付物

- 独立游戏包：`maque.package.json`（`game.zombie-crisis@1.0.0`, api 1, js）+ `menu.scn` + `game.scn` + ESM 脚本 + 程序化美术/音频/3D 资源。
- 运行平台：Windows 桌面 `maque_player`（1280×720 设计分辨率，窗口可缩放），WebGPU 渲染；无引擎 C++ 改动，统一宿主。
- 类型：俯视角生存射击（夜间物流园 03 号仓），全中文界面，键鼠操作。
- 画面：战斗场景与角色为引擎内实时 3D；菜单为 2D key art + 同源体素角色精灵；HUD/弹道/特效为投影 2D 覆盖层。
- 音频与存档：26 条程序化 WAV（48 kHz/16-bit）与无缝环境音；本地最高分/最高波次持久化（`storage`）。
- 文档与验收：`README.md`、`ACCEPTANCE.md`、`docs/ART_BRIEF.md`、`reports/audio.md`、`reports/verify.md`、`verify.ps1`、`tests/`（35 项）、`sims/`、`shots/`、`tools/`。

## 2. 核心循环

`主菜单选择难度 → 进入 4×4 夜间物流园 → WASD 走位、鼠标瞄准、左键射击 → 击杀感染者掉落武器/弹药/增益 → 自动吸附拾取、切换武器 → 每波更多敌人、波次间隔更短 → 第 5/10/… 波首领 → 阵亡结算 → R 重开 / Esc 或 B 回主菜单`。

## 3. 规则与数值（单一来源：`scripts/data.js` + `config/world.json`）

- 玩家：100 生命；移速 232 px/s；空格闪避（0.17s 位移、0.30s 无敌、1.55s 冷却）；受击 0.42s 无敌。
- 初始武器：守夜手枪（无限弹药，26 伤害 / 4.6 发每秒）。
- 掉落武器：防暴霰弹枪（9 弹丸、强击退 122）、乌兹冲锋枪（11 发/秒）、重机枪（**每发最多命中两名敌人**，pierce=2）、火箭筒（150 直击 + 110 溅射 / 半径 128、**可炸穿仓库薄墙**，普通子弹无效）。
- 掉落增益：医疗包（+35 HP）、弹药补给、伤害强化（+50%，12s）、急速射击（+60%，10s）、疾跑（+35%，12s）、吸血（15%，12s）、应急护盾（无敌 6s）。
- 武器获取：击杀里程碑 4/9/15/22 必掉霰弹/乌兹/重机枪/火箭筒，首次拾取立即装备；每波清场补给；弹药/医疗/增益按权重与保底掉落（7 杀未掉弹药则下次必掉弹药；HP<42 更易掉医疗包）；掉落上限 28、26s 消失。
- 敌人：泄漏感染者（基础）、裂爪猎手（高速扑击）、双焰祭司（远程双焰火球）、覆甲搬运工（重甲高击退抗性）、猩红狂王（第 5/10/… 波首领：震地重击半径 155、召唤感染者、半血狂暴）。
- 波次：第 N 波数量 = 首波数 + (N−1)×递增；出怪间隔逐波 ×0.9（下限 0.12s）；波间倒计时逐波 −0.4s（下限 2.2s）；每 5 波首领占 1 名额；同屏存活上限 88。
- 难度四档（入门/进阶/专家/噩梦）：首波 18/32/48/82，递增 +6/+9/+12/+16，首轮出怪间隔 0.80/0.62/0.50/0.32s，波间 7.0/6.0/5.0/4.0s；噩梦首轮 82 个约 26 秒出完。
- 得分：击杀基础分 × 连杀倍率（2.6s 窗口、每杀 +0.12、上限 ×4.0）+ 清波奖励；记录最高分/最高波次。
- 场景交互：每块货场 3 段可破坏墙（正面警示薄墙 + 两段补给间隔墙，共 48 段），仅火箭爆炸可摧毁；炸穿后形成新通路/碎石堆并进入补给间；每块 5 件补给间掉落 + 2 件入口缓存，按货场懒加载（初始 7 件）。
- 世界：4×4 × (2400×1600) = 9600×6400；起始货场 (1,1)，玩家初始 (3860,2480)；跨货场只能走道路闸口（y 710..1120）与巷口闸门（x 1048..1184）；相邻货场栅栏外侧夹缝在碰撞层封闭。

## 4. 视觉与交互

- **3D 战斗场景**：`game.scn` 使用正交 `Camera3D`（俯角 55°、ortho_height 7.2）+ 冷主光/暖补光 + 夜间环境色，ACES 色调映射、4× MSAA；地面（`ground.mesh` + `ground_tile.png` 24×16m UV 1:1）、货场静态道具/仓库剖面/货架/集装箱/货车/拖车/调度中心/叉车/发电机/围栏/灯柱（`tile_props.mesh`）、可破坏墙与碎石均为实时 3D mesh；视口内货场按需激活，共 16 块独立 3D tile。
- **3D 角色与弹体**：主角、感染者、猎手、祭司、搬运工、狂王为 Minecraft 风体素 3D mesh（`char_*.mesh.json`，脚底原点/面朝 +Z/米制），带朝向、行走起伏、闪避前倾、护盾放大、受击闪白；火箭与火球为 3D 弹体（旋转/浮动/拖尾）；11 种掉落物为 3D mesh（旋转+浮动+发光+投影标签）。8 方向精灵仅用于菜单/图鉴/美术总览。
- **2D 投影层**：加粗曳光弹道（手枪/冲锋枪 ~5px、重机枪 6.2px、霰弹 5 条 4px）、枪口焰、爆炸/冲击环、粒子、血迹/焦痕贴花、伤害数字、敌人头顶血条与名称、拾取标签、准星。
- **紧凑 HUD**：左上 272×96、右上 272×96、中上 168×30（首领条 360×10）、左下生命条 396×52 + 武器卡 396×84、底部增益胶囊 76×24、右下小地图 172×124（`minimap_world.png` 480×320 全图）；整体较 v1 缩小约 25%，暗角 0.42；**进度条为纯色硬边填充（`hudBar` + `white.png`），无拉伸/模糊**。
- **菜单/手册**：`menu.scn` 主菜单（park_bg + 4 体素精灵 + 标题字标 + 开始生存 CTA + 四档难度 + 音量滑条/静音 + 守夜档案 + 手册入口）；`H`/点击打开操作手册覆盖层（操作、5 武器、5 怪物、掉落增益、提示）；音量条为 `white.png` 纯色硬边矩形拼装，无旧 bar 贴图。
- **交互**：WASD/方向键移动，鼠标瞄准/左键开火，空格闪避，1–5/滚轮切枪，P/Esc/H 暂停，M 静音，R 重开，B 回菜单；菜单支持 Enter/Space 开始、←→/AD 难度、1–4 直选、↑↓ 音量、H 手册、M 静音、Esc 关手册/退出、鼠标点击/拖动。
- 参考图：`docs/reference_combat.png`、`docs/reference_menu.png`。

## 5. 结构约束与性能

- 页面 = 独立根场景：`menu.scn`（2D UI + 手册）与 `game.scn`（3D 场景 + 脚本）。
- 世界布局单一来源：`config/world.json` → `tools/gen_map.py` → `scripts/gen/world.js`（`tests/world.test.mjs` 校验同步）；单块 2400×1600，`repeatX/Y=4`，派生 9600×6400。
- 数值单一来源：`scripts/data.js` 供菜单、战斗、图鉴、测试共用。
- 确定性：固定步长；自有 PRNG（`mulberry32`）；不使用 `Math.random`/墙钟；同 env 两次回放状态哈希一致（`MAQUE_ZC_SEED`）。
- 3D 资源程序化生成：`tools/gen_3d_assets.py`（地面/道具/6 角色/墙/碎石/11 掉落/2 弹体）；`gen_map.py`、`gen_ui.py`、`gen_characters.py`、`gen_fx.py`、`gen_audio.py` 均可确定性重跑并有 `--check`（音频/角色/FX/地图）。
- 性能：空间哈希（256px）碰撞/命中/LOS；局部流场（2688×2400，cell 48，margin 4，保守障碍栅格化；0.9s 或位移 >132px 重算；阻断回退直线追击；贴墙 blocked 格退出方向避开障碍）；投射物/拾取/标签节流。验收预算：1280×720 噩梦 bot+god 平均帧耗时 ≤18ms、逻辑 ≤?（按 verify 采样）；实测 headless 约 80–110 FPS、logic ~2.5–9ms、render ~7–11ms、3d_draws ~20–45、tris ~2.3–3 万、VRAM ~36 MB。

## 6. 验证方式

- `node --test games/zombie-crisis/tests/*.test.mjs`：35 项纯逻辑单测（数据不变量、难度/波次、武器表、掉落里程碑、射线贯穿、击退、流场绕墙/阻断/保守栅格/破墙重算/贴墙 fallback 回归、世界配置同步/出生点合法性/平铺一致性）。
- `MAQUE_ZC_TEST=weapons`：7 项机制同步自检（`mg_pierce_two`、`shotgun_knockback`、`bullet_cannot_break_wall`、`rocket_breaks_wall`、`rocket_splash_kill`、`rocket_wall_precision`、`damage_buff`）。
- `powershell -NoProfile -ExecutionPolicy Bypass -File games\zombie-crisis\verify.ps1`：一条命令端到端验收（菜单鼠标/键盘/Enter 流程；WASD/闪避/暂停/切枪/静音；鼠标开火火箭破墙、重机枪命中；自然掉落与拾取；波次推进与清场；首领波；确定性哈希；阵亡结算/R 重开/暂停/回菜单/存储；性能采样；关键帧截图与 contact sheet；生成 `reports/verify.md`）。可选 `-SkipShots`、`-KeepTmp`。
- 长跑回归：easy bot+god 4000 帧 → 波次 1/2 清场并进入 3；normal wave5 bot+god+all+prefer=mg 2600–4200 帧 → boss_spawn/summon/enrage/slam/down → wave_clear 5 → wave_start 6 → wave_clear 6；无残敌卡死；自然掉落 shotgun/uzi/mg/rocket 均拾取。
- 关键帧截图（`shots/`）：`menu.png`、`menu_manual.png`、`combat.png`、`rocket_wall.png`、`boss.png`（帧 900，狂王清晰可见）、`verify_boss.png`（帧 2000，狂暴/召唤阶段）、`pause.png`、`gameover.png`、`verify_gameover.png`、`contact_sheet.png`（3×3）；美术总览 `art_map.png`、`art_characters.png`、`art_fx.png`、`art_ui.png`。
- **最终验收结果（最新落盘）**：`verify.ps1` **PASS — 32 / 32**，单测 **35 / 35**，武器自检 7/7；噩梦 bot+god 性能采样平均帧耗时 **4.41 ms**（logic 2.45 / render 1.96；draws 34.9，3d 26.8；tris 23,215；折合约 227 FPS），预算 ≤18 ms。4000 帧 easy 自然掉落 shotgun/uzi/mg/rocket 全拾取并清完第 1、2 波进入第 3 波；2600 帧首领流程 spawn→slam→summon×3→enrage→down→wave_clear 5→wave_start 6 全通过；同 env 两次 hash@480 均为 `60f0426a`；临时 file:// 存档跨进程读回 `bestScore=50313 / bestWave=12`。详见 `reports/verify.md`。

## 7. 非目标

- 不做联网/多人/排行榜/手柄/触屏专项/多语言。
- 不做迷雾/可驾驶车辆/建造系统/多地图与剧情战役；固定模块化货场 + 无限波次。
- 不做自由视角 3D 或模型动画骨骼；固定俯角正交 3D + 程序化位姿/体素模型。
- 不在本版验收 Web/WASM 与移动端；仅 Windows `maque_player`。

## 8. 验收清单

- [x] 菜单可开始、切难度、开手册、调音量、静音；状态与最高分正确显示。（verify #3–5、#2 存储跨进程）
- [x] 移动/瞄准/开火/闪避/切枪/暂停/重开/回菜单全链路可用。（verify #6–12、#17–20）
- [x] 手枪无限弹药；四把掉落武器与全部增益可用且数值正确。（weapons 自检 + 自然掉落 4000 帧 + data 单测）
- [x] 霰弹击退、重机枪贯穿 2 人、火箭炸墙三个招牌机制通过自动化断言。（`MAQUE_ZC_TEST=weapons` 7/7 PASS）
- [x] 波次数量递增、间隔缩短；第 5 波首领出场并可击杀；阵亡结算正确。（easy 4000 帧：18/24/30、gap 0.800/0.720/0.648、inter 7.00/6.60/6.20；boss 2600 帧全事件；gameover→R→P→B）
- [x] 世界碰撞与可破坏墙一致；4×4 大世界栅栏/闸口/夹缝封闭正确；玩家与敌人不会穿墙或卡死。（world/flow 单测；保守流场 + clear-exit fallback；4000 帧与 4200 帧无残敌）
- [x] 战斗场景、角色、掉落物、火箭/火球为实时 3D mesh；HUD 紧凑且进度条硬边；小地图显示全 9600×6400。（`game.scn` 3D 相机/灯光 + `assets/models` + 截图人工复核）
- [x] 关键帧截图无错位、无穿帮；无临时/probe 文件入库。（见 `shots/` 10 张交付图 + 4 张美术总览；probe/dev 已清理）
- [x] 同种子确定性一致；性能满足预算（平均帧耗时 ≤18ms）。（hash@480 两次 `60f0426a`；平均 4.41ms）
- [x] README、验收单、测试钩子与当前实现一致；`reports/verify.md` 最终全 PASS。（PASS 32/32，单测 35/35）
