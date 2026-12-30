#pragma once

#include "maque/codegen/type_expr.hpp"
#include "maque/codegen/yaml.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace maque::codegen {

struct StructLayout {
    uint32_t size = 0;
    uint32_t align = 1;
};

struct FieldDef {
    std::string name;
    std::string type_text;
    TypeNode type_node;
    std::optional<YamlValue> default_value; // nullopt when absent or YAML null
    std::optional<std::string> doc;
    YamlValue::Map attrs;                   // preserves YAML key order

    const YamlValue* find_attr(std::string_view key) const noexcept {
        for (const auto& [k, v] : attrs) {
            if (k == key) return &v;
        }
        return nullptr;
    }

    bool attr_bool(std::string_view key) const noexcept {
        const auto* v = find_attr(key);
        return v != nullptr && v->to_bool_js();
    }

    uint32_t attrs_flags() const noexcept {
        uint32_t flags = 0;
        if (attr_bool("transient"))  flags |= 1u;
        if (attr_bool("readonly"))   flags |= 2u;
        if (attr_bool("deprecated")) flags |= 4u;
        return flags;
    }
};

struct EnumValueDef {
    std::string name;
    std::optional<int64_t> raw_value;
    int64_t value = 0; // resolved during validate()
};

struct TypeDef {
    enum class Kind : uint8_t { Struct, Enum, Alias };

    Kind kind = Kind::Struct;
    std::string ns;
    std::string name;
    std::string fq_name;
    std::string source; // relative schema file path (empty when parsed standalone)
    uint32_t type_id = 0;

    // Struct-specific
    std::optional<uint32_t> size;
    std::optional<uint32_t> align;
    std::vector<FieldDef> fields;
    std::vector<std::string> roles;

    // Enum-specific
    std::vector<EnumValueDef> values;
    std::string underlying;

    // Alias-specific
    std::unique_ptr<TypeNode> alias_node;
    std::string alias_text;

    // Memoized derived properties (populated lazily or during validate(), read-only during codegen)
    mutable std::optional<bool> cached_pod;
    mutable std::optional<bool> cached_has_dynamic;
    mutable bool layout_computed = false;
    mutable std::optional<StructLayout> cached_layout;
};

struct ApiValueDescriptor {
    std::string fq_name;
    std::string cpp;
    std::vector<std::string> flat;
    uint32_t count = 0;
    std::string names; // comma-joined flat field names
};

struct ApiArgDef {
    std::string name;
    std::string type;
    bool optional = false;                   // 仅尾部 bytes 参数：脚本层可省略（补空 bytes）
    std::optional<ApiValueDescriptor> value; // populated for flat float POD value types
};

struct ApiDef {
    std::string ns;
    std::string name;
    std::vector<ApiArgDef> args;
    std::string returns;
    std::optional<ApiValueDescriptor> ret_value;
    std::optional<std::string> manual;
    bool ctx = false;
    std::optional<std::string> doc;
};

struct ControlArgDef {
    std::string name;
    std::string type;
};

struct ControlDef {
    std::string ns;
    std::string method;
    std::vector<ControlArgDef> args;
    std::optional<std::string> summary;
    bool mutating = false;
};

struct CallbackArgDef {
    std::string name;
    std::string type;
};

struct CallbackDef {
    std::string ns;
    std::string name;
    std::optional<std::string> on;
    std::vector<CallbackArgDef> args;
};

struct ModuleAbiEnumVal {
    std::string name;
    int64_t value = 0;
    std::optional<std::string> doc;
};

struct ModuleAbiEnum {
    std::optional<std::string> name;
    std::optional<std::string> doc;
    std::vector<ModuleAbiEnumVal> values;
};

struct ModuleAbiField {
    std::string name;
    std::string type;
    std::optional<std::string> doc;
};

struct ModuleAbiStruct {
    std::string name;
    std::optional<std::string> doc;
    std::vector<ModuleAbiField> fields;
};

struct ModuleAbiConst {
    std::string name;
    std::string type;
    std::string value;
    std::optional<std::string> doc;
};

struct ModuleAbiTypedef {
    std::string name;
    std::string type;
};

struct ModuleAbiMacro {
    std::string name;
    std::string value;
    std::optional<std::string> value_cxx;
    std::optional<std::string> raw;
    std::optional<std::string> doc;
};

struct ModuleAbiFn {
    std::string name;
    std::string returns;
    std::optional<std::string> doc;
    std::vector<ModuleAbiField> args;
};

struct ModuleAbiDef {
    std::string module;
    int version = 1;
    std::string language = "c"; // "c" or "cxx"
    std::optional<std::string> name_space;
    std::string abi_name;
    std::optional<std::string> summary;
    std::vector<std::string> includes;
    std::vector<std::string> opaque;
    std::vector<ModuleAbiEnum> enums;
    std::vector<ModuleAbiStruct> structs;
    std::optional<std::string> code;
    std::vector<ModuleAbiConst> consts;
    std::vector<ModuleAbiTypedef> typedefs;
    std::vector<ModuleAbiMacro> macros;
    std::vector<ModuleAbiFn> fns;
};

struct InterfaceFieldDef {
    std::string name;
    std::string type;
};

struct InterfaceRecordDef {
    std::string name;
    std::vector<InterfaceFieldDef> fields;
};

struct InterfaceMethodDef {
    std::string fn;
    std::vector<InterfaceFieldDef> args;
    std::string returns;
};

struct InterfaceDef {
    std::string name;
    std::string api_name;
    int version = 1;
    std::vector<InterfaceRecordDef> records;
    std::vector<InterfaceMethodDef> methods;
};

struct NamespaceDef {
    std::string name;
    int version = 1;
    std::string source; // first file declaring this namespace
    bool global = false;
    std::vector<std::unique_ptr<TypeDef>> types;
    std::vector<ApiDef> apis;
    std::vector<ControlDef> controls;
    std::vector<CallbackDef> callbacks;
    std::optional<ModuleAbiDef> module_abi;
};

struct SchemaFileRecord {
    std::filesystem::path abs_path;
    std::string rel;                 // forward-slash path relative to root_dir
    std::string raw;                 // original YAML text
    std::vector<std::string> import_rels;
    std::vector<YamlValue> entries;  // non-import top-level mapping entries
};

struct SchemaTree {
    std::filesystem::path entry_path;
    std::filesystem::path root_dir;
    bool dir_mode = false;
    std::vector<SchemaFileRecord> files; // deterministic post-order (dependencies first)
    std::vector<std::string> dir_files_rel; // all .yaml/.yml files under root_dir (cached in dir_mode)
};

struct TypeRegistry {
    std::unordered_map<std::string, const TypeDef*> by_fq;
    std::unordered_map<std::string, std::vector<const TypeDef*>> by_simple;
};

// Shared pure IR helpers used by both validator and generators.
bool is_flat_float_struct(const TypeDef& t);
std::string cpp_type_name(const TypeNode& node);
std::string cpp_field_decl(const TypeNode& node, std::string_view name);
std::string_view field_kind_str(const TypeNode& node) noexcept;
uint32_t field_type_id(const TypeNode& node) noexcept;
uint32_t field_count(const TypeNode& node) noexcept;
uint32_t type_flags(const TypeDef& t);

bool type_pod(const TypeDef& t);
bool type_has_dynamic(const TypeDef& t);
std::optional<uint32_t> type_size(const TypeDef& t);
uint32_t type_align(const TypeDef& t);
std::optional<StructLayout> struct_layout(const TypeDef& t);
std::optional<uint32_t> node_size(const TypeNode& node);
uint32_t node_align(const TypeNode& node);

// Collect all direct C++ declaration dependencies of a type (excluding asset_ref<T>).
std::vector<const TypeDef*> type_deps(const TypeDef& t);

// Deterministic wave-based topological sort matching parser.js topoSort() exactly,
// implemented in O(V log V + E) with adjacency lists + indegree counts.
std::vector<const NamespaceDef*> order_namespaces(const std::vector<NamespaceDef>& namespaces);
std::vector<const TypeDef*> order_types_in_namespace(const NamespaceDef& ns);
std::vector<const TypeDef*> sorted_types(const std::vector<NamespaceDef>& namespaces);

bool api_uses_value_types(const std::vector<NamespaceDef>& namespaces) noexcept;
std::string_view api_cpp_type(std::string_view t, bool is_return = false) noexcept;
std::string api_arg_type(const ApiArgDef& a);
std::string api_ret_type(const ApiDef& fn);
std::string api_kinds(const ApiDef& fn);

} // namespace maque::codegen
