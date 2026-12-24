#include "maque/codegen/validator.hpp"

#include "maque/codegen/common.hpp"
#include "maque/codegen/loader.hpp"

#include <algorithm>
#include <array>
#include <unordered_map>
#include <unordered_set>

namespace maque::codegen {

// ---------------------------------------------------------------------------
// Shared IR helper implementations (ir.hpp)
// ---------------------------------------------------------------------------

namespace {

// Zero-heap-allocation cycle guard for type recursion (typical nesting depth <= 4).
struct SmallGuard {
    std::array<const TypeDef*, 16> stack{};
    size_t count = 0;
    std::vector<const TypeDef*> overflow;

    bool contains(const TypeDef* p) const noexcept {
        for (size_t i = 0; i < count; ++i) {
            if (stack[i] == p) return true;
        }
        for (const TypeDef* q : overflow) {
            if (q == p) return true;
        }
        return false;
    }
    void push(const TypeDef* p) {
        if (count < stack.size()) stack[count++] = p;
        else overflow.push_back(p);
    }
    void pop() noexcept {
        if (!overflow.empty()) overflow.pop_back();
        else if (count > 0) --count;
    }
};

bool node_pod_impl(const TypeNode& node, SmallGuard& guard);
bool type_pod_impl(const TypeDef& t, SmallGuard& guard);
bool node_has_dynamic_impl(const TypeNode& node, SmallGuard& guard);
bool type_has_dynamic_impl(const TypeDef& t, SmallGuard& guard);
std::optional<uint32_t> node_size_impl(const TypeNode& node, SmallGuard& guard);
uint32_t node_align_impl(const TypeNode& node, SmallGuard& guard);
std::optional<uint32_t> type_size_impl(const TypeDef& t, SmallGuard& guard);
uint32_t type_align_impl(const TypeDef& t, SmallGuard& guard);
std::optional<StructLayout> struct_layout_impl(const TypeDef& t, SmallGuard& guard);

bool type_pod_impl(const TypeDef& t, SmallGuard& guard) {
    if (t.cached_pod.has_value()) return *t.cached_pod;
    if (guard.contains(&t)) return true; // break recursive by-value cycle
    guard.push(&t);
    bool result = true;
    if (t.kind == TypeDef::Kind::Enum) {
        result = true;
    } else if (t.kind == TypeDef::Kind::Alias) {
        result = t.alias_node ? node_pod_impl(*t.alias_node, guard) : true;
    } else {
        for (const auto& f : t.fields) {
            if (!node_pod_impl(f.type_node, guard)) {
                result = false;
                break;
            }
        }
    }
    guard.pop();
    t.cached_pod = result;
    return result;
}

bool node_pod_impl(const TypeNode& node, SmallGuard& guard) {
    switch (node.cat) {
        case TypeNode::Cat::Scalar:
        case TypeNode::Cat::EntityRef:
        case TypeNode::Cat::AssetRef:
            return true;
        case TypeNode::Cat::Named:
            return node.resolved ? type_pod_impl(*node.resolved, guard) : true;
        case TypeNode::Cat::ArrayFixed:
            return node.elem ? node_pod_impl(*node.elem, guard) : true;
        case TypeNode::Cat::String:
        case TypeNode::Cat::Map:
        case TypeNode::Cat::Optional:
        case TypeNode::Cat::ArrayDyn:
            return false;
    }
    return true;
}

bool type_has_dynamic_impl(const TypeDef& t, SmallGuard& guard) {
    if (t.cached_has_dynamic.has_value()) return *t.cached_has_dynamic;
    if (guard.contains(&t)) return false;
    guard.push(&t);
    bool result = false;
    if (t.kind == TypeDef::Kind::Enum) {
        result = false;
    } else if (t.kind == TypeDef::Kind::Alias) {
        result = t.alias_node ? node_has_dynamic_impl(*t.alias_node, guard) : false;
    } else {
        for (const auto& f : t.fields) {
            if (node_has_dynamic_impl(f.type_node, guard)) {
                result = true;
                break;
            }
        }
    }
    guard.pop();
    t.cached_has_dynamic = result;
    return result;
}

bool node_has_dynamic_impl(const TypeNode& node, SmallGuard& guard) {
    switch (node.cat) {
        case TypeNode::Cat::String:
        case TypeNode::Cat::Map:
        case TypeNode::Cat::Optional:
        case TypeNode::Cat::ArrayDyn:
            return true;
        case TypeNode::Cat::Named:
            return node.resolved ? type_has_dynamic_impl(*node.resolved, guard) : false;
        case TypeNode::Cat::ArrayFixed:
            return node.elem ? node_has_dynamic_impl(*node.elem, guard) : false;
        default:
            return false;
    }
}

std::optional<uint32_t> node_size_impl(const TypeNode& node, SmallGuard& guard) {
    switch (node.cat) {
        case TypeNode::Cat::Scalar:
            return scalar_size(node.name);
        case TypeNode::Cat::Named:
            return node.resolved ? type_size_impl(*node.resolved, guard) : std::nullopt;
        case TypeNode::Cat::ArrayFixed: {
            if (!node.elem) return std::nullopt;
            auto s = node_size_impl(*node.elem, guard);
            if (!s) return std::nullopt;
            return (*s) * node.count;
        }
        default:
            return std::nullopt;
    }
}

uint32_t node_align_impl(const TypeNode& node, SmallGuard& guard) {
    switch (node.cat) {
        case TypeNode::Cat::Scalar:
            return scalar_size(node.name).value_or(1u);
        case TypeNode::Cat::Named:
            return node.resolved ? type_align_impl(*node.resolved, guard) : 1u;
        case TypeNode::Cat::ArrayFixed:
            return node.elem ? node_align_impl(*node.elem, guard) : 1u;
        case TypeNode::Cat::EntityRef:
        case TypeNode::Cat::AssetRef:
            return 4u;
        default:
            return 8u;
    }
}

std::optional<uint32_t> type_size_impl(const TypeDef& t, SmallGuard& guard) {
    if (t.kind == TypeDef::Kind::Enum) return scalar_size(t.underlying);
    if (t.kind == TypeDef::Kind::Alias) {
        return t.alias_node ? node_size_impl(*t.alias_node, guard) : std::nullopt;
    }
    if (t.size.has_value()) return t.size;
    auto lay = struct_layout_impl(t, guard);
    return lay ? std::optional<uint32_t>(lay->size) : std::nullopt;
}

uint32_t type_align_impl(const TypeDef& t, SmallGuard& guard) {
    if (t.kind == TypeDef::Kind::Enum) return scalar_size(t.underlying).value_or(1u);
    if (t.kind == TypeDef::Kind::Alias) {
        return t.alias_node ? node_align_impl(*t.alias_node, guard) : 1u;
    }
    if (t.align.has_value()) return *t.align;
    auto lay = struct_layout_impl(t, guard);
    return lay ? lay->align : 1u;
}

std::optional<StructLayout> struct_layout_impl(const TypeDef& t, SmallGuard& guard) {
    if (t.layout_computed) return t.cached_layout;
    if (guard.contains(&t)) return std::nullopt;
    guard.push(&t);
    uint32_t offset = 0;
    uint32_t max_align = 1;
    bool ok = true;
    for (const auto& f : t.fields) {
        auto s = node_size_impl(f.type_node, guard);
        uint32_t a = node_align_impl(f.type_node, guard);
        if (!s.has_value() || a == 0) {
            ok = false;
            break;
        }
        offset = align_up(offset, a);
        offset += *s;
        if (a > max_align) max_align = a;
    }
    guard.pop();
    if (ok) {
        t.cached_layout = StructLayout{align_up(offset, max_align), max_align};
        t.layout_computed = true;
        return t.cached_layout;
    }
    return std::nullopt;
}

void collect_named_refs(const TypeNode& node, std::unordered_set<const TypeDef*>& seen,
                        std::vector<const TypeDef*>& out) {
    switch (node.cat) {
        case TypeNode::Cat::Named:
            if (node.resolved && seen.insert(node.resolved).second) {
                out.push_back(node.resolved);
            }
            break;
        case TypeNode::Cat::AssetRef:
            // Emits maque::AssetRef regardless of T -> no C++ declaration dependency.
            break;
        case TypeNode::Cat::Optional:
            if (node.inner) collect_named_refs(*node.inner, seen, out);
            break;
        case TypeNode::Cat::Map:
            if (node.key) collect_named_refs(*node.key, seen, out);
            if (node.value) collect_named_refs(*node.value, seen, out);
            break;
        case TypeNode::Cat::ArrayFixed:
        case TypeNode::Cat::ArrayDyn:
            if (node.elem) collect_named_refs(*node.elem, seen, out);
            break;
        default:
            break;
    }
}

// O(V log V + E) wave-based Kahn topological sort, strictly matching parser.js topoSort() order.
template <typename T, typename KeyFn, typename DepsFn>
std::vector<const T*> wave_topo_sort(const std::vector<const T*>& items, KeyFn key_of, DepsFn deps_of) {
    const size_t n = items.size();
    std::unordered_map<const T*, size_t> index_of;
    index_of.reserve(n * 2 + 1);
    for (size_t i = 0; i < n; ++i) index_of.emplace(items[i], i);

    std::vector<std::vector<size_t>> dependents(n);
    std::vector<uint32_t> indegree(n, 0);
    for (size_t i = 0; i < n; ++i) {
        std::unordered_set<size_t> unique_deps;
        for (const T* dep : deps_of(*items[i])) {
            auto it = index_of.find(dep);
            if (it != index_of.end() && it->second != i && unique_deps.insert(it->second).second) {
                dependents[it->second].push_back(i);
                ++indegree[i];
            }
        }
    }

    auto cmp_idx = [&](size_t a, size_t b) {
        return locale_compare(key_of(*items[a]), key_of(*items[b])) < 0;
    };

    std::vector<size_t> wave;
    wave.reserve(n);
    for (size_t i = 0; i < n; ++i) {
        if (indegree[i] == 0) wave.push_back(i);
    }

    std::vector<uint8_t> emitted(n, 0);
    std::vector<const T*> ordered;
    ordered.reserve(n);

    while (!wave.empty()) {
        std::sort(wave.begin(), wave.end(), cmp_idx);
        std::vector<size_t> next_wave;
        for (size_t u : wave) {
            emitted[u] = 1;
            ordered.push_back(items[u]);
            for (size_t v : dependents[u]) {
                if (--indegree[v] == 0) next_wave.push_back(v);
            }
        }
        wave = std::move(next_wave);
    }

    if (ordered.size() < n) {
        // Cycle fallback: emit remaining items in deterministic name order.
        std::vector<size_t> rest;
        for (size_t i = 0; i < n; ++i) {
            if (!emitted[i]) rest.push_back(i);
        }
        std::sort(rest.begin(), rest.end(), cmp_idx);
        for (size_t u : rest) ordered.push_back(items[u]);
    }
    return ordered;
}

bool looks_numeric_default(std::string_view text) noexcept {
    text = trim_ascii(text);
    if (text.empty()) return false;
    char c0 = text[0];
    if (c0 == '{' || c0 == '(' || c0 == '[') return true;

    size_t i = 0;
    if (text[i] == '+' || text[i] == '-') ++i;
    if (i >= text.size()) return false;

    // Hex: [-+]?0[xX][0-9a-fA-F]+[uUlL]*
    if (i + 2 < text.size() && text[i] == '0' && (text[i + 1] == 'x' || text[i + 1] == 'X')) {
        size_t j = i + 2;
        size_t hex_start = j;
        while (j < text.size()) {
            char c = text[j];
            if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')) ++j;
            else break;
        }
        if (j > hex_start) {
            while (j < text.size() && (text[j] == 'u' || text[j] == 'U' || text[j] == 'l' || text[j] == 'L')) ++j;
            if (j == text.size()) return true;
        }
    }

    // Decimal/float: [-+]?(\d+\.?\d*|\.\d+)([eE][-+]?\d+)?[fFuUlL]*
    size_t j = i;
    bool has_int = false;
    bool has_frac = false;
    while (j < text.size() && text[j] >= '0' && text[j] <= '9') { has_int = true; ++j; }
    if (j < text.size() && text[j] == '.') {
        ++j;
        while (j < text.size() && text[j] >= '0' && text[j] <= '9') { has_frac = true; ++j; }
    }
    if (!has_int && !has_frac) return false;
    if (j < text.size() && (text[j] == 'e' || text[j] == 'E')) {
        ++j;
        if (j < text.size() && (text[j] == '+' || text[j] == '-')) ++j;
        size_t ed = j;
        while (j < text.size() && text[j] >= '0' && text[j] <= '9') ++j;
        if (j == ed) return false;
    }
    while (j < text.size()) {
        char c = text[j];
        if (c == 'f' || c == 'F' || c == 'u' || c == 'U' || c == 'l' || c == 'L') ++j;
        else return false;
    }
    return true;
}

std::optional<std::string_view> trailing_ident(std::string_view s) noexcept {
    size_t end = s.size();
    while (end > 0 && (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\r' || s[end - 1] == '\n')) {
        --end;
    }
    size_t start = end;
    while (start > 0) {
        unsigned char c = static_cast<unsigned char>(s[start - 1]);
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_') {
            --start;
        } else {
            break;
        }
    }
    if (start == end) return std::nullopt;
    unsigned char first = static_cast<unsigned char>(s[start]);
    if (!((first >= 'A' && first <= 'Z') || (first >= 'a' && first <= 'z') || first == '_')) {
        return std::nullopt;
    }
    return s.substr(start, end - start);
}

void resolve_named_node(TypeNode& node, std::string_view current_ns,
                        const TypeRegistry& registry, std::vector<std::string>& errors) {
    switch (node.cat) {
        case TypeNode::Cat::Named: {
            const std::string& ref = node.name;
            const TypeDef* target = nullptr;
            if (ref.find('.') != std::string::npos) {
                auto it = registry.by_fq.find(ref);
                if (it == registry.by_fq.end()) {
                    errors.push_back("unknown type reference \"" + ref + "\" (fully qualified)");
                    return;
                }
                target = it->second;
            } else {
                std::string local_key;
                local_key.reserve(current_ns.size() + 1 + ref.size());
                local_key.append(current_ns);
                local_key.push_back('.');
                local_key.append(ref);
                auto lit = registry.by_fq.find(local_key);
                if (lit != registry.by_fq.end()) {
                    target = lit->second;
                } else {
                    auto sit = registry.by_simple.find(ref);
                    if (sit == registry.by_simple.end() || sit->second.empty()) {
                        errors.push_back("unknown type reference \"" + ref + "\"");
                        return;
                    }
                    if (sit->second.size() == 1) {
                        target = sit->second[0];
                    } else {
                        std::string cands;
                        for (size_t i = 0; i < sit->second.size(); ++i) {
                            if (i > 0) cands.append(", ");
                            cands.append(sit->second[i]->fq_name);
                        }
                        errors.push_back("ambiguous type reference \"" + ref +
                                         "\" (candidates: " + cands + ")");
                        return;
                    }
                }
            }
            node.resolved = target;
            return;
        }
        case TypeNode::Cat::AssetRef:
            if (node.inner) resolve_named_node(*node.inner, current_ns, registry, errors);
            return;
        case TypeNode::Cat::Optional:
            if (node.inner) resolve_named_node(*node.inner, current_ns, registry, errors);
            return;
        case TypeNode::Cat::Map:
            if (node.key) resolve_named_node(*node.key, current_ns, registry, errors);
            if (node.value) resolve_named_node(*node.value, current_ns, registry, errors);
            return;
        case TypeNode::Cat::ArrayFixed:
        case TypeNode::Cat::ArrayDyn:
            if (node.elem) resolve_named_node(*node.elem, current_ns, registry, errors);
            return;
        default:
            return;
    }
}

std::optional<ApiValueDescriptor> api_value_descriptor(const std::string& fq_name,
                                                       const TypeRegistry& registry) {
    auto it = registry.by_fq.find(fq_name);
    if (it == registry.by_fq.end()) return std::nullopt;
    const TypeDef* t = it->second;
    if (!t || t->kind != TypeDef::Kind::Struct) return std::nullopt;
    if (!type_pod(*t)) return std::nullopt;
    std::vector<std::string> flat;
    flat.reserve(t->fields.size());
    for (const auto& f : t->fields) {
        if (f.type_node.cat != TypeNode::Cat::Scalar || f.type_node.name != "float") {
            return std::nullopt;
        }
        flat.push_back(f.name);
    }
    if (flat.empty()) return std::nullopt;
    ApiValueDescriptor d;
    d.fq_name = fq_name;
    d.cpp = dot_to_colons(fq_name);
    d.count = static_cast<uint32_t>(flat.size());
    for (size_t i = 0; i < flat.size(); ++i) {
        if (i > 0) d.names.push_back(',');
        d.names.append(flat[i]);
    }
    d.flat = std::move(flat);
    return d;
}

void resolve_api_value_types(std::vector<NamespaceDef>& namespaces,
                             const TypeRegistry& registry,
                             std::vector<std::string>& errors) {
    auto is_scalarish = [](std::string_view t) {
        return t == "void" || t == "string" || t == "bytes" || t == "component" || is_api_scalar(t);
    };
    for (auto& ns : namespaces) {
        for (auto& fn : ns.apis) {
            bool has_val_arg = false;
            bool has_bytes_arg = false;
            for (auto& a : fn.args) {
                if (a.type == "bytes") has_bytes_arg = true;
                if (is_scalarish(a.type)) continue;
                auto d = api_value_descriptor(a.type, registry);
                if (!d) {
                    errors.push_back("api " + ns.name + "." + fn.name + ": arg \"" + a.name +
                                     "\" type \"" + a.type + "\" is not a flat float POD value type");
                    continue;
                }
                a.value = std::move(*d);
                has_val_arg = true;
            }
            if (!is_scalarish(fn.returns)) {
                auto d = api_value_descriptor(fn.returns, registry);
                if (!d) {
                    errors.push_back("api " + ns.name + "." + fn.name + ": return type \"" +
                                     fn.returns + "\" is not a flat float POD value type");
                } else {
                    fn.ret_value = std::move(*d);
                }
            }
            if ((fn.ret_value.has_value() || has_val_arg) &&
                (fn.returns == "bytes" || has_bytes_arg)) {
                errors.push_back("api " + ns.name + "." + fn.name + ": value types cannot mix with bytes");
            }
        }
    }
}

// Single-pass O(|raw|) tokenizer extracting all word-boundary identifier tokens (`[A-Za-z0-9_]+`).
// Mathematically identical to `new RegExp('\\b' + ident + '\\b').test(raw)` for any valid identifier.
std::unordered_set<std::string_view> extract_word_tokens(std::string_view raw) {
    std::unordered_set<std::string_view> tokens;
    tokens.reserve(raw.size() / 16 + 16);
    const size_t n = raw.size();
    size_t i = 0;
    while (i < n) {
        unsigned char c = static_cast<unsigned char>(raw[i]);
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_') {
            size_t start = i++;
            while (i < n) {
                unsigned char ch = static_cast<unsigned char>(raw[i]);
                if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
                    (ch >= '0' && ch <= '9') || ch == '_') {
                    ++i;
                } else {
                    break;
                }
            }
            tokens.insert(raw.substr(start, i - start));
        } else {
            ++i;
        }
    }
    return tokens;
}

} // namespace

bool type_pod(const TypeDef& t) {
    if (t.cached_pod.has_value()) return *t.cached_pod;
    SmallGuard guard;
    return type_pod_impl(t, guard);
}

bool type_has_dynamic(const TypeDef& t) {
    if (t.cached_has_dynamic.has_value()) return *t.cached_has_dynamic;
    SmallGuard guard;
    return type_has_dynamic_impl(t, guard);
}

std::optional<uint32_t> node_size(const TypeNode& node) {
    SmallGuard guard;
    return node_size_impl(node, guard);
}

uint32_t node_align(const TypeNode& node) {
    SmallGuard guard;
    return node_align_impl(node, guard);
}

std::optional<uint32_t> type_size(const TypeDef& t) {
    SmallGuard guard;
    return type_size_impl(t, guard);
}

uint32_t type_align(const TypeDef& t) {
    SmallGuard guard;
    return type_align_impl(t, guard);
}

std::optional<StructLayout> struct_layout(const TypeDef& t) {
    if (t.layout_computed) return t.cached_layout;
    SmallGuard guard;
    return struct_layout_impl(t, guard);
}

bool is_flat_float_struct(const TypeDef& t) {
    if (t.kind != TypeDef::Kind::Struct || !type_pod(t)) return false;
    if (t.fields.size() < 2 || t.fields.size() > 4) return false;
    for (const auto& f : t.fields) {
        if (f.type_node.cat != TypeNode::Cat::Scalar || f.type_node.name != "float") {
            return false;
        }
    }
    return true;
}

std::string cpp_type_name(const TypeNode& node) {
    switch (node.cat) {
        case TypeNode::Cat::Scalar:     return node.name;
        case TypeNode::Cat::Named:
            return dot_to_colons(node.resolved ? std::string_view(node.resolved->fq_name)
                                               : std::string_view(node.name));
        case TypeNode::Cat::String:     return "std::string";
        case TypeNode::Cat::EntityRef:  return "maque::EntityRef";
        case TypeNode::Cat::AssetRef:   return "maque::AssetRef";
        case TypeNode::Cat::Map:
            return "std::map<" + cpp_type_name(*node.key) + "," + cpp_type_name(*node.value) + ">";
        case TypeNode::Cat::Optional:
            return "std::optional<" + cpp_type_name(*node.inner) + ">";
        case TypeNode::Cat::ArrayDyn:
            return "std::vector<" + cpp_type_name(*node.elem) + ">";
        case TypeNode::Cat::ArrayFixed:
            return cpp_type_name(*node.elem);
    }
    return {};
}

std::string cpp_field_decl(const TypeNode& node, std::string_view name) {
    if (node.cat == TypeNode::Cat::ArrayFixed) {
        return cpp_type_name(*node.elem) + " " + std::string(name) + "[" + std::to_string(node.count) + "]";
    }
    return cpp_type_name(node) + " " + std::string(name);
}

std::string_view field_kind_str(const TypeNode& node) noexcept {
    switch (node.cat) {
        case TypeNode::Cat::Scalar:     return scalar_kind(node.name);
        case TypeNode::Cat::Named:
            return (node.resolved && node.resolved->kind == TypeDef::Kind::Enum) ? "ENUM" : "STRUCT";
        case TypeNode::Cat::String:     return "STRING";
        case TypeNode::Cat::Map:        return "MAP";
        case TypeNode::Cat::EntityRef:  return "ENTITY_REF";
        case TypeNode::Cat::AssetRef:   return "ASSET_REF";
        case TypeNode::Cat::ArrayFixed: return "ARRAY_FIXED";
        case TypeNode::Cat::ArrayDyn:   return "ARRAY_DYN";
        case TypeNode::Cat::Optional:   return "OPTIONAL";
    }
    return "STRUCT";
}

uint32_t field_type_id(const TypeNode& node) noexcept {
    switch (node.cat) {
        case TypeNode::Cat::Named:
            return node.resolved ? node.resolved->type_id : 0u;
        case TypeNode::Cat::ArrayFixed:
        case TypeNode::Cat::ArrayDyn:
            return node.elem ? field_type_id(*node.elem) : 0u;
        case TypeNode::Cat::Optional:
            return node.inner ? field_type_id(*node.inner) : 0u;
        default:
            return 0u;
    }
}

uint32_t field_count(const TypeNode& node) noexcept {
    return node.cat == TypeNode::Cat::ArrayFixed ? node.count : 0u;
}

uint32_t type_flags(const TypeDef& t) {
    uint32_t flags = 0;
    if (t.kind == TypeDef::Kind::Enum) flags |= 1u;
    if (type_pod(t)) flags |= 2u;
    if (type_has_dynamic(t)) flags |= 4u;
    return flags;
}

std::vector<const TypeDef*> type_deps(const TypeDef& t) {
    std::vector<const TypeDef*> out;
    std::unordered_set<const TypeDef*> seen;
    if (t.kind == TypeDef::Kind::Struct) {
        for (const auto& f : t.fields) collect_named_refs(f.type_node, seen, out);
    } else if (t.kind == TypeDef::Kind::Alias && t.alias_node) {
        collect_named_refs(*t.alias_node, seen, out);
    }
    return out;
}

std::vector<const NamespaceDef*> order_namespaces(const std::vector<NamespaceDef>& namespaces) {
    std::vector<const NamespaceDef*> ptrs;
    ptrs.reserve(namespaces.size());
    std::unordered_map<std::string_view, const NamespaceDef*> by_name;
    by_name.reserve(namespaces.size() * 2 + 1);
    for (const auto& ns : namespaces) {
        ptrs.push_back(&ns);
        by_name.emplace(ns.name, &ns);
    }
    return wave_topo_sort(
        ptrs,
        [](const NamespaceDef& ns) -> std::string_view { return ns.name; },
        [&](const NamespaceDef& ns) -> std::vector<const NamespaceDef*> {
            std::vector<const NamespaceDef*> deps;
            std::unordered_set<const NamespaceDef*> seen;
            for (const auto& t : ns.types) {
                for (const TypeDef* dep : type_deps(*t)) {
                    if (dep->ns != ns.name) {
                        auto it = by_name.find(dep->ns);
                        if (it != by_name.end() && it->second != &ns && seen.insert(it->second).second) {
                            deps.push_back(it->second);
                        }
                    }
                }
            }
            return deps;
        });
}

std::vector<const TypeDef*> order_types_in_namespace(const NamespaceDef& ns) {
    std::vector<const TypeDef*> ptrs;
    ptrs.reserve(ns.types.size());
    for (const auto& t : ns.types) ptrs.push_back(t.get());
    return wave_topo_sort(
        ptrs,
        [](const TypeDef& t) -> std::string_view { return t.fq_name; },
        [](const TypeDef& t) { return type_deps(t); });
}

std::vector<const TypeDef*> sorted_types(const std::vector<NamespaceDef>& namespaces) {
    std::vector<const TypeDef*> all;
    size_t total = 0;
    for (const auto& ns : namespaces) total += ns.types.size();
    all.reserve(total);
    for (const auto& ns : namespaces) {
        for (const auto& t : ns.types) all.push_back(t.get());
    }
    std::sort(all.begin(), all.end(), [](const TypeDef* a, const TypeDef* b) {
        return locale_compare(a->fq_name, b->fq_name) < 0;
    });
    return all;
}

bool api_uses_value_types(const std::vector<NamespaceDef>& namespaces) noexcept {
    for (const auto& ns : namespaces) {
        for (const auto& fn : ns.apis) {
            if (fn.ret_value.has_value()) return true;
            for (const auto& a : fn.args) {
                if (a.value.has_value()) return true;
            }
        }
    }
    return false;
}

std::string_view api_cpp_type(std::string_view t, bool is_return) noexcept {
    if (is_api_scalar(t)) return t;
    if (t == "string") return "const char*";
    if (t == "bytes") return is_return ? "mq_script_bytes_result" : "mq_script_bytes_view";
    if (t == "component" && is_return) return "mq_script_comp_ref";
    return {};
}

std::string api_arg_type(const ApiArgDef& a) {
    if (a.value.has_value()) return a.value->cpp;
    return std::string(api_cpp_type(a.type, false));
}

std::string api_ret_type(const ApiDef& fn) {
    if (fn.ret_value.has_value()) return fn.ret_value->cpp;
    if (fn.returns == "void") return "void";
    return std::string(api_cpp_type(fn.returns, true));
}

std::string api_kinds(const ApiDef& fn) {
    std::string out;
    out.reserve(fn.args.size());
    for (const auto& a : fn.args) {
        if (a.value.has_value()) out.append(std::to_string(a.value->count));
        else if (a.type == "string") out.push_back('s');
        else out.push_back('n');
    }
    return out;
}

// ---------------------------------------------------------------------------
// Validation (SCHEMA.md v1 §9)
// ---------------------------------------------------------------------------

Result<TypeRegistry> build_registry(const std::vector<NamespaceDef>& namespaces,
                                    std::vector<std::string>* errors) {
    TypeRegistry reg;
    size_t total = 0;
    for (const auto& ns : namespaces) total += ns.types.size();
    reg.by_fq.reserve(total * 2 + 1);
    reg.by_simple.reserve(total * 2 + 1);

    for (const auto& ns : namespaces) {
        for (const auto& t : ns.types) {
            if (reg.by_fq.contains(t->fq_name)) {
                if (errors) {
                    errors->push_back("duplicate type name \"" + t->fq_name + "\"");
                    continue;
                }
                return make_err("duplicate type name \"" + t->fq_name + "\"");
            }
            reg.by_fq.emplace(t->fq_name, t.get());
            reg.by_simple[t->name].push_back(t.get());
        }
    }
    return reg;
}

void assign_type_ids(std::vector<NamespaceDef>& namespaces) {
    for (auto& ns : namespaces) {
        for (auto& t : ns.types) {
            t->type_id = fnv1a32(t->fq_name);
        }
    }
}

std::vector<std::string> validate_type_ids(const std::vector<NamespaceDef>& namespaces) {
    std::vector<std::string> errors;
    std::unordered_map<uint32_t, std::string_view> by_id;
    std::unordered_map<std::string, std::string_view> by_macro;
    for (const auto& ns : namespaces) {
        for (const auto& t : ns.types) {
            auto [it_id, ok_id] = by_id.emplace(t->type_id, t->fq_name);
            if (!ok_id) {
                errors.push_back("type id collision: \"" + std::string(it_id->second) + "\" and \"" +
                                 t->fq_name + "\" share id " + std::to_string(t->type_id));
            }
            std::string macro = type_id_macro(t->fq_name);
            auto [it_m, ok_m] = by_macro.emplace(macro, t->fq_name);
            if (!ok_m) {
                errors.push_back("type id constant collision: \"" + std::string(it_m->second) +
                                 "\" and \"" + t->fq_name + "\" both map to " + macro);
            }
        }
    }
    return errors;
}

ValidationResult validate(std::vector<NamespaceDef>& namespaces, const TypeRegistry& registry) {
    ValidationResult res;

    // 1. Unique field names, enum members/values & integer underlying type, alias scalar check.
    for (auto& ns : namespaces) {
        for (auto& t : ns.types) {
            if (t->kind == TypeDef::Kind::Struct) {
                std::unordered_set<std::string_view> seen;
                seen.reserve(t->fields.size() * 2 + 1);
                for (const auto& f : t->fields) {
                    if (!seen.insert(f.name).second) {
                        res.errors.push_back("duplicate field \"" + f.name + "\" in " + t->fq_name);
                    }
                }
            } else if (t->kind == TypeDef::Kind::Enum) {
                std::unordered_set<std::string_view> seen_names;
                std::unordered_set<int64_t> seen_values;
                int64_t auto_val = -1;
                for (auto& v : t->values) {
                    if (!seen_names.insert(v.name).second) {
                        res.errors.push_back("duplicate enum member \"" + v.name + "\" in " + t->fq_name);
                    }
                    int64_t val = v.raw_value.has_value() ? *v.raw_value : (auto_val + 1);
                    v.value = val;
                    auto_val = val;
                    if (!seen_values.insert(val).second) {
                        res.errors.push_back("duplicate enum value " + std::to_string(val) +
                                             " in " + t->fq_name);
                    }
                }
                if (!is_scalar(t->underlying) || !is_integer_scalar(t->underlying)) {
                    res.errors.push_back("enum " + t->fq_name + " has non-integer underlying type \"" +
                                         t->underlying + "\"");
                }
            } else if (t->kind == TypeDef::Kind::Alias) {
                if (t->alias_node && t->alias_node->cat == TypeNode::Cat::Scalar &&
                    !is_scalar(t->alias_node->name)) {
                    res.errors.push_back("alias " + t->fq_name + " targets unknown scalar");
                }
            }
        }
    }

    // 2. Resolve type references and API value types.
    for (auto& ns : namespaces) {
        for (auto& t : ns.types) {
            if (t->kind == TypeDef::Kind::Struct) {
                for (auto& f : t->fields) {
                    resolve_named_node(f.type_node, ns.name, registry, res.errors);
                }
            } else if (t->kind == TypeDef::Kind::Alias && t->alias_node) {
                resolve_named_node(*t->alias_node, ns.name, registry, res.errors);
            }
        }
    }
    resolve_api_value_types(namespaces, registry, res.errors);

    // 3. Pre-warm POD / dynamic / layout caches & enforce size/align rules.
    for (auto& ns : namespaces) {
        for (auto& t : ns.types) {
            // Warm POD and dynamic caches so codegen stage is 100% read-only thread-safe.
            (void)type_pod(*t);
            (void)type_has_dynamic(*t);

            if (t->kind != TypeDef::Kind::Struct) continue;
            const bool pod = type_pod(*t);
            if ((t->size.has_value() || t->align.has_value()) && !pod) {
                res.errors.push_back(
                    t->fq_name +
                    " declares size/align but is not POD (contains dynamic container/string/map/optional)");
                continue;
            }
            const auto lay = struct_layout(*t);
            if (t->size.has_value()) {
                if (lay.has_value()) {
                    if (*t->size != lay->size) {
                        res.errors.push_back("POD size mismatch: " + t->fq_name + " | declared " +
                                             std::to_string(*t->size) + " | computed " +
                                             std::to_string(lay->size));
                        res.size_mismatches.push_back({t->fq_name, *t->size, lay->size});
                    }
                } else {
                    res.warnings.push_back(
                        t->fq_name + " declares size " + std::to_string(*t->size) +
                        " but its layout cannot be computed in JS (contains handle/reference types); "
                        "relying on compiler static_assert");
                }
            }
            if (t->align.has_value() && lay.has_value() && *t->align != lay->align) {
                res.warnings.push_back(t->fq_name + " declared align " + std::to_string(*t->align) +
                                       " differs from computed alignment " + std::to_string(lay->align));
            }
        }
    }

    // 4. Default value sanity (best-effort warnings).
    for (const auto& ns : namespaces) {
        for (const auto& t : ns.types) {
            if (t->kind != TypeDef::Kind::Struct) continue;
            for (const auto& f : t->fields) {
                if (!f.default_value.has_value()) continue;
                const auto& node = f.type_node;
                if (node.cat == TypeNode::Cat::Scalar && node.name != "bool" && node.name != "char") {
                    std::string text = std::string(trim_ascii(f.default_value->to_string_js()));
                    if (!looks_numeric_default(text)) {
                        res.warnings.push_back(t->fq_name + "." + f.name + " default \"" + text +
                                               "\" does not look numeric");
                    }
                }
                if (node.cat == TypeNode::Cat::Named && node.resolved &&
                    node.resolved->kind == TypeDef::Kind::Enum) {
                    std::string text = f.default_value->to_string_js();
                    const TypeDef* target = node.resolved;
                    auto member = trailing_ident(text);
                    if (member.has_value()) {
                        bool found = std::any_of(target->values.begin(), target->values.end(),
                                                 [&](const EnumValueDef& v) { return v.name == *member; });
                        if (!found) {
                            res.warnings.push_back(t->fq_name + "." + f.name + " default \"" + text +
                                                   "\" is not a member of enum " + target->fq_name);
                        }
                    }
                }
            }
        }
    }

    return res;
}

ImportCheckResult check_schema_imports(const SchemaTree& tree,
                                       const std::vector<NamespaceDef>& namespaces) {
    namespace fs = std::filesystem;
    ImportCheckResult res;

    std::unordered_map<std::string_view, const SchemaFileRecord*> by_rel;
    by_rel.reserve(tree.files.size() * 2 + 1);
    for (const auto& f : tree.files) by_rel.emplace(f.rel, &f);

    std::unordered_map<std::string_view, std::unordered_set<std::string_view>> reachable;
    auto closure_of = [&](auto& self, const SchemaFileRecord* file)
        -> const std::unordered_set<std::string_view>& {
        auto it = reachable.find(file->rel);
        if (it != reachable.end()) return it->second;
        auto& set = reachable[file->rel];
        set.insert(file->rel);
        for (const auto& dep_rel : file->import_rels) {
            auto dit = by_rel.find(dep_rel);
            if (dit != by_rel.end()) {
                for (auto r : self(self, dit->second)) set.insert(r);
            }
        }
        return set;
    };
    for (const auto& f : tree.files) (void)closure_of(closure_of, &f);

    // 1. Orphan schema files under root_dir not reached via entry imports.
    if (tree.dir_mode) {
        std::unordered_set<std::string_view> seen;
        seen.reserve(tree.files.size() * 2 + 1);
        for (const auto& f : tree.files) seen.insert(f.rel);
        if (!tree.dir_files_rel.empty()) {
            for (const auto& rel : tree.dir_files_rel) {
                if (!seen.contains(rel)) {
                    res.errors.push_back("schema 文件未被 import 覆盖: " + rel + "（在 " +
                                         std::string(kSchemaEntryName) + " 中登记，或由某个文件 import）");
                }
            }
        } else {
            for (const auto& p : scan_schema_files(tree.root_dir)) {
                std::string rel = p.lexically_relative(tree.root_dir).generic_string();
                if (!seen.contains(rel)) {
                    res.errors.push_back("schema 文件未被 import 覆盖: " + rel + "（在 " +
                                         std::string(kSchemaEntryName) + " 中登记，或由某个文件 import）");
                }
            }
        }
    }

    // 2. Structural dependencies: referenced types must reside in current file or its import closure.
    for (const auto& ns : namespaces) {
        for (const auto& t : ns.types) {
            const std::unordered_set<std::string_view>* closure = nullptr;
            if (!t->source.empty()) {
                auto it = by_rel.find(t->source);
                if (it != by_rel.end()) closure = &closure_of(closure_of, it->second);
            }
            for (const TypeDef* dep : type_deps(*t)) {
                if (!dep || dep->ns == ns.name || dep->source.empty()) continue;
                if (dep->source == t->source || !closure) continue;
                if (closure->contains(dep->source)) continue;
                fs::path src_dir = fs::path(t->source).parent_path();
                fs::path dep_path(dep->source);
                std::string hint = src_dir.empty()
                    ? dep_path.generic_string()
                    : dep_path.lexically_relative(src_dir).generic_string();
                std::string import_path = hint.starts_with('.') ? hint : ("./" + hint);
                res.errors.push_back(t->source + ": " + t->fq_name + " 引用 " + dep->fq_name +
                                     "（" + dep->source + "），但该文件不在 import 闭包内 —— 在 " +
                                     t->source + " 的 imports 中加入 \"" + import_path + "\"");
            }
        }
    }

    // 3. Unused imports (O(|raw| + |types|) via per-file word token hash set).
    std::unordered_map<std::string_view, std::vector<std::string_view>> names_by_file;
    for (const auto& ns : namespaces) {
        for (const auto& t : ns.types) {
            if (!t->source.empty()) names_by_file[t->source].push_back(t->name);
        }
    }

    const std::string entry_rel = tree.entry_path.lexically_relative(tree.root_dir).generic_string();

    for (const auto& file : tree.files) {
        if (file.rel == entry_rel) continue; // entry file is the manifest
        if (file.import_rels.empty()) continue;

        auto file_tokens = extract_word_tokens(file.raw);
        for (const auto& dep_rel : file.import_rels) {
            auto dit = by_rel.find(dep_rel);
            if (dit == by_rel.end()) continue;
            bool used = false;
            for (std::string_view rel : closure_of(closure_of, dit->second)) {
                auto nit = names_by_file.find(rel);
                if (nit == names_by_file.end()) continue;
                for (std::string_view tname : nit->second) {
                    if (file_tokens.contains(tname)) {
                        used = true;
                        break;
                    }
                }
                if (used) break;
            }
            if (!used) {
                res.warnings.push_back(file.rel + ": import \"" + dep_rel +
                                       "\" 未被使用（其闭包内没有任何类型名出现在本文件）");
            }
        }
    }

    return res;
}

std::vector<std::string> validate_interfaces(const std::vector<InterfaceDef>& interfaces) {
    std::vector<std::string> errors;
    for (const auto& it : interfaces) {
        std::unordered_set<std::string_view> seen;
        for (const auto& m : it.methods) {
            if (!seen.insert(m.fn).second) {
                errors.push_back("interface " + it.name + ": duplicate method " + m.fn);
            }
        }
    }
    return errors;
}

} // namespace maque::codegen
