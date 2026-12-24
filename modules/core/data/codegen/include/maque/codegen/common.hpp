#pragma once

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace maque::codegen {

template <typename T>
using Result = std::expected<T, std::string>;

using Status = std::expected<void, std::string>;

inline std::unexpected<std::string> make_err(std::string msg) {
    return std::unexpected<std::string>(std::move(msg));
}

inline constexpr uint32_t kFnvOffset = 0x811c9dc5u;
inline constexpr uint32_t kFnvPrime  = 0x01000193u;

uint32_t fnv1a32(std::string_view str) noexcept;
uint32_t align_up(uint32_t value, uint32_t align) noexcept;

std::optional<uint32_t> scalar_size(std::string_view name) noexcept;
std::string_view scalar_kind(std::string_view name) noexcept;
bool is_scalar(std::string_view name) noexcept;
bool is_integer_scalar(std::string_view name) noexcept;
bool is_api_scalar(std::string_view name) noexcept;
bool is_c_scalar(std::string_view name) noexcept;

std::string mangle(std::string_view name);
std::string to_upper_ascii(std::string_view s);
std::string to_lower_ascii(std::string_view s);
std::string type_id_macro(std::string_view fq_name);
std::string dot_to_colons(std::string_view fq_name);
std::string_view trim_ascii(std::string_view s) noexcept;

bool is_valid_ident(std::string_view s) noexcept;
bool is_single_dot_ident(std::string_view s) noexcept;
bool is_dotted_ident(std::string_view s) noexcept;

// Deterministic locale-equivalent ordering matching JS String.prototype.localeCompare
// for schema identifiers (case-insensitive primary, lowercase-before-uppercase tiebreak).
int locale_compare(std::string_view a, std::string_view b) noexcept;

// Role name (from schema roles[]) -> C macro name (MQ_ROLE_*), empty if unknown.
std::string_view role_bit(std::string_view role) noexcept;

// Control-plane JSON Schema type for a schema arg type name.
std::string_view json_type_for(std::string_view type_name) noexcept;

// Control-plane C symbol name: mq_control_<sanitized method>.
std::string control_sym(std::string_view method);

// ECMAScript Number::toString compatible formatting (matches V8 JSON.stringify).
std::string format_js_number(double v);

} // namespace maque::codegen
