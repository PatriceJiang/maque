#include "maque/codegen/generators/dts_gen.hpp"

#include "maque/codegen/common.hpp"
#include "maque/codegen/writer.hpp"

#include <algorithm>
#include <map>
#include <set>
#include <unordered_set>

namespace maque::codegen {

namespace {

bool is_ts_reserved(std::string_view name) noexcept {
    static const std::unordered_set<std::string_view> kReserved = {
        "break", "case", "catch", "class", "const", "continue", "debugger", "default", "delete", "do",
        "else", "enum", "export", "extends", "false", "finally", "for", "function", "if", "import",
        "in", "instanceof", "new", "null", "return", "super", "switch", "this", "throw", "true",
        "try", "typeof", "var", "void", "while", "with", "yield", "let", "static", "implements",
        "interface", "package", "private", "protected", "public",
    };
    return kReserved.contains(name);
}

std::string safe_param(std::string_view name) {
    return is_ts_reserved(name) ? (std::string(name) + "_") : std::string(name);
}

std::string esc_doc(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '*' && i + 1 < s.size() && s[i + 1] == '/') {
            out.append("* /");
            ++i;
        } else if (s[i] == '\r') {
            if (i + 1 < s.size() && s[i + 1] == '\n') ++i;
            out.push_back(' ');
        } else if (s[i] == '\n') {
            out.push_back(' ');
        } else {
            out.push_back(s[i]);
        }
    }
    return out;
}

// Compact single-line JSON serialization (matches JSON.stringify(val) without spaces).
void append_compact_json(StringBuilder& sb, const YamlValue& v) {
    switch (v.kind()) {
        case YamlValue::Kind::Null:   sb.append("null"); break;
        case YamlValue::Kind::Bool:   sb.append(v.as_bool() ? "true" : "false"); break;
        case YamlValue::Kind::Int:    sb.append_i64(v.as_int()); break;
        case YamlValue::Kind::Float:  sb.append_js_double(v.as_float()); break;
        case YamlValue::Kind::String: sb.append_json_string(v.as_string()); break;
        case YamlValue::Kind::Seq:
            sb.push('[');
            for (size_t i = 0; i < v.as_seq().size(); ++i) {
                if (i > 0) sb.push(',');
                append_compact_json(sb, v.as_seq()[i]);
            }
            sb.push(']');
            break;
        case YamlValue::Kind::Map:
            sb.push('{');
            for (size_t i = 0; i < v.as_map().size(); ++i) {
                if (i > 0) sb.push(',');
                sb.append_json_string(v.as_map()[i].first);
                sb.push(':');
                append_compact_json(sb, v.as_map()[i].second);
            }
            sb.push('}');
            break;
    }
}

std::string ref_name(const TypeDef& target, std::string_view cur_ns) {
    return target.ns == cur_ns ? target.name : target.fq_name;
}

std::optional<std::string> field_jsdoc(const FieldDef& f, std::string_view indent) {
    std::vector<std::string> tags;
    if (const auto* tt = f.find_attr("tooltip"); tt && tt->to_bool_js()) {
        tags.push_back(esc_doc(tt->to_string_js()));
    }
    if (const auto* u = f.find_attr("unit"); u && u->to_bool_js()) {
        tags.push_back("@unit " + esc_doc(u->to_string_js()));
    }
    if (const auto* rng = f.find_attr("range")) {
        StringBuilder j;
        append_compact_json(j, *rng);
        tags.push_back("@range " + esc_doc(j.view()));
    }
    if (f.default_value.has_value()) {
        std::string dv;
        if (f.default_value->is_seq()) {
            dv = "{";
            const auto& seq = f.default_value->as_seq();
            for (size_t i = 0; i < seq.size(); ++i) {
                if (i > 0) dv.append(", ");
                dv.append(seq[i].to_string_js());
            }
            dv.push_back('}');
        } else {
            dv = f.default_value->to_string_js();
        }
        if (!dv.empty()) {
            tags.push_back("@default " + esc_doc(dv));
        }
    }
    if (f.attr_bool("transient")) tags.push_back("@transient");
    if (f.attr_bool("deprecated")) tags.push_back("@deprecated");
    if (tags.empty()) return std::nullopt;

    std::string out(indent);
    out.append("/** ");
    for (size_t i = 0; i < tags.size(); ++i) {
        if (i > 0) out.push_back(' ');
        out.append(tags[i]);
    }
    out.append(" */");
    return out;
}

struct FieldTs {
    bool readonly = false;
    std::string get;
    std::string set;
    std::string data;
    std::string like;
};

std::optional<FieldTs> field_ts(const FieldDef& f, std::string_view cur_ns) {
    const auto& node = f.type_node;
    bool ro = f.attr_bool("readonly");
    if (node.cat == TypeNode::Cat::Scalar && node.name == "bool") {
        return FieldTs{ro, "boolean", "boolean | number", "boolean", "boolean | number"};
    }
    if (node.cat == TypeNode::Cat::Scalar ||
        node.cat == TypeNode::Cat::EntityRef ||
        node.cat == TypeNode::Cat::AssetRef) {
        return FieldTs{ro, "number", "number", "number", "number"};
    }
    if (node.cat == TypeNode::Cat::Named && node.resolved &&
        node.resolved->kind == TypeDef::Kind::Enum) {
        std::string er = ref_name(*node.resolved, cur_ns);
        std::string inp = er + " | number | keyof typeof " + er;
        return FieldTs{ro, er, inp, er, inp};
    }
    if (node.cat == TypeNode::Cat::String ||
        (node.cat == TypeNode::Cat::ArrayFixed && node.elem &&
         node.elem->cat == TypeNode::Cat::Scalar && node.elem->name == "char")) {
        return FieldTs{ro, "string", "string", "string", "string"};
    }
    if (node.cat == TypeNode::Cat::Named && node.resolved &&
        node.resolved->kind == TypeDef::Kind::Struct) {
        std::string sr = ref_name(*node.resolved, cur_ns);
        return FieldTs{
            ro,
            ro ? ("MaqueReadonly<" + sr + ">") : sr,
            sr + "Like",
            sr + "Data",
            sr + "Like",
        };
    }
    if (node.cat == TypeNode::Cat::ArrayFixed && node.elem) {
        if (node.elem->cat == TypeNode::Cat::Scalar) {
            return FieldTs{ro, "number[]", "readonly number[]", "number[]", "readonly number[]"};
        }
        if (node.elem->cat == TypeNode::Cat::Named && node.elem->resolved &&
            node.elem->resolved->kind == TypeDef::Kind::Struct) {
            std::string sr = ref_name(*node.elem->resolved, cur_ns);
            return FieldTs{ro, sr + "Data[]", "readonly " + sr + "Like[]", sr + "Data[]", "readonly " + sr + "Like[]"};
        }
    }
    if (node.cat == TypeNode::Cat::ArrayDyn && node.elem) {
        const auto& el = *node.elem;
        if ((el.cat == TypeNode::Cat::Scalar && el.name != "bool") ||
            el.cat == TypeNode::Cat::EntityRef || el.cat == TypeNode::Cat::AssetRef) {
            return FieldTs{ro, "number[]", "readonly number[]", "number[]", "readonly number[]"};
        }
        if (el.cat == TypeNode::Cat::String) {
            return FieldTs{ro, "string[]", "readonly string[]", "string[]", "readonly string[]"};
        }
        if (el.cat == TypeNode::Cat::Named && el.resolved && el.resolved->kind == TypeDef::Kind::Struct) {
            std::string sr = ref_name(*el.resolved, cur_ns);
            return FieldTs{ro, sr + "Data[]", "readonly " + sr + "Like[]", sr + "Data[]", "readonly " + sr + "Like[]"};
        }
        if (el.cat == TypeNode::Cat::Named && el.resolved && el.resolved->kind == TypeDef::Kind::Enum) {
            std::string er = ref_name(*el.resolved, cur_ns);
            return FieldTs{ro, er + "[]", "readonly (" + er + " | number)[]", er + "[]", "readonly (" + er + " | number)[]"};
        }
    }
    return std::nullopt;
}

std::string ts_api_arg_type(const ApiArgDef& a, const ApiDef& fn) {
    if (a.value.has_value()) return a.value->fq_name + "Like";
    if (a.type == "bool") return "boolean | number";
    if (is_api_scalar(a.type)) return "number";
    if (a.type == "bytes") return "Uint8Array | ArrayBuffer | string";
    if (a.type == "string") {
        bool is_comp_type =
            ((fn.name == "node_has_component" || fn.name == "node_remove_component" ||
              fn.name == "node_child_with_component") && a.name == "type") ||
            (fn.name.starts_with("node_") && a.name == "comp");
        if (is_comp_type) return "MaqueComponentTypeName | (string & {})";
        return "string";
    }
    return "unknown";
}

std::string ts_api_ret_type(const ApiDef& fn) {
    if (fn.ret_value.has_value()) return fn.ret_value->fq_name + "Data";
    if (fn.returns == "void") return "void";
    if (fn.returns == "bool") return "boolean";
    if (is_api_scalar(fn.returns)) return "number";
    if (fn.returns == "string") return "string";
    if (fn.returns == "bytes") return "Uint8Array";
    if (fn.returns == "component") return "MaqueComponent | null";
    return "unknown";
}

void emit_api_fn(StringBuilder& sb, const ApiDef& fn, std::string_view indent, bool declare_prefix) {
    if (fn.doc.has_value() && !fn.doc->empty()) {
        sb.append(indent); sb.append("/** "); sb.append(esc_doc(*fn.doc)); sb.line(" */");
    }
    std::string_view pfx = declare_prefix ? "declare " : "";

    if (fn.returns == "component") {
        int type_idx = -1;
        for (size_t i = 0; i < fn.args.size(); ++i) {
            if (fn.args[i].type == "string" && fn.args[i].name == "type") {
                type_idx = static_cast<int>(i);
                break;
            }
        }
        if (type_idx >= 0) {
            sb.append(indent); sb.append(pfx); sb.append("function "); sb.append(fn.name);
            sb.append("<K extends MaqueComponentTypeName>(");
            for (size_t i = 0; i < fn.args.size(); ++i) {
                if (i > 0) sb.append(", ");
                sb.append(safe_param(fn.args[i].name)); sb.append(": ");
                if (static_cast<int>(i) == type_idx) sb.push('K');
                else sb.append(ts_api_arg_type(fn.args[i], fn));
            }
            sb.line("): MaqueComponentMap[K] | null;");

            sb.append(indent); sb.append(pfx); sb.append("function "); sb.append(fn.name); sb.push('(');
            for (size_t i = 0; i < fn.args.size(); ++i) {
                if (i > 0) sb.append(", ");
                sb.append(safe_param(fn.args[i].name)); sb.append(": ");
                sb.append(ts_api_arg_type(fn.args[i], fn));
            }
            sb.line("): MaqueComponent | null;");
            return;
        }
    }

    if (fn.name == "msg_subscribe" && fn.args.size() == 4) {
        sb.append(indent); sb.append(pfx);
        sb.line("function msg_subscribe(bus: string, subject: string, event: string, callback: string | ((a: number, b: number, c: number) => void)): number;");
        return;
    }
    if (fn.name == "msg_publish" && fn.args.size() == 6) {
        sb.append(indent); sb.append(pfx);
        sb.line("function msg_publish(bus: string, subject: string, event: string, a?: number, b?: number, c?: number): number;");
        return;
    }

    std::string ret = ts_api_ret_type(fn);
    sb.append(indent); sb.append(pfx); sb.append("function "); sb.append(fn.name); sb.push('(');
    for (size_t i = 0; i < fn.args.size(); ++i) {
        if (i > 0) sb.append(", ");
        sb.append(safe_param(fn.args[i].name));
        sb.append(fn.args[i].optional ? "?: " : ": ");
        sb.append(ts_api_arg_type(fn.args[i], fn));
    }
    sb.append("): "); sb.append(ret); sb.line(";");

    bool has_val_arg = std::any_of(fn.args.begin(), fn.args.end(),
                                   [](const ApiArgDef& a) { return a.value.has_value(); });
    if (has_val_arg) {
        sb.append(indent); sb.append(pfx); sb.append("function "); sb.append(fn.name); sb.push('(');
        bool first = true;
        for (const auto& a : fn.args) {
            if (a.value.has_value()) {
                for (const auto& comp : a.value->flat) {
                    if (!first) sb.append(", ");
                    sb.append(safe_param(a.name + "_" + comp)); sb.append(": number");
                    first = false;
                }
            } else {
                if (!first) sb.append(", ");
                sb.append(safe_param(a.name)); sb.append(": "); sb.append(ts_api_arg_type(a, fn));
                first = false;
            }
        }
        sb.append("): "); sb.append(ret); sb.line(";");
    }
}

} // namespace

std::string gen_typescript_dts(const std::vector<NamespaceDef>& namespaces,
                               const std::vector<const TypeDef*>& types) {
    std::vector<const TypeDef*> structs;
    std::vector<const TypeDef*> math_ctors;
    std::unordered_set<std::string_view> math_ctor_set;
    for (const TypeDef* t : types) {
        if (t->kind == TypeDef::Kind::Struct) {
            structs.push_back(t);
            if (t->ns == "math" && is_flat_float_struct(*t)) {
                math_ctors.push_back(t);
                math_ctor_set.insert(t->fq_name);
            }
        }
    }

    StringBuilder sb(structs.size() * 1600 + 32768);
    sb.line("// Generated by parser.js -- DO NOT EDIT");
    sb.line("// Maque Engine TypeScript global ambient declarations (from schema/)");
    sb.line("//");
    sb.line("// 用法：在场景目录放 jsconfig.json（include 本文件），或在脚本顶部写：");
    sb.line("//   /// <reference path=\"../../modules/core/data/generated/maque.d.ts\" />");
    sb.line();
    sb.line("/** 所有原生组件与嵌套结构体代理句柄的公共基接口 */");
    sb.line("interface MaqueComponent {");
    sb.line("  /** 底层节点与组件是否仍然存活（销毁后为 false，读写安全空操作） */");
    sb.line("  readonly valid: boolean;");
    sb.line("  /** 所属实体节点 id */");
    sb.line("  readonly entity_id: number;");
    sb.line("  /** schema 全限定类型名（如 \"render.MeshRenderer\"） */");
    sb.line("  readonly type_name: string;");
    sb.line("  toJSON(): unknown;");
    sb.line("  toString(): string;");
    sb.line("  valueOf(): number;");
    sb.line("  [Symbol.toPrimitive](hint: \"number\"): number;");
    sb.line("  [Symbol.toPrimitive](hint: \"string\" | \"default\"): string;");
    sb.line("}");
    sb.line();
    sb.line("/** 只读嵌套结构体代理：阻止在编译期修改 readonly 嵌套子字段 */");
    sb.line("type MaqueReadonly<T> = {");
    sb.line("  readonly [K in keyof T]: T[K] extends MaqueComponent ? MaqueReadonly<T[K]> : T[K];");
    sb.line("};");
    sb.line();

    // Aggregate types + non-global APIs by namespace in ASCII order (matches JS `[...nsNames].sort()`).
    std::set<std::string> ns_names;
    std::map<std::string, std::vector<const TypeDef*>> types_by_ns;
    std::map<std::string, std::vector<const ApiDef*>> apis_by_ns;

    for (const TypeDef* t : types) {
        if (t->kind == TypeDef::Kind::Struct || t->kind == TypeDef::Kind::Enum) {
            ns_names.insert(t->ns);
            types_by_ns[t->ns].push_back(t);
        }
    }
    for (const auto& ns : namespaces) {
        if (!ns.global && !ns.apis.empty()) {
            ns_names.insert(ns.name);
            auto& dst = apis_by_ns[ns.name];
            for (const auto& fn : ns.apis) dst.push_back(&fn);
        }
    }

    for (const auto& ns_name : ns_names) {
        const auto& ns_types = types_by_ns[ns_name];
        const auto& ns_apis = apis_by_ns[ns_name];

        sb.append("declare namespace "); sb.append(ns_name); sb.line(" {");

        for (const TypeDef* t : ns_types) {
            if (t->kind != TypeDef::Kind::Enum) continue;
            sb.append("  enum "); sb.append(t->name); sb.line(" {");
            for (const auto& v : t->values) {
                sb.append("    "); sb.append(v.name); sb.append(" = ");
                sb.append_i64(v.value); sb.line(",");
            }
            sb.line("  }");
            sb.line();
        }

        for (const TypeDef* st : ns_types) {
            if (st->kind != TypeDef::Kind::Struct) continue;
            bool flat = is_flat_float_struct(*st);
            bool has_ctor = math_ctor_set.contains(st->fq_name);

            struct MappedField {
                const FieldDef* f;
                FieldTs ts;
            };
            std::vector<MappedField> mapped;
            mapped.reserve(st->fields.size());
            for (const auto& f : st->fields) {
                if (auto ts = field_ts(f, ns_name)) mapped.push_back({&f, std::move(*ts)});
            }

            // <Name>Data
            sb.append("  interface "); sb.append(st->name); sb.line("Data {");
            for (const auto& mf : mapped) {
                sb.append("    "); sb.append(mf.f->name); sb.append(": ");
                sb.append(mf.ts.data); sb.line(";");
            }
            sb.line("  }");

            // <Name>Value
            if (has_ctor) {
                sb.append("  interface "); sb.append(st->name); sb.append("Value extends ");
                sb.append(st->name); sb.line("Data {");
                sb.append("    toJSON(): "); sb.append(st->name); sb.line("Data;");
                sb.line("    toString(): string;");
                sb.line("  }");
            }

            // <Name>Like
            if (flat) {
                std::string tuple = "readonly [";
                for (size_t i = 0; i < st->fields.size(); ++i) {
                    if (i > 0) tuple.append(", ");
                    tuple.append("number");
                }
                tuple.push_back(']');

                std::vector<std::string> parts;
                parts.push_back(st->name);
                if (has_ctor) parts.push_back(st->name + "Value");
                parts.push_back("Partial<" + st->name + "Data>");

                std::string names;
                for (size_t i = 0; i < st->fields.size(); ++i) {
                    if (i > 0) names.push_back(',');
                    names.append(st->fields[i].name);
                }
                if (names == "x,y" || names == "x,y,z" || names == "x,y,z,w") {
                    static constexpr std::string_view kRgba[4] = {"r", "g", "b", "a"};
                    std::string rgba = "{ ";
                    for (size_t i = 0; i < st->fields.size(); ++i) {
                        if (i > 0) rgba.append("; ");
                        rgba.append(kRgba[i]); rgba.append("?: number");
                    }
                    rgba.append(" }");
                    parts.push_back(std::move(rgba));
                } else if (names == "r,g,b,a") {
                    parts.push_back("{ x?: number; y?: number; z?: number; w?: number }");
                }
                parts.push_back(std::move(tuple));

                sb.append("  type "); sb.append(st->name); sb.append("Like = ");
                for (size_t i = 0; i < parts.size(); ++i) {
                    if (i > 0) sb.append(" | ");
                    sb.append(parts[i]);
                }
                sb.line(";");
            } else {
                std::vector<const MappedField*> writable;
                for (const auto& mf : mapped) {
                    if (!mf.ts.readonly) writable.push_back(&mf);
                }
                if (writable.empty()) {
                    sb.append("  type "); sb.append(st->name); sb.append("Like = ");
                    sb.append(st->name); sb.line(";");
                } else {
                    sb.append("  type "); sb.append(st->name); sb.append("Like = ");
                    sb.append(st->name); sb.line(" | {");
                    for (const auto* mf : writable) {
                        sb.append("    "); sb.append(mf->f->name); sb.append("?: ");
                        sb.append(mf->ts.like); sb.line(";");
                    }
                    sb.line("  };");
                }
            }

            // Live component/sub-struct proxy interface
            sb.append("  interface "); sb.append(st->name); sb.line(" extends MaqueComponent {");
            for (const auto& mf : mapped) {
                if (auto doc = field_jsdoc(*mf.f, "    ")) sb.line(*doc);
                if (mf.ts.readonly) {
                    sb.append("    readonly "); sb.append(mf.f->name); sb.append(": ");
                    sb.append(mf.ts.get); sb.line(";");
                } else if (mf.ts.get == mf.ts.set) {
                    sb.append("    "); sb.append(mf.f->name); sb.append(": ");
                    sb.append(mf.ts.get); sb.line(";");
                } else {
                    sb.append("    get "); sb.append(mf.f->name); sb.append("(): ");
                    sb.append(mf.ts.get); sb.line(";");
                    sb.append("    set "); sb.append(mf.f->name); sb.append("(value: ");
                    sb.append(mf.ts.set); sb.line(");");
                }
            }
            sb.append("    toJSON(): "); sb.append(st->name); sb.line("Data;");
            sb.line("  }");
            sb.line();
        }

        if (ns_name == "math") {
            for (const TypeDef* ct : math_ctors) {
                sb.append("  function "); sb.append(to_lower_ascii(ct->name)); sb.push('(');
                for (size_t i = 0; i < ct->fields.size(); ++i) {
                    if (i > 0) sb.append(", ");
                    sb.append(safe_param(ct->fields[i].name)); sb.append("?: number");
                }
                sb.append("): "); sb.append(ct->name); sb.line("Value;");
            }
            if (!math_ctors.empty() && !ns_apis.empty()) sb.line();
        }

        for (const ApiDef* fn : ns_apis) emit_api_fn(sb, *fn, "  ", false);
        sb.line("}");
        sb.line();
    }

    sb.line("/** 组件全限定名到原生组件接口的映射（由 schema/ class_list 自动生成） */");
    sb.line("interface MaqueComponentMap {");
    for (const TypeDef* st : structs) {
        sb.append("  \""); sb.append(st->fq_name); sb.append("\": ");
        sb.append(st->fq_name); sb.line(";");
    }
    sb.line("}");
    sb.line();
    sb.line("type MaqueComponentTypeName = keyof MaqueComponentMap;");
    sb.line();

    sb.line("// ---- 全局值类型构造器（由 math.yaml 自动生成，缺省参数取 schema 默认值） ----");
    for (const TypeDef* ct : math_ctors) {
        std::string defs;
        for (size_t i = 0; i < ct->fields.size(); ++i) {
            if (i > 0) defs.append(", ");
            defs.append(ct->fields[i].name);
            defs.push_back('=');
            defs.append(ct->fields[i].default_value.has_value()
                            ? ct->fields[i].default_value->to_string_js()
                            : "0");
        }
        sb.append("/** 构造 math."); sb.append(ct->name); sb.append(" 值对象（默认：");
        sb.append(esc_doc(defs)); sb.line("） */");
        sb.append("declare function "); sb.append(to_lower_ascii(ct->name)); sb.push('(');
        for (size_t i = 0; i < ct->fields.size(); ++i) {
            if (i > 0) sb.append(", ");
            sb.append(safe_param(ct->fields[i].name)); sb.append("?: number");
        }
        sb.append("): math."); sb.append(ct->name); sb.line("Value;");
    }
    sb.line();

    sb.line("// ---- 全局宿主 API（schema/runtime/host.yaml） ----");
    for (const auto& ns : namespaces) {
        if (!ns.global || ns.apis.empty()) continue;
        for (const auto& fn : ns.apis) emit_api_fn(sb, fn, "", true);
    }
    sb.line();

    sb.line("/** 脚本生命周期与输入事件回调（schema/script.yaml callbacks） */");
    sb.line("interface MaqueScriptCallbacks {");
    for (const auto& ns : namespaces) {
        for (const auto& cb : ns.callbacks) {
            if (cb.on.has_value() && !cb.on->empty()) {
                sb.append("  /** 响应输入事件: "); sb.append(esc_doc(*cb.on)); sb.line(" */");
            }
            sb.append("  "); sb.append(cb.name); sb.append("?(");
            for (size_t i = 0; i < cb.args.size(); ++i) {
                if (i > 0) sb.append(", ");
                sb.append(safe_param(cb.args[i].name)); sb.append(": ");
                sb.append(cb.args[i].type == "string" ? "string" : "number");
            }
            sb.line("): void;");
        }
    }
    sb.line("}");
    sb.line();
    sb.line("/** ESM 包脚本挂载实例（docs/34：this 上下文） */");
    sb.line("interface MaqueScriptInstance extends MaqueScriptCallbacks {");
    sb.line("  readonly node: number;");
    sb.line("  readonly scene: number;");
    sb.line("  readonly package: string;");
    sb.line("  readonly params: Record<string, unknown>;");
    sb.line("  readonly props: Record<string, unknown>;");
    sb.line("}");

    return sb.take();
}

} // namespace maque::codegen
