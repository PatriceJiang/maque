/* 脚本 API · 运行时模型（docs/40）：namespace model，声明由 schema/runtime/model.yaml 生成。
 *
 * 重活（读取/编译/上传/建节点/释放）在 Engine::model_*（src/model/model_runtime.cpp）；
 * 这里的查询直接读 Engine 的模型状态表，**不**改 model_last_error。
 * 模型句柄与实例都是场景作用域：切场景/重载后旧句柄失效（registry 清空，编号不回退）。 */
#include "../runtime_engine.h"

using namespace maque::rt;

namespace {

/* float 脚本编号 → int32：NaN/越界返回 INT32_MIN（不会别名到任何合法 id）。截断取整。 */
int32_t as_i32(float v) {
    if (!(v >= -2147483648.0F && v < 2147483648.0F)) return -2147483647 - 1;
    return static_cast<int32_t>(v);
}

/* 字符串返回值放进 Engine 的复用缓冲：生成绑定会立即复制（与 storage::* 一致）。 */
const char* set_ret(Engine* e, std::string s) {
    e->script_ret = std::move(s);
    return e->script_ret.c_str();
}

/* 有效模型句柄（>=1 且仍在当前场景 registry 中）。 */
const ModelRuntime* find_model(Engine* e, int32_t handle) {
    if (handle <= 0) return nullptr;
    auto it = e->model_registry.find(handle);
    return it == e->model_registry.end() ? nullptr : &it->second;
}

/* root 仍是存活的模型实例根（根实体存在 + 实例记录一致）。 */
const ModelInstanceRuntime* live_instance(Engine* e, int32_t root) {
    if (!e->scene || !e->scene->at(root)) return nullptr;
    auto it = e->model_instances.find(root);
    if (it == e->model_instances.end() || it->second.root != root) return nullptr;
    return &it->second;
}

/* 任意模型节点（根/分组/叶）→ 所属实例根；节点或根已销毁、或不属于模型实例 → -1。 */
int32_t live_instance_root(Engine* e, int32_t entity) {
    if (!e->scene || !e->scene->at(entity)) return -1;
    auto it = e->model_entity_root.find(entity);
    if (it == e->model_entity_root.end()) return -1;
    const int32_t root = it->second;
    return live_instance(e, root) ? root : -1;
}

}  // namespace

namespace model {

float load(void* ctx, const char* path, const char* params) {
    auto* e = (Engine*)ctx;
    std::string err;
    return (float)e->model_load_from_file(path ? path : "", params ? params : "", err);
}

float compile(void* ctx, const char* source, const char* base_dir, const char* params) {
    auto* e = (Engine*)ctx;
    std::string err;
    return (float)e->model_compile_source(source ? source : "", "model",
                                          base_dir ? base_dir : "", params ? params : "", err);
}

float instantiate(void* ctx, float model, float parent, float x, float y, float z) {
    auto* e = (Engine*)ctx;
    std::string err;
    return (float)e->model_instantiate(as_i32(model), as_i32(parent), x, y, z, err);
}

float release(void* ctx, float model) {
    auto* e = (Engine*)ctx;
    std::string err;
    return e->model_release(as_i32(model), err) ? 1.0F : 0.0F;
}

float valid(void* ctx, float model) {
    auto* e = (Engine*)ctx;
    return find_model(e, as_i32(model)) ? 1.0F : 0.0F;
}

const char* last_error(void* ctx) {
    auto* e = (Engine*)ctx;
    return set_ret(e, e->model_last_error);
}

float part_count(void* ctx, float model) {
    auto* e = (Engine*)ctx;
    const ModelRuntime* rt = find_model(e, as_i32(model));
    return rt ? (float)rt->asset.parts.size() : 0.0F;
}

const char* part_name(void* ctx, float model, float index) {
    auto* e = (Engine*)ctx;
    const ModelRuntime* rt = find_model(e, as_i32(model));
    const int32_t idx = as_i32(index);
    if (!rt || idx < 0 || (size_t)idx >= rt->asset.parts.size()) return set_ret(e, "");
    return set_ret(e, rt->asset.parts[(size_t)idx].name);
}

const char* part_material(void* ctx, float model, float index) {
    auto* e = (Engine*)ctx;
    const ModelRuntime* rt = find_model(e, as_i32(model));
    const int32_t idx = as_i32(index);
    if (!rt || idx < 0 || (size_t)idx >= rt->asset.parts.size()) return set_ret(e, "");
    const mdl::Part& p = rt->asset.parts[(size_t)idx];
    if (p.material < 0 || (size_t)p.material >= rt->asset.materials.size()) return set_ret(e, "");
    return set_ret(e, rt->asset.materials[(size_t)p.material].name);
}

float part_index(void* ctx, float model, const char* name) {
    auto* e = (Engine*)ctx;
    const ModelRuntime* rt = find_model(e, as_i32(model));
    if (!rt || !name) return -1.0F;
    for (size_t i = 0; i < rt->asset.parts.size(); ++i)
        if (rt->asset.parts[i].name == name) return (float)i;
    return -1.0F;
}

float material_count(void* ctx, float model) {
    auto* e = (Engine*)ctx;
    const ModelRuntime* rt = find_model(e, as_i32(model));
    return rt ? (float)rt->asset.materials.size() : 0.0F;
}

const char* material_name(void* ctx, float model, float index) {
    auto* e = (Engine*)ctx;
    const ModelRuntime* rt = find_model(e, as_i32(model));
    const int32_t idx = as_i32(index);
    if (!rt || idx < 0 || (size_t)idx >= rt->asset.materials.size()) return set_ret(e, "");
    return set_ret(e, rt->asset.materials[(size_t)idx].name);
}

float instance_part_count(void* ctx, float root) {
    auto* e = (Engine*)ctx;
    const ModelInstanceRuntime* inst = live_instance(e, as_i32(root));
    return inst ? (float)inst->part_entities.size() : 0.0F;
}

float instance_part(void* ctx, float root, float index) {
    auto* e = (Engine*)ctx;
    const ModelInstanceRuntime* inst = live_instance(e, as_i32(root));
    const int32_t idx = as_i32(index);
    if (!inst || idx < 0 || (size_t)idx >= inst->part_entities.size()) return -1.0F;
    const int32_t id = inst->part_entities[(size_t)idx];
    return (e->scene && e->scene->at(id)) ? (float)id : -1.0F;
}

float instance_group(void* ctx, float root, const char* path) {
    auto* e = (Engine*)ctx;
    const int32_t r = as_i32(root);
    const ModelInstanceRuntime* inst = live_instance(e, r);
    if (!inst) return -1.0F;
    if (!path || !*path) return (float)r;            /* 空路径 = 根节点 */
    auto it = inst->group_entities.find(path);
    if (it == inst->group_entities.end()) return -1.0F;
    return (e->scene && e->scene->at(it->second)) ? (float)it->second : -1.0F;
}

float instance_root(void* ctx, float entity) {
    return (float)live_instance_root((Engine*)ctx, as_i32(entity));
}

float instance_model(void* ctx, float root) {
    auto* e = (Engine*)ctx;
    const int32_t r = live_instance_root(e, as_i32(root));
    if (r < 0) return -1.0F;
    const ModelInstanceRuntime* inst = live_instance(e, r);
    return inst ? (float)inst->model : -1.0F;
}

}  // namespace model
