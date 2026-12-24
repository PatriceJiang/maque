#include "maque/codegen/common.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstring>

namespace maque::codegen {

uint32_t fnv1a32(std::string_view str) noexcept {
    uint32_t hash = kFnvOffset;
    for (unsigned char c : str) {
        hash ^= static_cast<uint32_t>(c);
        hash *= kFnvPrime;
    }
    return hash;
}

uint32_t align_up(uint32_t value, uint32_t align) noexcept {
    if (align <= 1u) return value;
    uint32_t rem = value % align;
    return rem == 0u ? value : (value + (align - rem));
}

namespace {

struct ScalarInfo {
    std::string_view name;
    uint32_t size;
    std::string_view kind;
    bool is_integer;
    bool is_api;
};

constexpr std::array<ScalarInfo, 12> kScalars = {{
    {"bool",     1, "BOOL", false, true},
    {"char",     1, "I8",   true,  false},
    {"int8_t",   1, "I8",   true,  true},
    {"uint8_t",  1, "U8",   true,  true},
    {"int16_t",  2, "I16",  true,  true},
    {"uint16_t", 2, "U16",  true,  true},
    {"int32_t",  4, "I32",  true,  true},
    {"uint32_t", 4, "U32",  true,  true},
    {"int64_t",  8, "I64",  true,  true},
    {"uint64_t", 8, "U64",  true,  true},
    {"float",    4, "F32",  false, true},
    {"double",   8, "F64",  false, true},
}};

const ScalarInfo* find_scalar(std::string_view name) noexcept {
    for (const auto& s : kScalars) {
        if (s.name == name) return &s;
    }
    return nullptr;
}

constexpr bool is_ident_start(unsigned char c) noexcept {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
}

constexpr bool is_ident_char(unsigned char c) noexcept {
    return is_ident_start(c) || (c >= '0' && c <= '9');
}

constexpr int locale_rank(unsigned char c) noexcept {
    if (c == '.') return 1;
    if (c == '_') return 2;
    if (c >= '0' && c <= '9') return 10 + static_cast<int>(c - '0');
    if (c >= 'A' && c <= 'Z') return 30 + static_cast<int>(c - 'A');
    if (c >= 'a' && c <= 'z') return 30 + static_cast<int>(c - 'a');
    return 100 + static_cast<int>(c);
}

struct RoleEntry {
    std::string_view key;
    std::string_view macro;
};

constexpr std::array<RoleEntry, 29> kRoleBits = {{
    {"transform2d",          "MQ_ROLE_TRANSFORM2D"},
    {"sprite",               "MQ_ROLE_SPRITE"},
    {"ui_button",            "MQ_ROLE_UI_BUTTON"},
    {"ui_label",             "MQ_ROLE_UI_LABEL"},
    {"camera",               "MQ_ROLE_CAMERA"},
    {"anim_player",          "MQ_ROLE_ANIM_PLAYER"},
    {"particle_emitter",     "MQ_ROLE_PARTICLE"},
    {"nav_agent",            "MQ_ROLE_NAV_AGENT"},
    {"ui_control",           "MQ_ROLE_UI_CONTROL"},
    {"ui_layout",            "MQ_ROLE_UI_LAYOUT"},
    {"ui_progress",          "MQ_ROLE_UI_PROGRESS"},
    {"ui_slider",            "MQ_ROLE_UI_SLIDER"},
    {"ui_check",             "MQ_ROLE_UI_CHECK"},
    {"ui_opacity",           "MQ_ROLE_UI_OPACITY"},
    {"ui_safe_area",         "MQ_ROLE_UI_SAFEAREA"},
    {"ui_scroll",            "MQ_ROLE_UI_SCROLL"},
    {"physics_body",         "MQ_ROLE_PHYSICS_BODY"},
    {"physics_collider",     "MQ_ROLE_PHYSICS_COLLIDER"},
    {"ui_text",              "MQ_ROLE_UI_TEXT"},
    {"ui_canvas",            "MQ_ROLE_UI_CANVAS"},
    {"spine_skeleton",       "MQ_ROLE_SPINE"},
    {"audio_source",         "MQ_ROLE_AUDIO_SOURCE"},
    {"audio_listener",       "MQ_ROLE_AUDIO_LISTENER"},
    {"ui_mask",              "MQ_ROLE_UI_MASK"},
    {"ui_list",              "MQ_ROLE_UI_LIST"},
    {"dragonbones_skeleton", "MQ_ROLE_DRAGONBONES"},
    {"physics_body3d",       "MQ_ROLE_PHYSICS_BODY3D"},
    {"physics_collider3d",   "MQ_ROLE_PHYSICS_COLLIDER3D"},
    {"pbr_material",         "MQ_ROLE_PBR_MATERIAL"},
}};

} // namespace

std::optional<uint32_t> scalar_size(std::string_view name) noexcept {
    if (const auto* s = find_scalar(name)) return s->size;
    return std::nullopt;
}

std::string_view scalar_kind(std::string_view name) noexcept {
    if (const auto* s = find_scalar(name)) return s->kind;
    return {};
}

bool is_scalar(std::string_view name) noexcept {
    return find_scalar(name) != nullptr;
}

bool is_integer_scalar(std::string_view name) noexcept {
    const auto* s = find_scalar(name);
    return s != nullptr && s->is_integer;
}

bool is_api_scalar(std::string_view name) noexcept {
    const auto* s = find_scalar(name);
    return s != nullptr && s->is_api;
}

bool is_c_scalar(std::string_view name) noexcept {
    return is_api_scalar(name);
}

std::string mangle(std::string_view name) {
    std::string out;
    out.resize(name.size());
    for (size_t i = 0; i < name.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(name[i]);
        out[i] = is_ident_char(c) ? static_cast<char>(c) : '_';
    }
    return out;
}

std::string to_upper_ascii(std::string_view s) {
    std::string out;
    out.resize(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        out[i] = (c >= 'a' && c <= 'z') ? static_cast<char>(c - 'a' + 'A') : static_cast<char>(c);
    }
    return out;
}

std::string to_lower_ascii(std::string_view s) {
    std::string out;
    out.resize(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        out[i] = (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : static_cast<char>(c);
    }
    return out;
}

std::string type_id_macro(std::string_view fq_name) {
    std::string out;
    out.reserve(7 + fq_name.size());
    out.append("MQ_TID_");
    for (unsigned char c : fq_name) {
        if (c >= 'a' && c <= 'z') out.push_back(static_cast<char>(c - 'a' + 'A'));
        else if (is_ident_char(c)) out.push_back(static_cast<char>(c));
        else out.push_back('_');
    }
    return out;
}

std::string dot_to_colons(std::string_view fq_name) {
    std::string out;
    out.reserve(fq_name.size() + 4);
    for (char c : fq_name) {
        if (c == '.') out.append("::");
        else out.push_back(c);
    }
    return out;
}

std::string_view trim_ascii(std::string_view s) noexcept {
    size_t b = 0;
    while (b < s.size()) {
        unsigned char c = static_cast<unsigned char>(s[b]);
        if (c != ' ' && c != '\t' && c != '\r' && c != '\n' && c != '\v' && c != '\f') break;
        ++b;
    }
    size_t e = s.size();
    while (e > b) {
        unsigned char c = static_cast<unsigned char>(s[e - 1]);
        if (c != ' ' && c != '\t' && c != '\r' && c != '\n' && c != '\v' && c != '\f') break;
        --e;
    }
    return s.substr(b, e - b);
}

bool is_valid_ident(std::string_view s) noexcept {
    if (s.empty() || !is_ident_start(static_cast<unsigned char>(s[0]))) return false;
    for (size_t i = 1; i < s.size(); ++i) {
        if (!is_ident_char(static_cast<unsigned char>(s[i]))) return false;
    }
    return true;
}

bool is_single_dot_ident(std::string_view s) noexcept {
    size_t dot = s.find('.');
    if (dot == std::string_view::npos) return false;
    if (s.find('.', dot + 1) != std::string_view::npos) return false;
    return is_valid_ident(s.substr(0, dot)) && is_valid_ident(s.substr(dot + 1));
}

bool is_dotted_ident(std::string_view s) noexcept {
    if (s.empty()) return false;
    size_t start = 0;
    while (start <= s.size()) {
        size_t dot = s.find('.', start);
        std::string_view seg = (dot == std::string_view::npos)
            ? s.substr(start)
            : s.substr(start, dot - start);
        if (!is_valid_ident(seg)) return false;
        if (dot == std::string_view::npos) return true;
        start = dot + 1;
    }
    return false;
}

int locale_compare(std::string_view a, std::string_view b) noexcept {
    const size_t n = std::min(a.size(), b.size());
    for (size_t i = 0; i < n; ++i) {
        int ra = locale_rank(static_cast<unsigned char>(a[i]));
        int rb = locale_rank(static_cast<unsigned char>(b[i]));
        if (ra != rb) return ra < rb ? -1 : 1;
    }
    if (a.size() != b.size()) return a.size() < b.size() ? -1 : 1;
    for (size_t i = 0; i < n; ++i) {
        unsigned char ca = static_cast<unsigned char>(a[i]);
        unsigned char cb = static_cast<unsigned char>(b[i]);
        if (ca != cb) {
            bool la = (ca >= 'a' && ca <= 'z');
            bool lb = (cb >= 'a' && cb <= 'z');
            if (la != lb) return la ? -1 : 1;
            return ca < cb ? -1 : 1;
        }
    }
    return 0;
}

std::string_view role_bit(std::string_view role) noexcept {
    for (const auto& r : kRoleBits) {
        if (r.key == role) return r.macro;
    }
    return {};
}

std::string_view json_type_for(std::string_view t) noexcept {
    if (t == "float" || t == "double" ||
        t == "int8_t" || t == "uint8_t" ||
        t == "int16_t" || t == "uint16_t" ||
        t == "int32_t" || t == "uint32_t" ||
        t == "int64_t" || t == "uint64_t") {
        return "number";
    }
    if (t == "bool") return "boolean";
    if (t == "string") return "string";
    if (t == "json") return "object";
    return "string";
}

std::string control_sym(std::string_view method) {
    std::string out;
    out.reserve(11 + method.size());
    out.append("mq_control_");
    for (unsigned char c : method) {
        bool alnum = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
        out.push_back(alnum ? static_cast<char>(c) : '_');
    }
    return out;
}

std::string format_js_number(double v) {
    if (std::isnan(v)) return "null";
    if (std::isinf(v)) return "null";
    if (v == 0.0) return "0";

    // Fast path for safe integers (<= 2^53 - 1).
    constexpr double kMaxSafe = 9007199254740991.0;
    if (std::abs(v) <= kMaxSafe && std::trunc(v) == v) {
        char buf[32];
        auto [ptr, ec] = std::to_chars(buf, buf + sizeof(buf), static_cast<int64_t>(v));
        if (ec == std::errc{}) return std::string(buf, ptr);
    }

    // Use C++23 shortest round-trip scientific representation to extract exact decimal digits + exponent,
    // then format strictly per ECMAScript Number::toString rules (Section 6.1.6.1.20).
    bool neg = v < 0.0;
    double av = neg ? -v : v;

    char buf[64];
    auto [end, ec] = std::to_chars(buf, buf + sizeof(buf), av, std::chars_format::scientific);
    if (ec != std::errc{}) return "0";

    std::string_view sci(buf, static_cast<size_t>(end - buf));
    size_t epos = sci.find('e');
    if (epos == std::string_view::npos) epos = sci.find('E');

    std::string digits;
    digits.reserve(24);
    for (size_t i = 0; i < (epos == std::string_view::npos ? sci.size() : epos); ++i) {
        if (sci[i] != '.') digits.push_back(sci[i]);
    }
    // Strip trailing zeros from significant digits.
    while (digits.size() > 1 && digits.back() == '0') digits.pop_back();

    int exp = 0;
    if (epos != std::string_view::npos) {
        std::string_view es = sci.substr(epos + 1);
        if (!es.empty() && es[0] == '+') es.remove_prefix(1);
        std::from_chars(es.data(), es.data() + es.size(), exp);
    }

    const int k = static_cast<int>(digits.size());
    const int n = exp + 1; // value = 0.<digits> * 10^n

    std::string out;
    out.reserve(32);
    if (neg) out.push_back('-');

    if (k <= n && n <= 21) {
        out.append(digits);
        out.append(static_cast<size_t>(n - k), '0');
    } else if (0 < n && n <= 21) {
        out.append(digits.data(), static_cast<size_t>(n));
        out.push_back('.');
        out.append(digits.data() + n, static_cast<size_t>(k - n));
    } else if (-6 < n && n <= 0) {
        out.append("0.");
        out.append(static_cast<size_t>(-n), '0');
        out.append(digits);
    } else {
        out.push_back(digits[0]);
        if (k > 1) {
            out.push_back('.');
            out.append(digits.data() + 1, static_cast<size_t>(k - 1));
        }
        out.push_back('e');
        int e = n - 1;
        out.push_back(e >= 0 ? '+' : '-');
        char ebuf[16];
        auto [eptr, eec] = std::to_chars(ebuf, ebuf + sizeof(ebuf), e >= 0 ? e : -e);
        if (eec == std::errc{}) out.append(ebuf, static_cast<size_t>(eptr - ebuf));
    }
    return out;
}

} // namespace maque::codegen
