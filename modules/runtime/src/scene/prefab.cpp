/* Prefab 文档解析、variant 继承与 override 合并（docs/39）。
 *
 * 资源仍是纯数据 JSON（.prefab.json）：{ name, entities }。
 *   · variant：{ name, variant_of, overrides[], entities[]? } —— 继承 base + 追加实体（可选）+ 覆盖；
 *   · 实例：scn.PrefabInstance.overrides[]（或内联 source 简写的 overrides[]）。
 * 引擎在展开前把“base + variant diff + 实例 diff”合并成一份实体 JSON，再交给 load_entity；
 * 每个实例独立解析/合并，互不共享可变状态。 */
#include "../runtime_engine.h"

#include <cstdlib>

namespace maque::rt {
namespace {

/* 极简可变 JSON 值（保留对象键声明序与重复键；数字保留原始词素，避免 64 位精度损失）。 */
struct PVal {
    enum class Kind { Null, Bool, Num, Str, Arr, Obj };
    Kind kind = Kind::Null;
    bool b = false;
    double num = 0.0;
    std::string raw_num;
    std::string str;
    std::vector<PVal> arr;
    std::vector<std::pair<std::string, PVal>> obj;
};

struct JParser {
    const char* p = nullptr;
    const char* end = nullptr;
    bool ok = true;
    std::string err;
    int depth = 0;

    void skip() {
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) ++p;
    }
    bool fail(const char* why) {
        if (ok) { ok = false; err = why; }
        return false;
    }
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
        if (cp <= 0x7Fu) s.push_back((char)cp);
        else if (cp <= 0x7FFu) {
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
    std::string parse_str() {
        std::string s;
        if (p >= end || *p != '"') { fail("expected string"); return s; }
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
                        if (end - (p + 1) < 4) { fail("bad unicode escape"); return s; }
                        uint32_t cp = 0;
                        if (!hex4(p + 1, cp)) { fail("bad unicode escape"); return s; }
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
            } else {
                s.push_back(*p);
            }
            ++p;
        }
        if (p < end) ++p; else fail("unterminated string");
        return s;
    }
    bool parse_num(PVal& v) {
        const char* start = p;
        auto digits = [&]() {
            const char* q = p;
            while (p < end && *p >= '0' && *p <= '9') ++p;
            return p > q;
        };
        if (p < end && *p == '-') ++p;
        if (p < end && *p == '0') {
            ++p;
        } else if (!digits()) {
            return fail("bad number");
        }
        if (p < end && *p == '.') {
            ++p;
            if (!digits()) return fail("bad number");
        }
        if (p < end && (*p == 'e' || *p == 'E')) {
            ++p;
            if (p < end && (*p == '+' || *p == '-')) ++p;
            if (!digits()) return fail("bad number");
        }
        v.kind = PVal::Kind::Num;
        v.raw_num.assign(start, (size_t)(p - start));
        char* endp = nullptr;
        v.num = std::strtod(v.raw_num.c_str(), &endp);
        return true;
    }
    PVal parse_value() {
        skip();
        PVal v;
        if (p >= end) { fail("unexpected end"); return v; }
        if (++depth > 256) { fail("nesting too deep"); return v; }
        const char c = *p;
        if (c == '{') {
            ++p; skip(); v.kind = PVal::Kind::Obj;
            if (p < end && *p == '}') { ++p; --depth; return v; }
            for (;;) {
                skip();
                std::string key = parse_str();
                if (!ok) break;
                skip();
                if (p >= end || *p != ':') { fail("expected ':'"); break; }
                ++p;
                v.obj.emplace_back(std::move(key), parse_value());
                if (!ok) break;
                skip();
                if (p < end && *p == ',') { ++p; continue; }
                if (p < end && *p == '}') { ++p; break; }
                fail("expected ',' or '}'");
                break;
            }
        } else if (c == '[') {
            ++p; skip(); v.kind = PVal::Kind::Arr;
            if (p < end && *p == ']') { ++p; --depth; return v; }
            for (;;) {
                v.arr.push_back(parse_value());
                if (!ok) break;
                skip();
                if (p < end && *p == ',') { ++p; continue; }
                if (p < end && *p == ']') { ++p; break; }
                fail("expected ',' or ']'");
                break;
            }
        } else if (c == '"') {
            v.kind = PVal::Kind::Str;
            v.str = parse_str();
        } else if (c == 't' && end - p >= 4 && std::strncmp(p, "true", 4) == 0) {
            p += 4; v.kind = PVal::Kind::Bool; v.b = true;
        } else if (c == 'f' && end - p >= 5 && std::strncmp(p, "false", 5) == 0) {
            p += 5; v.kind = PVal::Kind::Bool; v.b = false;
        } else if (c == 'n' && end - p >= 4 && std::strncmp(p, "null", 4) == 0) {
            p += 4; v.kind = PVal::Kind::Null;
        } else {
            parse_num(v);
        }
        --depth;
        return v;
    }
};

bool parse_json(const std::string& text, PVal& out, std::string& err) {
    JParser jp;
    jp.p = text.data();
    jp.end = text.data() + text.size();
    out = jp.parse_value();
    if (jp.ok) {
        jp.skip();
        if (jp.p != jp.end) jp.fail("trailing characters");
    }
    if (!jp.ok) {
        err = jp.err.empty() ? "invalid json" : jp.err;
        return false;
    }
    return true;
}

void dump_json(const PVal& v, std::string& out) {
    switch (v.kind) {
        case PVal::Kind::Null: out += "null"; return;
        case PVal::Kind::Bool: out += v.b ? "true" : "false"; return;
        case PVal::Kind::Num: out += v.raw_num.empty() ? "0" : v.raw_num; return;
        case PVal::Kind::Str: write_json_string_pub(out, v.str); return;
        case PVal::Kind::Arr:
            out += '[';
            for (size_t i = 0; i < v.arr.size(); ++i) {
                if (i) out += ',';
                dump_json(v.arr[i], out);
            }
            out += ']';
            return;
        case PVal::Kind::Obj:
            out += '{';
            for (size_t i = 0; i < v.obj.size(); ++i) {
                if (i) out += ',';
                write_json_string_pub(out, v.obj[i].first);
                out += ':';
                dump_json(v.obj[i].second, out);
            }
            out += '}';
            return;
    }
}

const PVal* obj_get(const PVal& o, const char* key) {
    if (o.kind != PVal::Kind::Obj) return nullptr;
    for (const auto& kv : o.obj)
        if (kv.first == key) return &kv.second;
    return nullptr;
}
PVal* obj_get(PVal& o, const char* key) {
    if (o.kind != PVal::Kind::Obj) return nullptr;
    for (auto& kv : o.obj)
        if (kv.first == key) return &kv.second;
    return nullptr;
}
void obj_set(PVal& o, const char* key, const PVal& value) {
    if (o.kind != PVal::Kind::Obj) return;
    if (PVal* p = obj_get(o, key)) { *p = value; return; }
    o.obj.emplace_back(key, value);
}
const PVal* pstr(const PVal* v) { return v && v->kind == PVal::Kind::Str ? v : nullptr; }

bool parse_index(const std::string& s, uint32_t& out) {
    if (s.empty()) return false;
    uint64_t v = 0;
    for (char c : s) {
        if (c < '0' || c > '9') return false;
        v = v * 10 + (uint64_t)(c - '0');
        if (v > 0xFFFFFFFFull) return false;
    }
    out = (uint32_t)v;
    return true;
}

/* 节点路径："/" 分隔；"name" / "name[n]"（同名第 n 个，0 起）/ "#n"（当前层第 n 个）。
 * 空路径只在 prefab 恰有一个根实体时合法。 */
bool resolve_node_path(PVal& doc, const std::string& path, PVal*& out, std::string& err) {
    PVal* ents = obj_get(doc, "entities");
    if (!ents || ents->kind != PVal::Kind::Arr) {
        err = "prefab has no entities array";
        return false;
    }
    if (path.empty()) {
        if (ents->arr.size() != 1) {
            err = "empty node path requires exactly one root entity (found " +
                  std::to_string(ents->arr.size()) + ")";
            return false;
        }
        out = &ents->arr[0];
        return true;
    }
    std::vector<PVal>* level = &ents->arr;
    size_t start = 0;
    for (;;) {
        const size_t slash = path.find('/', start);
        const bool last = slash == std::string::npos;
        const std::string tok = path.substr(start, last ? std::string::npos : slash - start);
        if (tok.empty()) {
            err = "malformed node path '" + path + "'";
            return false;
        }
        PVal* picked = nullptr;
        if (tok[0] == '#') {
            uint32_t idx = 0;
            if (!parse_index(tok.substr(1), idx) || idx >= level->size()) {
                err = "node path '" + path + "' has no entity '" + tok + "'";
                return false;
            }
            picked = &(*level)[idx];
        } else {
            std::string name = tok;
            uint32_t occurrence = 0;
            if (tok.size() >= 3 && tok.back() == ']') {
                const size_t lb = tok.rfind('[');
                if (lb != std::string::npos && lb + 2 <= tok.size() - 1) {
                    const std::string inner = tok.substr(lb + 1, tok.size() - lb - 2);
                    if (parse_index(inner, occurrence)) {
                        name = tok.substr(0, lb);
                    }
                }
            }
            if (name.empty()) {
                err = "malformed node path '" + path + "'";
                return false;
            }
            uint32_t seen = 0;
            for (PVal& e : *level) {
                if (e.kind != PVal::Kind::Obj) continue;
                const PVal* nm = pstr(obj_get(e, "name"));
                if (!nm || nm->str != name) continue;
                if (seen == occurrence) { picked = &e; break; }
                ++seen;
            }
            if (!picked) {
                err = "node '" + tok + "' not found on path '" + path + "'";
                return false;
            }
        }
        if (last) { out = picked; return true; }
        PVal* kids = obj_get(*picked, "children");
        if (!kids || kids->kind != PVal::Kind::Arr) {
            err = "node path '" + path + "' descends into '" + tok + "' which has no children";
            return false;
        }
        level = &kids->arr;
        start = slash + 1;
    }
}

PVal* find_component(PVal& ent, const std::string& type_name) {
    PVal* comps = obj_get(ent, "components");
    if (!comps || comps->kind != PVal::Kind::Arr) return nullptr;
    for (PVal& c : comps->arr) {
        if (c.kind != PVal::Kind::Obj) continue;
        const PVal* t = obj_get(c, "$type");
        if (!t) t = obj_get(c, "type");
        if (t && t->kind == PVal::Kind::Str && t->str == type_name) return &c;
    }
    return nullptr;
}

bool set_field_path(PVal& comp, const std::string& path, PVal value, std::string& err) {
    if (path.empty()) { err = "empty field path"; return false; }
    PVal* cur = &comp;
    size_t start = 0;
    for (;;) {
        const size_t dot = path.find('.', start);
        const bool last = dot == std::string::npos;
        const std::string seg = path.substr(start, last ? std::string::npos : dot - start);
        if (seg.empty()) { err = "malformed field path '" + path + "'"; return false; }
        if (!last) {
            if (cur->kind == PVal::Kind::Obj) {
                PVal* next = obj_get(*cur, seg.c_str());
                if (!next) { err = "field path '" + path + "' missing '" + seg + "'"; return false; }
                cur = next;
            } else if (cur->kind == PVal::Kind::Arr) {
                uint32_t idx = 0;
                if (!parse_index(seg, idx) || idx >= cur->arr.size()) {
                    err = "field path '" + path + "' has bad array index '" + seg + "'";
                    return false;
                }
                cur = &cur->arr[idx];
            } else {
                err = "field path '" + path + "' traverses a scalar at '" + seg + "'";
                return false;
            }
            start = dot + 1;
            continue;
        }
        if (cur->kind == PVal::Kind::Obj) {
            if (PVal* existing = obj_get(*cur, seg.c_str())) *existing = std::move(value);
            else cur->obj.emplace_back(seg, std::move(value));
            return true;
        }
        if (cur->kind == PVal::Kind::Arr) {
            uint32_t idx = 0;
            if (!parse_index(seg, idx) || idx >= cur->arr.size()) {
                err = "field path '" + path + "' has bad array index '" + seg + "'";
                return false;
            }
            cur->arr[idx] = std::move(value);
            return true;
        }
        err = "field path '" + path + "' cannot set a scalar at '" + seg + "'";
        return false;
    }
}

const char* kind_name(mq_type_kind k) {
    switch (k) {
        case MQ_TK_BOOL: return "bool";
        case MQ_TK_I8: case MQ_TK_I16: case MQ_TK_I32: case MQ_TK_I64: return "integer";
        case MQ_TK_U8: case MQ_TK_U16: case MQ_TK_U32: case MQ_TK_U64: return "unsigned";
        case MQ_TK_F32: case MQ_TK_F64: return "number";
        case MQ_TK_ENUM: return "enum";
        case MQ_TK_STRUCT: return "object";
        case MQ_TK_ARRAY_FIXED: case MQ_TK_ARRAY_DYN: return "array";
        case MQ_TK_STRING: return "string";
        case MQ_TK_MAP: return "object";
        case MQ_TK_ENTITY_REF: case MQ_TK_ASSET_REF: return "ref string";
        case MQ_TK_OPTIONAL: return "value";
    }
    return "value";
}

bool value_matches_field(const mq_field_desc* f, const PVal& v) {
    if (!f) return true;
    switch (f->kind) {
        case MQ_TK_BOOL:
            return v.kind == PVal::Kind::Bool || v.kind == PVal::Kind::Num;
        case MQ_TK_I8: case MQ_TK_I16: case MQ_TK_I32: case MQ_TK_I64:
        case MQ_TK_U8: case MQ_TK_U16: case MQ_TK_U32: case MQ_TK_U64:
        case MQ_TK_F32: case MQ_TK_F64:
            return v.kind == PVal::Kind::Num || v.kind == PVal::Kind::Bool;
        case MQ_TK_ENUM:
            return v.kind == PVal::Kind::Num || v.kind == PVal::Kind::Str;
        case MQ_TK_STRING:
            return v.kind == PVal::Kind::Str;
        case MQ_TK_STRUCT:
        case MQ_TK_MAP:
            return v.kind == PVal::Kind::Obj;
        case MQ_TK_ARRAY_DYN:
            return v.kind == PVal::Kind::Arr;
        case MQ_TK_ARRAY_FIXED:
            if (v.kind == PVal::Kind::Arr) return true;
            return f->elem_kind == MQ_TK_I8 && v.kind == PVal::Kind::Str;
        case MQ_TK_ENTITY_REF:
        case MQ_TK_ASSET_REF:
            return v.kind == PVal::Kind::Str || v.kind == PVal::Kind::Num;
        case MQ_TK_OPTIONAL:
            return true;
    }
    return true;
}

/* 按反射描述符校验字段路径（防拼写错误静默无效）并返回叶子字段描述（数组元素叶子为 null）。 */
bool validate_field_path(Engine& eng, const mq_type_desc* root, const std::string& path,
                         const mq_field_desc*& leaf, std::string& err) {
    leaf = nullptr;
    if (!root) { err = "unknown component type"; return false; }
    std::vector<std::string> segs;
    size_t start = 0;
    for (;;) {
        const size_t dot = path.find('.', start);
        const std::string seg = path.substr(start, dot == std::string::npos ? std::string::npos : dot - start);
        if (seg.empty()) { err = "malformed field path '" + path + "'"; return false; }
        segs.push_back(seg);
        if (dot == std::string::npos) break;
        start = dot + 1;
    }
    const mq_type_desc* cur = root;
    for (size_t i = 0; i < segs.size(); ++i) {
        const bool last = i + 1 == segs.size();
        const mq_field_desc* f = mq_reflect_field(cur, segs[i].c_str());
        if (!f) {
            err = "field '" + segs[i] + "' not found in type '" +
                  (cur->name ? cur->name : "?") + "'";
            return false;
        }
        if (last) { leaf = f; return true; }
        if (f->kind == MQ_TK_STRUCT) {
            cur = mq_reflect_type_by_id(eng.reflect, f->type_id);
            if (!cur) { err = "field '" + segs[i] + "' has unknown struct type"; return false; }
            continue;
        }
        if (f->kind == MQ_TK_ARRAY_DYN || f->kind == MQ_TK_ARRAY_FIXED) {
            if (i + 1 >= segs.size()) { err = "malformed field path '" + path + "'"; return false; }
            uint32_t idx = 0;
            if (!parse_index(segs[++i], idx)) {
                err = "field path '" + path + "' expects an array index after '" + segs[i - 1] + "'";
                return false;
            }
            if (i + 1 == segs.size()) return true;         /* 数组元素叶子：类型检查跳过 */
            const mq_type_desc* et = nullptr;
            if (f->elem_type_id) et = mq_reflect_type_by_id(eng.reflect, f->elem_type_id);
            if (!et && f->type_id) et = mq_reflect_type_by_id(eng.reflect, f->type_id);
            if (!et) {
                err = "field path '" + path + "' cannot traverse scalar array '" + segs[i - 1] + "'";
                return false;
            }
            cur = et;
            continue;
        }
        err = "field path '" + path + "' traverses non-struct field '" + segs[i] + "'";
        return false;
    }
    return true;
}

bool apply_one_override(Engine& eng, PVal& doc, const PrefabOverrideSpec& o, std::string& err) {
    if (o.component.empty()) { err = "missing component"; return false; }
    if (o.field.empty()) { err = "missing field"; return false; }
    if (o.value_json.empty()) { err = "missing value_json"; return false; }
    PVal value;
    if (!parse_json(o.value_json, value, err)) {
        err = "invalid value_json: " + err;
        return false;
    }
    const mq_type_desc* ct = mq_reflect_type_by_name(eng.reflect, o.component.c_str());
    if (!ct) {
        err = "unknown component type '" + o.component + "'";
        return false;
    }
    const mq_field_desc* leaf = nullptr;
    if (!validate_field_path(eng, ct, o.field, leaf, err)) return false;
    if (leaf && !value_matches_field(leaf, value)) {
        err = "value_json does not match field type '" + std::string(kind_name(leaf->kind)) + "'";
        return false;
    }
    PVal* node = nullptr;
    if (!resolve_node_path(doc, o.node, node, err)) return false;
    PVal* comp = find_component(*node, o.component);
    if (!comp) {
        err = "component '" + o.component + "' not found";
        return false;
    }
    return set_field_path(*comp, o.field, std::move(value), err);
}

void apply_overrides(Engine& eng, PVal& doc, const std::vector<PrefabOverrideSpec>& list,
                     const std::string& label) {
    for (const auto& o : list) {
        std::string err;
        if (!apply_one_override(eng, doc, o, err)) {
            std::print(stderr,
                       "runtime: prefab override ignored ({}): {} [node='{}' component='{}' field='{}']\n",
                       label, err, o.node, o.component, o.field);
            mq_obs_event(eng.obs, "runtime", 2, "prefab_override_invalid");
        }
    }
}

std::vector<PrefabOverrideSpec> specs_from_pval(const PVal* arr) {
    std::vector<PrefabOverrideSpec> out;
    if (!arr || arr->kind != PVal::Kind::Arr) return out;
    for (const PVal& item : arr->arr) {
        if (item.kind != PVal::Kind::Obj) {
            out.push_back(PrefabOverrideSpec{});
            continue;
        }
        PrefabOverrideSpec s;
        if (const PVal* v = pstr(obj_get(item, "node"))) s.node = v->str;
        if (const PVal* v = pstr(obj_get(item, "component"))) s.component = v->str;
        if (const PVal* v = pstr(obj_get(item, "field"))) s.field = v->str;
        if (const PVal* v = pstr(obj_get(item, "value_json"))) s.value_json = v->str;
        out.push_back(std::move(s));
    }
    return out;
}

bool chain_has(const std::vector<std::string>* chain, const std::string& path) {
    if (!chain) return false;
    for (const auto& c : *chain)
        if (c == path) return true;
    return false;
}

bool resolve_prefab_doc(Engine& eng, const std::string& src_vfs, const std::string& display,
                        const std::vector<std::string>* chain, int depth, PVal& out) {
    if (depth > 64) {
        std::print(stderr, "runtime: prefab nesting too deep (>64), aborted at depth {}\n", depth);
        return false;
    }
    if (chain_has(chain, src_vfs)) {
        std::print(stderr, "runtime: cyclic prefab reference '{}' — skipped\n", display);
        mq_obs_event(eng.obs, "runtime", 3, "prefab_cycle");
        return false;
    }
    void* pd = nullptr;
    size_t pn = 0;
    if (mq_vfs_read(eng.vfs, src_vfs.c_str(), &pd, &pn) != MQ_VFS_OK) {
        std::print(stderr, "runtime: prefab not found '{}' (resolved '{}')\n", display, src_vfs);
        return false;
    }
    std::string text((char*)pd, pn);
    mq_vfs_free(pd);
    PVal root;
    std::string perr;
    if (!parse_json(text, root, perr) || root.kind != PVal::Kind::Obj) {
        std::print(stderr, "runtime: prefab json parse failed '{}': {}\n",
                   display, perr.empty() ? "root must be object" : perr);
        return false;
    }
    std::vector<std::string> child_chain = chain ? *chain : std::vector<std::string>{};
    child_chain.push_back(src_vfs);
    const PVal* variant_raw = obj_get(root, "variant_of");
    const PVal* variant = pstr(variant_raw);
    if (variant_raw && !variant) {
        std::print(stderr, "runtime: prefab variant '{}' has non-string variant_of\n", display);
        return false;
    }
    if (variant) {
        if (variant->str.empty()) {
            std::print(stderr, "runtime: prefab variant '{}' has empty variant_of\n", display);
            return false;
        }
        const std::string base_vfs = vfs_join(vfs_dirname(src_vfs), variant->str);
        PVal base;
        if (!resolve_prefab_doc(eng, base_vfs, variant->str, &child_chain, depth + 1, base)) {
            std::print(stderr, "runtime: prefab variant '{}' skipped: base '{}' failed\n",
                       display, variant->str);
            return false;
        }
        out = std::move(base);
        if (const PVal* own_entities = obj_get(root, "entities"); own_entities) {
            if (own_entities->kind != PVal::Kind::Arr) {
                std::print(stderr, "runtime: prefab variant '{}' has non-array entities — ignored\n", display);
            } else {
                PVal* target = obj_get(out, "entities");
                if (!target || target->kind != PVal::Kind::Arr) {
                    out.obj.emplace_back("entities", PVal{PVal::Kind::Arr});
                    target = &out.obj.back().second;
                }
                target->arr.insert(target->arr.end(), own_entities->arr.begin(), own_entities->arr.end());
            }
        }
        if (const PVal* nm = pstr(obj_get(root, "name"))) obj_set(out, "name", *nm);
        apply_overrides(eng, out, specs_from_pval(obj_get(root, "overrides")), display);
    } else {
        out = std::move(root);
        apply_overrides(eng, out, specs_from_pval(obj_get(out, "overrides")), display);
    }
    return true;
}

}  // namespace

std::vector<PrefabOverrideSpec> read_prefab_overrides(const mq_json* list) {
    std::vector<PrefabOverrideSpec> out;
    const uint32_t n = mq_json_len(list);
    for (uint32_t i = 0; i < n; ++i) {
        const mq_json* item = mq_json_at(list, i);
        PrefabOverrideSpec s;
        auto read_s = [&](const char* key) -> std::string {
            const char* v = mq_json_str(mq_json_get(item, key), nullptr);
            return v ? std::string(v) : std::string();
        };
        s.node = read_s("node");
        s.component = read_s("component");
        s.field = read_s("field");
        s.value_json = read_s("value_json");
        out.push_back(std::move(s));
    }
    return out;
}

bool build_prefab_instance_json(Engine& eng, const std::string& src,
                                std::vector<std::string>* chain, int depth,
                                const std::vector<PrefabOverrideSpec>& instance_overrides,
                                std::string& out_json) {
    const std::string src_vfs = vfs_join(eng.building_base, src);
    PVal doc;
    if (!resolve_prefab_doc(eng, src_vfs, src, chain, depth, doc)) return false;
    apply_overrides(eng, doc, instance_overrides, src);
    std::string out;
    dump_json(doc, out);
    out_json = std::move(out);
    return true;
}

}  // namespace maque::rt
