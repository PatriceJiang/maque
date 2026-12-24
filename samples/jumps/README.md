# 跳一跳 · 3D 等距复刻（samples/jumps）

用 maque 的 **场景 + JS 资源** 复刻微信小游戏《跳一跳》：
**真正的 3D 场景**（正交等距 Camera3D、PBR 方块、由基础几何体拼出的深蓝小棋子、方向光 + 实时软阴影），
加上原版风格的干净 HUD（左上角块状数字分数、少量飘字 "+N"）与标题/结算界面。

首页与游戏主页面是**两个独立场景**：

- `home.scn` + `home.js`：首页（3D 预览 + 标题 + 玩法说明 + 最高分）
- `game.scn` + `game.js`：游戏主页面（3D 玩法世界 + 分数 HUD + 结算面板）
- `prefabs/box.prefab.json`：两个场景共用的方块模板（首页实例化 2 个，游戏实例化 4 个：上一块 + 当前块 + 下一块 + 1 个过渡重叠槽）

> 玩法与场景切换都在 `home.js` / `game.js` 里；宿主仍是通用 `samples/player`，没有游戏专属 C++。
> 美术/音效由 `tools/make_jumps_*.py` 确定性生成；场景与 prefab 可由 `tools/make_jumps_scene.py` 重新生成。

![标题界面（home.scn）](shot_menu.png)
![游戏中（game.scn）](shot_play.png)
![特殊盒：便利店 +15](shot_special.png)
![结算面板](shot_over.png)

## 运行

推荐用自带启动器（打开 `home.scn` 并默认启用 SDL 音频；引擎在 CI/无头下默认 null 音频后端）：

```bash
./samples/jumps/run.sh
```

Windows：

```powershell
.\samples\jumps\run.cmd
```

也可以手动运行（`MAQUE_AUDIO=sdl|auto` 出声；`off` 静音）：

```bash
# 从首页开始（正常游玩入口）
MAQUE_AUDIO=sdl ./build/samples/player/maque_player samples/jumps/home.scn

# 直接进入游戏主页面（没有首页；测试/调试用，进入后立刻可以蓄力起跳）
MAQUE_AUDIO=off ./build/samples/player/maque_player samples/jumps/game.scn
```

无头截图 / 自动化：

```bash
# 首页截图（home.scn）
MAQUE_HEADLESS=1 MAQUE_WINDOW=0x0 MAQUE_STORAGE=mem:// \
  ./build/samples/player/maque_player --shot menu.png --shot-frame 35 samples/jumps/home.scn

# 游戏主页面 autoplay（自动蓄力到刚好落到下一块中心）+ 截图（game.scn）
MAQUE_HEADLESS=1 MAQUE_WINDOW=0x0 MAQUE_STORAGE=mem:// MAQUE_JUMPS_AUTOPLAY=1 \
  ./build/samples/player/maque_player --shot play.png --shot-frame 160 samples/jumps/game.scn
```

## 操作

| 位置 | 输入 | 作用 |
|---|---|---|
| 首页 | 鼠标左键 / 触摸 / `Space` / `Enter` | **松开时**切换到 `game.scn` 开始游戏（按下的那一次不会带进游戏触发蓄力） |
| 游戏主页面 | 鼠标左键 / 触摸 按住、松开 | 按住蓄力（棋子下蹲压扁、蓄力音调升高），松开起跳；没有额外的蓄力条 |
| 游戏主页面 | `Space` / `Enter` 按住、松开 | 同上（键盘） |
| 游戏主页面 | 结算界面点击 / 按键 | 游戏结束 0.55s 后「再来一次」（这一次按下不会直接蓄力） |
| 游戏主页面 | `Esc` | 任意时刻返回首页 `home.scn`（会重新加载首页并读回最高分；不是暂停） |
| 游戏主页面 | `M` | 静音 / 恢复（不影响存档） |

首页和游戏主页面用 `director_load_scene()` 在帧边界整体切换根场景；`Esc` 回首页后再次点击可重新进入游戏。

## 玩法规则

- **3D 等距世界**：方块在 XZ 平面沿网格前进。相机在 +X/+Z 角俯视，`-Z` 是画面右上、`-X` 是画面左上；
  每一跳从当前块出发，下一块只落在相邻的网格方向（右上或左上），中心距 `D` 随分数从约 `2.35..3.25`
  增长到 `2.60..3.90` 世界单位（方块顶面 1.5×1.5、高 1.0）。
- **蓄力与跳距**：按住最多 1.15s；松开后的跳距 `0.80`（轻点）→ `4.60`（蓄满）线性变化。
  角色始终朝"真实站位 → 下一块中心"方向起跳，空中绕本地 X 轴前空翻 360°。
- **落点**：落点必须落在下一块的顶面正方形内（半边长 `0.75 × 0.92` 宽容）。
  角色停在真实落点，**不会吸附到盒子中心**；下一跳从真实站位起跳，上一跳的偏移会影响下一跳。
- **计分**：
  - 普通落上盒子 `+1`；
  - 距中心 ≤ `0.14` 判"完美"：连击第 n 次完美得 `2n` 分（+2、+4、+6…），非完美清零连击；
  - 特殊盒 **完美**落点给固定奖励（连击继续保留）：`井盖 +10`、`便利店 +15`、`音乐盒 +30`；
  - 特殊盒按绝对序号循环：`idx % 12 == 4` 井盖、`== 8` 便利店、`== 0` 音乐盒（首块 0 号为普通块）；
  - 普通块按 `idx % 4` 轮换外观：`1 = band`（白色夹层条）、`2 = dots`（白色圆点）、`3 = plain`；
    特殊盒覆盖同余 0 的位置，所以每 4 块就有一个特殊盒/三种普通风格交替。
- **失败**：没踩到下一块（跳短/跳过头）→ 棋子旋转坠落 → 结算面板展示本局得分、完美次数、
  最高连击、最高分与"新纪录"，并提示「点击屏幕 / 空格 再来一次」「Esc 返回首页」。
- **背景**：3D 相机 `clear_color` 是柔和纯色；随进度每 8 块在 **浅青 → 浅黄 → 浅绿 → 浅紫** 间平滑过渡。
- **存档**：最高分以 `jump_best` 写入引擎 `storage`；默认是 `<场景目录>/.maque/…/jump_best`。
  首页和游戏主页面在同一目录，默认 `file://<场景目录>/.maque` 是同一份存档，进入游戏得分后
  `Esc` 回首页会读回最新最高分。
  > 注意：引擎切场景会重建 `storage`；`MAQUE_STORAGE=mem://` 是每次场景加载都全新的内存档，
  > 只适合单场景测试。跨首页/游戏的存档联动请用默认文件档或 `MAQUE_STORAGE=file://<目录>`。

## 页面结构与切换

```text
samples/jumps/
├── home.scn             首页场景（14 个根实体，tools/make_jumps_scene.py 生成）：
│                        Camera3D（focus (0,-1.3)）+ Light + ShadowMaterial 地面、
│                        2 条方块 prefab 实例引用（source + name_prefix: box_0_/box_1_）、
│                        棋子角色（底座 Cylinder + 身体 Cone + 颈环 Torus + 头 Sphere）、
│                        2D 标题/浅色柔光蒙版/最高分/玩法说明/开始提示
├── home.js              首页脚本：配置 3D 预览（浅青 plain 块 + 粉色 band 块）、
│                        角色呼吸/标题浮动/提示闪烁、读取 jump_best；松开点击/空格/回车 →
│                        director_load_scene(game.scn)。不消费 rng、不跑玩法逻辑
├── game.scn             游戏主页面场景（39 个根实体，tools/make_jumps_scene.py 生成）：
│                        Camera3D（focus (0,0)）+ Light + ShadowMaterial 地面、
│                        4 条方块 prefab 实例引用（source + name_prefix: box_0_..box_3_）、
│                        棋子角色、3D 特效池（Torus 光环 ×3、Sphere 星火 ×8）、
│                        2D 结算面板 + 左上角块状分数数字 ×6 + 飘字标签 ×4
├── game.js              全部玩法：输入状态机、路径生成、蓄力/跳跃/落点、计分/连击、
│                        正交相机平滑跟随、世界→屏幕投影（飘字）、背景纯色过渡、音效、
│                        storage 存档、Esc 回首页（director_load_scene(home.scn)）
├── prefabs/box.prefab.json
│                        独立方块模板（tools/make_jumps_scene.py 生成）：
│                        根节点 root + cube、band×2、dots×8、井盖×2、便利店×6、音乐盒×3
├── art/                 2D UI 素材（由 tools/make_jumps_art.py 生成）
│                        title.png / menu_overlay.png / overlay.png / panel.png / digit_0..9.png
├── audio/               程序化 WAV（由 tools/make_jumps_audio.py 生成）
├── run.sh / run.cmd     带音频的启动器（打开 home.scn）
├── shot_*.png           预览截图
├── CMakeLists.txt       注册 4 个 CTest
└── README.md
```

- **两个根场景**：没有嵌套 `SceneInstance`，切换时旧场景整体卸载、新场景重新装配，
  因此首页不会占用游戏世界的相机/特效/UI 状态；游戏主页面也不带菜单遮罩。
- **首页启动时机**：首页在 `on_pointer_up` / `on_key_up` 里才调用 `director_load_scene`。
  这样切换时点击/按键已经松开，不会在新场景里收到有效的按下而立刻蓄力。
- **模拟器游标**：引擎的 `MAQUE_SIM` 是整场运行的帧索引事件流；切场景时保留游标
  （不重新装载场景文件，已过期事件不会在新场景重放）。`jumps_smoke` 断言首页→游戏只加载一次 sim。
- **3D 预览**：首页只实例化 2 个 prefab 方块（初始浅青 plain 块与 `-Z` 方向 2.6 处的粉色 band 块），
  相机拉近对准预览；游戏主页面使用 4 个方块槽（3 个可见槽：上一块 + 当前块 + 下一块，
  外加 1 个过渡重叠槽），相机跟随"当前块↔下一块"中点。
  可见范围只提前显示当前块之后的 1 个桩，保持接近原版的干净画面；新桩出现时从地面长出
  （缩放 + 上升，缓入缓出），旧桩离开时缩小沉回地面（缓入缓出）。过渡期间新旧桩在不同槽上，
  不换槽、不瞬移；额外那 1 个槽专门承接重叠的两段过渡。
- **方块 prefab**：两个场景都不内联方块数据，而是用
  `{source: "prefabs/box.prefab.json", name_prefix: "box_k_"}` 平级展开。prefab 根 `root` 被加上实例前缀
  （`box_0_root`…），子节点沿用模板名（`cube` / `band_0..1` / `dot_0..7` / `manhole_*` / `store_*` / `music_*`）；
  `game.js` / `home.js` 用 `node_find_child(根, 名字)` 找部件（不依赖全局唯一的子节点名）。
  模板是 1.5×1.5×1.0 的 PBR Cube + 三种普通装饰（白色夹层条 / 白色圆点）与三种特殊盒装饰
  （金属井盖环+盖板 / 红白雨棚+招牌 / 黑胶唱片+金环+标签）。运行期只 `node_set_active` +
  改材质颜色/金属度/粗糙度，不 spawn/destroy，也不动态加组件。
  > 4 个实例复用同名子部件，运行期 stderr 会打印一条 `实体重名 …（例如 'cube'）` 提示，属预期。
- **角色**：深蓝小棋子（Cylinder + Cone + Torus + Sphere），pivot 在 `y=0.70`；蓄力时以脚底为基准
  压扁（Y 缩、XZ 略胀），起跳绕本地 X 轴翻转，落地回弹，失败时旋转坠落。
- **光照与阴影**：一盏方向光（`shadow_mode = Soft`、1024² shadow map、3×3 PCF）投出实时阴影；
  背景地面是一张巨大的 `shading_model = 9`（ShadowMaterial）透明 Plane，只显示落在背景上的阴影，
  不遮住 `clear_color` 的纯色背景 —— 这就是截图里方块/棋子落在背景上的左下方灰影。
- **HUD 是 2D 叠在 3D 之上**：引擎先渲染 3D 层，再画 2D/UI 层，所以 `scn.Label` 与 UI 贴图可以
  直接叠在 3D 游戏画面上。左上角分数用自绘块状数字 `digit_0..9.png` 拼成（最多 6 位）；
  飘字 "+N" 通过脚本里的正交投影公式把落点世界坐标换算成屏幕坐标。
- **确定性**：固定 dt；只在 `game.js` 生成路径时调用引擎 `rng()`（首页不消费 rng）；
  特效/星火不使用随机数；同输入两次回放 `world_trail` 与落点序列逐条一致。
- **测试钩子**（只布场/驱动，不跳过任何判定）：
  - `MAQUE_JUMPS_AUTOPLAY=1`：`game.js` 自动蓄力到"恰好能落到下一个盒子中心"的时间后松开，
    照常走松开→抛物线→落点判定→计分/连击/特殊盒；
  - `MAQUE_JUMPS_MUTE=1`：`game.js` 首帧静音（`M` 键也可切换）。

## 重新生成素材与场景

```bash
python3 tools/make_jumps_art.py     # → samples/jumps/art/*.png（标题/遮罩/面板/块状数字；确定性）
python3 tools/make_jumps_audio.py   # → samples/jumps/audio/*.wav（纯标准库合成）
python3 tools/make_jumps_scene.py   # → samples/jumps/home.scn + game.scn + prefabs/box.prefab.json
```

`make_jumps_scene.py` 也可用 `--home-out` / `--game-out` / `--prefab-out` 分别指定输出路径。
音效为原创合成：开始三连音、可升调蓄力循环、起跳滑音、落地闷响、完美三连音、收银叮咚、
八音盒小旋律、失败下滑音。视觉风格为对照原版的原创实现（等距纯色背景、棋子、夹层/圆点方块、
井盖/便利店/音乐盒特殊块），不包含官方模型/贴图/音乐资源。

## 测试

```bash
ctest --test-dir build -R '^jumps_' --output-on-failure
```

| CTest | 覆盖 |
|---|---|
| `jumps_smoke` | 首页真实指针点击（松开触发）→ 游戏主页面，首页真实键盘开始；跨场景不残留按下、不自动跳跃；方块 prefab 展开 2（首页）+4（游戏）=6 个实例；sim 场景器只加载一次；首页→游戏→完美→`Esc` 回首页且最高分 2 通过 `file://` storage 读回 |
| `jumps_play` | 直接运行 `game.scn`：prefab 展开 4 个实例；autoplay 1500 帧全部完美、连击 +2/+4、井盖+10/便利店+15/音乐盒+30、两次回放 `world_trail` 与落点序列一致 |
| `jumps_input` | 直接运行 `game.scn`：真实指针按住 29 帧（483ms）松开 → 首跳完美 +2；轻点 4 帧失败 → 结算 → 0.55s 后点击重开；空格键盘按住 29 帧完美落点；`Esc` 返回首页 → 首页再次点击进入游戏且无多余跳跃 |
| `jumps_audio` | 直接运行 `game.scn`：`MAQUE_AUDIO=capture` 离线抓音，开始/蓄力/起跳/落地音效抓取 WAV 非静音（RMS） |

> 测试里 stdout（game/runtime 日志）与 stderr（obs JSON 事件）分开落盘，避免超时事件把 game 日志行插断。
> `jumps_smoke` 的跨页面存档联动用临时 `file://` 目录，其余测试用 `MAQUE_STORAGE=mem://`。

手动验证存档（跨场景 / 跨进程）：

```bash
rm -rf /tmp/jumps_store
# 直接跑 game.scn：autoplay 300 帧，最高分 22 → 写入 /tmp/jumps_store
MAQUE_HEADLESS=1 MAQUE_WINDOW=0x0 MAQUE_STORAGE=file:///tmp/jumps_store \
  MAQUE_JUMPS_AUTOPLAY=1 MAQUE_MAX_FRAMES=300 \
  ./build/samples/player/maque_player samples/jumps/game.scn
# 再打开首页（home.scn）：日志里 jumps_home: ready … best=22 即读取成功
MAQUE_HEADLESS=1 MAQUE_WINDOW=0x0 MAQUE_STORAGE=file:///tmp/jumps_store \
  MAQUE_MAX_FRAMES=5 \
  ./build/samples/player/maque_player samples/jumps/home.scn
```

## 已知边界（本样例的取舍）

- 玩法按原版核心机制复刻：按住蓄力/松开起跳、完美连击、特殊盒奖励、最高分本地存档；
  没有微信好友排行、皮肤、原版官方模型/动画/音乐，也没有暂停。
- 角色是没有贴图的程序化基础几何体小棋子（风格化近似），方块用规则几何 + 夹层/圆点/特殊装饰表达原版观感。
- 特殊盒的出现间隔与奖励倍率（每 4 块一个、10/15/30）是本复刻自己的可玩性取舍；
  规则集中在 `game.js` 顶部，易改。
- 落地判定是解析几何（顶面正方形 + 完美半径），不走物理引擎刚体碰撞；因此完全确定性、可回放。
- 首页只做静态 3D 预览与标题/说明，不播放音乐也不跑演示动画；游戏音效从进入 `game.scn` 开始。
