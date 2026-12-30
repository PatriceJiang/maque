# 回声盲道 · ECHO CANE

用 [maque](https://github.com/PatriceJiang/maque) 做的盲人拐杖回声迷宫游戏：**画面几乎全黑，只能靠敲击地板的回声辨路**；
三关结束后黑幕散去，镜头升起，完整渲染整座 3D 迷宫与你的行走轨迹。所有声音——拐杖声、墙面回声、
环境里的车流 / 狗吠 / 猫叫 / 滴水 / 风声——都在运行时由 JS DSP 合成，**没有任何音频资产文件**。

![关键帧总览](shots/contact_sheet.png)

> 独立游戏包：`maque.package.json` + `menu.scn` + `game.scn` + 3 个关卡 prefab + ESM 脚本 + 生成器。
> 同时给引擎补了一组通用实时音频能力（PCM 合成播放、样本级延迟、脚本 3D 声像/听者、双耳 HRTF-lite），
> 单测与说明见 [`docs/30-音频集成方案.md`](../../docs/30-音频集成方案.md)。

---

## 快速开始

```bash
# 1) 构建（默认即可；不依赖 Rapier3D）
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --target maque_player maque_gfx --parallel

# 2) 从仓库根目录启动（默认中文字体按 cwd 解析；脚本会自动切到仓库根）
games/echo-maze/run.sh
# 等价于（注意 MAQUE_AUDIO=auto：引擎音频默认是 null，不出声！）
MAQUE_AUDIO=auto ./build/samples/player/maque_player games/echo-maze/menu.scn
```

- **必须从仓库根目录运行**（或直接用 `run.sh`，它会 `cd` 到仓库根）：默认中文字体来自
  `scenes/fonts/AlibabaPuHuiTi-3-55-Regular.ttf`。
- `run.sh` 会优先用 `build-3d/`、否则用 `build/` 下的 `maque_player`，并在未显式设置时把
  `MAQUE_AUDIO` 设为 `auto`（有可用设备就出声，失败自动回退 null）。想静音调试请显式传 `MAQUE_AUDIO=null`。
- **强烈建议戴耳机**：回声是 3D 声像 + 双耳近似；左右转头可以分辨前后。
- 无窗口 / CI 示例：

```bash
MAQUE_HEADLESS=1 MAQUE_STORAGE=mem:// MAQUE_ECHO_LEVEL=0 MAQUE_ECHO_BOT=1 \
  ./build/samples/player/maque_player --frames 1261 --shot out/reveal0.png --shot-frame 1260 \
  games/echo-maze/game.scn
```

### Android 版本

Android 模板会把 `games/echo-maze` 的运行期文件（`maque.package.json`、`menu.scn`、`game.scn`、
`prefabs/`、`assets/tex/`、`scripts/`）stage 进 APK 的 `assets/games/echo-maze/`，并把
`games/echo-maze/menu.scn` / `game.scn` 加入场景索引；在手机/模拟器的场景列表里点
**`games/echo-maze/menu.scn`** 即可进入首页。

```bash
# 首次：准备 SDL 源码与 wgpu-native（本机已有 .deps/SDL 与 jniLibs 可跳过）
sh android/setup-deps.sh

cd android
export JAVA_HOME=/opt/jdk-21                    # JDK 17+ 均可
export ANDROID_HOME=$HOME/Android              # SDK 35 / NDK 27.3.13750724 / CMake 3.22.1
./gradlew :app:assembleDebug                   # 默认 arm64-v8a
# 需要同时支持 x86_64 模拟器 / Waydroid：
./gradlew :app:assembleDebug -PmaqueAbis=arm64-v8a,x86_64

# APK：android/app/build/outputs/apk/debug/app-debug.apk（真机 adb install -r 即可）
adb install -r app/build/outputs/apk/debug/app-debug.apk

# 校验 APK 含全部场景 + echo-maze 包 + 原生库（在仓库根执行）
python3 tests/android_apk_verify.py android/app/build/outputs/apk/debug/app-debug.apk scenes
```

- Android 宿主（`configure_mobile_defaults`）默认设置 `MAQUE_AUDIO=auto` 与 `MAQUE_TOUCH_UI=1`；
  《回声盲道》检测到 `MAQUE_TOUCH_UI=1` 后自动切换触屏布局（桌面不受影响）。
- 桌面侧可用 `MAQUE_TOUCH_UI=1` 预览/测试触屏布局（见 `sims/touch_play.sim.json`）。
- 进入游戏后底部 Android 场景栏（Home / Prev / Next）由 `MaqueActivity` 原生绘制；
  游戏内所有操控与状态都布局在它上方，`Home` 回竖屏场景列表，`Prev/Next` 可切换场景。
  `F2/F4` 调试按钮在右上角，触屏模式的时间/步数已左移让位。
- 触屏顶部「调试」按钮（或外接键盘 `V`）循环 黑幕 → 第一人称场景 → 俯瞰全景，可在手机上直接看到 3D 场景；
  原有 `F2`（stats）/ `F4`（引擎选项：RenderFactor 等）调试面板保留。

| Android 对局（触屏虚拟按键） | Android 调试视角：第一人称场景（真机） |
|---|---|
| ![Android 对局](shots/android_play.png) | ![Android 调试场景](shots/android_debug_scene.png) |

（上图为 Android 17 arm64 真机截图：底部 Home/Prev/Next 与右上 F2/F4 为 Android 宿主原生控件。）

---

## 操作

| 输入 | 作用 |
|---|---|
| `W` / `S` 或 `↑` / `↓` | 前进 / 后退 |
| `A` / `D` | 左右平移（不改变朝向） |
| `Q` / `E` 或 `←` / `→` | 左转 / 右转 |
| 按住 `空格` 或 鼠标左键，松开 | 蓄力 → 敲击拐杖（唯一探测动作） |
| `H` | 打开 / 关闭操作说明（对局中暂停移动与计时） |
| `M` | 静音 / 恢复（跨场景保留） |
| `V` | 调试视角：正常黑幕 → 第一人称场景 → 俯瞰全景 → 正常（不改变玩法/计时；触屏顶部有「调试」按钮） |
| `R` | 重开本关 |
| `Esc` | 对局中返回菜单并停止本局全部声音；帮助打开时先关帮助 |
| 结算界面 | 鼠标点按钮，或 `R` 再来一次、`Enter` / `N` 下一关、`Esc` 返回菜单 |
| 首页 | 鼠标点击，或 `↑`/`↓`（`W`/`S`）+ `Enter`/`Space`；`H` 帮助，`M` 声音，`Esc` 退出 |

游戏中画面只有：关卡/任务、用时/步数/敲击次数、中央敲击回声环（纯状态，不含场景信息）、
底部力度条（轻 / 中 / 重三段）与操作提示。**没有地图、没有方向指示、没有墙体高亮**——只有声音。

**触屏（Android，`MAQUE_TOUCH_UI=1`）**：左下六个圆形按钮 = 左转 / 前进 / 右转 / 左移 / 后退 / 右移
（可同时按住方向键与蓄力键）；右下大圆钮按住蓄力、松开敲击（颜色与百分比随力度变化）；
顶部 = 帮助 / 声音 / 调试 / 重开；「调试」按钮循环 黑幕 → 第一人称场景 → 俯瞰全景，方便直接看到 3D 场景；
首页、帮助、结算卡均有触屏布局，并避开 Android 底部场景栏。Android 原有的 F2（stats）/ F4（引擎选项）调试按钮仍可用。

---

## 玩法与关卡

| 关卡 | 任务 | 迷宫 | 环境声预设 | 终局 3D 场景 |
|---|---|---|---|---|
| 第一夜 · 寄存间 | 找到出口 | 9×9 格 | 远处车流、夜雨、通风；驶过汽车 / 滴水 / 狗吠 / 喇叭 | 混凝土+木板+玻璃+金属墙、木箱/木桶/货架/水洼 |
| 第二夜 · 旧物仓 | **找到钥匙，再找到出口** | 11×9 格 | 车流、雨、通风；猫叫 / 狗吠 / 汽车 / 滴水 / 喇叭 | 木板+织物+金属墙、旧沙发/货架/木箱、金钥匙基座 |
| 第三夜 · 地下车库 | 找到出口 | 13×11 格 | 车流、通风、机组低鸣；频繁驶过的汽车 / 喇叭 / 狗 / 滴水 / 猫 | 混凝土+金属+玻璃+织物墙、路锥/车位线、右侧延伸平台上的停放车辆 |

- 每关迷宫由 `config/game.json` 中的行列数与种子确定性生成（DFS 完美迷宫 + 少量环路）；
  出口取距起点最远的死路，门嵌在出口格相邻的墙格；`key_exit` 关卡的钥匙取另一处较远死路。
- 出口门、钥匙都是**声学地标**：门是一记低沉的「咚」（带门锁片泛音），钥匙是两声清脆的「叮—铃」；
  在视线可达且距离在本次敲击可听半径内就会混进回声里，距离越近越响。
- 第二关没拿到钥匙走进出口格只触发一次「门锁」闷响与提示，不结算；离开再进会再次上锁。
- 钥匙在死路格中心，靠近 0.72 m 自动拾取；HUD 与提示音确认，之后出口才会打开。
- 通关评价 `S / A / B`：用时与累计敲击能量（`Σ power²`）都不超过关卡 par 为 `S`，均不超过 1.5×/1.6× 为 `A`，
  其余为 `B`（数值在 `config/game.json` 的 `grade` 与各关 `par_time` / `par_noise`）。

### 拐杖力度（`config/game.json → cane`）

按住蓄力 0.95 s 满，松开时按 `power = 0.16 + 0.84 × charge` 结算；每次敲击冷却 0.32 s。

| 力度区间 | 名称 | 可听半径 `2.2 + 7.4×power` | 体验 |
|---|---|---|---|
| `power ≤ 0.40` | 轻敲 | 约 3.4–5.2 m | 只听见近墙 / 近处门缝与钥匙；轻、不打扰环境声；适合贴墙摸路 |
| `0.40 < power ≤ 0.72` | 中敲 | 约 5.2–7.5 m | 探清当前走廊与相邻路口；材质的远近层次更清楚 |
| `power > 0.72` | 重敲 | 约 7.5–9.6 m | 远端墙面与门/钥匙地标都能听见，回声更亮、更厚、环更大 |

力度同时影响：直达声亮度/厚度、可听半径（越远越早被截掉）、直达声与回声总增益；
重敲在开阔处能听到更多墙面与二阶回声，轻敲在近处更干净。HUD 力度条按 `light_max` / `mid_max` 分段。

---

## 回声与实时音频

### 1）回声怎么算（`scripts/lib/maze-model.js → computeEchoes`）

每次敲击在玩家位置实时求解，不读预计算表：

- **一阶墙面回声（24 条射线）**：2D 网格 DDA 命中最近墙格，按网格坐标读取该墙格的声学材质；
  沿墙布 24 条射线（固定相位避免总打墙角）。声程 = 2 × 到墙距离，延迟 = 声程 / 343 m/s，
  到达方向 = 命中点相对听者的方位。超过本次可听半径的墙不发声（这就是力度影响“听得远不远”的机制）。
- **二阶漫反射回声（12 条射线）**：玩家 → 墙 1（镜面反射）→ 墙 2（漫反射）→ 听者。
  到达方向取墙 2 的命中点，声程 = d1 + d2 + d3，延迟 = 声程 / 343，音色取墙 2；总声程过远则省略。
- **地标回声**：向出口门墙格中心 / 钥匙格中心单独发一条视线射线。若第一面墙就是门墙格（或到钥匙中心
  无遮挡）且距离在半径内，就加入专属材质回声（`door` / `key`）；拿到钥匙后不再生成钥匙回声。
  因此 24 条射线不会“刚好错过”细小地标，听觉上却和普通墙面明显不同。
- **材质**：墙面按分区涂成混凝土 / 木板 / 金属 / 玻璃 / 织物（外观 PBR 材质与声学材质同源）。
  每种材质有独立反射率、吸收系数、音色核和音高；例如织物反射率 0.42、吸收 0.30，回声又轻又闷；
  金属反射率 0.93、吸收 0.025，回声亮且长。每关的配色分区在生成时同时写入 prefab 与运行时配置。
- **增益**：`strengthGain × 材质反射率 × exp(-吸收 × 声程) × (一阶/二阶/地标系数)`；
  再由引擎做 3D 距离衰减与声像。最多 24 + 12 + 2 个回声 voice（+ 直达声），留在 64 路混音池内。
- 事件按到达时间排序；所有计算只用固定参数与输入位置/力度，**确定性**，同输入逐帧可复现。

### 2）实时合成（`scripts/lib/audio-synth.js`，无音频文件）

- **每次敲击**即时合成拐杖声：噪声瞬态 + 低频地板闷响 + 木质共振 + 随力度变亮的高频 tick，按力度种子化。
- **回声核**（启动时按材质生成短 PCM）：混凝土、木板、金属、玻璃、织物、出口门、钥匙，各带不同衰减与泛音。
- **环境循环**（16 kHz 无缝交叉淡化）：`traffic_bed`、`rain`、`vent`、`hum`。
- **环境事件**（24 kHz）：`car`（驶过引擎+胎噪，2.6 s）、`horn`（双音喇叭）、`dog`（三声吠叫）、
  `cat`（滑音喵叫）、`drip`（连续水滴）；另有 48 kHz 提示音 `pickup`、`locked`、`finish`。
- 所有噪声用固定种子的 PRNG；同一力度/材质的输出逐采样确定；合成器有独立 Node 单测。
- 启动时按当前关卡的环境预设预合成所需循环与事件；敲击声每次实时合成；同一进程内切换关卡会重新创建音频管理器。

### 3）引擎侧：实时 PCM + 样本级延迟 + 双耳近似

脚本合成出的 float32 PCM 直接交给引擎混音器播放，并由引擎完成排程与空间化：

- `audio_play_pcm(data, sample_rate, channels, volume, loop, delay, bus)`：上传运行时 PCM → 临时 clip → 混音器 voice，
  返回 8 字节 voice 句柄（0 字节=失败）；`bus: 0=sfx 1=music 2=ambience 3=ui`。
- `delay` 是**样本级起始延迟**（`mq_audio_voice_desc.delay`，0..10 s）：JS 算出的回声到达时间直接交给混音线程按帧跳过，
  不受 60 Hz 脚本帧抖动影响；`Mixer::update` 逻辑时钟同样等待延迟。
- `audio_set_spatial(voice, x,y,z, panning, attenuation, min,max)` 与 `audio_set_listener_3d(...)`：
  脚本 voice 与组件音源走同一套 3D 空间化。
- **`panning=2`（HRTF）双耳近似**（双声道输出、单声道源）：
  - ILD：声源方位在听者右向量上的投影 → 等功率左右增益；
  - ITD：对侧耳延迟最多约 0.66 ms（Woodworth 近似，64 样本历史缓冲线性插值）；
  - 头影/后方低通：对侧耳、后方声源一阶低通更闷；正后方另加约 0.72 增益；
  - 由此左右耳有可听的**时间差、响度差与前后音色差**，而不只是左右 pan。
- 环境声同样 3D：驶过车辆是沿建筑外侧移动的 3D 声源（每帧 `audio_set_spatial` 更新位置），
  狗/猫/喇叭在建筑外角或侧面，滴水放在迷宫内部某个墙格；循环底噪为 2D 床，`vent` / `hum` 为 3D 固定声源。
- 环境事件由关卡种子驱动的独立 PRNG 按 `interval` 调度；权重从预设事件表抽取；暂停帮助时不调度。
- 静音用 `audio_master_volume(0/AUDIO.master)`；AUDIO.master=0.86 留出混音余量，避免多回声叠加削波。
- 返回菜单/重开/下一关时停止本局循环、移动声源和残留一次性 voice，避免声音跨场景泄漏。

---

## 终局 3D 揭示

通关时：

1. 隐藏 HUD，`echo: complete` 记录用时/步数/敲击/响度/评价；
2. 点亮**已访问格子的发光轨迹点**，把玩家化身（胶囊身体 + 围巾 + 盲杖 + 红杖尖）移到最终位置并朝向最终朝向；
3. 隐藏的 3D 场景一直真实渲染在黑色 HUD 之下：此时黑幕淡出、镜头从第一人称位置 1.8 s 平滑升到整座迷宫的
   俯瞰取景（`fitOverview` 自动取景 + 极慢左右环视），并停在左侧结果卡旁的完整 3D 场景上；
4. 结果卡展示关卡、用时、步数、敲击、响度、走过格子、评价与说明，以及可用鼠标点击的按钮。

3D 场景全部由生成器用内建图元（Cube/Sphere/Cylinder/Cone/Plane/Torus/Capsule）搭出：
地面按格铺砖、墙体+墙帽、不同材质墙面（程序化纹理 + 配色）、出口门框/门板/把手/发光出口牌、
门顶 3D 点光、钥匙与基座/金钥匙、落地灯与发光灯泡、木箱堆/木桶/货架/旧沙发、路锥/车位线、
水洼、外墙管道、玩家化身、每格轨迹点；第三关右侧延伸平台有可辨认的停放车辆（车身/座舱/车轮/车灯）。
场景用 1 盏带软阴影的主方向光 + 1 盏冷色补光 + 最多 4 盏点光（门/钥匙/两盏落地灯，≤8 盏限制）。
`MAQUE_RENDER3D_INFO=1` 可见每帧 active lights=5–6、draws≈170–290。

---

## 画面

| 首页 | 操作说明 |
|---|---|
| ![首页](shots/menu.png) | ![帮助](shots/help.png) |
| **游戏内：蓄力（几乎全黑）** | **游戏内：敲击后的状态环** |
| ![蓄力](shots/play_charge.png) | ![敲击](shots/play_tap.png) |
| **终局 3D · 寄存间** | **终局 3D · 旧物仓** |
| ![寄存间](shots/reveal_storage.png) | ![旧物仓](shots/reveal_old_store.png) |
| **终局 3D · 地下车库** | |
| ![地下车库](shots/reveal_garage.png) | |

生成命令（Release 构建；`--shot` 直接写 PNG）：

```bash
P=./build-3d/samples/player/maque_player; G=games/echo-maze
MAQUE_AUDIO=null MAQUE_HEADLESS=1 MAQUE_WINDOW=0x0 $P --shot $G/shots/menu.png --shot-frame 24 --frames 25 $G/menu.scn
MAQUE_AUDIO=null MAQUE_HEADLESS=1 MAQUE_WINDOW=0x0 MAQUE_SIM=$G/sims/menu_help_shot.sim.json $P --shot $G/shots/help.png --shot-frame 24 --frames 25 $G/menu.scn
MAQUE_AUDIO=null MAQUE_HEADLESS=1 MAQUE_WINDOW=0x0 MAQUE_ECHO_LEVEL=0 MAQUE_SIM=$G/sims/human_tap_turn.sim.json $P --shot $G/shots/play_charge.png --shot-frame 90 --frames 91 $G/game.scn
MAQUE_AUDIO=null MAQUE_HEADLESS=1 MAQUE_WINDOW=0x0 MAQUE_ECHO_LEVEL=0 MAQUE_SIM=$G/sims/human_tap_turn.sim.json $P --shot $G/shots/play_tap.png --shot-frame 100 --frames 101 $G/game.scn
MAQUE_AUDIO=null MAQUE_HEADLESS=1 MAQUE_WINDOW=0x0 MAQUE_ECHO_LEVEL=0 MAQUE_ECHO_BOT=1 $P --shot $G/shots/reveal_storage.png --shot-frame 1260 --frames 1261 $G/game.scn
MAQUE_AUDIO=null MAQUE_HEADLESS=1 MAQUE_WINDOW=0x0 MAQUE_ECHO_LEVEL=1 MAQUE_ECHO_BOT=1 $P --shot $G/shots/reveal_old_store.png --shot-frame 1650 --frames 1651 $G/game.scn
MAQUE_AUDIO=null MAQUE_HEADLESS=1 MAQUE_WINDOW=0x0 MAQUE_ECHO_LEVEL=2 MAQUE_ECHO_BOT=1 $P --shot $G/shots/reveal_garage.png --shot-frame 3200 --frames 3201 $G/game.scn
```

（`MAQUE_AUDIO=null` 只影响截图时是否打开设备；脚本仍会合成并走逻辑播放。）

---

## 结构

```text
games/echo-maze/
  maque.package.json         # 包清单（JS only，ESM）
  package.json               # Node 工具/单测："type": "module"
  ACCEPTANCE.md              # docs/38 验收单
  run.sh                     # 启动脚本（cd 仓库根；默认 MAQUE_AUDIO=auto）
  config/game.json           # ★ 唯一内容/数值真相
  menu.scn                   # 首页（2D，生成）
  game.scn                   # 对局（camera + 3 个关卡 prefab 壳，生成）
  prefabs/level_*.prefab.json# 每关完整 3D 迷宫（生成）
  assets/tex/                # 5 张细节贴图 + 出口牌 + 8 张 UI 贴图（生成；无音频）
  scripts/
    menu.js                  # 首页：关卡列表、帮助、静音、回声环动画
    game.js                  # 对局：输入、碰撞、蓄力、任务、HUD、3D 揭示、bot 测试钩子
    lib/
      maze-model.js          # 纯逻辑：寻路/碰撞/DDA/回声求解/评价（Node 可 import）
      audio-synth.js         # 纯合成：拐杖/材质回声核/环境循环与事件/提示音
      echo-audio.js          # 引擎桥：PCM 播放、延迟排程、HRTF 空间化、环境调度
      ui.js                  # 2D Label/Sprite 小工具
      help.js                # 帮助覆盖层（菜单/对局共用）
    gen/config.js            # 生成：运行期常量
  tools/
    gen_world.mjs            # 迷宫生成 + prefab/scene/运行期配置生成（确定性）
    gen_tex.mjs              # PNG 细节贴图/UI 贴图/出口牌
  sims/                      # 输入回放：菜单流程、人工敲击、门锁分支、结算链、bot 截图等
                             #   touch_play.sim.json = 触屏按钮（MAQUE_TOUCH_UI=1）回归
                             #   debug_view.sim.json = V 键 黑幕→第一人称→俯瞰 调试视角回归
  tests/echo_model.test.mjs  # Node 纯逻辑 + 合成单测（1382 项断言）
  shots/                     # 7 张 1280×720 桌面 PNG + contact_sheet.png + 2 张 Android 真机截图
```

### 生成器与共享数据

`config/game.json` 是唯一真相：迷宫尺寸/种子/环路、任务、材质声学+外观参数、力度区间/半径/增益、
环境声预设、各关 par、UI 配色、视觉配色、相机取景参数。改完运行：

```bash
cd games/echo-maze
node tools/gen_world.mjs      # 重新生成 prefabs / scn / 贴图 / scripts/gen/config.js
node tests/echo_model.test.mjs
```

- 生成物**不手改**；同一输入重跑逐字节一致（`echo_maze_e2e.sh` 会计算生成物 hash、重跑生成器并比较）。
- `config/game.json → levels[*].seed` 改变迷宫；墙材质按 3×3 格分区轮换并补齐所有材质；
  每关灯位、道具、水洼、车库车辆位置均由种子和布局推导。
- `game.scn` 只含 camera + 3 个 `scn.PrefabInstance` 壳；关卡 prefab 内全部节点带 `l<关卡序号>_` 前缀，
  脚本按 `l<idx>_avatar`、`l<idx>_trail_<x>_<y>` 等名字取节点，避免重名。
- 灯光组件使用与 billiards 相同的占位键序列化技巧（`render.Light` 的组件 `type` 与数值 `type` 同名）。

---

## 测试与验收

```bash
# 纯逻辑 + 合成器
node games/echo-maze/tests/echo_model.test.mjs

# 完整端到端（约 2 分钟 Debug；本次实测 126.6 s）
bash tests/echo_maze_e2e.sh "$PWD/build/samples/player/maque_player" "$PWD/games/echo-maze" /tmp/echo_maze_e2e

# 已在 samples/player/CMakeLists.txt 注册为 echo_maze_e2e（不要求 Rapier3D）
ctest --test-dir build -R '^(audio|audio_e2e|echo_maze_e2e|codegen_drift)$' --output-on-failure
```

`echo_maze_e2e.sh` 覆盖（日志 + 像素 + WAV 分析）：

1. Node 单测（1382 项断言）：配置/迷宫不变量、寻路、移动碰撞/滑墙、DDA、回声求解
   （力度→范围/数量、材质反射/吸收、门/钥匙地标、二阶声程、评价、按键区间）、全部合成器确定性/非静音/循环接缝；
2. 生成器确定性（hash 前后一致）；
3. 首页加载 + 截图 + prefab 结构（3 个 prefab 引用、灯光/化身/出口牌/轨迹点、不内联几何）；
4. 首页帮助开/关（点击 + Esc）、静音开/关、点击选关、进对局、Esc 回菜单、ESC 退出 + 帮助覆盖层截图；
5. 人工输入回放 `human_tap_turn.sim.json`：W 前进 / Q 左转 / A 左平移 / 轻敲 / E 右转 / D 右平移 / S 后退 /
   鼠标蓄力重敲，日志逐项校验位置、力度、区间、范围；`MAQUE_AUDIO_CAPTURE` 抓 WAV 校验双声道、
   48 kHz、非静音、无削波、敲击段能量显著高于环境底噪、左右声道差（HRTF）显著大于环境床；
   游戏内三帧截图（蓄力 / 回声环 / 待机）验证“大部分全黑 + 状态可见”；
   同时用 `sims/touch_play.sim.json`（`MAQUE_TOUCH_UI=1`）回归触屏按钮：方向 + 蓄力同时按住、
   重/中/重力度、声音/帮助/调试按钮、触屏黑屏状态截图；
   `debug_view.sim.json`（V 键）验证调试视角三态切换，并对第一人称/俯瞰/黑幕三帧做像素断言
   （直接看到 3D 场景 → 俯瞰全景 → 回到纯黑）；
6. 三关 bot（真实寻路/移动/轻中重轮换蓄力，不跳规则）分别通关：
   - 第 1 关：轻/中/重、出口门回声 `special=door`、complete/reveal、终局 3D 像素结构、两次运行日志逐行一致；
   - 第 2 关：`special=key`、`pick key`、不出门锁、`task=key_exit` 通关 + 终局 3D 截图；
   - 第 3 关：`special=door`、无 pick key、13×11 通关 + 有车辆的终局 3D 截图；三关终局画面互不相同；
   - 门锁分支：人工回放只走到出口不拿钥匙 → 恰好 1 次 `exit locked`、0 次 pick、0 次 complete；
7. 结算链路：鼠标点「再来一次」重开；点击「下一关」→ 第 2 关 bot 通关 → Enter → 第 3 关 → R 重开 → Esc 回首页。

本次最终回归：`build`（Debug）全量 `ctest` **192/192 通过**（620 s）；随后新增触屏与调试视角，
`echo_maze_e2e` 单独重跑 **126.6 s 通过**；`build-3d`（Release）重新构建并用于生成 `shots/` 截图。
Android：`:app:assembleDebug -PmaqueAbis=arm64-v8a,x86_64` 构建成功（1.7 GB universal debug APK），
`tests/android_apk_verify.py` 通过（28 个 echo-maze 资源、416 个场景条目、AArch64 原生库），
并在 Android 17 arm64 真机上安装验证了触屏菜单、对局虚拟按键与「调试」第一人称场景视图
（俯瞰视图由桌面 e2e 像素断言覆盖）。

### 测试钩子（不跳过规则）

| 环境变量 | 作用 |
|---|---|
| `MAQUE_ECHO_BOT=1` | 自动用 BFS 寻路 + 转向/前进 + 轻/中/重蓄力循环走完当前任务（与玩家同一套移动/碰撞/蓄力/回声代码） |
| `MAQUE_ECHO_LEVEL=0..2` | 直接开 `game.scn` 时的初始关卡（`global 'echo.level'` 尚未设置时生效；菜单与「下一关」写入的 global 优先） |
| `MAQUE_ECHO_MUTE=1` | 首帧静音（`M` 仍可切换） |
| `MAQUE_TOUCH_UI=1` | 显示触屏操控与紧凑布局（Android 宿主默认设置；桌面测试/预览可手动设） |
| `MAQUE_AUDIO_CAPTURE=out.wav` | 引擎离线抓取混音输出（强制 null 泵，48 kHz 双声道）；用于音频断言 |
| `MAQUE_AUDIO=auto\|sdl\|null\|off` | 真实设备 / 静音逻辑播放；`run.sh` 默认设为 `auto` |

### 自检日志前缀

`echo_menu: ready|help open|help close|mute on|mute off|start level=N id=...|quit` ·
`echo: ready|bot enabled|tap n=... at=x,y power=... zone=... range=... rays=... special=... nearest=...|pick key|exit locked|complete|reveal level=N result=1|next level=N|restart level=N|exit to menu|mute on/off`。

### 已知限制 / 非目标

- 回声是 2D 网格射线 + 材质滤波 + 距离衰减的实时近似：没有绕射、真实房间脉冲响应卷积或 HRTF 数据集；
  “二阶”是镜面 + 漫反射混合模型，用于给房间深度/材质层次，不是精确波动声学。
- 前端/后端只有双声道等功率 + ILD/ITD/低通近似；没有 HRTF SOFA 测量、混响总线或遮挡（墙外环境声不会被墙额外衰减）。
- 环境声按关卡预设与种子调度；不是无限语音库，事件种类固定为 `traffic_bed/rain/vent/hum/car/horn/dog/cat/drip` 等。
- 不存档进度/最高分（只有 `global` 记录静音与最近关卡）；不联网、无排行榜、无手柄/触屏专项适配。
- 3D 场景只在终局揭示；游戏中 HUD 覆盖全屏纯色底，**故意不显示任何地图信息**。
- WASM 可见渲染与 Android 音频后端未在本次范围验证；桌面 Linux（Vulkan）验证通过。

---

## 本次引擎改动（与游戏分开归类）

| 文件 | 改动 |
|---|---|
| `modules/core/data/schema/world/audio.yaml` | ABI 新增 `mq_audio_load_pcm`；`mq_audio_voice_desc.delay`（尾部追加）；HRTF 枚举说明 |
| `modules/core/data/schema/runtime/host.yaml` | 脚本 API：`audio_play_pcm`、`audio_set_spatial`、`audio_set_listener_3d` |
| `modules/world/audio/{include/audio/mixer.h,src/mixer.cpp}` | PCM → clip；样本级延迟；HRTF-lite 双耳分支；逻辑时钟等待延迟 |
| `modules/world/audio/src/audio.cpp` | `mq_audio_load_pcm` 实现；voice desc `delay` 兼容读取 |
| `modules/runtime/src/api/audio.cpp` | 三个脚本 API 实现与 8B 句柄编码 |
| `modules/world/audio/tests/audio_test.cpp` | ABI size/offset 更新；新增 PCM/延迟/HRTF 断言 |
| `modules/core/data/generated/*` | 重新生成的 API/绑定/ABI/schema/d.ts（不手改） |
| `docs/30-音频集成方案.md`、`docs/components/07-script-audio-nav.md` | 记录 PCM/延迟/脚本 3D/HRTF 实现状态 |
| `samples/player/CMakeLists.txt`、`tests/echo_maze_e2e.sh` | 注册并实现 `echo_maze_e2e` |
| `android/app/build.gradle`、`android/app/src/main/cpp/main.cpp`、`android/README.md` | stage echo-maze 进 APK 与场景索引；Android 默认 `MAQUE_TOUCH_UI=1` |
| `tests/android_apk_verify.py` | APK 校验同时纳入 `games/echo-maze/` 的 asset 与场景条目 |

`run.sh` 的 `MAQUE_AUDIO=auto` 只在游戏启动脚本里设置，不改变引擎默认（仍是 null）。
