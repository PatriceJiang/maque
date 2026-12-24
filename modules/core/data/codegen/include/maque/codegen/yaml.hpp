#pragma once

#include "maque/codegen/common.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace maque::codegen {

// Compact ordered-map YAML 1.2 AST node (YAML Core Schema).
// Map preserves exact insertion order to match JS Object key iteration order.
struct YamlValue {
    enum class Kind : uint8_t {
        Null,
        Bool,
        Int,
        Float,
        String,
        Seq,
        Map,
    };

    using Seq = std::vector<YamlValue>;
    using Map = std::vector<std::pair<std::string, YamlValue>>;
    using Storage = std::variant<std::monostate, bool, int64_t, double, std::string, Seq, Map>;

    YamlValue() = default;
    static YamlValue make_null() { return YamlValue{}; }
    static YamlValue make_bool(bool b) { YamlValue v; v.data_ = b; return v; }
    static YamlValue make_int(int64_t i) { YamlValue v; v.data_ = i; return v; }
    static YamlValue make_float(double d) { YamlValue v; v.data_ = d; return v; }
    static YamlValue make_string(std::string s) { YamlValue v; v.data_ = std::move(s); return v; }
    static YamlValue make_seq(Seq s = {}) { YamlValue v; v.data_ = std::move(s); return v; }
    static YamlValue make_map(Map m = {}) { YamlValue v; v.data_ = std::move(m); return v; }

    Kind kind() const noexcept { return static_cast<Kind>(data_.index()); }

    bool is_null() const noexcept { return kind() == Kind::Null; }
    bool is_bool() const noexcept { return kind() == Kind::Bool; }
    bool is_int() const noexcept { return kind() == Kind::Int; }
    bool is_float() const noexcept { return kind() == Kind::Float; }
    bool is_number() const noexcept { return is_int() || is_float(); }
    bool is_string() const noexcept { return kind() == Kind::String; }
    bool is_seq() const noexcept { return kind() == Kind::Seq; }
    bool is_map() const noexcept { return kind() == Kind::Map; }

    bool as_bool() const { return std::get<bool>(data_); }
    int64_t as_int() const { return std::get<int64_t>(data_); }
    double as_float() const { return std::get<double>(data_); }
    double as_double() const { return is_int() ? static_cast<double>(as_int()) : as_float(); }
    const std::string& as_string() const { return std::get<std::string>(data_); }
    std::string& as_string() { return std::get<std::string>(data_); }
    const Seq& as_seq() const { return std::get<Seq>(data_); }
    Seq& as_seq() { return std::get<Seq>(data_); }
    const Map& as_map() const { return std::get<Map>(data_); }
    Map& as_map() { return std::get<Map>(data_); }

    // Map helpers (returns nullptr if not a Map or key missing).
    const YamlValue* find(std::string_view key) const noexcept;
    YamlValue* find(std::string_view key) noexcept;
    bool has(std::string_view key) const noexcept { return find(key) != nullptr; }

    // JS-like coercions matching parser.js semantics:
    //   String(v): bool -> "true"/"false", number -> JS format, null -> "null", string -> verbatim.
    std::string to_string_js() const;
    //   !!v: null/false/0/"" -> false; otherwise true.
    bool to_bool_js() const noexcept;
    //   Number(v): int/float/string -> int64_t (returns error if unconvertible).
    Result<int64_t> to_int64_js() const;

private:
    Storage data_;
};

// Convenience helper matching parser.js repairUnquotedTypeValues():
// quotes bare `type: float[9]` or `type: map<string,int32_t>` inside flow mappings.
std::string repair_unquoted_type_values(std::string_view text);

// Parse a YAML 1.2 document (strict first; falls back to repair_unquoted_type_values on error).
Result<YamlValue> parse_yaml_document(std::string_view text);

} // namespace maque::codegen
