/* Lua 脚本后端（docs/14「统一后端 ABI」的 lua 后端）—— 与 js 后端**同形**：
 *   · 同一套宿主注册接口（register_num/str/ret_str/mixed/multi…）→ DSL 生成的绑定与 runtime
 *     注册的宿主函数在两个后端上完全一致（脚本侧无需为语言写两遍 API）；
 *   · 同一套回调约定：脚本定义全局函数 on_start / update(dt) / on_pointer_down(target,x,y) …
 *   · 命名空间：`hud.score` 这类名字在 Lua 侧落到表 `hud = { score = fn }`（同 JS 的对象）。
 *
 * 沙箱与确定性（docs/10）：
 *   · 只开基础库（base/table/string/math/utf8），**不开** io / os / package / debug / coroutine，
 *     并移除 dofile/loadfile/load/require/collectgarbage → 脚本不能触达外部世界或左右 GC 时机；
 *   · `math.random`/`math.randomseed` 由**引擎 RNG** 接管（与 JS 后端的 Math.random 一致，
 *     同一 seed → 同一序列 → 可回放）；
 *   · GC 停用自动步进，改为**帧边界**固定步数（frame_boundary），避免 GC 时机影响确定性。 */
#include "vm_base.h"
#include "core/tracy/mq_tracy.h"
#include "vm_mem.h"

#if defined(MAQUE_HAVE_LUA)
extern "C" {
#include "lua.h"
#include "lauxlib.h"
#include "lualib.h"
}
#endif

#include <print>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

namespace maque::script::lua {

#if !defined(MAQUE_HAVE_LUA)
/* 未编入 Lua：保持接口存在（调用方据 vm_create 返回 nullptr 判定不可用） */
mq_script_vm* vm_create(void) { return nullptr; }
void vm_destroy(mq_script_vm*) {}
mq_script_module* module_load(mq_script_vm*, const char*, const char*) { return nullptr; }
void module_destroy(mq_script_module*) {}
int module_has(mq_script_module*, const char*) { return 0; }
int module_call(mq_script_module*, const char*, int, const double*, const char*, double*) { return 1; }
mq_script_module* current_module(mq_script_vm*) { return nullptr; }
int eval(mq_script_vm*, const char*, const char*) { return 1; }
int has(mq_script_vm*, const char*) { return 0; }
int call0(mq_script_vm*, const char*, double*) { return 1; }
int call1(mq_script_vm*, const char*, double, double*) { return 1; }
int call2(mq_script_vm*, const char*, double, double, double*) { return 1; }
int call3(mq_script_vm*, const char*, double, double, double, double*) { return 1; }
int call0s(mq_script_vm*, const char*, const char*, double*) { return 1; }
int call1s(mq_script_vm*, const char*, double, const char*, double*) { return 1; }
int call2s(mq_script_vm*, const char*, double, double, const char*, double*) { return 1; }
int last_error(mq_script_vm*, char* out, int cap) { if (out && cap) out[0] = 0; return 1; }
void set_rng(mq_script_vm*, mq_script_rng_fn, void*) {}
void gc(mq_script_vm*) {}
int register_num(mq_script_vm*, const char*, mq_script_num_fn, void*) { return 1; }
int register_str(mq_script_vm*, const char*, mq_script_str_fn, void*) { return 1; }
int register_ret_str(mq_script_vm*, const char*, mq_script_ret_str_fn, void*) { return 1; }
int register_mixed(mq_script_vm*, const char*, mq_script_mixed_fn, void*) { return 1; }
int register_multi(mq_script_vm*, const char*, const char*, mq_script_multi_fn, void*) { return 1; }
int register_multi_ret_str(mq_script_vm*, const char*, const char*, mq_script_multi_ret_str_fn, void*) { return 1; }
int register_value(mq_script_vm*, const char*, const char*, int32_t, const char*, mq_script_multi_fn, void*) { return 1; }
int register_bytes(mq_script_vm*, const char*, const char*, mq_script_bytes_fn, void*) { return 1; }
int register_comp(mq_script_vm*, const char*, const char*, mq_script_comp_fn, void*) { return 1; }
int set_classes(mq_script_vm*, const mq_script_class_desc* const*, uint32_t,
                const mq_script_enum_desc* const*, uint32_t,
                const mq_script_value_ctor_desc*, uint32_t,
                const mq_script_comp_host*) { return 1; }
void frame_boundary(mq_script_vm*) {}

#else  /* MAQUE_HAVE_LUA */

namespace {

struct HostFn {
    enum Kind { Num, Str, RetStr, Mixed, Multi, MultiRetStr, Value, Bytes, Comp } kind = Num;
    mq_script_num_fn     num = nullptr;
    mq_script_str_fn     str = nullptr;
    mq_script_ret_str_fn ret_str = nullptr;
    mq_script_mixed_fn   mixed = nullptr;
    mq_script_multi_fn   multi = nullptr;
    mq_script_multi_ret_str_fn multi_ret_str = nullptr;
    mq_script_bytes_fn bytes = nullptr;
    mq_script_comp_fn  comp = nullptr;
    std::string kinds;                 /* 逐参数 'n' / 's' / 'b' / '2'|'3'|'4'（值类型分量数） */
    int value_count = 0;               /* Value：返回值分量数 */
    std::string value_names;           /* Value：逗号分隔字段名 */
    void* user = nullptr;
};

/* kinds 字符串存活在 map 里（Lua 的 upvalue 只存下标） */
struct LuaVm : mq_script_vm {
    lua_State* L = nullptr;
    std::vector<HostFn> fns;
    mq_script_rng_fn rng = nullptr;
    void* rng_user = nullptr;
    std::string last_error;
    mq_script_module* current_module = nullptr;
    size_t mem_used = 0;
    size_t mem_limit = size_t(256) << 20;
    uint64_t exec_steps = 0;
    uint64_t exec_limit = 20000000ull;
    /* Schema 驱动的组件/结构体元表绑定（按 type_id 懒建） */
    mq_script_comp_host comp_host{};
    std::unordered_map<uint32_t, const mq_script_class_desc*> class_by_id;
    std::unordered_map<uint32_t, const mq_script_enum_desc*>  enum_by_id;
    std::map<std::string, std::map<std::string, const mq_script_enum_desc*>> enums_by_ns;
    std::unordered_map<uint32_t, int> comp_mt_refs;
    std::vector<const mq_script_value_ctor_desc*> value_ctors;
    std::vector<int> value_mt_refs;
};

struct LuaModule : mq_script_module {
    int env_ref = LUA_NOREF;             /* 模块 _ENV 的 registry 强引用 */
};

LuaVm* S(mq_script_vm* vm) { return static_cast<LuaVm*>(vm); }
const LuaVm* S(const mq_script_vm* vm) { return static_cast<const LuaVm*>(vm); }

/* 从 lua_State 取回 VM：extraspace 存 mq_script_vm*（公共指针） */
mq_script_vm* vm_of(lua_State* L) { return *static_cast<mq_script_vm**>(lua_getextraspace(L)); }

int l_math_randomseed_noop(lua_State*) { return 0; }

void lua_timeout_hook(lua_State* L, lua_Debug*) {
    auto* vm = *static_cast<mq_script_vm**>(lua_getextraspace(L));
    if (!vm) return;
    auto* v = S(vm);
    v->exec_steps += 100000u;
    if (v->exec_limit && v->exec_steps > v->exec_limit) {
        luaL_error(L, "script instruction budget exceeded");
    }
}

void* lua_budget_alloc(void* ud, void* ptr, size_t osize, size_t nsize) {
    auto* v = static_cast<LuaVm*>(ud);
    const size_t old_sz = ptr ? osize : 0;
    if (nsize == 0) {
        if (v && v->mem_used >= old_sz) v->mem_used -= old_sz;
#if MQ_TRACY_MEMORY_ENABLED
        maque::script::mem::tracked_free(ptr);
#else
        std::free(ptr);
#endif
        return nullptr;
    }
    if (v && v->mem_limit) {
        const size_t next = (v->mem_used >= old_sz ? v->mem_used - old_sz : 0) + nsize;
        if (next > v->mem_limit) return nullptr;
    }
#if MQ_TRACY_MEMORY_ENABLED
    void* p = ptr ? maque::script::mem::tracked_realloc(ptr, nsize)
                  : maque::script::mem::tracked_malloc(nsize);
#else
    void* p = ptr ? std::realloc(ptr, nsize) : std::malloc(nsize);
#endif
    if (p && v) {
        v->mem_used = (v->mem_used >= old_sz ? v->mem_used - old_sz : 0) + nsize;
    }
    return p;
}

int lua_panic_handler(lua_State* L) {
    const char* msg = lua_tostring(L, -1);
    std::print(stderr, "[script] lua PANIC: {}\n", msg ? msg : "(unknown)");
    return 0;
}

/* ---- 宿主函数 trampoline（与 js 后端的编组规则一致）---- */

/* 取下标对应的 HostFn：upvalue[1] = 函数下标（整数） */
HostFn* host_of(lua_State* L) {
    LuaVm* vm = S(vm_of(L));
    const int idx = (int)lua_tointeger(L, lua_upvalueindex(1));
    if (!vm || idx < 0 || idx >= (int)vm->fns.size()) return nullptr;
    return &vm->fns[(size_t)idx];
}

/* ============================================================================
 * Schema 驱动的组件 / 结构体原生对象绑定（Lua full userdata + 懒建元表）
 * ==========================================================================*/

static const int kCompMtTag = 0;   /* 不可伪造的元表标签地址（只读） */
static const int kValMtTag  = 0;   /* 值类型装箱 userdata 元表标签 */

void push_comp_handle_lua(lua_State* L, LuaVm* vm,
                          int32_t entity_id, uint32_t root_type_id,
                          uint32_t byte_offset, uint32_t type_id,
                          uint64_t epoch, void* ptr, uint32_t read_only = 0);
bool lua_write_struct_from_val(lua_State* L, LuaVm* vm, void* dst,
                               const mq_script_class_desc* cls, int idx, int depth);
void lua_push_struct_snapshot(lua_State* L, LuaVm* vm, const void* src,
                              const mq_script_class_desc* cls, int depth);

ScriptCompHandle* lua_as_comp_handle(lua_State* L, int idx) {
    if (!lua_isuserdata(L, idx) || lua_islightuserdata(L, idx)) return nullptr;
    if (!lua_getmetatable(L, idx)) return nullptr;
    lua_rawgetp(L, -1, &kCompMtTag);
    const bool ok = lua_toboolean(L, -1) != 0;
    lua_pop(L, 2);
    return ok ? static_cast<ScriptCompHandle*>(lua_touserdata(L, idx)) : nullptr;
}

ScriptValueBox* lua_as_value_box(lua_State* L, int idx) {
    if (!lua_isuserdata(L, idx) || lua_islightuserdata(L, idx)) return nullptr;
    if (!lua_getmetatable(L, idx)) return nullptr;
    lua_rawgetp(L, -1, &kValMtTag);
    const bool ok = lua_toboolean(L, -1) != 0;
    lua_pop(L, 2);
    return ok ? static_cast<ScriptValueBox*>(lua_touserdata(L, idx)) : nullptr;
}

int lua_val_field_index(const mq_script_value_ctor_desc* d, const char* k) {
    if (!d || !k) return -1;
    for (uint32_t i = 0; i < d->count && i < 4; ++i) {
        if (d->fields[i] && std::strcmp(d->fields[i], k) == 0) return (int)i;
    }
    return -1;
}

int lua_val_index(lua_State* L) {
    auto* box = static_cast<ScriptValueBox*>(lua_touserdata(L, 1));
    if (!box || !box->desc) { lua_pushnil(L); return 1; }
    if (lua_type(L, 2) == LUA_TNUMBER) {
        const int i = (int)lua_tointeger(L, 2) - 1;
        if (i >= 0 && (uint32_t)i < box->desc->count) { lua_pushnumber(L, box->v[i]); return 1; }
        lua_pushnil(L);
        return 1;
    }
    const int fi = lua_val_field_index(box->desc, lua_tostring(L, 2));
    if (fi >= 0) lua_pushnumber(L, box->v[fi]);
    else lua_pushnil(L);
    return 1;
}

int lua_val_newindex(lua_State* L) {
    auto* box = static_cast<ScriptValueBox*>(lua_touserdata(L, 1));
    if (!box || !box->desc) return 0;
    if (lua_type(L, 2) == LUA_TNUMBER) {
        const int i = (int)lua_tointeger(L, 2) - 1;
        if (i >= 0 && (uint32_t)i < box->desc->count) box->v[i] = lua_tonumber(L, 3);
        return 0;
    }
    const int fi = lua_val_field_index(box->desc, lua_tostring(L, 2));
    if (fi >= 0) box->v[fi] = lua_tonumber(L, 3);
    return 0;
}

int lua_val_tostring(lua_State* L) {
    auto* box = static_cast<ScriptValueBox*>(lua_touserdata(L, 1));
    if (!box || !box->desc) { lua_pushstring(L, "[Value]"); return 1; }
    char buf[128];
    if (box->desc->count == 2)
        std::snprintf(buf, sizeof buf, "%s(%.4g, %.4g)", box->desc->name, box->v[0], box->v[1]);
    else if (box->desc->count == 3)
        std::snprintf(buf, sizeof buf, "%s(%.4g, %.4g, %.4g)", box->desc->name, box->v[0], box->v[1], box->v[2]);
    else
        std::snprintf(buf, sizeof buf, "%s(%.4g, %.4g, %.4g, %.4g)", box->desc->name, box->v[0], box->v[1], box->v[2], box->v[3]);
    lua_pushstring(L, buf);
    return 1;
}

int lua_val_pairs_next(lua_State* L) {
    auto* box = static_cast<ScriptValueBox*>(lua_touserdata(L, 1));
    if (!box || !box->desc) { lua_pushnil(L); return 1; }
    uint32_t next_i = 0;
    if (!lua_isnil(L, 2)) {
        const int prev = lua_val_field_index(box->desc, lua_tostring(L, 2));
        if (prev < 0) { lua_pushnil(L); return 1; }
        next_i = (uint32_t)prev + 1;
    }
    if (next_i >= box->desc->count) { lua_pushnil(L); return 1; }
    lua_pushstring(L, box->desc->fields[next_i]);
    lua_pushnumber(L, box->v[next_i]);
    return 2;
}

int lua_val_pairs(lua_State* L) {
    lua_pushcfunction(L, lua_val_pairs_next);
    lua_pushvalue(L, 1);
    lua_pushnil(L);
    return 3;
}

void push_val_metatable(lua_State* L, LuaVm* vm, int magic) {
    if (vm->value_mt_refs[(size_t)magic] != LUA_NOREF) {
        lua_rawgeti(L, LUA_REGISTRYINDEX, vm->value_mt_refs[(size_t)magic]);
        return;
    }
    lua_newtable(L);
    lua_pushboolean(L, 1);
    lua_rawsetp(L, -2, &kValMtTag);
    lua_pushcfunction(L, lua_val_index);
    lua_setfield(L, -2, "__index");
    lua_pushcfunction(L, lua_val_newindex);
    lua_setfield(L, -2, "__newindex");
    lua_pushcfunction(L, lua_val_tostring);
    lua_setfield(L, -2, "__tostring");
    lua_pushcfunction(L, lua_val_pairs);
    lua_setfield(L, -2, "__pairs");
    lua_pushvalue(L, -1);
    vm->value_mt_refs[(size_t)magic] = luaL_ref(L, LUA_REGISTRYINDEX);
}

void lua_push_prop_snapshot(lua_State* L, LuaVm* vm, const void* obj,
                            const mq_script_prop_desc& prop, int depth) {
    switch (prop.kind) {
        case MQ_SCRIPT_PROP_NUM:
        case MQ_SCRIPT_PROP_ENUM:
            if (prop.get_num) lua_pushnumber(L, prop.get_num(obj));
            else lua_pushnil(L);
            return;
        case MQ_SCRIPT_PROP_BOOL:
            if (prop.get_bool) lua_pushboolean(L, prop.get_bool(obj) != 0);
            else lua_pushnil(L);
            return;
        case MQ_SCRIPT_PROP_STR: {
            const char* s = prop.get_str ? prop.get_str(obj) : "";
            lua_pushstring(L, s ? s : "");
            return;
        }
        case MQ_SCRIPT_PROP_STRUCT: {
            const mq_script_class_desc* sub = prop.sub_class;
            if (!sub) {
                auto it = vm->class_by_id.find(prop.sub_type_id);
                if (it != vm->class_by_id.end()) sub = it->second;
            }
            if (!sub) { lua_pushnil(L); return; }
            lua_push_struct_snapshot(L, vm, static_cast<const uint8_t*>(obj) + prop.offset,
                                     sub, depth + 1);
            return;
        }
        case MQ_SCRIPT_PROP_ARRAY_FIXED:
        case MQ_SCRIPT_PROP_ARRAY_DYN: {
            const uint32_t len = prop.arr_len ? prop.arr_len(obj) : 0u;
            lua_createtable(L, (int)len, 0);
            if (prop.elem_kind == MQ_SCRIPT_ELEM_NUM && prop.arr_get_num) {
                for (uint32_t i = 0; i < len; ++i) {
                    lua_pushnumber(L, prop.arr_get_num(obj, i));
                    lua_rawseti(L, -2, (lua_Integer)i + 1);
                }
            } else if (prop.elem_kind == MQ_SCRIPT_ELEM_STR && prop.arr_get_str) {
                for (uint32_t i = 0; i < len; ++i) {
                    const char* s = prop.arr_get_str(obj, i);
                    lua_pushstring(L, s ? s : "");
                    lua_rawseti(L, -2, (lua_Integer)i + 1);
                }
            } else if (prop.elem_kind == MQ_SCRIPT_ELEM_STRUCT && prop.arr_elem) {
                const mq_script_class_desc* sub = prop.sub_class;
                if (!sub) {
                    auto it = vm->class_by_id.find(prop.sub_type_id);
                    if (it != vm->class_by_id.end()) sub = it->second;
                }
                if (sub) {
                    for (uint32_t i = 0; i < len; ++i) {
                        const void* ep = prop.arr_elem(obj, i);
                        if (ep) lua_push_struct_snapshot(L, vm, ep, sub, depth + 1);
                        else lua_pushnil(L);
                        lua_rawseti(L, -2, (lua_Integer)i + 1);
                    }
                }
            }
            return;
        }
        default:
            lua_pushnil(L);
            return;
    }
}

void lua_push_struct_snapshot(lua_State* L, LuaVm* vm, const void* src,
                              const mq_script_class_desc* cls, int depth) {
    if (!src || !cls || depth > 6) { lua_pushnil(L); return; }
    lua_createtable(L, 0, (int)cls->prop_count);
    for (uint32_t i = 0; i < cls->prop_count; ++i) {
        lua_push_prop_snapshot(L, vm, src, cls->props[i], depth);
        lua_setfield(L, -2, cls->props[i].name);
    }
}

bool lua_write_prop_val(lua_State* L, LuaVm* vm, void* obj,
                        const mq_script_prop_desc& prop, int val_idx,
                        ScriptCompHandle* root_h, int depth) {
    const int abs_idx = lua_absindex(L, val_idx);
    if (prop.flags & 2u) return false;
    switch (prop.kind) {
        case MQ_SCRIPT_PROP_NUM:
            if (!prop.set_num) return false;
            prop.set_num(obj, lua_tonumber(L, abs_idx));
            return true;
        case MQ_SCRIPT_PROP_BOOL: {
            if (!prop.set_bool) return false;
            /* Lua 里 0 为真值；为兼容 bool 与 0/1 数值两种写法，数值显式按 != 0 判定。 */
            int b = 0;
            if (lua_type(L, abs_idx) == LUA_TNUMBER) b = (lua_tonumber(L, abs_idx) != 0.0) ? 1 : 0;
            else b = lua_toboolean(L, abs_idx) ? 1 : 0;
            prop.set_bool(obj, b);
            return true;
        }
        case MQ_SCRIPT_PROP_ENUM: {
            if (!prop.set_num) return false;
            if (lua_type(L, abs_idx) == LUA_TSTRING) {
                const char* s = lua_tostring(L, abs_idx);
                double ev = 0.0;
                const mq_script_enum_desc* ed = prop.enum_desc;
                if (!ed) {
                    auto it = vm->enum_by_id.find(prop.sub_type_id);
                    if (it != vm->enum_by_id.end()) ed = it->second;
                }
                if (ed && lookup_enum_by_name(ed, s, &ev)) {
                    prop.set_num(obj, ev);
                    return true;
                }
                return false;
            }
            prop.set_num(obj, lua_tonumber(L, abs_idx));
            return true;
        }
        case MQ_SCRIPT_PROP_STR: {
            if (!prop.set_str) return false;
            const char* s = lua_isnil(L, abs_idx) ? "" : lua_tostring(L, abs_idx);
            const char* text = s ? s : "";
            prop.set_str(obj, text);
            if (root_h && root_h->byte_offset == 0 && vm->comp_host.on_str_set) {
                vm->comp_host.on_str_set(vm->comp_host.user, root_h->entity_id,
                                         root_h->root_type_id, prop.name, text);
            }
            return true;
        }
        case MQ_SCRIPT_PROP_STRUCT: {
            const mq_script_class_desc* sub = prop.sub_class;
            if (!sub) {
                auto it = vm->class_by_id.find(prop.sub_type_id);
                if (it != vm->class_by_id.end()) sub = it->second;
            }
            if (!sub) return false;
            return lua_write_struct_from_val(L, vm, static_cast<uint8_t*>(obj) + prop.offset,
                                             sub, abs_idx, depth + 1);
        }
        case MQ_SCRIPT_PROP_ARRAY_FIXED:
        case MQ_SCRIPT_PROP_ARRAY_DYN: {
            if (!lua_istable(L, abs_idx)) return false;
            uint32_t n = static_cast<uint32_t>(lua_rawlen(L, abs_idx));
            if (prop.kind == MQ_SCRIPT_PROP_ARRAY_DYN) {
                if (!prop.arr_resize) return false;
                prop.arr_resize(obj, n);
            } else {
                if (n > prop.count) n = prop.count;
            }
            if (prop.elem_kind == MQ_SCRIPT_ELEM_NUM && prop.arr_set_num) {
                for (uint32_t i = 0; i < n; ++i) {
                    lua_rawgeti(L, abs_idx, (lua_Integer)i + 1);
                    prop.arr_set_num(obj, i, lua_tonumber(L, -1));
                    lua_pop(L, 1);
                }
                return true;
            }
            if (prop.elem_kind == MQ_SCRIPT_ELEM_STR && prop.arr_set_str) {
                for (uint32_t i = 0; i < n; ++i) {
                    lua_rawgeti(L, abs_idx, (lua_Integer)i + 1);
                    const char* s = lua_tostring(L, -1);
                    prop.arr_set_str(obj, i, s ? s : "");
                    lua_pop(L, 1);
                }
                return true;
            }
            if (prop.elem_kind == MQ_SCRIPT_ELEM_STRUCT && prop.arr_elem_mut) {
                const mq_script_class_desc* sub = prop.sub_class;
                if (!sub) {
                    auto it = vm->class_by_id.find(prop.sub_type_id);
                    if (it != vm->class_by_id.end()) sub = it->second;
                }
                if (!sub) return false;
                for (uint32_t i = 0; i < n; ++i) {
                    void* ep = prop.arr_elem_mut(obj, i);
                    if (!ep) continue;
                    lua_rawgeti(L, abs_idx, (lua_Integer)i + 1);
                    lua_write_struct_from_val(L, vm, ep, sub, -1, depth + 1);
                    lua_pop(L, 1);
                }
                return true;
            }
            return false;
        }
        default:
            return false;
    }
}

bool lua_write_struct_from_val(lua_State* L, LuaVm* vm, void* dst,
                               const mq_script_class_desc* cls, int idx, int depth) {
    if (!dst || !cls || depth > 8) return false;
    const int abs_idx = lua_absindex(L, idx);
    /* 极速路径 0：RHS 是 vec2/vec3/vec4/color/rgba/quat/rect 原生值箱（零表查询） */
    if (cls->is_flat_float && cls->set_flat) {
        if (ScriptValueBox* box = lua_as_value_box(L, abs_idx)) {
            if (box->desc && box->desc->type_id == cls->type_id) {
                cls->set_flat(dst, box->v);
                return true;
            }
            double vals[4] = { cls->flat_defaults[0], cls->flat_defaults[1],
                               cls->flat_defaults[2], cls->flat_defaults[3] };
            const uint32_t sn = box->desc ? box->desc->count : 0u;
            const uint32_t n = sn < cls->prop_count ? sn : cls->prop_count;
            for (uint32_t i = 0; i < n && i < 4; ++i) vals[i] = box->v[i];
            cls->set_flat(dst, vals);
            return true;
        }
    }
    /* 快路径 1：RHS 是原生组件/子结构 userdata */
    if (ScriptCompHandle* sh = lua_as_comp_handle(L, abs_idx)) {
        if (sh->cls == cls) {
            void* sp = resolve_comp_handle(sh, vm->comp_host);
            if (sp && cls->copy_assign) { cls->copy_assign(dst, sp); return true; }
            return false;
        }
        if (cls->is_flat_float && sh->cls && sh->cls->is_flat_float &&
            cls->set_flat && sh->cls->get_flat) {
            void* sp = resolve_comp_handle(sh, vm->comp_host);
            if (!sp) return false;
            double vals[4] = { cls->flat_defaults[0], cls->flat_defaults[1],
                               cls->flat_defaults[2], cls->flat_defaults[3] };
            double sv[4] = { 0, 0, 0, 0 };
            sh->cls->get_flat(sp, sv);
            const uint32_t n = sh->cls->prop_count < cls->prop_count ? sh->cls->prop_count : cls->prop_count;
            for (uint32_t i = 0; i < n && i < 4; ++i) vals[i] = sv[i];
            cls->set_flat(dst, vals);
            return true;
        }
    }
    if (!lua_istable(L, abs_idx)) return false;
    /* 快路径 2：扁平 float POD（Vec2/3/4, Color, Rgba, Quat, Rect） */
    if (cls->is_flat_float && cls->set_flat) {
        static const char* const kXyzw[4] = { "x", "y", "z", "w" };
        static const char* const kRgba[4] = { "r", "g", "b", "a" };
        double vals[4] = { cls->flat_defaults[0], cls->flat_defaults[1],
                           cls->flat_defaults[2], cls->flat_defaults[3] };
        const uint32_t n = cls->prop_count <= 4 ? cls->prop_count : 4;
        for (uint32_t i = 0; i < n; ++i) {
            bool found = false;
            lua_getfield(L, abs_idx, cls->props[i].name);
            if (lua_isnumber(L, -1)) { vals[i] = lua_tonumber(L, -1); found = true; }
            lua_pop(L, 1);
            if (!found) {
                lua_rawgeti(L, abs_idx, (lua_Integer)i + 1);
                if (lua_isnumber(L, -1)) { vals[i] = lua_tonumber(L, -1); found = true; }
                lua_pop(L, 1);
            }
            if (!found) {
                const char* alt = (std::strcmp(cls->props[i].name, kRgba[i]) == 0) ? kXyzw[i] : kRgba[i];
                lua_getfield(L, abs_idx, alt);
                if (lua_isnumber(L, -1)) { vals[i] = lua_tonumber(L, -1); }
                lua_pop(L, 1);
            }
        }
        cls->set_flat(dst, vals);
        return true;
    }
    /* 通用嵌套结构体：先重置 schema 默认值，再逐字段递归写入 */
    if (cls->assign_default) cls->assign_default(dst);
    for (uint32_t i = 0; i < cls->prop_count; ++i) {
        const mq_script_prop_desc& prop = cls->props[i];
        if (prop.flags & 2u) continue;
        lua_getfield(L, abs_idx, prop.name);
        if (!lua_isnil(L, -1)) {
            lua_write_prop_val(L, vm, dst, prop, -1, nullptr, depth + 1);
        }
        lua_pop(L, 1);
    }
    return true;
}

int lua_comp_index(lua_State* L) {
    LuaVm* vm = S(vm_of(L));
    auto* h = static_cast<ScriptCompHandle*>(lua_touserdata(L, 1));
    if (!vm || !h) { lua_pushnil(L); return 1; }
    lua_pushvalue(L, 2);
    lua_rawget(L, lua_upvalueindex(1));
    if (lua_isinteger(L, -1)) {
        const int idx = (int)lua_tointeger(L, -1);
        lua_pop(L, 1);
        if (!h->cls || idx < 0 || (uint32_t)idx >= h->cls->prop_count) { lua_pushnil(L); return 1; }
        void* obj = resolve_comp_handle(h, vm->comp_host);
        if (!obj) { lua_pushnil(L); return 1; }
        const mq_script_prop_desc& prop = h->cls->props[(uint32_t)idx];
        if (prop.kind == MQ_SCRIPT_PROP_STRUCT) {
            push_comp_handle_lua(L, vm, h->entity_id, h->root_type_id,
                                 h->byte_offset + prop.offset, prop.sub_type_id,
                                 h->cached_epoch, static_cast<uint8_t*>(obj) + prop.offset,
                                 (h->read_only || (prop.flags & 2u)) ? 1u : 0u);
            return 1;
        }
        lua_push_prop_snapshot(L, vm, obj, prop, 0);
        return 1;
    }
    lua_pop(L, 1);
    if (lua_type(L, 2) == LUA_TSTRING) {
        const char* k = lua_tostring(L, 2);
        if (k && std::strcmp(k, "valid") == 0) {
            lua_pushboolean(L, resolve_comp_handle(h, vm->comp_host) != nullptr);
            return 1;
        }
        if (k && std::strcmp(k, "entity_id") == 0) {
            lua_pushinteger(L, h->entity_id);
            return 1;
        }
        if (k && std::strcmp(k, "type_name") == 0) {
            lua_pushstring(L, (h->cls && h->cls->name) ? h->cls->name : "");
            return 1;
        }
    }
    lua_pushnil(L);
    return 1;
}

int lua_comp_newindex(lua_State* L) {
    LuaVm* vm = S(vm_of(L));
    auto* h = static_cast<ScriptCompHandle*>(lua_touserdata(L, 1));
    if (!vm || !h || !h->cls) return 0;
    lua_pushvalue(L, 2);
    lua_rawget(L, lua_upvalueindex(1));
    if (!lua_isinteger(L, -1)) {
        lua_pop(L, 1);
        const char* k = lua_tostring(L, 2);
        return luaL_error(L, "unknown field '%s' on component '%s'", k ? k : "?",
                          h->cls->name ? h->cls->name : "?");
    }
    const int idx = (int)lua_tointeger(L, -1);
    lua_pop(L, 1);
    if (idx < 0 || (uint32_t)idx >= h->cls->prop_count) return 0;
    const mq_script_prop_desc& prop = h->cls->props[(uint32_t)idx];
    if (h->read_only || (prop.flags & 2u)) {
        return luaL_error(L, "field '%s.%s' is read-only",
                          h->cls->name ? h->cls->name : "?", prop.name);
    }
    void* obj = resolve_comp_handle(h, vm->comp_host);
    if (!obj) return 0;
    (void)lua_write_prop_val(L, vm, obj, prop, 3, h, 0);
    return 0;
}

int lua_comp_tostring(lua_State* L) {
    auto* h = static_cast<ScriptCompHandle*>(lua_touserdata(L, 1));
    char buf[160];
    if (h && h->cls && h->cls->name) {
        std::snprintf(buf, sizeof buf, "[Component %s #%d]", h->cls->name, (int)h->entity_id);
    } else if (h) {
        std::snprintf(buf, sizeof buf, "[Component #%d]", (int)h->entity_id);
    } else {
        std::snprintf(buf, sizeof buf, "[Component]");
    }
    lua_pushstring(L, buf);
    return 1;
}

int lua_comp_pairs_next(lua_State* L) {
    LuaVm* vm = S(vm_of(L));
    auto* h = static_cast<ScriptCompHandle*>(lua_touserdata(L, 1));
    if (!vm || !h || !h->cls) { lua_pushnil(L); return 1; }
    void* obj = resolve_comp_handle(h, vm->comp_host);
    if (!obj) { lua_pushnil(L); return 1; }
    uint32_t next_i = 0;
    if (!lua_isnil(L, 2)) {
        const char* prev = lua_tostring(L, 2);
        bool matched = false;
        for (uint32_t i = 0; i < h->cls->prop_count; ++i) {
            if (prev && std::strcmp(h->cls->props[i].name, prev) == 0) {
                next_i = i + 1;
                matched = true;
                break;
            }
        }
        if (!matched) { lua_pushnil(L); return 1; }
    }
    if (next_i >= h->cls->prop_count) { lua_pushnil(L); return 1; }
    const mq_script_prop_desc& prop = h->cls->props[next_i];
    lua_pushstring(L, prop.name);
    lua_push_prop_snapshot(L, vm, obj, prop, 0);
    return 2;
}

int lua_comp_pairs(lua_State* L) {
    lua_pushcfunction(L, lua_comp_pairs_next);
    lua_pushvalue(L, 1);
    lua_pushnil(L);
    return 3;
}

void push_comp_metatable(lua_State* L, LuaVm* vm, uint32_t type_id) {
    auto mit = vm->comp_mt_refs.find(type_id);
    if (mit != vm->comp_mt_refs.end()) {
        lua_rawgeti(L, LUA_REGISTRYINDEX, mit->second);
        return;
    }
    lua_newtable(L);                                       /* mt */
    lua_pushboolean(L, 1);
    lua_rawsetp(L, -2, &kCompMtTag);
    auto cit = vm->class_by_id.find(type_id);
    const mq_script_class_desc* cls = (cit != vm->class_by_id.end()) ? cit->second : nullptr;
    lua_createtable(L, 0, cls ? (int)cls->prop_count : 0); /* mt, fields_map */
    if (cls) {
        for (uint32_t i = 0; i < cls->prop_count; ++i) {
            lua_pushinteger(L, (lua_Integer)i);
            lua_setfield(L, -2, cls->props[i].name);
        }
    }
    lua_pushvalue(L, -1);                                  /* mt, fields_map, fields_map */
    lua_pushcclosure(L, lua_comp_index, 1);                /* mt, fields_map, __index */
    lua_setfield(L, -3, "__index");                        /* mt, fields_map */
    lua_pushcclosure(L, lua_comp_newindex, 1);             /* mt, __newindex */
    lua_setfield(L, -2, "__newindex");                     /* mt */
    lua_pushcfunction(L, lua_comp_tostring);
    lua_setfield(L, -2, "__tostring");
    lua_pushcfunction(L, lua_comp_pairs);
    lua_setfield(L, -2, "__pairs");
    lua_pushvalue(L, -1);                                  /* mt, mt */
    const int ref = luaL_ref(L, LUA_REGISTRYINDEX);        /* mt */
    vm->comp_mt_refs[type_id] = ref;
}

void push_comp_handle_lua(lua_State* L, LuaVm* vm,
                          int32_t entity_id, uint32_t root_type_id,
                          uint32_t byte_offset, uint32_t type_id,
                          uint64_t epoch, void* ptr, uint32_t read_only) {
    auto* h = static_cast<ScriptCompHandle*>(lua_newuserdatauv(L, sizeof(ScriptCompHandle), 0));
    h->entity_id = entity_id;
    h->root_type_id = root_type_id;
    h->byte_offset = byte_offset;
    h->read_only = read_only;
    auto it = vm->class_by_id.find(type_id);
    h->cls = (it != vm->class_by_id.end()) ? it->second : nullptr;
    h->cached_epoch = epoch;
    h->cached_ptr = ptr;
    push_comp_metatable(L, vm, type_id);
    lua_setmetatable(L, -2);
}

int lua_value_ctor(lua_State* L) {
    LuaVm* vm = S(vm_of(L));
    const int magic = (int)lua_tointeger(L, lua_upvalueindex(1));
    if (!vm || magic < 0 || magic >= (int)vm->value_ctors.size()) { lua_pushnil(L); return 1; }
    const mq_script_value_ctor_desc* d = vm->value_ctors[(size_t)magic];
    if (!d) { lua_pushnil(L); return 1; }
    const int argc = lua_gettop(L);
    auto* box = static_cast<ScriptValueBox*>(lua_newuserdatauv(L, sizeof(ScriptValueBox), 0));
    box->desc = d;
    for (uint32_t i = 0; i < d->count && i < 4; ++i) {
        double val = d->defaults[i];
        if ((int)i + 1 <= argc && !lua_isnil(L, (int)i + 1)) val = lua_tonumber(L, (int)i + 1);
        box->v[i] = val;
    }
    push_val_metatable(L, vm, magic);
    lua_setmetatable(L, -2);
    return 1;
}

int lua_enum_ns_index(lua_State* L) {
    LuaVm* vm = S(vm_of(L));
    const char* ns = static_cast<const char*>(lua_touserdata(L, lua_upvalueindex(1)));
    const char* key = lua_tostring(L, 2);
    if (!vm || !ns || !key) { lua_pushnil(L); return 1; }
    auto nit = vm->enums_by_ns.find(ns);
    if (nit == vm->enums_by_ns.end()) { lua_pushnil(L); return 1; }
    auto eit = nit->second.find(key);
    if (eit == nit->second.end() || !eit->second) { lua_pushnil(L); return 1; }
    const mq_script_enum_desc* ed = eit->second;
    lua_createtable(L, 0, (int)ed->value_count);
    for (uint32_t i = 0; i < ed->value_count; ++i) {
        lua_pushinteger(L, (lua_Integer)ed->values[i].value);
        lua_setfield(L, -2, ed->values[i].name);
    }
    /* 缓存到命名空间表上：后续访问直走表查找，不再进 __index。 */
    lua_pushvalue(L, 2);
    lua_pushvalue(L, -2);
    lua_rawset(L, 1);
    return 1;
}

/* 简单编组：数值参数与字符串参数按 kinds 拆分（最多 16 个，与 js 后端一致） */
int trampoline(lua_State* L) {
    HostFn* h = host_of(L);
    if (!h) { lua_pushnumber(L, 0.0); return 1; }
    const int argc = lua_gettop(L);
    if (h->kind == HostFn::Bytes) {
        double nums[16] = { 0 };
        const void* bytes[16] = { nullptr };
        size_t sizes[16] = { 0 };
        int nnum = 0, nbytes = 0;
        for (size_t i = 0; i < h->kinds.size(); ++i) {
            /* 'B' = 显式可选的尾部 bytes（schema args[].optional）：省略时占位 null/0 保持序号；
             * 必填 'b' 与数字/字符串参数仍必须给全。 */
            if (i >= (size_t)argc) {
                if (h->kinds[i] != 'B') {
                    lua_pushnil(L); lua_pushstring(L, "not enough arguments"); return 2;
                }
                bytes[nbytes] = nullptr;
                sizes[nbytes++] = 0;
                continue;
            }
            if (h->kinds[i] == 'b' || h->kinds[i] == 'B') {
                if (lua_type(L, (int)i + 1) != LUA_TSTRING) {
                    lua_pushnil(L); lua_pushstring(L, "bytes argument must be a string"); return 2;
                }
                size_t size = 0;
                const char* data = lua_tolstring(L, (int)i + 1, &size);
                bytes[nbytes] = data;
                sizes[nbytes++] = size;
            } else {
                nums[nnum++] = lua_tonumber(L, (int)i + 1);
            }
        }
        mq_script_bytes_result result{};
        const int rc = h->bytes ? h->bytes(h->user, nnum, nums, nbytes, bytes, sizes, &result) : 1;
        if (rc != 0 || (result.size != 0 && !result.data)) {
            if (result.release) result.release(result.release_user, result.data);
            lua_pushnil(L); lua_pushstring(L, "host bytes function failed"); return 2;
        }
        lua_pushlstring(L, result.data ? static_cast<const char*>(result.data) : "", result.size);
        if (result.release) result.release(result.release_user, result.data);
        return 1;
    }
    double nums[16] = { 0 };
    const char* strs[16] = { nullptr };
    int nnum = 0, nstr = 0;
    int ai = 1;
    const size_t nkinds = h->kinds.size();
    if (nkinds == 0) {
        /* 旧注册方式（register_num/str/mixed/ret_str）不传 kinds：按实参类型拆分，
         * 与历史语义一致（Str/Mixed 依赖这里区分字符串/数字）。 */
        for (int i = 1; i <= argc && (nnum + nstr) < 16; ++i) {
            if (lua_type(L, i) == LUA_TSTRING) strs[nstr++] = lua_tostring(L, i);
            else nums[nnum++] = lua_tonumber(L, i);
        }
    } else
    for (size_t k = 0; k < nkinds; ++k) {
        const char kind = h->kinds[k] ? h->kinds[k] : 'n';
        if (kind == 's') {
            if (nstr >= 16) break;
            if (ai > argc) { strs[nstr++] = ""; continue; }
            const char* cs = lua_tostring(L, ai++);
            strs[nstr++] = cs ? cs : "";
            continue;
        }
        if (kind >= '2' && kind <= '4') {
            const int count = kind - '0';
            if (nnum + count > 16 || ai > argc) break;
            if (ScriptValueBox* box = lua_as_value_box(L, ai)) {
                const int sn = box->desc ? (int)box->desc->count : 0;
                for (int c = 0; c < count && c < 4; ++c) nums[nnum++] = (c < sn) ? box->v[c] : 0.0;
                ++ai;
            } else if (ScriptCompHandle* sh = lua_as_comp_handle(L, ai)) {
                LuaVm* vm = S(vm_of(L));
                double tmp[4] = { 0, 0, 0, 0 };
                if (vm && sh->cls && sh->cls->is_flat_float && sh->cls->get_flat) {
                    void* sp = resolve_comp_handle(sh, vm->comp_host);
                    if (sp) sh->cls->get_flat(sp, tmp);
                }
                for (int c = 0; c < count && c < 4; ++c) nums[nnum++] = tmp[c];
                ++ai;
            } else if (lua_istable(L, ai)) {
                static const char* const kNames[4] = { "x", "y", "z", "w" };
                static const char* const kColors[4] = { "r", "g", "b", "a" };
                for (int c = 0; c < count; ++c) {
                    double v = 0.0;
                    bool found = false;
                    for (const char* key : { kNames[c], kColors[c] }) {
                        if (found) break;
                        lua_getfield(L, ai, key);
                        if (lua_isnumber(L, -1)) { v = lua_tonumber(L, -1); found = true; }
                        lua_pop(L, 1);
                    }
                    if (!found) {
                        lua_rawgeti(L, ai, c + 1);
                        if (lua_isnumber(L, -1)) v = lua_tonumber(L, -1);
                        lua_pop(L, 1);
                    }
                    nums[nnum++] = v;
                }
                ++ai;
            } else {
                for (int c = 0; c < count && ai <= argc && nnum < 16; ++c) nums[nnum++] = lua_tonumber(L, ai++);
            }
            continue;
        }
        if (nnum >= 16 || ai > argc) break;
        nums[nnum++] = lua_tonumber(L, ai++);
    }
    double ret[16] = { 0 };
    std::vector<char> sbuf;
    int rc = 0;
    if (h->kind == HostFn::Comp) {
        mq_script_comp_ref ref{ -1, 0u, 0ull, nullptr };
        rc = h->comp ? h->comp(h->user, nnum, nums, nstr, strs, &ref) : 1;
        if (rc != 0) { lua_pushnil(L); lua_pushstring(L, "host function failed"); return 2; }
        if (ref.entity_id < 0 || ref.type_id == 0) { lua_pushnil(L); return 1; }
        push_comp_handle_lua(L, S(vm_of(L)), ref.entity_id, ref.type_id, 0u, ref.type_id, ref.epoch, ref.ptr);
        return 1;
    }
    switch (h->kind) {
        case HostFn::RetStr:
            sbuf.assign(65536, '\0');
            rc = h->ret_str ? h->ret_str(h->user, nnum, nums, sbuf.data(), (int)sbuf.size()) : 0;
            break;
        case HostFn::Mixed:     rc = h->mixed ? h->mixed(h->user, nnum, nums, nstr ? strs[0] : "", ret) : 0; break;
        case HostFn::Str:       rc = h->str ? h->str(h->user, nstr ? strs[0] : "", ret) : 0; break;
        case HostFn::Multi:     rc = h->multi ? h->multi(h->user, nnum, nums, nstr, strs, ret) : 0; break;
        case HostFn::Value:     rc = h->multi ? h->multi(h->user, nnum, nums, nstr, strs, ret) : 0; break;
        case HostFn::MultiRetStr:
            sbuf.assign(65536, '\0');
            rc = h->multi_ret_str ? h->multi_ret_str(h->user, nnum, nums, nstr, strs, sbuf.data(), (int)sbuf.size()) : 0;
            break;
        case HostFn::Num:       rc = h->num ? h->num(h->user, nnum, nums, ret) : 0; break;
        case HostFn::Bytes:     rc = 1; break;
        case HostFn::Comp:      rc = 1; break;
    }
    if (rc != 0) { lua_pushnil(L); lua_pushstring(L, "host function failed"); return 2; }
    if (h->kind == HostFn::RetStr || h->kind == HostFn::MultiRetStr) { lua_pushstring(L, sbuf.data()); return 1; }
    if (h->kind == HostFn::Value) {
        lua_createtable(L, 0, h->value_count);
        const char* p = h->value_names.c_str();
        for (int i = 0; i < h->value_count && i < 16; ++i) {
            const char* comma = std::strchr(p, ',');
            const size_t len = comma ? (size_t)(comma - p) : std::strlen(p);
            if (len > 0) {
                char name[32];
                const size_t n = len < sizeof name - 1 ? len : sizeof name - 1;
                std::memcpy(name, p, n);
                name[n] = '\0';
                lua_pushnumber(L, ret[i]);
                lua_setfield(L, -2, name);
            }
            if (!comma) break;
            p = comma + 1;
        }
        return 1;
    }
    lua_pushnumber(L, ret[0]);
    return 1;
}

/* math.random → 引擎 RNG（与 js 后端 Math.random 语义一致：uint32/2^32） */
int l_math_random(lua_State* L) {
    LuaVm* vm = S(vm_of(L));
    if (!vm || !vm->rng) { lua_pushnumber(L, 0.0); return 1; }
    const uint32_t v = vm->rng(vm->rng_user);
    lua_pushnumber(L, (double)v / 4294967296.0);
    return 1;
}

/* 注册宿主函数：`a.b.c` → **合并**进全局表 a.b（不覆盖既有表，例如 Lua 的 math
 * 需要保留 abs/floor… 同时补上 clamp/lerp/saturate）。 */
int register_common(LuaVm* vm, const char* name, int magic, bool multi) {
    lua_State* L = vm->L;
    const char* dot = std::strrchr(name, '.');
    if (!dot) {
        lua_pushinteger(L, magic);
        lua_pushcclosure(L, trampoline, 1);
        lua_setglobal(L, name);
        (void)multi;
        return 0;
    }
    const std::string ns(name, (size_t)(dot - name));            // "a" / "a.b"
    const std::string first = ns.substr(0, ns.find('.'));
    lua_getglobal(L, first.c_str());
    if (!lua_istable(L, -1)) {                                  // 无既有表 → 新建并挂全局
        lua_pop(L, 1);
        lua_newtable(L);
        lua_pushvalue(L, -1);
        lua_setglobal(L, first.c_str());
    }
    /* 逐级进入子命名空间（栈顶始终是当前层的表） */
    size_t start = ns.find('.');
    while (start != std::string::npos) {
        const size_t next = ns.find('.', start + 1);
        const std::string seg = ns.substr(start + 1, next == std::string::npos ? std::string::npos : next - start - 1);
        lua_getfield(L, -1, seg.c_str());
        if (!lua_istable(L, -1)) {
            lua_pop(L, 1);
            lua_newtable(L);
            lua_pushvalue(L, -1);
            lua_setfield(L, -3, seg.c_str());
        }
        lua_remove(L, -2);
        start = next;
    }
    lua_pushinteger(L, magic);
    lua_pushcclosure(L, trampoline, 1);
    lua_setfield(L, -2, dot + 1);
    lua_pop(L, 1);
    return 0;
}

void set_error(LuaVm* vm, const char* msg) {
    if (vm) vm->last_error = msg ? msg : "(unknown)";
    std::print(stderr, "[script:lua] {}\n", msg ? msg : "(unknown)");
}

/* 受保护调用：错误写入 last_error 并打印（与 js 后端的 throw_and_print 对应） */
bool pcall_fn(LuaVm* vm, int nargs, int nresults, const char* what) {
    lua_State* L = vm->L;
    vm->exec_steps = 0;
    lua_sethook(L, lua_timeout_hook, LUA_MASKCOUNT, 100000);
    if (lua_pcall(L, nargs, nresults, 0) != LUA_OK) {
        lua_sethook(L, nullptr, 0, 0);
        set_error(vm, lua_tostring(L, -1));
        lua_pop(L, 1);
        return false;
    }
    lua_sethook(L, nullptr, 0, 0);
    (void)what;
    return true;
}

/* 脚本函数 → 压栈；不存在返回 false（栈不变） */
bool push_function(LuaVm* vm, const char* fn) {
    lua_State* L = vm->L;
    const char* dot = std::strrchr(fn, '.');
    if (!dot) { lua_getglobal(L, fn); }
    else {
        lua_getglobal(L, std::string(fn, (size_t)(dot - fn)).c_str());
        if (!lua_istable(L, -1)) { lua_pop(L, 1); return false; }
        lua_getfield(L, -1, dot + 1);
        lua_remove(L, -2);
    }
    if (!lua_isfunction(L, -1)) { lua_pop(L, 1); return false; }
    return true;
}

int call_impl(mq_script_vm* vm, const char* fn, int argc, const double* argv, double* ret) {
    MQ_TRACY_ZONE_NAMED(mq_zone, script, "lua.call");
    MQ_TRACY_ZONE_TEXT(mq_zone, fn);
    if (ret) *ret = 0.0;
    LuaVm* v = S(vm);
    if (!v || !v->L || !fn) return 1;
    if (!push_function(v, fn)) return 1;
    for (int i = 0; i < argc; ++i) lua_pushnumber(v->L, argv[i]);
    if (!pcall_fn(v, argc, 1, fn)) return 2;
    if (ret) *ret = lua_tonumber(v->L, -1);
    lua_pop(v->L, 1);
    return 0;
}

int call_with_str(mq_script_vm* vm, const char* fn, int n, const double* nums,
                  const char* s, double* ret) {
    MQ_TRACY_ZONE_NAMED(mq_zone, script, "lua.call");
    MQ_TRACY_ZONE_TEXT(mq_zone, fn);
    if (ret) *ret = 0.0;
    LuaVm* v = S(vm);
    if (!v || !v->L || !fn) return 1;
    if (!push_function(v, fn)) return 1;
    for (int i = 0; i < n; ++i) lua_pushnumber(v->L, nums[i]);
    lua_pushstring(v->L, s ? s : "");
    if (!pcall_fn(v, n + 1, 1, fn)) return 2;
    if (ret) *ret = lua_tonumber(v->L, -1);
    lua_pop(v->L, 1);
    return 0;
}

/* 沙箱：移除触达外部世界与影响确定性的入口 */
void sandbox(LuaVm* vm) {
    lua_State* L = vm->L;
    /* 白名单加载：仅打开 base/table/string/math/utf8，从未加载 io/os/package/debug/coroutine。 */
    luaL_requiref(L, LUA_GNAME, luaopen_base, 1);       lua_pop(L, 1);
    luaL_requiref(L, LUA_TABLIBNAME, luaopen_table, 1); lua_pop(L, 1);
    luaL_requiref(L, LUA_STRLIBNAME, luaopen_string, 1); lua_pop(L, 1);
    luaL_requiref(L, LUA_MATHLIBNAME, luaopen_math, 1);  lua_pop(L, 1);
    luaL_requiref(L, LUA_UTF8LIBNAME, luaopen_utf8, 1);  lua_pop(L, 1);
    static const char* kRemoved[] = {
        "dofile", "loadfile", "load", "loadstring", "require", "collectgarbage",
        "os", "io", "package", "debug", "coroutine", "print",
    };
    for (const char* name : kRemoved) {
        lua_pushnil(L);
        lua_setglobal(L, name);
    }
    /* math.random / math.randomseed → 引擎 RNG */
    lua_getglobal(L, "math");
    if (lua_istable(L, -1)) {
        lua_pushcfunction(L, l_math_random);
        lua_setfield(L, -2, "random");
        lua_pushcfunction(L, l_math_randomseed_noop);
        lua_setfield(L, -2, "randomseed");     // no-op：不消耗引擎 RNG（确定性）
    }
    lua_pop(L, 1);
}

} // namespace

mq_script_vm* vm_create(void) {
    auto* vm = new LuaVm();
    vm->lang = "lua";
    vm->L = lua_newstate(lua_budget_alloc, vm);
    if (!vm->L) { delete vm; return nullptr; }
    lua_atpanic(vm->L, lua_panic_handler);
    *static_cast<mq_script_vm**>(lua_getextraspace(vm->L)) = vm;   /* 反向指针：宿主函数取回 VM */
    sandbox(vm);
    lua_gc(vm->L, LUA_GCSTOP, 0);                    /* GC 只在帧边界步进（确定性） */
    return vm;
}

void vm_destroy(mq_script_vm* vm) {
    if (!vm) return;
    LuaVm* v = S(vm);
    if (v->L) lua_close(v->L);
    delete v;
}

mq_script_module* current_module(mq_script_vm* vm) {
    return vm ? S(vm)->current_module : nullptr;
}

mq_script_module* module_load(mq_script_vm* vm, const char* src, const char* filename) {
    MQ_TRACY_ZONE_NAMED(mq_zone, script, "lua.module.load");
    MQ_TRACY_ZONE_TEXT(mq_zone, filename);
    if (!vm || !src) return nullptr;
    LuaVm* v = S(vm);
    lua_State* L = v->L;
    const std::string chunk_name = filename ? std::string("@") + filename : "@<module>";
    /* "t" 仅接受 Lua 文本源码，拒绝未校验的二进制字节码（防 VM 内存破坏/RCE）。 */
    if (luaL_loadbufferx(L, src, std::strlen(src), chunk_name.c_str(), "t") != LUA_OK) {
        set_error(v, lua_tostring(L, -1));
        lua_pop(L, 1);
        return nullptr;
    }

    /* chunk → 独立 _ENV → metatable.__index → 共享宿主全局。rawget 回调时只看本模块环境。 */
    lua_newtable(L);                                      /* chunk, env */
    lua_newtable(L);                                      /* chunk, env, meta */
    lua_pushglobaltable(L);
    lua_setfield(L, -2, "__index");
    lua_setmetatable(L, -2);                              /* chunk, env */
    lua_pushvalue(L, -1);
    (void)lua_setupvalue(L, -3, 1);                       /* chunk._ENV = env */
    lua_pushvalue(L, -1);
    auto* module = new LuaModule();
    module->vm = vm;
    module->env_ref = luaL_ref(L, LUA_REGISTRYINDEX);     /* chunk, env */
    lua_pop(L, 1);                                        /* chunk */

    mq_script_module* prev = v->current_module;
    v->current_module = module;
    const bool ok = pcall_fn(v, 0, 0, "module");
    v->current_module = prev;
    if (!ok) {
        luaL_unref(L, LUA_REGISTRYINDEX, module->env_ref);
        delete module;
        return nullptr;
    }
    return module;
}

void module_destroy(mq_script_module* base) {
    if (!base || !base->vm) return;
    auto* module = static_cast<LuaModule*>(base);
    LuaVm* v = S(base->vm);
    if (v->current_module == base) v->current_module = nullptr;
    luaL_unref(v->L, LUA_REGISTRYINDEX, module->env_ref);
    delete module;
}

bool push_module_function(LuaModule* module, const char* fn) {
    lua_State* L = S(module->vm)->L;
    lua_rawgeti(L, LUA_REGISTRYINDEX, module->env_ref);    /* env */
    const char* dot = std::strrchr(fn, '.');
    const size_t first_len = dot ? (size_t)(dot - fn) : std::strlen(fn);
    lua_pushlstring(L, fn, first_len);
    lua_rawget(L, -2);                                    /* env, value；不继承 VM 全局函数 */
    lua_remove(L, -2);                                    /* value */
    if (dot) {
        if (!lua_istable(L, -1)) { lua_pop(L, 1); return false; }
        lua_getfield(L, -1, dot + 1);
        lua_remove(L, -2);
    }
    if (!lua_isfunction(L, -1)) { lua_pop(L, 1); return false; }
    return true;
}

int module_has(mq_script_module* base, const char* fn) {
    if (!base || !base->vm || !fn) return 0;
    auto* module = static_cast<LuaModule*>(base);
    if (!push_module_function(module, fn)) return 0;
    lua_pop(S(base->vm)->L, 1);
    return 1;
}

int module_call(mq_script_module* base, const char* fn, int nnum, const double* nums,
                const char* text, double* ret) {
    MQ_TRACY_ZONE_NAMED(mq_zone, script, "lua.module.call");
    MQ_TRACY_ZONE_TEXT(mq_zone, fn);
    if (ret) *ret = 0.0;
    if (!base || !base->vm || !fn || nnum < 0 || (nnum > 0 && !nums)) return 1;
    auto* module = static_cast<LuaModule*>(base);
    LuaVm* v = S(base->vm);
    if (!push_module_function(module, fn)) return 1;
    for (int i = 0; i < nnum; ++i) lua_pushnumber(v->L, nums[i]);
    if (text) lua_pushstring(v->L, text);
    mq_script_module* prev = v->current_module;
    v->current_module = base;
    const bool ok = pcall_fn(v, nnum + (text ? 1 : 0), 1, fn);
    v->current_module = prev;
    if (!ok) return 2;
    if (ret) *ret = lua_tonumber(v->L, -1);
    lua_pop(v->L, 1);
    return 0;
}

int register_num(mq_script_vm* vm, const char* name, mq_script_num_fn fn, void* user) {
    if (!vm || !name) return 1;
    LuaVm* v = S(vm);
    HostFn h; h.kind = HostFn::Num; h.num = fn; h.user = user;
    v->fns.push_back(h);
    return register_common(v, name, (int)v->fns.size() - 1, false);
}

int register_str(mq_script_vm* vm, const char* name, mq_script_str_fn fn, void* user) {
    if (!vm || !name) return 1;
    LuaVm* v = S(vm);
    HostFn h; h.kind = HostFn::Str; h.str = fn; h.user = user; h.kinds = "s";
    v->fns.push_back(h);
    return register_common(v, name, (int)v->fns.size() - 1, false);
}

int register_ret_str(mq_script_vm* vm, const char* name, mq_script_ret_str_fn fn, void* user) {
    if (!vm || !name) return 1;
    LuaVm* v = S(vm);
    HostFn h; h.kind = HostFn::RetStr; h.ret_str = fn; h.user = user;
    v->fns.push_back(h);
    return register_common(v, name, (int)v->fns.size() - 1, false);
}

int register_mixed(mq_script_vm* vm, const char* name, mq_script_mixed_fn fn, void* user) {
    if (!vm || !name) return 1;
    LuaVm* v = S(vm);
    /* mixed = 任意个数值 + **一个字符串**（字符串通常是末尾参数）。不能写死 kinds="s"：
     * 那会把第一个数值参数按字符串 marshal（lua_tostring 还会改写栈上的值），
     * 于是 node_emit(0,"ping") 变成 node_emit("0", 0)。留空 → trampoline 按 Lua 实参类型
     * 拆分（number→nums，string→strs），n...、n...s 都正确。 */
    HostFn h; h.kind = HostFn::Mixed; h.mixed = fn; h.user = user; h.kinds.clear();
    v->fns.push_back(h);
    return register_common(v, name, (int)v->fns.size() - 1, false);
}

int register_multi(mq_script_vm* vm, const char* name, const char* kinds, mq_script_multi_fn fn, void* user) {
    if (!vm || !name) return 1;
    LuaVm* v = S(vm);
    HostFn h; h.kind = HostFn::Multi; h.multi = fn; h.user = user; h.kinds = kinds ? kinds : "";
    v->fns.push_back(h);
    return register_common(v, name, (int)v->fns.size() - 1, true);
}

int register_multi_ret_str(mq_script_vm* vm, const char* name, const char* kinds,
                           mq_script_multi_ret_str_fn fn, void* user) {
    if (!vm || !name) return 1;
    LuaVm* v = S(vm);
    HostFn h; h.kind = HostFn::MultiRetStr; h.multi_ret_str = fn; h.user = user; h.kinds = kinds ? kinds : "";
    v->fns.push_back(h);
    return register_common(v, name, (int)v->fns.size() - 1, true);
}

int register_value(mq_script_vm* vm, const char* name, const char* kinds, int32_t ret_count,
                   const char* ret_names, mq_script_multi_fn fn, void* user) {
    if (!vm || !name || !fn || ret_count <= 0 || ret_count > 16) return 1;
    LuaVm* v = S(vm);
    HostFn h; h.kind = HostFn::Value; h.multi = fn; h.user = user;
    h.kinds = kinds ? kinds : "";
    h.value_names = ret_names ? ret_names : "";
    h.value_count = ret_count;
    v->fns.push_back(h);
    return register_common(v, name, (int)v->fns.size() - 1, true);
}

int register_bytes(mq_script_vm* vm, const char* name, const char* kinds,
                   mq_script_bytes_fn fn, void* user) {
    if (!vm || !name || !fn) return 1;
    LuaVm* v = S(vm);
    HostFn h; h.kind = HostFn::Bytes; h.bytes = fn; h.user = user; h.kinds = kinds ? kinds : "";
    v->fns.push_back(h);
    return register_common(v, name, (int)v->fns.size() - 1, true);
}

int register_comp(mq_script_vm* vm, const char* name, const char* kinds,
                  mq_script_comp_fn fn, void* user) {
    if (!vm || !name || !fn) return 1;
    LuaVm* v = S(vm);
    HostFn h; h.kind = HostFn::Comp; h.comp = fn; h.user = user; h.kinds = kinds ? kinds : "";
    v->fns.push_back(h);
    return register_common(v, name, (int)v->fns.size() - 1, true);
}

int set_classes(mq_script_vm* vm,
                const mq_script_class_desc* const* classes, uint32_t class_count,
                const mq_script_enum_desc* const* enums, uint32_t enum_count,
                const mq_script_value_ctor_desc* ctors, uint32_t ctor_count,
                const mq_script_comp_host* host) {
    if (!vm) return 1;
    LuaVm* v = S(vm);
    lua_State* L = v->L;
    for (auto& [tid, ref] : v->comp_mt_refs) { (void)tid; luaL_unref(L, LUA_REGISTRYINDEX, ref); }
    v->comp_mt_refs.clear();
    for (int ref : v->value_mt_refs) if (ref != LUA_NOREF) luaL_unref(L, LUA_REGISTRYINDEX, ref);
    v->value_mt_refs.clear();
    v->class_by_id.clear();
    v->enum_by_id.clear();
    v->enums_by_ns.clear();
    if (host) v->comp_host = *host;
    else v->comp_host = mq_script_comp_host{};
    for (uint32_t i = 0; i < class_count; ++i) {
        if (classes && classes[i]) v->class_by_id[classes[i]->type_id] = classes[i];
    }
    for (uint32_t i = 0; i < enum_count; ++i) {
        if (enums && enums[i]) {
            v->enum_by_id[enums[i]->type_id] = enums[i];
            if (enums[i]->ns && enums[i]->name) {
                v->enums_by_ns[enums[i]->ns][enums[i]->name] = enums[i];
            }
        }
    }
    /* 懒建枚举命名空间表（每命名空间 1 个表 + 1 个 __index 闭包，首次访问后直接 rawset 缓存） */
    for (const auto& [ns, map] : v->enums_by_ns) {
        if (map.empty()) continue;
        const char* static_ns = map.begin()->second->ns;
        lua_getglobal(L, ns.c_str());
        if (!lua_istable(L, -1)) {
            lua_pop(L, 1);
            lua_newtable(L);
            lua_pushvalue(L, -1);
            lua_setglobal(L, ns.c_str());
        }
        lua_newtable(L);                                       /* tbl, mt */
        lua_pushlightuserdata(L, const_cast<char*>(static_ns));
        lua_pushcclosure(L, lua_enum_ns_index, 1);
        lua_setfield(L, -2, "__index");
        lua_setmetatable(L, -2);                               /* tbl */
        lua_pop(L, 1);
    }
    /* 值构造器（vec2/vec3/vec4/color/rgba/quat/rect）：挂全局与 math 表 */
    v->value_ctors.clear();
    v->value_mt_refs.clear();
    if (ctors && ctor_count > 0) {
        lua_getglobal(L, "math");
        const bool has_math = lua_istable(L, -1);
        for (uint32_t i = 0; i < ctor_count; ++i) {
            const int magic = (int)v->value_ctors.size();
            v->value_ctors.push_back(&ctors[i]);
            v->value_mt_refs.push_back(LUA_NOREF);
            lua_pushinteger(L, magic);
            lua_pushcclosure(L, lua_value_ctor, 1);
            if (has_math) {
                lua_pushvalue(L, -1);
                lua_setfield(L, -3, ctors[i].name);
            }
            lua_setglobal(L, ctors[i].name);
        }
        lua_pop(L, 1);
    }
    return 0;
}

int eval(mq_script_vm* vm, const char* src, const char* filename) {
    MQ_TRACY_ZONE_N(script, "lua.eval");
    LuaVm* v = S(vm);
    if (!v || !v->L || !src) return 1;
    const std::string chunk = filename ? std::string("@") + filename : "@<script>";
    /* "t" 仅接受 Lua 文本源码，拒绝二进制字节码。 */
    if (luaL_loadbufferx(v->L, src, std::strlen(src), chunk.c_str(), "t") != LUA_OK) {
        set_error(v, lua_tostring(v->L, -1));
        lua_pop(v->L, 1);
        return 2;
    }
    if (!pcall_fn(v, 0, 0, "eval")) return 2;
    return 0;
}

int has(mq_script_vm* vm, const char* fn) {
    LuaVm* v = S(vm);
    if (!v || !v->L || !fn) return 0;
    if (!push_function(v, fn)) return 0;
    lua_pop(v->L, 1);
    return 1;
}

int call0(mq_script_vm* vm, const char* fn, double* ret) { return call_impl(vm, fn, 0, nullptr, ret); }
int call1(mq_script_vm* vm, const char* fn, double arg, double* ret) { return call_impl(vm, fn, 1, &arg, ret); }
int call2(mq_script_vm* vm, const char* fn, double a, double b, double* ret) {
    const double args[2] = { a, b };
    return call_impl(vm, fn, 2, args, ret);
}
int call3(mq_script_vm* vm, const char* fn, double a, double b, double c, double* ret) {
    const double args[3] = { a, b, c };
    return call_impl(vm, fn, 3, args, ret);
}
int call0s(mq_script_vm* vm, const char* fn, const char* s, double* ret) {
    return call_with_str(vm, fn, 0, nullptr, s, ret);
}
int call1s(mq_script_vm* vm, const char* fn, double a, const char* s, double* ret) {
    const double n[1] = { a };
    return call_with_str(vm, fn, 1, n, s, ret);
}
int call2s(mq_script_vm* vm, const char* fn, double a, double b, const char* s, double* ret) {
    const double n[2] = { a, b };
    return call_with_str(vm, fn, 2, n, s, ret);
}

int last_error(mq_script_vm* vm, char* out, int cap) {
    LuaVm* v = S(vm);
    if (!v || !out || cap <= 0) return 1;
    std::snprintf(out, (size_t)cap, "%s", v->last_error.c_str());
    return v->last_error.empty() ? 1 : 0;
}

void set_rng(mq_script_vm* vm, mq_script_rng_fn fn, void* user) {
    LuaVm* v = S(vm);
    if (!v) return;
    v->rng = fn;
    v->rng_user = user;
}

void gc(mq_script_vm* vm) {
    MQ_TRACY_ZONE_N(script, "lua.gc");
    LuaVm* v = S(vm);
    if (v && v->L) lua_gc(v->L, LUA_GCCOLLECT, 0);
}

/* 帧边界：固定步数 GC（确定性；Lua GC 本身与时间无关） */
void frame_boundary(mq_script_vm* vm) {
    LuaVm* v = S(vm);
    if (v && v->L) lua_gc(v->L, LUA_GCSTEP, 1);
}

#endif /* MAQUE_HAVE_LUA */

} // namespace maque::script::lua
