# scenes/road — Sweet Hollow Ct / Free Time

对参考截图（`reference.png`，1898×908）的 maque 运行时程序化重建：第一人称拆迁街景、红砖烟囱白屋、绿黄 `KEEP BACK` 站亭、瓦砾堆、白色弧形巨板、捆扎草垛、火箭筒与完整 HUD。

**没有离线模型。** 场景不读取 `.glb` / `.gltf` / `.mesh.json` / `.obj` 等任何模型文件：全部 3D 几何在 `on_start` 由 `scripts/lib/*.js` 用代码和参数生成，经引擎新增的 `mesh_upload` 运行时接口一次性上传。贴图、云、HUD 也全部由本目录下的 Python 工具过程化生成（不裁切参考图像素）。

![场景截图](screenshot.png)

上：`screenshot.png`（1898×908，默认 Rocket 工具）。另有 `screenshot_clean.png`（`ROAD_PHOTO=1`，无 HUD）、`screenshot_cutter.png`（Cutter 选中态）与 `compare.png`（参考图 / 重建上下对照）。

## 运行

在仓库根目录（资源按场景目录解析）：

```powershell
# 直接启动可交互窗口
.\build-win-release\samples\player\maque_player.exe scenes\road\road.scn

# 无窗口截一张 1898×908 图（与 screenshot.png 相同）
$env:MAQUE_WINDOW = '0x0'
.\build-win-release\samples\player\maque_player.exe --shot scenes\road\screenshot.png --frames 2 scenes\road\road.scn

# 可选环境变量
# ROAD_SELECT=1..4   初始工具（1 Rocket / 2 Cutter / 3 Torch / 4 All weapons）
# ROAD_PHOTO=1       无 HUD + 无 M7 的干净截图（等价 ROAD_HUD=0）
```

> 若还没构建 Release player：`cmake --build build-win-release --target maque_player --parallel`（该构建目录已配置 clang-cl + Ninja + Tracy；或按仓库 `AGENTS.md` 用 `tools\win\build.cmd`）。运行时不需要 Python、字体或网络。

### 操作

| 输入 | 作用 |
|---|---|
| `1` / `2` / `3` / `Q`（或 `4`） | 切换 Rocket / Cutter / Torch / All weapons —— 热栏高亮与 HUD 叠加层同步切换 |
| 鼠标右键拖拽 / 中键拖拽 / 滚轮 | 引擎内建 Orbit：环绕 / 平移 / 推拉相机（第一人称武器挂在相机下随动） |
| `R` | 相机复位到参考机位 |
| `H` | 隐藏 HUD 与 M7 贴花（干净看图；重启恢复） |
| `F4` | 引擎自带选项面板（MSAA / 曝光 / 后处理等） |

## 画面构成（全部运行时生成）

| 对象 | 生成方式（参数化 / 代码） |
|---|---|
| 主屋 | 白 clapboard 两层体 + 橙色山墙屋顶 + 老虎窗 + 门廊（4 柱、栏杆、台阶）+ 窗框/窗棂 + 落水管；砖烟囱带肩部收分、压顶与双陶土烟囱帽；山墙顶黄铜风向标 |
| 街亭 | 绿色 `KEEP BACK` 后门亭：黄色警示斜纹雨棚、深色座椅/扶手/后窗、红色尾灯、黄色包边、左侧斜置“5”号翼板与叶片徽记、镜像 `KEEP BACK` 搪瓷牌 |
| 瓦砾堆 | 约 1,300 个程序化块体：倒角砖/混凝土板、二十面体/细分岩块、烧黑碎块、木梁、工字钢、红色薄板、路面/草坪散落碎屑；`moundHeight(x,z)` 高斯+噪声地形决定落点，并在站亭前留出可见招牌的低矮区 |
| 白色弧板 / 卡车 | 42×26 参数曲面（撕裂锯齿左缘、卷边、随形顶轨、螺栓、孔槽、黑色细缆）；深色带防滑颗粒的货斗；4 个倒角草垛 + 纤维束 + 两条压带/卡扣；黄黑警示块 |
| 街景 | 弧形沥青路（双黄虚线、补丁、井盖、裂缝）、路缘/人行道/车道/步道、14 幢参数化房屋（窗、百叶、门廊、山墙、落水管）、五金店招牌与木平台/橙色楼梯、木栅栏、路灯、消防栓、STOP+街名牌、信箱、6 辆车（SUV/面包车/校车，车身倒角+轮毂+车窗+灯组） |
| 植被 | 20 棵参数化树（弯曲树干、枝杈、5–9 个冠层团、每团 28–64 张 alpha 叶片卡）；花丛/灌木/白陶花盆/草地落花；`leaves.png` 为 2×2 高覆盖叶簇图集，`alpha_mode=Mask` 双面剪影 |
| 天空 | 引擎 `render.Weather` 自定义预设（程序化 Rayleigh/Mie 天穹 + 少量高云）叠加 6 张位于 70–160 m 外的未受光 alpha 积云卡（`sky/clouds.png`） |
| 火箭筒 | 相机局部空间建模并挂到相机节点：多段管身、10 道加强环、黄色漆带、顶部导轨/瞄具盒、银色前准星环+十字线、螺栓、侧模块、M7 丝印与手套/橙色袖口 |
| HUD / 图标 | `ui/hud_1..4.png` 透明叠加层（1898×908）：左上计时/分数、右上 Menu/Esc、底部四工具卡、准星与 `V 19 m`、右侧工具条、色轮、像素风头像与提示；`ui/m7.png` 为独立的 M7 贴花 sprite |

**实测规模（启动日志）**：`113 material batches / 487,030 verts / 224,914 tris`。按材质合并为 113 个运行时网格；4 级 CSM（2048²）+ MSAA 4x；JS 在 `on_start` 内一次性生成并上传（本机 Release 每次截图进程约 3 s，含 shader/GPU 初始化；`road_scene_e2e` 4 次渲染共约 18–23 s）。无任何外部模型/图片依赖。

## 运行时程序化网格链路

参考截图还原需要比内建 Cube/Sphere/Cylinder/Cone/Torus/Capsule 更自由的形体（撕边曲面、山墙、弧形道路、不规则碎石、火箭筒），因此本任务给引擎补了一个最小的通用入口：

```js
// 每顶点 48B = 12×f32：pos3, normal3, tangent4, uv2；索引 uint32 三角列表
const raw = mesh_upload(new Uint8Array(vbuf), new Uint8Array(ibuf));
const handle = new DataView(raw.buffer, raw.byteOffset, 4).getInt32(0, true); // 4B LE int32
node_set_string(id, "render.MeshRenderer", "mesh_path", "runtime://" + handle);
```

- 实现：`modules/runtime/src/api/mesh.cpp`、`modules/runtime/src/render/mesh_upload.{h,cpp}`、`extract3d.cpp`、`scene/pick.cpp`、`systems/nav.cpp`、`state/assets_state.h`、`runtime_engine.h`；schema 入口 `schema/runtime/host.yaml`，生成文件已同步。
- 校验：3..2,000,000 顶点、3..6,000,000 索引、索引不越界、全部 float 有限且 |v|≤1e6；非法输入返回 4 字节 `-1`（不抛异常）；每场景 ≤1024 个句柄、≤512 MB 原始缓冲；切场景/完整重载自动销毁并由 `on_start` 重新上传。
- 能力：与普通网格一致的 PBR、阴影/CSM、视锥剔除、layer、拾取 OBB（`scene_pick` / `scene_raycast` / sphere / OBB 查询）；失效句柄会跳过绘制而不是回落 cube。
- 最小示例与回归：`scenes/procedural_mesh/probe.scn`、`tests/procedural_mesh_e2e.sh`、`modules/runtime/tests/mesh_upload_test.cpp`。

场景脚本的组织：

```text
scenes/road/
  road.scn               # 只声明相机 / 天气 / 太阳（3D 场景根）
  maque.package.json     # ESM 包清单（脚本用相对 import）
  scripts/main.js        # 入口：on_start 装配世界、上传、HUD、键盘交互
  scripts/lib/mathx.js   # 确定性 RNG / 向量 / 欧拉旋转 / 噪声
  scripts/lib/mesh.js    # MB/Kit 构建器：box/bevel/cyl/torus/sphere/rock/grid/叶卡/上传
  scripts/lib/materials.js # 材质调色板（贴图、PBR 参数、alpha、基础色）
  scripts/lib/builders.js  # 烟囱、树、路灯、消防栓、路牌、窗/门/屋顶、房屋
  scripts/lib/props.js     # 车辆、KEEP BACK 站亭、瓦砾堆、白板/货斗/草垛、火箭筒
  scripts/lib/world.js     # 地面/道路/城镇/植被/街具/云卡/相机空间 M7；组装总入口
```

所有几何均在 `on_start` 同步构造（无模型加载、无异步竞态）；`update` 故意留空以锁定参考构图，只有交互按键会改 HUD 纹理、相机复位；`ROAD_PHOTO=1` 时不建 HUD/M7。

## 资产生成（全部在仓库内可复现）

运行时只读生成好的 PNG；下列工具仅在修改贴图/界面时执行（Python 3 + Pillow + numpy）：

```powershell
$py = 'C:\Users\jiangzhan\.dsh\dsh-runtimes\dsh-primary-runtime\dependencies\python\python.exe'
& $py scenes/road/tools/gen_textures.py   # 31 张贴图：18 无缝 albedo + 6 normal + 7 招牌/贴花，约 40 s
& $py scenes/road/tools/gen_hud.py        # ui/hud_1..4.png + hud_0.png + 对照图，约 3.4 s
& $py scenes/road/tools/gen_clouds.py     # sky/clouds.png（2×2 积云图集）
& $py scenes/road/tools/gen_m7.py         # ui/m7.png（M7 模板字）
```

- 贴图：`textures/`（31 PNG，22.8 MB）——草坪、沥青、人行道、红/浅砖、白/奶油 clapboard、橙/深屋顶、石、三种瓦砾、木板、草垛、白金属、枪金属、树皮、叶片图集、`KEEP BACK`（已做水平镜像）、街牌、STOP、五金店招牌、M7；`_contact_sheet.png` 为质检拼图。`gen_hud.py` 仅使用系统 Rubik 字体（缺失时回退 Segoe UI/Arial）；运行时 HUD 已烘焙成 PNG，不依赖字体。
- HUD 外观元素（无穷符号、武器剪影、色轮 C、像素头像、工具条图标）均为程序化绘制；未从参考图裁切像素。`_hud_contact.png` 为对照预览，**不要**当运行时 overlay。
- 贴图 UV 以“米/瓦片”为单位在几何里给定；招牌使用 `uv` 翻转（引擎 PBR 采样器把图像上下翻转，因此所有招牌/贴花统一翻转 V 以保持正向）并 clamp 到整图。

## 验证

```powershell
ctest --test-dir build-win-release -R '^road_scene_e2e$' --output-on-failure
# 相关回归（运行时网格 API + 代码生成 + 绑定）
ctest --test-dir build-win-release -R 'road_scene_e2e|procedural_mesh_e2e|mesh_upload|codegen_drift|bindings_e2e' --output-on-failure
```

`tests/road_scene_e2e.sh`（约 18–23 s，4 次 1898×908 渲染）检查：

1. 场景装配成功、**零** `texture not found`、零脚本异常、上传句柄 > 0；汇总计数 ≥90 批 / ≥30 万顶点 / ≥15 万三角形。
2. 同一帧两次运行 PPM **逐字节一致**。
3. 语义颜色：天空蓝、屋顶橙、草坪绿、白板浅灰、瓦砾混合暗部、HUD 面板暗、所选 Rocket 卡红橙、STOP 红。
4. `tests/data/sim/road_tools.sim.json` 注入键盘 `2` → 日志出现 `road: tool -> Cutter`；与默认帧相比**仅**热栏区域（x 610..1285, y 748..878）有像素变化，其余为 0。
5. `ROAD_PHOTO=1`：HUD 面板区域变化 >4000 像素，而中央 3D 区域像素完全一致。

运行时网格 API 自身的阴影/剔除/拾取/重载/失效句柄回归由 `tests/procedural_mesh_e2e.sh` 覆盖（见脚本头部说明）。

## 已知边界与取舍

- **构图优先**：相机与所有参数按参考图机位调校；`update` 不做动画，便于稳定逐字节对比。可右键 Orbit，但 HUD/云卡/M7 是为参考机位定制的（HUD 与 M7 为屏幕空间叠加，不随相机转动）。
- **M7** 是独立 2D sprite（挂在 HUD 层，`ROAD_PHOTO=1` 时与 HUD 一同隐藏），不是 3D 管身贴花；在参考机位下与桶身位置吻合。
- **天空** = Weather 程序化天穹 + 为参考视角摆放的 alpha 积云卡；不是物理体积云，转到大角度时云卡仍朝向参考机位。
- **场景文件热重载**：引擎在文件监视热重载时保留根 VM 但清空运行时网格且不重调 `on_start`；如需该路径需在 `update` 中惰性重建。切场景/完整重启会正常释放并重新上传（实测无泄漏/无旧句柄复用）。
- **HUD** 为预渲染透明层，热栏切换通过替换整张 PNG 实现（1/2/3/Q 均只改热栏区域）；Menu/Esc 只是美术状态，不打开菜单；`H` 隐藏 HUD 后本次运行不再恢复。
- **规模**：约 48.8 万顶点、22.5 万三角形、113 个网格批次、4 级 2048² CSM + 4x MSAA；面向单张还原截图，不是开放世界流式方案。浏览器/WASM 未验证（需要 WebGPU + `mesh_upload` 的平台构建）。
- 参考图仅作为对照与 README 中的比较，不参与运行时渲染；重复运行与对照图不依赖网络。

## 参考与产物

| 文件 | 说明 |
|---|---|
| `reference.png` | 任务提供的 1898×908 原图（仅对照） |
| `screenshot.png` | 默认运行时截图（HUD、Rocket 选中） |
| `screenshot_clean.png` | `ROAD_PHOTO=1` 无 HUD 干净帧 |
| `screenshot_cutter.png` | Cutter 选中态（模拟按键结果） |
| `compare.png` | 参考图 vs 重建上下对照（1280 宽缩放） |
