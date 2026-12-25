# MAQUE 8-BALL · 3D 台球

用 [maque](https://github.com/PatriceJiang/maque) 引擎做的 **3D 八球台球游戏**：夜场俱乐部、
真实 Rapier3D 刚体物理、16 颗带 UV 贴图的台球（15 颗号码球 + 白球）、可蓄力球杆、幽灵球瞄准引导、CPU 对手与本地双人。

![关键帧总览](shots/contact_sheet.png)

> 一个独立游戏包：`maque.package.json` + 两张场景（`menu.scn` / `game.scn`）+ ESM 脚本 +
> 生成器产出的网格/贴图/音频。**没有引擎 C++ 改动**（仅在 `samples/player/CMakeLists.txt`
> 注册了一条 CTest）。

---

## 快速开始

需要 **Rapier3D 物理** 的桌面构建（默认 `MAQUE_PHYSICS3D_BACKEND=none` 是 stub，无法打球）：

```bash
# 1) 首次/改过引擎源码：配置并构建（需要 cargo / Rust）
cmake -S . -B build-3d -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DMAQUE_PHYSICS3D_BACKEND=rapier
cmake --build build-3d --target maque_player maque_gfx --parallel

# 2) 从仓库根目录启动（默认中文字体按 cwd 解析）
./build-3d/samples/player/maque_player games/billiards/menu.scn
# 或
games/billiards/run.sh
```

- 必须从**仓库根目录**运行（`scenes/fonts/AlibabaPuHuiTi-3-55-Regular.ttf` 是默认中文字体来源）；
  `run.sh` 会自动切到仓库根并优先选择带 Rapier3D 的 `build-3d`。
- 直接开 `game.scn` 也支持，默认进入「人机对战」。
- 用 stub 构建打开 `game.scn` 时日志会明确提示需要 Rapier3D 构建，出杆会被拒绝并弹 HUD 提示；
  `menu.scn` 仍可打开。
- 运行期引擎会在 `games/billiards/.maque/` 建本地存储（当前未使用存档数据，目录已加入 `.gitignore`）。

无窗口 / CI 示例：

```bash
MAQUE_HEADLESS=1 MAQUE_STORAGE=mem:// \
  ./build-3d/samples/player/maque_player --frames 60 games/billiards/game.scn
```

---

## 操作

| 输入 | 作用 |
|---|---|
| 移动鼠标 / 按住拖动 | 在台面上瞄准（设计坐标由 `screenToTable` 反投影到球心平面） |
| 按住鼠标左键 → 松开 | 蓄力 → 出杆；力度 ≥ 10% 生效，满蓄力 1.0 s |
| `A` / `D` 或 `←` / `→` | 微调角度（1.45 rad/s） |
| 按住 `Space` → 松开 | 键盘蓄力 → 出杆（与鼠标共用力度条） |
| `V` | 转播视角（全景）/ 杆后视角 |
| `H` | 打开 / 关闭操作说明（仅玩家回合可开） |
| `M` | 静音 / 恢复（背景音乐 + 音效，状态跨场景保留） |
| `R` | 重开本局（`director_load_scene` 重载 `game.scn`） |
| `Esc` | 返回首页；结算面板上 `R`/`Enter`/`Space` 再来一局，`Esc` 回首页 |
| 鼠标点击菜单项 | 首页直接鼠标操作；`↑`/`↓`（或 `W`/`S`）+ `Enter`/`Space` 亦可 |

结算面板两个按钮支持鼠标点击，也支持 `R`/`Enter` 与 `Esc`。帮助面板可用 `H`/`Esc` 或点击任意处关闭。

---

## 模式与规则

### 模式

- **人机对战（VS CPU）**：玩家 0 开球，玩家 1 由 AI 托管（确定性几何规划：找袋口 → 幽灵球 →
  力度估算；无进球线路时打一杆安全球）。
- **双人对战（2 PLAYERS）**：同一设备轮流操作，两人都在 `aim` 阶段用键鼠击球。

首页选模式后写入 `global 'billiards.mode'`，`game.scn` 读取。人机模式的本次进程战绩（胜/负）
也用 `global` 记录并显示在首页页脚与结算面板（**不落盘**）。

### 规则（简版 8 球，HUD 帮助面板同步展示）

1. 开球后球台开放；此后**首次合法进球**确定花色：实心 1–7 / 条纹 9–15。
   同时进两组时取落袋球数多者；相同则取先落袋（`potted` 列表靠前）的一组。
2. 进本组球可继续击球；未进本组球换对手。
3. 犯规：
   - 白球落袋（scratch）；
   - 空杆（没碰到任何目标球）；
   - 先碰非目标球（含未清组时先碰 8 号；开放球台先碰 8 号也算）；
   - 碰球后无球碰库且无球落袋。
4. 犯规后换对手；**白球落袋时重摆回开球点附近空位**（自动找不重叠、不在袋口区的点，
   不做自由球拖放摆位）。
5. 清完本组后合法打进 8 号球 → 胜；提前打进 8 号，或打 8 号时犯规 → 负。
6. 开球杆打进 8 号只**重摆 8 号球**，不判负；开球杆进球（且不犯规）可继续击球。
7. 极端情况：开放球台但台面只剩 8 号球时，8 号成为唯一合法目标，合法打进算胜。

规则判定是纯函数 [`scripts/lib/rules.js`](scripts/lib/rules.js)，与引擎状态解耦，由
[`tests/rules_and_ai.test.mjs`](tests/rules_and_ai.test.mjs) 覆盖 20+ 条分支。

### 已知的简化（非目标）

- 不做自由球摆位、跳球、扎杆、旋转球（加塞/高低杆）；白球与目标球物理上只有自然滚动与碰撞。
- 不做正式 WPA 的「指定袋口 / 安全球回位 / 三次犯规」等细则；开球 8 号按上述简化处理。
- 不联网、不落盘存档、不做排行榜/皮肤/手柄/触屏专项适配。
- CPU 是几何启发式（会被球堆挡住、偶尔解球犯规）；固定确定性，不随难度调整。
- WASM / Android 未接 Rapier3D，本游戏仅桌面验证（Linux + Vulkan，见下）。

---

## 画面

| 首页 | 瞄准 / 蓄力 |
|---|---|
| ![首页](shots/menu.png) | ![蓄力](shots/charge.png) |
| **杆后视角（V）** | **对局 HUD（自动演示第 900 帧）** |
| ![杆后视角](shots/aim_view.png) | ![对局](shots/gameplay.png) |
| **操作说明** | **结算** |
| ![帮助](shots/help.png) | ![结算](shots/result.png) |

- **场景**：2.4 m × 1.2 m 台面，深绿台呢 + 胡桃木桌体/桌腿 + 黄铜袋圈 + 黑袋口；背景墙、
  地板、三盏吊灯、背景墙与两端墙的霓虹招牌、左右端墙围合（杆后视角也能看到室内）。
- **球**：单一 UV 球网格 + 16 张等距柱状贴图（`ball_0..15.png`）——实心/条纹/8 号/白球，
  白圈号码画在两个相对面（u=0.25 / 0.75 朝 ±Z，位于北半球约 29°），转播镜头从 +Z 上方看过去能直接读到开球号码；白球带红点便于看滚动。
- **球杆**：皮头 / 先角 / 枫木杆身 / 握把四段网格；随蓄力后拉、出杆前送，带 0.09 rad 抬杆角
  以免穿过库边。
- **瞄准引导**：金色虚线到首个目标球或库边；幽灵球环 + 目标环；预测目标球方向/库边反弹方向
  的青绿虚线点；白球脚下脉动环。23 个小点 + 3 个环全部来自场景池，按需显隐。
- **HUD**：顶部玩家卡片（当前回合高亮 + 花色/剩余数）、回合状态、已进球托盘；
  底部操作提示、右下力度条（青→金→红渐变）；中央提示条（进球/犯规/花色确定/换人）。
- **镜头**：转播视角固定俯视；杆后视角随白球和瞄准方向移动，鼠标反投影按当前相机实时计算。

### 音频

程序合成（[`tools/gen_audio.py`](tools/gen_audio.py)，纯标准库、确定性）：
`cue / clack / rail / pocket / foul / turn / win / lose` 八个音效 + 16 s 无缝循环的
lounge 环境音乐 `ambience.wav`。背景音乐 voice 存在 `global 'billiards.bgmVoice'`，
跨场景切换继续播放同一路；`M` 静音会停止并写 `global 'billiards.mute'`。

---

## 结构

```text
games/billiards/
  maque.package.json         # 包清单（JS only，ESM）
  package.json               # Node 工具/单测用：仅声明 "type": "module"
  ACCEPTANCE.md              # 按 docs/38 写的验收单
  prefabs/
    club_room.prefab.json          # 共享静态环境（生成）：灯光 + 地板/墙/招牌 + 吊灯
    pool_table_visual.prefab.json  # 共享静态视觉（生成）：台呢/库边/木桌/袋口/袋圈
  menu.scn                   # 首页（生成）：camera + 两个 PrefabInstance + 展示球/球杆
  game.scn                   # 对局（生成）：camera + 两个 PrefabInstance + 碰撞体/物理球/球杆/瞄准池
  config/table.json          # ★ 唯一内容/数值真相
  scripts/
    menu.js                  # 首页：菜单、帮助、静音、会话战绩、相机缓慢摆动
    game.js                  # 对局：输入、蓄力、相机、规则接线、HUD、音频、结算
    ai.js                    # CPU 击球规划（纯函数）
    lib/
      geom.js                # 袋口捕获、预测瞄准、幽灵球、空位搜索、分组辅助
      rules.js               # 8 球判定纯函数
      ui.js                  # 动态 Label / Sprite / 圆点 / 点击区域
      help.js                # 操作说明/规则覆盖层（菜单与对局共用）
    gen/config.js            # 生成：运行期常量（由 table.json 派生）
  tools/
    gen_assets.mjs           # 网格 + 贴图 + prefab + 场景 + 运行期配置（确定性）
    gen_tex.mjs              # PNG 编码 / 程序化贴图 / 5×7 像素字体
    gen_audio.py             # 程序化 WAV
  assets/
    mesh/                    # 18 个 .mesh.json（球/桌/球杆/房间/灯/环）
    tex/                     # 16 张球贴图 + 5 张场景贴图 + 14 张 UI/覆盖层贴图
    audio/                   # 9 个 WAV
  sims/                      # 8 个输入回放/测试场景
  tests/rules_and_ai.test.mjs# Node 纯逻辑单测（30 条）
  shots/                     # 7 张 1280×720 关键帧 + contact_sheet.png
  run.sh                     # 启动脚本
```

### 生成器与共享数据

`config/table.json` 是唯一真相：球桌尺寸、球半径、球位/三角架、袋口缺口与捕获 margin、
物理参数、击球/蓄力参数、AI 参数、球色、场景配色、UI 生成数量。改完运行：

```bash
cd games/billiards
node tools/gen_assets.mjs     # → assets/mesh, assets/tex, prefabs/*.prefab.json, menu.scn, game.scn, scripts/gen/config.js
python3 tools/gen_audio.py    # → assets/audio/*.wav
```

- 生成物**不手改**；输出确定性（固定键序/四舍五入/无时间戳/固定种子），重跑逐字节一致
  （`tests/billiards_e2e.sh` 与人工 hash 对比均验证过；本次 67 个生成文件 hash 完全相同）。
- `gen_assets.mjs` 是唯一同时知道「场景节点」与「脚本常量」的地方：例如袋口捕获阈值
  `corner_near = corner_gap - R + capture_margin`、`capture_depth = R + capture_margin`、
  `side_half = side_gap - R + capture_margin` 直接与库边碰撞盒缺口对齐，AI 和判定共用。
- **共享环境走 prefab，不走 GLB 场景**：
  - `prefabs/club_room.prefab.json`（12 个根节点：key/fill 方向光、3 盏点光、地板/墙/招牌、吊灯/灯泡）
    与 `prefabs/pool_table_visual.prefab.json`（5 个根节点：台呢/库边/木桌/袋口/袋圈）是纯数据子树，
    无脚本、无独立 VM；`menu.scn` / `game.scn` 各用两个 `scn.PrefabInstance` 引用（壳节点带
    identity `scene.Transform3D`），加载时由 runtime 就地展开（日志
    `runtime: prefab '...' instantiated under entity N`）。
  - 只有**同构静态内容**进 prefab；`game.scn` 独有的 `bed` / `rail_*` / 安全墙碰撞体、16 颗物理球、
    球杆与瞄准池留在根场景；`camera`/`cue`/`ball_*`/`guide_dot_*`/三个环也留在根场景，
    避免 prefab 壳/重名影响脚本的 `entity_find`。
  - 引擎现已支持 prefab override/variant（见 `docs/39-prefab-override与variant.md`），但这次静态拆分
    **没有使用**它们：menu 与 game 看到的俱乐部/球桌视觉与灯光完全相同，角色差异（碰撞体/物理球/展示球）
    用“放在哪个场景”区分。球贴图/物理按实例变化，继续由生成器与 `spawnBallEntity()` 处理，不为 16 颗球造
    16 个变体 prefab；以后若要把参数化对象收敛成 prefab（如共享 `ball_base` + 16 个 variant diff），可直接用
    docs/39 的 `variant_of` / `overrides`。
  - 暂不使用 GLB：GLB 在 maque 里是单个 `MeshRenderer.mesh_path` 美术资产（整模一个实体），
    不能逐节点挂 Rapier 碰撞体/脚本，且当前桌体/房间是低模程序化资产，换 GLB 没有收益。
    以后若切 Blender 美术管线，再把单个精修模型（桌体/吊灯/球杆）导出 GLB，用 `mesh_path` 替换对应节点；
    物理碰撞、灯光、prefab 组合方式保持不变。
- **灯光**：`render.Light` 的组件 `type` 与数值 `type` 是重复键；生成器用占位键
  `__light_type__` 再替换成第二个 `"type":`，`.scn` 与 `club_room.prefab.json` 共用同一序列化器；
  其它脚本/工具不要用标准 JSON 库改写 `.scn` / 含灯光的 prefab。
- 网格/材质：每个 `MeshRenderer` 节点自带 `asset.PbrMaterial`（可覆盖网格内默认材质），
  因此同一球网格可配 16 张不同贴图；球使用 `shading_model=1` + `clearcoat` 模拟亮面树脂。
- **运行时补球**（白球重摆 / 开球 8 号重摆）走 `spawnBallEntity()`：`entity_spawn` + 组件 +
  物理体，重新挂到 `S.ballByEntity` 映射。踩坑：**不要从 JS 给 `collision_mask` 写
  4294967295**——API 数值按 float 传递会溢出成 0，球会不与任何东西碰撞而穿桌下落；
  留默认全 1 即可。旧球实体 `entity_destroy` 在帧末销毁，新球下一物理步由
  `physics3d_components_sync` 建体。

### 物理与手感

- Rapier3D 刚体：球半径 0.0325 m、质量 0.17 kg、`ccd_enabled=true`；球摩擦 0.14、恢复 0.93；
  库边恢复 0.80、球床摩擦 0.28；重力 −9.81。
- **滚动阻力在脚本里施加**（`applyRollingFriction`：每帧在物理步前对活动球
  `physics3d_apply_force`，恒定减速 0.30 m/s² + 0.08·v 阻尼）。Rapier 的球在台呢上会近似
  无滑动滚动，仅靠 damping 要 7 s 以上才停；脚本阻力把一杆的滚动压到约 2–3 s，同时保留开球
  的活力。速度低于 0.08 m/s 时阻力线性衰减，不会在零点附近抖动。
- 库边是 6 段静态 cuboid（长边各 2 段避开角袋/中袋、短边各 1 段），床面为整块静态 cuboid
  （球床视觉台呢是单独的平面网格；库边碰撞体与 3D 视觉高度一致），另有 4 面不参与规则的
  外围安全墙。袋口用捕获区判定后销毁球实体（不是真实挖洞的三角网格）。
- 停球判定：所有活动球线速度 ≤ 0.035 m/s 且水平角速度 ≤ 1.2 rad/s 持续 0.25 s；单杆上限 14 s
  强制清零线速度后结算。结算时清零所有活动球线速度。
- 滚动/落袋/接触：`update` 负责积分前后处理与进球检测；`physics_process(dt)` 读本帧接触对，
  记录白球首次碰到的目标球 `first_contact` 与「碰球后是否有球碰库」。首次碰库音效有 70 ms 限频。

### 相机反投影（鼠标瞄准）

`screenToTable(sx, sy, planeY)` 用当前相机位置/目标与 FOV（39°）构造射线：
`forward = normalize(target-pos)`、`right = normalize(cross(forward, up))`、`up' = cross(right, forward)`，
按 1280×720 设计坐标反算 NDC 后与 `y = REST_Y` 平面求交；命中点限制在球桌外扩 0.22 m 内才
更新瞄准角。输入事件坐标与 `input_x/input_y` 同一套设计坐标（sim 的 `world` 空间；真实窗口
由引擎完成窗口→设计坐标映射）。`on_pointer_move` 瞄准、`on_pointer_down` 蓄力、`on_pointer_up` 出杆。

`V` 的杆后视角：相机放在白球后方 0.62 m、高 0.27 m，看向白球前方 0.95 m；`updateCamera` 做
指数平滑，`node_look_at` 每帧重算。转播视角/杆后视角共用同一 fov 与反投影公式。

---

## 测试与验证

### 一键测试

```bash
# 仅台球（需要 Rapier3D 构建；其它构建不会注册这条 CTest）
ctest --test-dir build-3d -R '^billiards_e2e$' --output-on-failure

# 直接跑脚本
bash tests/billiards_e2e.sh "$PWD/build-3d/samples/player/maque_player" \
     "$PWD/games/billiards" /tmp/billiards_e2e
```

`tests/billiards_e2e.sh`（约 22 s，覆盖 10 组）：

| # | 覆盖 |
|---|---|
| ① | 首页加载 + 无窗口截图（渲染插件不可用则 SKIP 77）+ prefab 装配：断言两个 prefab 均展开、根场景只引用不内联房间/桌体/灯光节点、prefab 模板含对应节点 |
| ② | Node 纯逻辑单测：`resolveShotRules` 规则矩阵 + `planShot`（开球/直球/幽灵球/安全球/8 号/确定性）+ 袋口几何 |
| ③ | 首页点击“人机对战”→ `Esc` 回首页 → `H` 帮助 → 点击关闭 → 再开 → `Esc` 退出（完整键鼠 sim 链路） |
| ④ | 双人对战：选第 2 项，玩家 1 开球、换人、玩家 2 用键盘击球 |
| ⑤ | 键盘蓄力 56 帧开球（断言 `power=0.933 speed=5.84 dir=1.000,0.000`）与鼠标瞄准蓄力 30 帧击球（断言 `power=0.500 dir=0.917,0.399`） |
| ⑥ | 关键帧截图：首页 / 瞄准 / 蓄力 / 杆后视角 / 帮助 / 对局 20,900 帧 / 结算 |
| ⑦ | PPM 像素结构断言：非背景占比、台呢绿色占比、亮字、结算遮罩压暗四角 + 标题金色像素、蓄力条暖色填充 |
| ⑧ | `MAQUE_AUDIO_CAPTURE` 抓 WAV：stereo、帧数 > 10000、RMS > 0.002（无音频捕获时跳过） |
| ⑨ | 双 AI 整局两次（`--frames 3200`）：`[game]` 日志逐行一致 + `world_trail` 相同；断言两个 prefab 展开、出现进球、花色确定、`gameover reason=eight_*`；禁止 `shot timeout / escape / rejected / EXC` 与 prefab 加载错误 |
| ⑩ | 结算面板点击“再来一局”：第二次 `ready` 且新一局 AI 重新开球 |

手工验证命令（与脚本等价的关键几项）：

```bash
# 规则/AI 单测（不需要引擎）
cd games/billiards && node tests/rules_and_ai.test.mjs
# → rules_and_ai: PASS (30 tests)

# 双 AI 整局（本机约 3 s；确定性可重复）
MAQUE_HEADLESS=1 MAQUE_STORAGE=mem:// MAQUE_BILLIARDS_DEMO=1 \
  ./build-3d/samples/player/maque_player --frames 3200 games/billiards/game.scn \
  | grep -E '^\[game\] billiards: (ready|gameover|resolve)'

# 截图
MAQUE_HEADLESS=1 MAQUE_STORAGE=mem:// \
  ./build-3d/samples/player/maque_player --shot out.png --shot-frame 20 games/billiards/menu.scn
```

### 测试钩子 / 环境变量

| 变量 | 作用 |
|---|---|
| `MAQUE_BILLIARDS_DEMO=1` | 双方（含玩家 0）都由 AI 托管并缩短思考/瞄准计时；用于整局回归与确定性 |
| `MAQUE_BILLIARDS_AUTOPLAY=1` | 只托管玩家 0（CPU 正常节奏），用于截图/人机演示 |
| `MAQUE_BILLIARDS_MUTE=1` | 首帧静音（同首页 `M` 或 `global 'billiards.mute'`） |
| `MAQUE_BILLIARDS_TRACE_PHYS=1` | 每 30 帧（开杆前 0.42 s 内逐帧）打印最大球速/角速度/活动球数，调物理用 |
| `MAQUE_AUDIO_CAPTURE=<wav>` | 引擎离线抓音（配合 `MAQUE_STORAGE=mem://` 不写 `.maque`） |

### 本次验证结果（Linux，Rapier3D Release 构建，headless Vulkan/RADV）

- `rules_and_ai.test.mjs`：**PASS (30 tests)**。
- `ctest -R '^billiards_e2e$'`：**Passed**（约 21 s）。
- 双 AI 整局：`gameover winner=0 reason=eight_legal shots=11,6 pots=7,4 frames=2988 time=49.80`；
  两次运行日志与 `world_trail` 一致；17 次结算、2 次犯规、0 超时、0 逃逸。
- 截图：7 张 1280×720（`shots/`，由最终生成物 + 最终脚本跑出）。
- 未验证：Windows、macOS、Android、WASM、真实有窗（非 headless）交互、手柄/触摸。

---

## 调参入口

全部在 `config/table.json`，改完重跑 `node tools/gen_assets.mjs`：

| 段 | 关键值 | 说明 |
|---|---|---|
| `table` | `length/width=2.4/1.2`、`ball_radius=0.0325`、`rack_apex_x=0.6`、`head_spot_x=-0.6`、`corner_gap=0.12`、`side_gap=0.112`、`capture_margin=0.006` | 桌/球/袋口捕获区与三角架都从这些派生 |
| `physics` | `ball_restitution=0.93`、`rail_restitution=0.80`、`rolling_decel=0.30`、`rolling_drag=0.08`、`settle_*`、`max_shot_time=14` | 恢复系数决定碰撞弹性；滚动阻力决定停球时间 |
| `shot` | `min_speed=0.75`、`max_speed=6.2`、`charge_time=1.0`、`aim_rate=1.45`、`cue_tilt=0.09`、`turn_lock=0.22` | 力度→速度线性映射；抬杆角只影响观感 |
| `ai` | `think_time=0.85`、`aim_time=0.55`、`min_cut_dot=0.34`、`clear_margin=0.008`、`power_*` | 切角容忍度、遮挡余量、力度估算 |
| `balls/colors/rack` | 16 球编号/类型/颜色、三角架排列、棕/绿/金/青配色 | 球贴图、UI 颜色同步生成 |

> 改物理/球位后整局结果会变化（确定性仍在），`tests/billiards_e2e.sh` 中「整局」只锁事件与确定性，
> 不锁具体比分与帧号；只有单杆参数测试锁 `power=0.933` / `power=0.500` / 方向（跟手感想法的契约）。

---

## 实现备注 / 踩坑记录

- **Prefab 装配**：`scn.PrefabInstance` 展开出的子节点挂在一个壳实体下；`update_world3d` 对壳
  没有 `Transform3D` 时也会按 identity 乘父矩阵，但生成器显式给壳加 identity `scene.Transform3D`，
  保持语义清晰并方便整体移动/显隐。prefab 内灯光同样使用重复 `"type"` 键；key_light 是 club_room prefab
  的第一个方向光，展开后仍是场景首个方向光并承担 CSM 阴影（`lights=5` 与原内联版本一致）。
  抽取前后 `aim.png`/`menu.png` 逐像素一致，双 AI 整局结果不变（仅实体 id/world_trail 因多两个壳节点变化）。
- **场景切换**：`director_load_scene` 会重建根脚本；本包没有做热重载（包场景 P1 未实现），改脚本请重启。
  `on_destroy` 在包脚本里未收到派发，因此音乐 voice 用 `global` 跨场景复用、而不是在
  `on_destroy` 里停（否则回首页音乐会叠两层）。
- **球体贴图方向**：UV 球 `u` 沿经度、`v` 从北极到南极；`u=0.25` 朝 +Z，刚好是转播镜头方向，
  所以开球时号码/白圈正对镜头。球的 3D 旋转由物理写回 `Transform3D.local.rotation`，纹理随球滚动。
- **球桌视觉 vs 物理**：台呢/桌体/袋口/袋圈是 4 个合并网格（cloth/cushion 共用台呢贴图，wood 用木纹），
  物理用 6 段库边 + 床面 + 4 面安全墙；床面顶 y=0、球心静置 y=R。
- **接触回调**：只在 `physics_process(dt)` 里读接触对（`update` 在物理步之前，看到的是上一步）；
  进球与逃逸检测在 `update` 的 `rolling` 分支做。
- **重摆**：`findFreeSpot` 按同心环找不与活动球重叠、不在袋口捕获区的空位；新球实体的
  `freshPos` 在本帧内给规划/引导使用，下一帧物理写回后再读 `node_world_position`。
- **仅剩 8 号**：规则与 AI 都处理了开放球台清光 14 颗的非标准边界，避免无合法目标死锁。
- **测试用屏幕坐标**：`sims/aim_mouse.sim.json` 里的 `(708,284)` 是按当前转播相机（位置
  `(0,2.30,2.30)`、目标 `(0,0.02,0.02)`、FOV 39°）把世界点 `(0.2,0.0325,0.35)` 投影得到的
  设计坐标；改相机后需同步该 sim 与断言方向。

---

## 相关文档

- 验收单：[`ACCEPTANCE.md`](ACCEPTANCE.md)（按 `docs/38` 编写）
- 引擎开发流程：`docs/38-游戏开发协作流程与验收清单.md`
- 3D 物理：`docs/15-动画物理粒子.md` §3.4、`scenes/physics3d/`
- 脚本/包/输入/UI：`USER_GUIDE.md`、`docs/14-脚本.md`、`docs/19-输入与事件分发系统.md`

## 许可 / 资产来源

- 全部网格、贴图、UI 面板、音效与环境音乐由本目录下生成器程序化产出（无第三方素材）。
- 中文字体使用仓库自带 `scenes/fonts/AlibabaPuHuiTi-3-55-Regular.ttf`（SIL OFL 1.1，见 `scenes/fonts/README.md`），
  本游戏目录不复制字体文件。
