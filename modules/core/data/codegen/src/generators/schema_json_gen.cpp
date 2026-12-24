#include "maque/codegen/generators/schema_json_gen.hpp"

#include "maque/codegen/common.hpp"
#include "maque/codegen/writer.hpp"

#include <algorithm>
#include <optional>
#include <unordered_map>

namespace maque::codegen {

namespace {

std::vector<std::optional<uint32_t>> compute_json_offsets(const TypeDef& t) {
    std::vector<std::optional<uint32_t>> offsets(t.fields.size(), std::nullopt);
    if (!type_pod(t)) return offsets;
    uint32_t offset = 0;
    for (size_t i = 0; i < t.fields.size(); ++i) {
        auto s = node_size(t.fields[i].type_node);
        uint32_t a = node_align(t.fields[i].type_node);
        if (!s.has_value() || a == 0) return offsets;
        offset = align_up(offset, a);
        offsets[i] = offset;
        offset += *s;
    }
    return offsets;
}

void write_opt_str(JsonWriter& jw, std::string_view key, const std::optional<std::string>& s) {
    if (s.has_value()) jw.kv_str(key, *s);
    else jw.kv_null(key);
}

} // namespace

std::string gen_schema_json(const std::vector<NamespaceDef>& namespaces,
                            const std::vector<const TypeDef*>& types,
                            const SchemaTree* tree) {
    size_t api_count = 0;
    size_t control_count = 0;
    size_t callback_count = 0;
    size_t module_count = 0;
    for (const auto& ns : namespaces) {
        api_count += ns.apis.size();
        control_count += ns.controls.size();
        callback_count += ns.callbacks.size();
        if (ns.module_abi.has_value()) ++module_count;
    }

    StringBuilder sb(types.size() * 3600 + api_count * 400 + 8192);
    JsonWriter jw(sb);

    jw.begin_object();
    jw.kv_u32("schema_version", 1);
    jw.kv_str("generated_by", "parser.js");
    jw.kv_u64("type_count", types.size());
    jw.kv_u64("api_count", api_count);
    jw.kv_u64("control_count", control_count);
    jw.kv_u64("callback_count", callback_count);
    jw.kv_u64("module_count", module_count);

    // types[]
    jw.key("types");
    jw.begin_array();
    for (const TypeDef* t : types) {
        auto offsets = compute_json_offsets(*t);
        const bool pod = type_pod(*t);
        const bool dyn = type_has_dynamic(*t);
        std::optional<uint32_t> sz = t->size.has_value() ? t->size : type_size(*t);
        std::optional<uint32_t> al = t->align.has_value()
            ? t->align
            : (pod ? std::optional<uint32_t>(type_align(*t)) : std::nullopt);

        jw.begin_object();
        jw.kv_str("name", t->fq_name);
        jw.kv_str("namespace", t->ns);
        std::string_view kind_s = t->kind == TypeDef::Kind::Enum ? "enum"
                                : t->kind == TypeDef::Kind::Alias ? "alias" : "struct";
        jw.kv_str("kind", kind_s);
        jw.kv_u32("type_id", t->type_id);
        if (sz.has_value()) jw.kv_u32("size", *sz); else jw.kv_null("size");
        if (al.has_value()) jw.kv_u32("align", *al); else jw.kv_null("align");
        jw.kv_bool("pod", pod);
        jw.kv_bool("has_dynamic", dyn);
        if (!t->source.empty()) jw.kv_str("source", t->source);
        if (!t->roles.empty()) {
            jw.key("roles");
            jw.begin_array();
            for (const auto& r : t->roles) jw.val_str(r);
            jw.end_array();
        }
        if (t->kind == TypeDef::Kind::Enum) {
            jw.kv_str("underlying", t->underlying);
            jw.key("values");
            jw.begin_array();
            for (const auto& v : t->values) {
                jw.begin_object();
                jw.kv_str("name", v.name);
                jw.kv_i64("value", v.value);
                jw.end_object();
            }
            jw.end_array();
            jw.key("fields");
            jw.begin_array();
            jw.end_array();
        } else if (t->kind == TypeDef::Kind::Alias) {
            jw.kv_str("alias_of", t->alias_text);
            jw.key("fields");
            jw.begin_array();
            jw.end_array();
        } else {
            jw.key("fields");
            jw.begin_array();
            for (size_t fi = 0; fi < t->fields.size(); ++fi) {
                const auto& f = t->fields[fi];
                jw.begin_object();
                jw.kv_str("name", f.name);
                jw.kv_str("type", f.type_text);
                jw.kv_str("kind", to_lower_ascii(field_kind_str(f.type_node)));
                jw.kv_u32("type_id", field_type_id(f.type_node));
                jw.kv_u32("count", field_count(f.type_node));
                if (offsets[fi].has_value()) jw.kv_u32("offset", *offsets[fi]);
                else jw.kv_null("offset");

                jw.key("attrs");
                jw.begin_object();
                if (!f.attrs.empty()) {
                    std::vector<size_t> order(f.attrs.size());
                    for (size_t k = 0; k < f.attrs.size(); ++k) order[k] = k;
                    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
                        return f.attrs[a].first < f.attrs[b].first;
                    });
                    for (size_t k : order) {
                        jw.key(f.attrs[k].first);
                        jw.val_yaml(f.attrs[k].second);
                    }
                }
                jw.end_object();
                jw.end_object();
            }
            jw.end_array();
        }
        jw.end_object();
    }
    jw.end_array();

    // apis[]
    jw.key("apis");
    jw.begin_array();
    for (const auto& ns : namespaces) {
        for (const auto& a : ns.apis) {
            jw.begin_object();
            jw.kv_str("name", ns.name + "." + a.name);
            jw.kv_str("namespace", ns.name);
            jw.kv_str("fn", a.name);
            jw.kv_bool("global", ns.global);
            jw.key("args");
            jw.begin_array();
            for (const auto& arg : a.args) {
                jw.begin_object();
                jw.kv_str("name", arg.name);
                jw.kv_str("type", arg.type);
                if (arg.value.has_value()) {
                    jw.key("value");
                    jw.begin_object();
                    jw.kv_str("fqName", arg.value->fq_name);
                    jw.kv_str("cpp", arg.value->cpp);
                    jw.key("flat");
                    jw.begin_array();
                    for (const auto& fl : arg.value->flat) jw.val_str(fl);
                    jw.end_array();
                    jw.kv_u32("count", arg.value->count);
                    jw.kv_str("names", arg.value->names);
                    jw.end_object();
                }
                jw.end_object();
            }
            jw.end_array();
            jw.kv_str("returns", a.returns);
            jw.kv_bool("ctx", a.ctx);
            if (a.doc.has_value() && !a.doc->empty()) jw.kv_str("doc", *a.doc);
            else jw.kv_null("doc");
            if (a.manual.has_value() && !a.manual->empty()) jw.kv_str("manual", *a.manual);
            else jw.kv_null("manual");
            jw.end_object();
        }
    }
    jw.end_array();

    // controls[]
    jw.key("controls");
    jw.begin_array();
    for (const auto& ns : namespaces) {
        for (const auto& c : ns.controls) {
            jw.begin_object();
            jw.kv_str("method", c.method);
            jw.kv_str("namespace", ns.name);
            jw.key("args");
            jw.begin_array();
            for (const auto& arg : c.args) {
                jw.begin_object();
                jw.kv_str("name", arg.name);
                jw.kv_str("type", arg.type);
                jw.end_object();
            }
            jw.end_array();
            jw.end_object();
        }
    }
    jw.end_array();

    // callbacks[]
    jw.key("callbacks");
    jw.begin_array();
    for (const auto& ns : namespaces) {
        for (const auto& cb : ns.callbacks) {
            jw.begin_object();
            jw.kv_str("name", cb.name);
            jw.key("args");
            jw.begin_array();
            for (const auto& arg : cb.args) {
                jw.begin_object();
                jw.kv_str("name", arg.name);
                jw.kv_str("type", arg.type);
                jw.end_object();
            }
            jw.end_array();
            write_opt_str(jw, "on", cb.on);
            jw.end_object();
        }
    }
    jw.end_array();

    // modules[]
    jw.key("modules");
    jw.begin_array();
    for (const auto& ns : namespaces) {
        if (!ns.module_abi.has_value()) continue;
        const auto& ma = *ns.module_abi;
        jw.begin_object();
        jw.kv_str("module", ma.module);
        jw.kv_str("abi_name", ma.abi_name);
        jw.kv_i64("version", ma.version);
        jw.kv_str("language", ma.language);
        jw.kv_str("header", "abi/" + ma.module + ".h");
        jw.key("fns");
        jw.begin_array();
        for (const auto& f : ma.fns) {
            jw.begin_object();
            jw.kv_str("name", f.name);
            jw.kv_str("returns", f.returns);
            jw.key("args");
            jw.begin_array();
            for (const auto& arg : f.args) {
                jw.begin_object();
                jw.kv_str("name", arg.name);
                jw.kv_str("type", arg.type);
                write_opt_str(jw, "doc", arg.doc);
                jw.end_object();
            }
            jw.end_array();
            jw.end_object();
        }
        jw.end_array();
        jw.key("structs");
        jw.begin_array();
        for (const auto& st : ma.structs) {
            jw.begin_object();
            jw.kv_str("name", st.name);
            jw.key("fields");
            jw.begin_array();
            for (const auto& f : st.fields) {
                jw.begin_object();
                jw.kv_str("name", f.name);
                jw.kv_str("type", f.type);
                write_opt_str(jw, "doc", f.doc);
                jw.end_object();
            }
            jw.end_array();
            jw.end_object();
        }
        jw.end_array();
        jw.key("enums");
        jw.begin_array();
        for (const auto& e : ma.enums) {
            jw.begin_object();
            write_opt_str(jw, "name", e.name);
            jw.key("values");
            jw.begin_array();
            for (const auto& v : e.values) {
                jw.begin_object();
                jw.kv_str("name", v.name);
                jw.kv_i64("value", v.value);
                write_opt_str(jw, "doc", v.doc);
                jw.end_object();
            }
            jw.end_array();
            jw.end_object();
        }
        jw.end_array();
        jw.end_object();
    }
    jw.end_array();

    if (tree != nullptr) {
        std::unordered_map<std::string_view, std::vector<std::string_view>> ns_of_file;
        for (const auto& ns : namespaces) ns_of_file[ns.source].push_back(ns.name);

        jw.key("files");
        jw.begin_array();
        for (const auto& f : tree->files) {
            jw.begin_object();
            jw.kv_str("path", f.rel);
            jw.key("namespaces");
            jw.begin_array();
            if (auto it = ns_of_file.find(f.rel); it != ns_of_file.end()) {
                for (auto name : it->second) jw.val_str(name);
            }
            jw.end_array();
            jw.key("imports");
            jw.begin_array();
            for (const auto& imp : f.import_rels) jw.val_str(imp);
            jw.end_array();
            jw.end_object();
        }
        jw.end_array();
    }

    jw.end_object();
    jw.finish_line();
    return sb.take();
}

} // namespace maque::codegen
