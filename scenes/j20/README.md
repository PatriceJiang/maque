# 歼-20「威龙」· MQM 运行时模型

![J-20 MQM poster](renders/j20_poster.png)

使用 maque 引擎自带的 **MQM v1 运行时模型 DSL** 从零构建的歼-20 展示模型：没有 glTF / GLB / 外部 CAD 文件，整机几何、材质、星徽与编号全部写在
[`models/j20.mqm`](models/j20.mqm) 中，由 `model.load()` 在运行时编译成网格并实例化。

| 项目 | 数值 |
|---|---|
| 机身长度 | 20.4 m（含空速管包围盒 20.73 m） |
| 翼展 | 13.09 m |
| 模型高度 | 4.26 m（停机状态，轮胎落在 `y = 0` 地面） |
| MQM 产物 | 48 个 `(group, material)` 网格桶、25 个材质、12 个分组 |
| 网格量 | 21,146 顶点 / 24,874 三角形 |
| 源文件 | 约 49 KiB，197 条顶层语句，无贴图、无外部模型 |
| 坐标 | Y-up、米、sRGB；机头朝 +Z，机尾朝 -Z；左右关于 X=0 对称 |

## 外观

![front quarter](renders/hero.png)

![top orthographic](renders/top.png)

模型按参考三视图还原了以下特征：

- 细长隐身机身：16 点分面截面沿机身站位放样，带雷达罩色差、脊背整形、细薄面板缝与背鳍天线；
- 气泡座舱：沿机身站位放样的深色座舱盖、座舱盖基座密封条与前后两道弓形框；
- DSI 进气道：两侧肩部进气道、前掠八边形唇口、深色内腔与进气道鼓包；
- 鸭翼 + 切尖三角翼：大根梢比鸭翼、切尖主翼，带前缘 RAM 色带、襟副翼分块与翼面分缝；
- 外倾双垂尾 + 全动平尾：外倾 29° 的双垂尾、全动平尾、方向舵/后缘分块；
- 双发锯齿喷口：两台发动机舱、收扩喷口、20 片锯齿花瓣、内涵道与尾锥，中央尾刺；
- 起落架：前起落架与主起落架、轮胎/轮毂/减震支柱/扭力臂/撑杆；主起落架整流罩、前起落架舱门与机腹弹舱门；
- 识别细节：左右两侧低可视 `2011` 机号（两侧均按正常阅读方向独立排版）、机翼与垂尾上的 PLAAF 红星、翼尖航行灯、空速管、EOTS 光电窗口、DAS 传感器窗口、受油探管舱盖；
- 机腹双弹舱门、主起落架整流罩、前起落架舱门、腹鳍。

### 线框比对

顶视与侧视的线框图（同一正交相机、同一模型，仅 `MAQUE_ENGINE_OPTIONS=mode=wireframe`）已与参考三视图按机身长度归一化后叠加比对。比对后做了两处主要修正：

- 平尾展长：由 3.52 m 收到 3.16 m，使翼尖投影与参考一致；
- 垂尾：根部由 1.72 m 外移到 1.98 m、后倾角 29°、增加弦长与高度，顶视投影和侧视高度同时对齐参考。

![wireframe top](renders/wireframe_top.png)

![wireframe side](renders/wireframe_side.png)

> 线框模式会显示所有细分边（放样截面、倒角、圆柱端盖等），并不是拓扑优化后的“干净线稿”；它用于核对**外轮廓与主要平面形状**。

其他可交付视图：[后视 3/4](renders/rear.png)、[前视](renders/front.png)、[机头与进气道特写](renders/detail.png)、[线框 3/4](renders/wireframe_hero.png)。

## 文件

| 文件 | 说明 |
|---|---|
| [`models/j20.mqm`](models/j20.mqm) | **正式资产**：MQM v1 源文件，运行时加载目标 |
| [`j20.scn`](j20.scn) | 展示场景：相机、三点布光、地面、圆形展台与发光环 |
| [`j20.js`](j20.js) | 场景脚本：加载/实例化模型、按 `J20_VIEW` 切相机、技术视图清理与补光 |
| [`tools/gen_j20.py`](tools/gen_j20.py) | 参数化生成 `.mqm` 的脚本（推荐通过它修改资产） |
| [`tools/render_j20.py`](tools/render_j20.py) | 调用 `maque_player` 批量生成 `renders/raw/*.png` |
| [`tools/compose_poster.py`](tools/compose_poster.py) | 裁切视图并合成 2400×1700 展示海报 |
| [`renders/`](renders) | 最终海报、单视图与线框图；`renders/raw/` 为 1600×1000 原始截图 |

## 运行

需要可用的 WebGPU/Vulkan 环境；以下命令在仓库根目录执行。

```powershell
# 交互预览（默认 hero 机位）
.\build-win\samples\player\maque_player.exe scenes\j20\j20.scn

# 切换机位
$env:J20_VIEW = "top"       # hero | rear | top | side | front | detail | high
.\build-win\samples\player\maque_player.exe scenes\j20\j20.scn

# 线框模式（技术视图会自动隐藏地面/展台并提高补光）
$env:MAQUE_ENGINE_OPTIONS = "mode=wireframe"
$env:J20_VIEW = "top"
.\build-win\samples\player\maque_player.exe scenes\j20\j20.scn
```

Linux/macOS 对应写法：

```bash
J20_VIEW=side MAQUE_ENGINE_OPTIONS=mode=wireframe \
  ./build/samples/player/maque_player scenes/j20/j20.scn
```

`J20_CLEAN=1` 会强制所有机位隐藏地面/展台、提高侧补光与曝光，适合截取深色背景上的纯模型图。

## 生成与复现

```powershell
# 1) 修改 tools/gen_j20.py 后重新生成资产；--check 用于校验生成物与脚本一致
python scenes\j20\tools\gen_j20.py
python scenes\j20\tools\gen_j20.py --check

# 2) 重新渲染全部视图（默认自动查找 build-win 或 build 下的 maque_player）
python scenes\j20\tools\render_j20.py
# 或显式指定播放器
python scenes\j20\tools\render_j20.py --player build\samples\player\Release\maque_player.exe

# 3) 裁切 / 旋转 / 合成海报
python scenes\j20\tools\compose_poster.py
```

`render_j20.py` 的 `--only hero,top` 可只重渲染部分视图。最终 PNG 是 `maque_player --shot` 的直接渲染结果，仅做裁切、顶视/侧视方向整理与海报排版；侧视/前视为读图方便做了 1.28× 提亮，其余未改色。

## 实现要点

- **机身**：`loft` 23 个站位 × 16 点分面截面；雷达罩独立 6 段放样并复用相邻截面，使颜色分界落在机头上。
- **机翼/鸭翼/平尾**：`extrude2d(..., plane="xz")` 做厚度方向挤出，`bevel(all, …)` 做单段等宽倒角；前缘 RAM 带、襟副翼与分缝为独立的薄层叠加，避免逐面材质限制。
- **垂尾**：在 `yz` 平面挤出后 `rot(0,0,-29°)` 外倾；左侧用 `mirror(x)` 复制，外侧面星徽/前缘带/方向舵分块同样镜像。
- **发动机**：16 边放样短舱 + `cone` 收扩喷口 + 多道 `torus` 加强环；20 片锯齿花瓣由 `inst` 绕喷口轴展开，每条 `inst` 共用同一原型。
- **进气道**：机身肩部放样 + `extrude2d(plane="xy", holes=…)` 的唇口环 + 深色内腔挡板 + 球面放样的 DSI 鼓包。
- **机号**：`2011` 采用七段式低可视喷字，横向/纵向笔画在 `yz` 平面排布；左右两侧各自独立生成（右侧 2 靠机头，左侧 2 靠机尾），因此从任一侧看都按正常顺序阅读，而不是把一侧镜像过去。
- **场景**：ACES 色调映射、4× MSAA、三点方向光（暖主光 + 冷侧补光 + 暖轮廓光 + 技术视图侧补光）、软阴影、深蓝渐变天空与发光展台圆环。模型自身不依赖场景灯光。

## 已知边界

- 这是 **MQM 渲染级网格**，不是 CAD/B-rep：部件之间允许重叠，整机不保证水密；外观优先，未做气动面、真实翼型截面或可制造壁厚。
- 座舱盖为不透明深色 PBR 材质，未建模座舱内饰；EOTS/DAS 以深色椭球/扁椭球表示，未做光学镀膜。
- 喷口锯齿、垂尾/鸭翼前缘、起落架和弹舱门均为外观级简化；起落架为固定放下状态，模型内没有收放动画。
- 机号为 stencil 风格几何字；材质的粗糙度/金属度与颜色为展示用调校，并非真实 RAM 参数。
- 未使用任何贴图或外部模型；`models/` 下仅有 `.mqm`。模型节点的运行时动画、序列化和逐面材质不在本次范围内（与 [docs/40](../../docs/40-运行时模型DSL.md) 的 MQM 限制一致）。

## 配套 MQM 工具

本场景可用于验证 [`maque_mqm_mcp`](../../tools/maque_mqm_mcp/README.md) 的完整反馈闭环：

- `mqm_validate`：纯 CPU 编译，`stats={materials:25, groups:12, parts:48, vertices:21146, triangles:24874}`，无警告；
- `mqm_inspect`：按 `group` / `part` / `material` 查询世界坐标包围盒；
- `mqm_preview`：一次调用出 `hero/top/side` 或 `wire:top` 拼图，`focus="cockpit"` 看特写；
- `mqm_compare`：把参考拼版裁出 `crop_b=[80,260,1340,1065]`、`rotate_b=270`、`component="largest"` 后叠加到 `top` 渲染，核对轮廓（实测 `mask_iou≈0.78`）。

## 验证记录

- `gen_j20.py --check`：生成物与脚本一致；
- `maque_player` 加载：`parts=48 groups=12 materials=25`，`bounds=(-6.543, 0.000, -10.031)..(6.543, 4.255, 10.700)`；
- `maque_mqm_cli` / `mqm_validate`：48 桶、25 材质、21,146 顶点、24,874 三角形；`ground/textures/lint/budget` 全部通过；
- 48 个模型网格桶 + 2 个场景内建网格（展台、圆环）全部上传成功；
- 同一 `hero` 机位独立渲染两次，`.ppm` 原始字节 SHA-256 完全一致（确定性）；
- `ctest --test-dir build-win -R '^(model_dsl|model_geometry)$' --output-on-failure`：2/2 通过；
- 顶视/侧视线框与参考图轮廓比对完成；`renders/top.png` 与 `renders/wireframe_top.png` 同为机头朝右的正交视图，便于并排核对。
