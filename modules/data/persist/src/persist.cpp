#include "core/persist/mq_persist.h"
#include "core/reflect/mq_reflect.h"

#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

/* 极简 JSON 值模型 */
struct JVal {
    enum Kind { Null, Bool, Num, Str, Arr, Obj } kind = Null;
    bool b = false;
    double num = 0.0;
    std::string str;
    std::vector<JVal> arr;
    std::vector<std::pair<std::string, JVal>> obj;
};

struct Parser {
    const char* p;
    const char* end;
    bool ok = true;
    int  depth = 0;
    static constexpr int kMaxDepth = 256;

    void skip() { while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) ++p; }
    bool fail() { ok = false; return false; }

    static bool hex4(const char* q, uint32_t& out) {
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = q[i];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= (uint32_t)(c - '0');
            else if (c >= 'a' && c <= 'f') v |= (uint32_t)(10 + c - 'a');
            else if (c >= 'A' && c <= 'F') v |= (uint32_t)(10 + c - 'A');
            else return false;
        }
        out = v;
        return true;
    }

    static void append_utf8(std::string& s, uint32_t cp) {
        if (cp <= 0x7Fu) {
            s.push_back((char)cp);
        } else if (cp <= 0x7FFu) {
            s.push_back((char)(0xC0u | (cp >> 6)));
            s.push_back((char)(0x80u | (cp & 0x3Fu)));
        } else if (cp <= 0xFFFFu) {
            s.push_back((char)(0xE0u | (cp >> 12)));
            s.push_back((char)(0x80u | ((cp >> 6) & 0x3Fu)));
            s.push_back((char)(0x80u | (cp & 0x3Fu)));
        } else if (cp <= 0x10FFFFu) {
            s.push_back((char)(0xF0u | (cp >> 18)));
            s.push_back((char)(0x80u | ((cp >> 12) & 0x3Fu)));
            s.push_back((char)(0x80u | ((cp >> 6) & 0x3Fu)));
            s.push_back((char)(0x80u | (cp & 0x3Fu)));
        }
    }

    JVal parse() {
        skip();
        JVal v;
        if (p >= end) { fail(); return v; }
        if (depth >= kMaxDepth) { fail(); return v; }
        char c = *p;
        if (c == '{') { ++depth; v = parse_obj(); --depth; }
        else if (c == '[') { ++depth; v = parse_arr(); --depth; }
        else if (c == '"') { v.kind = JVal::Str; v.str = parse_str(); }
        else if (c == 't' || c == 'f') v = parse_bool();
        else if (c == 'n') v = parse_null();
        else v = parse_num();
        return v;
    }

    JVal parse_null() {
        JVal v; v.kind = JVal::Null;
        if (end - p >= 4 && std::strncmp(p, "null", 4) == 0) p += 4; else fail();
        return v;
    }
    JVal parse_bool() {
        JVal v; v.kind = JVal::Bool;
        if (end - p >= 4 && std::strncmp(p, "true", 4) == 0) { v.b = true; p += 4; }
        else if (end - p >= 5 && std::strncmp(p, "false", 5) == 0) { v.b = false; p += 5; }
        else fail();
        return v;
    }
    std::string parse_str() {
        std::string s;
        if (p >= end || *p != '"') { fail(); return s; }
        ++p;
        while (p < end && *p != '"') {
            if (*p == '\\' && p + 1 < end) {
                ++p;
                switch (*p) {
                    case 'n': s.push_back('\n'); break;
                    case 't': s.push_back('\t'); break;
                    case 'r': s.push_back('\r'); break;
                    case 'b': s.push_back('\b'); break;
                    case 'f': s.push_back('\f'); break;
                    case '"': s.push_back('"'); break;
                    case '\\': s.push_back('\\'); break;
                    case '/': s.push_back('/'); break;
                    case 'u': {
                        if (end - (p + 1) < 4) { fail(); return s; }
                        uint32_t cp = 0;
                        if (!hex4(p + 1, cp)) { fail(); return s; }
                        p += 4;
                        if (cp >= 0xD800u && cp <= 0xDBFFu && end - (p + 1) >= 6 &&
                            p[1] == '\\' && p[2] == 'u') {
                            uint32_t lo = 0;
                            if (hex4(p + 3, lo) && lo >= 0xDC00u && lo <= 0xDFFFu) {
                                cp = 0x10000u + (((cp - 0xD800u) << 10) | (lo - 0xDC00u));
                                p += 6;
                            }
                        }
                        append_utf8(s, cp);
                        break;
                    }
                    default: s.push_back(*p); break;
                }
            } else s.push_back(*p);
            ++p;
        }
        if (p < end) ++p; else fail();
        return s;
    }
    JVal parse_num() {
        JVal v; v.kind = JVal::Num;
        /* 严格限制在 [p, end) 内拷贝到 NUL 终止栈缓冲再调 strtod，杜绝非 NUL 缓冲越界读。 */
        char tmp[128];
        size_t n = 0;
        while (p + n < end && n + 1 < sizeof(tmp)) {
            const char c = p[n];
            if ((c >= '0' && c <= '9') || c == '-' || c == '+' || c == '.' || c == 'e' || c == 'E')
                tmp[n++] = c;
            else break;
        }
        if (n == 0) { fail(); return v; }
        tmp[n] = '\0';
        char* endp = nullptr;
        v.num = std::strtod(tmp, &endp);
        if (endp == tmp) { fail(); return v; }
        p += (size_t)(endp - tmp);
        return v;
    }
    JVal parse_arr() {
        JVal v; v.kind = JVal::Arr;
        ++p; skip();
        if (p < end && *p == ']') { ++p; return v; }
        for (;;) {
            v.arr.push_back(parse());
            if (!ok) return v;
            skip();
            if (p < end && *p == ',') { ++p; continue; }
            if (p < end && *p == ']') { ++p; break; }
            fail(); return v;
        }
        return v;
    }
    JVal parse_obj() {
        JVal v; v.kind = JVal::Obj;
        ++p; skip();
        if (p < end && *p == '}') { ++p; return v; }
        for (;;) {
            skip();
            std::string key = parse_str();
            if (!ok) return v;
            skip();
            if (p >= end || *p != ':') { fail(); return v; }
            ++p;
            v.obj.emplace_back(key, parse());
            if (!ok) return v;
            skip();
            if (p < end && *p == ',') { ++p; continue; }
            if (p < end && *p == '}') { ++p; break; }
            fail(); return v;
        }
        return v;
    }
};

size_t kind_width(mq_type_kind k) {
    switch (k) {
        case MQ_TK_BOOL: case MQ_TK_I8: case MQ_TK_U8:  return 1;
        case MQ_TK_I16:  case MQ_TK_U16:                return 2;
        case MQ_TK_I32:  case MQ_TK_U32: case MQ_TK_F32: return 4;
        case MQ_TK_I64:  case MQ_TK_U64: case MQ_TK_F64: return 8;
        /* 引用：固定布局 POD（EntityRef{u32,u32} / AssetRef{u64}）→ 8 字节（docs/06 §3） */
        case MQ_TK_ENTITY_REF:
        case MQ_TK_ASSET_REF: return 8;
        default: return 0;
    }
}

void write_scalar(mq_reflect_ctx* ctx, void* p, mq_type_kind kind, uint32_t type_id, double num) {
    size_t w = kind_width(kind);
    if (kind == MQ_TK_ENUM) { const mq_type_desc* e = mq_reflect_type_by_id(ctx, type_id); w = e ? e->size : 4; }
    if (w == 0) return;
    switch (kind) {
        case MQ_TK_F32: { float x = (float)num; std::memcpy(p, &x, 4); return; }
        case MQ_TK_F64: { std::memcpy(p, &num, 8); return; }
        case MQ_TK_BOOL: { uint8_t x = num != 0.0 ? 1 : 0; std::memcpy(p, &x, 1); return; }
        default: break;
    }
    const bool uns = (kind == MQ_TK_U8 || kind == MQ_TK_U16 || kind == MQ_TK_U32 || kind == MQ_TK_U64);
    switch (w) {
        case 1: { if (uns) { uint8_t x = (uint8_t)num; std::memcpy(p, &x, 1); } else { int8_t x = (int8_t)num; std::memcpy(p, &x, 1); } return; }
        case 2: { if (uns) { uint16_t x = (uint16_t)num; std::memcpy(p, &x, 2); } else { int16_t x = (int16_t)num; std::memcpy(p, &x, 2); } return; }
        case 4: { if (uns) { uint32_t x = (uint32_t)num; std::memcpy(p, &x, 4); } else { int32_t x = (int32_t)num; std::memcpy(p, &x, 4); } return; }
        case 8: { if (uns) { uint64_t x = (uint64_t)num; std::memcpy(p, &x, 8); } else { int64_t x = (int64_t)num; std::memcpy(p, &x, 8); } return; }
        default: return;
    }
}

void apply_field(mq_reflect_ctx* ctx, const mq_field_desc* f, void* field_ptr, const JVal& v);

void apply_struct(mq_reflect_ctx* ctx, const mq_type_desc* type, void* obj, const JVal& v) {
    if (type->flags & MQ_TYPE_ENUM) {
        if (v.kind == JVal::Num) write_scalar(ctx, obj, MQ_TK_ENUM, type->type_id, v.num);
        return;
    }
    if (v.kind != JVal::Obj) return;
    for (auto& kv : v.obj) {
        const mq_field_desc* f = mq_reflect_field(type, kv.first.c_str());
        if (!f) continue;                       /* 忽略未知键 */
        apply_field(ctx, f, (uint8_t*)obj + f->offset, kv.second);
    }
}

void apply_ref(mq_reflect_ctx* ctx, const mq_field_desc* f, void* fp, const JVal& v);

void apply_field(mq_reflect_ctx* ctx, const mq_field_desc* f, void* fp, const JVal& v) {
    switch (f->kind) {
        case MQ_TK_ASSET_REF:
        case MQ_TK_ENTITY_REF:
            apply_ref(ctx, f, fp, v);
            return;
        case MQ_TK_STRUCT: {
            const mq_type_desc* ft = mq_reflect_type_by_id(ctx, f->type_id);
            if (ft) apply_struct(ctx, ft, fp, v);
            return;
        }
        case MQ_TK_ENUM:
            if (v.kind == JVal::Num) { write_scalar(ctx, fp, MQ_TK_ENUM, f->type_id, v.num); return; }
            if (v.kind == JVal::Str) {
                /* 枚举名字面量（如 "Vertical" 或 "ContainerMode::Vertical"）→ 数值（docs/06） */
                const mq_type_desc* et = mq_reflect_type_by_id(ctx, f->type_id);
                if (!et || !et->values) return;
                const std::string& raw = v.str;
                const size_t sep = raw.rfind("::");
                const std::string want = sep == std::string::npos ? raw : raw.substr(sep + 2);
                for (uint32_t i = 0; i < et->value_count; ++i) {
                    if (want == et->values[i].name) {
                        write_scalar(ctx, fp, MQ_TK_ENUM, f->type_id, (double)et->values[i].value);
                        return;
                    }
                }
            }
            return;
        case MQ_TK_STRING:
            if (v.kind == JVal::Str) *reinterpret_cast<std::string*>(fp) = v.str;
            return;
        case MQ_TK_ARRAY_FIXED: {
            const mq_type_desc* et = mq_reflect_type_by_id(ctx, f->type_id);
            if (!et && f->elem_kind == MQ_TK_I8 && v.kind == JVal::Str) {
                /* char[N] 兼容 JSON 字符串输入：零填充后拷贝并保留 NUL 终止（若空间允许）。 */
                std::memset(fp, 0, f->count);
                const size_t copy_n = v.str.size() < f->count ? v.str.size() : (f->count ? f->count - 1 : 0);
                if (copy_n) std::memcpy(fp, v.str.data(), copy_n);
                return;
            }
            if (v.kind != JVal::Arr) return;
            if (et) {
                for (uint32_t i = 0; i < f->count && i < v.arr.size(); ++i)
                    apply_struct(ctx, et, (uint8_t*)fp + (size_t)i * et->size, v.arr[i]);
                return;
            }
            const size_t ew = kind_width(f->elem_kind);
            if (!ew) return;
            for (uint32_t i = 0; i < f->count && i < v.arr.size(); ++i) {
                uint8_t* ep = (uint8_t*)fp + (size_t)i * ew;
                if (f->elem_kind == MQ_TK_ASSET_REF || f->elem_kind == MQ_TK_ENTITY_REF)
                    apply_ref(ctx, f, ep, v.arr[i]);
                else if (v.arr[i].kind == JVal::Num)
                    write_scalar(ctx, ep, f->elem_kind, 0, v.arr[i].num);
                else if (v.arr[i].kind == JVal::Bool)
                    write_scalar(ctx, ep, f->elem_kind, 0, v.arr[i].b ? 1.0 : 0.0);
            }
            return;
        }
        case MQ_TK_ARRAY_DYN: {
            /* 动态数组：经容器算子（codegen 生成）类型化地 resize + 逐元素反序列化。
             * 元素是字符串时 elem_type_id = MQ_ELEM_TYPE_STRING（无具名类型）→ 直接按 std::string 处理。 */
            if (v.kind != JVal::Arr || !f->container_resize || !f->container_elem) return;
            if (f->elem_type_id == MQ_ELEM_TYPE_STRING) {
                f->container_resize(fp, (uint32_t)v.arr.size());
                for (uint32_t i = 0; i < (uint32_t)v.arr.size(); ++i) {
                    auto* e = (std::string*)f->container_elem(fp, i);
                    if (e && v.arr[i].kind == JVal::Str) *e = v.arr[i].str;
                    else if (e) e->clear();
                }
                return;
            }
            const mq_type_desc* et = mq_reflect_type_by_id(ctx, f->elem_type_id);
            if (et) {
                f->container_resize(fp, (uint32_t)v.arr.size());
                for (uint32_t i = 0; i < (uint32_t)v.arr.size(); ++i)
                    apply_struct(ctx, et, f->container_elem(fp, i), v.arr[i]);
                return;
            }
            const size_t ew = kind_width(f->elem_kind);
            if (!ew) return;
            f->container_resize(fp, (uint32_t)v.arr.size());
            for (uint32_t i = 0; i < (uint32_t)v.arr.size(); ++i) {
                void* ep = f->container_elem(fp, i);
                if (!ep) continue;
                if (f->elem_kind == MQ_TK_ASSET_REF || f->elem_kind == MQ_TK_ENTITY_REF)
                    apply_ref(ctx, f, ep, v.arr[i]);
                else if (v.arr[i].kind == JVal::Num)
                    write_scalar(ctx, ep, f->elem_kind, 0, v.arr[i].num);
                else if (v.arr[i].kind == JVal::Bool)
                    write_scalar(ctx, ep, f->elem_kind, 0, v.arr[i].b ? 1.0 : 0.0);
            }
            return;
        }
        default:
            if (v.kind == JVal::Num)       write_scalar(ctx, fp, f->kind, f->type_id, v.num);
            else if (v.kind == JVal::Bool) write_scalar(ctx, fp, f->kind, f->type_id, v.b ? 1.0 : 0.0);
            return;
    }
}

/* ---- 反射 → JSON 文本（与 load_json 往返一致；确定性顺序） ---- */
size_t kind_width(mq_type_kind k);

void write_json_scalar(std::string& out, const void* p, mq_type_kind kind) {
    switch (kind) {
        case MQ_TK_BOOL: { uint8_t v = 0; std::memcpy(&v, p, 1); out += v ? "true" : "false"; return; }
        case MQ_TK_F32: {
            float v = 0.0F; std::memcpy(&v, p, 4);
            char buf[64];
            std::snprintf(buf, sizeof buf, "%.9g", (double)v);
            out += buf;
            return;
        }
        case MQ_TK_F64: {
            double v = 0.0; std::memcpy(&v, p, 8);
            char buf[64];
            std::snprintf(buf, sizeof buf, "%.17g", v);
            out += buf;
            return;
        }
        case MQ_TK_I8:  { int8_t v = 0; std::memcpy(&v, p, 1); out += std::to_string((int)v); return; }
        case MQ_TK_U8:  { uint8_t v = 0; std::memcpy(&v, p, 1); out += std::to_string((unsigned)v); return; }
        case MQ_TK_I16: { int16_t v = 0; std::memcpy(&v, p, 2); out += std::to_string((int)v); return; }
        case MQ_TK_U16: { uint16_t v = 0; std::memcpy(&v, p, 2); out += std::to_string((unsigned)v); return; }
        case MQ_TK_I32: { int32_t v = 0; std::memcpy(&v, p, 4); out += std::to_string(v); return; }
        case MQ_TK_U32: { uint32_t v = 0; std::memcpy(&v, p, 4); out += std::to_string(v); return; }
        case MQ_TK_I64: { int64_t v = 0; std::memcpy(&v, p, 8); out += std::to_string(v); return; }
        case MQ_TK_U64: { uint64_t v = 0; std::memcpy(&v, p, 8); out += std::to_string(v); return; }
        case MQ_TK_ENUM: { int32_t v = 0; std::memcpy(&v, p, 4); out += std::to_string((long long)v); return; }
        /* 引用（{u32,u32} / {u64}）：输出 **十六进制字符串** —— 64 位内容哈希超出 double 精度
         * （2^53），走数值会在文本往返时丢位（docs/06 §3 稳定 ID）。 */
        case MQ_TK_ENTITY_REF:
        case MQ_TK_ASSET_REF: {
            uint64_t v = 0;
            std::memcpy(&v, p, 8);
            char hex[32];
            std::snprintf(hex, sizeof hex, "\"0x%016llx\"", (unsigned long long)v);
            out += hex;
            return;
        }
        default: out += "0"; return;
    }
}

void write_json_string(std::string& out, const std::string& s) {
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
                } else out += c;
        }
    }
    out += '"';
}

mq_type_kind enum_scalar_kind(const mq_type_desc* et) {
    if (!et) return MQ_TK_I32;
    switch (et->size) {
        case 1: return MQ_TK_I8;
        case 2: return MQ_TK_I16;
        case 8: return MQ_TK_I64;
        default: return MQ_TK_I32;
    }
}

void write_json_value(mq_reflect_ctx* ctx, const mq_type_desc* t, const void* obj, std::string& out);

void write_json_field(mq_reflect_ctx* ctx, const mq_field_desc* f, const void* fp, std::string& out) {
    switch (f->kind) {
        case MQ_TK_STRUCT: {
            const mq_type_desc* ft = mq_reflect_type_by_id(ctx, f->type_id);
            if (ft) write_json_value(ctx, ft, fp, out); else out += "null";
            return;
        }
        case MQ_TK_ENUM: {
            const mq_type_desc* et = mq_reflect_type_by_id(ctx, f->type_id);
            if (et) write_json_scalar(out, fp, enum_scalar_kind(et));
            else out += "0";
            return;
        }
        case MQ_TK_STRING: write_json_string(out, *reinterpret_cast<const std::string*>(fp)); return;
        case MQ_TK_ARRAY_FIXED: {
            const mq_type_desc* et = mq_reflect_type_by_id(ctx, f->type_id);
            const size_t ew = et ? 0 : kind_width(f->elem_kind);
            out += '[';
            for (uint32_t i = 0; i < f->count; ++i) {
                if (i) out += ',';
                if (et) write_json_value(ctx, et, (const uint8_t*)fp + (size_t)i * et->size, out);
                else if (ew) write_json_scalar(out, (const uint8_t*)fp + (size_t)i * ew, f->elem_kind);
                else out += "0";
            }
            out += ']';
            return;
        }
        case MQ_TK_ARRAY_DYN: {
            if (f->elem_type_id == MQ_ELEM_TYPE_STRING) {
                out += '[';
                if (f->container_size && f->container_elem) {
                    const uint32_t n = f->container_size(fp);
                    for (uint32_t i = 0; i < n; ++i) {
                        if (i) out += ',';
                        const auto* e = (const std::string*)f->container_elem(const_cast<void*>(fp), i);
                        write_json_string(out, e ? *e : std::string());
                    }
                }
                out += ']';
                return;
            }
            const mq_type_desc* et = mq_reflect_type_by_id(ctx, f->elem_type_id);
            out += '[';
            if (et && f->container_size && f->container_elem) {
                const uint32_t n = f->container_size(fp);
                for (uint32_t i = 0; i < n; ++i) {
                    if (i) out += ',';
                    write_json_value(ctx, et, f->container_elem(const_cast<void*>(fp), i), out);
                }
            } else if (!et && kind_width(f->elem_kind) && f->container_size && f->container_elem) {
                const uint32_t n = f->container_size(fp);
                for (uint32_t i = 0; i < n; ++i) {
                    if (i) out += ',';
                    write_json_scalar(out, f->container_elem(const_cast<void*>(fp), i), f->elem_kind);
                }
            }
            out += ']';
            return;
        }
        default: write_json_scalar(out, fp, f->kind); return;
    }
}

void write_json_value(mq_reflect_ctx* ctx, const mq_type_desc* t, const void* obj, std::string& out) {
    if (t->flags & MQ_TYPE_ENUM) { write_json_scalar(out, obj, enum_scalar_kind(t)); return; }
    out += '{';
    bool first = true;
    for (uint32_t i = 0; i < t->field_count; ++i) {
        const mq_field_desc* f = &t->fields[i];
        if (f->attrs_flags & MQ_ATTR_TRANSIENT) continue;      // 瞬态不落盘
        if (!first) out += ',';
        first = false;
        write_json_string(out, f->name ? f->name : "");
        out += ':';
        write_json_field(ctx, f, (const uint8_t*)obj + f->offset, out);
    }
    out += '}';
}

/* 引用赋值：字符串 "0x…" 优先（保真），数值回退兼容（≤2^53 的旧文本）。 */
void apply_ref(mq_reflect_ctx* ctx, const mq_field_desc* f, void* fp, const JVal& v) {
    (void)ctx; (void)f;
    uint64_t out = 0;
    if (v.kind == JVal::Str) {
        const char* q = v.str.c_str();
        if (q[0] == '0' && (q[1] == 'x' || q[1] == 'X')) q += 2;
        out = std::strtoull(q, nullptr, 16);
    } else if (v.kind == JVal::Num) {
        out = (uint64_t)v.num;
    } else {
        return;
    }
    std::memcpy(fp, &out, 8);
}

} // namespace

extern "C" size_t mq_persist_write_json(mq_reflect_ctx* ctx, const mq_type_desc* type, const void* obj,
                                        char* out, size_t cap) {
    if (!ctx || !type || !obj) return 0;
    std::string s;
    write_json_value(ctx, type, obj, s);
    if (!out || cap == 0) return s.size();
    if (s.size() + 1 > cap) return s.size() + 1;               // 需要更大缓冲（不写入）
    std::memcpy(out, s.data(), s.size());
    out[s.size()] = '\0';
    return s.size();
}

extern "C" int mq_persist_load_json(mq_reflect_ctx* ctx, const mq_type_desc* type, const char* json, size_t len, void* out) {
    if (!ctx || !type || !json || !out) return 1;
    Parser parser{ json, json + len };
    JVal root = parser.parse();
    if (!parser.ok || root.kind != JVal::Obj) return 2;
    apply_struct(ctx, type, out, root);
    return 0;
}

/* ---- 通用 JSON DOM ---- */
extern "C" mq_json* mq_json_parse(const char* text, size_t len) {
    if (!text) return nullptr;
    Parser parser{ text, text + len };
    auto* root = new JVal(parser.parse());
    if (!parser.ok) { delete root; return nullptr; }
    return reinterpret_cast<mq_json*>(root);
}
extern "C" void mq_json_free(mq_json* doc) { delete reinterpret_cast<JVal*>(doc); }
extern "C" const mq_json* mq_json_get(const mq_json* obj, const char* key) {
    if (!obj || !key) return nullptr;
    const auto* v = reinterpret_cast<const JVal*>(obj);
    if (v->kind != JVal::Obj) return nullptr;
    for (auto& kv : v->obj) if (kv.first == key) return reinterpret_cast<const mq_json*>(&kv.second);
    return nullptr;
}
extern "C" uint32_t mq_json_len(const mq_json* arr) {
    if (!arr) return 0;
    const auto* v = reinterpret_cast<const JVal*>(arr);
    return v->kind == JVal::Arr ? (uint32_t)v->arr.size() : 0u;
}
extern "C" const mq_json* mq_json_at(const mq_json* arr, uint32_t i) {
    if (!arr) return nullptr;
    const auto* v = reinterpret_cast<const JVal*>(arr);
    if (v->kind != JVal::Arr || i >= v->arr.size()) return nullptr;
    return reinterpret_cast<const mq_json*>(&v->arr[i]);
}
extern "C" double mq_json_num(const mq_json* v, double def) {
    if (!v) return def;
    const auto* j = reinterpret_cast<const JVal*>(v);
    if (j->kind == JVal::Num) return j->num;
    if (j->kind == JVal::Bool) return j->b ? 1.0 : 0.0;
    return def;
}
extern "C" const char* mq_json_str(const mq_json* v, const char* def) {
    if (!v) return def;
    const auto* j = reinterpret_cast<const JVal*>(v);
    return j->kind == JVal::Str ? j->str.c_str() : def;
}
extern "C" uint32_t mq_json_object_each(const mq_json* obj, mq_json_kv_fn fn, void* user) {
    if (!obj || !fn) return 0;
    const auto* v = reinterpret_cast<const JVal*>(obj);
    if (v->kind != JVal::Obj) return 0;
    uint32_t n = 0;
    for (auto& kv : v->obj) {
        std::string text;
        switch (kv.second.kind) {
            case JVal::Str:  text = kv.second.str; break;
            case JVal::Bool: text = kv.second.b ? "1" : "0"; break;
            case JVal::Num:  text = std::to_string(kv.second.num); break;
            case JVal::Null: text = ""; break;
            default: continue;                       // 容器值不参与键值文本遍历
        }
        ++n;
        if (fn(user, kv.first.c_str(), text.c_str()) != 0) break;
    }
    return n;
}

extern "C" int mq_persist_apply_json(mq_reflect_ctx* ctx, const mq_type_desc* type, const mq_json* node, void* out) {
    if (!ctx || !type || !node || !out) return 1;
    apply_struct(ctx, type, out, *reinterpret_cast<const JVal*>(node));
    return 0;
}
