#include "core/script/mq_script.h"
#include "core/tracy/mq_tracy.h"
#include "vm_mem.h"
#include <print>

#include "quickjs.h"

#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

/* ---- 脚本内存域（docs/29 §10.2）：QuickJS 自定义分配器 ----
 * JS_NewRuntime2 的 5 个回调；只有 MQ_TRACY_MEMORY_ENABLED 时存在（否则用默认 JS_NewRuntime）。
 * js_malloc_usable_size 用于 QuickJS 自身的 malloc_size 统计，这里返回 malloc 实际块大小。 */
#if MQ_TRACY_MEMORY_ENABLED
namespace {

void* qjs_calloc(void* /*opaque*/, size_t count, size_t size) {
    return maque::script::mem::tracked_calloc(count, size);
}
void* qjs_malloc(void* /*opaque*/, size_t size) { return maque::script::mem::tracked_malloc(size); }
void qjs_free(void* /*opaque*/, void* ptr) { maque::script::mem::tracked_free(ptr); }
void* qjs_realloc(void* /*opaque*/, void* ptr, size_t size) {
    return maque::script::mem::tracked_realloc(ptr, size);
}
size_t qjs_usable(const void* ptr) { return maque::script::mem::usable_size(ptr); }

const JSMallocFunctions kQjsMalloc = { qjs_calloc, qjs_malloc, qjs_free, qjs_realloc, qjs_usable };

} // namespace
#endif

struct HostFn {
    enum Kind { Num, Str, RetStr, Mixed, Multi, MultiRetStr, Value, Bytes, Comp } kind = Num;
    bool is_str = false;                       /* Str：单字符串参数 */
    mq_script_num_fn    num = nullptr;
    mq_script_str_fn    str = nullptr;
    mq_script_ret_str_fn ret_str = nullptr;    /* 返回 JS string（宿主写入缓冲，不转移所有权） */
    mq_script_mixed_fn   mixed = nullptr;      /* 数值参数 + 尾部字符串 */
    mq_script_multi_fn   multi = nullptr;      /* 通用：任意数值/字符串组合 + 值类型参数 */
    mq_script_multi_ret_str_fn multi_ret_str = nullptr;
    mq_script_bytes_fn bytes = nullptr;        /* bytes → Uint8Array（VM 复制后释放宿主结果） */
    mq_script_comp_fn  comp = nullptr;         /* component → 带原生 getter/setter 的组件句柄对象 */
    const char* kinds = "";                    /* 逐参数 'n' / 's' / 'b' / '2'|'3'|'4'（值类型分量数） */
    int value_count = 0;                       /* Value：返回值分量数 */
    const char* value_names = "";              /* Value：返回值字段名（逗号分隔） */
    void* user = nullptr;
};

#include "vm_base.h"

/* JS 后端私有状态：公共首部 mq_script_vm（lang）在前，便于派发层识别后端。 */
struct JsVm : mq_script_vm {
    JSRuntime*  rt = nullptr;
    JSContext*  ctx = nullptr;
    std::vector<HostFn> fns;
    mq_script_rng_fn rng = nullptr;      /* 引擎 RNG（docs/10 D2） */
    void*            rng_user = nullptr;
    std::string      last_error;         /* 最近错误（per-instance，ADR-0014） */
    std::vector<std::string*> kinds_store;   /* kinds 字符串存储（VM 释放时一并回收） */
    mq_script_module* current_module = nullptr; /* 当前模块加载/调用栈顶 */
    uint64_t         exec_ticks = 0;     /* 单次脚本调用的指令检查点计数（防死循环锁死主线程） */
    uint64_t         exec_limit = 5000ull;   /* 每次检查点 = 10000 QuickJS 字节码 → ~5000 万条字节码上限 */
    /* 原生 ESM（docs/34 P0）：loader 回调 + 模块缓存；键由 runtime 定义。 */
    mq_script_module_resolve_fn resolver = nullptr;
    mq_script_module_read_fn    reader = nullptr;
    void*                       loader_user = nullptr;
    std::unordered_map<std::string, struct JsEsmModule*> esm_modules;
    /* Schema 驱动的组件/结构体类绑定（原型按 type_id 懒建，零冷启动开销） */
    JSClassID comp_class_id = 0;
    JSClassID val_class_id = 0;
    JSClassID enum_ns_class_id = 0;
    JSValue   comp_base_proto = JS_UNDEFINED;
    mq_script_comp_host comp_host{};
    std::unordered_map<uint32_t, const mq_script_class_desc*> class_by_id;
    std::unordered_map<uint32_t, const mq_script_enum_desc*>  enum_by_id;
    std::map<std::string, std::map<std::string, const mq_script_enum_desc*>> enums_by_ns;
    std::unordered_map<uint32_t, JSValue> comp_protos;
    std::unordered_map<uint32_t, JSValue> enum_objs;
    struct JsValueCtor {
        const mq_script_value_ctor_desc* desc = nullptr;
        JSAtom atoms[4] = { JS_ATOM_NULL, JS_ATOM_NULL, JS_ATOM_NULL, JS_ATOM_NULL };
        JSValue proto = JS_UNDEFINED;
    };
    std::vector<JsValueCtor> value_ctors;
    JSAtom atom_xyzw[4] = { JS_ATOM_NULL, JS_ATOM_NULL, JS_ATOM_NULL, JS_ATOM_NULL };
    JSAtom atom_rgba[4] = { JS_ATOM_NULL, JS_ATOM_NULL, JS_ATOM_NULL, JS_ATOM_NULL };
    JSAtom atom_rect[4] = { JS_ATOM_NULL, JS_ATOM_NULL, JS_ATOM_NULL, JS_ATOM_NULL };
};

struct JsModule : mq_script_module {
    JSValue exports = JS_UNDEFINED;      /* { has, call }；闭包持有模块词法环境 */
    JSValue global = JS_UNDEFINED;       /* 模块专属 globalThis，原型为共享宿主全局 */
};

/* 原生 ESM 模块：ns = 模块命名空间，def = default 导出（定义/class/工厂）。 */
struct JsEsmModule : mq_script_module {
    std::string key;
    JSValue ns = JS_UNDEFINED;
    JSValue def = JS_UNDEFINED;
};

/* 每挂载点实例：this/self 就是 obj。 */
struct JsInstance : mq_script_instance {
    JSValue obj = JS_UNDEFINED;
    std::string last_error;
};

/* 公共指针 → 后端实例（公共首部在偏移 0；标准布局） */
static JsVm* S(mq_script_vm* vm) { return static_cast<JsVm*>(vm); }
static const JsVm* S(const mq_script_vm* vm) { return static_cast<const JsVm*>(vm); }

/* Math.random 的替代实现：走注入的引擎 RNG（未注入则退回 quickjs 默认种子路径）。 */
static JSValue js_math_random(JSContext* ctx, JSValueConst, int, JSValueConst*, int) {
    auto* vm = S(static_cast<mq_script_vm*>(JS_GetContextOpaque(ctx)));
    if (!vm || !S(vm)->rng) return JS_UNDEFINED;          // 由调用方决定行为
    const uint32_t v = S(vm)->rng(S(vm)->rng_user);
    return JS_NewFloat64(ctx, (double)v / 4294967296.0);
}

/* 值类型实参：接受 {x,y,z} / [x,y,z] / {r,g,b,a} / 连续 3 个数字。 */
static int read_value_arg(JSContext* ctx, JSValueConst v, int count, double* out) {
    /* 快路径：原生扁平 float 子结构句柄（如 tf.local.position / mat.base_color）直接拷贝分量 */
    if (auto* vm = S(static_cast<mq_script_vm*>(JS_GetContextOpaque(ctx)))) {
        if (vm->val_class_id != 0) {
            if (auto* box = static_cast<ScriptValueBox*>(JS_GetOpaque(v, vm->val_class_id))) {
                const int n = box->desc ? (int)box->desc->count : 0;
                for (int c = 0; c < count && c < 4; ++c) out[c] = (c < n) ? box->v[c] : 0.0;
                return 0;
            }
        }
        if (vm->comp_class_id != 0) {
            if (auto* h = static_cast<ScriptCompHandle*>(JS_GetOpaque(v, vm->comp_class_id))) {
                if (h->cls && h->cls->is_flat_float && h->cls->get_flat) {
                    void* p = resolve_comp_handle(h, vm->comp_host);
                    if (p) {
                        double tmp[4] = { 0, 0, 0, 0 };
                        h->cls->get_flat(p, tmp);
                        for (int c = 0; c < count && c < 4; ++c) out[c] = tmp[c];
                        return 0;
                    }
                }
            }
        }
    }
    if (JS_IsObject(v)) {
        static const char* const kNames[4] = { "x", "y", "z", "w" };
        static const char* const kColors[4] = { "r", "g", "b", "a" };
        bool any = false;
        for (int c = 0; c < count; ++c) {
            JSValue p = JS_GetPropertyStr(ctx, v, kNames[c]);
            if (JS_IsUndefined(p)) { JS_FreeValue(ctx, p); p = JS_GetPropertyUint32(ctx, v, (uint32_t)c); }
            if (JS_IsUndefined(p)) { JS_FreeValue(ctx, p); p = JS_GetPropertyStr(ctx, v, kColors[c]); }
            double d = 0.0;
            if (!JS_IsUndefined(p)) { JS_ToFloat64(ctx, &d, p); any = true; }
            JS_FreeValue(ctx, p);
            out[c] = d;
        }
        if (any) return 0;
        return 1;
    }
    return 1;
}

static int js_interrupt_cb(JSContext*, void* opaque) {
    auto* vm = static_cast<JsVm*>(opaque);
    if (!vm || vm->exec_limit == 0) return 0;
    if (++vm->exec_ticks > vm->exec_limit) return 1;
    return 0;
}

/* kinds 编组核心：'s' 字符串、'2'/'3'/'4' 值类型（对象/数组，或连续数字）、其余数值。 */
static int marshal_args(JSContext* ctx, const HostFn& h, int argc, JSValueConst* argv,
                        double* nums, int* nnum, const char** strs, bool* str_owned, int* nstr) {
    const size_t nkinds = std::strlen(h.kinds ? h.kinds : "");
    int ai = 0;
    for (size_t k = 0; k < nkinds; ++k) {
        const char kind = h.kinds[k];
        if (kind == 's') {
            if (*nstr >= 16) return 1;
            if (ai >= argc || JS_IsUndefined(argv[ai])) {
                if (ai < argc) ++ai;
                str_owned[*nstr] = false;
                strs[(*nstr)++] = "";
                continue;
            }
            const char* cs = JS_ToCString(ctx, argv[ai++]);
            str_owned[*nstr] = (cs != nullptr);
            strs[(*nstr)++] = cs ? cs : "";
            continue;
        }
        if (kind >= '2' && kind <= '4') {
            const int count = kind - '0';
            if (*nnum + count > 16 || ai >= argc) return 1;
            double v[4] = { 0, 0, 0, 0 };
            if (read_value_arg(ctx, argv[ai], count, v) == 0) {
                ++ai;
                for (int c = 0; c < count; ++c) nums[(*nnum)++] = v[c];
            } else {
                if (argc - ai < count) return 1;
                for (int c = 0; c < count; ++c) {
                    double d = 0.0;
                    JS_ToFloat64(ctx, &d, argv[ai++]);
                    nums[(*nnum)++] = d;
                }
            }
            continue;
        }
        if (*nnum >= 16) return 1;
        if (ai >= argc) {
            nums[(*nnum)++] = 0.0;
            continue;
        }
        double d = 0.0;
        JS_ToFloat64(ctx, &d, argv[ai++]);
        nums[(*nnum)++] = d;
    }
    return 0;
}

/* 值类型返回值：ret[] + "x,y,z" → { x, y, z }。 */
static JSValue value_result(JSContext* ctx, const HostFn& h, const double* ret) {
    JSValue obj = JS_NewObject(ctx);
    const char* p = h.value_names ? h.value_names : "";
    int i = 0;
    while (*p && i < h.value_count && i < 16) {
        const char* comma = std::strchr(p, ',');
        const size_t len = comma ? (size_t)(comma - p) : std::strlen(p);
        if (len > 0 && len < 32) {
            char name[32];
            std::memcpy(name, p, len);
            name[len] = '\0';
            JS_SetPropertyStr(ctx, obj, name, JS_NewFloat64(ctx, ret[i]));
        }
        ++i;
        if (!comma) break;
        p = comma + 1;
    }
    return obj;
}

/* 统一 trampoline：用 magic 作为 HostFn 下标。 */
/* 通用编组：按 kinds 拆分 JS 实参为数值/字符串数组后调用宿主（docs/21 §6.1）。
 * '2'/'3'/'4' = 具名 struct 值（Vec2/Vec3/Vec4），对象/数组或连续数字两种写法。 */
static JSValue multi_trampoline(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int magic) {
    auto* vm = S(static_cast<mq_script_vm*>(JS_GetContextOpaque(ctx)));
    if (!vm || magic < 0 || magic >= (int)S(vm)->fns.size()) return JS_UNDEFINED;
    HostFn& h = S(vm)->fns[(size_t)magic];
    double nums[16] = { 0 };
    const char* strs[16] = { nullptr };
    bool str_owned[16] = { false };
    int nnum = 0, nstr = 0;
    if (marshal_args(ctx, h, argc, argv, nums, &nnum, strs, str_owned, &nstr) != 0) {
        for (int i = 0; i < nstr; ++i) if (str_owned[i] && strs[i]) JS_FreeCString(ctx, strs[i]);
        return JS_ThrowTypeError(ctx, "not enough arguments");
    }
    double ret[16] = { 0 };
    int rc = 0;
    std::vector<char> sbuf;
    if (h.kind == HostFn::MultiRetStr) {
        sbuf.assign(65536, '\0');
        rc = h.multi_ret_str(h.user, nnum, nums, nstr, strs, sbuf.data(), (int)sbuf.size());
    }
    else rc = h.multi(h.user, nnum, nums, nstr, strs, ret);
    for (int i = 0; i < nstr; ++i) if (str_owned[i] && strs[i]) JS_FreeCString(ctx, strs[i]);
    if (rc != 0) return JS_EXCEPTION;
    if (h.kind == HostFn::MultiRetStr) return JS_NewString(ctx, sbuf.data());
    if (h.kind == HostFn::Value) return value_result(ctx, h, ret);
    return JS_NewFloat64(ctx, ret[0]);
}

/* ============================================================================
 * Schema 驱动的组件 / 结构体原生对象绑定（QuickJS 原型 getter/setter）
 * ==========================================================================*/

static JSValue make_comp_handle_js(JSContext* ctx, JsVm* vm,
                                   int32_t entity_id, uint32_t root_type_id,
                                   uint32_t byte_offset, uint32_t type_id,
                                   uint64_t epoch, void* ptr, uint32_t read_only = 0);
static bool js_write_struct_from_val(JSContext* ctx, JsVm* vm, void* dst,
                                     const mq_script_class_desc* cls, JSValueConst val,
                                     int depth);
static JSValue js_snapshot_struct(JSContext* ctx, JsVm* vm, const void* src,
                                  const mq_script_class_desc* cls, int depth);

static void js_comp_finalizer(JSRuntime* rt, JSValueConst val) {
    JSClassID cid = JS_GetClassID(val);
    auto* h = static_cast<ScriptCompHandle*>(JS_GetOpaque(val, cid));
    if (h) js_free_rt(rt, h);
}

static void js_val_finalizer(JSRuntime* rt, JSValueConst val) {
    JSClassID cid = JS_GetClassID(val);
    auto* box = static_cast<ScriptValueBox*>(JS_GetOpaque(val, cid));
    if (box) js_free_rt(rt, box);
}

static JSValue js_val_prop_get(JSContext* ctx, JSValueConst this_val, int magic) {
    auto* vm = S(static_cast<mq_script_vm*>(JS_GetContextOpaque(ctx)));
    if (!vm || magic < 0 || magic >= 4) return JS_UNDEFINED;
    auto* box = static_cast<ScriptValueBox*>(JS_GetOpaque(this_val, vm->val_class_id));
    return box ? JS_NewFloat64(ctx, box->v[magic]) : JS_UNDEFINED;
}

static JSValue js_val_prop_set(JSContext* ctx, JSValueConst this_val, JSValueConst val, int magic) {
    auto* vm = S(static_cast<mq_script_vm*>(JS_GetContextOpaque(ctx)));
    if (!vm || magic < 0 || magic >= 4) return JS_UNDEFINED;
    auto* box = static_cast<ScriptValueBox*>(JS_GetOpaque(this_val, vm->val_class_id));
    if (!box) return JS_UNDEFINED;
    double d = 0.0;
    if (JS_ToFloat64(ctx, &d, val) == 0) box->v[magic] = d;
    return JS_UNDEFINED;
}

static JSValue js_val_to_json(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    auto* vm = S(static_cast<mq_script_vm*>(JS_GetContextOpaque(ctx)));
    if (!vm) return JS_NULL;
    auto* box = static_cast<ScriptValueBox*>(JS_GetOpaque(this_val, vm->val_class_id));
    if (!box || !box->desc) return JS_NULL;
    JSValue out = JS_NewObject(ctx);
    for (uint32_t i = 0; i < box->desc->count && i < 4; ++i) {
        JS_SetPropertyStr(ctx, out, box->desc->fields[i], JS_NewFloat64(ctx, box->v[i]));
    }
    return out;
}

static JSValue js_val_to_string(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    auto* vm = S(static_cast<mq_script_vm*>(JS_GetContextOpaque(ctx)));
    if (!vm) return JS_NewString(ctx, "[Value]");
    auto* box = static_cast<ScriptValueBox*>(JS_GetOpaque(this_val, vm->val_class_id));
    if (!box || !box->desc) return JS_NewString(ctx, "[Value]");
    char buf[128];
    if (box->desc->count == 2)
        std::snprintf(buf, sizeof buf, "%s(%.4g, %.4g)", box->desc->name, box->v[0], box->v[1]);
    else if (box->desc->count == 3)
        std::snprintf(buf, sizeof buf, "%s(%.4g, %.4g, %.4g)", box->desc->name, box->v[0], box->v[1], box->v[2]);
    else
        std::snprintf(buf, sizeof buf, "%s(%.4g, %.4g, %.4g, %.4g)", box->desc->name, box->v[0], box->v[1], box->v[2], box->v[3]);
    return JS_NewString(ctx, buf);
}

static JSValue js_comp_get_valid(JSContext* ctx, JSValueConst this_val) {
    auto* vm = S(static_cast<mq_script_vm*>(JS_GetContextOpaque(ctx)));
    if (!vm) return JS_FALSE;
    auto* h = static_cast<ScriptCompHandle*>(JS_GetOpaque(this_val, vm->comp_class_id));
    return JS_NewBool(ctx, h && resolve_comp_handle(h, vm->comp_host) != nullptr);
}

static JSValue js_comp_get_entity_id(JSContext* ctx, JSValueConst this_val) {
    auto* vm = S(static_cast<mq_script_vm*>(JS_GetContextOpaque(ctx)));
    if (!vm) return JS_NewInt32(ctx, -1);
    auto* h = static_cast<ScriptCompHandle*>(JS_GetOpaque(this_val, vm->comp_class_id));
    return JS_NewInt32(ctx, h ? h->entity_id : -1);
}

static JSValue js_comp_get_type_name(JSContext* ctx, JSValueConst this_val) {
    auto* vm = S(static_cast<mq_script_vm*>(JS_GetContextOpaque(ctx)));
    if (!vm) return JS_NewString(ctx, "");
    auto* h = static_cast<ScriptCompHandle*>(JS_GetOpaque(this_val, vm->comp_class_id));
    return JS_NewString(ctx, (h && h->cls && h->cls->name) ? h->cls->name : "");
}

static JSValue js_comp_to_string(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    auto* vm = S(static_cast<mq_script_vm*>(JS_GetContextOpaque(ctx)));
    if (!vm) return JS_NewString(ctx, "[Component]");
    auto* h = static_cast<ScriptCompHandle*>(JS_GetOpaque(this_val, vm->comp_class_id));
    char buf[160];
    if (h && h->cls && h->cls->name) {
        std::snprintf(buf, sizeof buf, "[Component %s #%d]", h->cls->name, (int)h->entity_id);
    } else if (h) {
        std::snprintf(buf, sizeof buf, "[Component #%d]", (int)h->entity_id);
    } else {
        std::snprintf(buf, sizeof buf, "[Component]");
    }
    return JS_NewString(ctx, buf);
}

/* 兼容历史脚本 `if (node_add_component(id, comp) <= 0)`：数值比较走 hint="number" → 1/0。 */
static JSValue js_comp_value_of(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    auto* vm = S(static_cast<mq_script_vm*>(JS_GetContextOpaque(ctx)));
    if (!vm) return JS_NewInt32(ctx, 0);
    auto* h = static_cast<ScriptCompHandle*>(JS_GetOpaque(this_val, vm->comp_class_id));
    return JS_NewInt32(ctx, (h && resolve_comp_handle(h, vm->comp_host) != nullptr) ? 1 : 0);
}

static JSValue js_comp_to_primitive(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc >= 1) {
        const char* hint = JS_ToCString(ctx, argv[0]);
        const bool is_num = hint && std::strcmp(hint, "number") == 0;
        if (hint) JS_FreeCString(ctx, hint);
        if (is_num) return js_comp_value_of(ctx, this_val, 0, nullptr);
    }
    return js_comp_to_string(ctx, this_val, 0, nullptr);
}

static JSValue js_read_prop_snapshot(JSContext* ctx, JsVm* vm, const void* obj,
                                     const mq_script_prop_desc& prop, int depth) {
    switch (prop.kind) {
        case MQ_SCRIPT_PROP_NUM:
        case MQ_SCRIPT_PROP_ENUM:
            return prop.get_num ? JS_NewFloat64(ctx, prop.get_num(obj)) : JS_UNDEFINED;
        case MQ_SCRIPT_PROP_BOOL:
            return prop.get_bool ? JS_NewBool(ctx, prop.get_bool(obj) != 0) : JS_UNDEFINED;
        case MQ_SCRIPT_PROP_STR: {
            const char* s = prop.get_str ? prop.get_str(obj) : "";
            return JS_NewString(ctx, s ? s : "");
        }
        case MQ_SCRIPT_PROP_STRUCT: {
            const mq_script_class_desc* sub = prop.sub_class;
            if (!sub) {
                auto it = vm->class_by_id.find(prop.sub_type_id);
                if (it != vm->class_by_id.end()) sub = it->second;
            }
            if (!sub) return JS_UNDEFINED;
            return js_snapshot_struct(ctx, vm, static_cast<const uint8_t*>(obj) + prop.offset,
                                      sub, depth + 1);
        }
        case MQ_SCRIPT_PROP_ARRAY_FIXED:
        case MQ_SCRIPT_PROP_ARRAY_DYN: {
            if (!prop.arr_len) return JS_NewArray(ctx);
            const uint32_t len = prop.arr_len(obj);
            JSValue arr = JS_NewArray(ctx);
            if (JS_IsException(arr)) return arr;
            if (prop.elem_kind == MQ_SCRIPT_ELEM_NUM && prop.arr_get_num) {
                for (uint32_t i = 0; i < len; ++i)
                    JS_SetPropertyUint32(ctx, arr, i, JS_NewFloat64(ctx, prop.arr_get_num(obj, i)));
            } else if (prop.elem_kind == MQ_SCRIPT_ELEM_STR && prop.arr_get_str) {
                for (uint32_t i = 0; i < len; ++i) {
                    const char* s = prop.arr_get_str(obj, i);
                    JS_SetPropertyUint32(ctx, arr, i, JS_NewString(ctx, s ? s : ""));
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
                        JSValue ev = ep ? js_snapshot_struct(ctx, vm, ep, sub, depth + 1) : JS_NULL;
                        JS_SetPropertyUint32(ctx, arr, i, ev);
                    }
                }
            }
            return arr;
        }
        default:
            return JS_UNDEFINED;
    }
}

static JSValue js_snapshot_struct(JSContext* ctx, JsVm* vm, const void* src,
                                  const mq_script_class_desc* cls, int depth) {
    if (!src || !cls || depth > 6) return JS_NULL;
    JSValue out = JS_NewObject(ctx);
    if (JS_IsException(out)) return out;
    for (uint32_t i = 0; i < cls->prop_count; ++i) {
        JSValue v = js_read_prop_snapshot(ctx, vm, src, cls->props[i], depth);
        JS_SetPropertyStr(ctx, out, cls->props[i].name, v);
    }
    return out;
}

static JSValue js_comp_to_json(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    auto* vm = S(static_cast<mq_script_vm*>(JS_GetContextOpaque(ctx)));
    if (!vm) return JS_NULL;
    auto* h = static_cast<ScriptCompHandle*>(JS_GetOpaque(this_val, vm->comp_class_id));
    if (!h || !h->cls) return JS_NULL;
    void* p = resolve_comp_handle(h, vm->comp_host);
    if (!p) return JS_NULL;
    return js_snapshot_struct(ctx, vm, p, h->cls, 0);
}

static bool js_write_prop_val(JSContext* ctx, JsVm* vm, void* obj,
                              const mq_script_prop_desc& prop, JSValueConst val,
                              ScriptCompHandle* root_h, int depth) {
    if (prop.flags & 2u) return false; /* readonly */
    switch (prop.kind) {
        case MQ_SCRIPT_PROP_NUM: {
            if (!prop.set_num) return false;
            double d = 0.0;
            if (JS_ToFloat64(ctx, &d, val) != 0) return false;
            prop.set_num(obj, d);
            return true;
        }
        case MQ_SCRIPT_PROP_BOOL: {
            if (!prop.set_bool) return false;
            const int b = JS_ToBool(ctx, val);
            if (b < 0) return false;
            prop.set_bool(obj, b ? 1 : 0);
            return true;
        }
        case MQ_SCRIPT_PROP_ENUM: {
            if (!prop.set_num) return false;
            if (JS_IsString(val)) {
                const char* s = JS_ToCString(ctx, val);
                double ev = 0.0;
                bool ok = false;
                if (s) {
                    const mq_script_enum_desc* ed = prop.enum_desc;
                    if (!ed) {
                        auto it = vm->enum_by_id.find(prop.sub_type_id);
                        if (it != vm->enum_by_id.end()) ed = it->second;
                    }
                    if (ed) ok = lookup_enum_by_name(ed, s, &ev);
                    JS_FreeCString(ctx, s);
                }
                if (ok) prop.set_num(obj, ev);
                return ok;
            }
            double d = 0.0;
            if (JS_ToFloat64(ctx, &d, val) != 0) return false;
            prop.set_num(obj, d);
            return true;
        }
        case MQ_SCRIPT_PROP_STR: {
            if (!prop.set_str) return false;
            const char* s = JS_IsUndefined(val) || JS_IsNull(val) ? nullptr : JS_ToCString(ctx, val);
            const char* text = s ? s : "";
            prop.set_str(obj, text);
            if (root_h && root_h->byte_offset == 0 && vm->comp_host.on_str_set) {
                vm->comp_host.on_str_set(vm->comp_host.user, root_h->entity_id,
                                         root_h->root_type_id, prop.name, text);
            }
            if (s) JS_FreeCString(ctx, s);
            return true;
        }
        case MQ_SCRIPT_PROP_STRUCT: {
            const mq_script_class_desc* sub = prop.sub_class;
            if (!sub) {
                auto it = vm->class_by_id.find(prop.sub_type_id);
                if (it != vm->class_by_id.end()) sub = it->second;
            }
            if (!sub) return false;
            return js_write_struct_from_val(ctx, vm, static_cast<uint8_t*>(obj) + prop.offset,
                                            sub, val, depth + 1);
        }
        case MQ_SCRIPT_PROP_ARRAY_FIXED:
        case MQ_SCRIPT_PROP_ARRAY_DYN: {
            if (!JS_IsObject(val)) return false;
            int64_t len64 = 0;
            if (JS_GetLength(ctx, val, &len64) != 0 || len64 < 0) return false;
            uint32_t n = static_cast<uint32_t>(len64);
            if (prop.kind == MQ_SCRIPT_PROP_ARRAY_DYN) {
                if (!prop.arr_resize) return false;
                prop.arr_resize(obj, n);
            } else {
                if (n > prop.count) n = prop.count;
            }
            if (prop.elem_kind == MQ_SCRIPT_ELEM_NUM && prop.arr_set_num) {
                for (uint32_t i = 0; i < n; ++i) {
                    JSValue ev = JS_GetPropertyUint32(ctx, val, i);
                    double d = 0.0;
                    if (JS_ToFloat64(ctx, &d, ev) == 0) prop.arr_set_num(obj, i, d);
                    JS_FreeValue(ctx, ev);
                }
                return true;
            }
            if (prop.elem_kind == MQ_SCRIPT_ELEM_STR && prop.arr_set_str) {
                for (uint32_t i = 0; i < n; ++i) {
                    JSValue ev = JS_GetPropertyUint32(ctx, val, i);
                    const char* s = JS_ToCString(ctx, ev);
                    prop.arr_set_str(obj, i, s ? s : "");
                    if (s) JS_FreeCString(ctx, s);
                    JS_FreeValue(ctx, ev);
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
                    JSValue ev = JS_GetPropertyUint32(ctx, val, i);
                    js_write_struct_from_val(ctx, vm, ep, sub, ev, depth + 1);
                    JS_FreeValue(ctx, ev);
                }
                return true;
            }
            return false;
        }
        default:
            return false;
    }
}

static bool js_write_struct_from_val(JSContext* ctx, JsVm* vm, void* dst,
                                     const mq_script_class_desc* cls, JSValueConst val,
                                     int depth) {
    if (!dst || !cls || depth > 8) return false;
    /* 极速路径 0：RHS 是 vec2/vec3/vec4/color/rgba/quat/rect 原生值箱（零属性查询） */
    if (cls->is_flat_float && cls->set_flat && vm->val_class_id != 0) {
        if (auto* box = static_cast<ScriptValueBox*>(JS_GetOpaque(val, vm->val_class_id))) {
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
    /* 快路径 1：RHS 为原生句柄 */
    if (auto* src_h = static_cast<ScriptCompHandle*>(JS_GetOpaque(val, vm->comp_class_id))) {
        if (src_h->cls == cls) {
            void* src_p = resolve_comp_handle(src_h, vm->comp_host);
            if (src_p && cls->copy_assign) { cls->copy_assign(dst, src_p); return true; }
            return false;
        }
        if (cls->is_flat_float && src_h->cls && src_h->cls->is_flat_float &&
            cls->set_flat && src_h->cls->get_flat) {
            void* src_p = resolve_comp_handle(src_h, vm->comp_host);
            if (!src_p) return false;
            double vals[4] = { cls->flat_defaults[0], cls->flat_defaults[1],
                               cls->flat_defaults[2], cls->flat_defaults[3] };
            double sv[4] = { 0, 0, 0, 0 };
            src_h->cls->get_flat(src_p, sv);
            const uint32_t n = src_h->cls->prop_count < cls->prop_count ? src_h->cls->prop_count : cls->prop_count;
            for (uint32_t i = 0; i < n && i < 4; ++i) vals[i] = sv[i];
            cls->set_flat(dst, vals);
            return true;
        }
    }
    if (!JS_IsObject(val)) return false;
    /* 快路径 2：扁平 float POD（Vec2/3/4, Color, Rgba, Quat, Rect）用缓存 JSAtom 直读 */
    if (cls->is_flat_float && cls->set_flat) {
        double vals[4] = { cls->flat_defaults[0], cls->flat_defaults[1],
                           cls->flat_defaults[2], cls->flat_defaults[3] };
        const uint32_t n = cls->prop_count <= 4 ? cls->prop_count : 4;
        const bool is_arr = JS_IsArray(val);
        for (uint32_t i = 0; i < n; ++i) {
            JSValue p = JS_UNDEFINED;
            if (is_arr) {
                p = JS_GetPropertyUint32(ctx, val, i);
            } else {
                const char* fname = cls->props[i].name;
                JSAtom primary = JS_ATOM_NULL;
                if (fname[0] == 'x' && fname[1] == '\0') primary = vm->atom_xyzw[0];
                else if (fname[0] == 'y' && fname[1] == '\0') primary = vm->atom_xyzw[1];
                else if (fname[0] == 'z' && fname[1] == '\0') primary = vm->atom_xyzw[2];
                else if (fname[0] == 'w' && fname[1] == '\0') primary = vm->atom_xyzw[3];
                else if (fname[0] == 'r' && fname[1] == '\0') primary = vm->atom_rgba[0];
                else if (fname[0] == 'g' && fname[1] == '\0') primary = vm->atom_rgba[1];
                else if (fname[0] == 'b' && fname[1] == '\0') primary = vm->atom_rgba[2];
                else if (fname[0] == 'a' && fname[1] == '\0') primary = vm->atom_rgba[3];
                else if (std::strcmp(fname, "width") == 0) primary = vm->atom_rect[2];
                else if (std::strcmp(fname, "height") == 0) primary = vm->atom_rect[3];
                if (primary != JS_ATOM_NULL) p = JS_GetProperty(ctx, val, primary);
                else p = JS_GetPropertyStr(ctx, val, fname);
                if (JS_IsUndefined(p)) {
                    JS_FreeValue(ctx, p);
                    p = JS_GetPropertyUint32(ctx, val, i);
                }
                if (JS_IsUndefined(p)) {
                    JS_FreeValue(ctx, p);
                    JSAtom alt = (primary == vm->atom_rgba[i]) ? vm->atom_xyzw[i] : vm->atom_rgba[i];
                    if (alt != JS_ATOM_NULL) p = JS_GetProperty(ctx, val, alt);
                }
            }
            if (!JS_IsUndefined(p) && !JS_IsNull(p)) {
                double d = 0.0;
                if (JS_ToFloat64(ctx, &d, p) == 0) vals[i] = d;
            }
            JS_FreeValue(ctx, p);
        }
        cls->set_flat(dst, vals);
        return true;
    }
    /* 通用嵌套结构体：先置默认值，再按存在的字段递归写入 */
    if (cls->assign_default) cls->assign_default(dst);
    for (uint32_t i = 0; i < cls->prop_count; ++i) {
        const mq_script_prop_desc& prop = cls->props[i];
        if (prop.flags & 2u) continue;
        JSValue fv = JS_GetPropertyStr(ctx, val, prop.name);
        if (!JS_IsUndefined(fv)) {
            js_write_prop_val(ctx, vm, dst, prop, fv, nullptr, depth + 1);
        }
        JS_FreeValue(ctx, fv);
    }
    return true;
}

static JSValue js_comp_prop_get(JSContext* ctx, JSValueConst this_val, int magic) {
    auto* vm = S(static_cast<mq_script_vm*>(JS_GetContextOpaque(ctx)));
    if (!vm) return JS_UNDEFINED;
    auto* h = static_cast<ScriptCompHandle*>(JS_GetOpaque(this_val, vm->comp_class_id));
    if (!h || !h->cls || magic < 0 || (uint32_t)magic >= h->cls->prop_count) return JS_UNDEFINED;
    void* obj = resolve_comp_handle(h, vm->comp_host);
    if (!obj) return JS_UNDEFINED;
    const mq_script_prop_desc& prop = h->cls->props[(uint32_t)magic];
    if (prop.kind == MQ_SCRIPT_PROP_STRUCT) {
        return make_comp_handle_js(ctx, vm, h->entity_id, h->root_type_id,
                                   h->byte_offset + prop.offset, prop.sub_type_id,
                                   h->cached_epoch, static_cast<uint8_t*>(obj) + prop.offset,
                                   (h->read_only || (prop.flags & 2u)) ? 1u : 0u);
    }
    return js_read_prop_snapshot(ctx, vm, obj, prop, 0);
}

static JSValue js_comp_prop_set(JSContext* ctx, JSValueConst this_val, JSValueConst val, int magic) {
    auto* vm = S(static_cast<mq_script_vm*>(JS_GetContextOpaque(ctx)));
    if (!vm) return JS_UNDEFINED;
    auto* h = static_cast<ScriptCompHandle*>(JS_GetOpaque(this_val, vm->comp_class_id));
    if (!h || !h->cls || magic < 0 || (uint32_t)magic >= h->cls->prop_count) return JS_UNDEFINED;
    if (h->read_only) return JS_ThrowTypeError(ctx, "cannot modify read-only struct property");
    void* obj = resolve_comp_handle(h, vm->comp_host);
    if (!obj) return JS_UNDEFINED;
    const mq_script_prop_desc& prop = h->cls->props[(uint32_t)magic];
    (void)js_write_prop_val(ctx, vm, obj, prop, val, h, 0);
    return JS_UNDEFINED;
}

static void ensure_comp_base_proto(JSContext* ctx, JsVm* vm) {
    if (!JS_IsUndefined(vm->comp_base_proto)) return;
    JSValue base = JS_NewObject(ctx);
    {
        JSCFunctionType g{};
        g.getter = js_comp_get_valid;
        JSAtom a = JS_NewAtom(ctx, "valid");
        JS_DefinePropertyGetSet(ctx, base, a,
                                JS_NewCFunction2(ctx, g.generic, "valid", 0, JS_CFUNC_getter, 0),
                                JS_UNDEFINED, JS_PROP_CONFIGURABLE);
        JS_FreeAtom(ctx, a);
    }
    {
        JSCFunctionType g{};
        g.getter = js_comp_get_entity_id;
        JSAtom a = JS_NewAtom(ctx, "entity_id");
        JS_DefinePropertyGetSet(ctx, base, a,
                                JS_NewCFunction2(ctx, g.generic, "entity_id", 0, JS_CFUNC_getter, 0),
                                JS_UNDEFINED, JS_PROP_CONFIGURABLE);
        JS_FreeAtom(ctx, a);
    }
    {
        JSCFunctionType g{};
        g.getter = js_comp_get_type_name;
        JSAtom a = JS_NewAtom(ctx, "type_name");
        JS_DefinePropertyGetSet(ctx, base, a,
                                JS_NewCFunction2(ctx, g.generic, "type_name", 0, JS_CFUNC_getter, 0),
                                JS_UNDEFINED, JS_PROP_CONFIGURABLE);
        JS_FreeAtom(ctx, a);
    }
    JS_DefinePropertyValueStr(ctx, base, "toString",
                              JS_NewCFunction(ctx, js_comp_to_string, "toString", 0),
                              JS_PROP_CONFIGURABLE | JS_PROP_WRITABLE);
    JS_DefinePropertyValueStr(ctx, base, "valueOf",
                              JS_NewCFunction(ctx, js_comp_value_of, "valueOf", 0),
                              JS_PROP_CONFIGURABLE | JS_PROP_WRITABLE);
    JS_DefinePropertyValueStr(ctx, base, "toJSON",
                              JS_NewCFunction(ctx, js_comp_to_json, "toJSON", 0),
                              JS_PROP_CONFIGURABLE | JS_PROP_WRITABLE);
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue sym_ctor = JS_GetPropertyStr(ctx, global, "Symbol");
    JSValue sym_tp = JS_GetPropertyStr(ctx, sym_ctor, "toPrimitive");
    if (JS_IsSymbol(sym_tp)) {
        JSAtom tp_atom = JS_ValueToAtom(ctx, sym_tp);
        JS_DefinePropertyValue(ctx, base, tp_atom,
                               JS_NewCFunction(ctx, js_comp_to_primitive, "[Symbol.toPrimitive]", 1),
                               JS_PROP_CONFIGURABLE);
        JS_FreeAtom(ctx, tp_atom);
    }
    JS_FreeValue(ctx, sym_tp);
    JS_FreeValue(ctx, sym_ctor);
    JS_FreeValue(ctx, global);
    vm->comp_base_proto = base;
}

static JSValue get_or_create_comp_proto(JSContext* ctx, JsVm* vm, uint32_t type_id) {
    auto pit = vm->comp_protos.find(type_id);
    if (pit != vm->comp_protos.end()) return pit->second;
    ensure_comp_base_proto(ctx, vm);
    JSValue proto = JS_NewObjectProto(ctx, vm->comp_base_proto);
    if (JS_IsException(proto)) return proto;
    auto cit = vm->class_by_id.find(type_id);
    if (cit != vm->class_by_id.end() && cit->second) {
        const mq_script_class_desc* cls = cit->second;
        for (uint32_t i = 0; i < cls->prop_count; ++i) {
            const mq_script_prop_desc& prop = cls->props[i];
            const bool writable = (prop.flags & 2u) == 0u;
            JSCFunctionType gft{}, sft{};
            gft.getter_magic = js_comp_prop_get;
            sft.setter_magic = js_comp_prop_set;
            JSValue getter = JS_NewCFunction2(ctx, gft.generic, prop.name, 0, JS_CFUNC_getter_magic, (int)i);
            JSValue setter = writable
                ? JS_NewCFunction2(ctx, sft.generic, prop.name, 1, JS_CFUNC_setter_magic, (int)i)
                : JS_UNDEFINED;
            JSAtom atom = JS_NewAtom(ctx, prop.name);
            JS_DefinePropertyGetSet(ctx, proto, atom, getter, setter,
                                    JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE);
            JS_FreeAtom(ctx, atom);
        }
    }
    vm->comp_protos[type_id] = proto;
    return proto;
}

static JSValue make_comp_handle_js(JSContext* ctx, JsVm* vm,
                                   int32_t entity_id, uint32_t root_type_id,
                                   uint32_t byte_offset, uint32_t type_id,
                                   uint64_t epoch, void* ptr, uint32_t read_only) {
    if (vm->comp_class_id == 0) {
        JS_NewClassID(vm->rt, &vm->comp_class_id);
        JSClassDef def{};
        def.class_name = "MaqueComponent";
        def.finalizer = js_comp_finalizer;
        JS_NewClass(vm->rt, vm->comp_class_id, &def);
    }
    JSValue proto = get_or_create_comp_proto(ctx, vm, type_id);
    if (JS_IsException(proto)) return JS_EXCEPTION;
    JSValue obj = JS_NewObjectProtoClass(ctx, proto, vm->comp_class_id);
    if (JS_IsException(obj)) return JS_EXCEPTION;
    auto* h = static_cast<ScriptCompHandle*>(js_malloc(ctx, sizeof(ScriptCompHandle)));
    if (!h) { JS_FreeValue(ctx, obj); return JS_ThrowOutOfMemory(ctx); }
    h->entity_id = entity_id;
    h->root_type_id = root_type_id;
    h->byte_offset = byte_offset;
    h->read_only = read_only;
    auto it = vm->class_by_id.find(type_id);
    h->cls = (it != vm->class_by_id.end()) ? it->second : nullptr;
    h->cached_epoch = epoch;
    h->cached_ptr = ptr;
    JS_SetOpaque(obj, h);
    return obj;
}

static JSValue comp_trampoline(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int magic) {
    auto* vm = S(static_cast<mq_script_vm*>(JS_GetContextOpaque(ctx)));
    if (!vm || magic < 0 || magic >= (int)vm->fns.size()) return JS_NULL;
    HostFn& h = vm->fns[(size_t)magic];
    double nums[16] = { 0 };
    const char* strs[16] = { nullptr };
    bool str_owned[16] = { false };
    int nnum = 0, nstr = 0;
    if (marshal_args(ctx, h, argc, argv, nums, &nnum, strs, str_owned, &nstr) != 0) {
        for (int i = 0; i < nstr; ++i) if (str_owned[i] && strs[i]) JS_FreeCString(ctx, strs[i]);
        return JS_ThrowTypeError(ctx, "not enough arguments");
    }
    mq_script_comp_ref ref{ -1, 0u, 0ull, nullptr };
    const int rc = h.comp ? h.comp(h.user, nnum, nums, nstr, strs, &ref) : 1;
    for (int i = 0; i < nstr; ++i) if (str_owned[i] && strs[i]) JS_FreeCString(ctx, strs[i]);
    if (rc != 0) return JS_EXCEPTION;
    if (ref.entity_id < 0 || ref.type_id == 0) return JS_NULL;
    return make_comp_handle_js(ctx, vm, ref.entity_id, ref.type_id, 0u, ref.type_id, ref.epoch, ref.ptr);
}

/* 值类型构造器：vec2/vec3/vec4/color/rgba/quat/rect（用缓存 JSAtom 零哈希构造对象）。 */
static JSValue js_value_ctor(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int magic) {
    auto* vm = S(static_cast<mq_script_vm*>(JS_GetContextOpaque(ctx)));
    if (!vm || magic < 0 || magic >= (int)vm->value_ctors.size()) return JS_UNDEFINED;
    auto& vc = vm->value_ctors[(size_t)magic];
    if (!vc.desc) return JS_UNDEFINED;
    if (vm->val_class_id == 0) {
        JS_NewClassID(vm->rt, &vm->val_class_id);
        JSClassDef def{};
        def.class_name = "MaqueValue";
        def.finalizer = js_val_finalizer;
        JS_NewClass(vm->rt, vm->val_class_id, &def);
    }
    if (JS_IsUndefined(vc.proto)) {
        JSValue p = JS_NewObject(ctx);
        for (uint32_t i = 0; i < vc.desc->count && i < 4; ++i) {
            JSCFunctionType gft{}, sft{};
            gft.getter_magic = js_val_prop_get;
            sft.setter_magic = js_val_prop_set;
            JSValue g = JS_NewCFunction2(ctx, gft.generic, vc.desc->fields[i], 0, JS_CFUNC_getter_magic, (int)i);
            JSValue s = JS_NewCFunction2(ctx, sft.generic, vc.desc->fields[i], 1, JS_CFUNC_setter_magic, (int)i);
            JS_DefinePropertyGetSet(ctx, p, vc.atoms[i], g, s, JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE);
        }
        JS_DefinePropertyValueStr(ctx, p, "toJSON", JS_NewCFunction(ctx, js_val_to_json, "toJSON", 0),
                                  JS_PROP_CONFIGURABLE | JS_PROP_WRITABLE);
        JS_DefinePropertyValueStr(ctx, p, "toString", JS_NewCFunction(ctx, js_val_to_string, "toString", 0),
                                  JS_PROP_CONFIGURABLE | JS_PROP_WRITABLE);
        vc.proto = p;
    }
    JSValue obj = JS_NewObjectProtoClass(ctx, vc.proto, vm->val_class_id);
    if (JS_IsException(obj)) return obj;
    auto* box = static_cast<ScriptValueBox*>(js_malloc(ctx, sizeof(ScriptValueBox)));
    if (!box) { JS_FreeValue(ctx, obj); return JS_ThrowOutOfMemory(ctx); }
    box->desc = vc.desc;
    for (uint32_t i = 0; i < vc.desc->count && i < 4; ++i) {
        double d = vc.desc->defaults[i];
        if ((int)i < argc && !JS_IsUndefined(argv[i]) && !JS_IsNull(argv[i])) {
            JS_ToFloat64(ctx, &d, argv[i]);
        }
        box->v[i] = d;
    }
    JS_SetOpaque(obj, box);
    return obj;
}

/* 懒加载枚举命名空间对象（render.MeshGeometry.Cube 等；冷启动仅 10 个空壳对象）。 */
static int js_enum_ns_get_own_property(JSContext* ctx, JSPropertyDescriptor* desc,
                                       JSValueConst obj, JSAtom prop) {
    auto* vm = S(static_cast<mq_script_vm*>(JS_GetContextOpaque(ctx)));
    if (!vm) return 0;
    const char* ns = static_cast<const char*>(JS_GetOpaque(obj, vm->enum_ns_class_id));
    if (!ns) return 0;
    const char* key = JS_AtomToCString(ctx, prop);
    if (!key) return -1;
    const mq_script_enum_desc* ed = nullptr;
    auto nit = vm->enums_by_ns.find(ns);
    if (nit != vm->enums_by_ns.end()) {
        auto eit = nit->second.find(key);
        if (eit != nit->second.end()) ed = eit->second;
    }
    JS_FreeCString(ctx, key);
    if (!ed) return 0;
    if (desc) {
        JSValue ev = JS_UNDEFINED;
        auto cit = vm->enum_objs.find(ed->type_id);
        if (cit != vm->enum_objs.end()) {
            ev = JS_DupValue(ctx, cit->second);
        } else {
            ev = JS_NewObject(ctx);
            for (uint32_t i = 0; i < ed->value_count; ++i) {
                JS_DefinePropertyValueStr(ctx, ev, ed->values[i].name,
                                          JS_NewInt64(ctx, ed->values[i].value),
                                          JS_PROP_ENUMERABLE);
            }
            vm->enum_objs[ed->type_id] = JS_DupValue(ctx, ev);
        }
        desc->flags = JS_PROP_ENUMERABLE | JS_PROP_CONFIGURABLE;
        desc->value = ev;
        desc->getter = JS_UNDEFINED;
        desc->setter = JS_UNDEFINED;
    }
    return 1;
}

static int js_enum_ns_get_own_property_names(JSContext* ctx, JSPropertyEnum** ptab,
                                             uint32_t* plen, JSValueConst obj) {
    auto* vm = S(static_cast<mq_script_vm*>(JS_GetContextOpaque(ctx)));
    *ptab = nullptr; *plen = 0;
    if (!vm) return 0;
    const char* ns = static_cast<const char*>(JS_GetOpaque(obj, vm->enum_ns_class_id));
    if (!ns) return 0;
    auto nit = vm->enums_by_ns.find(ns);
    if (nit == vm->enums_by_ns.end() || nit->second.empty()) return 0;
    const uint32_t n = static_cast<uint32_t>(nit->second.size());
    auto* tab = static_cast<JSPropertyEnum*>(js_malloc(ctx, sizeof(JSPropertyEnum) * n));
    if (!tab) return -1;
    uint32_t idx = 0;
    for (const auto& [name, ed] : nit->second) {
        (void)ed;
        tab[idx].is_enumerable = true;
        tab[idx].atom = JS_NewAtom(ctx, name.c_str());
        ++idx;
    }
    *ptab = tab;
    *plen = idx;
    return 0;
}

static JSValue bytes_trampoline(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int magic) {
    auto* vm = S(static_cast<mq_script_vm*>(JS_GetContextOpaque(ctx)));
    if (!vm || magic < 0 || magic >= (int)S(vm)->fns.size()) return JS_UNDEFINED;
    HostFn& h = S(vm)->fns[(size_t)magic];
    double nums[16] = { 0 };
    const void* bytes[16] = { nullptr };
    size_t sizes[16] = { 0 };
    const char* strings[16] = { nullptr };
    int nnum = 0, nbytes = 0, nstrings = 0;
    const size_t expected = std::strlen(h.kinds);
    for (size_t i = 0; i < expected; ++i) {
        /* 'B' = 显式可选的尾部 bytes（schema args[].optional）：省略时占位 null/0 保持 bytes
         * 参数序号；必填 'b' 与数字参数仍必须给全（不能全局放宽其他 bytes API 的语义）。 */
        if (i >= (size_t)argc) {
            if (h.kinds[i] != 'B') return JS_ThrowTypeError(ctx, "not enough arguments");
            bytes[nbytes] = nullptr;
            sizes[nbytes++] = 0;
            continue;
        }
        if (h.kinds[i] == 'b' || h.kinds[i] == 'B') {
            size_t size = 0;
            uint8_t* data = nullptr;
            if (JS_IsString(argv[i])) {
                const char* text = JS_ToCStringLen(ctx, &size, argv[i]);
                if (!text) goto fail;
                strings[nstrings++] = text;
                data = (uint8_t*)text;
            } else if (JS_IsArrayBuffer(argv[i])) {
                data = JS_GetArrayBuffer(ctx, &size, argv[i]);
            } else {
                data = JS_GetUint8Array(ctx, &size, argv[i]);
            }
            if (!data && size != 0) goto fail;
            if (!data && !JS_IsArrayBuffer(argv[i]) && !JS_IsString(argv[i])) {
                for (int j = 0; j < nstrings; ++j) JS_FreeCString(ctx, strings[j]);
                return JS_ThrowTypeError(ctx, "bytes argument must be Uint8Array, ArrayBuffer, or string");
            }
            bytes[nbytes] = data;
            sizes[nbytes++] = size;
        } else {
            double value = 0.0;
            if (JS_ToFloat64(ctx, &value, argv[i])) goto fail;
            nums[nnum++] = value;
        }
    }
    {
        mq_script_bytes_result result{};
        const int rc = h.bytes ? h.bytes(h.user, nnum, nums, nbytes, bytes, sizes, &result) : 1;
        for (int i = 0; i < nstrings; ++i) JS_FreeCString(ctx, strings[i]);
        if (rc != 0 || (result.size != 0 && !result.data)) {
            if (result.release) result.release(result.release_user, result.data);
            return JS_ThrowInternalError(ctx, "host bytes function failed");
        }
        JSValue out = JS_NewUint8ArrayCopy(ctx, static_cast<const uint8_t*>(result.data), result.size);
        if (result.release) result.release(result.release_user, result.data);
        return out;
    }
fail:
    for (int i = 0; i < nstrings; ++i) JS_FreeCString(ctx, strings[i]);
    return JS_EXCEPTION;
}

static JSValue host_trampoline(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int magic) {
    auto* vm = S(static_cast<mq_script_vm*>(JS_GetContextOpaque(ctx)));
    if (!vm || magic < 0 || magic >= (int)S(vm)->fns.size()) return JS_UNDEFINED;
    HostFn& h = S(vm)->fns[magic];
    double ret = 0.0;
    int rc = 0;
    if (h.kind == HostFn::RetStr) {
        std::vector<double> args(argc);
        for (int i = 0; i < argc; ++i) {
            double d = 0.0;
            if (JS_ToFloat64(ctx, &d, argv[i])) { JS_ThrowTypeError(ctx, "numeric arg required"); return JS_EXCEPTION; }
            args[i] = d;
        }
        std::vector<char> buf(65536, '\0');
        rc = h.ret_str ? h.ret_str(h.user, argc, args.data(), buf.data(), (int)buf.size()) : 0;
        if (rc) return JS_EXCEPTION;
        return JS_NewString(ctx, buf.data());
    } else if (h.kind == HostFn::Mixed) {
        std::vector<double> args(argc > 0 ? argc - 1 : 0);
        for (int i = 0; i + 1 < argc; ++i) {
            double d = 0.0;
            if (JS_ToFloat64(ctx, &d, argv[i])) { JS_ThrowTypeError(ctx, "numeric arg required"); return JS_EXCEPTION; }
            args[i] = d;
        }
        const char* s = JS_ToCString(ctx, argc > 0 ? argv[argc - 1] : JS_UNDEFINED);
        rc = h.mixed ? h.mixed(h.user, (int)args.size(), args.data(), s ? s : "", &ret) : 0;
        if (s) JS_FreeCString(ctx, s);
    } else if (h.is_str) {
        const char* s = JS_ToCString(ctx, argc > 0 ? argv[0] : JS_UNDEFINED);
        rc = h.str ? h.str(h.user, s ? s : "", &ret) : 0;
        if (s) JS_FreeCString(ctx, s);
    } else {
        std::vector<double> args(argc);
        for (int i = 0; i < argc; ++i) {
            double d = 0.0;
            if (JS_ToFloat64(ctx, &d, argv[i])) { JS_ThrowTypeError(ctx, "numeric arg required"); return JS_EXCEPTION; }
            args[i] = d;
        }
        rc = h.num ? h.num(h.user, argc, args.data(), &ret) : 0;
    }
    if (rc) return JS_EXCEPTION;
    return JS_NewFloat64(ctx, ret);
}

static void throw_and_print(JSContext* ctx) {
    auto* vm = S(static_cast<mq_script_vm*>(JS_GetContextOpaque(ctx)));
    JSValue e = JS_GetException(ctx);
    const char* s = JS_ToCString(ctx, e);
    const std::string msg = s ? s : "(unknown)";
    if (vm) S(vm)->last_error = msg;                       // per-instance（ADR-0014）
    std::print(stderr, "[script] exception: {}\n", msg);
    if (s) JS_FreeCString(ctx, s);
    JS_FreeValue(ctx, e);
}

/* ---- 原生 ESM loader（docs/34 P0）：runtime 提供解析/读取，后端负责编译与缓存 ---- */
static char* js_module_normalize_cb(JSContext* ctx, const char* base, const char* name, void* opaque) {
    auto* vm = S(static_cast<mq_script_vm*>(opaque));
    if (!vm || !S(vm)->resolver) return nullptr;
    const char* key = S(vm)->resolver(S(vm)->loader_user, base ? base : "", name ? name : "");
    if (!key || !*key) return nullptr;
    return js_strdup(ctx, key);
}

static JSModuleDef* js_module_load_cb(JSContext* ctx, const char* name, void* opaque) {
    auto* vm = S(static_cast<mq_script_vm*>(opaque));
    if (!vm || !S(vm)->reader) {
        JS_ThrowReferenceError(ctx, "no module reader for '%s'", name ? name : "?");
        return nullptr;
    }
    size_t len = 0;
    const char* src = S(vm)->reader(S(vm)->loader_user, name, &len);
    if (!src) {
        JS_ThrowReferenceError(ctx, "cannot read module '%s'", name ? name : "?");
        return nullptr;
    }
    JSValue val = JS_Eval(ctx, src, len, name ? name : "<module>",
                          JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
    if (JS_IsException(val)) return nullptr;
    JSModuleDef* m = static_cast<JSModuleDef*>(JS_VALUE_GET_PTR(val));
    JS_FreeValue(ctx, val);
    return m;
}

namespace maque::script::js {

mq_script_vm* vm_create(void) {
    auto* vm = new JsVm();
    vm->lang = "js";                       // 公共首部：后端自省
#if MQ_TRACY_MEMORY_ENABLED
    /* 内存记账开启时用带记账的分配器（关掉 MAQUE_TRACY_MEM 也仍用它：账本可随时打开）。 */
    S(vm)->rt = JS_NewRuntime2(&kQjsMalloc, nullptr);
#else
    S(vm)->rt = JS_NewRuntime();
#endif
    if (!S(vm)->rt) { delete vm; return nullptr; }
    /* 沙箱资源预算：单 VM 内存上限 256 MiB、调用栈 1 MiB、死循环中断保护。 */
    JS_SetMemoryLimit(S(vm)->rt, size_t(256) << 20);
    JS_SetMaxStackSize(S(vm)->rt, size_t(1) << 20);
    JS_SetInterruptHandler(S(vm)->rt, js_interrupt_cb, vm);
    S(vm)->ctx = JS_NewContext(S(vm)->rt);
    if (!S(vm)->ctx) { JS_FreeRuntime(S(vm)->rt); delete vm; return nullptr; }
    JS_SetContextOpaque(S(vm)->ctx, vm);
    JS_SetModuleLoaderFunc(S(vm)->rt, js_module_normalize_cb, js_module_load_cb, vm);
    /* 预驻留扁平向量/颜色/矩形字段原子，组件 setter 零字符串哈希 */
    static const char* const kXyzw[4] = { "x", "y", "z", "w" };
    static const char* const kRgba[4] = { "r", "g", "b", "a" };
    static const char* const kRect[4] = { "x", "y", "width", "height" };
    for (int i = 0; i < 4; ++i) {
        vm->atom_xyzw[i] = JS_NewAtom(vm->ctx, kXyzw[i]);
        vm->atom_rgba[i] = JS_NewAtom(vm->ctx, kRgba[i]);
        vm->atom_rect[i] = JS_NewAtom(vm->ctx, kRect[i]);
    }
    return vm;
}

void vm_destroy(mq_script_vm* vm) {
    if (!vm) return;
    JsVm* self = S(vm);
    for (auto* p : self->kinds_store) delete p;
    self->kinds_store.clear();
    if (self->ctx) {
        for (auto& [tid, proto] : self->comp_protos) { (void)tid; JS_FreeValue(self->ctx, proto); }
        self->comp_protos.clear();
        for (auto& [tid, ev] : self->enum_objs) { (void)tid; JS_FreeValue(self->ctx, ev); }
        self->enum_objs.clear();
        if (!JS_IsUndefined(self->comp_base_proto)) {
            JS_FreeValue(self->ctx, self->comp_base_proto);
            self->comp_base_proto = JS_UNDEFINED;
        }
        for (auto& vc : self->value_ctors) {
            if (!JS_IsUndefined(vc.proto)) JS_FreeValue(self->ctx, vc.proto);
            for (int i = 0; i < 4; ++i) {
                if (vc.atoms[i] != JS_ATOM_NULL) JS_FreeAtom(self->ctx, vc.atoms[i]);
            }
        }
        self->value_ctors.clear();
        for (int i = 0; i < 4; ++i) {
            if (self->atom_xyzw[i] != JS_ATOM_NULL) JS_FreeAtom(self->ctx, self->atom_xyzw[i]);
            if (self->atom_rgba[i] != JS_ATOM_NULL) JS_FreeAtom(self->ctx, self->atom_rgba[i]);
            if (self->atom_rect[i] != JS_ATOM_NULL) JS_FreeAtom(self->ctx, self->atom_rect[i]);
        }
    }
    for (auto& [key, m] : self->esm_modules) {
        (void)key;
        if (self->ctx && m) {
            if (!JS_IsUndefined(m->ns)) JS_FreeValue(self->ctx, m->ns);
            if (!JS_IsUndefined(m->def)) JS_FreeValue(self->ctx, m->def);
            delete m;
        }
    }
    self->esm_modules.clear();
    if (self->ctx) JS_FreeContext(self->ctx);
    if (self->rt) JS_FreeRuntime(self->rt);
    delete self;                 /* 必须按**派生类型**释放（公共首部无虚析构） */
}

/* 支持 "ns.fn" 形式：在全局上创建/复用命名空间对象后挂函数。 */
static int register_common(mq_script_vm* vm, const char* name, int magic, int trampoline = 0) {
    JSCFunctionMagic* call = trampoline == 3 ? comp_trampoline
                          : trampoline == 2 ? bytes_trampoline
                          : trampoline == 1 ? multi_trampoline : host_trampoline;
    JSValue fn = JS_NewCFunctionMagic(S(vm)->ctx, call, name,
                                      trampoline ? 8 : 4, JS_CFUNC_generic_magic, magic);
    JSValue global = JS_GetGlobalObject(S(vm)->ctx);
    std::string n(name);
    auto dot = n.rfind('.');
    if (dot == std::string::npos) {
        JS_SetPropertyStr(S(vm)->ctx, global, name, fn);
    } else {
        std::string ns = n.substr(0, dot);
        std::string fnm = n.substr(dot + 1);
        JSValue obj = JS_GetPropertyStr(S(vm)->ctx, global, ns.c_str());
        if (!JS_IsObject(obj)) {
            JS_FreeValue(S(vm)->ctx, obj);
            obj = JS_NewObject(S(vm)->ctx);
            JS_SetPropertyStr(S(vm)->ctx, global, ns.c_str(), JS_DupValue(S(vm)->ctx, obj));
        }
        JS_SetPropertyStr(S(vm)->ctx, obj, fnm.c_str(), fn);
        JS_FreeValue(S(vm)->ctx, obj);
    }
    JS_FreeValue(S(vm)->ctx, global);
    return 0;
}

int register_num(mq_script_vm* vm, const char* name, mq_script_num_fn fn, void* user) {
    if (!vm) return 1;
    HostFn h; h.kind = HostFn::Num; h.is_str = false; h.num = fn; h.user = user;
    S(vm)->fns.push_back(h);
    return register_common(vm, name, (int)S(vm)->fns.size() - 1);
}

int register_str(mq_script_vm* vm, const char* name, mq_script_str_fn fn, void* user) {
    if (!vm) return 1;
    HostFn h; h.kind = HostFn::Str; h.is_str = true; h.str = fn; h.user = user;
    S(vm)->fns.push_back(h);
    return register_common(vm, name, (int)S(vm)->fns.size() - 1);
}

/* 数值 + 尾部字符串（如 set_label(id, text)）。 */
/* kinds 字符串需存活：存进 VM 的 arena（per-instance）。 */
static const char* intern_kinds(mq_script_vm* vm, const char* kinds) {
    auto* copy = new std::string(kinds ? kinds : "");
    S(vm)->kinds_store.push_back(copy);
    return copy->c_str();
}

int register_multi(mq_script_vm* vm, const char* name, const char* kinds,
                             mq_script_multi_fn fn, void* user) {
    if (!vm) return 1;
    HostFn h; h.kind = HostFn::Multi; h.multi = fn; h.user = user; h.kinds = intern_kinds(vm, kinds);
    S(vm)->fns.push_back(h);
    return register_common(vm, name, (int)S(vm)->fns.size() - 1, true);
}

int register_multi_ret_str(mq_script_vm* vm, const char* name, const char* kinds,
                                     mq_script_multi_ret_str_fn fn, void* user) {
    if (!vm) return 1;
    HostFn h; h.kind = HostFn::MultiRetStr; h.multi_ret_str = fn; h.user = user; h.kinds = intern_kinds(vm, kinds);
    S(vm)->fns.push_back(h);
    return register_common(vm, name, (int)S(vm)->fns.size() - 1, 1);
}

int register_value(mq_script_vm* vm, const char* name, const char* kinds, int32_t ret_count,
                   const char* ret_names, mq_script_multi_fn fn, void* user) {
    if (!vm || !name || !fn || ret_count <= 0 || ret_count > 16) return 1;
    HostFn h; h.kind = HostFn::Value; h.multi = fn; h.user = user;
    h.kinds = intern_kinds(vm, kinds);
    h.value_names = intern_kinds(vm, ret_names);
    h.value_count = ret_count;
    S(vm)->fns.push_back(h);
    return register_common(vm, name, (int)S(vm)->fns.size() - 1, 1);
}

int register_bytes(mq_script_vm* vm, const char* name, const char* kinds,
                   mq_script_bytes_fn fn, void* user) {
    if (!vm || !name || !fn) return 1;
    HostFn h; h.kind = HostFn::Bytes; h.bytes = fn; h.user = user; h.kinds = intern_kinds(vm, kinds);
    S(vm)->fns.push_back(h);
    return register_common(vm, name, (int)S(vm)->fns.size() - 1, 2);
}

int register_comp(mq_script_vm* vm, const char* name, const char* kinds,
                  mq_script_comp_fn fn, void* user) {
    if (!vm || !name || !fn) return 1;
    HostFn h; h.kind = HostFn::Comp; h.comp = fn; h.user = user; h.kinds = intern_kinds(vm, kinds);
    S(vm)->fns.push_back(h);
    return register_common(vm, name, (int)S(vm)->fns.size() - 1, 3);
}

int set_classes(mq_script_vm* vm,
                const mq_script_class_desc* const* classes, uint32_t class_count,
                const mq_script_enum_desc* const* enums, uint32_t enum_count,
                const mq_script_value_ctor_desc* ctors, uint32_t ctor_count,
                const mq_script_comp_host* host) {
    if (!vm) return 1;
    JsVm* v = S(vm);
    JSContext* ctx = v->ctx;
    for (auto& [tid, proto] : v->comp_protos) { (void)tid; JS_FreeValue(ctx, proto); }
    v->comp_protos.clear();
    for (auto& [tid, ev] : v->enum_objs) { (void)tid; JS_FreeValue(ctx, ev); }
    v->enum_objs.clear();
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
    /* 注册懒加载枚举命名空间对象（每个命名空间仅 1 个壳对象，首次访问才建枚举表） */
    if (!v->enums_by_ns.empty()) {
        if (v->enum_ns_class_id == 0) {
            static JSClassExoticMethods kEnumNsExotic = {};
            kEnumNsExotic.get_own_property = js_enum_ns_get_own_property;
            kEnumNsExotic.get_own_property_names = js_enum_ns_get_own_property_names;
            JSClassDef def{};
            def.class_name = "MaqueEnumNamespace";
            def.exotic = &kEnumNsExotic;
            JS_NewClassID(v->rt, &v->enum_ns_class_id);
            JS_NewClass(v->rt, v->enum_ns_class_id, &def);
        }
        JSValue global = JS_GetGlobalObject(ctx);
        for (const auto& [ns, map] : v->enums_by_ns) {
            if (map.empty()) continue;
            const char* static_ns = map.begin()->second->ns;
            JSValue existing = JS_GetPropertyStr(ctx, global, ns.c_str());
            if (JS_IsUndefined(existing)) {
                JSValue ns_obj = JS_NewObjectClass(ctx, v->enum_ns_class_id);
                JS_SetOpaque(ns_obj, const_cast<char*>(static_ns));
                JS_SetPropertyStr(ctx, global, ns.c_str(), ns_obj);
            } else if (JS_IsObject(existing)) {
                /* 已有命名空间对象（如 math）：直接挂载枚举子对象 */
                for (const auto& [ename, ed] : map) {
                    JSValue ev = JS_NewObject(ctx);
                    for (uint32_t j = 0; j < ed->value_count; ++j) {
                        JS_DefinePropertyValueStr(ctx, ev, ed->values[j].name,
                                                  JS_NewInt64(ctx, ed->values[j].value),
                                                  JS_PROP_ENUMERABLE);
                    }
                    JS_SetPropertyStr(ctx, existing, ename.c_str(), ev);
                }
            }
            JS_FreeValue(ctx, existing);
        }
        JS_FreeValue(ctx, global);
    }
    /* 注册 math 值构造器（全局 vec2/vec3/vec4/color/rgba/quat/rect + math.* 别名） */
    for (auto& vc : v->value_ctors) {
        if (!JS_IsUndefined(vc.proto)) JS_FreeValue(ctx, vc.proto);
        for (int i = 0; i < 4; ++i) {
            if (vc.atoms[i] != JS_ATOM_NULL) JS_FreeAtom(ctx, vc.atoms[i]);
        }
    }
    v->value_ctors.clear();
    if (ctors && ctor_count > 0) {
        JSValue global = JS_GetGlobalObject(ctx);
        JSValue math_obj = JS_GetPropertyStr(ctx, global, "math");
        if (!JS_IsObject(math_obj)) {
            JS_FreeValue(ctx, math_obj);
            math_obj = JS_NewObject(ctx);
            JS_SetPropertyStr(ctx, global, "math", JS_DupValue(ctx, math_obj));
        }
        for (uint32_t i = 0; i < ctor_count; ++i) {
            JsVm::JsValueCtor vc;
            vc.desc = &ctors[i];
            for (uint32_t k = 0; k < ctors[i].count && k < 4; ++k) {
                vc.atoms[k] = JS_NewAtom(ctx, ctors[i].fields[k]);
            }
            const int magic = (int)v->value_ctors.size();
            v->value_ctors.push_back(vc);
            JSValue fn = JS_NewCFunctionMagic(ctx, js_value_ctor, ctors[i].name,
                                              (int)ctors[i].count, JS_CFUNC_generic_magic, magic);
            JS_SetPropertyStr(ctx, math_obj, ctors[i].name, JS_DupValue(ctx, fn));
            JS_SetPropertyStr(ctx, global, ctors[i].name, fn);
        }
        JS_FreeValue(ctx, math_obj);
        JS_FreeValue(ctx, global);
    }
    return 0;
}

int register_mixed(mq_script_vm* vm, const char* name, mq_script_mixed_fn fn, void* user) {
    if (!vm) return 1;
    HostFn h; h.kind = HostFn::Mixed; h.mixed = fn; h.user = user;
    S(vm)->fns.push_back(h);
    return register_common(vm, name, (int)S(vm)->fns.size() - 1);
}

/* 返回 JS string 的原生函数（如 entity_name）：结果写入宿主缓冲，VM 复制。 */
int register_ret_str(mq_script_vm* vm, const char* name, mq_script_ret_str_fn fn, void* user) {
    if (!vm) return 1;
    HostFn h; h.kind = HostFn::RetStr; h.ret_str = fn; h.user = user;
    S(vm)->fns.push_back(h);
    return register_common(vm, name, (int)S(vm)->fns.size() - 1);
}

mq_script_module* current_module(mq_script_vm* vm) {
    return vm ? S(vm)->current_module : nullptr;
}

mq_script_module* module_load(mq_script_vm* vm, const char* src, const char* filename) {
    MQ_TRACY_ZONE_NAMED(mq_zone, script, "js.module.load");
    MQ_TRACY_ZONE_TEXT(mq_zone, filename);
    if (!vm || !src) return nullptr;
    JsVm* v = S(vm);
    auto* module = new JsModule();
    module->vm = vm;
    module->global = JS_NewObject(v->ctx);
    JSValue host_global = JS_GetGlobalObject(v->ctx);
    const int prototype_rc = JS_SetPrototype(v->ctx, module->global, host_global);
    JS_FreeValue(v->ctx, host_global);
    if (JS_IsUndefined(module->global) || prototype_rc < 0) {
        throw_and_print(v->ctx);
        JS_FreeValue(v->ctx, module->global);
        delete module;
        return nullptr;
    }

    /* 保持普通顶层脚本写法：var/let/函数声明都在闭包内；globalThis 则指向模块自己的对象。
     * 末尾返回的 has/call 通过直接 eval 解析该闭包内的任意处理器名（包括动态 node_on 名称）。 */
    const std::string prefix = "(function(globalThis) {\"use strict\";";
    const std::string suffix = R"JS(
const __mqIdent = /^[A-Za-z_$][A-Za-z0-9_$]*(\.[A-Za-z_$][A-Za-z0-9_$]*)*$/;
return {
  has: function(name) {
    if (typeof name !== "string" || !__mqIdent.test(name)) return false;
    let f;
    try { f = eval(name); } catch (_) { f = undefined; }
    if (typeof f !== "function" && !name.includes(".")) f = globalThis[name];
    return typeof f === "function";
  },
  call: function(name, args) {
    if (typeof name !== "string" || !__mqIdent.test(name)) {
      throw new TypeError("invalid script function name: " + String(name));
    }
    let f;
    try { f = eval(name); } catch (_) { f = undefined; }
    if (typeof f !== "function" && !name.includes(".")) f = globalThis[name];
    if (typeof f !== "function") throw new ReferenceError("script function not found: " + name);
    return f(...args);
  }
};
}))JS";
    v->exec_ticks = 0;
    const std::string wrapped = prefix + src + suffix;
    JSValue factory = JS_Eval(v->ctx, wrapped.c_str(), wrapped.size(),
                              filename ? filename : "<module>", JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(factory)) {
        throw_and_print(v->ctx);
        JS_FreeValue(v->ctx, module->global);
        delete module;
        return nullptr;
    }
    mq_script_module* prev = v->current_module;
    v->current_module = module;
    JSValue exports = JS_Call(v->ctx, factory, module->global, 1, &module->global);
    v->current_module = prev;
    JS_FreeValue(v->ctx, factory);
    if (JS_IsException(exports)) {
        throw_and_print(v->ctx);
        JS_FreeValue(v->ctx, module->global);
        delete module;
        return nullptr;
    }
    module->exports = exports;
    return module;
}

void module_destroy(mq_script_module* base) {
    if (!base || !base->vm) return;
    JsVm* v = S(base->vm);
    if (base->kind == 1) {
        auto* m = static_cast<JsEsmModule*>(base);
        if (v->ctx) {
            if (!JS_IsUndefined(m->ns)) JS_FreeValue(v->ctx, m->ns);
            if (!JS_IsUndefined(m->def)) JS_FreeValue(v->ctx, m->def);
        }
        v->esm_modules.erase(m->key);
        delete m;
        return;
    }
    auto* module = static_cast<JsModule*>(base);
    if (v->current_module == base) v->current_module = nullptr;
    JS_FreeValue(v->ctx, module->exports);
    JS_FreeValue(v->ctx, module->global);
    delete module;
}

int module_has(mq_script_module* base, const char* fn) {
    if (!base || !base->vm || !fn) return 0;
    if (base->kind == 1) return 0;                 /* ESM：用 instance_has */
    auto* module = static_cast<JsModule*>(base);
    JsVm* v = S(base->vm);
    JSValue has = JS_GetPropertyStr(v->ctx, module->exports, "has");
    JSValue name = JS_NewString(v->ctx, fn);
    mq_script_module* prev = v->current_module;
    v->current_module = base;
    JSValue result = JS_Call(v->ctx, has, module->exports, 1, &name);
    v->current_module = prev;
    JS_FreeValue(v->ctx, name);
    JS_FreeValue(v->ctx, has);
    if (JS_IsException(result)) { throw_and_print(v->ctx); return 0; }
    const int ok = JS_ToBool(v->ctx, result);
    JS_FreeValue(v->ctx, result);
    return ok;
}

int module_call(mq_script_module* base, const char* fn, int nnum, const double* nums,
                const char* text, double* ret) {
    MQ_TRACY_ZONE_NAMED(mq_zone, script, "js.module.call");
    MQ_TRACY_ZONE_TEXT(mq_zone, fn);
    if (ret) *ret = 0.0;
    if (!base || !base->vm || !fn || nnum < 0 || (nnum > 0 && !nums)) return 1;
    if (base->kind == 1) return 1;                 /* ESM：用 instance_call */
    if (!module_has(base, fn)) return 1;
    auto* module = static_cast<JsModule*>(base);
    JsVm* v = S(base->vm);
    JSValue call = JS_GetPropertyStr(v->ctx, module->exports, "call");
    JSValue name = JS_NewString(v->ctx, fn);
    JSValue args = JS_NewArray(v->ctx);
    for (int i = 0; i < nnum; ++i)
        JS_SetPropertyUint32(v->ctx, args, (uint32_t)i, JS_NewFloat64(v->ctx, nums[i]));
    if (text) JS_SetPropertyUint32(v->ctx, args, (uint32_t)nnum, JS_NewString(v->ctx, text));
    JSValue argv[2] = { name, args };
    mq_script_module* prev = v->current_module;
    v->current_module = base;
    v->exec_ticks = 0;
    JSValue result = JS_Call(v->ctx, call, module->exports, 2, argv);
    v->current_module = prev;
    JS_FreeValue(v->ctx, args);
    JS_FreeValue(v->ctx, name);
    JS_FreeValue(v->ctx, call);
    if (JS_IsException(result)) { throw_and_print(v->ctx); return 2; }
    if (ret) { double value = 0.0; JS_ToFloat64(v->ctx, &value, result); *ret = value; }
    JS_FreeValue(v->ctx, result);
    return 0;
}

int eval(mq_script_vm* vm, const char* src, const char* filename) {
    MQ_TRACY_ZONE_N(script, "js.eval");
    if (!vm || !src) return 1;
    S(vm)->exec_ticks = 0;
    JSValue v = JS_Eval(S(vm)->ctx, src, std::strlen(src), filename ? filename : "<script>",
                        JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(v)) { throw_and_print(S(vm)->ctx); return 2; }
    JS_FreeValue(S(vm)->ctx, v);
    return 0;
}

int has(mq_script_vm* vm, const char* fn) {
    if (!vm || !fn) return 0;
    JSValue global = JS_GetGlobalObject(S(vm)->ctx);
    JSValue f = JS_GetPropertyStr(S(vm)->ctx, global, fn);
    int ok = JS_IsFunction(S(vm)->ctx, f);
    JS_FreeValue(S(vm)->ctx, f);
    JS_FreeValue(S(vm)->ctx, global);
    return ok;
}

static int call_impl(mq_script_vm* vm, const char* fn, int argc, double* argv, double* ret) {
    MQ_TRACY_ZONE_NAMED(mq_zone, script, "js.call");
    MQ_TRACY_ZONE_TEXT(mq_zone, fn);
    if (ret) *ret = 0.0;
    S(vm)->exec_ticks = 0;
    JSValue global = JS_GetGlobalObject(S(vm)->ctx);
    JSValue f = JS_GetPropertyStr(S(vm)->ctx, global, fn);
    JS_FreeValue(S(vm)->ctx, global);
    if (!JS_IsFunction(S(vm)->ctx, f)) { JS_FreeValue(S(vm)->ctx, f); return 1; }
    JSValue args[3];
    if (argc > 3) argc = 3;
    for (int i = 0; i < argc; ++i) args[i] = JS_NewFloat64(S(vm)->ctx, argv[i]);
    JSValue r = JS_Call(S(vm)->ctx, f, JS_UNDEFINED, argc, argc ? args : nullptr);
    for (int i = 0; i < argc; ++i) JS_FreeValue(S(vm)->ctx, args[i]);
    JS_FreeValue(S(vm)->ctx, f);
    if (JS_IsException(r)) { throw_and_print(S(vm)->ctx); return 2; }
    if (ret) { double d = 0; JS_ToFloat64(S(vm)->ctx, &d, r); *ret = d; }
    JS_FreeValue(S(vm)->ctx, r);
    return 0;
}

int call0(mq_script_vm* vm, const char* fn, double* ret) { return call_impl(vm, fn, 0, nullptr, ret); }
int call1(mq_script_vm* vm, const char* fn, double arg, double* ret) { return call_impl(vm, fn, 1, &arg, ret); }
int call3(mq_script_vm* vm, const char* fn, double a, double b, double c, double* ret) {
    double args[3] = { a, b, c };
    return call_impl(vm, fn, 3, args, ret);
}
int call2(mq_script_vm* vm, const char* fn, double a, double b, double* ret) {
    double args[2] = { a, b };
    return call_impl(vm, fn, 2, args, ret);
}
/* 数值参数 + 末尾字符串：统一实现（n 为数值个数，0..2）。 */
static int call_with_str(mq_script_vm* vm, const char* fn, int n, const double* nums,
                         const char* s, double* ret) {
    MQ_TRACY_ZONE_NAMED(mq_zone, script, "js.call");
    MQ_TRACY_ZONE_TEXT(mq_zone, fn);
    if (ret) *ret = 0.0;
    JSValue global = JS_GetGlobalObject(S(vm)->ctx);
    JSValue f = JS_GetPropertyStr(S(vm)->ctx, global, fn);
    JS_FreeValue(S(vm)->ctx, global);
    if (!JS_IsFunction(S(vm)->ctx, f)) { JS_FreeValue(S(vm)->ctx, f); return 1; }
    JSValue args[3];
    for (int i = 0; i < n; ++i) args[i] = JS_NewFloat64(S(vm)->ctx, nums[i]);
    args[n] = JS_NewString(S(vm)->ctx, s ? s : "");
    JSValue r = JS_Call(S(vm)->ctx, f, JS_UNDEFINED, n + 1, args);
    for (int i = 0; i <= n; ++i) JS_FreeValue(S(vm)->ctx, args[i]);
    JS_FreeValue(S(vm)->ctx, f);
    if (JS_IsException(r)) { throw_and_print(S(vm)->ctx); return 2; }
    if (ret) { double d = 0; JS_ToFloat64(S(vm)->ctx, &d, r); *ret = d; }
    JS_FreeValue(S(vm)->ctx, r);
    return 0;
}
int call1s(mq_script_vm* vm, const char* fn, double a, const char* s, double* ret) {
    const double n[1] = { a };
    return call_with_str(vm, fn, 1, n, s, ret);
}
int call2s(mq_script_vm* vm, const char* fn, double a, double b, const char* s, double* ret) {
    const double n[2] = { a, b };
    return call_with_str(vm, fn, 2, n, s, ret);
}
int call0s(mq_script_vm* vm, const char* fn, const char* s, double* ret) {
    return call_with_str(vm, fn, 0, nullptr, s, ret);
}

void set_rng(mq_script_vm* vm, mq_script_rng_fn fn, void* user) {
    if (!vm || !S(vm)->ctx) return;
    S(vm)->rng = fn;
    S(vm)->rng_user = user;
    if (!fn) return;
    /* 覆盖 Math.random：确定性要求脚本随机与引擎同源（docs/10 D2、断点回放） */
    JSValue global = JS_GetGlobalObject(S(vm)->ctx);
    JSValue math = JS_GetPropertyStr(S(vm)->ctx, global, "Math");
    if (JS_IsObject(math)) {
        JSValue f = JS_NewCFunctionMagic(S(vm)->ctx, js_math_random, "random", 0,
                                         JS_CFUNC_generic_magic, 0);
        JS_SetPropertyStr(S(vm)->ctx, math, "random", f);
    }
    JS_FreeValue(S(vm)->ctx, math);
    JS_FreeValue(S(vm)->ctx, global);
}

int last_error(mq_script_vm* vm, char* out, int cap) {
    if (!out || cap <= 0) return 1;
    const std::string msg = vm ? S(vm)->last_error : std::string();
    if (msg.empty()) { out[0] = '\0'; return 1; }
    std::snprintf(out, (size_t)cap, "%s", msg.c_str());
    return 0;
}

/* ---- 原生 ESM 模块 + 每挂载点实例（docs/34 P0）---- */

int vm_set_module_loader(mq_script_vm* vm, mq_script_module_resolve_fn resolve_fn,
                         mq_script_module_read_fn read_fn, void* user) {
    if (!vm) return 1;
    S(vm)->resolver = resolve_fn;
    S(vm)->reader = read_fn;
    S(vm)->loader_user = user;
    return 0;
}

/* 类构造函数的 prototype 不可写；普通函数可写 → 用它区分 class 与工厂。 */
static bool js_definition_is_class(JSContext* ctx, JSValueConst fn) {
    JSAtom atom = JS_NewAtom(ctx, "prototype");
    JSPropertyDescriptor desc{};
    const int rc = JS_GetOwnProperty(ctx, &desc, fn, atom);
    JS_FreeAtom(ctx, atom);
    if (rc <= 0) return false;
    const bool klass = !(desc.flags & JS_PROP_WRITABLE);
    JS_FreeValue(ctx, desc.value);
    JS_FreeValue(ctx, desc.getter);
    JS_FreeValue(ctx, desc.setter);
    return klass;
}

static int js_set_instance_context(JSContext* ctx, JSValueConst inst, int32_t node, int32_t scene,
                                   const char* params, const char* package_key) {
    if (JS_DefinePropertyValueStr(ctx, inst, "node", JS_NewInt32(ctx, node), 0) < 0) return -1;
    if (JS_DefinePropertyValueStr(ctx, inst, "scene", JS_NewInt32(ctx, scene), 0) < 0) return -1;
    if (JS_DefinePropertyValueStr(ctx, inst, "package", JS_NewString(ctx, package_key ? package_key : ""), 0) < 0) return -1;
    JSValue p = JS_UNDEFINED;
    if (params && *params) {
        p = JS_ParseJSON(ctx, params, std::strlen(params), "<params>");
        if (JS_IsException(p)) {
            JS_FreeValue(ctx, JS_GetException(ctx));
            p = JS_NewObject(ctx);
        }
    } else {
        p = JS_NewObject(ctx);
    }
    if (JS_DefinePropertyValueStr(ctx, inst, "params", p, 0) < 0) return -1;
    if (JS_DefinePropertyValueStr(ctx, inst, "props", JS_NewObject(ctx), 0) < 0) return -1;
    return 0;
}

mq_script_module* module_load_esm(mq_script_vm* vm, const char* key) {
    MQ_TRACY_ZONE_NAMED(mq_zone, script, "esm.load");
    MQ_TRACY_ZONE_TEXT(mq_zone, key);
    if (!vm || !key) return nullptr;
    JsVm* v = S(vm);
    auto it = v->esm_modules.find(key);
    if (it != v->esm_modules.end()) return it->second;
    if (!v->reader) { v->last_error = "no module reader"; return nullptr; }

    size_t len = 0;
    const char* src = v->reader(v->loader_user, key, &len);
    if (!src) {
        v->last_error = std::string("cannot read module: ") + key;
        std::print(stderr, "[script] {}\n", v->last_error);
        return nullptr;
    }
    JSValue mod = JS_Eval(v->ctx, src, len, key,
                          JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
    if (JS_IsException(mod)) { throw_and_print(v->ctx); return nullptr; }
    JSModuleDef* m = static_cast<JSModuleDef*>(JS_VALUE_GET_PTR(mod));
    JSValue ret = JS_EvalFunction(v->ctx, mod);       /* takes ownership of mod */
    if (JS_IsException(ret)) { throw_and_print(v->ctx); return nullptr; }
    if (JS_IsPromise(ret)) {
        JSPromiseStateEnum st = JS_PromiseState(v->ctx, ret);
        while (st == JS_PROMISE_PENDING) {
            JSContext* c1 = nullptr;
            if (JS_ExecutePendingJob(v->rt, &c1) <= 0) break;
            st = JS_PromiseState(v->ctx, ret);
        }
        if (st == JS_PROMISE_REJECTED || st == JS_PROMISE_PENDING) {
            JSValue e = JS_PromiseResult(v->ctx, ret);
            const char* s = JS_ToCString(v->ctx, e);
            v->last_error = s ? s : (st == JS_PROMISE_PENDING ? "top-level await unsupported" : "module rejected");
            if (s) JS_FreeCString(v->ctx, s);
            JS_FreeValue(v->ctx, e);
            std::print(stderr, "[script] module '{}' failed: {}\n", key, v->last_error);
            JS_FreeValue(v->ctx, ret);
            return nullptr;
        }
        JSValue result = JS_PromiseResult(v->ctx, ret);
        JS_FreeValue(v->ctx, result);
    }
    JS_FreeValue(v->ctx, ret);

    JSValue ns = JS_GetModuleNamespace(v->ctx, m);
    if (JS_IsException(ns)) { throw_and_print(v->ctx); return nullptr; }
    JSValue def = JS_GetPropertyStr(v->ctx, ns, "default");
    auto* em = new JsEsmModule();
    em->vm = vm;
    em->kind = 1;
    em->key = key;
    em->ns = ns;
    em->def = def;
    v->esm_modules[key] = em;
    return em;
}

mq_script_instance* module_instantiate(mq_script_module* module, int32_t node, int32_t scene,
                                       const char* params, const char* package_key) {
    MQ_TRACY_ZONE_NAMED(mq_zone, script, "esm.instantiate");
    if (!module || module->kind != 1) return nullptr;
    auto* em = static_cast<JsEsmModule*>(module);
    JsVm* v = S(module->vm);
    JSContext* ctx = v->ctx;
    const JSValue def = em->def;
    if (JS_IsUndefined(def)) {
        v->last_error = std::string("module has no default export: ") + em->key;
        std::print(stderr, "[script] {}\n", v->last_error);
        return nullptr;
    }

    JSValue inst = JS_UNDEFINED;
    if (JS_IsFunction(ctx, def)) {
        if (js_definition_is_class(ctx, def)) {
            inst = JS_CallConstructor(ctx, def, 0, nullptr);
        } else {
            JSValue seed = JS_NewObject(ctx);
            JSValue out = JS_Call(ctx, def, seed, 0, nullptr);
            if (JS_IsException(out)) {
                JS_FreeValue(ctx, seed);
                throw_and_print(ctx);
                return nullptr;
            }
            if (JS_IsObject(out)) {
                JS_FreeValue(ctx, seed);
                inst = out;
            } else {
                JS_FreeValue(ctx, out);
                inst = seed;
            }
        }
    } else if (JS_IsObject(def)) {
        inst = JS_NewObjectProto(ctx, def);
    } else {
        v->last_error = std::string("module default must be object/class/function: ") + em->key;
        std::print(stderr, "[script] {}\n", v->last_error);
        return nullptr;
    }
    if (JS_IsException(inst)) { throw_and_print(ctx); return nullptr; }
    if (js_set_instance_context(ctx, inst, node, scene, params, package_key) < 0) {
        JS_FreeValue(ctx, inst);
        throw_and_print(ctx);
        return nullptr;
    }
    auto* out = new JsInstance();
    out->vm = module->vm;
    out->obj = inst;
    return out;
}

int instance_has(mq_script_instance* instance, const char* fn) {
    if (!instance || !fn) return 0;
    auto* inst = static_cast<JsInstance*>(instance);
    JsVm* v = S(instance->vm);
    JSValue f = JS_GetPropertyStr(v->ctx, inst->obj, fn);
    const int ok = JS_IsFunction(v->ctx, f);
    JS_FreeValue(v->ctx, f);
    return ok;
}

int instance_call(mq_script_instance* instance, const char* fn, int nnum, const double* nums,
                  const char* text, double* ret) {
    MQ_TRACY_ZONE_NAMED(mq_zone, script, "esm.call");
    MQ_TRACY_ZONE_TEXT(mq_zone, fn);
    if (ret) *ret = 0.0;
    if (!instance || !fn || nnum < 0 || (nnum > 0 && !nums)) return 1;
    auto* inst = static_cast<JsInstance*>(instance);
    JsVm* v = S(instance->vm);
    JSContext* ctx = v->ctx;
    JSValue f = JS_GetPropertyStr(ctx, inst->obj, fn);
    if (!JS_IsFunction(ctx, f)) { JS_FreeValue(ctx, f); return 1; }
    JSValue args[8];
    const int argc = nnum + (text ? 1 : 0);
    if (argc > 8) { JS_FreeValue(ctx, f); return 2; }
    for (int i = 0; i < nnum; ++i) args[i] = JS_NewFloat64(ctx, nums[i]);
    if (text) args[nnum] = JS_NewString(ctx, text);
    v->exec_ticks = 0;
    JSValue r = JS_Call(ctx, f, inst->obj, argc, argc ? args : nullptr);
    for (int i = 0; i < argc; ++i) JS_FreeValue(ctx, args[i]);
    JS_FreeValue(ctx, f);
    if (JS_IsException(r)) {
        throw_and_print(ctx);
        char buf[512] = { 0 };
        last_error(instance->vm, buf, (int)sizeof buf);
        inst->last_error = buf;
        return 2;
    }
    if (ret) { double d = 0; JS_ToFloat64(ctx, &d, r); *ret = d; }
    JS_FreeValue(ctx, r);
    return 0;
}

int instance_last_error(mq_script_instance* instance, char* out, int cap) {
    if (!instance || !out || cap <= 0) return 1;
    out[0] = '\0';
    const std::string& e = static_cast<JsInstance*>(instance)->last_error;
    if (e.empty()) return 1;
    std::snprintf(out, (size_t)cap, "%s", e.c_str());
    return 0;
}

void instance_destroy(mq_script_instance* instance) {
    if (!instance) return;
    auto* inst = static_cast<JsInstance*>(instance);
    JsVm* v = S(instance->vm);
    if (v && v->ctx && !JS_IsUndefined(inst->obj)) JS_FreeValue(v->ctx, inst->obj);
    delete inst;
}

/* 帧边界（docs/10 D7）：JS 的 cycle GC 只在帧边界运行（docs/14） */
void frame_boundary(mq_script_vm* vm) {
    if (!vm) return;
    gc(vm);
}

void gc(mq_script_vm* vm) {
    MQ_TRACY_ZONE_N(script, "js.gc");
    if (vm && S(vm)->rt) JS_RunGC(S(vm)->rt);
}

} // namespace maque::script::js
