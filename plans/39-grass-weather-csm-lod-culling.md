# 39 · 3D 草地、动态天气、CSM 级联阴影、LOD 与多维 Culling 管线

> 目标：在 maque 的 WebGPU 3D 渲染管线上探索并完整落地一套面向大尺度户外 3D 场景的协同渲染体系：
> **CSM 级联阴影** + **多维 Culling（CPU + GPU Hi-Z）** + **通用与草地 LOD** + **动态天气与程序化大气天空** + **GPU-Driven 3D 草地**。
> 约束：严格遵守 maque 的 C ABI（append-only）、单一真相 schema、单线程确定性模拟、旧场景零回归。

---

## 1. 总体架构与协同数据流

```
Scene Tree (Node + Components)
 ├── render.Weather      ──► runtime WeatherSystem (昼夜太阳/风场/雨雪/闪电/湿润/积雪/高度雾)
 │                               │
 │                               ├─► 同步主方向光方向/颜色/强度 (auto_sun_light)
 │                               ├─► 填充 frame3d.weather (程序化天空/云/风/表面湿度与积雪/高度雾)
 │                               └─► 生成环绕相机 GPU 降水实例 (Rain 拉伸雨丝 / Snow 飘落雪片)
 │
 ├── render.LodGroup     ──► runtime extract_3d (Distance / ScreenSize + 迟滞防抖 + Dither Crossfade)
 │                               └─► 选定 LOD Mesh + 阴影降级 LOD + draw.flags 编码 crossfade
 │
 ├── render.MeshRenderer ──► runtime extract_3d (distance/occluder/cast_shadow/frustum_culled)
 │                               └─► frame3d.draws[] + frame3d.draw_ext[] (每 draw 扩展：max_dist/lod_fade/shadow_mesh/occluder)
 │
 ├── render.GrassField   ──► runtime extract_3d (区块级 CPU 粗剔除 + 交互压弯球列表)
 │                               └─► frame3d.grass_fields[] (GPU-Driven 草地描述符)
 │
 └── render.Light (Dir)  ──► frame3d.csm (cascades 1..4 / res / split_lambda / blend / normal_bias / fade)

maque::gfx (WebGPU) — 单帧 CommandEncoder 统一提交
 ├── Pass 0 · CPU Multi-Layer Culling (Layer Mask → Distance → Sphere+AABB Frustum → Small Feature → Coarse Occluder Z-Buffer)
 ├── Pass 1 · CSM Shadow Depth Pass (Depth32Float 2DArray × 1..4 layers + Bounding Sphere + Texel Snapping + Per-Cascade Frustum/Size Culling + Grass LOD0 Shadow)
 ├── Pass 2 · GPU Grass Compute Culling & LOD Binning (cs_grass_reset → cs_grass_cull: Distance/Density/Frustum/Temporal Hi-Z Occlusion → LOD0/1/2 Indirect Args)
 ├── Pass 3 · Main 3D Render Pass (Procedural Weather Sky + PBR Opaque [CSM + Wetness/Snow + Height Fog + Bayer Dither LOD] + GPU Grass Indirect Draw LOD0/1/2 [Wind Waves + Interactors + SSS + CSM] + Blend + Particles/Precipitation)
 └── Pass 4 · GPU Compute Hi-Z Depth Pyramid Build (cs_hiz_from_depth[/msaa] → 2×2 MAX Reduction Mip1..K 供下一帧遮挡剔除)
```

---

## 2. 接口层设计（单一真相 `schema/`，append-only）

### 2.1 场景组件（`modules/core/data/schema/render/render.yaml`）

1. **程序化地形图元（`MeshGeometry` 扩展）**：
   - 新增 `MeshGeometry::HeightField = 7`：使用与 `render.GrassField` 完全一致的确定性程序化高度函数 `terrain_height(x, z, amp, freq)` 生成 XZ 平面起伏地形网格（`geometry_size = {width, amplitude, depth}`，`geometry_segments = {seg_x, seg_z, frequency*100}` 或通过独立字段控制），保证草地根部与起伏地形严丝合缝。
2. **`render.MeshRenderer` 尾部追加**：
   - `max_draw_distance: float`（默认 `0.0F` = 不限；>0 启用距离剔除）
   - `occluder: bool`（默认 `false`；true = 参与 CPU 粗深度遮挡体光栅化）
   - `occlusion_culled: bool`（默认 `true`；允许被遮挡剔除）
   - `shadow_lod_bias: int32_t`（默认 `0`；与 `LodGroup` 配合时阴影 pass 降级数）
3. **`render.Camera3D` 尾部追加**：
   - `small_feature_cull_px: float`（默认 `0.0F` = 关闭，兼容老场景；>0 时屏幕投影直径小于该像素数的 draw 被剔除）
   - `occlusion_culling: bool`（默认 `true`；全局仍受 `MAQUE_CULL_OCCLUSION` 控制）
4. **`render.Light` 尾部追加（CSM 配置）**：
   - `shadow_cascades: int32_t`（默认 `1` = 兼容旧单级阴影；`2..4` 启用多级 CSM）
   - `shadow_resolution: int32_t`（默认 `1024`，夹到 `256..2048`）
   - `shadow_split_lambda: float`（默认 `0.65F`；0=均匀，1=对数，Practical Split Scheme）
   - `shadow_cascade_blend: float`（默认 `0.15F`；级联边界平滑混合区比例）
   - `shadow_normal_bias: float`（默认 `0.02F`；世界空间法线方向偏置系数）
   - `shadow_fade_distance: float`（默认 `0.15F`；最大阴影距离尾部平滑淡出比例）
5. **`render.LodGroup`（新增通用 LOD 组件）**：
   - `enum LodMode { Distance = 0, ScreenSize = 1 }`
   - `struct LodLevel`: `mesh_path`, `geometry`, `geometry_size`, `geometry_segments`, `max_distance`, `min_screen_height`
   - `struct LodGroup`: `enabled`, `mode`, `levels[]`, `cull_distance`, `cull_screen_height`, `hysteresis(0.05)`, `bias(0.0)`, `forced_lod(-1)`, `crossfade_width(0.0)`, `shadow_lod_bias(1)`, `active_lod(transient)`
6. **`render.Weather`（新增动态天气组件）**：
   - `enum WeatherPreset { Clear=0, Cloudy=1, Overcast=2, Rain=3, Storm=4, Snow=5, Foggy=6, Custom=7 }`
   - `enum PrecipitationType { None=0, Rain=1, Snow=2 }`
   - 字段：
     - `enabled`, `preset`, `priority`
     - `time_of_day(10.5)`, `time_speed(0.0)`, `sun_azimuth(35.0)`, `auto_sun_light(true)`, `procedural_sky(true)`
     - `cloud_coverage(0.35)`, `cloud_density(1.0)`, `cloud_speed(0.8)`, `cloud_altitude(120.0)`
     - `wind_direction(1.0, 0.35)`, `wind_speed(2.8)`, `wind_gust_strength(0.65)`, `wind_gust_frequency(0.45)`, `wind_turbulence(0.5)`
     - `precipitation_type`, `precipitation_intensity(0.0)`, `precipitation_area(24.0)`, `precipitation_height(16.0)`
     - `lightning_enabled(false)`, `lightning_frequency(0.2)`
     - `wetness(0.0)`, `snow_coverage(0.0)`
     - `fog_height(0.0)`, `fog_height_falloff(0.0)`, `fog_inscatter(0.45)`
     - `transition_time(2.0)`
7. **`render.GrassField`（新增 GPU-Driven 3D 草地组件）**：
   - `enabled`, `area_size(40,40)`, `chunk_size(8.0)`, `density(36.0)`, `max_blades(65536)`
   - `blade_width(0.075)`, `blade_height(0.55)`, `blade_height_var(0.35)`, `blade_curvature(0.38)`
   - `base_color`, `tip_color`, `dry_color`, `subsurface_color`, `subsurface_strength(0.45)`
   - `lod0_distance(16.0)`, `lod1_distance(36.0)`, `max_distance(78.0)`
   - `wind_strength(1.0)`, `cast_shadow(true)`, `receive_shadow(true)`
   - `terrain_amplitude(0.0)`, `terrain_frequency(0.08)`, `seed(1337)`, `culling_mask(0xFFFFFFFF)`

### 2.2 渲染插件 ABI（`modules/core/data/schema/render/renderer.yaml`，append-only）

绝不修改任何旧 record 的既有字段与偏移，仅新增独立 record 并在 `mq_renderer_frame3d` 与 `mq_renderer_v4` 表尾追加：

- `mq_renderer_csm`：方向光 CSM 参数（`cascade_count`, `resolution`, `split_lambda`, `max_distance`, `cascade_blend`, `normal_bias`, `fade_ratio`, `bias`, `debug_vis`）
- `mq_renderer_draw3d_ext`：与 `draws[]` 等长的可选扩展数组（`max_distance`, `lod_fade`, `shadow_mesh`, `cull_flags` [bit0=occluder, bit1=occlusion_culled]）
- `mq_renderer_weather`：每帧天气与大气状态（`enabled`, `time`, `time_of_day`, `sun_dir[3]`, `sun_elevation`, `cloud_coverage/density/speed/altitude`, `wind_dir[2]`, `wind_speed/gust/turbulence`, `wetness`, `snow_coverage`, `lightning_flash`, `fog_height`, `fog_height_falloff`, `fog_inscatter`, `procedural_sky`, `sky_tint[3]`）
- `mq_renderer_grass_interactor`：草地交互球体 `{ pos_radius[4] }`（最多 8 个）
- `mq_renderer_grass_field`：GPU-Driven 草地描述（中心、区域、区块、密度、叶片尺寸/颜色/SSS、LOD 距离、地形高度参数、阴影开关、交互球数组、seed、layer_mask）
- `mq_renderer_cull_stats`：3D 剔除与渲染统计快照（`struct_size`, `total_draws`, `rendered_draws`, `layer_culled`, `distance_culled`, `frustum_culled`, `small_culled`, `occlusion_culled`, `shadow_draws`, `shadow_culled`, `csm_cascades`, `hiz_active`, `grass_chunks_total`, `grass_chunks_visible`, `grass_blades_total`）
- `mq_renderer_frame3d` 表尾追加：
  - `csm: mq_renderer_csm`
  - `draw_exts: const mq_renderer_draw3d_ext*` / `draw_ext_count: uint32_t`
  - `small_feature_cull_px: float` / `occlusion_culling: int32_t`
  - `weather: mq_renderer_weather`
  - `grass_fields: const mq_renderer_grass_field*` / `grass_field_count: uint32_t`
- `mq_renderer_v4` 表尾追加：
  - `last_3d_stats(self, mq_renderer_cull_stats* out) -> int32_t`

### 2.3 脚本 API（`modules/core/data/schema/runtime/host.yaml`）

- 天气控制：`weather_set_preset`, `weather_set_time`, `weather_get_time`, `weather_set_wind`, `weather_set_rain`, `weather_set_snow`, `weather_trigger_lightning`, `weather_get_wetness`, `weather_get_snow`
- 草地交互：`grass_set_interactor(slot, x, y, z, radius)`, `grass_clear_interactors()`, `terrain_height_at(x, z, amplitude, frequency)`
- 渲染/剔除/LOD 查询：`render3d_stat(kind)`（读取 `total/rendered/frustum/distance/small/occlusion/shadow_culled/csm_cascades/grass_chunks_vis/grass_blades_total` 等实时统计）、`lod_get_active(entity_id)`、`lod_set_force(entity_id, level)`

---

## 3. 内建 Shader 模块规划

1. **`assets/builtin/shaders/pbr/`**（扩展既有模块）：
   - `00_types.wgsl`：Camera uniform 扩展 CSM 4 级矩阵/分割/偏置 + 天气参数（风/湿润/积雪/高度雾/太阳散射/程序化天空）；`shadow_map` 升级为 `texture_depth_2d_array`。
   - `10_utils.wgsl`：4 级 CSM 采样（Practical Split 级联选择 + 法线偏置 + 3×3 PCF + 级联边界平滑混合 + 尾部淡出 + `MAQUE_CSM_DEBUG` 着色）；高度指数雾 + 太阳 Mie 散射；4×4 Bayer Dither LOD Crossfade。
   - `15_sky.wgsl`：新增物理感程序化天气天空（Rayleigh/Mie 散射 + 太阳圆盘 + 夜间星空 + 多层 FBM 动态流动云层 + 闪电内部照亮 + 高度地平线雾融合）。
   - `20_surface.wgsl` / `30_lighting.wgsl`：表面湿润响应（压暗 albedo + 降低 roughness + 增强反射）与朝上表面积雪覆盖（`N.y` 掩码 + 雪色/粗糙度混合）；LOD Dither 剔除。
   - `40_vertex.wgsl`：阴影顶点入口支持当前渲染级联索引（由 `shadow_cam` uniform 写入对应级联 `light_vp`）。
2. **`assets/builtin/shaders/hiz/`**（新增）：
   - `00_hiz.wgsl`：`cs_hiz_from_depth`（单采样 `Depth32Float` → Mip0）、`cs_hiz_from_depth_msaa`（4x MSAA 深度 → Mip0 4-sample MAX）、`cs_hiz_downsample`（2×2 MAX Reduction 生成完整金字塔）。
3. **`assets/builtin/shaders/grass/`**（新增）：
   - `00_types.wgsl`：草地 uniform、Chunk 描述、实例结构（32B：`pos_h: vec4f`, `dir_bend_seed_lod: vec4f`）、`DrawIndexedIndirect` 结构、CSM/天气共享 uniform。
   - `10_cull.wgsl`：`cs_grass_cull` — GPU 确定性生成草叶世界坐标 + 地形高度函数 + 距离剔除 + 距离密度衰减 + 视锥 6 平面剔除 + Temporal Hi-Z 遮挡剔除 + LOD0/1/2 分桶 + `atomicAdd` 写 Indirect Draw 计数。
   - `20_render.wgsl`：`vs_grass` / `vs_grass_shadow` / `fs_grass` — 贝塞尔草叶弯曲、行进风浪 + 阵风 + 单叶高频颤动、8 交互球体压弯、弯曲草叶法线、底部 AO、逆光次表面散射、4 级 CSM 阴影接收、雨天湿润反光、雪天草尖覆雪、高度散射雾与场景 Tonemap + sRGB。
4. **`assets/builtin/shaders/particles/`**（扩展）：
   - `misc.z`（速度拉伸参数）支持将雨滴沿下落+风向速度矢量拉伸为细长雨丝（Rain Streak），雪花柔和旋转。

---

## 4. 诊断开关与兼容性

- `MAQUE_SHADOW=0|1`（已有）
- `MAQUE_SHADOW_CASCADES=1..4`（覆盖 CSM 级联数）
- `MAQUE_SHADOW_RES=256..2048`（覆盖阴影分辨率）
- `MAQUE_CSM_DEBUG=1`（级联色彩可视化）
- `MAQUE_CULL=0|1`（已有总开关）
- `MAQUE_CULL_FRUSTUM=0|1`、`MAQUE_CULL_DISTANCE=0|1`、`MAQUE_CULL_SMALL=0|1`、`MAQUE_CULL_OCCLUSION=0|1`、`MAQUE_CULL_SHADOW=0|1`、`MAQUE_CULL_HIZ=0|1`
- `MAQUE_SMALL_CULL_PX=<float>`（全局覆盖小物体剔除像素阈值）
- `MAQUE_CULL_INFO=1`（兼容原有 `gfx: culled draws N/M` 行 + 输出各层细分统计）
- `MAQUE_LOD_BIAS=<float>`、`MAQUE_LOD_FORCE=<-1|0..3>`、`MAQUE_LOD_INFO=1`
- `MAQUE_GRASS=0|1`、`MAQUE_WEATHER=0|1`

---

## 5. 测试与验收计划

1. **单元测试**：
   - `modules/render/gfx/tests/csm_culling_test.cpp`：CSM 分割点单调性、包围球旋转不变性、Texel Snapping 稳定性、6 平面视锥/距离/小尺寸/CPU 软深度遮挡剔除精确与无误剔验证。
   - `modules/runtime/tests/lod_weather_test.cpp`：LOD Distance/ScreenSize 选择、迟滞防抖（Hysteresis）、交叉淡入权重、天气预设平滑过渡、太阳高度角/色温计算、地形高度函数确定性。
2. **端到端与视觉验证**：
   - 新增综合交互演示场景 `scenes/nature/meadow.scn` + `scenes/nature/meadow.js`：
     - 起伏草坡地形（`MeshGeometry::HeightField`）+ 5 万+ 株 GPU 3D 草地 + 滚球/移动角色实时压草交互
     - 4 级 CSM 阴影（石柱/建筑/树木/草地投射与接收阴影）
     - 多级 `render.LodGroup`（近高模/中中模/远低模 + 距离剔除 + 遮挡墙后隐藏物体验证 CPU/GPU 遮挡剔除）
     - 动态天气循环（晴天 → 黄昏 → 雷雨湿润 → 雪天积雪），键盘按键 `1~5` 切换预设、`T` 调昼夜、`C` 切换 CSM 调试视图，HUD 实时显示剔除明细与 LOD/草地统计！
   - 截图 A/B 验证（并逐张调用 `read_image` 肉眼审查）：
     1. 晴天上午 3D 草海 + 4 级 CSM 阴影 + 起伏地形 + 交互压草；
     2. CSM 调试视图（清晰看到 4 级红/绿/蓝/黄级联分割）；
     3. 黄昏逆光草地（金色次表面散射 + 高度散射雾 + 橙红 Rayleigh 天空）；
     4. 雷暴雨天气（厚云 + 拉伸雨丝 + 强风草浪 + 地面湿润高光）；
     5. 雪天场景（飘雪 + 地面/建筑/草尖积雪覆盖）；
     6. 遮挡与剔除 A/B（验证遮挡墙后的物体与草地被准确剔除，开关前后画面一致、draw 显著下降）；
     7. 老场景回归验证（`scenes/pbr/shadows.scn`、`scenes/pbr/materials.scn`、`cull_e2e` 零回归）。
