# 霓虹破阵 NEON BREACH — 3D 第一人称波次射击游戏（白天屋顶堡垒 · Sculta 全模型 · 动态天气）

用 [maque](https://github.com/PatriceJiang/maque) 引擎打造、全部 3D 模型由 **Sculta** 水密建模生成的白天屋顶堡垒 3D 第一人称波次射击游戏（FPS）：
**22 份 Sculta 水密 `.glb` 模型 · PBR 贴图 + 白天 HDR IBL 高光 · 4 级 CSM 实时阴影 · 2 把武器 · 4 种敌方单位（含 3 阶段监管者首领）· 5 波攻势 · 动态天气与昼夜演进 · 指针锁定鼠标准星 · 全中文界面 · 23 条合成音效 · 本地最高分存档**。

> 游戏逻辑、场景、Sculta 模型、PBR 贴图/法线/粗糙度/清漆材质、HDR 环境反射与合成音效全部放在 `games/breach/` 资源目录内，宿主仍为统一的 `maque_player`。

## 快速启动

```powershell
cd D:\Github\maque

# 方式一：直接双击或运行启动脚本（自动切到仓库根，必要时自动构建 Release player）
games\breach\run.cmd

# 方式二：手工从仓库根目录启动
.\build-win-release\samples\player\maque_player.exe games\breach\menu.scn

# 启用真实 SDL 音频设备（默认构建无参数也可播放，如需显式指定）：
$env:MAQUE_AUDIO = 'sdl'
.\build-win-release\samples\player\maque_player.exe games\breach\menu.scn
```

> **必须从仓库根目录启动**：引擎按当前工作目录解析默认字体，换目录会退回系统字体导致每帧排版耗时上升。`run.cmd` 已自动处理。

## 操作说明

### 战斗中
| 按键 / 输入 | 作用 |
|---|---|
| `Mouse` | 自由视角瞄准（进入战斗自动启用 `input_set_pointer_lock(1)` 隐藏光标并捕获连续相对位移；切窗口失焦后点击画面重新锁定） |
| `W` `A` `S` `D` | 移动（持续按 `W` 自动冲刺） |
| `LMB`（鼠标左键） | 开火 |
| `F` | 按住精确瞄准（缩窄 FOV、降低散布与灵敏度） |
| `Space` | 战术冲刺（带短暂无敌帧与冷却） |
| `R` | 换弹 |
| `1` / `2` | 切换 **VX-9 脉冲**（全自动脉冲卡宾枪）/ **BR-12 散射**（8 弹丸霰弹炮） |
| `V` | 切换天气预设（Clear → Cloudy → Overcast → Rain → Storm → Snow → Foggy，平滑过渡） |
| `T` | 切换昼夜时刻（晨光 / 正午 / 午后 / 黄昏 / 黎明） |
| `L` | 触发即时雷暴闪电脉冲 |
| `F2` | 打开 ImGui 实时天气与时刻滑条调参面板 |
| `Esc` | 暂停并释放鼠标（暂停界面中 `Esc`/`Enter` 继续、`R` 重开、`M` 返回主菜单） |
| `↑` `↓` `←` `→` | 辅助键盘转向 |
| 手柄（可选） | 左摇杆移动、右摇杆瞄准、`RT` 开火、`LT` 瞄准、`A` 冲刺、`X` 换弹、`Y` 换枪、`Start` 暂停 |

### 主菜单
- `↑` `↓` / `W` `S` 选择菜单项（`开始突入` / `作战手册` / `退出游戏`）
- `回车` / `空格` 确认
- `V` / `T` / `L` 在主菜单实时预览不同天气、时刻与闪电
- `Esc` 关闭战地手册或退出

## 玩法与内容

- **白天场景与动态天气**：开阔的日光屋顶圆形封锁庭院（`arena.scn`），采用引擎内建 `render.Weather` 程序化蓝天/云层/高度雾 + **4 级 CSM 太阳实时阴影**。默认随波次自动演进天气（第 1 波晴朗晨光 `09:00` → 第 2 波多云 `11:12` → 第 3 波阴天 `13:36` → 第 4 波降雨 `15:24` → 第 5 波监管者首领雷暴 `16:54` + 阶段转换闪电），亦可随时按 `V`/`T`/`L` 或 `F2` 自由控制。
- **PBR 质感与光影**：22 个 `.glb` 全部由 `tools/enrich_glb_materials.py` 补齐米制尺度三平面 UV 并绑定 7 套程序化 PBR 贴图（反照率 / 法线 / 金属度-粗糙度-AO），搭配 `KHR_materials_clearcoat` 清漆层、`KHR_materials_specular`、`KHR_materials_iridescence` 与高动态范围白天 IBL（`assets/sky/day_ibl.hdr`，低漫射天空 + 紧凑高亮太阳/云带反射）。地坪为抛光清漆混凝土、武器与敌甲为拉丝钛/枪钢 + 清漆涂层、金铜部件为低粗糙度机加工金属；默认**关闭全屏暗角与扫描线**，只在受击/低血量时显示红色边缘警示，HUD 四角采用局部半透明战术底板保证亮景可读性。
- **全 Sculta 水密 `.glb` 模型**（`assets/models/*.glb`）：
  - 武器：`weapon_pulse.glb`（皮卡汀尼导轨、镂空全息镜、散热口、磁轨线圈）、`weapon_scatter.glb`（肋条泵动护木、凹槽橙色弹鼓、双管消焰器）。
  - 敌人：`enemy_skitter_body.glb` + `enemy_skitter_leg.glb`（4 足独立步态动画）、`enemy_sentinel_body.glb` + `enemy_sentinel_rifle.glb`（右臂步枪独立瞄准后坐）、`enemy_brute.glb`（重装斜面肩甲+胸口反应炉护笼）、`enemy_warden_body.glb` + `enemy_warden_ring.glb` + `enemy_warden_cannon.glb`（双反向旋转陀螺环+双等离子巨炮）。
  - 补给与建筑：`pickup_health.glb`、`pickup_ammo.glb`、`arena_floor.glb`、`arena_wall.glb`、`arena_skyline.glb`、`arena_core_base.glb`、`arena_core_orb.glb`、`arena_core_ring.glb`、`arena_barricade.glb`、`arena_crate.glb`、`arena_shield_frame.glb`、`arena_pylon.glb`。
- **武器**：
  - `VX-9 脉冲`：高射速全自动青色脉冲卡宾，精准、爆头 2× 伤害。
  - `BR-12 散射`：近距离 8 弹丸琥珀霰弹炮，对重甲与突脸单位爆发极高。
- **敌方单位**：
  - **掠袭者**：高速四足近战蜘蛛无人机，品红核心弱点。
  - **哨兵**：远程中距离安保仿生人，侧移掩护并预测弹道射击，头部弱点。
  - **重装巨兽**：重型机甲，近身蓄力地面震荡锤击（带预警环，掩体可挡），击杀必掉生命+弹药补给。
  - **监管者（第 5 波首领）**：悬浮三阶段督战核心，旋转装甲环 + 环形弹幕/追踪齐射，每阶段召唤增援，打击发光红金核心造成 1.5× 暴击。
- **生命与护盾**：100 生命 + 60 可再生护盾（脱战 4.6 秒后自动回充）；连杀提升得分倍率（最高 `x3.0`）；最高分通过 `storage` 持久化保存在 `games/breach/.maque/`。
- **音频**：23 条程序化 48 kHz 16-bit PCM WAV（枪声、换弹、爆头/击杀、护盾破碎、冲刺、波次提示、首领咆哮、无缝循环暗黑科幻环境音）。

## 目录结构

```text
games/breach/
  maque.package.json          # 包清单（game.breach，JS ESM）
  run.cmd                     # 一键启动器
  menu.scn                    # 主菜单场景（实时 3D 环绕背景 + 2D UI + 战地手册）
  arena.scn                   # 战斗场景（VAULT COURT）
  verify.ps1                  # 一键端到端验收脚本
  scripts/
    game.js                   # 主战斗逻辑（指针锁定、武器/射线、AI、波次、首领、Bot）
    menu.js                   # 主菜单与战地手册逻辑
    gen/arena.js              # 生成的竞技场碰撞盒、出生点、补给点数据
    lib/
      models.js               # 4 种敌人 + 2 把第一人称武器 .glb 装配与动画
      hud.js                  # 准星、命中反馈、浮字伤害、波次横幅、首领血条、暂停/结算界面
      fx.js                   # 枪口焰、曳光、火花/烟尘粒子、预警/冲击环、弹丸、补给物
      audio.js                # 音效池管理与环境音无缝循环
      data.js                 # 武器、敌人、5 波攻势数值表
      mathx.js                # 射线/碰撞/投影/确定性 PRNG
      ui.js / color.js        # 2D UI 与线性颜色辅助
  assets/
    models/*.glb              # 22 份 Sculta 生成的水密多材质 3D 模型
    models/pbr/*.png          # 7 套程序化 PBR 贴图（21 张）
    sky/day_ibl.hdr           # 白天室外 HDR IBL 环境反射
    tex/*.png                 # 菜单叠层贴图
    ui/*.png                  # 准星、命中标记、受击边缘警示
    audio/*.wav               # 23 条合成 WAV 音效
  tools/
    gen_daytime_scenes.mjs    # 白天屋顶场景 + 天气配置生成器
    enrich_glb_materials.py   # Sculta GLB 的 UV、PBR 贴图、清漆与 HDR IBL 生成器
    gen_audio.py              # 音效合成脚本
    gen_ui.py                 # HUD 贴图生成脚本
  sims/                       # 回放/自动化输入脚本
  shots/                      # 截图产物
  reports/                    # 性能与测试报告
```

## 调试与自动化环境变量

- `MAQUE_GAME_BOT=1`：启用内置确定性自动玩家（可用于无人值守回归测试）
- `MAQUE_GAME_START_WAVE=1..5`：从指定波次开始（例如 `5` 直接测试 WARDEN 首领战）
- `MAQUE_GAME_SKIP_INTRO=1`：缩短开场横幅等待
- `MAQUE_GAME_GOD=1`：无敌模式
- `MAQUE_GAME_WEATHER=0..6` / `MAQUE_GAME_TIME=0..24`：覆盖初始天气预设与昼夜时刻
- `MAQUE_GAME_SEED=<整数>`：指定确定性随机种子

## 性能（引擎级）

本版本把 `breach` 的渲染吞吐瓶颈从引擎侧做了处理，验收数据见 [reports/perf.md](reports/perf.md) 与 [reports/engine_optimization.md](reports/engine_optimization.md)：

- **呈现模式**：桌面默认 `MAQUE_PRESENT_MODE=auto`，优先使用无撕裂、不阻塞的 `Mailbox`，能力不支持时回退 `Fifo`。`MAQUE_VSYNC=1` 或 `MAQUE_PRESENT_MODE=fifo` 可强制垂直同步；`MAQUE_VSYNC=0` 为 `Immediate`（可能撕裂）。正常游玩仍由引擎按墙钟把固定 1/60 步长压到 1x；`MAQUE_PACE=0` 用于测量渲染吞吐（验收脚本即如此）。
- **共享字形页**：同一字体的所有字号共享一张运行时字形图集，`breach` HUD 的 2D 批次数由 59–64 降到 4（菜单 49→6）。`MAQUE_FONT_PAGE=0` 可回退旧的按字号纹理路径。
- **2D/3D 提交**：UiBatcher 减少 O(n) 扫描与大图元网格遍历；3D 天空改为不透明后绘制（early-Z），折射用 scene-color 纹理/相机 bind group 跨帧复用，全屏单视图跳过冗余预清屏。
- **诊断**：`MAQUE_GFX_TRACE=1` 每 60 帧打印 `frame3d/layer3d/layer2d/3d.shadow/3d.main/3d.submit/ui.*` 的平均 CPU 耗时与 `shadow_draws/main_draws`。

复现最终帧率（窗口 1280×720，Release，`MAQUE_PACE=0`，3 次取中位数）：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File games\breach\tools\bench_engine.ps1 `
  -Modes default,fifo -Scenarios arena_wave1,arena_boss -Reps 3 -Frames 480
```

本机（RTX 2060 SUPER / i7-10700）实测：`default` 帧耗时约 3.1 ms（波次 1，约 320 FPS）、4.5 ms（WARDEN 波，约 220 FPS）；强制 `fifo` 时两者都被锁在 16.6 ms / 60 FPS。注意这里的 FPS 是无墙钟限速时的渲染吞吐；正常 paced 游玩仍保持 60 步/秒。

> **测帧率/游玩请用 Release 构建**：`games\breach\run.cmd` 或 `build-win-release\samples\player\maque_player.exe`。`build\` 原先被配置为 `Release + AddressSanitizer`，ASan 会让逻辑、文本与渲染提交慢数倍（本机 menu 场景约 0.6–0.7x 实时，曾表现为 27 FPS），且该 ASan 工具链下的构建期 codegen/player 会触发 clang-cl + MSVC STL 的伪 ODR / global-buffer-overflow。现在 `build\` 已重新配置为普通 Release（无 sanitizer）并重建；需要 ASan 时请使用独立 sanitizer 构建目录，并注意该工具链限制。

## 验收测试

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File D:\Github\maque\games\breach\verify.ps1
```

验证项涵盖：主菜单与战地手册、菜单→战斗切换、**指针锁定 + 相对鼠标转向 + 开火 + 暂停释放/恢复锁定**、第 1–2 波自动通关、第 5 波 WARDEN 三阶段首领胜利、阵亡结算流程、双次运行状态哈希确定性，以及 1280×720 Release 性能预算（报告输出至 `games/breach/reports/perf.md`）。
