#include "core/reflect/mq_reflect.h"

#include <vector>
#include <string>
#include <string_view>
#include <cstring>
#include <unordered_map>

namespace {

/* 透明哈希/比较：`mq_reflect_type_by_name(ctx, "render.MeshRenderer")` 这类调用
 * 不再为每次查找构造临时 std::string（>15 字符必然堆分配）。 */
struct StrHash {
    using is_transparent = void;
    size_t operator()(std::string_view s) const noexcept { return std::hash<std::string_view>{}(s); }
};
struct StrEq {
    using is_transparent = void;
    bool operator()(std::string_view a, std::string_view b) const noexcept { return a == b; }
};

} // namespace

struct mq_reflect_ctx {
    std::vector<const mq_type_desc*> types;
    std::unordered_map<uint32_t, const mq_type_desc*> by_id;
    std::unordered_map<std::string, const mq_type_desc*, StrHash, StrEq> by_name;
};

namespace {

size_t scalar_size(mq_type_kind k) {
    switch (k) {
        case MQ_TK_BOOL: case MQ_TK_I8: case MQ_TK_U8:  return 1;
        case MQ_TK_I16:  case MQ_TK_U16:                return 2;
        case MQ_TK_I32:  case MQ_TK_U32: case MQ_TK_F32: return 4;
        case MQ_TK_I64:  case MQ_TK_U64: case MQ_TK_F64: return 8;
        default: return 0;
    }
}

size_t field_scalar_size(mq_reflect_ctx* ctx, const mq_field_desc* f) {
    size_t s = scalar_size(f->kind);
    if (s) return s;
    if (f->kind == MQ_TK_ENUM) {
        const mq_type_desc* e = mq_reflect_type_by_id(ctx, f->type_id);
        return e && e->size ? e->size : 4;
    }
    return 0;
}

double load_as_double(const uint8_t* p, mq_type_kind kind, size_t width) {
    if (kind == MQ_TK_F32) { float v; std::memcpy(&v, p, 4); return v; }
    if (kind == MQ_TK_F64) { double v; std::memcpy(&v, p, 8); return v; }
    if (kind == MQ_TK_BOOL) return *p ? 1.0 : 0.0;
    const bool uns = (kind == MQ_TK_U8 || kind == MQ_TK_U16 || kind == MQ_TK_U32 || kind == MQ_TK_U64);
    switch (width) {
        case 1: { if (uns) { uint8_t v; std::memcpy(&v, p, 1); return (double)v; } int8_t v; std::memcpy(&v, p, 1); return (double)v; }
        case 2: { if (uns) { uint16_t v; std::memcpy(&v, p, 2); return (double)v; } int16_t v; std::memcpy(&v, p, 2); return (double)v; }
        case 4: { if (uns) { uint32_t v; std::memcpy(&v, p, 4); return (double)v; } int32_t v; std::memcpy(&v, p, 4); return (double)v; }
        case 8: { if (uns) { uint64_t v; std::memcpy(&v, p, 8); return (double)v; } int64_t v; std::memcpy(&v, p, 8); return (double)v; }
        default: return 0.0;
    }
}
bool store_from_double(uint8_t* p, mq_type_kind kind, size_t width, double v) {
    if (kind == MQ_TK_F32) { float f = (float)v; std::memcpy(p, &f, 4); return true; }
    if (kind == MQ_TK_F64) { std::memcpy(p, &v, 8); return true; }
    if (kind == MQ_TK_BOOL) { *p = v != 0.0 ? 1 : 0; return true; }
    const bool uns = (kind == MQ_TK_U8 || kind == MQ_TK_U16 || kind == MQ_TK_U32 || kind == MQ_TK_U64);
    switch (width) {
        case 1: { if (uns) { uint8_t x = (uint8_t)v; std::memcpy(p, &x, 1); } else { int8_t x = (int8_t)v; std::memcpy(p, &x, 1); } return true; }
        case 2: { if (uns) { uint16_t x = (uint16_t)v; std::memcpy(p, &x, 2); } else { int16_t x = (int16_t)v; std::memcpy(p, &x, 2); } return true; }
        case 4: { if (uns) { uint32_t x = (uint32_t)v; std::memcpy(p, &x, 4); } else { int32_t x = (int32_t)v; std::memcpy(p, &x, 4); } return true; }
        case 8: { if (uns) { uint64_t x = (uint64_t)v; std::memcpy(p, &x, 8); } else { int64_t x = (int64_t)v; std::memcpy(p, &x, 8); } return true; }
        default: return false;
    }
}
bool load_as_i64(const uint8_t* p, mq_type_kind kind, size_t width, int64_t& out) {
    if (kind == MQ_TK_F32) { float v; std::memcpy(&v, p, 4); out = (int64_t)v; return true; }
    if (kind == MQ_TK_F64) { double v; std::memcpy(&v, p, 8); out = (int64_t)v; return true; }
    if (kind == MQ_TK_BOOL) { out = *p ? 1 : 0; return true; }
    const bool uns = (kind == MQ_TK_U8 || kind == MQ_TK_U16 || kind == MQ_TK_U32 || kind == MQ_TK_U64);
    switch (width) {
        case 1: { if (uns) { uint8_t v; std::memcpy(&v, p, 1); out = (int64_t)v; } else { int8_t v; std::memcpy(&v, p, 1); out = (int64_t)v; } return true; }
        case 2: { if (uns) { uint16_t v; std::memcpy(&v, p, 2); out = (int64_t)v; } else { int16_t v; std::memcpy(&v, p, 2); out = (int64_t)v; } return true; }
        case 4: { if (uns) { uint32_t v; std::memcpy(&v, p, 4); out = (int64_t)v; } else { int32_t v; std::memcpy(&v, p, 4); out = (int64_t)v; } return true; }
        case 8: { if (uns) { uint64_t v; std::memcpy(&v, p, 8); out = (int64_t)v; } else { int64_t v; std::memcpy(&v, p, 8); out = v; } return true; }
        default: return false;
    }
}
bool store_from_i64(uint8_t* p, mq_type_kind kind, size_t width, int64_t v) {
    if (kind == MQ_TK_F32) { float f = (float)v; std::memcpy(p, &f, 4); return true; }
    if (kind == MQ_TK_F64) { double d = (double)v; std::memcpy(p, &d, 8); return true; }
    if (kind == MQ_TK_BOOL) { *p = v != 0 ? 1 : 0; return true; }
    const bool uns = (kind == MQ_TK_U8 || kind == MQ_TK_U16 || kind == MQ_TK_U32 || kind == MQ_TK_U64);
    switch (width) {
        case 1: { if (uns) { uint8_t x = (uint8_t)v; std::memcpy(p, &x, 1); } else { int8_t x = (int8_t)v; std::memcpy(p, &x, 1); } return true; }
        case 2: { if (uns) { uint16_t x = (uint16_t)v; std::memcpy(p, &x, 2); } else { int16_t x = (int16_t)v; std::memcpy(p, &x, 2); } return true; }
        case 4: { if (uns) { uint32_t x = (uint32_t)v; std::memcpy(p, &x, 4); } else { int32_t x = (int32_t)v; std::memcpy(p, &x, 4); } return true; }
        case 8: { if (uns) { uint64_t x = (uint64_t)v; std::memcpy(p, &x, 8); } else { int64_t x = v; std::memcpy(p, &x, 8); } return true; }
        default: return false;
    }
}

} // namespace

extern "C" {

mq_reflect_ctx* mq_reflect_create(void) { return new mq_reflect_ctx(); }
void mq_reflect_destroy(mq_reflect_ctx* ctx) { delete ctx; }

int mq_reflect_register(mq_reflect_ctx* ctx, const mq_type_desc* type) {
    if (!ctx || !type) return 1;
    auto it = ctx->by_id.find(type->type_id);
    if (it != ctx->by_id.end()) return it->second == type ? 0 : 1;
    ctx->by_id[type->type_id] = type;
    if (type->name) ctx->by_name[type->name] = type;
    ctx->types.push_back(type);
    return 0;
}

int mq_reflect_load_schema(mq_reflect_ctx* ctx) {
    if (!ctx) return 1;
    for (uint32_t i = 0; i < mq_schema_type_count; ++i) mq_reflect_register(ctx, mq_schema_types[i]);
    return 0;
}

const mq_type_desc* mq_reflect_type_by_id(mq_reflect_ctx* ctx, uint32_t type_id) {
    if (!ctx) return nullptr;
    auto it = ctx->by_id.find(type_id);
    return it == ctx->by_id.end() ? nullptr : it->second;
}
const mq_type_desc* mq_reflect_type_by_name(mq_reflect_ctx* ctx, const char* fq_name) {
    if (!ctx || !fq_name) return nullptr;
    auto it = ctx->by_name.find(std::string_view(fq_name));
    return it == ctx->by_name.end() ? nullptr : it->second;
}

uint32_t mq_reflect_count(mq_reflect_ctx* ctx) {
    return ctx ? (uint32_t)ctx->types.size() : 0u;
}
const mq_type_desc* mq_reflect_type_at(mq_reflect_ctx* ctx, uint32_t index) {
    if (!ctx || index >= ctx->types.size()) return nullptr;
    return ctx->types[index];
}

const mq_field_desc* mq_reflect_field(const mq_type_desc* type, const char* field_name) {
    if (!type || !field_name) return nullptr;
    /* 生成式 O(1) 查找（FNV-1a 字段名 → descriptor）；未命中再回退线性扫描
     * （自定义模块注册的类型不在生成的 schema 表里）。 */
    if (const mq_field_desc* f = mq_schema_field(type, field_name)) return f;
    for (uint32_t i = 0; i < type->field_count; ++i)
        if (type->fields[i].name && std::strcmp(type->fields[i].name, field_name) == 0)
            return &type->fields[i];
    return nullptr;
}

const mq_field_desc* mq_reflect_field_path(mq_reflect_ctx* ctx, const mq_type_desc* type,
                                           const char* path, uint32_t* out_absolute_offset) {
    if (!ctx || !type || !path) return nullptr;
    uint32_t acc = 0;
    const char* seg = path;
    while (*seg) {
        const char* dot = seg; while (*dot && *dot != '.') ++dot;
        std::string name(seg, (size_t)(dot - seg));
        const mq_field_desc* f = mq_reflect_field(type, name.c_str());
        if (!f) return nullptr;
        acc += f->offset;
        if (*dot == '\0') { if (out_absolute_offset) *out_absolute_offset = acc; return f; }
        if (f->kind != MQ_TK_STRUCT) return nullptr;
        const mq_type_desc* ft = mq_reflect_type_by_id(ctx, f->type_id);
        if (!ft) return nullptr;
        type = ft; seg = dot + 1;
    }
    return nullptr;
}

int mq_reflect_get_f64(mq_reflect_ctx* ctx, const void* obj, const mq_field_desc* field, double* out) {
    if (!ctx || !obj || !field || !out) return 1;
    /* 生成的结构体访问器优先：直接读成员，不再按 offset + kind 分派。 */
    if (field->accessor && field->accessor->get_f64) {
        *out = field->accessor->get_f64(obj);
        return 0;
    }
    size_t w = field_scalar_size(ctx, field);
    if (!w) return 1;
    *out = load_as_double((const uint8_t*)obj + field->offset, field->kind, w);
    return 0;
}
int mq_reflect_set_f64(mq_reflect_ctx* ctx, void* obj, const mq_field_desc* field, double value) {
    if (!ctx || !obj || !field) return 1;
    if (field->accessor && field->accessor->set_f64) {
        field->accessor->set_f64(obj, value);
        return 0;
    }
    size_t w = field_scalar_size(ctx, field);
    if (!w) return 1;
    return store_from_double((uint8_t*)obj + field->offset, field->kind, w, value) ? 0 : 1;
}
int mq_reflect_get_i64(mq_reflect_ctx* ctx, const void* obj, const mq_field_desc* field, int64_t* out) {
    if (!ctx || !obj || !field || !out) return 1;
    /* 64 位整数直接走按宽 memcpy，避免经 double 中转截断 >2^53 的低位精度。 */
    size_t w = field_scalar_size(ctx, field);
    if (w) return load_as_i64((const uint8_t*)obj + field->offset, field->kind, w, *out) ? 0 : 1;
    double d = 0.0;
    if (mq_reflect_get_f64(ctx, obj, field, &d)) return 1;
    *out = (int64_t)d;
    return 0;
}
int mq_reflect_set_i64(mq_reflect_ctx* ctx, void* obj, const mq_field_desc* field, int64_t value) {
    if (!ctx || !obj || !field) return 1;
    size_t w = field_scalar_size(ctx, field);
    if (w) return store_from_i64((uint8_t*)obj + field->offset, field->kind, w, value) ? 0 : 1;
    return mq_reflect_set_f64(ctx, obj, field, (double)value);
}

int mq_reflect_visit(mq_reflect_ctx* ctx, void* obj, const mq_type_desc* type, const mq_visitor* visitor) {
    if (!ctx || !type || !visitor) return 1;
    if (visitor->on_enter && visitor->on_enter(visitor->user, type, obj)) return 1;
    for (uint32_t i = 0; i < type->field_count; ++i) {
        const mq_field_desc* f = &type->fields[i];
        uint8_t* fp = (uint8_t*)obj + f->offset;
        if (f->kind == MQ_TK_STRUCT) {
            const mq_type_desc* ft = mq_reflect_type_by_id(ctx, f->type_id);
            if (ft) { if (mq_reflect_visit(ctx, fp, ft, visitor)) return 1; continue; }
        } else if (f->kind == MQ_TK_ARRAY_FIXED) {
            const mq_type_desc* et = mq_reflect_type_by_id(ctx, f->type_id);
            if (et && f->count) {
                for (uint32_t j = 0; j < f->count; ++j)
                    if (mq_reflect_visit(ctx, fp + (size_t)j * et->size, et, visitor)) return 1;
                continue;
            }
        }
        if (visitor->on_field && visitor->on_field(visitor->user, f, fp)) return 1;
    }
    if (visitor->on_exit && visitor->on_exit(visitor->user, type, obj)) return 1;
    return 0;
}

} // extern "C"
