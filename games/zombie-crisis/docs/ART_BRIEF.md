# 《僵尸危机》美术与音频契约

> 注（v2.0 现状）：本文件是美术/音频资源的生成契约（初版）。最终版本已将战斗场景与角色升级为引擎实时 3D、世界扩展为 4×4 货场 9600×6400；下文定义的 2D 角色精灵/地图/UI/FX 仍用于主菜单、图鉴、UI、投影特效与 2D 回退。现行玩法、3D 架构与验收口径以 [`README.md`](../README.md) 和 [`ACCEPTANCE.md`](../ACCEPTANCE.md) 为准。

> 所有资源均由 `tools/` 下脚本程序化生成（Pillow / numpy / wave），固定随机种子，可重复生成。
> 风格：**夜间物流园 · 方块人 · 硬朗暖琥珀 + 冷青绿对比**。环境压暗、角色/掉落/UI 提亮，保证 1280×720 下 40+ 敌人仍能一眼读数。

## 0. 调色板（sRGB）

| 用途 | 色值 |
|---|---|
| 深夜沥青/背景 | `#182729` / `#223638` / `#2c4647` |
| 路面高光/冷青 | `#5e8f8c` / `#9bd6cf` |
| 灯光暖琥珀 | `#f1b45a` / `#ffd48a` / `#b66e2c` |
| 主 UI 文字 | `#f2ead8`（暖白）、`#ffc25a`（琥珀强调）、`#ff5a4a`（警示红） |
| 生存者 | 橄榄绿/深青外套 + 琥珀反光条 + 深色裤靴，肤色暖 |
| 泄漏感染者 | 灰绿工装、荧光黄绿眼、脏污 |
| 裂爪猎手 | 紫红/品红、长爪、镰刀状前臂 |
| 双焰祭司 | 暗红袍 + 橙黄火焰双持、发光余烬 |
| 覆甲搬运工 | 橄榄重甲 + 橙色护肩/货箱甲片、厚重 |
| 猩红狂王 | 深红巨躯 + 暗金王冠/骨刺 + 熔橙核心 |

## 1. 世界坐标与布局

- 设计分辨率 1280×720；世界 2400×1600（屏幕坐标：x 向右、y 向下）。
- 唯一布局源：`config/world.json`；由 `tools/gen_map.py` 生成 `assets/map/park_bg.png`、`assets/map/minimap.png` 与 `scripts/gen/world.js`。
- `park_bg.png` 必须严格按布局绘制：道路、仓库剖面、调度中心、货车、货架、集装箱、围栏和灯位都要与 `config/world.json` 的 `solids` / `warehouse` / `breakables` / `lamps` 对齐。
- `solids` 的地面占位须与碰撞矩形一致（可向上多出 10–20px 表现高度，但底部/左右脚点不得偏移）。
- **不要烘焙**：可破坏薄墙（由 `assets/map/wall_thin_*.png` 运行时覆盖）、拾取物、角色、敌人、血条、文字、特效。
- 可破坏墙位置底层画成“地面接缝 + 少量碎石/警示线”，被炸开后叠加 `rubble_*.png` 自然衔接。
- 场景细节建议：黄色虚线中线、车道箭头、轮胎印、裂缝、积水反光、油渍、纸屑、杂草、井盖、斑马线；仓库内货架/托盘/工作灯/“03”喷字/补给间标识；调度中心屋顶空调机/招牌；集装箱波纹与编号；围栏铁丝网；路灯光池。
- 画面基准亮度：沥青中间调约 `#263c3e`，不要黑成一片；角色/道具放在上面必须清晰。

## 2. 美术 A（场景 + UI）

输出目录：
- `games/zombie-crisis/assets/map/`
- `games/zombie-crisis/assets/ui/`
- 生成器：`tools/gen_map.py`、`tools/gen_ui.py`（自包含，可重跑；读取 `config/world.json`）
- 预览：`shots/art_map.png`、`shots/art_ui.png`

### 2.1 地图

| 文件 | 尺寸 | 说明 |
|---|---|---|
| `assets/map/park_bg.png` | 2400×1600 RGB 不透明 | 主背景，见上节 |
| `assets/map/minimap.png` | 240×160 RGB | 简化俯视小地图：道路、仓库、建筑/障碍、围栏；暗色低对比，供 HUD 叠加动态点位 |
| `assets/map/wall_thin_h.png` | 360×96 RGBA | 横向仓库薄墙（裂纹混凝土 + 黄黑警示条 + 可破坏暗示）；居中缩放覆盖 164×40 碰撞墙（显示约 176×48） |
| `assets/map/wall_thin_v.png` | 96×440 RGBA | 纵向仓库薄墙；居中缩放覆盖 36×205 碰撞墙（显示约 48×218） |
| `assets/map/rubble_h.png` | 200×80 RGBA | 横向墙炸毁后的碎石/钢筋/焦痕贴地贴花 |
| `assets/map/rubble_v.png` | 80×200 RGBA | 纵向墙炸毁贴花 |
| `assets/map/lamp_glow.png` | 256×256 RGBA | 暖色径向光晕（中心亮、边缘 0 alpha），用于路灯光池叠加与闪烁 |
| `assets/map/fog.png` | 512×256 RGBA | 柔和可平铺夜雾；低 alpha，用于环境漂移 |

可破坏墙位置（来自 world.json，`breakables`）：
- `wall_wh_front`: 横墙 x=1996..2160, y=610..650（仓库正面右侧、补给间外墙）
- `wall_wh_mid1`: 竖墙 x=1960..1996, y=200..405
- `wall_wh_mid2`: 竖墙 x=1960..1996, y=405..610

### 2.2 UI（九宫格/贴图）

统一：圆角 8–12px；深色面板 `#0b1518`（alpha≈0.94）+ 1.5px 边框 `#2e4a4c` + 顶部微高光；琥珀主按钮 `#f0b04a→#e0932f` 渐变 + 暖白高光 + 深色投影；禁止使用大面积纯黑。

| 文件 | 尺寸 | 说明 |
|---|---|---|
| `assets/ui/panel.png` | 64×64 RGBA 九宫格 margin=14 | 深色主面板 |
| `assets/ui/panel_light.png` | 64×64 RGBA margin=14 | 稍亮青黑面板（卡片、HUD 子面板） |
| `assets/ui/button_amber.png` | 64×64 RGBA margin=12 | 主按钮常态（琥珀渐变） |
| `assets/ui/button_amber_hover.png` | 64×64 RGBA margin=12 | 主按钮悬停（更亮） |
| `assets/ui/button_dark.png` | 64×64 RGBA margin=12 | 次按钮常态 |
| `assets/ui/button_dark_hover.png` | 64×64 RGBA margin=12 | 次按钮悬停 |
| `assets/ui/button_ghost.png` | 64×64 RGBA margin=12 | 幽灵按钮（半透明深底 + 细边） |
| `assets/ui/button_ghost_hover.png` | 64×64 RGBA margin=12 | 幽灵按钮悬停 |
| `assets/ui/pill.png` | 64×40 RGBA margin=10 | 难度未选中胶囊（深底/细边） |
| `assets/ui/pill_on.png` | 64×40 RGBA margin=10 | 难度选中胶囊（暗琥珀底 + 亮琥珀边） |
| `assets/ui/bar_bg.png` | 16×16 RGBA | 进度条底槽（深色圆角） |
| `assets/ui/bar_fill.png` | 16×16 RGBA | 进度条填充（**纯白**圆角，运行时用 modulate 上色） |
| `assets/ui/white.png` | 8×8 RGBA | 纯白不透明像素（运行时用 modulate 做色块/遮罩/小地图点） |
| `assets/ui/slot.png` | 64×64 RGBA margin=10 | 武器槽/卡片底（比面板稍亮） |
| `assets/ui/keycap.png` | 36×36 RGBA margin=10 | 键帽小底（深色、底部厚边） |
| `assets/ui/hazard_strip.png` | 512×16 RGBA | 黄黑警示条（可横向拉伸/分段） |
| `assets/ui/crosshair.png` | 40×40 RGBA | 准星：暖白四段 + 中心点 + 外圈细环（透明底） |
| `assets/ui/crosshair_red.png` | 40×40 RGBA | 同上，红色（瞄准敌人时） |
| `assets/ui/vignette.png` | 1280×720 RGBA | 四周暗角（中心透明，边缘黑 alpha≈0.55） |
| `assets/ui/vignette_red.png` | 1280×720 RGBA | 受击红晕（中心透明，边缘红 alpha≈0.8） |
| `assets/ui/menu_grade.png` | 1280×720 RGBA | 菜单压暗层：左侧 x<520 深黑青 alpha≈0.92，向右渐隐至 0.15，叠加暗角/底部压暗 |
| `assets/ui/title_logo.png` | 约 760×200 RGBA | 标题字标「僵尸危机」+ 小字 `ZOMBIE CRISIS`：粗重、琥珀/暖白渐变、深色描边、轻微血迹/刮痕；透明底；必须可读 |

菜单端使用方式：`park_bg.png` 作为可平移背景（露出仓库/道路区域）+ `menu_grade.png` + 角色精灵 + 标题字标 + 面板/按钮。`title_logo.png` 如不理想可回退文本标题，但请尽量完成。

## 3. 美术 B（角色 + 道具 + 特效）

输出目录：
- `games/zombie-crisis/assets/characters/`
- `games/zombie-crisis/assets/items/`
- `games/zombie-crisis/assets/fx/`
- 生成器：`tools/gen_characters.py`、`tools/gen_fx.py`（自包含、确定性）
- 预览：`shots/art_characters.png`、`shots/art_fx.png`

### 3.1 角色 8 方向

方向顺序（文件下标）：`0=E 右`、`1=SE 右下`、`2=S 下`、`3=SW 左下`、`4=W 左`、`5=NW 左上`、`6=N 上`、`7=NE 右上`。
**角色造型要求（用户明确）**：统一为《我的世界》Minecraft 风格的体素方块人 —— 方形大头、方块躯干、独立的长方体手臂与双腿、像素化方块贴图（约 16×16 像素纹理感）、硬边立方体、方眼/方嘴等块状面部特征与粗像素装备；不要圆润、写实或卡通比例的人体。建议自写轻量体素软件渲染器：同一套方块模型绕 Y 轴旋转 8 个方向（正交相机 + 俯角约 35–45° + 方向光 + 轮廓描边/环境遮蔽 + 脚下软阴影），16×16 像素纹理贴到方块面；必须保持 8 方向轮廓一致、脚底位置固定。

| 文件 | 单帧尺寸 | 脚底锚点（图内像素，自左上） | 引擎显示 | 说明 |
|---|---|---|---|---|
| `survivor_0..7.png` | 200×240 | (100, 222) | ≈110×132 | 夜班幸存者：深青/橄榄夹克、琥珀反光条、背包、手电/手枪；轮廓利落 |
| `walker_0..7.png` | 200×240 | (100, 222) | ≈104×125 | 泄漏感染者：绿灰工装、歪安全帽、荧光眼、前倾 |
| `hunter_0..7.png` | 200×240 | (100, 222) | ≈104×125 | 裂爪猎手：紫红瘦长、双爪前伸、亮品红眼 |
| `priest_0..7.png` | 200×240 | (100, 222) | ≈108×130 | 双焰祭司：暗红长袍/兜帽、双手托橙黄火焰、余烬 |
| `brute_0..7.png` | 200×240 | (100, 222) | ≈132×158 | 覆甲搬运工：宽肩重甲、橙色护肩、货箱甲片、沉重 |
| `king_0..7.png` | 320×384 | (160, 354) | ≈240×288 | 猩红狂王：巨躯、暗金王冠/骨刺、熔橙胸核、巨型斩刀前臂 |
| `portrait_survivor.png` | 128×128 | — | ≈72×72 | 幸存者胸像（HUD 用），暖光轮廓 |

要求：透明底；脚底有柔和接触阴影；角色不得超出画布；边缘清晰（可导出 2× 后缩小抗锯齿）；不同敌人靠轮廓/配色/发光件即可在 100px 高度分辨。

### 3.2 道具图标

| 文件 | 尺寸 | 说明 |
|---|---|---|
| `assets/items/pickup_uzi.png` | 72×72 RGBA | 乌兹冲锋枪掉落图标（斜向/带微光，不要底框，游戏另加光晕） |
| `assets/items/pickup_shotgun.png` | 72×72 RGBA | 防暴霰弹枪 |
| `assets/items/pickup_mg.png` | 72×72 RGBA | 重机枪 |
| `assets/items/pickup_rocket.png` | 72×72 RGBA | 火箭筒 |
| `assets/items/pickup_ammo.png` | 64×64 RGBA | 弹药箱（琥珀标记） |
| `assets/items/pickup_medkit.png` | 64×64 RGBA | 医疗包（绿/白十字） |
| `assets/items/pickup_damage.png` | 64×64 RGBA | 伤害强化（橙红利刃/爆裂箭头） |
| `assets/items/pickup_rapid.png` | 64×64 RGBA | 急速射击（青蓝闪电/弹链） |
| `assets/items/pickup_speed.png` | 64×64 RGBA | 疾跑（青绿迅捷羽/靴） |
| `assets/items/pickup_lifesteal.png` | 64×64 RGBA | 吸血（猩红血滴/心） |
| `assets/items/pickup_shield.png` | 64×64 RGBA | 应急护盾（蓝色盾牌） |
| `assets/items/icon_pistol.png` | 128×56 RGBA | 手枪侧视剪影（HUD/手册） |
| `assets/items/icon_uzi.png` | 128×56 RGBA | 乌兹侧视 |
| `assets/items/icon_shotgun.png` | 128×56 RGBA | 霰弹枪侧视 |
| `assets/items/icon_mg.png` | 128×56 RGBA | 重机枪侧视 |
| `assets/items/icon_rocket.png` | 128×56 RGBA | 火箭筒侧视 |

### 3.3 特效

| 文件 | 尺寸 | 说明 |
|---|---|---|
| `assets/fx/glow_amber.png` / `glow_cyan.png` / `glow_red.png` / `glow_green.png` / `glow_purple.png` | 128×128 RGBA | 径向辉光（透明边缘），用于掉落、枪口、爆炸、增益 |
| `assets/fx/glow_white.png` | 64×64 RGBA | 白色柔光点 |
| `assets/fx/muzzle_flash.png` | 96×64 RGBA | 枪口焰（朝右），暖白→琥珀 |
| `assets/fx/rocket.png` | 64×24 RGBA | 朝右的小火箭弹体 + 尾焰 |
| `assets/fx/fireball.png` | 40×40 RGBA | 双焰祭司橙红火球（带拖尾感） |
| `assets/fx/blood_1.png` / `blood_2.png` / `blood_3.png` | 96×72 RGBA | 地面血渍/喷溅（暗红/品红），可旋转/缩放 |
| `assets/fx/scorch.png` | 180×180 RGBA | 爆炸焦痕贴地 |
| `assets/fx/ring.png` | 128×128 RGBA | 细冲击环（白/透明），用于爆炸与冲击波 |
| `assets/fx/particle.png` | 12×12 RGBA | 柔边白色粒子点 |
| `assets/fx/smoke.png` | 64×64 RGBA | 柔烟雾团 |
| `assets/fx/spark.png` | 16×16 RGBA | 火花十字/短线 |
| `assets/fx/shield_ring.png` | 96×96 RGBA | 青蓝护盾环（环绕玩家） |
| `assets/fx/player_ring.png` | 72×72 RGBA | 玩家脚下青绿识别环（淡） |

## 4. 音频

生成器：`tools/gen_audio.py`；输出 `assets/audio/*.wav`；48 kHz / 16-bit PCM；确定性；`--check` 验证非静音、峰值 ≤ -1 dBFS、无削波。

| 名称 | 说明 |
|---|---|
| `pistol` | 手枪单发，清脆短促 |
| `uzi` | 乌兹连发单发，短促带机械感 |
| `shotgun` | 霰弹枪重击 + 泵动余韵 |
| `mg` | 重机枪单发，厚重有冲击力 |
| `rocket_fire` | 火箭发射，喷气嘶鸣 |
| `rocket_boom` | 爆炸，低频轰鸣 + 碎片 |
| `fireball` | 双焰祭司投掷火球：短促灼热喷吐/火球破空 |
| `slam` | 猩红狂王震地重击：沉重低频落地 + 石屑 |
| `hit` | 子弹命中血肉/护甲 |
| `kill` | 感染者倒下 |
| `hurt` | 玩家受击，闷响 + 耳鸣感 |
| `pickup` | 拾取弹药/补给 |
| `pickup_weapon` | 获得武器，上扬提示音 |
| `buff` | 增益触发，明亮上升音 |
| `heal` | 治疗，柔和恢复音 |
| `dash` | 闪避，短促风声 |
| `empty` | 空枪/无弹药，干响 |
| `wave_start` | 波次开始，警报/鼓点 |
| `wave_clear` | 清波，短暂舒展提示 |
| `boss_roar` | 首领咆哮，低频压迫 |
| `wall_break` | 薄墙碎裂，混凝土崩落 |
| `gameover` | 阵亡，下沉收束 |
| `menu_move` | 菜单悬停/切换 |
| `menu_start` | 开始生存，重击确认 |
| `menu_manual` | 打开/关闭手册，纸张/短音 |
| `ambient` | 12–16s 无缝循环：夜风、远处工业低鸣、金属轻响、低频氛围 |

## 5. 交付纪律

- 只写自己负责的目录与文件，避免覆盖其他成员内容；不修改 `scripts/data.js`、`scripts/game.js`、`scripts/menu.js`（除非明确分工）。
- 所有资源放 `games/zombie-crisis/assets/` 下；生成器与预览放 `tools/`、`shots/`。
- 完成后在 `shots/` 输出一张预览拼图并在结果中说明：文件清单、任何缺失/偏差、生成命令。
