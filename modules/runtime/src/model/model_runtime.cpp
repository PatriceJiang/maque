/* MQM v1 运行时模型（docs/40）：.mqm 编译产物注册、GPU 网格上传、节点树实例化与释放。
 *
 * 模型句柄与实例均为**场景作用域**：clear_asset_caches 统一清空，next_model_handle 不回退。
 * 实例化契约：
 *   root(asset.name, Transform3D local=(x,y,z))
 *     └ group(asset.groups 父先子；local_position = pivot - 父 pivot)
 *         └ leaf(part.node_name, Transform3D identity, MeshRenderer(runtime://H), PbrMaterial)
 * 叶节点几何已相对分组枢轴烘焙 → 叶变换恒为 identity；脚本旋转分组节点即绕枢轴转动。
 * 上传/建节点尽量事务化：先预检结构 + 句柄/字节预算，再上传缺失网格；建节点失败则删除
 * 已建子树（不发布实例记录）；已上传网格留在 ModelRuntime::mesh_handles 供重试，
 * 由 model.release 或 clear_asset_caches 统一销毁。 */
#include "../runtime_engine.h"
#include "../render/mesh_upload.h"
#include "model_dsl.h"

namespace maque::rt {
namespace {

/* 失败收尾：写 error + Engine::model_last_error，并 stderr 打一行（每次失败只打一行）。 */
int32_t model_fail(Engine& eng, std::string& error, std::string msg) {
    error = msg;
    eng.model_last_error = msg;
    std::print(stderr, "runtime: model: {}\n", msg);
    return -1;
}

/* 编译 + 注册为模型句柄（load 与 compile 共用）。display_path 用于 `path:line:col: message`。 */
int32_t compile_and_register(Engine& eng, const std::string& source, const std::string& name,
                             const std::string& base_dir, const std::string& params,
                             const std::string& display_path, std::string& error) {
    mdl::CompileOptions opts;
    opts.name = name;
    opts.base_dir = base_dir;
    opts.params_json = params;
    mdl::ModelAsset asset;
    mdl::CompileError cerr;
    if (!mdl::compile_model(source, opts, asset, cerr)) {
        return model_fail(eng, error,
                          display_path + ":" + std::to_string(cerr.line) + ":" +
                          std::to_string(cerr.column) + ": " + cerr.message);
    }
    if (eng.next_model_handle <= 0 || eng.next_model_handle >= 0x7FFFFFFF)
        return model_fail(eng, error, "model handle space exhausted");
    const int32_t handle = eng.next_model_handle++;
    ModelRuntime rt;
    rt.asset = std::move(asset);
    rt.mesh_handles.assign(rt.asset.parts.size(), -1);   /* 每个网格桶一个 runtime:// 句柄 */
    eng.model_registry.emplace(handle, std::move(rt));
    eng.model_last_error.clear();
    error.clear();
    return handle;
}

/* 清理失效的实例记录与节点归属（根/节点已被脚本删除）：
 * 根实体不存在的实例不再算存活 → 模型句柄可被 release；节点不存在的映射一并丢弃。 */
void prune_stale_model_state(Engine& eng) {
    if (!eng.scene) {
        eng.model_instances.clear();
        eng.model_entity_root.clear();
        return;
    }
    for (auto it = eng.model_entity_root.begin(); it != eng.model_entity_root.end();) {
        if (!eng.scene->at(it->first) || !eng.scene->at(it->second)) it = eng.model_entity_root.erase(it);
        else ++it;
    }
    for (auto it = eng.model_instances.begin(); it != eng.model_instances.end();) {
        if (!eng.scene->at(it->first) || it->second.root != it->first) it = eng.model_instances.erase(it);
        else ++it;
    }
}

/* 贴图相对引用 → VFS 路径：空串保持空串；绝对路径/协议/builtin 由 vfs_join 原样保留。 */
std::string resolve_model_texture(const std::string& base_dir, const std::string& raw) {
    if (raw.empty()) return std::string();
    return vfs_join(base_dir, raw);
}

/* mdl::Material → 生成类型 asset::PbrMaterial（颜色已由编译器转线性；alpha 在 base_color.a）。 */
void apply_model_material(asset::PbrMaterial& pm, const mdl::Material& m, const std::string& base_dir) {
    pm.name = m.name;
    pm.base_color = math::Color{ m.base_color[0], m.base_color[1], m.base_color[2], m.base_color[3] };
    pm.metallic = m.metallic;
    pm.roughness = m.roughness;
    pm.emissive = math::Vec3{ m.emissive[0], m.emissive[1], m.emissive[2] };
    pm.emissive_intensity = m.emissive_intensity;
    pm.alpha_mode = m.alpha_mode == 1 ? asset::PbrAlphaMode::Mask
                   : m.alpha_mode == 2 ? asset::PbrAlphaMode::Blend
                                       : asset::PbrAlphaMode::Opaque;
    pm.alpha_cutoff = m.alpha_cutoff;
    /* double_sided 与 side 必须同时写：旧路径读 double_sided，新着色路径读 side。
     * 显式 Back 保留；否则单面 = Front、双面 = Double（与 DSL double_sided 语义一致）。 */
    if (m.side == 1) {
        pm.double_sided = false;
        pm.side = asset::MaterialSide::Back;
    } else if (m.double_sided || m.side == 2) {
        pm.double_sided = true;
        pm.side = asset::MaterialSide::Double;
    } else {
        pm.double_sided = false;
        pm.side = asset::MaterialSide::Front;
    }
    pm.shading_model = static_cast<asset::MaterialShadingModel>(std::clamp(m.shading_model, 0, 9));
    pm.clearcoat = m.clearcoat;
    pm.clearcoat_roughness = m.clearcoat_roughness;
    pm.transmission_factor = m.transmission_factor;
    pm.ior = m.ior;
    pm.env_intensity = m.env_intensity;
    pm.normal_scale = m.normal_scale;
    pm.occlusion_strength = m.occlusion_strength;
    pm.opacity = 1.0F;                   /* DSL 的 alpha 在 base_color.a；opacity 不再额外乘 */
    pm.uv_scale = math::Vec2{ m.uv_scale[0], m.uv_scale[1] };
    pm.uv_offset = math::Vec2{ m.uv_offset[0], m.uv_offset[1] };
    pm.base_color_texture = resolve_model_texture(base_dir, m.base_color_texture);
    pm.metallic_roughness_texture = resolve_model_texture(base_dir, m.metallic_roughness_texture);
    pm.normal_texture = resolve_model_texture(base_dir, m.normal_texture);
    pm.occlusion_texture = resolve_model_texture(base_dir, m.occlusion_texture);
    pm.emissive_texture = resolve_model_texture(base_dir, m.emissive_texture);
    pm.matcap_texture = resolve_model_texture(base_dir, m.matcap_texture);
}

/* 装配期立即解码/上传贴图（与 preload_scene_assets 等价），避免提取帧内做 IO。
 * base/emissive/matcap 走 sRGB；MR/AO/normal 走线性 mip 链；空串与 rendertexture:// 跳过。 */
void preload_model_textures(Engine& eng, const asset::PbrMaterial& pm) {
    auto srgb = [&](const std::string& ref) {
        if (!ref.empty() && ref.rfind("rendertexture://", 0) != 0) eng.load_texture_srgb(ref);
    };
    auto linear = [&](const std::string& ref) {
        if (!ref.empty() && ref.rfind("rendertexture://", 0) != 0) eng.load_texture_mips(ref);
    };
    srgb(pm.base_color_texture);
    linear(pm.metallic_roughness_texture);
    linear(pm.occlusion_texture);
    linear(pm.normal_texture);
    srgb(pm.emissive_texture);
    srgb(pm.matcap_texture);
}

}  // namespace

int32_t Engine::model_load_from_file(const std::string& path, const std::string& params,
                                     std::string& error) {
    error.clear();
    if (path.empty()) return model_fail(*this, error, "model.load: missing path");
    const std::string active_base = active_instance ? active_instance->base : std::string();
    const std::string vfs_path = vfs_join(active_base, path);
    if (vfs_path.empty()) return model_fail(*this, error, "model.load: invalid path '" + path + "'");
    std::vector<uint8_t> bytes;
    if (!read_vfs_file(vfs_path, bytes))
        return model_fail(*this, error, vfs_path + ": failed to read model source");
    /* name = 文件名去扩展名（缺省 "model"）；base_dir = 模型所在 VFS 目录（贴图相对基准）。 */
    std::string file = vfs_path;
    const size_t slash = file.find_last_of('/');
    if (slash != std::string::npos) file = file.substr(slash + 1);
    std::string name = file;
    const size_t dot = name.find_last_of('.');
    if (dot != std::string::npos) name.resize(dot);
    if (name.empty()) name = "model";
    const std::string base_dir = vfs_dirname(vfs_path);
    const std::string source((const char*)bytes.data(), bytes.size());
    const int32_t handle =
        compile_and_register(*this, source, name, base_dir, params, vfs_path, error);
    if (handle < 0) return handle;
    const ModelRuntime& rt = model_registry.at(handle);
    std::print("runtime: model loaded handle={} '{}' from '{}' parts={} groups={} materials={}\n",
               handle, name, vfs_path, rt.asset.parts.size(), rt.asset.groups.size(),
               rt.asset.materials.size());
    return handle;
}

int32_t Engine::model_compile_source(const std::string& source, const std::string& name,
                                     const std::string& base_dir_arg, const std::string& params,
                                     std::string& error) {
    error.clear();
    const std::string model_name = name.empty() ? std::string("model") : name;
    /* base_dir 是相对当前脚本实例基准的目录；空串 = 当前基准本身（编译缺省值）。 */
    const std::string active_base = active_instance ? active_instance->base : std::string();
    std::string base_dir = base_dir_arg.empty() ? active_base : vfs_join(active_base, base_dir_arg);
    if (!base_dir.empty() && base_dir.back() != '/') base_dir += '/';
    const int32_t handle =
        compile_and_register(*this, source, model_name, base_dir, params, model_name, error);
    if (handle < 0) return handle;
    const ModelRuntime& rt = model_registry.at(handle);
    std::print("runtime: model compiled handle={} '{}' parts={} groups={} materials={}\n",
               handle, model_name, rt.asset.parts.size(), rt.asset.groups.size(),
               rt.asset.materials.size());
    return handle;
}

int32_t Engine::model_instantiate(int32_t handle, int32_t parent, float x, float y, float z,
                                  std::string& error) {
    error.clear();
    auto it = model_registry.find(handle);
    if (it == model_registry.end())
        return model_fail(*this, error,
                          "model.instantiate: unknown model handle " + std::to_string(handle));
    if (!scene) return model_fail(*this, error, "model.instantiate: no active scene");
    if (parent >= 0 && !scene->at(parent))
        return model_fail(*this, error,
                          "model.instantiate: parent entity " + std::to_string(parent) + " not found");
    if (!rapi || !rself || !rapi->create_mesh)
        return model_fail(*this, error, "model.instantiate: renderer not ready (no create_mesh)");

    prune_stale_model_state(*this);
    ModelRuntime& rt = it->second;
    const mdl::ModelAsset& asset = rt.asset;
    const size_t nparts = asset.parts.size();
    if (rt.mesh_handles.size() != nparts)
        return model_fail(*this, error, "model.instantiate: internal mesh handle table mismatch");

    /* ---- 预检 1：资产结构（分组父先子、叶的材质/分组引用）---- */
    std::unordered_set<std::string> group_paths;
    group_paths.reserve(asset.groups.size());
    for (const mdl::Group& g : asset.groups) {
        if (!g.parent.empty() && !group_paths.count(g.parent))
            return model_fail(*this, error, "model.instantiate: group '" + g.path +
                                                "' has unknown parent '" + g.parent + "'");
        if (!group_paths.insert(g.path).second)
            return model_fail(*this, error, "model.instantiate: duplicate group path '" + g.path + "'");
    }
    for (const mdl::Part& p : asset.parts) {
        if (p.material < 0 || (size_t)p.material >= asset.materials.size())
            return model_fail(*this, error,
                              "model.instantiate: bucket '" + p.name + "' has invalid material index");
        if (!p.group.empty() && !group_paths.count(p.group))
            return model_fail(*this, error,
                              "model.instantiate: bucket '" + p.name + "' has unknown group '" + p.group + "'");
    }

    /* ---- 预检 2：待上传桶的几何合法性 + 场景句柄/字节预算（失败不上传任何 GPU 资源）---- */
    size_t missing = 0;
    uint64_t missing_bytes = 0;
    for (size_t i = 0; i < nparts; ++i) {
        if (rt.mesh_handles[i] >= 0) continue;
        const mdl::Part& p = asset.parts[i];
        RuntimeMeshUploadInfo info;
        const char* verr = nullptr;
        if (!validate_mesh_upload(reinterpret_cast<const uint8_t*>(p.vertices.data()),
                                  p.vertices.size() * sizeof(float),
                                  reinterpret_cast<const uint8_t*>(p.indices.data()),
                                  p.indices.size() * sizeof(uint32_t), &info, &verr))
            return model_fail(*this, error, "model.instantiate: bucket '" + p.name + "' invalid mesh: " +
                                                (verr ? verr : "invalid"));
        ++missing;
        missing_bytes += (uint64_t)p.vertices.size() * sizeof(float) +
                         (uint64_t)p.indices.size() * sizeof(uint32_t);
    }
    if (uploaded_meshes.size() + missing > kMeshUploadMaxHandles)
        return model_fail(*this, error, "model.instantiate: runtime mesh handle limit exceeded (" +
                                            std::to_string(kMeshUploadMaxHandles) + ")");
    uint64_t used_bytes = 0;
    for (const auto& entry : uploaded_meshes) used_bytes += entry.second.bytes;
    if (used_bytes + missing_bytes > kMeshUploadMaxTotalBytes)
        return model_fail(*this, error, "model.instantiate: runtime mesh byte budget exceeded (512 MiB/scene)");

    /* ---- 上传缺失网格（已上传桶保留；中途失败时已上传部分留在模型上供重试）---- */
    for (size_t i = 0; i < nparts; ++i) {
        if (rt.mesh_handles[i] >= 0) continue;
        const mdl::Part& p = asset.parts[i];
        const int32_t mh = upload_runtime_mesh(
            reinterpret_cast<const uint8_t*>(p.vertices.data()), p.vertices.size() * sizeof(float),
            reinterpret_cast<const uint8_t*>(p.indices.data()), p.indices.size() * sizeof(uint32_t));
        if (mh < 0)
            return model_fail(*this, error,
                              "model.instantiate: upload failed for bucket '" + p.name + "'");
        rt.mesh_handles[i] = mh;
    }
    rt.uploaded = true;

    /* ---- 建节点（root → groups → leaves）；任一步失败回滚整棵子树 ---- */
    const int owner_fallback = active_instance ? active_instance->id : 0;
    int owner = owner_fallback;
    if (parent >= 0) {
        auto oit = entity_instance.find(parent);
        if (oit != entity_instance.end()) owner = oit->second;
    }
    int32_t root = -1;
    std::vector<int32_t> created;
    created.reserve(1 + asset.groups.size() + nparts);
    auto fail_created = [&](const std::string& msg) -> int32_t {
        for (int32_t id : created) model_entity_root.erase(id);
        if (root >= 0) scene->remove(root);   /* 删除整棵子树并清理 entity_instance / node_events */
        return model_fail(*this, error, msg);
    };

    root = scene->spawn();
    if (root < 0) return fail_created("model.instantiate: spawn root failed");
    created.push_back(root);
    {
        SceneNode* rn = scene->at(root);
        if (!rn) return fail_created("model.instantiate: root node missing after spawn");
        rn->name = asset.name;
        scene->attach(root, parent < 0 ? -1 : parent);
        entity_instance[root] = owner;
        attach_component(*this, root, "scene.Transform3D");
        rn = scene->at(root);
        auto* rtf = rn ? component<scene::Transform3D>(*rn) : nullptr;
        if (!rtf) return fail_created("model.instantiate: root scene.Transform3D attach failed");
        rtf->local = math::Transform3D{};
        rtf->local.position = math::Vec3{ x, y, z };
        rtf->local.rotation = math::Vec3{ 0.0F, 0.0F, 0.0F };
        rtf->local.scale = math::Vec3{ 1.0F, 1.0F, 1.0F };
        rtf->world_dirty = 1;
        model_entity_root[root] = root;
    }

    /* 分组：asset.groups 父先子 → 父节点必定已建；本地位置 = 相对父枢轴偏移。 */
    std::unordered_map<std::string, int32_t> group_entities;
    group_entities.reserve(asset.groups.size());
    for (const mdl::Group& g : asset.groups) {
        int32_t gp = root;
        if (!g.parent.empty()) {
            auto git = group_entities.find(g.parent);
            if (git == group_entities.end())
                return fail_created("model.instantiate: group '" + g.path + "' parent missing");
            gp = git->second;
        }
        const int32_t gid = scene->spawn();
        if (gid < 0) return fail_created("model.instantiate: spawn group '" + g.path + "' failed");
        created.push_back(gid);
        SceneNode* gn = scene->at(gid);
        if (!gn) return fail_created("model.instantiate: group node missing after spawn");
        gn->name = g.name.empty() ? g.path : g.name;
        scene->attach(gid, gp);
        entity_instance[gid] = owner;
        attach_component(*this, gid, "scene.Transform3D");
        gn = scene->at(gid);
        auto* gtf = gn ? component<scene::Transform3D>(*gn) : nullptr;
        if (!gtf) return fail_created("model.instantiate: group '" + g.path + "' Transform3D attach failed");
        gtf->local = math::Transform3D{};
        gtf->local.position = math::Vec3{ g.local_position[0], g.local_position[1], g.local_position[2] };
        gtf->local.rotation = math::Vec3{ 0.0F, 0.0F, 0.0F };
        gtf->local.scale = math::Vec3{ 1.0F, 1.0F, 1.0F };
        gtf->world_dirty = 1;
        group_entities.emplace(g.path, gid);
        model_entity_root[gid] = root;
    }

    /* 叶节点：一个网格桶 = 一个 MeshRenderer + 同节点 PbrMaterial；变换恒为 identity。 */
    std::vector<int32_t> part_entities;
    part_entities.reserve(nparts);
    for (size_t i = 0; i < nparts; ++i) {
        const mdl::Part& p = asset.parts[i];
        int32_t lp = root;
        if (!p.group.empty()) {
            auto git = group_entities.find(p.group);
            if (git == group_entities.end())
                return fail_created("model.instantiate: bucket '" + p.name + "' group missing");
            lp = git->second;
        }
        const int32_t eid = scene->spawn();
        if (eid < 0) return fail_created("model.instantiate: spawn part '" + p.name + "' failed");
        created.push_back(eid);
        SceneNode* ln = scene->at(eid);
        if (!ln) return fail_created("model.instantiate: part node missing after spawn");
        const mdl::Material& mat = asset.materials[(size_t)p.material];
        ln->name = !p.node_name.empty() ? p.node_name : (!mat.name.empty() ? mat.name : p.name);
        scene->attach(eid, lp);
        entity_instance[eid] = owner;
        attach_component(*this, eid, "scene.Transform3D");
        attach_component(*this, eid, "render.MeshRenderer");
        attach_component(*this, eid, "asset.PbrMaterial");
        ln = scene->at(eid);
        if (!ln) return fail_created("model.instantiate: part '" + p.name + "' vanished while building");
        auto* ltf = component<scene::Transform3D>(*ln);
        auto* lmr = component<render::MeshRenderer>(*ln);
        auto* lpm = component<asset::PbrMaterial>(*ln);
        if (!ltf || !lmr || !lpm)
            return fail_created("model.instantiate: component attach failed for part '" + p.name + "'");
        ltf->local = math::Transform3D{};
        ltf->local.position = math::Vec3{ 0.0F, 0.0F, 0.0F };
        ltf->local.rotation = math::Vec3{ 0.0F, 0.0F, 0.0F };
        ltf->local.scale = math::Vec3{ 1.0F, 1.0F, 1.0F };
        ltf->world_dirty = 1;
        lmr->mesh_path = std::string(kRuntimeMeshPrefix) + std::to_string(rt.mesh_handles[i]);
        apply_model_material(*lpm, mat, asset.base_dir);
        preload_model_textures(*this, *lpm);
        part_entities.push_back(eid);
        model_entity_root[eid] = root;
    }

    /* ---- 发布实例记录 + 首次 3D 时启用 3D 装配（cube_mesh / 相机路径等）---- */
    ModelInstanceRuntime inst;
    inst.model = handle;
    inst.root = root;
    inst.part_entities = std::move(part_entities);
    inst.group_entities = std::move(group_entities);
    model_instances.emplace(root, std::move(inst));
    if (!has_3d) setup_3d();
    model_last_error.clear();
    error.clear();
    /* 每个实例一行诊断：模型句柄 / 根实体 / 分组数 / 网格桶数 / 运行时网格句柄（最多列 8 个）/ 包围盒。 */
    std::string mesh_list;
    for (size_t i = 0; i < rt.mesh_handles.size(); ++i) {
        if (i == 8) { mesh_list += ",..."; break; }
        if (i) mesh_list += ',';
        mesh_list += std::to_string(rt.mesh_handles[i]);
    }
    std::print("runtime: model instantiate handle={} root={} groups={} parts={} mesh_handles=[{}] "
               "bounds=({:.3f},{:.3f},{:.3f})..({:.3f},{:.3f},{:.3f})\n",
               handle, root, asset.groups.size(), nparts, mesh_list,
               (double)asset.bounds_min[0], (double)asset.bounds_min[1], (double)asset.bounds_min[2],
               (double)asset.bounds_max[0], (double)asset.bounds_max[1], (double)asset.bounds_max[2]);
    return root;
}

bool Engine::model_release(int32_t handle, std::string& error) {
    error.clear();
    auto it = model_registry.find(handle);
    if (it == model_registry.end()) {
        model_fail(*this, error, "model.release: unknown model handle " + std::to_string(handle));
        return false;
    }
    prune_stale_model_state(*this);
    for (const auto& [root, inst] : model_instances) {
        if (inst.model != handle) continue;
        model_fail(*this, error, "model.release: model handle " + std::to_string(handle) +
                                     " still has live instance root " + std::to_string(root));
        return false;
    }
    ModelRuntime& rt = it->second;
    /* 销毁本模型上传的运行时网格（与 host.mesh_upload 同一张表/统计；句柄不回退）。 */
    for (int32_t mh : rt.mesh_handles) {
        if (mh < 0) continue;
        auto um = uploaded_meshes.find(mh);
        if (um == uploaded_meshes.end()) continue;
        if (rapi && rself && rapi->destroy_mesh && um->second.mesh >= 0)
            rapi->destroy_mesh(rself, um->second.mesh);
        mesh_stats.erase(um->second.mesh);
        uploaded_meshes.erase(um);
    }
    model_registry.erase(it);
    model_last_error.clear();
    error.clear();
    return true;
}

}  // namespace maque::rt
