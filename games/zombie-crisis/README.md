# 《僵尸危机》ZOMBIE CRISIS

> 夜间物流园 · 03 号仓 — 俯视角方块人生存射击（maque 引擎，WebGPU 实时 3D）。

只带一把无限弹药的手枪值夜班：感染者从四面涌来，击杀会掉落武器、弹药与限时增益，撑过越来越快、越来越多的尸潮。第 5 / 10 / 15… 波会出现首领「猩红狂王」。

- **实时 3D 场景与角色**：`game.scn` 使用正交 3D 相机、方向光与环境光；夜晚物流园的地面、仓库、货架、集装箱、货车、围栏，以及主角/敌人/掉落物/火箭/火球全部是引擎内实时渲染的 3D mesh（Minecraft 风体素方块人）。HUD、弹道、枪口焰、爆炸、血条、伤害数字等是投影到屏幕的 2D 覆盖层；地面血渍/焦痕是 3D 地面贴花（参与深度测试，会被角色遮挡并随时间淡出）。
- **4×4 货场大世界（9600×6400）**：16 个 2400×1600 的物流货场平铺；每块都有独立仓库、3 段可破坏薄墙、补给间、掉落物与刷怪点。栅栏之间的夹缝已封闭，只能走道路闸口与巷口闸门；镜头平滑跟随并做瞄准前瞻，只激活视口内的货场。
- **紧凑 HUD**：相比初版整体缩小约 25%，右上小地图显示全 9600×6400 世界点位；进度条改为纯色硬边填充（不拉伸、不模糊）。
- **更大的弹道与弹体**：手枪/冲锋枪/重机枪/霰弹的曳光弹、火箭与火球均为加粗发光效果，火箭/火球同时有 3D 弹体和拖尾。

主菜单（2D key art + 体素角色精灵）与操作手册见 `menu.scn` / `scripts/menu.js`；菜单、战斗、手册、图鉴共用 `scripts/data.js` 单一数值来源。

## 快速开始

在仓库根目录执行（Windows，已构建 `build/samples/player/Release/maque_player.exe`）：

```powershell
# 进入主菜单
.\build\samples\player\Release\maque_player.exe games\zombie-crisis\menu.scn

# 直接进战斗（默认进阶难度）
.\build\samples\player\Release\maque_player.exe games\zombie-crisis\game.scn
```

> 若可执行文件不存在，按仓库 `README.md` / `AGENTS.md` 的说明先构建 `maque_player`（Windows：`tools\win\build.cmd`）。默认 1280×720 设计分辨率，可缩放窗口；`MAQUE_AUDIO=null` 时音频静默安全。

## 操作

| 场景 | 操作 | 说明 |
|---|---|---|
| 菜单 | 鼠标点击 / 悬停 | 「开始生存」、四档难度、音量滑条、静音、操作手册 |
| 菜单 | `Enter` / `Space` | 开始生存（手册打开时先关手册） |
| 菜单 | `←` `→` / `A` `D` / `1`–`4` | 切换难度：入门 / 进阶 / 专家 / 噩梦 |
| 菜单 | `↑` `↓` | 音量 ±5%；`M` 静音；`H` 操作手册；`Esc` 关闭手册 / 退出 |
| 战斗 | `W` `A` `S` `D` / 方向键 | 移动（引擎轮询按键状态，斜向归一化） |
| 战斗 | 鼠标移动 / 左键 | 瞄准 / 开火（按住连射） |
| 战斗 | `Space` | 闪避冲刺：0.17 秒高速位移，0.30 秒无敌，冷却 1.55 秒 |
| 战斗 | `1`–`5` / 鼠标滚轮 | 切换手枪 / 乌兹 / 霰弹 / 重机枪 / 火箭筒（未拥有或空弹的武器会跳过/拒绝） |
| 战斗 | `P` / `Esc` / `H` | 暂停（含操作提示与恢复/重开/回主菜单按钮） |
| 战斗 | `M` | 静音开关 |
| 暂停 | `P` / `Esc` / `Enter` 恢复，`R` 重开，`B` 回主菜单 | 也可点击覆盖层按钮（恢复 / 重新开始 / 回主菜单） |
| 结算 | `R` / `Enter` 重开，`Esc` / `B` 回主菜单 | 显示波次、击杀、用时、得分与最高纪录 |

## 玩法与数值

数值单一来源：`scripts/data.js`（供菜单、战斗、图鉴、测试共用）；世界布局：`config/world.json` → `scripts/gen/world.js`。

### 难度

| 难度 | 首波敌人数 | 每波递增 | 首轮出怪间隔 | 波间倒计时 | 生命/伤害/速度倍率 | 得分倍率 | 弹药倍率 |
|---|---:|---:|---:|---:|---|---:|---:|
| 入门 | 18 | +6 | 0.80 s | 7.0 s | 0.85 / 0.75 / 0.95 | 0.80 | 1.25 |
| 进阶 | 32 | +9 | 0.62 s | 6.0 s | 1.00 / 1.00 / 1.00 | 1.00 | 1.00 |
| 专家 | 48 | +12 | 0.50 s | 5.0 s | 1.15 / 1.20 / 1.08 | 1.25 | 0.95 |
| 噩梦 | 82 | +16 | 0.32 s | 4.0 s | 1.30 / 1.45 / 1.15 | 1.60 | 0.90 |

- 第 N 波敌人数量 = 首波数量 + (N−1) × 递增；出怪间隔每波 ×0.9（下限 0.12 s）；波间倒计时每波 −0.4 s（下限 2.2 s）。噩梦首轮 82 个敌人约 26 秒出完，之后每波更多、间隔更短。
- 每 5 波首领出场（占 1 个名额）。场上同时存活上限 88。
- 击杀基础分 × 连杀倍率（2.6 秒连杀窗口，每杀 +0.12，上限 ×4.0）+ 清波奖励。

### 武器

| 槽位 | 武器 | 弹药 | 伤害 / 射速 | 特性 |
|---|---|---|---:|---|
| 1 | 守夜手枪 | 无限 | 26 / 4.6 发每秒 | 初始武器，稳定单发，点杀落单感染者 |
| 2 | 乌兹冲锋枪 | 210（拾取 +60） | 13 / 11 发每秒 | 高射速、大散布，压制近中距离 |
| 3 | 防暴霰弹枪 | 36（拾取 +12） | 16 × 9 弹丸 / 1.42 发每秒 | 每颗弹丸命中最多 1 人；强击退（击退值 122），被围时开路 |
| 4 | 重机枪 | 260（拾取 +80） | 23 / 11.5 发每秒 | 每发贯穿并命中路径上最多 2 名敌人（pierce=2） |
| 5 | 火箭筒 | 10（拾取 +3） | 150 直击 + 110 溅射 / 0.85 发每秒 | 爆炸半径 272，可炸穿仓库薄墙（普通子弹无效） |

- 武器获取：击杀里程碑 4 / 9 / 15 / 22 必掉霰弹枪 / 乌兹 / 重机枪 / 火箭筒；每波清场也会投放补给。
- 普通击杀掉落权重：弹药 42%、医疗包 18%、伤害/急速各 9%、疾跑/吸血各 8%、护盾 6%。连续 7 杀未掉弹药则下次必掉弹药；生命低于 42 时更易掉医疗包。
- 霰弹每颗弹丸独立命中（最多 9 个目标各 1 次）；重机枪单发按射线顺序取前 2 名敌人。
- 武器有弹药上限；空弹后短暂自动切枪（切回手枪）；靠近掉落物自动吸附拾取（磁吸半径 145，拾取半径 30），新武器首次拾取立即装备。

### 掉落与增益

| 名称 | 效果 | 持续 |
|---|---|---:|
| 医疗包 | 立即回复 35 生命 | — |
| 弹药补给 | 为所有已拥有的限制弹药武器补充弹药 | — |
| 伤害强化 | 所有伤害 +50% | 12 s |
| 急速射击 | 射速 +60% | 10 s |
| 疾跑 | 移动速度 +35% | 12 s |
| 吸血 | 造成伤害的 15% 回复生命 | 12 s |
| 应急护盾 | 免疫所有伤害 | 6 s |

### 敌人

| 敌人 | 生命 / 速度 / 接触伤害 | 行为 |
|---|---|---|
| 泄漏感染者 | 42 / 78 / 11 | 数量最多的基础敌人，成队包夹 |
| 裂爪猎手 | 28 / 126 / 8 | 高速突进，有短暂蓄力扑击，优先切近身 |
| 双焰祭司 | 58 / 62 / 10 | 保持约 345 距离，投掷双焰火球（335 弹速，12 伤害） |
| 覆甲搬运工 | 150 / 54 / 18 | 重甲厚血，击退抗性 0.65，霰弹也难推开 |
| 猩红狂王（首领） | 1400 / 58 / 28 | 每 5 波出现；震地重击（半径 155，26 伤害）、召唤感染者、半血狂暴加速 |

- 敌人随波次升级：`level = wave × 2 + levelOffset`，生命与伤害按等级和难度缩放。
- 寻路：空间哈希碰撞/视线 + 局部流场（`scripts/lib/flow.js`，2688×2400 窗口、48px 格、保守障碍栅格化）。流场只覆盖玩家周围窗口，窗外回退直线追击；每 0.9 秒或玩家位移超过 132px 重算。所有敌人按同一流场绕开仓库墙、货架、集装箱、围栏与封闭夹缝，只从道路闸口和巷口闸门跨货场。

### 场景交互

- 每块货场有 3 段可破坏墙（共 48 段）：仓库正面黄黑警示薄墙 `wall_wh_front`，以及补给间两侧的两段隔墙 `wall_wh_mid1/mid2`。
- 只有火箭爆炸能炸穿薄墙（手雷/普通子弹无效；测试 `bullet_cannot_break_wall` 断言）；炸穿后薄墙变成碎石堆，碰撞移除，可进入补给间获取弹药、医疗包与增益，并形成新通路。
- 每块货场补给间有 5 件掉落、入口缓存有 2 件；掉落按货场懒加载（初始只生成起始货场的 7 件），最多保留 28 件，超时 26 秒消失。

## 3D 与渲染架构

- **渲染管线**：`game.scn` 只有 1 台正交 `Camera3D`（俯角 55°，`ortho_height=7.2`，近 0.1 / 远 200）+ 两盏方向光（冷主光 + 暖补光），无 2D 根节点。脚本每帧用 `scripts/lib/render3d.js` 的 `setPose` 更新相机位姿；`project` / `unproject` 在“玩法像素坐标”与“3D 世界/屏幕坐标”间转换，用于准星、敌人血条/名称、拾取标签、弹道与伤害数字的投影。
- **坐标约定**：玩法沿用 2D 像素坐标（`1 m = 100 px`），世界 X = `wx/100`，Z = `wy/100`，Y 向上；屏幕投影 `screenX = 640 + (wx − view.x)`，`screenY = 360 + (wy − view.y) × sin(55°) − 高度 × cos(55°) × 100`。3D 模型脚底为原点、面朝 +Z（米制）。
- **3D 资源**（`assets/models/*.mesh.json`，由 `tools/gen_3d_assets.py` 程序化生成）：
  - `ground.mesh.json`：24×16 m 地面，UV 1:1 贴 `assets/map/ground_tile.png`（纯地面美术贴图，无建筑/围栏）；
  - `tile_props.mesh.json`：单货场静态道具（仓库剖面墙体、货架、集装箱、货车、拖车、调度中心、叉车、发电机、垃圾桶、路障、托盘、围栏、灯柱；约 6.9k 三角形、顶点色）；
  - `char_survivor/walker/hunter/priest/brute/king.mesh.json`：6 种 Minecraft 风体素角色；
  - `wall_break_h/v`、`wall_rubble_h/v`：可破坏墙与碎石；`pickup_*`：11 种 3D 掉落物；`rocket_projectile`、`fireball_projectile`：3D 弹体。
  - 角色/道具的 8 方向精灵（`assets/characters/*.png`）与 `characters_spec.json` 保留给主菜单、图鉴与美术总览；战斗中显示的是实时 3D mesh，不是预渲染精灵。
- **大世界**：`config/world.json` 定义单个货场 2400×1600，`repeatX=4 / repeatY=4` → `worldWidth=9600 / worldHeight=6400`；`startTile=(1,1)`，玩家初始 (3860, 2480)；`scripts/game.js` 遍历平铺碰撞体（单块 34 个 + 每块 8 段围栏 + 封闭夹缝 48 个 → 592 个），并为视口内的每块货场创建/复用 3D 实体（地面 + 静态道具 + 3 段可破坏墙 + 碎石）。所有货场共享同一套地面贴图与道具 mesh（引擎实例化），切 tile 仅切换 3D 位姿与碰撞数据，不重建整张世界。
- **光照/氛围**：夜间深蓝环境色（`env_color≈(0.14,0.19,0.23)`、`env_intensity 0.62`）+ 冷主光 + 暖橙补光；ACES 色调映射、4× MSAA。墙/货架/集装箱/车辆高度已压低为“剖面式仓库”，俯视时地面与角色保持可读。
- **性能**：
  - 空间哈希（256px 格）加速碰撞解析与视线采样；视线采样按格去重，不再对 592 个矩形逐个求交。
  - 局部流场仅栅格化玩家周围窗口内的障碍（约 2800 格，单次约 3 ms）；`updateFlow` 每 0.9 s 或位移 >132px 才重算。
  - 掉落/标签/小地图点位有数量上限与节流；飘字超出屏幕或贴近顶部 HUD 时直接隐藏，避免画面边缘出现半截数字。
  - 1280×720、噩梦 82 敌人、headless 实测约 80–120 FPS（验收 540 帧均值为 8.3 ms/帧），`3d_draws` 约 20–45、三角形约 2.3–3 万、显存约 36 MB；`MAQUE_ZC_PROFILE=1` 可打印 `bot / move / flow / enemy / proj / pick / hud` 分段耗时。
- **HUD**：2D 覆盖层（`scripts/lib/hud.js`），全部面板/进度条均由 `assets/ui/*` 九宫格或 `white.png` 纯色矩形拼成，无拉伸位图进度条：
  - 左上 272×96：波次、难度、尸潮剩余、击杀、波次进度（纯色硬边）；
  - 右上 272×96：得分、连杀、最高分/波次；
  - 左下 396×52 生命 + 396×84 武器卡（图标/弹药/槽位，5 格）；底部居中 5 个 76×24 增益计时胶囊；
  - 右下 172×124 小地图：`minimap_world.png`（480×320 全图，4×4 货场、闸口、仓库与点位），玩家 6px、敌人 3–6px、掉落 3px；
  - 中上波次横幅/提示条缩小；首领条 360×10；整体不透明度/暗角降低（0.42）减少遮挡。

## 目录结构

```
games/zombie-crisis/
├─ maque.package.json        # id: game.zombie-crisis@1.0.0, api 1, backends ["js"]
├─ menu.scn / game.scn       # 主菜单（2D UI）/ 战斗（3D 场景 + 脚本）
├─ config/world.json         # 单货场 2400×1600 + 4×4 平铺、闸口/围栏/夹缝/碰撞/刷怪/掉落配置
├─ scripts/
│  ├─ menu.js                # 主菜单状态机、难度/音量/静音、手册入口
│  ├─ game.js                # 战斗主循环：输入/波次/敌人/武器/掉落/3D 实体/相机/测试钩子
│  ├─ data.js                # 共享数值与纯函数（波次、难度、武器、敌人、增益、物品）
│  ├─ gen/world.js           # 由 config/world.json 生成的世界数据（碰撞/刷怪/掉落）
│  └─ lib/
│     ├─ render3d.js         # 3D 投影/反投影、mesh 实体创建与位姿/材质
│     ├─ flow.js             # 2D 流场寻路（保守障碍栅格化、阻断回退）
│     ├─ fx.js               # 2D 投影特效层（弹道、粒子、爆炸、飘字）+ 3D 地面贴花
│     ├─ hud.js              # 紧凑 HUD / 暂停 / 结算 / 小地图
│     ├─ ui.js               # 2D 节点辅助与硬边进度条 hudBar
│     ├─ combat.js           # 射线/贯穿/击退等纯逻辑
│     ├─ mathx.js            # 工具数学与 PRNG
│     ├─ audio.js            # 26 条音频映射、音量/静音
│     └─ menu_manual.js      # 菜单操作手册覆盖层
├─ assets/
│  ├─ models/                # 3D mesh（地面/货场道具/角色/墙/掉落/弹体）
│  ├─ map/                   # ground_tile / park_bg / minimap_world / 2D 回退素材
│  ├─ characters/            # 8 方向体素精灵、portrait、menu_lineup、characters_spec.json
│  ├─ items/ · fx/ · ui/ · audio/
├─ tools/                    # 程序化生成器（见“资源再生成”）
├─ menu.scn · sims/          # 输入回放（菜单鼠标/键盘/拖动、QA 战斗/开火/暂停等）
├─ tests/                    # Node 纯逻辑单测（data / combat / flow / world）
├─ shots/                    # 最终截图、美术总览、contact_sheet.png
├─ reports/                  # verify.md（verify.ps1 生成）、audio.md（gen_audio.py 生成）
├─ verify.ps1                # 一键端到端验收（单测 + 输入回放 + 截图 + 性能 + 报告）
├─ README.md · ACCEPTANCE.md · docs/
```

## 测试钩子（环境变量）

| 变量 | 取值 | 作用 |
|---|---|---|
| `MAQUE_ZC_DIFFICULTY` | `0..3` | 难度：0 入门 / 1 进阶 / 2 专家 / 3 噩梦（菜单与战斗均生效） |
| `MAQUE_ZC_SKIP_INTRO` | `1` | 跳过开局准备倒计时 |
| `MAQUE_ZC_START_WAVE` | `n` | 从第 n 波开始（首领测试用 5） |
| `MAQUE_ZC_SEED` | 整数 | 覆盖战斗 PRNG 种子（默认 20261231；菜单/战斗确定性测试用） |
| `MAQUE_ZC_BOT` | `1` | 自动战斗 bot（自动走位/瞄准/换枪/拾取），用于回归与性能测试 |
| `MAQUE_ZC_GOD` | `1` | 玩家无敌（配合 bot 长跑） |
| `MAQUE_ZC_LOADOUT` | `all` 或逗号分隔 `shotgun,mg,rocket` | 开局直接拥有指定武器（跳过里程碑解锁；`all` = 全武器） |
| `MAQUE_ZC_WEAPON` | `pistol|uzi|shotgun|mg|rocket` | 开局强制当前武器 |
| `MAQUE_ZC_PREFER` | 武器 id | bot 优先使用的武器（需已拥有） |
| `MAQUE_ZC_BUFFS` | 逗号分隔 `damage,rapid,speed,lifesteal,shield` | 开局施加增益（长时间，便于截图/测试） |
| `MAQUE_ZC_BOT_WALL` | `1` | bot 演示火箭炸穿仓库正面薄墙 |
| `MAQUE_ZC_DEBUG` | `1` | 每 120 帧打印 `[zc] status ...`，并追加 `e=type@x,y` 敌人列表 |
| `MAQUE_ZC_HASH_AT` | `n` | 在第 n 帧额外打印状态哈希（确定性对比） |
| `MAQUE_ZC_PROFILE` | `1` | 每 30 帧打印分段耗时 `[zc] profile ...` |
| `MAQUE_ZC_TEST` | `weapons` | 同步机制自检：`mg_pierce_two`、`shotgun_knockback`、`bullet_cannot_break_wall`、`rocket_breaks_wall`、`rocket_splash_kill`、`rocket_wall_precision`、`damage_buff`，打印 `[zc-test] PASS ...` 与 `summary pass=7 fail=0` 后退出 |
| `MAQUE_ZC_MANUAL` | `1` | 主菜单启动时直接打开操作手册 |
| `MAQUE_ZC_VOLUME` / `MAQUE_ZC_MUTE` | `0..100` / `1` | 菜单音效初始音量 / 静音（仍走正常 setVolume/setMuted 路径） |
| `MAQUE_SIM` | `games/zombie-crisis/sims/xxx.json` | 输入回放（鼠标/键盘/点击/拖动）；配合 `--frames` 使用 |
| `MAQUE_PACE` / `MAQUE_AUDIO` / `MAQUE_STORAGE` / `MAQUE_HEADLESS` | 见仓库文档 | 无节流/静音/内存存储/无窗口，测试用 |

- `MAQUE_ZC_DEBUG=1` 的 status 行保留旧字段并追加玩家坐标/弹药/闪避冷却，**不改变 hash 计算**：
  `[zc] status frame=240 wave=1 phase=wave hp=100 enemies=2 queue=16 score=0 kills=0 weapon=pistol x=4170.5 y=2503.7 ammo=0 dash=0.00 hash=aecb983b e=walker@4401,3066d608|...`
- `weapon=shotgun` 等、`phase=prep|wave|intermission`；`ammo` 为当前武器剩余弹药（手枪无限写 0）；`dash` 为闪避冷却剩余秒。
- 日志前缀 `[game] [zc] ...`：`ready`、`map 4x4 tiles world=9600x6400 solids=592 breakables=48 spawns=144 pickups=7`、`wave_start`、`weapon_drop`、`pickup weapon=... ammo=...`、`wave_clear`、`boss_spawn/boss_summon/boss_slam/boss_enrage/boss_down`、`wall_destroyed id=tx,ty:wall_wh_front at=x,y`、`gameover`。主菜单前缀 `[zc-menu] ...`：`ready/difficulty/volume/mute/manual open/manual close/start/quit`。

常用示例：

```powershell
# 机制自检（7 项）
$env:MAQUE_HEADLESS='1'; $env:MAQUE_STORAGE='mem://'; $env:MAQUE_ZC_TEST='weapons'
.\build\samples\player\Release\maque_player.exe --frames 12 games\zombie-crisis\game.scn

# 入门 bot 清场回归（约 1320 帧清第 1 波，进入第 2 波）
$env:MAQUE_ZC_TEST=$null; $env:MAQUE_ZC_BOT='1'; $env:MAQUE_ZC_GOD='1'; $env:MAQUE_ZC_DIFFICULTY='0'; $env:MAQUE_ZC_SKIP_INTRO='1'; $env:MAQUE_ZC_DEBUG='1'
.\build\samples\player\Release\maque_player.exe --frames 2400 games\zombie-crisis\game.scn

# 首领波回归（boss_down 约 1440–2600 帧，视机器/随机；第 5 波随后清场并进入第 6 波，4200 帧可清完第 6 波）
$env:MAQUE_ZC_BOT='1'; $env:MAQUE_ZC_GOD='1'; $env:MAQUE_ZC_START_WAVE='5'; $env:MAQUE_ZC_LOADOUT='all'; $env:MAQUE_ZC_PREFER='mg'; $env:MAQUE_ZC_SKIP_INTRO='1'
.\build\samples\player\Release\maque_player.exe --frames 4200 games\zombie-crisis\game.scn

# 噩梦尸潮截图 + 性能统计
$env:MAQUE_ZC_BOT='1'; $env:MAQUE_ZC_GOD='1'; $env:MAQUE_ZC_DIFFICULTY='3'; $env:MAQUE_ZC_SKIP_INTRO='1'; $env:MAQUE_ZC_LOADOUT='all'; $env:MAQUE_ZC_PREFER='shotgun'; $env:MAQUE_ZC_BUFFS='damage,rapid,shield'
.\build\samples\player\Release\maque_player.exe --frames 430 --shot games\zombie-crisis\shots\dev.png --shot-frame 400 games\zombie-crisis\game.scn
```

## 验证与验收

```powershell
# 1) Node 纯逻辑单测（35 项）
node --test games\zombie-crisis\tests\*.test.mjs

# 2) 一键端到端验收（约 5–8 分钟；自动跑单测、机制自检、菜单/战斗输入回放、波次/首领/阵亡/重开/回菜单、
#    存储、确定性哈希、性能采样、关键帧截图与 contact_sheet.png，写 reports/verify.md）
powershell -NoProfile -ExecutionPolicy Bypass -File games\zombie-crisis\verify.ps1
# 可选：-SkipShots 跳过截图；-KeepTmp 保留 .qa_tmp 日志与回放
```

- 最新验收结果：**PASS — 32 / 32 项检查通过，单测 35 / 35 通过**；平均帧耗时 4.41 ms（预算 ≤18 ms），详见 [`reports/verify.md`](reports/verify.md)（由 `verify.ps1` 自动生成，含每项 PASS/FAIL、耗时、性能采样与问题清单）。
- 最终截图在 `shots/`：`menu.png`（主菜单）、`menu_manual.png`（操作手册）、`combat.png`（噩梦尸潮 + 增益 + 3D 场景）、`rocket_wall.png`（火箭炸墙）、`boss.png`（首领战）、`pause.png`、`gameover.png`、`contact_sheet.png`（汇总）；美术总览 `art_map.png`、`art_characters.png`、`art_fx.png`、`art_ui.png`。
- 机制自检通过输出：`[zc-test] PASS ...` ×7，`summary pass=7 fail=0`。
- 确定性：同 env 跑两次 bot+god 480 帧，`[zc] status ... hash=` / `HASH_AT` 一致；`MAQUE_ZC_SEED` 固定。
- 已知限制：本机无音频设备（`MAQUE_AUDIO=null`），声音仅做资源与日志级验证，未实际试听；Web/WASM 与移动端未验收；仅 Windows 桌面 `maque_player` 验证。

## 资源再生成

所有美术/音频/3D 资源均由脚本按固定种子确定性生成。在 `games/zombie-crisis` 下执行：

```powershell
python tools\gen_map.py            # 地图美术（ground_tile / park_bg / minimap_world / 2D 回退）+ 同步 scripts/gen/world.js
python tools\gen_ui.py             # UI 九宫格 / 按钮 / 面板 / 字标 / 图标
python tools\gen_characters.py     # 48 张 8 方向体素精灵 + portrait + menu_lineup + characters_spec.json + art_characters.png
python tools\gen_fx.py             # 16 个道具图标 + 19 张 FX + art_fx.png
python tools\gen_3d_assets.py      # 3D mesh：地面、货场道具、角色、可破坏墙/碎石、掉落物、弹体
python tools\gen_audio.py          # 26 条 48kHz/16-bit WAV + reports/audio.md
# 校验（不重写美术）：
python tools\gen_audio.py --check
python tools\gen_characters.py --check
python tools\gen_fx.py --check
```

- 改 `config/world.json` 后务必重跑 `gen_map.py`（或至少同步 `scripts/gen/world.js`）；`tests/world.test.mjs` 会校验二者一致。
- 3D 地面贴图 `assets/map/ground_tile.png` 由 `gen_map.py` 产出；`gen_3d_assets.py` 检测到该文件已存在时会保留，不会覆盖。
- `gen_characters.py` 全量约 90–160 秒；其余生成器各十几秒到一分钟。

## 设计取舍与已知事项

- 大世界采用“单块 2400×1600 平铺 4×4”的模块化货场，每块布局一致但掉落/弹药/敌人与闸口路径独立；夹缝区域在碰撞层封闭，视觉上栅栏外侧仍是草带/碎石，不允许单位钻缝，跨货场统一走道路闸口（宽 410）和巷口闸门（宽 136）。
- 3D 相机为固定俯角正交投影（非自由视角）：保证俯视角射击的判读与手感和 2D 逻辑一致；模型与场景是实时 3D 渲染，但弹道/血条/文字仍用 2D 投影层，属于“3D 场景 + 2D HUD”混合管线。
- 墙/货架/集装箱等高度做了“剖面化”压低，避免俯视角下遮挡角色；仓库无屋顶。
- 菜单沿用 2D key art + 体素角色精灵构图（与游戏内角色同源体素造型）；`menu_lineup.png` 为可选宣传素材，未替换主菜单构图。
- 项目不修改引擎 C++，只作为 `games/zombie-crisis` 资源包运行在统一 `maque_player` 上。
