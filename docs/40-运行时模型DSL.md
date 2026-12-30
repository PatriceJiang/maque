# 40 · 运行时模型 DSL（MQM v1 / Sculta 风格）

> 上游：[12 场景与世界](12-场景与世界.md)、[13 渲染（WebGPU）](13-渲染（WebGPU）.md)、
> [14 脚本](14-脚本.md)、[21 接口声明与绑定生成](21-接口声明与绑定生成.md)、[31 glTF 模型迁移](31-gltf-model-migration.md)。
> 参考：[Sculta 3D](https://github.com/wrong-nebula/sculta) 的声明式建模语法与 `group/pivot` 思路。
> 实现：`modules/runtime/src/model/`（编译器 + 几何核心）、`src/api/model.cpp`、`src/model/model_runtime.cpp`。
> 样例：`scenes/runtime_model/`（含 `geometry_showcase.scn`）；单测 `ctest -R 'model_dsl|model_geometry|runtime_model_(geometry_)?e2e|codegen_drift'`。

## 1. 定位

MQM（maque model，`.mqm` 文本）是**运行时构造模型与 PBR 材质的声明式前端**：

- 脚本 `model.load("models/turret.mqm", params_json)` 或 `model.compile(source, base_dir, params)` 编译得到模型句柄；
- `model.instantiate(handle, parent, x, y, z)` 把模型变成**实体子树**（root → 分组 → 材质叶节点）；
- 叶节点是普通 `render.MeshRenderer` + `asset.PbrMaterial`，几何通过现有 `host.mesh_upload` 同一套
  48B 顶点 / `runtime://<handle>` 路径上传，因此阴影、CSM、视锥剔除、拾取、材质编辑全部复用现有渲染链。

它**不是** Sculta 的移植，也不是 `.sculta` 兼容格式：

| 维度 | Sculta-Pipe | MQM v1 |
|------|-------------|--------|
| 坐标 | Z-up，导出 GLB 时转 Y-up | **原生 Y-up**（与 maque 节点/相机/物理一致） |
| 材质 | 每个 part 内联参数；同名可不同参数 | **命名调色板**；同名首次定义生效，后续只能引用/相同参数重复 |
| 输出 | 水密 B-rep / CSG / 可导出 CAD | 可渲染三角网格 + 桶合并；基础图元/CSG/拓扑算子通常输出闭合网格，但不是精确 B-rep |
| 分组 | 层级 + pivot | 层级 + pivot（**平移枢轴**；旋转由运行时节点完成） |
| CAD 算子 | CSG / bevel / shell / extrude2d / revolve / loft / sweep / gear… | **支持常用子集**：CSG、等宽 bevel、shell、按面挤出、extrude2d/revolve/loft/sweep/gear、mirror/align/on（见 §3.3；复杂的 CAD 曲面/倒角仍走 Sculta→GLB） |
| 单位/颜色 | 米 + sRGB | 米 + sRGB（写入 `PbrMaterial.base_color` 前转线性） |

**适用**：参数化/运行时变体的轻量道具（炮塔、箱子、机器人、拾取物、模块化部件）、带开孔/倒角/抽壳/旋转体/齿轮的程序化部件、原型验证。
**不适用**：需要导出 CAD/B-rep、NURBS、变半径/多段倒角、CAD 级布尔容差或超大规模网格的资产——请继续用离线 Sculta → `.glb` 迁移（见 docs/31）。

## 2. 快速开始

`scenes/runtime_model/runtime_model.scn` + `models/turret.mqm` + `model_probe.js` 是完整可运行样例：

```bash
./build/samples/player/maque_player scenes/runtime_model/runtime_model.scn
./build/samples/player/maque_player scenes/runtime_model/geometry_showcase.scn
ctest --test-dir build -R '^(model_dsl|model_geometry|runtime_model_(geometry_)?e2e)$' --output-on-failure
```

`geometry_showcase.scn` 用一个模型展示 `bevel(vertical)+cut`、`on`、`gear`、`shell`、`revolve`、
`extrude2d`（带孔板）、`loft`、`sweep` 与 `mirror`；`tests/runtime_model_geometry_e2e.sh` 校验其加载统计、
5 个材质桶/网格上传、像素结构与两次渲染确定性。

最小模型：

```text
# crate.mqm — Y-up、米、sRGB
version 1
mat("paint", color="#4b5a3e", roughness=0.62)
mat("brass", color="#c9973f", metallic=0.90, roughness=0.30)
body = box(1.2, 0.68, 0.82, y0=0) | mat("paint") | group("body")
_bolt = cyl(0.04, 0.05, segs=12) | mat("brass")
inst(_bolt, at=[(-0.4, 0.5, 0.43), (0.4, 0.5, 0.43)], group="body")
```

```js
function on_start() {
  const h = model.load("models/crate.mqm", "");           // 参数覆盖可写 '{"paint":"#3f5e58"}'
  if (h < 0) { log("load failed: " + model.last_error()); return; }
  const root = model.instantiate(h, -1, 1.5, 0.0, 0.0);    // parent=-1 挂到场景根
  if (root < 0) { log("spawn failed: " + model.last_error()); return; }
  const body = model.instance_group(root, "body");         // 分组节点（可旋转/移动/显隐）
  node_set_local_rotation(body, 0.0, 0.35, 0.0);
  log("parts=" + model.part_count(h) + " materials=" + model.material_count(h));
}

function update(dt) {
  const lid = model.instance_group(root, "lid");           // 运行时动画：绕铰链开合
  if (lid >= 0) node_set_local_rotation(lid, -0.6 * (0.5 + 0.5 * Math.sin(director_frame() * 0.1)), 0, 0);
}
```

## 3. DSL 语法（MQM v1）

UTF-8 文本；`#` 到行尾是注释；语句用换行或 `;` 分隔；括号/列表/`inst` 参数内可换行；
管道可写成 `a\n | op(...)`（前导 `|` 自动续行）。**没有** `//` 注释（`//` 不是运算）。

### 3.1 语句

| 语句 | 说明 |
|------|------|
| `version 1` | 可选，必须第一条；缺省=1；其他版本报错 |
| `units("m"\|"cm"\|"mm"\|"um"\|"in"\|"ft")` | 可选一次，必须在任何几何创建之前；只缩放最终位置/枢轴/UV，**不**缩放参数、角度、材质因子 |
| `param name = 默认值` | 可在 `model.load`/`model.compile` 的 `params` JSON 中覆盖；支持数字/字符串/布尔/3-4 数字元组 |
| `mat("name", ...)` | 定义调色板材质（见 §3.4）；也可作为管道算子 `mesh \| mat("name")` |
| `group("a/b", pivot=...)` | 单独调用可声明空分组/枢轴；管道形式 `mesh \| group("a/b", pivot=...)` 把几何归入分组 |
| `inst(proto, at=[...], rot=[...], scale=..., group="...")` | 展开实例（可直接成句；也可赋值/继续管道） |
| `name = expr` | 命名网格变量 → 输出一个部件；`_name` 为辅助变量，不输出；标量/元组/列表变量用于参数化 |
| 裸表达式 | 结果为网格时自动输出（如 `inst(...)` 成句）；`mat/group/units` 单独调用无返回值 |

名称不可重定义/覆盖。所有名字（包括 `param`）在语句处立即求值并绑定；不支持前向引用。
`param` 的 JSON 覆盖类型必须与默认值一致（元组长度也必须一致）；未知键/类型不符/覆盖非 `param` 均报错。

### 3.2 表达式

- 数字（整/浮点/科学计数）、双引号字符串（`\n \t \r \" \\`）、`true`/`false`、`pi`；
- 数字元组 `(x, y, z)` / `(r, g, b, a)`，数字列表 `[...]`（用于 `inst.at/rot`）；
- 变量、括号、算术 `+ - * / %`（一元 `-`/`+`；字符串只支持 `+` 拼接；除零/非有限值报错）；
- 数学：`sqrt abs sin cos tan asin acos atan atan2 rad deg pow floor ceil round min max clamp lerp len sum`；
  - 三角函数用**弧度**；`rot(...)` 用**度**；`rad(deg)`/`deg(rad)` 互转；
  - `min/max` 支持多参数或单个元组/列表。
- **不支持**：比较/逻辑运算、`if/else`、列表推导、`def` 宏、索引、`rand`、`range`。参数化靠 `param` + 算术；
  重复结构用 `array` / `radial` / `inst`。

### 3.3 图元与变换

所有图元以原点为中心（`at=` 平移，`y0=` 把**最低 Y** 放到指定值并覆盖 `at.y`），Y-up，CCW 朝外。

| 图元 | 参数 | 默认/约束 |
|------|------|-----------|
| `box(sx, sy, sz)` | X/Y/Z 尺寸 | 全部 > 0 |
| `cyl(r, h, segs=24)` | 半径、高（Y 轴） | r/h > 0；segs 3..128 |
| `cone(r0, r1, h, segs=24)` | 底半径 r0 @ -h/2、顶半径 r1 @ +h/2 | r0,r1 ≥ 0 且不同时为 0；允许 apex；segs 3..128 |
| `sphere(r, segs=24, rings=12)` | UV 球，极点在 ±Y | r > 0；segs 3..128；rings 3..64 |
| `capsule(r, h, segs=24, rings=8)` | 总高 h（含两端半球） | h ≥ 2r；segs 3..128；rings 3..64（每半球纬度带） |
| `torus(R, r, segs=24, rings=12)` | 环在 XZ 平面、轴 +Y | R/r > 0；segs 3..128；rings 3..64 |
| `pipe(r_out, r_in, h, segs=24)` | 空心圆柱 + 上下环带端盖 | r_out > r_in > 0；h > 0；segs 3..128 |

几何构造图元（直接调用；可再参与 `| move(...) | ...`，但不能放在管道右侧当算子）：

| 图元 | 参数 | 语义 / 约束 |
|------|------|-------------|
| `extrude2d(profile, d1, ...)` 或 `extrude2d(profile, d0, d1, ...)` | `profile`: `[(a,b),...]` 闭合外轮廓；`holes=[[(...)..],...]`；`plane="xy"\|"xz"\|"yz"`（缺省 `xy`）；`at=(x,y,z)` 或三元组列表 | 2D 轮廓沿平面法线从 `d0` 到 `d1` 挤出（单距离时 `d0=0`）；`d0≠d1`。`xy` 沿 Z、`xz` 沿 Y、`yz` 沿 X。支持凹多边形与多个孔洞（孔必须在外轮廓内且不相交）；端盖自动三角化。`at` 支持多份平移合并 |
| `revolve(profile, segs=32)` | `profile`: `[(r,y),...]`（`r≥0`）；`segs` 3..128 | 绕 +Y 轴旋转。首尾相同视为闭合环（空心环/碗，不封轴）；不闭合时按实心旋转体自动补轴点并封口。UV：`u=角度·r_max`、`v=轮廓弧长` |
| `loft(sections, segs=24, exact=false)` | `sections`: `[(y, [(x,z),...]),...]`，至少 2 个；`segs` 8..128 | 截面位于 XZ 平面。所有截面点数相同→按顶点顺序直接连接；点数不同→按周长等弧长重采样到 `segs`（`exact=true` 时点数不同直接报错）。上下端盖三角化 |
| `sweep(profile, path, scale_end=1.0, twist=0.0, closed=false)` | `profile`: 2D 局部截面 `[(u,v),...]`；`path`: `[(x,y,z),...]`，至少 2 点（闭合≥3 点）；`twist` 为总扭转角（度） | 平行输运标架沿 3D 折线扫掠；截面从 1 线性缩放到 `scale_end`。非闭合路径两端封盖；`closed=true` 首尾相连、不封盖 |
| `gear(teeth, module=1.0, h=1.0, pressure_angle=20, bore=0.0, at=?, y0=?)` | `teeth` 3..256；`pressure_angle` 5..35°；`bore` ≥0 且小于齿根圆半径；`h` > 0，`module` > 0 | 渐开线近似直齿圆柱齿轮，轴线 +Y、齿 0 中心在 +X、竖直方向居中；`bore>0` 时端盖带圆孔。`y0` 把最低 Y 对齐到指定值并覆盖 `at.y` |

几何管道算子（`lhs | op(...)`；结果继承 `lhs` 的材质/分组/平滑元数据，`other` 的材质被忽略）：

| 算子 | 语义 |
|------|------|
| `mirror(x\|y\|z)` | 关于过原点的对应坐标平面镜像，并翻转三角形绕序保持朝外 |
| `align(axis, min\|center\|max, value)` | 把包围盒在 `axis` 上的最小/中心/最大值对齐到 `value` |
| `align_z0(value)` | 把**最低 Y** 对齐到 `value`（Y-up 下即“落地”；保留 Sculta 名称） |
| `on(base, gap=0)` | 把 `lhs` 的最低 Y 放到 `base` 的最高 Y + `gap`，X/Z 不变；`base` 可为网格值或网格变量名 |
| `add(other, at=?)` / `cut(other, at=?)` / `intersect(other, at=?)` | BSP 布尔并/差/交。`other` 可为网格或变量名；`at=(x,y,z)` 或三元组列表（每个位置依次作用一次）；结果保留 `lhs` 元数据。要求两侧都是闭合实体；`cut`/`intersect` 结果为空时报错 |
| `bevel(selector, width, segs=1)` | 等宽倒角；`width>0`；`segs` 目前只支持 1（>1 报错）。选择器见下表 |
| `shell(thickness, open_top=true)` | 抽壳：`thickness>0`；`open_top=true` 去掉朝上的顶面并生成内外壁与封边（开口壳），`false` 生成封闭空腔壳。厚度相对内部空间过大时报错 |
| `extrude(faces, distance)` | 把选中面沿各自法线再挤出 `distance>0`；选择器 `top/bottom/front/back/left/right/sides/all`（`sides`=非顶/底面；方向按法线主轴判定，主分量阈值 0.7）。单个或互不相邻的面保持闭合；多个相邻面同时挤出时各自独立挤出，接缝可能重叠（不做布尔并） |

`bevel` 选择器（无引号裸符号或字符串）：`all`（所有面间边）、`sharp`（二面角 ≥30°；`sharp:<deg>` 必须写成字符串如 `"sharp:45"`）、`vertical`（边方向接近 Y 轴）、`horizontal`（边方向接近 XZ 平面）、`top_rim` / `bottom_rim`（两端都在最高/最低 Y 附近）、`boundary`（开放边界边）。非凸实体仅支持 `all`；凸多面体（box/cyl 等）支持全部选择器（`vertical` 走半空间裁剪，其余走逐面内缩）。带孔洞的面（如 CSG 开孔后的端盖）暂不支持 bevel；球面等曲面会按小平面片逐片倒角，面数较大且不是解析圆角。

`bevel/shell/extrude(faces)` 的输入要求是闭合、绕序一致的多面体；新生成面使用平面投影 UV，不保留原始 UV 布局。球体/圆柱等曲面由小平面组成，倒角面数会显著增加。

管道算子：

| 算子 | 语义 |
|------|------|
| `move(x,y,z)` / `rot(rx,ry,rz)` / `scale(s)` 或 `scale(sx,sy,sz)` | 绕**模型原点**变换；按管道顺序应用。`rot` 角度、欧拉顺序 `Rz·Ry·Rx`；`scale` 仅正数。`move(...) \| rot(...)` 与 `rot(...) \| move(...)` 结果不同 |
| `array(n, step)` | 含原始几何在内共 n 份，第 k 份平移 `k*step`；n 1..256 |
| `radial(n, r, axis="y")` | 含原始共 n 份，在垂直 axis 的平面半径 r 圆周上**只平移、不转向**；n 1..256 |
| `inst(proto, at=[...], rot=[...], scale=..., group="...")` | 1..256 份；原型为网格变量名或管道结果；`rot` 可单三元组（全同）或与 at 等长；`scale` 标量或三元组；`group` 覆盖原分组；材质/平滑继承原型；**展开几何**（非 GPU instancing） |
| `group(path, pivot=...)` | 见 §3.5 |
| `mat("name", ...)` | 见 §3.4 |
| `smooth(angle=35)` / `flat()` | 设置该部件的自动平滑阈值（度，0..180）或全平面 |
| `units("...")` | 只能单独成句 |

`inst` 原型若为辅助变量（`_bolt`）不会单独输出；命名部件若被 `inst` 使用仍会输出（与 Sculta 的 helper 约定一致：不需要的中间物请用 `_` 前缀）。

### 3.4 材质调色板

```text
mat("armor", color="#5b6673", metallic=0.85, roughness=0.38)
mat("lens", color="#ffb020", emissive="#ff7a10", emissive_strength=2.5, roughness=0.25)
mat("paint", color=paint, roughness=0.62, base_color_texture="textures/crate_panel.png")
```

- **首次定义生效**；后续 `mat("armor")` 只引用。带参数重复定义时每个给出的字段必须与首次一致，否则报错；
  想改外观请定义新材质名或用脚本改节点 `PbrMaterial`。
- 名称：`[A-Za-z_][A-Za-z0-9_.-]*`，不能含 `/`，不能是 `.`/`..`。
- 支持字段：

| 字段 | DSL 值 | 映射到 `asset.PbrMaterial` |
|------|--------|-----------------------------|
| `color` | `#rgb/#rgba/#rrggbb/#rrggbbaa` 或 3-4 数字元组（0..1） | **sRGB→线性** 写入 `base_color.rgb`；alpha 见下 |
| `alpha` | 0..1 | 与 `color` 的 alpha 相乘 → `base_color.a`；未显式给 `alpha_mode` 且 alpha<1 时自动 `Blend` |
| `metallic` / `roughness` | 0..1（roughness 夹到 ≥0.02） | 同名字段 |
| `emissive` / `emissive_strength` | 颜色（sRGB）/ ≥0 | `emissive`（线性）、`emissive_intensity` |
| `double_sided` | bool | 同时写 `double_sided` 与 `side`：false→Front，true→Double |
| `alpha_mode` | `"opaque"\|"mask"\|"blend"` 或 0/1/2 | `alpha_mode`；`alpha_cutoff` 0..1 |
| `shading_model` | `standard/physical/basic/lambert/phong/toon/normal/matcap/depth/shadow` 或 0..9 | `shading_model`；`unlit=true` 等价 `basic`（与 shading_model 二选一） |
| `clearcoat` / `clearcoat_roughness` / `transmission` / `ior` / `env_intensity` / `normal_scale` / `occlusion_strength` | 数字；transmission 0..1，ior>0，env≥0 | 同名字段（transmission→`transmission_factor`） |
| `uv_scale` / `uv_offset` | 数字或 2 元组 | `uv_scale` / `uv_offset` |
| `base_color_texture`（别名 `texture`）/ `metallic_roughness_texture` / `normal_texture` / `occlusion_texture` / `emissive_texture` / `matcap_texture` | 字符串路径 | 字段原样保存；运行时按模型目录解析为 VFS 路径 |

- 颜色是**显示 sRGB**，编译时一次性转线性（与 Sculta/GLB 一致）；脚本后续改 `PbrMaterial.base_color` 时要用线性值。
- 贴图路径相对 `.mqm` 文件所在目录（`model.compile` 则相对 `base_dir`）；绝对路径/`builtin:`/协议路径原样保留。
  `model.instantiate` 时立即预解码/上传 base/emissive/matcap（sRGB）与 MR/AO/normal（线性 mip），避免首帧 IO。
- 一个部件/网格桶只有一个材质（`mat` 最后一次生效）；一个对象要多材质请拆成多个部件/分组（`(group, material)` 桶）。没有逐面材质。
- 默认材质名为 `default`（未 `mat()` 的几何使用；若用户已定义 `default` 则复用）。

### 3.5 分组、枢轴与桶

```text
housing = cyl(0.44, 0.26, y0=0.60) | mat("armor") | group("yaw", pivot="base")
barrel  = cyl(0.105, 1.4) | rot(90, 0, 0) | move(0, 1.06, 0.98)
          | mat("gunmetal") | group("yaw/barrel", pivot=(0, 1.06, 0.28))
```

- `group("a/b")` 路径段成为嵌套节点；父路径自动创建。空段/`.`/`..`/空白段非法。
- **pivot** 是分组节点在**模型空间**的原点（DSL 单位，最终随 `units` 转米）：
  - 缺省 `"origin"` = 模型原点 `(0,0,0)`；
  - `"base"` / `"center"`：管道形式时取**当前被分组网格**包围盒的底心/中心；重复给同一分组时结果必须一致；
  - 单独 `group("path", pivot="base"/"center")` 时取该分组直属几何（没有则取子树几何）的包围盒；
  - `(x, y, z)` 显式模型空间点。
  - 同一路径的 pivot 只可确定一次；冲突报错。
- 分组节点 `local_position = pivot(自身) − pivot(父分组)`；未声明的父分组按 origin。
- 每个网格桶的顶点 = 世界模型几何 − **所属分组 pivot**；桶挂在该分组节点下、叶节点本地变换恒为 identity。
  所以脚本旋转分组节点 = 绕其 pivot 转动；父分组旋转会带动子分组。
- **桶合并**：同一 `(group, material)` 的所有几何合并为一个网格/叶实体（减少 draw 与实体数）。
  叶节点名 = 材质名；分组节点名 = 路径段。**同级分组段名与材质叶名不得相同**（加载报错，避免 `node_find_path` 歧义）。
- 例：`yaw` 下 `armor`/`gunmetal`/`lens` 各一个叶节点；`yaw/barrel` 下 `gunmetal`/`accent`。
  `node_find_path(root, "yaw/barrel")` 取分组；`model.instance_part(root, index)` 取叶；`model.instance_group(root, path)` 直接取分组。
- **限制**：分组节点只有平移枢轴，DSL 里烘焙的旋转/缩放不会变成节点 rest TRS。若某个子装配在建模姿态就有弯折，
  运行时旋转将围绕模型轴而非弯折后的局部轴；需要复杂关节时拆成更多分组或后续扩展 rest TRS。
- 合并后不能单独显隐/隐藏某个原始变量；需要独立控制请给它单独分组。

### 3.6 法线 / UV / 切线 / 绕序

- 顶点布局：**48B** `pos3 | normal3 | tangent4 | uv2`；索引 `uint32` 三角列表；Y-up 右手系、CCW 朝外。
- 法线在 `mesh_finalize` 按**自动平滑 35°** 计算：按位置焊接近邻面，对角点按夹角加权平均；二面角 ≤ 阈值的面共享法线，
  > 阈值的边拆分为硬边（box 全硬边；24 段圆柱/球侧面平滑、端盖硬边；6 段圆柱默认自然呈多边形硬边）。
  `flat()`=0°，`smooth(60)` 等可调。平滑**只在同一部件内**进行，不跨部件/桶。
- UV 由图元生成，单位为**模型单位**（最终乘 `units` 成米），便于按米铺贴图：
  - box 逐面平面投影（面内坐标，范围 ±半边长）；cyl/cone/pipe 侧面 `u=θ·r`、`v=y`，端盖/环带 `u=x,v=z`；
  - cone 侧面 `u=θ·max(r0,r1)`；sphere `u=方位角·r`、`v=极角·r`；capsule `v` 为自顶极点的弧长；
  - torus `u=主环角·R`、`v=小环角·r`；所有缝/极点复制顶点以保留 UV 接缝。
- `tangent` 恒为 `(1,0,0,1)`：maque PBR layout-0 着色器用屏幕空间导数构造切线基，不读 TANGENT（与内建图元一致）。
- `scale` 仅支持正缩放；需要镜像请用 `mirror(x|y|z)`（它翻转绕序保持朝外，不用负 scale）。`mirror`/所有 CSG 与拓扑算子生成的面同样按最终绕序计算法线；新面 UV 由算子自行生成（平面投影或按周长/深度），不保证与原 UV 连续。
- 图元与几何算子通常输出闭合网格（常见输入已测），但 `inst/array/radial`、多部件组合或带接缝的多面挤出不做整体水密性保证；允许部件重叠。

## 4. 编译产物与实例化

`ModelAsset`（`src/model/model_types.h`）：

- `materials[]`：调色板（定义序，可含未使用材质）；
- `groups[]`：父先子的分组树（path/parent/pivot/local_position，米）；
- `parts[]`：`(group, material)` 桶 → 48B 顶点/索引/局部 AABB；
- 统计与模型 AABB。

实例化（`model.instantiate`）：

```text
turret (root, local position = (x,y,z), scene.Transform3D)
├─ base                          (pivot - 父 pivot)
│  ├─ armor  (leaf: MeshRenderer + PbrMaterial, runtime://H)
│  ├─ gunmetal
│  └─ brass
├─ yaw                           (pivot="base" → local (0,0.6,0))
│  ├─ armor / gunmetal / lens
│  └─ barrel                     (local (0,0.46,0.28))
│     ├─ gunmetal
│     └─ accent
```

- 全部节点登记到当前脚本实例（`entity_instance`），可被事件/实例卸载/销毁管理；root 销毁即销毁整棵子树。
- 模型网格在第一次 `instantiate` 时按桶上传（同 `host.mesh_upload` 的 1024 句柄 / 512 MiB 每场景预算）；
  同一模型多次实例化**共享**这些网格句柄；材质是叶节点上的独立 `PbrMaterial` 组件，每次实例化复制一份
  （可逐实例改色/粗糙度；脚本侧改的是线性颜色）。
- 默认**单面**材质（`side=Front`）；开放面片请显式 `double_sided=true`。
- 场景 `has_3d=false` 时首次实例化会调用 `setup_3d()` 启用 3D 路径；**仍需场景/运行时提供 `Camera3D` 与 `Light` 才能看到画面**。
- 拾取返回**叶实体**；用 `model.instance_root(hit)` 回到模型根，用 `model.instance_model(root)` 取模型句柄。
- 失败原子性：先校验分组/材质引用、逐桶 `validate_mesh_upload`、句柄/字节预算，再上传；节点构建失败会删除已建子树，
  不发布实例记录（已上传的网格留在模型句柄上供重试，release/切场景统一释放）。失败日志一行到 stderr，`model.last_error()` 可读。

## 5. 脚本 API（namespaces `model`）

声明在 `modules/core/data/schema/runtime/model.yaml`（由 codegen 生成 JS/Lua 绑定与 `maque.d.ts`）。
JS 调用为 `model.load(...)`；Lua 为 `model.load(...)`。`params` 为空时传 `""`（JS 省略尾参也可，绑定默认空串）。

| 函数 | 返回 | 说明 |
|------|------|------|
| `model.load(path, params)` | float | 相对当前脚本实例路径加载 `.mqm`；`params` 为覆盖 `param` 的 JSON 对象字符串（`""`=默认）；返回句柄≥1，失败 -1 |
| `model.compile(source, base_dir, params)` | float | 编译内联 DSL（运行时拼接参数生成）；`base_dir` 相对当前实例基准（`""`=当前基准），用于贴图相对路径；模型名 `model`；失败 -1 |
| `model.instantiate(handle, parent, x, y, z)` | float | 实例化；`parent<0`=场景根；root 本地位置 `(x,y,z)`；返回 root 实体 id，失败 -1 |
| `model.release(handle)` | float | 释放模型；**仅当没有存活实例 root 时成功**（1/0），并销毁其上传网格；有实例时失败并设 `last_error` |
| `model.valid(handle)` | float | 当前场景内句柄是否仍有效（1/0） |
| `model.last_error()` | string | 最近一次模型操作错误；编译错误格式 `path:line:col: message`；查询不清空 |
| `model.part_count(handle)` | float | 网格桶/叶节点数量 |
| `model.part_name(handle, i)` | string | 桶逻辑名（`group/material` 或 `material`）；越界 `""` |
| `model.part_material(handle, i)` | string | 桶使用的材质名 |
| `model.part_index(handle, name)` | float | 按逻辑名精确查桶下标；找不到 -1 |
| `model.material_count(handle)` | float | 调色板数量（含未使用定义） |
| `model.material_name(handle, i)` | string | 第 i 个材质名 |
| `model.instance_part_count(root)` | float | 实例叶节点数（root 非存活模型根 → 0） |
| `model.instance_part(root, i)` | float | 第 i 个叶实体 id；无效/越界 -1 |
| `model.instance_group(root, path)` | float | 分组路径 → 分组实体 id（`""`=root）；缺失 -1 |
| `model.instance_root(entity)` | float | 任意模型节点（root/分组/叶）→ 实例 root；不属于/root 已销毁 -1 |
| `model.instance_model(entity)` | float | 任意模型节点（root/分组/叶）→ 模型句柄；不属于 -1 |

**句柄生命周期**：

- 模型句柄与实例映射都是**场景作用域**：`director_load_scene` / 场景重载时 `clear_asset_caches` 清空注册表与上传网格，
  旧句柄失效；`next_model_handle` / `next_uploaded_mesh` 单调不回退，旧数值不会别名到新模型。
- 不缓存编译结果：每次 `model.load` 编译并分配新句柄；同一模型多次实例化复用已上传网格。想要多个参数变体就加载多个句柄。
- 场景重载会让 root VM 的 `on_start` 重新运行，请在那里重新 `model.load`/`instantiate`；`.mqm` 无热重载。
- `model.release` 后已销毁实例的旧句柄无效；模型不写入 `.scn`，运行时节点/材质不参与 `.scn` 序列化（与 `mesh_upload` 同一限制）。
- 典型模式：`try { load }`；`on_start` 里只调用一次；用 `global_*` / 持久状态记住要重建的模型参数；每帧不要 `model.load`。
- 模型内部所有名称/桶顺序确定；相同输入产生逐字节一致的网格与节点序列（e2e 断言两次渲染一致）。

## 6. 限额与错误

编译期（`model_dsl.h`）：源码 512 KiB；语句 4096；表达式嵌套 64；`param` 64；材质 64；分组 128；
部件/辅助源 1024；`inst`/`array`/`radial` 每次 1..256；桶 256；模型顶点 500k；三角形 1M；`segs` 3..128；`rings` 3..64。

几何算子额外限制：

- `revolve`：`segs` 3..128；`extrude2d` 要求 `d0≠d1` 且孔洞在外轮廓内；`gear` 齿数 3..256、压力角 5..35°、`bore` 小于齿根圆半径。
- `loft`：至少 2 个截面；点数不同时 `segs` 需在 8..128；`exact=true` 禁止用重采样掩盖点数差异。
- `sweep`：路径至少 2 点（闭合至少 3 点），相邻点不能重合；`scale_end` 不能为 0/负（否则结果退化）。
- `bevel`：`segs` 只能为 1；带孔面、非凸实体的非 `all` 选择器、宽度过大导致内缩自交都会报错。
- `shell`：内部空间不足（局部厚度不足 2×thickness）、非闭合输入会报错；`extrude(faces)` 距离必须 >0。
- `add/cut/intersect`：单侧输入三角形上限 100000；BSP 深度上限 512；节点/多边形各 500000；累计中间多边形 8000000；输出三角形上限 2000000。超限或输入非闭合会报明确中文错误。

运行期：复用 `mesh_upload` 的 2M 顶点 / 6M 索引 / 1024 句柄 / 512 MiB 每场景；`instantiate` 先预检句柄数与字节预算。

错误示例（stderr 一行 + `model.last_error()`）：

```text
runtime: model: /models/turret.mqm:12:3: 材质 'armor' 已定义且参数不同（同名材质首个定义生效）
runtime: model: model:1:1: cut 失败：add/cut/intersect 需要闭合实体：A 不是封闭网格：第 1 个三角形处的一条无向边被 1 个三角形共享
```

不支持但会给出**明确诊断**的名字：`smooth_add/smooth_cut/smooth_intersect`（平滑布尔）、`inset/subsurf/text3d/tube/
thread/arc_tube/sheet/section/features/clearance/deform/remesh/repair/bisect/decimate/vcolor/unwrap/solidify/map_surface/decal_anchor/intent`
（CAD/网格后处理）、`pattern_linear/pattern_radial/facets`、`load/import/include/load_scene/load_solid/load_csv/load_json`
（自包含限制）、`def/del/assert/rand/range`。
未知函数/变量、非法尺寸、负缩放、越界索引/超限、非有限数都会在编译期报错并回滚。

## 7. 与离线 Sculta→GLB 的分工

- **MQM**：运行时参数化、轻量可动画分组、需要逐实例改材质/位置的场景道具；也覆盖常见几何构造（布尔开孔、等宽倒角、抽壳、放样/扫掠/旋转/齿轮、镜像/对齐）。模型文件小、编译快，但生成的是渲染用三角网格，不是 CAD B-rep。
- **Sculta→GLB（docs/31）**：需要精确 B-rep/CAD 导出、NURBS、变半径/多段圆角、复杂曲面连续性或超大规模布尔的复杂静态资产；离线生成 `.glb` + `.scn`，运行时走 glTF 直读（完整 PBR/KHR、纹理、动画、morph）。
- 两者可以混用：重型/精修静态资产用 glTF，运行时生成的炮塔/宝箱/拾取物/参数化开孔件用 `.mqm`。

## 8. 开发与测试

- 代码：`modules/runtime/src/model/model_mesh.{h,cpp}`（图元/变换/自动平滑/48B 打包，纯 CPU）、
  `model_poly.{h,cpp}`（多边形清理/带孔耳切三角化）、`model_geometry.{h,cpp}`（mirror/align/on/extrude2d/revolve/gear）、
  `model_sweep.cpp`（loft/sweep）、`model_csg.{h,cpp}`（BSP CSG）、`model_bevel.cpp`（bevel）、
  `model_shell.cpp`（shell/extrude(faces)）、`model_dsl.{h,cpp}`（词法/递归下降求值/调色板/分组/桶）、
  `model_runtime.cpp`（Engine 上传/节点/材质/释放）、
  `src/api/model.cpp`（脚本接口）、`state/model_state.h`、`schema/runtime/model.yaml`。
- 单测：`modules/runtime/tests/model_dsl_test.cpp`（不依赖 Engine/GPU）：参数/单位/材质 sRGB/枢轴与桶合并/
  `array/radial/inst`/平滑/错误行号等；`modules/runtime/tests/model_geometry_test.cpp`：DSL 全链路覆盖
  mirror/align/on、extrude2d（含孔洞/凹多边形）、revolve、gear、loft/sweep、CSG 体积与边界、
  bevel/shell/extrude(faces) 的闭合性/体积/包围盒与错误路径（如 bevel segs>1、孔在外轮廓外、路径重合）。
- e2e：`scenes/runtime_model/` + `tests/runtime_model_e2e.sh`：文件加载/内联编译、错误路径、节点树/枢轴、
  材质线性值、运行时改材质、实例归属、拾取、release 生命周期、参数覆盖、场景重载（句柄递增/旧句柄失效/15 网格 2 模型 1 贴图清理）、
  两次渲染确定性、像素结构（橙色炮口/绿色贴图箱/重载后蓝色 accent）；`geometry_showcase.scn` +
  `tests/runtime_model_geometry_e2e.sh`：几何算子模型加载/分组桶/上传计数/像素结构/确定性。
- 回归：`ctest --test-dir build -R '^(model_dsl|model_geometry|runtime_model_(geometry_)?e2e|codegen_drift|bindings_e2e)$'`；
  改 schema 后需重新生成 `modules/core/data/generated/`（见 docs/21）。

## 9. 已知边界 / 后续

- 几何算子覆盖的是**渲染级网格**而非精确 CAD：CSG 为 BSP 布尔（共面/退化输入可能产生额外三角或触发上限）；`bevel` 只有单段等宽倒角（无多段圆角/变半径/顶点专用倒角），带孔面与非凸实体的局部选择器不支持；`shell` 假设闭合多面体且内部空间足够（不是通用壁厚/中面求解器）；`extrude(faces)` 多相邻面独立挤出可能重叠；loft/sweep/revolve 用折线/多边形近似曲面。
- 仍不支持 `text3d/inset/subsurf/tube/thread/arc_tube/sheet`、smooth 布尔、网格修复/简化/展开、`def`/推导/条件/导入/包含、材质逐面分配。
- 分组只有平移枢轴；无 rest rotation/scale；合并桶后原始变量不可单独控制。
- `inst`/`array`/`radial` 展开顶点（非共享实例）；运行时重复对象用多个 `model.instantiate` 共享网格。
- 无独立 `.mqm` 资产缓存/热重载；每次 load 编译并上传（同场景内共享）。
- 运行时模型节点不序列化进 `.scn`；快照/回放中只保留普通节点状态；重载/切场景需脚本重建。
- 负缩放、逐面材质、逐实例参数化材质（除脚本改组件外）、材质共享实例、材质覆盖 API 未做。
  引擎层已支持运行期上传网格的多材质 submesh（[docs/41](41-多材质submesh与批量网格上传.md)），
  但 MQM 仍按 `(group, material)` 分桶、尚未把同组多材质桶合并成一个多 submesh 网格。
- 贴图只支持路径引用（无内嵌图/运行时生成纹理）；`rendertexture://` 需先存在，模型材质不参与 RT 依赖图。
- 自动平滑在 Windows/Linux/WASM 的三角函数末位可能有 ULP 差异；不要用模型生成的顶点/包围盒做跨平台逐位模拟真相。
