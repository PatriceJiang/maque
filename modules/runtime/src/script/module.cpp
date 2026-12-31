/* 脚本 · 包/模块 VM（docs/34 P0）：每 Engine 一个 JS VM，每挂载点一个实例
 *
 * 从 runtime.cpp 拆出（plans/25 第 1 阶段，纯搬运）：实现与顺序不变。 */
#include "../runtime_engine.h"

namespace maque::rt {

/* ---- docs/34 P0：包 / 模块 / 实例（Engine 级单 JS VM）---- */

std::string normalize_module_rel(const std::string& in) {
    std::string out;
    size_t i = 0;
    while (i <= in.size()) {
        size_t j = in.find_first_of("/\\", i);
        if (j == std::string::npos) j = in.size();
        const std::string seg = in.substr(i, j - i);
        if (seg.empty() || seg == ".") {
            /* skip */
        } else if (seg == "..") {
            const size_t p = out.rfind('/');
            out = (p == std::string::npos) ? std::string() : out.substr(0, p);
        } else if (seg.find(':') != std::string::npos) {
            return {};   /* 拦截 Windows 盘符 / 非法段 */
        } else {
            if (!out.empty()) out += '/';
            out += seg;
        }
        i = j + 1;
    }
    return out;
}

static bool is_remote_url(const std::string& s) {
    return s.rfind("http://", 0) == 0 || s.rfind("https://", 0) == 0;
}

static bool parse_package_manifest(const std::string& text, ModulePackage& next) {
    mq_json* dom = mq_json_parse(text.c_str(), text.size());
    if (!dom) return false;
    const char* id = mq_json_str(mq_json_get(dom, "id"), "");
    const char* ver = mq_json_str(mq_json_get(dom, "version"), "0");
    /* backends 缺省 = 可尝试任意后端；声明后至少要有一个当前构建支持的语言
     *（js/lua/native）。旧逻辑只认 js，会让 native-only 包静默不激活。 */
    bool has_backend = true;
    const mq_json* backends = mq_json_get(dom, "backends");
    if (backends && mq_json_len(backends) > 0) {
        has_backend = false;
        for (uint32_t i = 0; i < mq_json_len(backends); ++i) {
            const char* b = mq_json_str(mq_json_at(backends, i), "");
            if (std::strcmp(b, "js") == 0 || std::strcmp(b, "lua") == 0 ||
                std::strcmp(b, "native") == 0)
                has_backend = true;
        }
    }
    if (id && *id && has_backend) {
        next.active = true;
        next.id = id;
        next.version = ver;
        next.key = next.id + "@" + next.version;
    }
    mq_json_free(dom);
    return true;
}

static const char* module_read_cb(void* user, const char* key, size_t* out_len) {
    auto* eng = static_cast<Engine*>(user);
    if (out_len) *out_len = 0;
    if (!eng || !key) return nullptr;
    const std::string prefix = eng->module_pkg.key + "/";
    if (std::strncmp(key, prefix.c_str(), prefix.size()) != 0) return nullptr;
    const std::string rel = std::string(key + prefix.size());
    if (rel.empty() || rel.find("..") != std::string::npos || rel.find('\\') != std::string::npos ||
        rel.find(':') != std::string::npos) return nullptr;
    if (eng->module_pkg.root_dir.rfind("asset://", 0) == 0 || is_remote_url(eng->module_pkg.root_dir)) {
        const std::string path =
            (is_remote_url(eng->module_pkg.root_dir) && eng->module_pkg.root_dir == eng->scn_dir)
                ? ("/" + rel)
                : (eng->module_pkg.root_dir + rel);
        void* d = nullptr; size_t n = 0;
        if (mq_vfs_read(eng->vfs, path.c_str(), &d, &n) != MQ_VFS_OK || !d) return nullptr;
        eng->module_src_pool.emplace_back((char*)d, (char*)d + n);
        mq_vfs_free(d);
        if (out_len) *out_len = eng->module_src_pool.back().size();
        return eng->module_src_pool.back().c_str();
    }
    std::ifstream f(std::filesystem::path(eng->module_pkg.root_dir) / rel, std::ios::binary);
    if (!f) return nullptr;
    eng->module_src_pool.emplace_back((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (out_len) *out_len = eng->module_src_pool.back().size();
    return eng->module_src_pool.back().c_str();
}

static const char* module_resolve_cb(void* user, const char* importer, const char* spec) {
    auto* eng = static_cast<Engine*>(user);
    if (!eng || !importer || !spec) return nullptr;
    const std::string s = spec;
    if (s.rfind("./", 0) != 0 && s.rfind("../", 0) != 0) return nullptr;  // P0：只允许包内相对导入
    const std::string base = importer;
    const size_t slash = base.rfind('/');
    const std::string dir = slash == std::string::npos ? std::string() : base.substr(0, slash);
    const std::string joined = dir + "/" + s;
    eng->module_resolved_pool.push_back(normalize_module_rel(joined));
    const std::string& resolved = eng->module_resolved_pool.back();
    const std::string prefix = eng->module_pkg.key + "/";
    if (resolved.rfind(prefix, 0) != 0) return nullptr;                    // 不得越出包根
    return resolved.c_str();
}

bool Engine::detect_package() {
    ModulePackage next;
    const bool remote = is_remote_url(scn_dir);
    std::filesystem::path root;
    /* 远程 HTTP(S) 场景：scn_dir = "http://host[:port]/.../sub/"，经 VFS 向上探测 maque.package.json，
     * 最多退到 origin 根 "/"，否则 ESM 包会退化为普通脚本 eval 导致 import 报 SyntaxError。 */
    if (remote) {
        const size_t scheme_end = scn_dir.find("://");
        const size_t origin_slash = (scheme_end == std::string::npos)
            ? std::string::npos : scn_dir.find('/', scheme_end + 3);
        const size_t min_len = (origin_slash == std::string::npos) ? scn_dir.size() : (origin_slash + 1);
        std::string dir = scn_dir;
        for (int depth = 0; depth < 12; ++depth) {
            const std::string manifest = (dir == scn_dir) ? std::string("/maque.package.json")
                                                          : (dir + "maque.package.json");
            void* md = nullptr; size_t mn = 0;
            if (mq_vfs_read(vfs, manifest.c_str(), &md, &mn) == MQ_VFS_OK && md && mn > 0) {
                std::string text((char*)md, mn);
                mq_vfs_free(md);
                if (!parse_package_manifest(text, next)) {
                    std::print(stderr, "runtime: bad package manifest '{}'\n", manifest);
                } else if (next.active) {
                    next.root_dir = dir;
                    std::string rel = (scn_dir.size() >= dir.size()) ? scn_dir.substr(dir.size()) : std::string();
                    while (!rel.empty() && rel.front() == '/') rel.erase(rel.begin());
                    while (!rel.empty() && rel.back() == '/') rel.pop_back();
                    if (rel == ".") rel.clear();
                    next.scene_rel = rel;
                }
                break;
            }
            if (md) mq_vfs_free(md);
            if (dir.size() <= min_len) break;
            std::string t = dir;
            while (!t.empty() && t.back() == '/') t.pop_back();
            const size_t slash = t.rfind('/');
            if (slash == std::string::npos || slash + 1 < min_len) break;
            dir = t.substr(0, slash + 1);
        }
    }
    /* Android/APK 场景：scn_dir = "asset://td/"，不是宿主文件系统路径。
     * 包清单位于 VFS 的 asset://.../maque.package.json；用 VFS 向上找，
     * 否则会误走"每脚本 VM"路径，把 ESM 脚本当普通脚本 eval → script eval failed。 */
    if (!remote && scn_dir.rfind("asset://", 0) == 0) {
        std::string dir = scn_dir;
        for (int depth = 0; depth < 12; ++depth) {
            const std::string manifest = dir + "maque.package.json";
            void* md = nullptr; size_t mn = 0;
            if (mq_vfs_read(vfs, manifest.c_str(), &md, &mn) == MQ_VFS_OK && md && mn > 0) {
                std::string text((char*)md, mn);
                mq_vfs_free(md);
                if (!parse_package_manifest(text, next)) {
                    std::print(stderr, "runtime: bad package manifest '{}'\n", manifest);
                } else if (next.active) {
                    next.root_dir = dir;
                    /* scene 相对包根：asset://pkg/sub/ → sub */
                    std::string rel = scn_dir.substr(strlen("asset://"));
                    std::string root_rel = dir.substr(strlen("asset://"));
                    if (rel.rfind(root_rel, 0) == 0) rel = rel.substr(root_rel.size());
                    while (!rel.empty() && rel.front() == '/') rel.erase(rel.begin());
                    while (!rel.empty() && rel.back() == '/') rel.pop_back();
                    if (rel == ".") rel.clear();
                    next.scene_rel = rel;
                }
                break;
            }
            if (md) mq_vfs_free(md);
            /* 去掉末尾一段：asset://a/b/ → asset://a/；asset://a/ → asset:// */
            if (dir.size() <= 8) break;
            std::string t = dir;
            while (!t.empty() && t.back() == '/') t.pop_back();
            const size_t slash = t.rfind('/');
            if (slash == std::string::npos || slash + 1 < 8) break;
            dir = t.substr(0, slash + 1);
        }
    }
    if (!remote && next.active == false && !scn_dir.empty() && scn_dir.rfind("asset://", 0) != 0) {
        const std::filesystem::path scene_abs =
            std::filesystem::absolute(std::filesystem::path(scn_dir)).lexically_normal();
        std::filesystem::path dir = scene_abs;
        for (int depth = 0; depth < 12; ++depth) {
            std::error_code ec;
            if (std::filesystem::exists(dir / "maque.package.json", ec) && !ec) { root = dir; break; }
            const std::filesystem::path parent = dir.parent_path();
            if (parent.empty() || parent == dir) break;
            dir = parent;
        }
        if (!root.empty()) {
            const std::filesystem::path manifest = root / "maque.package.json";
            std::ifstream f(manifest, std::ios::binary);
            std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            if (parse_package_manifest(text, next)) {
                if (next.active) {
                    next.root_dir = root.generic_string();
                    std::error_code ec;
                    const std::filesystem::path rel = std::filesystem::relative(scene_abs, root, ec);
                    next.scene_rel = ec ? std::string() : rel.generic_string();
                    if (next.scene_rel == ".") next.scene_rel.clear();
                }
            } else {
                std::print(stderr, "runtime: bad package manifest '{}'\n", manifest.string());
            }
        }
    }
    if (next.active) {
        std::print("runtime: package '{}' (root '{}', scene '{}')\n",
                   next.key, next.root_dir, next.scene_rel);
    }
    /* 切到另一个包才换掉常驻脚本；切到无清单场景时保持旧行为（不声明 = 保持）。 */
    if (module_pkg.active && next.active &&
        (next.key != module_pkg.key || next.root_dir != module_pkg.root_dir)) {
        unload_global();
        unload_overlay();
        shutdown_module_vm();
        module_src_pool.clear();
        module_resolved_pool.clear();
    }
    module_pkg = next;
    return module_pkg.active;
}

bool Engine::ensure_module_vm() {
    if (module_vm) return true;
    module_vm = mq_script_vm_create_lang("js");
    if (!module_vm) {
        scene_last_error = "js backend unavailable";
        std::print(stderr, "runtime: package scripts need the js backend\n");
        return false;
    }
    mq_script_set_rng(module_vm, [](void* u) -> uint32_t { return static_cast<Engine*>(u)->next_rng(); }, this);
    mq_bind_generated(module_vm, this);
    bind_components(module_vm);
    mq_script_vm_set_module_loader(module_vm, module_resolve_cb, module_read_cb, this);
    install_message_shim(module_vm, "js");
    std::print("runtime: package script VM ready (one js VM per engine)\n");
    return true;
}

void Engine::destroy_module_instances(SceneInstanceRuntime& inst) {
    for (auto* ci : inst.module_instances) mq_script_instance_destroy(ci);
    inst.module_instances.clear();
    inst.module_keys.clear();
}

int Engine::call_module_event(mq_script_instance* instance, const char* name,
                              double a, double b, double c, const char* text) {
    if (!instance || !name) return 0;
    if (!mq_script_instance_has(instance, name)) return 0;
    int nnum = 3;
    bool with_text = false;
    const std::string n = name;
    if (n == "on_start" || n == "on_destroy") nnum = 0;
    else if (n == "update") nnum = 1;
    else if (n == "on_text") { nnum = 1; with_text = true; }
    else if (n == "on_key_down" || n == "on_key_up") nnum = 2;
    const double nums[3] = { a, b, c };
    mq_script_instance* prev = active_script_instance;
    active_script_instance = instance;
    const int rc = mq_script_instance_call(instance, name, nnum, nums, with_text ? text : nullptr, nullptr);
    active_script_instance = prev;
    if (rc == 2) ++module_errors;
    return 1;
}

bool Engine::load_module_scripts(SceneInstanceRuntime& inst, const std::vector<std::string>& rels, bool is_root) {
    if (!ensure_module_vm()) return false;
    destroy_module_instances(inst);
    inst.scripts = rels;
    inst.script_hashes.clear();
    for (const std::string& rel : rels) {
        const std::string vpath = vfs_join(inst.base, rel);
        std::string relpath = (vpath.size() > 1 && vpath[0] == '/') ? vpath.substr(1) : vpath;
        if (!module_pkg.scene_rel.empty()) relpath = module_pkg.scene_rel + "/" + relpath;
        relpath = normalize_module_rel(relpath);
        const std::string key = module_pkg.key + "/" + relpath;
        mq_script_module* module = mq_script_module_load_esm(module_vm, key.c_str());
        if (!module) {
            inst.error = "module load failed: " + key;
            scene_last_error = inst.error;
            destroy_module_instances(inst);
            return false;
        }
        mq_script_instance* ci = mq_script_module_instantiate(
            module, -1, inst.id, inst.params.c_str(), module_pkg.key.c_str());
        if (!ci) {
            inst.error = "module instantiate failed: " + key;
            scene_last_error = inst.error;
            destroy_module_instances(inst);
            return false;
        }
        inst.module_instances.push_back(ci);
        inst.module_keys.push_back(key);
        inst.script_hashes.push_back(0);
    }
    if (is_root) {
        script_paths = rels;
        script_hashes = inst.script_hashes;
        script_path = rels.empty() ? std::string() : rels[0];
        script_hash = 0;
        bus = nullptr;
        vm = nullptr;
    }
    std::print("runtime: module scripts for instance {} ({} module instance(s), package '{}')\n",
               inst.id, inst.module_instances.size(), module_pkg.key);
    return true;
}

void Engine::shutdown_module_vm() {
    if (!module_vm) return;
    mq_script_vm_destroy(module_vm);
    module_vm = nullptr;
    module_src_pool.clear();
    module_resolved_pool.clear();
}

/* JSON 字符串转义（与 persist 规则一致；runtime 侧轻量实现）。 */
void write_json_string_pub(std::string& out, const std::string& s) {
    out += '"';
    for (char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\t': out += "\\t"; break;
            case '\r': out += "\\r"; break;
            default:
                if ((unsigned char)c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof buf, "\\u%04x", (unsigned)(unsigned char)c);
                    out += buf;
                } else {
                    out += c;
                }
        }
    }
    out += '"';
}

void bump_comp_storage_epoch(Engine& eng) {
    ++eng.comp_storage_epoch;
    if (eng.comp_storage_epoch == 0) eng.comp_storage_epoch = 1;
}

/* 组件 blob 生命周期（关键）：组件含 std::string/容器时，裸字节缓冲**不是有效对象**；
 * 必须显式构造（默认构造 = 反射默认值）后再反序列化，覆盖前显式析构。 */
void destroy_blob(Engine& eng, uint32_t type_id, std::vector<uint8_t>& blob) {
    bump_comp_storage_epoch(eng);
    const mq_type_desc* d = mq_reflect_type_by_id(eng.reflect, type_id);
    if (!d || blob.size() < d->size) { blob.clear(); return; }
    if (d->destroy) {
        /* 直接调用生成析构器 ~T()，完整释放 string/vector/map/optional 及嵌套结构底层堆内存。 */
        d->destroy(blob.data());
    } else if (d->flags & MQ_TYPE_DYNAMIC) {
        /* 外部动态注册且未提供 destroy 时的回退。 */
        for (uint32_t i = 0; i < d->field_count; ++i) {
            const mq_field_desc* f = &d->fields[i];
            if (f->kind == MQ_TK_STRING) {
                reinterpret_cast<std::string*>(blob.data() + f->offset)->~basic_string();
            } else if (f->kind == MQ_TK_ARRAY_DYN && f->container_clear) {
                f->container_clear(blob.data() + f->offset);
            }
        }
    }
    blob.clear();
}

/* 默认构造组件 blob（走"空 JSON"反序列化，schema 默认值生效）。 */
void construct_blob(Engine& eng, const mq_type_desc* d, std::vector<uint8_t>& blob) {
    (void)eng;
    blob.assign(d->size, 0);
    /* 默认构造由描述符提供（codegen 生成 init_defaults → placement-new 生成的 C++ 类型）：
     *   · 应用 schema 里的字段默认值（此前零填充不会应用默认值 —— 曾导致 RichText 颜色全透明等）；
     *   · 正确构造 string / vector 等动态成员（零填充缓冲不是合法对象）。 */
    if (d->init_defaults) {
        d->init_defaults(blob.data());
    } else if (d->flags & MQ_TYPE_DYNAMIC) {
        for (uint32_t i = 0; i < d->field_count; ++i) {
            const mq_field_desc* f = &d->fields[i];
            if (f->kind == MQ_TK_STRING) new (blob.data() + f->offset) std::string();
            else if (f->kind == MQ_TK_ARRAY_DYN && f->container_clear) f->container_clear(blob.data() + f->offset);
        }
    }
}

/* 组件挂载：由**描述符**构造默认实例（schema 默认值生效）→ 引擎不硬编码组件类型。 */
void attach_component(Engine& eng, int idx, const char* type_name) {
    SceneNode* e = eng.scene->at(idx);
    const mq_type_desc* d = mq_reflect_type_by_name(eng.reflect, type_name);
    if (!e || !d) return;
    eng.note_component(d);
    ComponentSlot& slot = component_slot(*e, d);
    if (!slot.bytes.empty()) destroy_blob(eng, d->type_id, slot.bytes);
    construct_blob(eng, d, slot.bytes);   // 含动态成员（string/vector）的合法构造 + schema 默认值
}

}  // namespace maque::rt
