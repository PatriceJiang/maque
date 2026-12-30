/* 3D 提取（组件 → mq_renderer_frame3d；**只读**，不回写模拟，ADR-0005）
 *
 * 从 runtime.cpp 拆出（plans/25 第 1 阶段 S6，纯搬运）：实现与顺序不变。 */
#include "../runtime_engine.h"
#include "mesh_upload.h"

namespace maque::rt {

void Engine::extract_3d(int32_t tw, int32_t th,
                        std::vector<mq_renderer_view3d>& out_views,
                        std::vector<mq_renderer_light>& out_lights,
                        std::vector<mq_renderer_pbr_material>& out_mats,
                        std::vector<mq_renderer_draw3d>& out_draws,
                        std::vector<mq_renderer_draw3d_ext>& out_draw_exts,
                        std::vector<mq_renderer_skin>& out_skins,
                        std::vector<float>& out_morph_weights,
                        std::vector<mq_renderer_particle>& out_particles,
                        std::vector<mq_renderer_particle_system>& out_systems,
                        std::vector<mq_renderer_grass_field>& out_grass,
                        mq_renderer_csm& out_csm,
                        float* out_small_cull_px,
                        int32_t* out_occ_cull,
                        int camera_entity, bool allow_orbit) {
    out_views.clear(); out_lights.clear(); out_mats.clear(); out_draws.clear();
    out_draw_exts.clear(); out_skins.clear(); out_morph_weights.clear();
    out_particles.clear(); out_systems.clear(); out_grass.clear();
    out_csm = mq_renderer_csm{};
    if (out_small_cull_px) *out_small_cull_px = 0.0F;
    if (out_occ_cull) *out_occ_cull = 0;
    /* 批量上传材质（docs/41 §2.3）的帧内共享表：key = (GPU mesh id, 本地上传材质下标) → out_mats 下标。
     * 同一本地材质被多个 submesh / 多个节点引用时复用同一条 out_mats，不重复 push。 */
    std::map<std::pair<int32_t, int32_t>, int32_t> batch_mat_slots;
    skin_palettes.clear();                       /* 上一帧调色板已随上一帧渲染用完 */
    /* plans/28 §3.2：morph 权重按 **draw 下标** 连续 8 float；与 out_draws 严格同长，
     * 渲染器只在 morph_weight_count == draw_count 时启用 GPU morph。 */
    auto push_draw = [&](const mq_renderer_draw3d& dr, const float* weights8,
                         const mq_renderer_draw3d_ext* ext = nullptr) {
        out_draws.push_back(dr);
        mq_renderer_draw3d_ext ex{};
        ex.shadow_mesh = -1;
        ex.cull_flags = 2;  /* 默认允许遮挡剔除、非遮挡体、允许投阴影 */
        if (ext) ex = *ext;
        out_draw_exts.push_back(ex);
        const size_t base = out_morph_weights.size();
        out_morph_weights.resize(base + 8, 0.0F);
        if (weights8) std::memcpy(out_morph_weights.data() + base, weights8, 8 * sizeof(float));
    };
    if (!gltf_env_read) read_gltf_env();
    if (!scene || tw <= 0 || th <= 0) return;
    /* plans/22 §6.3：每帧先由节点树 + 片段派生姿态算世界矩阵（extract 只读派生数据）。
     * 纯 shader-pass 场景（has_3d=false）没有 3D 组件，不必付这次遍历。 */
    if (has_3d) scene->update_world3d(*this);
    /* 实体 id 排序：unordered_map 迭代顺序不可依赖（确定性） */
    std::vector<int> ids;
    scene->collect_preorder(ids);
    /* 上传网格 / LOD 低模的 GPU 句柄反向索引：LodGroup 选中 runtime:// 后也能拿回 UploadedMesh
     * （submesh 材质、蒙皮布局、morph 元数据）。extract 只读，映射在帧内稳定。 */
    std::unordered_map<int32_t, const UploadedMesh*> uploaded_by_mesh;
    uploaded_by_mesh.reserve(uploaded_meshes.size());
    for (const auto& [h, um] : uploaded_meshes)
        if (um.mesh >= 0) uploaded_by_mesh[um.mesh] = &um;
    auto mesh_path_for_gfx = [&](int32_t gfx) -> std::string {
        auto uit = uploaded_by_mesh.find(gfx);
        if (uit != uploaded_by_mesh.end() && uit->second->handle > 0)
            return std::string(kRuntimeMeshPrefix) + std::to_string(uit->second->handle);
        for (const auto& [p, id] : mesh_cache)
            if (id == gfx) return p;
        return std::string();
    };

    /* 材质：M3 从**同节点的 asset.PbrMaterial 组件**读取（M4 换成共享 .material.json 资产）；
     * 无材质组件的节点用默认灰（金属度 0 / 粗糙度 0.6）。 */
    math::Transform3D cam_trs{};
    cam_trs.position = math::Vec3{ 0.0F, 1.6F, 5.0F };
    cam_trs.scale = math::Vec3{ 1.0F, 1.0F, 1.0F };
    float cam_wm[16];                            /* 相机世界矩阵（plans/22：由 world_m 派生 view） */
    m4_identity(cam_wm);
    bool has_cam_wm = false;
    bool has_cam = false;
    bool gltf_lights_added = false;
    bool gltf_light_logged = false;
    /* 场景里已有 render.Light 时，runtime glTF 模型自带的 KHR_lights_punctual 不再追加：
     * 场景灯光是显式覆盖（迁移后的 .scn 已把手调强度/相机/环境固化；否则 bin 场景会
     * 「场景灯 + 模型灯」叠加，PlaysetLightTest 这类物理强度模型直接过曝）。 */
    bool scene_has_lights = false;
    for (int idx : ids) {
        if (comp_by_name(*this, idx, "render.Light", nullptr)) { scene_has_lights = true; break; }
    }
    float cam_priority = -1.0e9F;
    float fov_y = 60.0F, ortho_height = 2.0F, near_z = 0.1F, far_z = 100.0F, exposure = 1.0F;
    float cam_small_cull_px = 0.0F;
    bool cam_occ_cull = true;
    int32_t projection = 0;
    int32_t clear_mode = 1;
    int32_t camera_mask = -1;
    math::Rect camera_viewport{ 0.0F, 0.0F, 1.0F, 1.0F };
    math::Color clear{ 0.06F, 0.06F, 0.09F, 1.0F };
    bool csm_captured = false;
    /* plans/39：预扫描确定本帧主相机位置与 FOV（含 OrbitControls），使 LodGroup 与实体声明顺序无关。 */
    float lod_cam_eye[3] = { cam_trs.position.x, cam_trs.position.y, cam_trs.position.z };
    float lod_cam_fov = fov_y;
    {
        float best_p = -1.0e9F;
        bool found_c = false;
        bool orb_ok = allow_orbit;
        math::Transform3D pre_trs = cam_trs;
        for (int idx : ids) {
            auto it = scene->nodes.find(idx);
            if (it == scene->nodes.end()) continue;
            const mq_type_desc* dcam = nullptr;
            auto* cb = comp_by_name(*this, idx, "render.Camera3D", &dcam);
            const bool rt_c = comp_by_name(*this, idx, "render.RenderTexture", nullptr) != nullptr;
            if (auto* cam = (cb && dcam) ? as_component<render::Camera3D>(dcam, cb->data()) : nullptr;
                cam && (camera_entity < 0 || idx == camera_entity) && !(camera_entity < 0 && rt_c)) {
                if (cam->active && node_active_effective(*this, idx) && (!found_c || cam->priority > best_p)) {
                    found_c = true; best_p = cam->priority;
                    lod_cam_eye[0] = it->second.world_m[12];
                    lod_cam_eye[1] = it->second.world_m[13];
                    lod_cam_eye[2] = it->second.world_m[14];
                    lod_cam_fov = cam->fov_y;
                    orb_ok = allow_orbit && cam->orbit_controls;
                    const mq_type_desc* dt0 = nullptr;
                    if (auto* tb0 = comp_by_name(*this, idx, "scene.Transform3D", &dt0))
                        if (auto* t30 = as_component<scene::Transform3D>(dt0, tb0->data())) pre_trs = t30->local;
                }
            }
        }
        if (orb_ok && !cfg.orbit.empty()) {
            float oy = 0.0F, op = 0.3F, od = 1.0F;
            if (std::sscanf(cfg.orbit.c_str(), "%f,%f,%f", &oy, &op, &od) >= 1) {
                const float d = od > 0.0F ? od : 1.0F;
                lod_cam_eye[0] = std::sin(oy) * std::cos(op) * d;
                lod_cam_eye[1] = std::sin(op) * d;
                lod_cam_eye[2] = std::cos(oy) * std::cos(op) * d;
            }
        } else if (orb_ok && orbit_enabled && orbit_inited) {
            const float cp = std::cos(orbit_pitch), sp = std::sin(orbit_pitch);
            const float sy = std::sin(orbit_yaw), cy = std::cos(orbit_yaw);
            lod_cam_eye[0] = orbit_target[0] + sy * cp * orbit_dist;
            lod_cam_eye[1] = orbit_target[1] + sp * orbit_dist;
            lod_cam_eye[2] = orbit_target[2] + cy * cp * orbit_dist;
        }
        (void)pre_trs;
    }

    for (int idx : ids) {
        auto it = scene->nodes.find(idx);
        if (it == scene->nodes.end()) continue;
        const float* wm = it->second.world_m;    /* update_world3d 的派生结果（列主序） */
        const mq_type_desc* dt = nullptr;
        const mq_type_desc* dcam = nullptr;
        const mq_type_desc* dmesh = nullptr;
        const mq_type_desc* dlight = nullptr;
        auto* tb = comp_by_name(*this, idx, "scene.Transform3D", &dt);
        math::Transform3D trs{};
        trs.scale = math::Vec3{ 1.0F, 1.0F, 1.0F };
        if (auto* t3 = tb ? as_component<scene::Transform3D>(dt, tb->data()) : nullptr)
            trs = t3->local;
        auto* cb = comp_by_name(*this, idx, "render.Camera3D", &dcam);
        const bool rt_camera = comp_by_name(*this, idx, "render.RenderTexture", nullptr) != nullptr;
        if (auto* cam = (cb && dcam) ? as_component<render::Camera3D>(dcam, cb->data()) : nullptr;
            cam && (camera_entity < 0 || idx == camera_entity) &&
            !(camera_entity < 0 && rt_camera)) {
            if (cam->active && node_active_effective(*this, idx) &&
                (!has_cam || cam->priority > cam_priority)) {
                has_cam = true;
                cam_priority = cam->priority;
                cam_trs = trs;
                std::memcpy(cam_wm, wm, sizeof cam_wm);   /* 相机用世界矩阵（平级场景 == 旧 trs） */
                has_cam_wm = true;
                projection = (int32_t)cam->projection;
                fov_y = cam->fov_y;
                ortho_height = cam->ortho_height;
                near_z = cam->near;
                far_z = cam->far;
                exposure = cam->exposure;
                clear_mode = (int32_t)cam->clear_mode;
                camera_mask = (int32_t)cam->culling_mask;
                camera_viewport = cam->viewport;
                clear = cam->clear_color;
                /* plans/36：主相机可关闭内建 Orbit（跟车相机）；同时缓存给输入分发用。 */
                allow_orbit = allow_orbit && cam->orbit_controls;
                orbit_controls = cam->orbit_controls;
                cam_small_cull_px = cam->small_feature_cull_px;
                cam_occ_cull = cam->occlusion_culling;
            }
        }
        /* 非活跃 3D 节点（含父链隐藏）不再提交灯光或网格（与 Camera3D / 粒子 / 2D 语义一致）。 */
        if (!node_active_effective(*this, idx)) continue;
        auto* lb = comp_by_name(*this, idx, "render.Light", &dlight);
        if (auto* light = (lb && dlight) ? as_component<render::Light>(dlight, lb->data()) : nullptr) {
            /* M5b：Directional / Point / Spot 全类型（后两种用节点世界位置；方向 = 节点 -Z 轴） */
            mq_renderer_light L{};
            L.type = (int)light->type;
            L.color[0] = light->color.r; L.color[1] = light->color.g; L.color[2] = light->color.b;
            L.intensity = light->intensity;
            L.range = light->range;
            L.flags = (light->shadow_mode != render::ShadowMode::Off) ? 1 : 0;   // bit0 cast_shadow
            constexpr float kDeg = 3.14159265F / 180.0F;
            L.inner_cos = std::cos(light->inner_angle * kDeg);
            L.outer_cos = std::cos(light->outer_angle * kDeg);
            /* plans/22 §6.3：位置/朝向取节点世界矩阵（平级场景与旧 trs 逐字节一致） */
            float az[3];
            m4_axis(wm, 2, az);
            L.pos[0] = wm[12]; L.pos[1] = wm[13]; L.pos[2] = wm[14];
            L.dir[0] = -az[0]; L.dir[1] = -az[1]; L.dir[2] = -az[2];
            /* plans/39：首盏阴影方向光的 CSM 配置写入 out_csm */
            if (!csm_captured && light->type == render::LightType::Directional) {
                csm_captured = true;
                out_csm.cascade_count = std::clamp(light->shadow_cascades, 1, 4);
                out_csm.resolution = std::clamp(light->shadow_resolution, 256, 2048);
                out_csm.split_lambda = light->shadow_split_lambda;
                out_csm.max_distance = light->shadow_distance;
                out_csm.cascade_blend = light->shadow_cascade_blend;
                out_csm.normal_bias = light->shadow_normal_bias;
                out_csm.fade_ratio = light->shadow_fade_distance;
                out_csm.bias = 0.0F;   /* 自动按级联纹素派生，必要时可由组件调整 */
                /* 天气系统开启 auto_sun_light 时，同步太阳方向、色温与强度到主方向光 */
                if (weather_rt.active && weather_rt.auto_sun_light) {
                    L.dir[0] = weather_rt.light_dir[0];
                    L.dir[1] = weather_rt.light_dir[1];
                    L.dir[2] = weather_rt.light_dir[2];
                    L.color[0] = weather_rt.sun_color[0];
                    L.color[1] = weather_rt.sun_color[1];
                    L.color[2] = weather_rt.sun_color[2];
                    L.intensity = weather_rt.sun_intensity;
                }
            }
            out_lights.push_back(L);
        }
        /* plans/39：GPU-Driven 3D 草地场提取（render.GrassField） */
        if (cfg.grass_enabled) {
            const mq_type_desc* dgrass = nullptr;
            auto* gb = comp_by_name(*this, idx, "render.GrassField", &dgrass);
            if (const auto* gf = (gb && dgrass) ? as_component<render::GrassField>(dgrass, gb->data()) : nullptr;
                gf && gf->enabled) {
                mq_renderer_grass_field rg{};
                rg.center[0] = wm[12]; rg.center[1] = wm[13]; rg.center[2] = wm[14];
                rg.area_x = gf->area_size.x; rg.area_z = gf->area_size.y;
                rg.chunk_size = gf->chunk_size;
                rg.density = gf->density;
                rg.max_blades = gf->max_blades;
                rg.blade_width = gf->blade_width;
                rg.blade_height = gf->blade_height;
                rg.blade_height_var = gf->blade_height_var;
                rg.blade_curvature = gf->blade_curvature;
                rg.base_color[0] = gf->base_color.r; rg.base_color[1] = gf->base_color.g;
                rg.base_color[2] = gf->base_color.b; rg.base_color[3] = gf->base_color.a;
                rg.tip_color[0] = gf->tip_color.r; rg.tip_color[1] = gf->tip_color.g;
                rg.tip_color[2] = gf->tip_color.b; rg.tip_color[3] = gf->tip_color.a;
                rg.dry_color[0] = gf->dry_color.r; rg.dry_color[1] = gf->dry_color.g;
                rg.dry_color[2] = gf->dry_color.b; rg.dry_color[3] = gf->dry_color.a;
                rg.subsurface_color[0] = gf->subsurface_color.r;
                rg.subsurface_color[1] = gf->subsurface_color.g;
                rg.subsurface_color[2] = gf->subsurface_color.b;
                rg.subsurface_color[3] = gf->subsurface_color.a;
                rg.subsurface_strength = gf->subsurface_strength;
                rg.lod0_distance = gf->lod0_distance;
                rg.lod1_distance = gf->lod1_distance;
                rg.max_distance = gf->max_distance;
                rg.wind_strength = gf->wind_strength;
                rg.terrain_amplitude = gf->terrain_amplitude;
                rg.terrain_frequency = gf->terrain_frequency;
                rg.seed = gf->seed;
                rg.flags = (gf->cast_shadow ? 1 : 0) | (gf->receive_shadow ? 2 : 0);
                rg.layer = (int32_t)gf->culling_mask;
                uint32_t ic = 0;
                for (const auto& gi : grass_interactors) {
                    if (gi.pos_radius[3] > 0.01F && ic < 8u) {
                        rg.interactors[ic++] = gi;
                    }
                }
                rg.interactor_count = ic;
                out_grass.push_back(rg);
            }
        }
        auto* mb = comp_by_name(*this, idx, "render.MeshRenderer", &dmesh);
        const auto* mesh = (mb && dmesh) ? as_component<render::MeshRenderer>(dmesh, mb->data()) : nullptr;
        const std::string* gmp = mesh ? &mesh->mesh_path : nullptr;
        if (mesh && gmp && !gmp->empty() && gltf::is_gltf_path(*gmp)) {
            if (!mesh->visible) continue;
            GltfGpuModel* gm = load_gltf_model(*gmp);
            if (gm && !gm->failed) {
                gltf_state_ensure(idx, *gmp, *gm);
                GltfEntityState& gst = gltf_states[idx];
                /* plans/24 P6：KHR_materials_variants 选择（组件 variant 名称）。 */
                int selected_variant = -1;
                if (!gm->variants.empty()) {
                    const std::string* vn = &mesh->variant;
                    if (vn && !vn->empty()) {
                        for (size_t vi = 0; vi < gm->variants.size(); ++vi)
                            if (gm->variants[vi] == *vn) { selected_variant = (int)vi; break; }
                    }
                }
                /* plans/24 P5：KHR_lights_punctual → frame3d 灯光（按模型尺度归一化）。
                 * 场景已有 Light 组件时跳过（场景覆盖模型灯光，避免叠加过曝）。 */
                for (const GltfGpuModel::Light& gl : gm->lights) {
                    if (scene_has_lights) break;
                    if (gl.node < 0) continue;
                    const size_t nw = (size_t)gl.node * 16u;
                    if (nw + 16u > gst.node_world.size()) continue;
                    float lm[16];
                    m4_mul(wm, &gst.node_world[nw], lm);
                    mq_renderer_light L{};
                    L.type = gl.type;
                    L.pos[0] = lm[12]; L.pos[1] = lm[13]; L.pos[2] = lm[14];
                    float laz[3];
                    m4_axis(lm, 2, laz);
                    L.dir[0] = -laz[0]; L.dir[1] = -laz[1]; L.dir[2] = -laz[2];
                    for (int k = 0; k < 3; ++k) L.color[k] = gl.color[k];
                    if (gl.type == 0) {
                        L.intensity = std::clamp(2.6F * gl.intensity, 0.0F, 20.0F);
                    } else {
                        const float dref = std::max(0.5F * gm->radius, 1e-3F);
                        L.intensity = std::clamp(2.6F * (dref * dref + 1.0F) * gl.intensity,
                                                 0.0F, 2000.0F);
                    }
                    L.range = gl.type == 0 ? 0.0F : gl.range;
                    L.flags = 1;   // glTF 灯光沿用历史行为：方向光默认投阴影
                    L.inner_cos = gl.inner_cos;
                    L.outer_cos = gl.outer_cos;
                    out_lights.push_back(L);
                    gltf_lights_added = true;
                    if (render3d_info && !gltf_light_logged) {
                        gltf_light_logged = true;
                        std::print("runtime: gltf light on entity={} node={} type={} intensity={:.3f}\n",
                                   idx, gl.node, gl.type, (double)L.intensity);
                    }
                }
                if (!has_cam && !has_cam_wm && !gm->cameras.empty()) {
                    for (const auto& gc : gm->cameras) {
                        if (!gc.perspective || gc.node < 0) continue;
                        const size_t nw = (size_t)gc.node * 16u;
                        if (nw + 16u > gst.node_world.size()) continue;
                        m4_mul(wm, &gst.node_world[nw], cam_wm);
                        has_cam_wm = true;
                        fov_y = gc.yfov * 57.2957795F;
                        near_z = std::max(gc.znear, 1e-4F);
                        far_z = std::max(gc.zfar, near_z + 1.0F);
                        if (render3d_info)
                            std::print("runtime: gltf camera entity={} node={} fov={:.2f} near={:.3f} far={:.3f}\n",
                                       idx, gc.node, (double)fov_y, (double)near_z, (double)far_z);
                        break;
                    }
                }
                for (size_t pi = 0; pi < gm->prims.size(); ++pi) {
                    const GltfGpuModel::Prim& gp = gm->prims[pi];
                    int mat_index = gp.material;
                    if (selected_variant >= 0 &&
                        (size_t)selected_variant < gp.variant_materials.size() &&
                        gp.variant_materials[(size_t)selected_variant] >= 0)
                        mat_index = gp.variant_materials[(size_t)selected_variant];
                    if (gp.mesh < 0 || mat_index < 0 || (size_t)mat_index >= gm->mats.size())
                        continue;
                    mq_renderer_draw3d dr{};
                    dr.mesh = gp.mesh;
                    dr.material = (int32_t)out_mats.size();
                    const auto& src_mats = (!gst.mats.empty() && (size_t)mat_index < gst.mats.size())
                                               ? gst.mats : gm->mats;
                    out_mats.push_back(src_mats[(size_t)mat_index]);
                    dr.skin = -1;
                    int skin_index = -1;
                    const bool skinned = gp.skin >= 0 && (size_t)gp.skin < gst.palettes.size() &&
                                         !gst.palettes[(size_t)gp.skin].empty();
                    if (skinned) {
                        const auto& pal = gst.palettes[(size_t)gp.skin];
                        skin_palettes.push_back(pal);
                        mq_renderer_skin rs{};
                        rs.palette = skin_palettes.back().data();
                        rs.joint_count = (uint32_t)(pal.size() / 16);
                        out_skins.push_back(rs);
                        skin_index = (int32_t)out_skins.size() - 1;
                        std::memcpy(dr.model, wm, sizeof dr.model);
                    } else if (gp.node >= 0 && (size_t)gp.node * 16u + 16u <= gst.node_world.size()) {
                        m4_mul(wm, &gst.node_world[(size_t)gp.node * 16u], dr.model);
                    } else {
                        std::memcpy(dr.model, wm, sizeof dr.model);
                    }
                    dr.skin = skin_index;
                    dr.flags |= 0x40000000;            /* draw.layer 是有效 culling mask（旧调用方无此位） */
                    if (mesh->frustum_culled) dr.flags |= 0x20000000;   /* gfx 主 pass 视锥剔除 */
                    dr.layer = -1;
                    if (const auto* m = as_component<render::MeshRenderer>(dmesh, mb->data()))
                        dr.layer = (int32_t)m->culling_mask;
                    dr.sort_key = (uint64_t)idx;
                    mq_renderer_draw3d_ext gext{};
                    gext.max_distance = mesh->max_draw_distance;
                    gext.shadow_mesh = -1;
                    gext.cull_flags = (mesh->occluder ? 1 : 0) |
                                      (mesh->occlusion_culled ? 2 : 0) |
                                      (mesh->cast_shadow == render::ShadowCastMode::Off ? 4 : 0);
                    /* GPU morph 权重（plans/28 §3.6）：动画覆盖 > 默认权重，按 draw 传递 →
                     * 同一 glTF 多实例各自 time 时两处形变不同（修 G2 的"首实体驱动"）。 */
                    float w8[8] = {};
                    if (morph_gpu && morph_enabled && gp.gpu_morph) {
                        const auto& sw = gst.morph_weights[pi];
                        const std::vector<float>& src =
                            sw.size() == gp.morph_targets.size() ? sw : gp.default_weights;
                        for (size_t k = 0; k < src.size() && k < 8; ++k) w8[k] = src[k];
                    }
                    push_draw(dr, w8, &gext);
                }
            }
            continue;
        }
        if (mb && dmesh && cube_mesh >= 0) {
            if (mesh && !mesh->visible) continue;
            /* M3 材质：同节点的 asset.PbrMaterial 组件（M4 起由共享 .material.json 资产引用） */
            mq_renderer_pbr_material mat{};
            for (int ti = 0; ti < 5; ++ti) mat.textures[ti] = -1;   /* -1 = 未给贴图 → 渲染器用 1×1 白 */
            for (int ti = 0; ti < 3; ++ti) mat.textures2[ti] = -1;  /* matcap / gradient / clearcoat-normal */
            for (int ti = 0; ti < 7; ++ti) mat.textures3[ti] = -1;  /* KHR 扩展 7 槽（clearcoat/sheen/iridescence/anisotropy） */
            for (int ti = 0; ti < 2; ++ti) mat.textures4[ti] = -1;  /* KHR_materials_specular 2 槽（factor/color） */
            mat.textures5[0] = -1;                                  /* KHR_materials_transmission 贴图槽（R=透射率掩码） */
            for (int ti = 0; ti < 2; ++ti) mat.textures6[ti] = -1;  /* diffuse transmission（A 乘子 / RGB sRGB 色） */
            mat.textures7[0] = -1;                                  /* KHR_materials_volume thicknessTexture.G */
            for (int ti = 0; ti < 2; ++ti) {
                mat.uv_scale[ti] = 1.0F; mat.uv_offset[ti] = 0.0F;       /* KHR_texture_transform 缺省 */
                mat.normal_uv_scale[ti] = 1.0F; mat.normal_uv_offset[ti] = 0.0F;
            }
            mat.shading_model = 0;                                  /* Standard（与旧 PbrMaterial 语义一致） */
            mat.side = 2;                                           /* Double：兼容旧 cullMode=None */
            mat.opacity = 1.0F;
            mat.emissive_intensity = 1.0F;
            mat.env_intensity = 1.0F;
            mat.normal_scale_y = 1.0F;
            mat.shininess = 30.0F;
            mat.specular_intensity = 1.0F;
            mat.ior = 1.5F;
            mat.specular[0] = mat.specular[1] = mat.specular[2] = 1.0F;
            mat.sheen_roughness = 0.5F;
            mat.iridescence_ior = 1.3F;
            mat.iridescence_thickness_min = 100.0F;
            mat.iridescence_thickness_max = 400.0F;
            mat.clearcoat_normal_scale = 1.0F;
            mat.toon_steps = 3;
            mat.depth_packing = 0;
            mat.base_color[0] = mat.base_color[1] = mat.base_color[2] = mat.base_color[3] = 1.0F;
            mat.metallic = 0.0F;
            mat.roughness = 0.6F;
            mat.normal_scale = 1.0F;
            mat.occlusion_strength = 1.0F;
            const mq_type_desc* dmat = nullptr;
            auto* matb = comp_by_name(*this, idx, "asset.PbrMaterial", &dmat);
            if (const auto* pm = (matb && dmat)
                    ? as_component<asset::PbrMaterial>(dmat, matb->data()) : nullptr) {
                mat.base_color[0] = pm->base_color.r; mat.base_color[1] = pm->base_color.g;
                mat.base_color[2] = pm->base_color.b; mat.base_color[3] = pm->base_color.a;
                mat.emissive[0] = pm->emissive.x; mat.emissive[1] = pm->emissive.y;
                mat.emissive[2] = pm->emissive.z;
                mat.metallic = pm->metallic;
                mat.roughness = pm->roughness;
                mat.normal_scale = pm->normal_scale;
                mat.occlusion_strength = pm->occlusion_strength;
                mat.alpha_cutoff = pm->alpha_cutoff;
                mat.alpha_mode = (int32_t)pm->alpha_mode;
    /* transmission/diffuse 近似把 MASK 改成 BLEND 时保留 alpha 镂空（shader 用 flags2 bit19） */
    if (pm->alpha_mask_in_blend) mat.flags2 |= 0x80000;

                mat.flags = pm->double_sided ? 1 : 0;
                mat.clearcoat = pm->clearcoat;
                mat.clearcoat_roughness = pm->clearcoat_roughness;
                /* plans/19：多着色模型参数（缺省 = Standard 观感，旧场景零变化） */
                mat.shading_model = (int32_t)pm->shading_model;
                mat.side = (int32_t)pm->side;
                mat.opacity = pm->opacity;
                mat.emissive_intensity = pm->emissive_intensity;
                mat.env_intensity = pm->env_intensity;
                mat.normal_scale_y = pm->normal_scale_y;
                mat.specular[0] = pm->specular.x; mat.specular[1] = pm->specular.y;
                mat.specular[2] = pm->specular.z;
                mat.shininess = pm->shininess;
                mat.specular_intensity = pm->specular_intensity;
                mat.ior = pm->ior;
                mat.sheen = pm->sheen;
                mat.sheen_roughness = pm->sheen_roughness;
                mat.sheen_color[0] = pm->sheen_color.x; mat.sheen_color[1] = pm->sheen_color.y;
                mat.sheen_color[2] = pm->sheen_color.z;
                mat.iridescence = pm->iridescence;
                mat.iridescence_ior = pm->iridescence_ior;
                mat.iridescence_thickness_min = pm->iridescence_thickness_min;
                mat.iridescence_thickness_max = pm->iridescence_thickness_max;
                mat.anisotropy = pm->anisotropy;
                mat.anisotropy_rotation = pm->anisotropy_rotation;
                /* KHR_materials_transmission 近似参数：shader 用 Fresnel 视角 alpha、gfx 画两遍（背面→正面）。
                 * Draw 的 anisotropy_rotation 槽 shader 未使用，复用它传 transmission factor（避免扩 uniform）。
                 * ⚠️ 必须写在上面读取材质自身 anisotropy_rotation **之后**：否则会被无条件覆盖为 0，
                 *    shader 收到的 Fresnel 权重恒 0（玻璃退化为均匀半透"幽灵"，CompareDispersion 即此坑）。 */
                const float transmission_factor = pm->transmission_factor;
                if (transmission_factor > 0.001F) {
                    mat.anisotropy_rotation = transmission_factor;
                    mat.flags2 |= 0x100000;             /* bit20 = transmission approx */
                }
                /* KHR_materials_volume / KHR_materials_dispersion：折射厚度与色散近似参数
                 * （gfx 打包进 Draw.clearcoat.z / Draw.alpha.w，材质 uniform 仍是 288B 不扩）。
                 * 缺省 0 = 无体积折射/色散（旧材质零行为变化）。 */
                mat.volume_thickness = pm->volume_thickness;
                mat.dispersion = pm->dispersion;
                /* KHR_materials_volume：thicknessFactor/thicknessTexture 给的是 **mesh 空间** 厚度，
                 * 规范要求随节点变换缩放；attenuationDistance 是**世界空间**。gfx/shader 把它当世界
                 * 空间厚度用（Beer-Lambert 路径长 + 折射偏移），这里先乘节点世界缩放（非均匀用几何均值
                 * 近似路径长）。漏乘时小尺度资产（USDShaderBall 节点 scale=0.01）光学厚度 ×100 → 发黑。 */
                if (mat.volume_thickness > 0.0F) {
                    const float vscale = std::cbrt(std::abs(trs.scale.x * trs.scale.y * trs.scale.z));
                    if (vscale > 1.0e-6F) mat.volume_thickness *= vscale;
                }
                /* KHR_materials_diffuse_transmission：**不透明**薄壁透光（不再 alpha BLEND，
                 * 否则陶瓷/叶片会变幽灵玻璃）。factor → shader 背光透射项；flags2 bit24 标记。 */
                const float diffuse_transmission_factor = pm->diffuse_transmission_factor;
                if (diffuse_transmission_factor > 0.001F) {
                    mat.diffuse_transmission_factor = diffuse_transmission_factor;
                    mat.diffuse_transmission_color[0] = pm->diffuse_transmission_color.x;
                    mat.diffuse_transmission_color[1] = pm->diffuse_transmission_color.y;
                    mat.diffuse_transmission_color[2] = pm->diffuse_transmission_color.z;
                    mat.flags2 |= 0x1000000;            /* bit24 = diffuse transmission approx */
                }
                /* KHR_materials_volume（第 24 轮）：Beer-Lambert 吸收（attenuationColor/Distance）+
                 * thicknessTexture.G（厚度乘子）+ volume_scatter 的 multiscatterColorFactor。 */
                mat.attenuation_color[0] = pm->attenuation_color.x;
                mat.attenuation_color[1] = pm->attenuation_color.y;
                mat.attenuation_color[2] = pm->attenuation_color.z;
                mat.attenuation_distance = pm->attenuation_distance;
                mat.multiscatter_color[0] = pm->multiscatter_color.x;
                mat.multiscatter_color[1] = pm->multiscatter_color.y;
                mat.multiscatter_color[2] = pm->multiscatter_color.z;
                mat.clearcoat_normal_scale = pm->clearcoat_normal_scale;
                mat.toon_steps = pm->toon_steps;
                mat.depth_packing = (int32_t)pm->depth_packing;
                if (pm->flat_shading) mat.flags2 |= 1;
                /* KHR_texture_transform（plans/19）：基础贴图用 uv_scale/uv_offset，法线单独一组 */
                mat.uv_scale[0] = pm->uv_scale.x; mat.uv_scale[1] = pm->uv_scale.y;
                mat.uv_offset[0] = pm->uv_offset.x; mat.uv_offset[1] = pm->uv_offset.y;
                mat.normal_uv_scale[0] = pm->normal_uv_scale.x;
                mat.normal_uv_scale[1] = pm->normal_uv_scale.y;
                mat.normal_uv_offset[0] = pm->normal_uv_offset.x;
                mat.normal_uv_offset[1] = pm->normal_uv_offset.y;
                /* glTF TEXCOORD_1（多 UV 集）：uv1_mask bit0..7 = 8 个**基础**贴图槽是否用第二套 UV；
                 * 折进 flags2 bit4..11（uv1_sel），bit12..18 留给 KHR 扩展贴图 presence（见下），
                 * 故这里只取低 8 位（0xFF）——用 0x1FF 会占用 bit12。
                 * 只有 vertex_layout=1 的网格才有有效 uv1；layout0 的 vs 写 uv1=0，mask=0 时无影响。 */
                {
                    const int32_t uv1_mask = (int32_t)pm->uv1_mask;
                    mat.flags2 |= (uv1_mask & 0xFF) << 4;
                }
                /* M4：PBR 贴图槽（albedo / metallic-roughness / occlusion）；normal 在 M5（需要切线空间） */
                if (const std::string* texref = &pm->base_color_texture) {
                    if (!texref->empty()) {
                        const int tid = load_texture_srgb(scoped_texture_ref(idx, *texref));
                        if (tid >= 0) mat.textures[0] = tid;
                        if (render3d_info)
                            std::print("runtime: pbr albedo texture '{}' -> {}\n", *texref, tid);
                    }
                }
                if (const std::string* texref = &pm->metallic_roughness_texture) {
                    if (!texref->empty()) {
                        const int tid = load_texture_mips(scoped_texture_ref(idx, *texref));
                        if (tid >= 0) mat.textures[1] = tid;
                        if (render3d_info)
                            std::print("runtime: pbr mr texture '{}' -> {}\n", *texref, tid);
                    }
                }
                if (const std::string* texref = &pm->occlusion_texture) {
                    if (!texref->empty()) {
                        const int tid = load_texture_mips(scoped_texture_ref(idx, *texref));
                        if (tid >= 0) mat.textures[2] = tid;
                        if (render3d_info)
                            std::print("runtime: pbr ao texture '{}' -> {}\n", *texref, tid);
                    }
                }
                if (const std::string* texref = &pm->normal_texture) {
                    if (!texref->empty()) {
                        const int tid = load_texture_mips(scoped_texture_ref(idx, *texref));
                        if (tid >= 0) mat.textures[3] = tid;
                        if (render3d_info)
                            std::print("runtime: pbr normal texture '{}' -> {}\n", *texref, tid);
                    }
                }
                if (const std::string* texref = &pm->emissive_texture) {
                    if (!texref->empty()) {
                        const int tid = load_texture_srgb(scoped_texture_ref(idx, *texref));
                        if (tid >= 0) mat.textures[4] = tid;
                        if (render3d_info)
                            std::print("runtime: pbr emissive texture '{}' -> {}\n", *texref, tid);
                    }
                }
                /* plans/19：matcap / toon 渐变 / clearcoat 法线三个新贴图槽（flags2 位告知 shader 是否有图） */
                /* KHR_texture_transform.rotation（弧度；glTF T*R*S 顺序，shader 里先缩放再旋转再平移） */
    mat.uv_rotation = pm->uv_rotation;
    mat.normal_uv_rotation = pm->normal_uv_rotation;
    if (const std::string* texref = &pm->matcap_texture) {
                    if (!texref->empty()) {
                        const int tid = load_texture_srgb(scoped_texture_ref(idx, *texref));
                        if (tid >= 0) { mat.textures2[0] = tid; mat.flags2 |= 2; }
                        if (render3d_info)
                            std::print("runtime: matcap texture '{}' -> {}\n", *texref, tid);
                    }
                }
                if (const std::string* texref = &pm->gradient_texture) {
                    if (!texref->empty()) {
                        const int tid = load_texture_ref(scoped_texture_ref(idx, *texref));
                        if (tid >= 0) { mat.textures2[1] = tid; mat.flags2 |= 4; }
                        if (render3d_info)
                            std::print("runtime: toon gradient texture '{}' -> {}\n", *texref, tid);
                    }
                }
                if (const std::string* texref = &pm->clearcoat_normal_texture) {
                    if (!texref->empty()) {
                        const int tid = load_texture_mips(scoped_texture_ref(idx, *texref));
                        if (tid >= 0) { mat.textures2[2] = tid; mat.flags2 |= 8; }
                        if (render3d_info)
                            std::print("runtime: clearcoat normal texture '{}' -> {}\n", *texref, tid);
                    }
                }
                /* KHR 扩展材质贴图槽（plans/20）：7 槽 → mat.textures3[]，存在项置 flags2 presence bit12..18。
                 * 槽序（与 gfx binding 10..16 / shader 一致）：
                 *   0 clearcoat(R)          1 clearcoat_roughness(G)  2 sheen_color(RGB, sRGB)
                 *   3 sheen_roughness(A)    4 iridescence(R)          5 iridescence_thickness(G)
                 *   6 anisotropy(RG=方向, B=强度)
                 * 除 sheen_color 是颜色贴图（sRGB）外，其余都是线性数据贴图（G/A/R 通道语义由 shader 解释）。
                 * 缺失/空 → textures3 保持 -1、presence=0：shader 走旧路径（旧材质零行为变化）。 */
                {
                    auto load_ext_tex = [&](const std::string& texref, int slot, bool srgb, const char* name) {
                        if (texref.empty()) return;
                        const int tid = srgb ? load_texture_srgb(scoped_texture_ref(idx, texref)) : load_texture_mips(scoped_texture_ref(idx, texref));
                        if (tid >= 0) {
                            mat.textures3[slot] = tid;
                            mat.flags2 |= 1 << (12 + slot);          /* presence：bit12..18 */
                        }
                        if (render3d_info)
                            std::print("runtime: pbr ext texture {} '{}' -> {}\n", name, texref, tid);
                    };
                    load_ext_tex(pm->clearcoat_texture, 0, false, "clearcoat_texture");
                    load_ext_tex(pm->clearcoat_roughness_texture, 1, false, "clearcoat_roughness_texture");
                    load_ext_tex(pm->sheen_color_texture, 2, true, "sheen_color_texture");
                    load_ext_tex(pm->sheen_roughness_texture, 3, false, "sheen_roughness_texture");
                    load_ext_tex(pm->iridescence_texture, 4, false, "iridescence_texture");
                    load_ext_tex(pm->iridescence_thickness_texture, 5, false, "iridescence_thickness_texture");
                    load_ext_tex(pm->anisotropy_texture, 6, false, "anisotropy_texture");
                }
                /* KHR_materials_specular 两槽（flags2 bit21/22）：specularTexture.A=specularFactor（线性）、
                 * specularColorTexture.RGB=specularColorFactor（sRGB）；shader 只作用于电介质 F0。 */
                {
                    auto load_spec_tex = [&](const std::string& texref, int slot, bool srgb, const char* name) {
                        if (texref.empty()) return;
                        const int tid = srgb ? load_texture_srgb(scoped_texture_ref(idx, texref)) : load_texture_mips(scoped_texture_ref(idx, texref));
                        if (tid >= 0) {
                            mat.textures4[slot] = tid;
                            mat.flags2 |= 1 << (21 + slot);          /* presence：bit21/22 */
                        }
                        if (render3d_info)
                            std::print("runtime: pbr specular texture {} '{}' -> {}\n", name, texref, tid);
                    };
                    load_spec_tex(pm->specular_texture, 0, false, "specular_texture");
                    load_spec_tex(pm->specular_color_texture, 1, true, "specular_color_texture");
                }
                /* KHR_materials_transmission 贴图槽（尾部追加）：R = 透射率掩码（0=不透、1=全透）。
                 * 线性数据贴图 → load_texture_mips（不是 sRGB）；句柄放 textures5[0]，
                 * 存在时置 flags2 bit23（presence；gfx 在 group1 新 binding 绑定）。空/失败保持 -1、presence=0。 */
                if (const std::string* texref = &pm->transmission_texture) {
                    if (!texref->empty()) {
                        const int tid = load_texture_mips(scoped_texture_ref(idx, *texref));
                        if (tid >= 0) { mat.textures5[0] = tid; mat.flags2 |= 0x800000; }
                        if (render3d_info)
                            std::print("runtime: transmission texture '{}' -> {}\n", *texref, tid);
                    }
                }
                /* KHR_materials_diffuse_transmission 两槽（尾部追加）：
                 * diffuseTransmissionTexture.A = 透射率乘子（线性数据，load_texture_mips）；
                 * diffuseTransmissionColorTexture.RGB = 透射色（sRGB）。presence = flags2 bit25/26，
                 * gfx 绑定在 group1 binding 20/21；空/失败保持 -1、presence=0。 */
                {
                    auto load_dt_tex = [&](const std::string& texref, int slot, bool srgb, const char* name) {
                        if (texref.empty()) return;
                        const int tid = srgb ? load_texture_srgb(scoped_texture_ref(idx, texref)) : load_texture_mips(scoped_texture_ref(idx, texref));
                        if (tid >= 0) {
                            mat.textures6[slot] = tid;
                            mat.flags2 |= 1 << (25 + slot);          /* presence：bit25/26 */
                        }
                        if (render3d_info)
                            std::print("runtime: pbr diffuse-transmission texture {} '{}' -> {}\n",
                                       name, texref, tid);
                    };
                    load_dt_tex(pm->diffuse_transmission_texture, 0, false, "diffuse_transmission_texture");
                    load_dt_tex(pm->diffuse_transmission_color_texture, 1, true, "diffuse_transmission_color_texture");
                }
                /* KHR_materials_volume thicknessTexture.G（线性数据；flags2 bit27 presence，
                 * gfx 绑定在 group1 binding 22）。 */
                if (const std::string* texref = &pm->volume_thickness_texture) {
                    if (!texref->empty()) {
                        const int tid = load_texture_mips(scoped_texture_ref(idx, *texref));
                        if (tid >= 0) { mat.textures7[0] = tid; mat.flags2 |= 0x8000000; }
                        if (render3d_info)
                            std::print("runtime: volume thickness texture '{}' -> {}\n", *texref, tid);
                    }
                }
            }
            if (render3d_info)
                std::print("runtime: 3d material node={} model={} side={} flags2={} tex2=({},{},{})\n",
                           idx, mat.shading_model, mat.side, mat.flags2,
                           mat.textures2[0], mat.textures2[1], mat.textures2[2]);
            const int32_t mat_index = (int32_t)out_mats.size();
            out_mats.push_back(mat);
            /* M4c：mesh_path 非空时用离线导入网格（glTF → .mesh.json）；
             * plans/27 M1-1：为空时用程序化图元（geometry/geometry_size/geometry_segments），
             * 缺省 Cube(1.2) 仍走内建 cube_mesh（旧场景逐字节不变）。 */
            int32_t mesh_id = cube_mesh;
            int32_t secondary_mesh_id = -1;
            int32_t shadow_mesh_id = -1;
            float primary_lod_fade = 0.0F;
            float secondary_lod_fade = 0.0F;
            std::string mesh_path_str;
            /* plans/39：若节点挂载了启用的 render.LodGroup，则由 LOD 系统选择网格与 Dither 过渡。 */
            bool lod_handled = false;
            if (auto* lg = component<render::LodGroup>(it->second)) {
                lod_handled = resolve_entity_lod(idx, lg, wm, lod_cam_eye, lod_cam_fov,
                                                 &mesh_id, &primary_lod_fade,
                                                 &secondary_mesh_id, &secondary_lod_fade,
                                                 &shadow_mesh_id);
                if (lod_handled && mesh_id < 0) continue;   /* 超出 LOD cull_distance/screen_height 被剔除 */
            }
            if (!lod_handled && mesh && !mesh->mesh_path.empty()) {
                const std::string* mp = &mesh->mesh_path;
                mesh_path_str = *mp;
                if (is_runtime_mesh_path(*mp)) {
                    /* 运行时程序化网格（host.mesh_upload）：mesh_path = "runtime://<handle>"。
                     * 句柄失效（未上传/场景重载后旧句柄）→ 跳过该实体，不回落内建 cube，
                     * 否则旧的 runtime:// 会画出一个错误的立方体。 */
                    const int32_t loaded = resolve_runtime_mesh(*mp);
                    if (loaded < 0) {
                        if (gltf_warned.insert("runtime-mesh:" + *mp).second)
                            std::print(stderr, "runtime: runtime mesh '{}' missing（未上传或句柄已失效），跳过实体 {}\n",
                                       *mp, idx);
                        continue;
                    }
                    mesh_id = loaded;
                    if (render3d_info)
                        std::print("runtime: mesh renderer node={} path='{}' → mesh={} (uploaded)\n",
                                   idx, *mp, loaded);
                } else {
                    const int32_t loaded = load_mesh(*mp);
                    if (loaded >= 0) mesh_id = loaded;
                    if (render3d_info)
                        std::print("runtime: mesh renderer node={} path='{}' → mesh={}\n", idx, *mp, loaded);
                }
            } else if (!lod_handled && mesh) {
                const bool default_cube = mesh->geometry == render::MeshGeometry::Cube &&
                                          mesh->geometry_size.x == 1.2F &&
                                          mesh->geometry_size.y == 1.2F &&
                                          mesh->geometry_size.z == 1.2F;
                if (!default_cube) {
                    const int32_t prim = load_primitive(*mesh);
                    if (prim >= 0) mesh_id = prim;
                }
            }
            /* 选出网格来源（GPU 句柄 + 上传项/路径/顶点布局）。LOD 主/次/阴影低模都经此映射，
             * runtime:// 上传网格即使在 LodGroup 下也能拿到 submesh 材质 / 蒙皮布局 / morph。 */
            struct ExtractMeshSource {
                int32_t gfx = -1;
                const UploadedMesh* uploaded = nullptr;
                std::string path;
                int32_t layout = 0;
            };
            auto make_source = [&](int32_t gfx) -> ExtractMeshSource {
                ExtractMeshSource s;
                s.gfx = gfx;
                if (gfx < 0) return s;
                auto uit = uploaded_by_mesh.find(gfx);
                if (uit != uploaded_by_mesh.end()) {
                    s.uploaded = uit->second;
                    s.path = mesh_path_for_gfx(gfx);
                    s.layout = uit->second->vertex_layout;
                    return s;
                }
                s.path = mesh_path_for_gfx(gfx);
                if (!s.path.empty()) {
                    auto lit = mesh_layout.find(s.path);
                    if (lit != mesh_layout.end()) s.layout = lit->second;
                }
                return s;
            };
            const ExtractMeshSource primary_src = make_source(mesh_id);
            const ExtractMeshSource secondary_src =
                (secondary_mesh_id >= 0 && secondary_lod_fade > 0.001F)
                    ? make_source(secondary_mesh_id) : ExtractMeshSource{};
            const ExtractMeshSource shadow_src =
                shadow_mesh_id >= 0 ? make_source(shadow_mesh_id) : ExtractMeshSource{};
            mesh_path_str = primary_src.path;
            /* ---- 蒙皮（plans/22 §6.3）：调色板 palette[j] = world_m(joint) * inverse_bind[j] ----
             * 蒙皮网格忽略节点变换（glTF 规范）→ dr.model = identity、dr.skin = frame3d.skins 下标。
             * 上传网格按每 grid 的 vertex_layout 判定（LOD 主/次/阴影低模都算）；文件资产仍走 mesh_layout。
             * 解析失败 → 告警一次并回退静态（dr.model = world_m、skin = -1）；上传蒙皮网格的骨架/关节
             * 异常时用足够长的单位调色板兜底（避免 layout 2/3 绑到 1×mat4 dummy 后越界读存储）。
             * MAQUE_SKIN=0 → 调色板填 identity（bind pose 不变量，用于 e2e A/B 对照）。 */
            int32_t skin_index = -1;
            bool skinned_model_identity = false;   /* skin_path 驱动的蒙皮（含单位兜底）忽略节点变换 */
            bool any_skinned_layout = primary_src.layout >= 2 ||
                                      (secondary_src.gfx >= 0 && secondary_src.layout >= 2) ||
                                      (shadow_src.gfx >= 0 && shadow_src.layout >= 2);
            uint32_t max_joint_needed = 0;
            bool uploaded_skinned = false;
            auto note_skinned = [&](const ExtractMeshSource& s) {
                if (s.gfx >= 0 && s.layout >= 2 && s.uploaded) {
                    uploaded_skinned = true;
                    max_joint_needed = std::max(max_joint_needed, s.uploaded->max_joint);
                }
            };
            note_skinned(primary_src);
            note_skinned(secondary_src);
            note_skinned(shadow_src);
            const std::string* skin_path = mesh ? &mesh->skin_path : nullptr;
            if (skin_path && !skin_path->empty()) {
                if (!any_skinned_layout) {
                    if (!gltf_warned.count("skin-layout:" + *skin_path)) {
                        gltf_warned.insert("skin-layout:" + *skin_path);
                        std::print(stderr, "runtime: 蒙皮网格 '{}/{}' 布局缺失或载入失败，回退静态\n",
                                   mesh_path_str, *skin_path);
                    }
                } else {
                    const bool sk_loaded = load_skeleton(*skin_path);
                    auto sit = skeletons.find(*skin_path);
                    const Skeleton* sk = (sk_loaded && sit != skeletons.end() && !sit->second.failed)
                                             ? &sit->second : nullptr;
                    const size_t nj = sk ? sk->joint_names.size() : 0;
                    const bool sk_valid = sk && nj > 0 && sk->inverse_bind.size() == nj * 16;
                    /* gfx palette storage 上限 256（joint_count > 256 会被拒绝并绑 dummy）；
                     * 上传网格的关节已在 parse 期限定 < 256，这里只取前 256 个骨架关节。 */
                    const size_t usable_joints = std::min<size_t>(nj, kMeshUploadMaxJoints);
                    bool built = false;
                    std::vector<float> pal;
                    size_t pal_joints = 0;
                    if (sk_valid && (!uploaded_skinned || max_joint_needed < usable_joints)) {
                        pal_joints = uploaded_skinned ? usable_joints : nj;
                        pal.assign(pal_joints * 16, 0.0F);
                        if (!skin_enabled) {
                            /* MAQUE_SKIN=0：identity 调色板（joint_count 保留）→ bind pose 不变量 */
                            for (size_t j = 0; j < pal_joints; ++j) m4_identity(pal.data() + j * 16);
                            built = true;
                        } else if (!entity_by_name.empty()) {
                            built = true;
                            for (size_t j = 0; j < pal_joints; ++j) {
                                auto jhit = entity_by_name.find(sk->joint_names[j]);
                                const SceneNode* je = jhit == entity_by_name.end()
                                                       ? nullptr : scene->at(jhit->second);
                                if (!je) { built = false; break; }
                                m4_mul(je->world_m, sk->inverse_bind.data() + j * 16,
                                       pal.data() + j * 16);
                            }
                        }
                    }
                    if (!built && uploaded_skinned) {
                        /* 上传蒙皮网格兜底：骨架缺失/关节越界/关节实体缺失 → 单位调色板（绑定姿态）。
                         * 调色板长度覆盖 max_joint 且不超过 gfx 的 256 上限，避免索引超出 storage。 */
                        pal_joints = std::min<size_t>(
                            kMeshUploadMaxJoints,
                            std::max<size_t>({ nj, (size_t)max_joint_needed + 1u, 1u }));
                        pal.assign(pal_joints * 16, 0.0F);
                        for (size_t j = 0; j < pal_joints; ++j) m4_identity(pal.data() + j * 16);
                        built = true;
                        if (!gltf_warned.count("skin-fallback:" + mesh_path_str + "/" + *skin_path)) {
                            gltf_warned.insert("skin-fallback:" + mesh_path_str + "/" + *skin_path);
                            std::print(stderr,
                                       "runtime: 蒙皮 '{}/{}' 骨架/关节不可用（joints={} max_joint={}），按单位调色板回退\n",
                                       mesh_path_str, *skin_path, (long long)nj,
                                       (unsigned long long)max_joint_needed);
                        }
                    }
                    if (built) {
                        skin_palettes.push_back(std::move(pal));
                        mq_renderer_skin rs{};
                        rs.palette = skin_palettes.back().data();
                        rs.joint_count = (uint32_t)pal_joints;
                        out_skins.push_back(rs);
                        skin_index = (int32_t)out_skins.size() - 1;
                        skinned_model_identity = true;
                    } else if (!gltf_warned.count("skin-joint:" + *skin_path)) {
                        gltf_warned.insert("skin-joint:" + *skin_path);
                        std::print(stderr, "runtime: 蒙皮 '{}/{}' 关节解析失败，回退静态\n",
                                   mesh_path_str, *skin_path);
                    }
                }
            } else if (uploaded_skinned) {
                /* 蒙皮布局 2/3 但节点未配 skin_path：绑单位调色板（覆盖 max_joint）避免 layout2/3
                 * 绑到 1×mat4 dummy 后越界读 storage；模型矩阵仍用节点世界矩阵（未配骨架=静态姿态）。 */
                const size_t pal_joints =
                    std::min<size_t>(kMeshUploadMaxJoints, (size_t)max_joint_needed + 1u);
                std::vector<float> pal(pal_joints * 16, 0.0F);
                for (size_t j = 0; j < pal_joints; ++j) m4_identity(pal.data() + j * 16);
                skin_palettes.push_back(std::move(pal));
                mq_renderer_skin rs{};
                rs.palette = skin_palettes.back().data();
                rs.joint_count = (uint32_t)pal_joints;
                out_skins.push_back(rs);
                skin_index = (int32_t)out_skins.size() - 1;
                if (!gltf_warned.count("skin-nopath:" + mesh_path_str)) {
                    gltf_warned.insert("skin-nopath:" + mesh_path_str);
                    std::print(stderr,
                               "runtime: 蒙皮网格 '{}' 使用 layout 2/3 但未配置 skin_path，按单位调色板渲染\n",
                               mesh_path_str);
                }
            }
            /* ---- morph（plans/28 §3.6）----
             * 上传网格（含 LOD 各 level）：权重 = uploaded_morph_weights[entity] 覆盖 > MorphMesh.default_weights；
             * GPU 路径填逐 draw 权重，CPU 回退权变才 update_mesh。文件资产保持原逻辑（动画覆盖 > 默认）。
             * 次级 LOD 用自己网格的默认权重/覆盖；没有独立数据时沿用主级权重（旧行为）。 */
            float w8_primary[8] = {};
            float w8_secondary[8] = {};
            auto fill_uploaded_morph = [&](const ExtractMeshSource& src, float out[8]) {
                for (int k = 0; k < 8; ++k) out[k] = 0.0F;
                if (!src.uploaded || src.path.empty() || !morph_enabled) return;
                auto mit = morph_meshes.find(src.path);
                if (mit == morph_meshes.end() || mit->second.mesh < 0) return;
                MorphMesh& mm = mit->second;
                if (mm.targets.empty() && !mm.gpu_ok) return;
                const std::vector<float>* mw = &mm.default_weights;
                auto oit = uploaded_morph_weights.find(idx);
                if (oit != uploaded_morph_weights.end()) mw = &oit->second;
                if (morph_gpu && mm.gpu_ok) {
                    for (size_t k = 0; k < mw->size() && k < 8; ++k) out[k] = (*mw)[k];
                } else {
                    if (mm.owner_entity < 0) mm.owner_entity = idx;
                    if (mm.owner_entity == idx) {
                        if (mm.applied_weights != *mw) (void)apply_morph(src.path, *mw);
                    } else if (!mm.warned_shared) {
                        mm.warned_shared = true;
                        std::print(stderr, "runtime: mesh '{}' 被多个实体共享，morph 只取首实体 entity={}\n",
                                   src.path, mm.owner_entity);
                    }
                }
            };
            if (primary_src.gfx >= 0) {
                if (primary_src.uploaded) {
                    fill_uploaded_morph(primary_src, w8_primary);
                } else if (!mesh_path_str.empty()) {
                    auto mit = morph_meshes.find(mesh_path_str);
                    if (mit != morph_meshes.end() && mit->second.mesh >= 0 && !mit->second.targets.empty()) {
                        MorphMesh& mm = mit->second;
                        auto oit = morph_weight_override.find(idx);
                        const std::vector<float>& mw = (oit != morph_weight_override.end())
                                                           ? oit->second : mm.default_weights;
                        if (morph_gpu && morph_enabled && mm.gpu_ok) {
                            for (size_t k = 0; k < mw.size() && k < 8; ++k) w8_primary[k] = mw[k];
                        } else if (mm.owner_entity < 0) {
                            mm.owner_entity = idx;
                        }
                        if (!(morph_gpu && morph_enabled && mm.gpu_ok)) {
                            if (mm.owner_entity == idx) {
                                if (mm.applied_weights != mw) (void)apply_morph(mesh_path_str, mw);
                            } else if (!mm.warned_shared) {
                                mm.warned_shared = true;
                                std::print(stderr, "runtime: mesh '{}' 被多个实体共享，morph 只取首实体 entity={}\n",
                                           mesh_path_str, mm.owner_entity);
                            }
                        }
                    }
                }
            }
            if (secondary_src.gfx >= 0) {
                if (secondary_src.uploaded) fill_uploaded_morph(secondary_src, w8_secondary);
                else std::memcpy(w8_secondary, w8_primary, sizeof w8_secondary);
            }
            /* 阴影低模沿用主 draw 的 model（gfx shadow pass 无独立 shadow model 字段）：
             * 主/低模必须同用节点世界矩阵或同用蒙皮 identity 模型，否则低模会错位/双重变换。
             * 蒙皮状态不一致时回退用主网格投阴影（视觉安全，牺牲一级低模阴影）。 */
            if (shadow_mesh_id >= 0) {
                const bool primary_identity = skinned_model_identity && primary_src.layout >= 2;
                const bool shadow_identity = skinned_model_identity && shadow_src.gfx >= 0 &&
                                             shadow_src.layout >= 2;
                if (shadow_src.gfx < 0 || primary_identity != shadow_identity) {
                    if (!gltf_warned.count("lod-shadow-skin:" + std::to_string(idx))) {
                        gltf_warned.insert("lod-shadow-skin:" + std::to_string(idx));
                        std::print(stderr,
                                   "runtime: 节点 {} 的 LOD 阴影低模与主网格蒙皮状态不一致，回退主网格投阴影\n",
                                   idx);
                    }
                    shadow_mesh_id = -1;
                }
            }
            /* 统一提交主/次 LOD 来源：每个来源按自己的 submesh 表/材质出 draw；蒙皮来源用单位模型矩阵，
             * 静态来源用节点世界矩阵。阴影低模由 dext.shadow_mesh 交给 gfx 处理。 */
            auto emit_source = [&](const ExtractMeshSource& src, float fade, bool secondary_draw,
                                   const float* weights8) {
                if (src.gfx < 0) return;
                mq_renderer_draw3d dr{};
                dr.mesh = src.gfx;
                dr.material = mat_index;
                if (skinned_model_identity && src.layout >= 2) {
                    m4_identity(dr.model);             /* 蒙皮网格忽略节点世界变换（glTF 规范） */
                } else {
                    std::memcpy(dr.model, wm, sizeof dr.model);
                }
                dr.skin = skin_index;
                dr.flags |= 0x40000000;                /* draw.layer 是有效 culling mask */
                if (mesh && mesh->frustum_culled) dr.flags |= 0x20000000;   /* gfx 主 pass 视锥剔除 */
                dr.layer = -1;
                if (const auto* m = as_component<render::MeshRenderer>(dmesh, mb->data()))
                    dr.layer = (int32_t)m->culling_mask;
                dr.sort_key = (uint64_t)idx;
                mq_renderer_draw3d_ext dext{};
                dext.max_distance = mesh ? mesh->max_draw_distance : 0.0F;
                dext.lod_fade = fade;
                dext.shadow_mesh = shadow_mesh_id;
                dext.cull_flags = (mesh && mesh->occluder ? 1 : 0) |
                                  (!mesh || mesh->occlusion_culled ? 2 : 0) |
                                  (mesh && mesh->cast_shadow == render::ShadowCastMode::Off ? 4 : 0) |
                                  (secondary_draw ? 4 : 0);   /* 次级交叉淡入体不重复投阴影 */
                if (src.uploaded && !src.uploaded->submeshes.empty()) {
                    /* 多材质 submesh：每条 submesh 一条 draw，submesh_first=i、count=1；material 取本帧
                     * out_mats 下标（相同 (gfx mesh, 本地材质) 复用；先 push 再记下标，不持指针）。 */
                    for (size_t si = 0; si < src.uploaded->submeshes.size(); ++si) {
                        const UploadedSubmesh& sm = src.uploaded->submeshes[si];
                        int32_t draw_mat = mat_index;
                        if (sm.material >= 0 && (size_t)sm.material < src.uploaded->materials.size()) {
                            const auto key = std::make_pair(src.gfx, sm.material);
                            auto slot = batch_mat_slots.find(key);
                            if (slot == batch_mat_slots.end()) {
                                const int32_t idx_new = (int32_t)out_mats.size();
                                out_mats.push_back(src.uploaded->materials[(size_t)sm.material]);
                                slot = batch_mat_slots.emplace(key, idx_new).first;
                            }
                            draw_mat = slot->second;
                        }
                        mq_renderer_draw3d drs = dr;
                        drs.material = draw_mat;
                        drs.submesh_first = (int32_t)si;
                        drs.submesh_count = 1;
                        push_draw(drs, weights8, &dext);
                    }
                } else {
                    push_draw(dr, weights8, &dext);
                }
            };
            emit_source(primary_src, primary_lod_fade, false, w8_primary);
            if (secondary_src.gfx >= 0)
                emit_source(secondary_src, secondary_lod_fade, true, w8_secondary);
        }
    }

    /* ---- plans/28 §4：3D 粒子 → 实例化 billboard 批（**不再建动态网格**）----
     * 模拟状态保持 CPU 确定性；提取只读：按当前视图相机排序后写 48B 实例 + 系统切片。
     * MAQUE_PARTICLES=0 只关渲染（模拟继续，checksum 不受开关影响）。
     * 每个系统 = 一个 draw；同 texture/blend/facing 的相邻系统由 gfx 逐次绑定（可后续合并）。 */
    if (has_cam && cfg.particles_enabled) {
        const float* eye = &cam_wm[12];
        std::vector<int> pids;
        scene->collect_preorder(pids);
        std::vector<const SystemsRuntime::Particle3D*> live;
        for (int idx : pids) {
            if (!node_active_effective(*this, idx)) continue;
            const mq_type_desc* dp = nullptr;
            auto* pb = comp_by_name(*this, idx, "render.ParticleEmitter3D", &dp);
            const auto* pe = (pb && dp) ? as_component<render::ParticleEmitter3D>(dp, pb->data()) : nullptr;
            if (!pe) continue;

            live.clear();
            for (const auto& p : systems.particles3d)
                if (p.owner == idx) live.push_back(&p);
            if (live.empty()) continue;

            const int32_t blend = (pe->blend == render::ParticleBlend::Additive) ? 1
                                : (pe->blend == render::ParticleBlend::Multiply) ? 2 : 0;
            if (blend == 2 && !gltf_warned.count("particle:multiply")) {
                gltf_warned.insert("particle:multiply");
                std::print(stderr, "runtime: ParticleEmitter3D.blend=Multiply 暂按 Alpha 处理（plans/28 M2 再补）\n");
            }
            const int32_t facing = (pe->facing == render::ParticleFacing::YAxisLocked) ? 1 : 0;
            /* alpha 混合才需要远→近；additive 可交换（排序纯属浪费）。排序只作用于上传顺序，
             * 模拟数组（systems.particles3d）保持生成序 → checksum/回放不受影响。 */
            const bool sorted = pe->sort && blend == 0;
            if (sorted) {
                std::stable_sort(live.begin(), live.end(),
                                 [&](const SystemsRuntime::Particle3D* a,
                                     const SystemsRuntime::Particle3D* b) {
                    auto d2 = [&](const SystemsRuntime::Particle3D* p) {
                        const float dx = p->x - eye[0], dy = p->y - eye[1], dz = p->z - eye[2];
                        return dx * dx + dy * dy + dz * dz;
                    };
                    return d2(a) > d2(b);                 // 远 → 近（确定性：同深度按生成序）
                });
            }

            mq_renderer_particle_system sys{};
            sys.texture = -1;
            if (!pe->texture.empty())
                sys.texture = load_texture_srgb(scoped_texture_ref(idx, pe->texture));
            sys.blend = blend;
            sys.facing = facing;
            sys.flags = sorted ? 1 : 0;
            sys.first = (uint32_t)out_particles.size();
            sys.count = (uint32_t)live.size();
            sys.layer = (int32_t)pe->culling_mask;
            for (const SystemsRuntime::Particle3D* pp : live) {
                const SystemsRuntime::Particle3D& p = *pp;
                const float t = std::clamp(p.age / std::max(p.life, 1e-4F), 0.0F, 1.0F);
                /* 旧语义：size0/1 是**半边长**；实例 w = 世界直径（shader 取 half = w*0.5），
                 * 保证与 M1-4 的 billboard 大小逐像素一致。 */
                const float half = p.size0 + (p.size1 - p.size0) * t;
                mq_renderer_particle inst{};
                inst.pos_size[0] = p.x; inst.pos_size[1] = p.y; inst.pos_size[2] = p.z;
                inst.pos_size[3] = half * 2.0F;
                inst.color[0] = p.c0[0] + (p.c1[0] - p.c0[0]) * t;
                inst.color[1] = p.c0[1] + (p.c1[1] - p.c0[1]) * t;
                inst.color[2] = p.c0[2] + (p.c1[2] - p.c0[2]) * t;
                inst.color[3] = p.c0[3] + (p.c1[3] - p.c0[3]) * t;
                inst.misc[0] = p.rot + p.rot_speed * p.age;
                out_particles.push_back(inst);
            }
            out_systems.push_back(sys);
        }

        /* render.ParticleField3D：脚本每帧 upload 的外部粒子（Boids 等），48B/粒子同布局。 */
        std::vector<uint32_t> order;
        for (int idx : pids) {
            if (!node_active_effective(*this, idx)) continue;
            const mq_type_desc* dp = nullptr;
            auto* pb = comp_by_name(*this, idx, "render.ParticleField3D", &dp);
            auto* pf = (pb && dp) ? as_component<render::ParticleField3D>(dp, pb->data()) : nullptr;
            if (!pf || !pf->enabled) continue;
            auto fit = particle_fields.find(idx);
            if (fit == particle_fields.end() || fit->second.count == 0) continue;
            const ParticleField& field = fit->second;
            const uint32_t count = std::min(field.count, std::clamp(pf->max_count, 1u, 8192u));
            if (count == 0) continue;

            order.resize(count);
            for (uint32_t i = 0; i < count; ++i) order[i] = i;
            std::stable_sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) {
                auto d2 = [&](uint32_t i) {
                    const float* p = &field.data[(size_t)i * 12];
                    const float dx = p[0] - eye[0], dy = p[1] - eye[1], dz = p[2] - eye[2];
                    return dx * dx + dy * dy + dz * dz;
                };
                return d2(a) > d2(b);
            });

            mq_renderer_particle_system sys{};
            sys.texture = -1;
            if (!pf->texture.empty())
                sys.texture = load_texture_srgb(scoped_texture_ref(idx, pf->texture));
            sys.blend = 0;
            sys.facing = 0;
            sys.flags = 1;                            /* 已按远→近排序 */
            sys.first = (uint32_t)out_particles.size();
            sys.count = count;
            sys.layer = -1;
            for (uint32_t s = 0; s < count; ++s) {
                const float* p = &field.data[(size_t)order[s] * 12];
                mq_renderer_particle inst{};
                inst.pos_size[0] = p[0]; inst.pos_size[1] = p[1]; inst.pos_size[2] = p[2];
                inst.pos_size[3] = p[3] * 2.0F;       /* 半边长 → 直径 */
                inst.color[0] = p[4]; inst.color[1] = p[5];
                inst.color[2] = p[6]; inst.color[3] = p[7];
                inst.misc[0] = p[8];
                out_particles.push_back(inst);
            }
            out_systems.push_back(sys);
        }
    }

    /* OrbitControls：仅主相机绕世界原点环绕；RenderTexture 相机保持节点自身变换。 */
    if (allow_orbit) orbit_fov_y = fov_y;
    if (allow_orbit && !cfg.orbit.empty()) {
        float oy = 0.0F, op = 0.3F, od = 1.0F;
        if (std::sscanf(cfg.orbit.c_str(), "%f,%f,%f", &oy, &op, &od) >= 1) {
            orbit_yaw = oy; orbit_pitch = op; orbit_dist = od > 0.0F ? od : 1.0F;
            orbit_target[0] = orbit_target[1] = orbit_target[2] = 0.0F;
            orbit_enabled = true; orbit_inited = true;
        }
    }
    if (allow_orbit && orbit_enabled) {
        if (!orbit_inited) {
            const float ex = cam_trs.position.x, ey = cam_trs.position.y, ez = cam_trs.position.z;
            float d = std::sqrt(ex * ex + ey * ey + ez * ez);
            if (d < 1e-4F) d = 1.0F;
            orbit_dist = d;
            orbit_pitch = std::asin(std::max(-1.0F, std::min(1.0F, ey / d)));
            orbit_yaw = std::atan2(ex, ez);
            orbit_inited = true;
        }
        const float cp = std::cos(orbit_pitch), sp = std::sin(orbit_pitch);
        const float sy = std::sin(orbit_yaw), cy = std::cos(orbit_yaw);
        const float tx = orbit_target[0], ty = orbit_target[1], tz = orbit_target[2];
        const float px = tx + sy * cp * orbit_dist;
        const float py = ty + sp * orbit_dist;
        const float pz = tz + cy * cp * orbit_dist;
        cam_trs.position = math::Vec3{ px, py, pz };
        cam_trs.scale = math::Vec3{ 1.0F, 1.0F, 1.0F };
        const float dx = tx - px, dy = ty - py, dz = tz - pz;
        const float fl = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (fl > 1e-6F) {
            const float fx = dx / fl, fy = dy / fl, fz = dz / fl;
            cam_trs.rotation = math::Vec3{ std::asin(std::max(-1.0F, std::min(1.0F, fy))),
                                           std::atan2(-fx, -fz), 0.0F };
        }
        m4_from_trs(cam_trs, cam_wm);        /* Orbit 覆盖相机：绕 orbit_target 环绕/平移 */
        has_cam_wm = true;
        (void)has_cam;
    }
    /* plans/39：天气环绕相机雨雪降水粒子（在 OrbitControls 最终确定 cam_wm 后发射） */
    if (weather_rt.active && weather_rt.precip_type != 0 && weather_rt.precip_intensity > 0.01F) {
        if (!has_cam_wm) m4_from_trs(cam_trs, cam_wm);
        weather_emit_precipitation(&cam_wm[12], out_particles, out_systems);
    }
    if (gltf_lights_added) {
        std::stable_partition(out_lights.begin(), out_lights.end(),
                              [](const mq_renderer_light& L) { return L.type == 0; });
        if (out_lights.size() > 8) out_lights.resize(8);
    }
    opt_last_sun = false;
    if (out_lights.empty()) {                              /* 无方向光：给一盏默认主光，避免全黑 */
        if (weather_rt.active && weather_rt.auto_sun_light) {
            mq_renderer_light L{};
            L.type = 0;
            L.dir[0] = weather_rt.light_dir[0];
            L.dir[1] = weather_rt.light_dir[1];
            L.dir[2] = weather_rt.light_dir[2];
            L.color[0] = weather_rt.sun_color[0];
            L.color[1] = weather_rt.sun_color[1];
            L.color[2] = weather_rt.sun_color[2];
            L.intensity = weather_rt.sun_intensity;
            L.flags = 1;
            out_lights.push_back(L);
            if (!csm_captured) {
                out_csm.cascade_count = 4;
                out_csm.resolution = 1024;
                out_csm.split_lambda = 0.65F;
                out_csm.max_distance = 80.0F;
                out_csm.cascade_blend = 0.15F;
                out_csm.normal_bias = 0.02F;
                out_csm.fade_ratio = 0.15F;
            }
        } else if (opt_sun_enabled) {
            mq_renderer_light L{};
            L.type = 0;
            /* 方向全 0 会让 shader 的 normalize 退化 → 给一个合法方向（面板已夹，环境变量入口也兜住） */
            float dx = opt_sun_dir[0], dy = opt_sun_dir[1], dz = opt_sun_dir[2];
            if (std::fabs(dx) + std::fabs(dy) + std::fabs(dz) < 1e-4F) dz = -1.0F;
            L.dir[0] = dx; L.dir[1] = dy; L.dir[2] = dz;
            L.color[0] = L.color[1] = L.color[2] = 1.0F;
            L.intensity = opt_sun_intensity;
            L.flags = 1;                       // 默认太阳投阴影（与历史行为一致）
            out_lights.push_back(L);
            opt_last_sun = true;
        }
    }
    out_csm.debug_vis = (opt_csm_debug || cfg.csm_debug) ? 1 : 0;
    if (out_small_cull_px) *out_small_cull_px = cam_small_cull_px;
    if (out_occ_cull) *out_occ_cull = cam_occ_cull ? 1 : -1;

    /* F4 引擎选项：主相机 near/far 覆盖（不写场景组件）。
     * 覆盖关闭时把**场景实际值**回填进选项字段 —— 面板里一勾选"覆盖"就等同当前画面，不跳变。 */
    if (allow_orbit && opt_cam_override) {
        near_z = std::max(opt_cam_near, 1e-4F);
        far_z = std::max(opt_cam_far, near_z + 1e-3F);
    } else if (allow_orbit) {
        opt_cam_near = near_z;
        opt_cam_far = far_z;
    }
    if (allow_orbit) {
        opt_last_near = near_z;
        opt_last_far = far_z;
    }

    mq_renderer_view3d v{};
    if (camera_entity >= 0 && !has_cam) return;       /* RenderTexture 必须由同节点的有效 Camera3D 驱动 */
    /* 纯 shader-pass / 纯 2D 场景（无 Camera3D / MeshRenderer）**不要合成默认相机 view**：
     * gfx 的 3D pass 会按 view 的 clear_color 覆盖自己的 viewport —— 对纯 shader 场景就是把
     * 全屏 `render.ShaderPass` 背景整块擦成背景色（表现为 shader 只剩画布外一圈、或整屏纯背景色）。
     * 不产出 view（view_count=0）时 gfx 直接跳过 3D pass，scene shader pass 就是整幅画面。 */
    if (camera_entity < 0 && !has_3d) return;
    /* 相机 view 由**世界矩阵**派生（plans/22 §6.3）：默认相机 / 平级场景与旧 m4_view(trs) 逐字节一致 */
    if (!has_cam_wm) m4_from_trs(cam_trs, cam_wm);
    float view[16], proj[16];
    m4_view_from_m(cam_wm, view);
    const float vx = std::clamp(camera_viewport.x, 0.0F, 1.0F);
    const float vy = std::clamp(camera_viewport.y, 0.0F, 1.0F);
    const float vw = std::clamp(camera_viewport.width, 0.0F, 1.0F - vx);
    const float vh = std::clamp(camera_viewport.height, 0.0F, 1.0F - vy);
    float root_x = 0.0F, root_y = 0.0F, root_w = (float)tw, root_h = (float)th;
    if (camera_entity < 0 && canvas.window_w > 0.0F && canvas.window_h > 0.0F) {
        const float rx = (float)tw / canvas.window_w;
        const float ry = (float)th / canvas.window_h;
        root_x = canvas.offset_x * rx;
        root_y = canvas.offset_y * ry;
        root_w = canvas.viewport_w * rx;
        root_h = canvas.viewport_h * ry;
    }
    const float pixel_w = std::max(1.0F, vw * root_w);
    const float pixel_h = std::max(1.0F, vh * root_h);
    const float aspect = pixel_w / pixel_h;
    if (projection == 1) m4_orthographic(ortho_height, aspect, near_z, far_z, proj);
    else m4_perspective(fov_y * 3.14159265F / 180.0F, aspect, near_z, far_z, proj);
    std::memcpy(v.view, view, sizeof view);
    std::memcpy(v.proj, proj, sizeof proj);
    v.eye[0] = cam_wm[12]; v.eye[1] = cam_wm[13]; v.eye[2] = cam_wm[14];
    v.viewport[0] = root_x + vx * root_w;
    v.viewport[1] = root_y + vy * root_h;
    v.viewport[2] = pixel_w;
    v.viewport[3] = pixel_h;
    v.exposure = exposure;
    v.clear_mode = clear_mode;
    v.clear_color[0] = clear.r; v.clear_color[1] = clear.g;
    v.clear_color[2] = clear.b; v.clear_color[3] = clear.a;
    v.layer_mask = camera_mask;
    out_views.push_back(v);
    /* 3D 拾取缓存（docs/19 §4）：主相机（camera_entity < 0）的 view/proj/目标像素视口。
     * 拾取在脚本 update / 控制面帧边界调用 → 用**最近一次成帧**的相机，与画面一致。 */
    if (camera_entity < 0) {
        std::memcpy(pick_view, view, sizeof view);
        std::memcpy(pick_proj, proj, sizeof proj);
        std::memcpy(pick_viewport, v.viewport, sizeof pick_viewport);
        pick_tw = tw;
        pick_th = th;
        pick_cam_valid = true;
    }
    if (render3d_info && !gltf_frame_info) {
        gltf_frame_info = true;
        std::print("runtime: 3d frame0 draws={} skins={} morph={} anim_pose={} names={} "
                   "lights={} mats={}\n",
                   (long long)out_draws.size(), (long long)out_skins.size(),
                   (long long)morph_meshes.size(), (long long)anim_pose.size(),
                   (long long)entity_by_name.size(), (long long)out_lights.size(),
                   (long long)out_mats.size());
    }
}

}  // namespace maque::rt
