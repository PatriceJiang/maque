# maque_mqm_mcp — MQM 建模反馈 MCP

一个面向 AI / 自动化建模的本地 MCP 服务：把 **MQM 编译检查、批量多视角预览、局部特写、参考图叠加/基线 diff、环境诊断** 封装成 5 个工具，缩短“改模型 → 看效果 → 定位问题”的循环。

它**不是**“每个图元一个 tool”的建模 API。推荐仍然用 `.mqm` 文本或生成器（如 `scenes/j20/tools/gen_j20.py`）批量写几何，MCP 只负责**反馈与验收**。

## 架构

```
tools/maque_mqm_mcp/
├─ cpp/mqm_cli.cpp          # 纯 CPU 分析器：复用 MQM 编译器，输出 JSON（无 GPU/引擎依赖）
├─ mqm_mcp/
│  ├─ server.py             # stdio MCP：initialize / tools / resources（JSON-RPC 2.0，标准库实现）
│  ├─ tools.py              # 5 个工具声明与参数校验
│  ├─ analyzer.py           # validate / inspect / 源码 lint / 世界坐标包围盒
│  ├─ preview.py            # 单进程多视角截图 + 自动取景 + contact sheet
│  ├─ compare.py            # 参考轮廓叠加 / 渲染 diff
│  └─ doctor.py             # 工具链与播放器算子探针
├─ tests/test_mqm_mcp.py    # 10 个单测/集成/协议测试
└─ run_server.py            # MCP stdio 启动入口
```

- **离线分析**：`maque_mqm_cli` 只编译 `modules/runtime/src/model/*`，不需要 WebGPU、窗口或引擎；J-20（197 条语句、48 桶）校验中位耗时约 **17 ms**。
- **预览**：服务在模型同目录生成一次性场景/脚本（保证相对贴图可用），**同一渲染模式的所有视角**在一次 `maque_player` 进程里通过 `--shot-seq` 连续拍完（模型只加载一次）；shaded 与 wire 混合时用两个进程。4 视图（hero/top/side/wire:top，960×600）约 **1.5 s**（本机 RTX 2060 SUPER）。
- **低完整性兼容**：播放器若从低完整性工作区启动而写不了 `%TEMP%`，服务会先写入仓库内 `.cache/mqm_mcp/_stage/`，再由 Python 移到用户指定的 `out_dir`。
- **自动取景**：透视视角用**各部件包围盒的角点**做投影拟合，避免把“机头 + 翼尖”这类不存在的整体 AABB 角点算进去导致相机过远；顶/侧/前为自动定尺寸正交相机。
- **灯光随视角旋转**：主光/补光/轮廓光绕 Y 轴跟随相机方位旋转，保证侧视（相机在 -X）也能读清。
- **协议**：stdio、JSON-RPC 2.0、新行分隔；支持 `2025-11-25 / 2025-06-18 / 2025-03-26 / 2024-11-05`；实现 `tools/list`、`tools/call`（返回 text + image content）、`resources/list`、`resources/read`、`ping`。无第三方 MCP SDK 依赖。

## 构建与启动

```powershell
# 1) 配置并构建 CPU 分析器（新增的 CMake 目标）与播放器
cmake -S . -B build-win
cmake --build build-win --target maque_mqm_cli maque_player --parallel 12

# 2) 直接启动 stdio MCP（通常由 MCP 客户端启动，不需要手工运行）
python tools\maque_mqm_mcp\run_server.py
```

依赖：Python 3.10+、Pillow、numpy（当前 `C:\Python314` 与仓库运行时 Python 均已具备）。`maque_mqm_cli` 默认从 `build-win/tools/` 或 `build/tools/` 自动查找；播放器按 `build-win` / `build` 下最新文件查找。可用环境变量 `MAQUE_MQM_CLI`、`MAQUE_MCP_PLAYER` 显式指定。

### 接入 DSH（当前已配置）

DSH 0.4 已自带 `mcp-manager`；只需在 profile 的 `cordis.patch.yml` 追加一个 server row（**不要覆盖**已有 `mcp-manager` 行）：

```yaml
# C:\Users\jiangzhan\.dsh\profiles\desktop\cordis.patch.yml
- insert:
    - id: mcp-maque-mqm
      name: '@deepseek-ai/dsh-mcp-manager/server'
      config:
        serverName: maque_mqm
        transport: stdio
        command: python.exe
        args: ['D:/Github/maque/tools/maque_mqm_mcp/run_server.py']
        cwd: 'D:/Github/maque'
        startupTimeoutMs: 30000
```

本机 profile 已按上面配置，HMR 会自动加载/重启该服务；工具名为 `mcp__maque_mqm__mqm_validate`、`mqm_inspect`、`mqm_preview`、`mqm_compare`、`mqm_doctor`。若当前会话工具列表尚未刷新，开一个新会话即可。验证方法：`cordis_inspect` 查 `Tool.listTools`，或直接调用 `mcp__maque_mqm__mqm_validate`。

其他 MCP 客户端（stdio）同样配置：

```json
{
  "command": "python.exe",
  "args": ["D:/Github/maque/tools/maque_mqm_mcp/run_server.py"],
  "cwd": "D:/Github/maque"
}
```

## 工具

| 工具 | 作用 | 关键参数 |
|---|---|---|
| `mqm_validate` | 纯 CPU 编译 + 检查 + 统计（编译错误、包围盒、低于地面、缺失贴图、`move→rot`/`move→scale` lint、预算） | `model`、`params`、`ground`（默认 0，`null` 关闭）、`lint` |
| `mqm_inspect` | 查询分组/材质/网格桶及**世界坐标**包围盒；支持分组、部件、材质、关键字过滤、分页 | `model`、`group`、`part`、`material`、`query`、`include_materials`、`limit`、`offset` |
| `mqm_preview` | 单进程批量渲染多视角，自动取景，contact sheet 直接回传；支持 `wire:` 线框与 `focus` 特写 | `views`（默认 `hero,top,side`）、`focus`、`width/height`、`ground`、`inline`、`out_dir` |
| `mqm_compare` | `mode=overlay`：把 B 的前景剪影按长轴等比对齐叠到 A，输出品红/青色叠加图、bbox、缩放、mask IoU；`component=largest` 可只取 B 的最大连通域；`mode=diff`：渲染回归热力图与变化比例 | `image_a`、`image_b`、`crop_a/crop_b`、`rotate_b`（顺时针度数）、`align`、`component`、`opacity`、`mode` |
| `mqm_doctor` | 检查 CLI/播放器/文档/git、用包含 `loft+bevel+extrude2d+inst` 的探针模型实际编译并渲染一次 | `probe_render` |

`mqm_validate` 示例（J-20）：

```json
{
  "ok": true,
  "stats": {"materials": 25, "groups": 12, "parts": 48, "vertices": 21146, "triangles": 24874},
  "bounds": {"size": [13.087, 4.255, 20.7313]},
  "checks": [
    {"id": "ground", "status": "ok", "contact": "grounded"},
    {"id": "textures", "status": "ok"},
    {"id": "lint", "status": "ok"},
    {"id": "budget", "status": "ok"}
  ],
  "warnings": []
}
```

### 推荐建模循环

1. `mqm_validate`：先修编译错误；把 `warnings` 当真实问题看（尤其 `below_ground`、`transform_order`）。
2. `mqm_inspect`：用 `group` / `query` 找部件；低处/越界时看世界坐标 `bounds`。枢轴分组的部件已按 pivot 还原到模型空间。
3. `mqm_preview`：一次拿多视角拼图；查轮廓用 `wire:top` / `wire:side`；查细节用 `focus="cockpit"` / `"fins"` / `"gear"` 等；需要落地阴影时在 hero/rear 上加 `ground=true`。
4. `mqm_compare`：
   - 参考图先裁出目标视图区域。拼版图里相邻视图可能侵入同一裁剪框：J-20 顶视参考用 `crop_b=[80,260,1340,1065]` + `rotate_b=270` + `component="largest"` 只保留最大连通域（顶视主体），叠到 `top` 渲染后 `mask_iou≈0.78`（当前实测 0.7777）；若相邻视图与主体在 mask 中连通，仍需预先给干净裁剪或 mask；
   - 模型 `top` 渲染为机头朝上、`side` 为机头朝右；
   - 参考顶视图若机头朝右，用 `rotate_b=270`（顺时针 270° = 逆时针 90°）；侧视图机头朝右则 `rotate_b=0`；
   - `align="auto"` 按长轴对齐并居中；`mask_iou` 是轮廓重叠近似值，不是像素级语义分数。
5. `mqm_doctor`：渲染报“不支持算子”或找不到播放器时先跑它；探针会区分“CLI 编译正常”与“播放器太旧/GPU 不可用”。

## 本次 J-20 实测

| 环节 | 旧流程（本次 J-20 实际） | 现在 |
|---|---|---|
| 编译/校验 | 启动播放器、看日志；错误靠 `--shot` 发现；地面/变换顺序问题靠看图 | `mqm_validate` 纯 CPU 17 ms，返回诊断 + 统计 + 检查 |
| 多视角预览 | 每个视角一次 player 启动 + PPM 转换 + 多次 `read_image` | 一次调用、单进程、4 视角拼图 **~1.5 s**，图片直接随 tool result 返回 |
| 局部特写 | 手工裁图 | `focus="cockpit"` 自动取景（hero/top 均可） |
| 参考对比 | 临时写 Python 做阈值分割/旋转/缩放/叠加 | `mqm_compare` 一条调用；J-20 原始拼版参考顶视裁剪后 `mask_iou≈0.78`（largest component） |
| 播放器/环境 | 渲染时才发现旧播放器缺 `bevel` | `mqm_doctor` 探针提前发现 |
| 建模本体 | 生成器写 MQM | 不变（MCP 不做逐图元调用） |

J-20 的 `mqm_validate` 还顺带修正了一个统计口径问题：此前 README/海报把场景展台/圆环的网格也算进了模型（22,695/27,306），真实模型是 **21,146 顶点 / 24,874 三角形**，已在 J-20 README 与海报中更正。

注意：本次 J-20 是首次建立流程；MCP 不会自动判断“像不像 J-20”、不能替你决定鸭翼/垂尾比例，也不会减少纯审美调校（灯光、座舱颜色、喷口造型）。它的收益在于把机械检查、取景、对比和图片回传从人工/多步工具调用变成自动化闭环。

## 测试

```powershell
python -m unittest discover -s tools\maque_mqm_mcp\tests -v
```

10 个测试覆盖：

- `mqm_validate`：J-20 统计/包围盒/零警告、语法错误诊断、`below_ground` 与 `transform_order`、`ground=null`；
- `mqm_inspect`：枢轴分组世界坐标包围盒（`turret` 炮管不再误报穿地）、分组/查询/分页；
- `mqm_preview`：hero + wire:top 同进程批量渲染、文件存在且图像不同、`focus="cockpit"`、`ground=true`、错误路径；
- `mqm_compare`：合成图 overlay 对齐/缩放/IoU、rotate、`component="largest"` 只保留主体、同图 diff 零差异、错误输入；
- `mqm_doctor`：探针编译 + 渲染；
- MCP 协议：initialize、tools/list、validate、错误模型、resources、preview（含 image content）、未知工具、ping、正常退出。

无播放器或 `MQM_MCP_SKIP_RENDER=1` 时，渲染相关测试自动跳过，其余测试仍可运行。

## 已知边界与后续

- **参考比对只做矩形裁剪 + 可选最大连通域**：J-20 拼版参考已验证（见上）；若相邻视图与主体在 mask 中连通，或主体有分离的小零件，仍需预先给干净裁剪或 mask（后续可加多边形 mask / 连通域并集）。
- **静态模型预览**：一次进程内不同视角是不同帧，模型本身静态无影响；若以后拍带动画的模型，不同视角的动画时间会不一致。
- **自动取景**用部件 AABB 近似；极细长斜置部件可能略保守（不会裁切，但可能留多点边距）。
- **`ground=true`** 只在 hero/rear 透视画面显示并启用阴影；正交视角自动隐藏地面。
- **依赖现有播放器**：MCP 不重新实现渲染；若播放器比 MQM 源码旧，`mqm_doctor` 会通过探针报错，重建 `maque_player` 即可。
- 工具只做建模反馈；不提供逐图元 API、不修改 `.mqm`、不替代生成器。

## 变更

- 新增 `tools/maque_mqm_mcp/`（C++ 分析器 + Python stdio MCP + 测试 + README）；
- 根 `CMakeLists.txt` 注册 `maque_mqm_cli` 目标（纯 CPU，不链接引擎）；
- `.gitignore` 忽略 `.cache/mqm_mcp/`；
- 修正 `scenes/j20/README.md` 与海报中的模型网格统计（场景网格不计入模型）。
