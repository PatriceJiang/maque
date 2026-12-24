#include "maque/codegen/generators/scn_schema_gen.hpp"

#include "maque/codegen/common.hpp"
#include "maque/codegen/writer.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <map>
#include <unordered_set>

namespace maque::codegen {

namespace {

struct ScalarJsonBounds {
    std::string_view type;
    std::optional<int64_t> min_val;
    std::optional<int64_t> max_val;
};

ScalarJsonBounds scalar_json_bounds(std::string_view name) noexcept {
    if (name == "char" || name == "int8_t") return {"integer", -128, 127};
    if (name == "uint8_t")  return {"integer", 0, 255};
    if (name == "int16_t")  return {"integer", -32768, 32767};
    if (name == "uint16_t") return {"integer", 0, 65535};
    if (name == "int32_t")  return {"integer", -2147483648LL, 2147483647LL};
    if (name == "uint32_t") return {"integer", 0, 4294967295LL};
    if (name == "int64_t")  return {"integer", std::nullopt, std::nullopt};
    if (name == "uint64_t") return {"integer", 0, std::nullopt};
    if (name == "float" || name == "double") return {"number", std::nullopt, std::nullopt};
    if (name == "bool")     return {"boolean", std::nullopt, std::nullopt};
    return {"number", std::nullopt, std::nullopt};
}

constexpr double kMaxSafeInt = 9007199254740991.0;

std::optional<YamlValue> parse_json_number_literal(const YamlValue& raw, bool is_int,
                                                   const ScalarJsonBounds& bounds) {
    auto check_double = [&](double d) -> std::optional<YamlValue> {
        if (!std::isfinite(d)) return std::nullopt;
        if (is_int && (std::trunc(d) != d || std::abs(d) > kMaxSafeInt)) return std::nullopt;
        if (bounds.min_val.has_value() && d < static_cast<double>(*bounds.min_val)) return std::nullopt;
        if (bounds.max_val.has_value() && d > static_cast<double>(*bounds.max_val)) return std::nullopt;
        if (d == 0.0) d = 0.0; // normalize -0 to 0
        if (std::trunc(d) == d && std::abs(d) <= kMaxSafeInt) {
            return YamlValue::make_int(static_cast<int64_t>(d));
        }
        return YamlValue::make_float(d);
    };

    if (raw.is_int()) {
        int64_t iv = raw.as_int();
        if (is_int && std::abs(static_cast<double>(iv)) > kMaxSafeInt) return std::nullopt;
        if (bounds.min_val.has_value() && iv < *bounds.min_val) return std::nullopt;
        if (bounds.max_val.has_value() && iv > *bounds.max_val) return std::nullopt;
        return YamlValue::make_int(iv);
    }
    if (raw.is_float()) {
        return check_double(raw.as_float());
    }
    if (!raw.is_string()) return std::nullopt;

    std::string_view s = trim_ascii(raw.as_string());
    while (!s.empty()) {
        char c = s.back();
        if (c == 'f' || c == 'F' || c == 'l' || c == 'L' || c == 'u' || c == 'U') s.remove_suffix(1);
        else break;
    }
    if (s.empty()) return std::nullopt;

    // Validate strict regex: ^[+-]?(?:\d+\.?\d*|\.\d+)(?:[eE][+-]?\d+)?$
    size_t i = 0;
    if (s[i] == '+' || s[i] == '-') ++i;
    bool has_int = false, has_frac = false;
    while (i < s.size() && s[i] >= '0' && s[i] <= '9') { has_int = true; ++i; }
    if (i < s.size() && s[i] == '.') {
        ++i;
        while (i < s.size() && s[i] >= '0' && s[i] <= '9') { has_frac = true; ++i; }
    }
    if (!has_int && !has_frac) return std::nullopt;
    if (i < s.size() && (s[i] == 'e' || s[i] == 'E')) {
        ++i;
        if (i < s.size() && (s[i] == '+' || s[i] == '-')) ++i;
        size_t ed = i;
        while (i < s.size() && s[i] >= '0' && s[i] <= '9') ++i;
        if (i == ed) return std::nullopt;
    }
    if (i != s.size()) return std::nullopt;

    std::string tmp(s);
    char* end = nullptr;
    double d = std::strtod(tmp.c_str(), &end);
    if (!end || end != tmp.c_str() + tmp.size()) return std::nullopt;
    return check_double(d);
}

std::optional<YamlValue> parse_json_default(const YamlValue& raw, const TypeNode& node) {
    if (raw.is_null()) return std::nullopt;
    switch (node.cat) {
        case TypeNode::Cat::Scalar: {
            if (node.name == "bool") {
                if (raw.is_bool()) return raw;
                if (raw.is_string()) {
                    if (raw.as_string() == "true") return YamlValue::make_bool(true);
                    if (raw.as_string() == "false") return YamlValue::make_bool(false);
                }
                return std::nullopt;
            }
            auto b = scalar_json_bounds(node.name);
            return parse_json_number_literal(raw, b.type == "integer", b);
        }
        case TypeNode::Cat::String:
            return raw.is_string() ? std::optional<YamlValue>(raw) : std::nullopt;
        case TypeNode::Cat::ArrayFixed: {
            if (node.elem && node.elem->cat == TypeNode::Cat::Scalar &&
                node.elem->name == "char" && raw.is_string()) {
                std::string_view tr = trim_ascii(raw.as_string());
                if (tr.size() >= 2 && tr.front() == '"' && tr.back() == '"') {
                    return YamlValue::make_string(std::string(tr.substr(1, tr.size() - 2)));
                }
                return raw;
            }
            return std::nullopt;
        }
        case TypeNode::Cat::Named: {
            const TypeDef* target = node.resolved;
            if (!target) return std::nullopt;
            if (target->kind == TypeDef::Kind::Alias) {
                return target->alias_node ? parse_json_default(raw, *target->alias_node) : std::nullopt;
            }
            if (target->kind == TypeDef::Kind::Enum) {
                if (raw.is_int()) {
                    int64_t iv = raw.as_int();
                    for (const auto& v : target->values) {
                        if (v.value == iv) return YamlValue::make_int(iv);
                    }
                    return std::nullopt;
                }
                if (raw.is_float()) {
                    double d = raw.as_float();
                    if (std::trunc(d) == d && std::abs(d) <= kMaxSafeInt) {
                        int64_t iv = static_cast<int64_t>(d);
                        for (const auto& v : target->values) {
                            if (v.value == iv) return YamlValue::make_int(iv);
                        }
                    }
                    return std::nullopt;
                }
                if (raw.is_string()) {
                    std::string_view tr = trim_ascii(raw.as_string());
                    size_t sep = tr.rfind("::");
                    std::string_view short_name = (sep != std::string_view::npos) ? tr.substr(sep + 2) : tr;
                    for (const auto& v : target->values) {
                        if (v.name == short_name) return YamlValue::make_string(std::string(short_name));
                    }
                }
                return std::nullopt;
            }
            if (target->kind == TypeDef::Kind::Struct && raw.is_string()) {
                std::string_view tr = trim_ascii(raw.as_string());
                if (tr.size() < 2 || tr.front() != '{' || tr.back() != '}') return std::nullopt;
                std::string_view inner = trim_ascii(tr.substr(1, tr.size() - 2));
                if (inner.empty() || inner.find('{') != std::string_view::npos ||
                    inner.find('}') != std::string_view::npos) {
                    return std::nullopt;
                }
                std::vector<std::string_view> parts;
                size_t start = 0;
                while (start <= inner.size()) {
                    size_t comma = inner.find(',', start);
                    std::string_view seg = (comma == std::string_view::npos)
                        ? inner.substr(start) : inner.substr(start, comma - start);
                    parts.push_back(trim_ascii(seg));
                    if (comma == std::string_view::npos) break;
                    start = comma + 1;
                }
                std::vector<const FieldDef*> serializable;
                for (const auto& sf : target->fields) {
                    if (!sf.attr_bool("transient")) serializable.push_back(&sf);
                }
                if (parts.size() != serializable.size()) return std::nullopt;
                YamlValue::Map obj;
                obj.reserve(serializable.size());
                for (size_t i = 0; i < serializable.size(); ++i) {
                    auto parsed = parse_json_default(YamlValue::make_string(std::string(parts[i])),
                                                     serializable[i]->type_node);
                    if (!parsed.has_value()) return std::nullopt;
                    obj.emplace_back(serializable[i]->name, std::move(*parsed));
                }
                return YamlValue::make_map(std::move(obj));
            }
            return std::nullopt;
        }
        default:
            return std::nullopt;
    }
}

std::optional<std::string> format_field_description(const FieldDef& f) {
    std::vector<std::string> parts;
    if (f.doc.has_value() && !f.doc->empty()) {
        parts.push_back(*f.doc);
    } else if (const auto* tt = f.find_attr("tooltip"); tt && tt->to_bool_js()) {
        parts.push_back(tt->to_string_js());
    }

    std::vector<std::string> meta;
    if (const auto* u = f.find_attr("unit"); u && u->to_bool_js()) {
        meta.push_back("unit: " + u->to_string_js());
    }
    if (const auto* rng = f.find_attr("range"); rng && rng->is_seq() && rng->as_seq().size() == 2) {
        meta.push_back("range: [" + rng->as_seq()[0].to_string_js() + ", " +
                       rng->as_seq()[1].to_string_js() + "]");
    }
    if (const auto* ref = f.find_attr("ref"); ref && ref->to_bool_js()) {
        meta.push_back("ref: " + ref->to_string_js());
    }
    if (f.attr_bool("readonly")) meta.push_back("readonly");
    if (f.attr_bool("deprecated")) meta.push_back("deprecated");
    if (f.type_node.cat == TypeNode::Cat::ArrayFixed && f.type_node.elem &&
        f.type_node.elem->cat == TypeNode::Cat::Scalar && f.type_node.elem->name == "char") {
        meta.push_back("max " + std::to_string(f.type_node.count) + " bytes");
    }
    if (!meta.empty()) {
        std::string m = "(";
        for (size_t i = 0; i < meta.size(); ++i) {
            if (i > 0) m.append(", ");
            m.append(meta[i]);
        }
        m.push_back(')');
        parts.push_back(std::move(m));
    }
    if (parts.empty()) return std::nullopt;
    if (parts.size() == 1) return parts[0];
    return parts[0] + " " + parts[1];
}

// Emit type-node JSON Schema properties into an already-opened JSON object (no outer { }).
void write_type_node_schema_body(JsonWriter& jw, const TypeNode& node);

void write_type_node_schema(JsonWriter& jw, const TypeNode& node) {
    jw.begin_object();
    write_type_node_schema_body(jw, node);
    jw.end_object();
}

void write_type_node_schema_body(JsonWriter& jw, const TypeNode& node) {
    switch (node.cat) {
        case TypeNode::Cat::Scalar: {
            auto b = scalar_json_bounds(node.name);
            jw.kv_str("type", b.type);
            if (b.min_val.has_value()) jw.kv_i64("minimum", *b.min_val);
            if (b.max_val.has_value()) jw.kv_i64("maximum", *b.max_val);
            break;
        }
        case TypeNode::Cat::String:
            jw.kv_str("type", "string");
            break;
        case TypeNode::Cat::EntityRef:
        case TypeNode::Cat::AssetRef:
            jw.key("oneOf");
            jw.begin_array();
            jw.begin_object();
            jw.kv_str("type", "string");
            jw.kv_str("pattern", "^(0[xX])?[0-9a-fA-F]+$");
            jw.end_object();
            jw.begin_object();
            jw.kv_str("type", "integer");
            jw.kv_i64("minimum", 0);
            jw.end_object();
            jw.end_array();
            break;
        case TypeNode::Cat::Named:
            if (node.resolved) {
                jw.kv_str("$ref", "#/definitions/type." + node.resolved->fq_name);
            }
            break;
        case TypeNode::Cat::ArrayFixed:
            if (node.elem && node.elem->cat == TypeNode::Cat::Scalar && node.elem->name == "char") {
                jw.key("oneOf");
                jw.begin_array();
                jw.begin_object();
                jw.kv_str("type", "string");
                jw.end_object();
                jw.begin_object();
                jw.kv_str("type", "array");
                jw.key("items");
                jw.begin_object();
                jw.kv_str("type", "integer");
                jw.kv_i64("minimum", -128);
                jw.kv_i64("maximum", 127);
                jw.end_object();
                jw.kv_u32("maxItems", node.count);
                jw.end_object();
                jw.end_array();
            } else {
                jw.kv_str("type", "array");
                jw.key("items");
                write_type_node_schema(jw, *node.elem);
                jw.kv_u32("maxItems", node.count);
            }
            break;
        case TypeNode::Cat::ArrayDyn:
            jw.kv_str("type", "array");
            jw.key("items");
            write_type_node_schema(jw, *node.elem);
            break;
        case TypeNode::Cat::Map:
            jw.kv_str("type", "object");
            jw.key("additionalProperties");
            write_type_node_schema(jw, *node.value);
            break;
        case TypeNode::Cat::Optional:
            jw.key("oneOf");
            jw.begin_array();
            write_type_node_schema(jw, *node.inner);
            jw.begin_object();
            jw.kv_str("type", "null");
            jw.end_object();
            jw.end_array();
            break;
    }
}

void write_field_json_schema(JsonWriter& jw, const FieldDef& f) {
    auto desc = format_field_description(f);
    std::optional<YamlValue> def_val = f.default_value.has_value()
        ? parse_json_default(*f.default_value, f.type_node)
        : std::nullopt;
    bool is_ro = f.attr_bool("readonly");
    bool is_dep = f.attr_bool("deprecated");
    bool has_annotations = desc.has_value() || def_val.has_value() || is_ro || is_dep;
    bool is_ref = (f.type_node.cat == TypeNode::Cat::Named && f.type_node.resolved != nullptr);

    jw.begin_object();
    if (is_ref && has_annotations) {
        // Draft-07: wrap $ref in allOf when sibling annotations exist.
        jw.key("allOf");
        jw.begin_array();
        write_type_node_schema(jw, f.type_node);
        jw.end_array();
    } else {
        write_type_node_schema_body(jw, f.type_node);
    }
    if (desc.has_value()) jw.kv_str("description", *desc);
    if (def_val.has_value()) {
        jw.key("default");
        jw.val_yaml(*def_val);
    }
    if (is_ro) jw.kv_bool("readOnly", true);
    if (is_dep) jw.kv_bool("deprecated", true);
    jw.end_object();
}

void write_struct_fields_props(JsonWriter& jw, const TypeDef& t, std::string_view skip_name = {}) {
    for (const auto& f : t.fields) {
        if (f.attr_bool("transient")) continue;
        if (!skip_name.empty() && f.name == skip_name) continue;
        jw.key(f.name);
        write_field_json_schema(jw, f);
    }
}

void write_enum_json_schema(JsonWriter& jw, const TypeDef& t) {
    jw.begin_object();
    if (t.values.empty()) {
        jw.kv_str("type", "integer");
        jw.kv_str("description", t.fq_name);
        jw.end_object();
        return;
    }

    std::vector<int64_t> int_vals;
    std::vector<std::string> short_names;
    std::vector<std::string> qual_names;
    std::unordered_set<int64_t> seen_int;
    std::unordered_set<std::string> seen_short;
    std::unordered_set<std::string> seen_qual;
    std::string desc = t.fq_name + ": ";

    for (size_t i = 0; i < t.values.size(); ++i) {
        const auto& v = t.values[i];
        if (i > 0) desc.append(", ");
        desc.append(std::to_string(v.value));
        desc.push_back('=');
        desc.append(v.name);
        if (seen_int.insert(v.value).second) int_vals.push_back(v.value);
        if (seen_short.insert(v.name).second) short_names.push_back(v.name);
        std::string q1 = t.name + "::" + v.name;
        std::string q2 = t.ns + "::" + t.name + "::" + v.name;
        if (seen_qual.insert(q1).second) qual_names.push_back(std::move(q1));
        if (seen_qual.insert(q2).second) qual_names.push_back(std::move(q2));
    }

    jw.kv_str("description", desc);
    jw.key("oneOf");
    jw.begin_array();

    jw.begin_object();
    jw.kv_str("type", "integer");
    jw.key("enum");
    jw.begin_array();
    for (int64_t iv : int_vals) jw.val_i64(iv);
    jw.end_array();
    jw.end_object();

    jw.begin_object();
    jw.kv_str("type", "string");
    jw.key("enum");
    jw.begin_array();
    for (const auto& s : short_names) jw.val_str(s);
    jw.end_array();
    jw.end_object();

    jw.begin_object();
    jw.kv_str("type", "string");
    jw.key("enum");
    jw.begin_array();
    for (const auto& s : qual_names) jw.val_str(s);
    jw.end_array();
    jw.end_object();

    jw.end_array();
    jw.end_object();
}

bool has_own_type_field(const TypeDef& t) noexcept {
    for (const auto& f : t.fields) {
        if (!f.attr_bool("transient") && f.name == "type") return true;
    }
    return false;
}

std::string build_type_desc(const TypeDef& t) {
    std::string d = t.fq_name;
    if (!t.roles.empty()) {
        d.append(" | roles: ");
        for (size_t i = 0; i < t.roles.size(); ++i) {
            if (i > 0) d.append(", ");
            d.append(t.roles[i]);
        }
    }
    if (!t.source.empty()) {
        d.append(" | source: ");
        d.append(t.source);
    }
    return d;
}

void write_dispatch_leaf(JsonWriter& jw, std::string_view disc_key,
                         const TypeDef& t, bool use_legacy_for_own_type) {
    const char* suffix = (use_legacy_for_own_type && has_own_type_field(t)) ? ".legacy" : "";
    jw.begin_object();
    jw.key("if");
    jw.begin_object();
    jw.key("properties");
    jw.begin_object();
    jw.key(disc_key);
    jw.begin_object();
    jw.kv_str("const", t.fq_name);
    jw.end_object();
    jw.end_object();
    jw.end_object();
    jw.key("then");
    jw.begin_object();
    jw.kv_str("$ref", "#/definitions/component." + t.fq_name + suffix);
    jw.end_object();
    jw.end_object();
}

} // namespace

std::string gen_scn_json_schema(const std::vector<NamespaceDef>& /*namespaces*/,
                                const std::vector<const TypeDef*>& types) {
    const TypeDef* scene_type = nullptr;
    std::vector<const TypeDef*> component_types;
    component_types.reserve(types.size());
    for (const TypeDef* t : types) {
        if (t->kind != TypeDef::Kind::Struct) continue;
        if (t->fq_name == "scn.Scene") scene_type = t;
        else component_types.push_back(t);
    }

    // Group components by namespace sorted in ASCII key order (matches JS `[...map.keys()].sort()`).
    std::map<std::string, std::vector<const TypeDef*>> components_by_ns;
    for (const TypeDef* t : component_types) {
        components_by_ns[t->ns].push_back(t);
    }

    StringBuilder sb(types.size() * 2600 + 16384);
    JsonWriter jw(sb);

    jw.begin_object();
    jw.kv_str("$schema", "http://json-schema.org/draft-07/schema#");
    jw.kv_str("$id", "https://maque.dev/schemas/scn.schema.json");
    jw.kv_str("title", "Maque Scene (.scn)");
    jw.kv_str("description",
              "Maque engine scene document format (auto-generated by modules/core/data/parser.js from schema/)");
    jw.kv_str("type", "object");
    jw.kv_bool("additionalProperties", false);

    // properties (root)
    jw.key("properties");
    jw.begin_object();
    jw.key("$schema");
    jw.begin_object();
    jw.kv_str("type", "string");
    jw.kv_str("description", "Optional JSON Schema URI for editor validation and completion");
    jw.end_object();
    if (scene_type) write_struct_fields_props(jw, *scene_type);
    jw.key("entities");
    jw.begin_object();
    jw.kv_str("type", "array");
    jw.kv_str("description", "Root entities of the scene node tree");
    jw.key("items");
    jw.begin_object();
    jw.kv_str("$ref", "#/definitions/Entity");
    jw.end_object();
    jw.end_object();
    jw.end_object(); // properties

    // definitions
    jw.key("definitions");
    jw.begin_object();

    // Entity
    jw.key("Entity");
    jw.begin_object();
    jw.kv_str("type", "object");
    jw.kv_str("description", "Scene node (entity) or inline prefab expansion directive");
    jw.kv_bool("additionalProperties", false);
    jw.key("properties");
    jw.begin_object();
    jw.key("name");
    jw.begin_object();
    jw.kv_str("type", "string");
    jw.kv_str("description", "Entity name (used by entity_find and parent lookup)");
    jw.end_object();
    jw.key("parent");
    jw.begin_object();
    jw.kv_str("type", "string");
    jw.kv_str("description", "Optional parent entity name for flat entity lists (resolved after load; nested children take precedence)");
    jw.end_object();
    jw.key("components");
    jw.begin_object();
    jw.kv_str("type", "array");
    jw.kv_str("description", "Heterogeneous components attached to this entity");
    jw.key("items");
    jw.begin_object();
    jw.kv_str("$ref", "#/definitions/Component");
    jw.end_object();
    jw.end_object();
    jw.key("children");
    jw.begin_object();
    jw.kv_str("type", "array");
    jw.kv_str("description", "Child entities in the node hierarchy");
    jw.key("items");
    jw.begin_object();
    jw.kv_str("$ref", "#/definitions/Entity");
    jw.end_object();
    jw.end_object();
    jw.key("source");
    jw.begin_object();
    jw.kv_str("type", "string");
    jw.kv_str("description", "Inline prefab (.prefab.json) path relative to scene directory (expands flat as siblings when components/children are empty)");
    jw.end_object();
    jw.key("name_prefix");
    jw.begin_object();
    jw.kv_str("type", "string");
    jw.kv_str("description", "Prefix prepended to root entity names expanded from inline prefab source");
    jw.end_object();
    jw.end_object();
    jw.end_object();

    // ComponentTypeName
    jw.key("ComponentTypeName");
    jw.begin_object();
    jw.kv_str("type", "string");
    jw.kv_str("description", "Fully qualified reflected component type name");
    jw.key("enum");
    jw.begin_array();
    for (const TypeDef* t : component_types) jw.val_str(t->fq_name);
    jw.end_array();
    jw.end_object();

    // Helper: emit dispatch.<mode>.<ns> bucket definitions BEFORE the parent ComponentBy* key
    // (preserves exact JS key insertion order caused by buildDispatch() evaluating inside the literal).
    auto emit_dispatch_buckets = [&](std::string_view disc_key, bool use_legacy) {
        std::string prefix = use_legacy ? "dispatch.type." : "dispatch.dollar.";
        for (const auto& [ns_name, list] : components_by_ns) {
            if (list.size() <= 1) continue;
            jw.key(prefix + ns_name);
            jw.begin_object();
            jw.key("allOf");
            jw.begin_array();
            for (const TypeDef* t : list) write_dispatch_leaf(jw, disc_key, *t, use_legacy);
            jw.end_array();
            jw.end_object();
        }
    };

    auto emit_dispatch_allof = [&](std::string_view disc_key, bool use_legacy) {
        std::string prefix = use_legacy ? "dispatch.type." : "dispatch.dollar.";
        jw.begin_array();
        for (const auto& [ns_name, list] : components_by_ns) {
            if (list.size() == 1) {
                write_dispatch_leaf(jw, disc_key, *list[0], use_legacy);
            } else {
                jw.begin_object();
                jw.key("if");
                jw.begin_object();
                jw.key("properties");
                jw.begin_object();
                jw.key(disc_key);
                jw.begin_object();
                jw.key("enum");
                jw.begin_array();
                for (const TypeDef* t : list) jw.val_str(t->fq_name);
                jw.end_array();
                jw.end_object();
                jw.end_object();
                jw.end_object();
                jw.key("then");
                jw.begin_object();
                jw.kv_str("$ref", "#/definitions/" + prefix + ns_name);
                jw.end_object();
                jw.end_object();
            }
        }
        jw.end_array();
    };

    // dispatch.dollar.* then ComponentByDollarType
    emit_dispatch_buckets("$type", false);
    jw.key("ComponentByDollarType");
    jw.begin_object();
    jw.kv_str("type", "object");
    jw.key("required");
    jw.begin_array(); jw.val_str("$type"); jw.end_array();
    jw.key("properties");
    jw.begin_object();
    jw.key("$type");
    jw.begin_object();
    jw.key("allOf");
    jw.begin_array();
    jw.begin_object(); jw.kv_str("$ref", "#/definitions/ComponentTypeName"); jw.end_object();
    jw.end_array();
    jw.kv_str("description", "Fully qualified component type name (preferred when the component itself has a \"type\" field, e.g. render.Light)");
    jw.end_object();
    jw.end_object();
    jw.key("if");
    jw.begin_object();
    jw.key("required");
    jw.begin_array(); jw.val_str("$type"); jw.end_array();
    jw.end_object();
    jw.key("then");
    jw.begin_object();
    jw.key("allOf");
    emit_dispatch_allof("$type", false);
    jw.end_object();
    jw.end_object();

    // dispatch.type.* then ComponentByType
    emit_dispatch_buckets("type", true);
    jw.key("ComponentByType");
    jw.begin_object();
    jw.kv_str("type", "object");
    jw.key("required");
    jw.begin_array(); jw.val_str("type"); jw.end_array();
    jw.key("properties");
    jw.begin_object();
    jw.key("type");
    jw.begin_object();
    jw.key("allOf");
    jw.begin_array();
    jw.begin_object(); jw.kv_str("$ref", "#/definitions/ComponentTypeName"); jw.end_object();
    jw.end_array();
    jw.kv_str("description", "Fully qualified component type name");
    jw.end_object();
    jw.end_object();
    jw.key("if");
    jw.begin_object();
    jw.key("required");
    jw.begin_array(); jw.val_str("type"); jw.end_array();
    jw.end_object();
    jw.key("then");
    jw.begin_object();
    jw.key("allOf");
    emit_dispatch_allof("type", true);
    jw.end_object();
    jw.end_object();

    // Component
    jw.key("Component");
    jw.begin_object();
    jw.kv_str("type", "object");
    jw.kv_str("description", "Component record attached to an entity. Discriminated by \"$type\" (preferred, RFC 8259 safe) or \"type\".");
    jw.key("properties");
    jw.begin_object();
    jw.key("$type");
    jw.begin_object();
    jw.key("allOf");
    jw.begin_array();
    jw.begin_object(); jw.kv_str("$ref", "#/definitions/ComponentTypeName"); jw.end_object();
    jw.end_array();
    jw.kv_str("description", "Fully qualified component type name (preferred when the component itself has a \"type\" field, e.g. render.Light)");
    jw.end_object();
    jw.end_object();
    jw.key("if");
    jw.begin_object();
    jw.key("required");
    jw.begin_array(); jw.val_str("$type"); jw.end_array();
    jw.end_object();
    jw.key("then");
    jw.begin_object(); jw.kv_str("$ref", "#/definitions/ComponentByDollarType"); jw.end_object();
    jw.key("else");
    jw.begin_object(); jw.kv_str("$ref", "#/definitions/ComponentByType"); jw.end_object();
    jw.end_object();

    // type.*
    for (const TypeDef* t : types) {
        jw.key("type." + t->fq_name);
        if (t->kind == TypeDef::Kind::Enum) {
            write_enum_json_schema(jw, *t);
        } else if (t->kind == TypeDef::Kind::Alias) {
            write_type_node_schema(jw, *t->alias_node);
        } else {
            jw.begin_object();
            jw.kv_str("type", "object");
            jw.kv_str("description", build_type_desc(*t));
            jw.kv_bool("additionalProperties", false);
            jw.key("properties");
            jw.begin_object();
            write_struct_fields_props(jw, *t);
            jw.end_object();
            jw.end_object();
        }
    }

    // component.* (+ .legacy for components that define their own `type` field)
    for (const TypeDef* t : component_types) {
        std::string desc = build_type_desc(*t);
        if (has_own_type_field(*t)) {
            jw.key("component." + t->fq_name);
            jw.begin_object();
            jw.kv_str("type", "object");
            jw.kv_str("description", desc);
            jw.kv_bool("additionalProperties", false);
            jw.key("properties");
            jw.begin_object();
            jw.key("$type");
            jw.begin_object();
            jw.kv_str("const", t->fq_name);
            jw.kv_str("description", "Component type discriminator");
            jw.end_object();
            write_struct_fields_props(jw, *t);
            jw.end_object();
            jw.end_object();

            jw.key("component." + t->fq_name + ".legacy");
            jw.begin_object();
            jw.kv_str("type", "object");
            jw.kv_str("description", desc + " (legacy \"type\" discriminator; use \"$type\": \"" +
                                      t->fq_name + "\" to also set the \"type\" field)");
            jw.kv_bool("additionalProperties", false);
            jw.key("properties");
            jw.begin_object();
            jw.key("type");
            jw.begin_object();
            jw.kv_str("const", t->fq_name);
            jw.kv_str("description", "Component type discriminator (use \"$type\": \"" +
                                      t->fq_name + "\" to also set the \"type\" field)");
            jw.end_object();
            write_struct_fields_props(jw, *t, "type");
            jw.end_object();
            jw.end_object();
        } else {
            jw.key("component." + t->fq_name);
            jw.begin_object();
            jw.kv_str("type", "object");
            jw.kv_str("description", desc);
            jw.kv_bool("additionalProperties", false);
            jw.key("not");
            jw.begin_object();
            jw.key("required");
            jw.begin_array(); jw.val_str("$type"); jw.val_str("type"); jw.end_array();
            jw.end_object();
            jw.key("properties");
            jw.begin_object();
            jw.key("$type");
            jw.begin_object();
            jw.kv_str("const", t->fq_name);
            jw.kv_str("description", "Component type discriminator");
            jw.end_object();
            jw.key("type");
            jw.begin_object();
            jw.kv_str("const", t->fq_name);
            jw.kv_str("description", "Component type discriminator");
            jw.end_object();
            write_struct_fields_props(jw, *t);
            jw.end_object();
            jw.end_object();
        }
    }

    jw.end_object(); // definitions
    jw.end_object(); // root
    jw.finish_line();
    return sb.take();
}

} // namespace maque::codegen
