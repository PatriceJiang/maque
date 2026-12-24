#include "maque/codegen/yaml.hpp"

#include "maque/codegen/common.hpp"

#include <charconv>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <utility>

namespace maque::codegen {

// ---------------------------------------------------------------------------
// YamlValue methods
// ---------------------------------------------------------------------------

const YamlValue* YamlValue::find(std::string_view key) const noexcept {
    if (!is_map()) return nullptr;
    for (const auto& [k, v] : as_map()) {
        if (k == key) return &v;
    }
    return nullptr;
}

YamlValue* YamlValue::find(std::string_view key) noexcept {
    if (!is_map()) return nullptr;
    for (auto& [k, v] : as_map()) {
        if (k == key) return &v;
    }
    return nullptr;
}

std::string YamlValue::to_string_js() const {
    switch (kind()) {
        case Kind::Null:   return "null";
        case Kind::Bool:   return as_bool() ? "true" : "false";
        case Kind::Int:    return std::to_string(as_int());
        case Kind::Float:  return format_js_number(as_float());
        case Kind::String: return as_string();
        case Kind::Seq: {
            std::string out;
            const auto& seq = as_seq();
            for (size_t i = 0; i < seq.size(); ++i) {
                if (i > 0) out.push_back(',');
                if (!seq[i].is_null()) out.append(seq[i].to_string_js());
            }
            return out;
        }
        case Kind::Map:
            return "[object Object]";
    }
    return {};
}

bool YamlValue::to_bool_js() const noexcept {
    switch (kind()) {
        case Kind::Null:   return false;
        case Kind::Bool:   return as_bool();
        case Kind::Int:    return as_int() != 0;
        case Kind::Float:  return as_float() != 0.0 && !std::isnan(as_float());
        case Kind::String: return !as_string().empty();
        case Kind::Seq:
        case Kind::Map:    return true;
    }
    return false;
}

Result<int64_t> YamlValue::to_int64_js() const {
    switch (kind()) {
        case Kind::Int:   return as_int();
        case Kind::Float: return static_cast<int64_t>(as_float());
        case Kind::Bool:  return as_bool() ? 1 : 0;
        case Kind::Null:  return 0;
        case Kind::String: {
            std::string_view sv = trim_ascii(as_string());
            if (sv.empty()) return 0;
            int base = 10;
            bool neg = false;
            if (sv.front() == '+') sv.remove_prefix(1);
            else if (sv.front() == '-') { neg = true; sv.remove_prefix(1); }
            if (sv.size() > 2 && sv[0] == '0' && (sv[1] == 'x' || sv[1] == 'X')) {
                base = 16;
                sv.remove_prefix(2);
            }
            int64_t val = 0;
            auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), val, base);
            if (ec == std::errc{} && ptr == sv.data() + sv.size()) {
                return neg ? -val : val;
            }
            // Fall back to double parse for values like "1.0"
            std::string tmp(as_string());
            char* end = nullptr;
            double d = std::strtod(tmp.c_str(), &end);
            if (end && trim_ascii(end).empty() && std::isfinite(d)) {
                return static_cast<int64_t>(d);
            }
            return make_err("cannot convert \"" + as_string() + "\" to integer");
        }
        default:
            return make_err("cannot convert collection to integer");
    }
}

// ---------------------------------------------------------------------------
// Unquoted type value repair (mirrors parser.js repairUnquotedTypeValues)
// ---------------------------------------------------------------------------

std::string repair_unquoted_type_values(std::string_view text) {
    struct Edit { size_t start; size_t end; std::string replacement; };
    std::vector<Edit> edits;

    const size_t n = text.size();
    for (size_t i = 0; i + 5 <= n; ++i) {
        if (text[i] != 't') continue;
        if (text.substr(i, 5) != "type:") continue;
        if (i > 0) {
            unsigned char prev = static_cast<unsigned char>(text[i - 1]);
            bool boundary = (prev == ' ' || prev == '\t' || prev == '\n' || prev == '\r' ||
                             prev == ',' || prev == '{');
            if (!boundary) continue;
        }
        size_t start = i + 5;
        while (start < n && (text[start] == ' ' || text[start] == '\t')) ++start;
        if (start >= n) continue;
        char first = text[start];
        if (first == '"' || first == '\'' || first == '\n' || first == '\r') continue;

        size_t j = start;
        int angle = 0;
        int bracket = 0;
        while (j < n) {
            char c = text[j];
            if (c == '\n' || c == '\r') break;
            if (c == '<') ++angle;
            else if (c == '>') --angle;
            else if (c == '[') ++bracket;
            else if (c == ']') --bracket;
            else if ((c == ',' || c == '}') && angle <= 0 && bracket <= 0) break;
            ++j;
        }
        size_t end = j;
        while (end > start && (text[end - 1] == ' ' || text[end - 1] == '\t')) --end;
        if (end > start) {
            std::string rep;
            rep.reserve((end - start) + 2);
            rep.push_back('"');
            rep.append(text.data() + start, end - start);
            rep.push_back('"');
            edits.push_back({start, j, std::move(rep)});
        }
        i = j;
    }

    if (edits.empty()) return std::string(text);

    std::string out;
    out.reserve(n + edits.size() * 2);
    size_t cursor = 0;
    for (const auto& e : edits) {
        out.append(text.data() + cursor, e.start - cursor);
        out.append(e.replacement);
        cursor = e.end;
    }
    out.append(text.data() + cursor, n - cursor);
    return out;
}

// ---------------------------------------------------------------------------
// Zero-dependency YAML 1.2 Core Schema recursive-descent parser
// ---------------------------------------------------------------------------

namespace {

void append_utf8(std::string& out, uint32_t cp) {
    if (cp <= 0x7Fu) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFu) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0x10FFFFu) {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

void map_insert_or_assign(YamlValue::Map& m, std::string key, YamlValue val) {
    for (auto& [k, v] : m) {
        if (k == key) {
            v = std::move(val);
            return;
        }
    }
    m.emplace_back(std::move(key), std::move(val));
}

// Resolve a plain (unquoted) YAML 1.2 Core Schema scalar.
YamlValue resolve_plain_scalar(std::string_view raw) {
    std::string_view s = trim_ascii(raw);
    if (s.empty() || s == "null" || s == "Null" || s == "NULL" || s == "~") {
        return YamlValue::make_null();
    }
    if (s == "true" || s == "True" || s == "TRUE") {
        return YamlValue::make_bool(true);
    }
    if (s == "false" || s == "False" || s == "FALSE") {
        return YamlValue::make_bool(false);
    }
    if (s == ".inf" || s == ".Inf" || s == ".INF" || s == "+.inf" || s == "+.Inf" || s == "+.INF") {
        return YamlValue::make_float(std::numeric_limits<double>::infinity());
    }
    if (s == "-.inf" || s == "-.Inf" || s == "-.INF") {
        return YamlValue::make_float(-std::numeric_limits<double>::infinity());
    }
    if (s == ".nan" || s == ".NaN" || s == ".NAN") {
        return YamlValue::make_float(std::numeric_limits<double>::quiet_NaN());
    }

    // Fast rejection: numbers must start with digit, +, -, or .
    char c0 = s[0];
    if ((c0 >= '0' && c0 <= '9') || c0 == '+' || c0 == '-' || c0 == '.') {
        // Hex: 0x[0-9a-fA-F]+ (YAML 1.2 Core Schema)
        if (s.size() > 2 && s[0] == '0' && s[1] == 'x') {
            uint64_t uv = 0;
            auto [ptr, ec] = std::from_chars(s.data() + 2, s.data() + s.size(), uv, 16);
            if (ec == std::errc{} && ptr == s.data() + s.size()) {
                if (uv <= static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
                    return YamlValue::make_int(static_cast<int64_t>(uv));
                }
                return YamlValue::make_float(static_cast<double>(uv));
            }
        }
        // Octal: 0o[0-7]+ (YAML 1.2 Core Schema)
        if (s.size() > 2 && s[0] == '0' && s[1] == 'o') {
            uint64_t uv = 0;
            auto [ptr, ec] = std::from_chars(s.data() + 2, s.data() + s.size(), uv, 8);
            if (ec == std::errc{} && ptr == s.data() + s.size()) {
                if (uv <= static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
                    return YamlValue::make_int(static_cast<int64_t>(uv));
                }
                return YamlValue::make_float(static_cast<double>(uv));
            }
        }

        // Decimal integer: [-+]?[0-9]+
        {
            std::string_view p = s;
            bool neg = false;
            if (p[0] == '+') p.remove_prefix(1);
            else if (p[0] == '-') { neg = true; p.remove_prefix(1); }
            if (!p.empty()) {
                bool all_digits = true;
                for (char c : p) {
                    if (c < '0' || c > '9') { all_digits = false; break; }
                }
                if (all_digits) {
                    int64_t iv = 0;
                    auto [ptr, ec] = std::from_chars(s.data() + (s[0] == '+' ? 1 : 0), s.data() + s.size(), iv, 10);
                    if (ec == std::errc{} && ptr == s.data() + s.size()) {
                        return YamlValue::make_int(iv);
                    }
                    // Overflow int64 -> parse as double
                    std::string tmp(s);
                    char* end = nullptr;
                    double dv = std::strtod(tmp.c_str(), &end);
                    if (end == tmp.c_str() + tmp.size()) {
                        return YamlValue::make_float(neg && dv > 0 ? -dv : dv);
                    }
                }
            }
        }

        // Decimal float: [-+]?(\.[0-9]+|[0-9]+(\.[0-9]*)?)([eE][-+]?[0-9]+)?
        {
            size_t i = 0;
            if (s[i] == '+' || s[i] == '-') ++i;
            bool has_int = false;
            bool has_frac = false;
            bool has_dot = false;
            bool has_exp = false;
            while (i < s.size() && s[i] >= '0' && s[i] <= '9') { has_int = true; ++i; }
            if (i < s.size() && s[i] == '.') {
                has_dot = true;
                ++i;
                while (i < s.size() && s[i] >= '0' && s[i] <= '9') { has_frac = true; ++i; }
            }
            if ((has_int || has_frac) && i < s.size() && (s[i] == 'e' || s[i] == 'E')) {
                has_exp = true;
                ++i;
                if (i < s.size() && (s[i] == '+' || s[i] == '-')) ++i;
                size_t ed_start = i;
                while (i < s.size() && s[i] >= '0' && s[i] <= '9') ++i;
                if (i == ed_start) has_exp = false; // invalid exponent -> string
            }
            if (i == s.size() && (has_int || has_frac) && (has_dot || has_exp)) {
                double dv = 0.0;
                const char* start = s.data() + (s[0] == '+' ? 1 : 0);
                auto [ptr, ec] = std::from_chars(start, s.data() + s.size(), dv);
                if (ec == std::errc{} && ptr == s.data() + s.size()) {
                    return YamlValue::make_float(dv);
                }
            }
        }
    }

    return YamlValue::make_string(std::string(s));
}

class YamlParser {
public:
    explicit YamlParser(std::string_view input) : src_(input) {
        // Strip UTF-8 BOM if present.
        if (src_.size() >= 3 &&
            static_cast<unsigned char>(src_[0]) == 0xEF &&
            static_cast<unsigned char>(src_[1]) == 0xBB &&
            static_cast<unsigned char>(src_[2]) == 0xBF) {
            pos_ = 3;
        }
    }

    Result<YamlValue> parse() {
        skip_empty_and_comments();
        if (eof()) return YamlValue::make_null();

        // Optional document start marker `---`
        if (col_ == 0 && match_doc_marker("---")) {
            skip_to_next_line();
            skip_empty_and_comments();
            if (eof()) return YamlValue::make_null();
        }
        if (col_ == 0 && match_doc_marker("...")) {
            return YamlValue::make_null();
        }

        YamlValue root = parse_block_node(col_);
        if (has_error()) return make_err(error_);
        skip_empty_and_comments();
        if (col_ == 0 && match_doc_marker("...")) {
            skip_to_next_line();
            skip_empty_and_comments();
        }
        if (!eof()) {
            error("unexpected trailing content in YAML document");
        }
        if (has_error()) return make_err(error_);
        return root;
    }

private:
    std::string_view src_;
    size_t pos_ = 0;
    int line_ = 1;
    int col_ = 0;
    std::string error_;

    bool has_error() const noexcept { return !error_.empty(); }

    void error(const std::string& msg) {
        if (error_.empty()) {
            error_ = "line " + std::to_string(line_) + ", col " + std::to_string(col_ + 1) + ": " + msg;
        }
        pos_ = src_.size(); // halt all further scanning immediately
    }

    bool eof() const noexcept { return pos_ >= src_.size(); }
    char peek(size_t off = 0) const noexcept {
        return (pos_ + off < src_.size()) ? src_[pos_ + off] : '\0';
    }

    bool is_eol(char c) const noexcept { return c == '\n' || c == '\r' || c == '\0'; }
    bool is_blank(char c) const noexcept { return c == ' ' || c == '\t'; }
    bool is_blank_or_eol(char c) const noexcept { return is_blank(c) || is_eol(c); }

    char advance() noexcept {
        if (pos_ >= src_.size()) return '\0';
        char c = src_[pos_++];
        if (c == '\r') {
            if (pos_ < src_.size() && src_[pos_] == '\n') ++pos_;
            ++line_;
            col_ = 0;
            return '\n';
        }
        if (c == '\n') {
            ++line_;
            col_ = 0;
            return '\n';
        }
        ++col_;
        return c;
    }

    void skip_blanks() noexcept {
        while (!eof() && is_blank(peek())) advance();
    }

    void skip_to_next_line() noexcept {
        while (!eof() && !is_eol(peek())) advance();
        if (!eof()) advance(); // consume newline
    }

    void skip_comment_and_eol() {
        skip_blanks();
        if (peek() == '#') {
            while (!eof() && !is_eol(peek())) advance();
        }
        if (!eof() && is_eol(peek())) advance();
    }

    bool match_doc_marker(std::string_view marker) const noexcept {
        if (pos_ + marker.size() > src_.size()) return false;
        if (src_.substr(pos_, marker.size()) != marker) return false;
        char next = peek(marker.size());
        return is_blank_or_eol(next);
    }

    // Advances across blank lines and full-line comments, stopping at the first non-blank char
    // of the next content line (with col_ == that line's indentation).
    void skip_empty_and_comments() noexcept {
        while (!eof()) {
            size_t line_start = pos_;
            int saved_line = line_;
            int saved_col = col_;
            skip_blanks();
            if (eof()) return;
            char c = peek();
            if (c == '#') {
                skip_to_next_line();
                continue;
            }
            if (is_eol(c)) {
                advance();
                continue;
            }
            (void)line_start;
            (void)saved_line;
            (void)saved_col;
            return;
        }
    }

    // Same as skip_empty_and_comments, used inside flow collections (also eats inline spaces).
    void skip_flow_ws() noexcept {
        while (!eof()) {
            char c = peek();
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                advance();
            } else if (c == '#') {
                while (!eof() && !is_eol(peek())) advance();
            } else {
                break;
            }
        }
    }

    bool is_seq_dash_here() const noexcept {
        return peek() == '-' && is_blank_or_eol(peek(1));
    }

    // Peek ahead on the current line to see if it starts a block mapping entry (`key: ...`).
    bool line_looks_like_mapping() const noexcept {
        size_t i = pos_;
        const size_t n = src_.size();
        if (i >= n) return false;

        if (src_[i] == '"') {
            ++i;
            while (i < n && src_[i] != '\n' && src_[i] != '\r') {
                if (src_[i] == '\\') { i += 2; continue; }
                if (src_[i] == '"') { ++i; break; }
                ++i;
            }
            while (i < n && (src_[i] == ' ' || src_[i] == '\t')) ++i;
            if (i < n && src_[i] == ':') {
                char after = (i + 1 < n) ? src_[i + 1] : '\0';
                return after == ' ' || after == '\t' || after == '\n' || after == '\r' || after == '\0';
            }
            return false;
        }

        if (src_[i] == '\'') {
            ++i;
            while (i < n && src_[i] != '\n' && src_[i] != '\r') {
                if (src_[i] == '\'') {
                    if (i + 1 < n && src_[i + 1] == '\'') { i += 2; continue; }
                    ++i;
                    break;
                }
                ++i;
            }
            while (i < n && (src_[i] == ' ' || src_[i] == '\t')) ++i;
            if (i < n && src_[i] == ':') {
                char after = (i + 1 < n) ? src_[i + 1] : '\0';
                return after == ' ' || after == '\t' || after == '\n' || after == '\r' || after == '\0';
            }
            return false;
        }

        if (src_[i] == '{' || src_[i] == '[' || src_[i] == '|' || src_[i] == '>') {
            return false;
        }

        while (i < n && src_[i] != '\n' && src_[i] != '\r') {
            char c = src_[i];
            if (c == '#' && i > pos_ && (src_[i - 1] == ' ' || src_[i - 1] == '\t')) {
                return false;
            }
            if (c == ':') {
                char after = (i + 1 < n) ? src_[i + 1] : '\0';
                if (after == ' ' || after == '\t' || after == '\n' || after == '\r' || after == '\0') {
                    return true;
                }
            }
            ++i;
        }
        return false;
    }

    YamlValue parse_block_node(int indent) {
        char c = peek();
        if (c == '{') {
            YamlValue v = parse_flow_map();
            skip_comment_and_eol();
            return v;
        }
        if (c == '[') {
            YamlValue v = parse_flow_seq();
            skip_comment_and_eol();
            return v;
        }
        if (is_seq_dash_here()) {
            return parse_block_seq(indent);
        }
        if (line_looks_like_mapping()) {
            return parse_block_map(indent);
        }
        return parse_block_scalar_value(indent);
    }

    YamlValue parse_block_seq(int seq_indent) {
        YamlValue::Seq seq;
        while (true) {
            skip_empty_and_comments();
            if (eof() || has_error()) break;
            if (col_ == 0 && (match_doc_marker("...") || match_doc_marker("---"))) break;
            if (col_ < seq_indent) break;
            if (col_ > seq_indent) {
                error("unexpected indentation in block sequence");
                break;
            }
            if (!is_seq_dash_here()) break;

            advance(); // consume '-'
            skip_blanks();

            char c = peek();
            if (c == '#' || is_eol(c)) {
                // Value is on subsequent indented line(s), or null.
                skip_comment_and_eol();
                skip_empty_and_comments();
                if (!eof() && col_ > seq_indent &&
                    !(col_ == 0 && (match_doc_marker("...") || match_doc_marker("---")))) {
                    seq.push_back(parse_block_node(col_));
                } else {
                    seq.push_back(YamlValue::make_null());
                }
            } else if (c == '{') {
                seq.push_back(parse_flow_map());
                skip_comment_and_eol();
            } else if (c == '[') {
                seq.push_back(parse_flow_seq());
                skip_comment_and_eol();
            } else if (c == '|' || c == '>') {
                seq.push_back(parse_block_text(seq_indent));
            } else if (is_seq_dash_here()) {
                seq.push_back(parse_block_seq(col_));
            } else if (line_looks_like_mapping()) {
                seq.push_back(parse_block_map(col_));
            } else {
                seq.push_back(parse_block_scalar_value(seq_indent));
            }
        }
        return YamlValue::make_seq(std::move(seq));
    }

    std::string parse_block_map_key() {
        char c = peek();
        if (c == '"') {
            std::string k = parse_double_quoted();
            skip_blanks();
            if (!has_error() && peek() != ':') error("expected ':' after double-quoted mapping key");
            return k;
        }
        if (c == '\'') {
            std::string k = parse_single_quoted();
            skip_blanks();
            if (!has_error() && peek() != ':') error("expected ':' after single-quoted mapping key");
            return k;
        }
        size_t start = pos_;
        while (!eof() && !is_eol(peek())) {
            if (peek() == ':' && is_blank_or_eol(peek(1))) {
                std::string_view raw = trim_ascii(src_.substr(start, pos_ - start));
                return std::string(raw);
            }
            advance();
        }
        error("expected ':' in block mapping");
        return {};
    }

    YamlValue parse_block_map(int map_indent) {
        YamlValue::Map map;
        bool first = true;
        while (true) {
            if (!first) {
                skip_empty_and_comments();
                if (eof() || has_error()) break;
                if (col_ == 0 && (match_doc_marker("...") || match_doc_marker("---"))) break;
                if (col_ < map_indent) break;
                if (col_ > map_indent) {
                    error("unexpected indentation in block mapping");
                    break;
                }
                if (is_seq_dash_here()) break;
            }
            first = false;

            std::string key = parse_block_map_key();
            if (has_error()) break;
            if (peek() != ':') { error("expected ':' after mapping key"); break; }
            advance(); // consume ':'
            skip_blanks();

            YamlValue val;
            char c = peek();
            if (c == '#' || is_eol(c)) {
                skip_comment_and_eol();
                skip_empty_and_comments();
                if (!eof() && !(col_ == 0 && (match_doc_marker("...") || match_doc_marker("---")))) {
                    if (col_ > map_indent) {
                        val = parse_block_node(col_);
                    } else if (col_ == map_indent && is_seq_dash_here()) {
                        // YAML allows block sequence at same indent as parent mapping key.
                        val = parse_block_seq(col_);
                    } else {
                        val = YamlValue::make_null();
                    }
                } else {
                    val = YamlValue::make_null();
                }
            } else if (c == '{') {
                val = parse_flow_map();
                skip_comment_and_eol();
            } else if (c == '[') {
                val = parse_flow_seq();
                skip_comment_and_eol();
            } else if (c == '|' || c == '>') {
                val = parse_block_text(map_indent);
            } else {
                val = parse_block_scalar_value(map_indent);
            }

            map_insert_or_assign(map, std::move(key), std::move(val));
        }
        return YamlValue::make_map(std::move(map));
    }

    YamlValue parse_block_scalar_value(int parent_indent) {
        char c = peek();
        if (c == '"') {
            std::string s = parse_double_quoted();
            skip_comment_and_eol();
            return YamlValue::make_string(std::move(s));
        }
        if (c == '\'') {
            std::string s = parse_single_quoted();
            skip_comment_and_eol();
            return YamlValue::make_string(std::move(s));
        }
        if (c == '|' || c == '>') {
            return parse_block_text(parent_indent);
        }

        // Zero-allocation fast path for single-line plain scalars (99.9% of schema fields).
        auto scan_plain_line = [&]() -> std::string_view {
            size_t start = pos_;
            while (!eof() && !is_eol(peek())) {
                if (peek() == '#' && pos_ > start && is_blank(src_[pos_ - 1])) {
                    break;
                }
                advance();
            }
            std::string_view part = trim_ascii(src_.substr(start, pos_ - start));
            skip_comment_and_eol();
            return part;
        };

        std::string_view first_line = scan_plain_line();
        std::string accum;
        bool multiline = false;

        // Check for multiline plain scalar continuation (indented strictly deeper than parent_indent,
        // and not starting a new mapping or sequence).
        while (true) {
            size_t save_pos = pos_;
            int save_line = line_;
            int save_col = col_;
            int blank_lines = 0;

            while (!eof()) {
                skip_blanks();
                if (eof()) break;
                if (peek() == '#') {
                    // Comment terminates plain multiline scalar.
                    pos_ = save_pos; line_ = save_line; col_ = save_col;
                    return resolve_plain_scalar(multiline ? std::string_view(accum) : first_line);
                }
                if (is_eol(peek())) {
                    advance();
                    ++blank_lines;
                    continue;
                }
                break;
            }
            if (eof() || col_ <= parent_indent || is_seq_dash_here() || line_looks_like_mapping() ||
                (col_ == 0 && (match_doc_marker("...") || match_doc_marker("---")))) {
                pos_ = save_pos; line_ = save_line; col_ = save_col;
                break;
            }
            if (!multiline) {
                accum.assign(first_line.data(), first_line.size());
                multiline = true;
            }
            if (blank_lines > 0) {
                accum.append(static_cast<size_t>(blank_lines), '\n');
            }
            std::string_view next_part = scan_plain_line();
            if (!accum.empty() && !next_part.empty() && blank_lines == 0) accum.push_back(' ');
            accum.append(next_part.data(), next_part.size());
        }

        return resolve_plain_scalar(multiline ? std::string_view(accum) : first_line);
    }

    // Block literal (`|`) or folded (`>`) scalar with chomping (`-`/`+`/clip) and optional indent digit.
    YamlValue parse_block_text(int parent_indent) {
        char style = advance(); // '|' or '>'
        enum class Chomp { Clip, Strip, Keep } chomp = Chomp::Clip;
        int explicit_indent = 0;

        for (int k = 0; k < 2; ++k) {
            char c = peek();
            if (c == '-') { chomp = Chomp::Strip; advance(); }
            else if (c == '+') { chomp = Chomp::Keep; advance(); }
            else if (c >= '1' && c <= '9') { explicit_indent = c - '0'; advance(); }
            else break;
        }
        skip_blanks();
        if (peek() == '#') {
            while (!eof() && !is_eol(peek())) advance();
        }
        if (!eof() && !is_eol(peek())) {
            error("unexpected character in block scalar header");
            return YamlValue::make_null();
        }
        if (!eof()) advance(); // consume header newline

        struct RawLine {
            int indent;
            std::string_view text; // after leading spaces
            bool blank;
        };
        std::vector<RawLine> lines;
        int content_indent = explicit_indent > 0 ? (parent_indent + explicit_indent) : -1;

        while (!eof()) {
            size_t line_start = pos_;
            int saved_line = line_;
            int saved_col = col_;

            int spaces = 0;
            while (!eof() && peek() == ' ') { advance(); ++spaces; }
            if (eof() || is_eol(peek())) {
                lines.push_back({spaces, {}, true});
                if (!eof()) advance();
                continue;
            }

            if (content_indent < 0) {
                if (spaces <= parent_indent) {
                    pos_ = line_start; line_ = saved_line; col_ = saved_col;
                    break;
                }
                content_indent = spaces;
            } else if (spaces < content_indent) {
                pos_ = line_start; line_ = saved_line; col_ = saved_col;
                break;
            }

            // Rewind to content_indent so extra leading spaces remain part of content.
            size_t content_start = line_start + static_cast<size_t>(content_indent);
            while (!eof() && !is_eol(peek())) advance();
            size_t content_end = pos_;
            lines.push_back({spaces, src_.substr(content_start, content_end - content_start), false});
            if (!eof()) advance();
        }

        // Count trailing blank lines.
        size_t trailing_blanks = 0;
        while (!lines.empty() && lines.back().blank) {
            lines.pop_back();
            ++trailing_blanks;
        }

        std::string out;
        if (lines.empty()) {
            if (chomp == Chomp::Keep) {
                out.append(trailing_blanks, '\n');
            }
            return YamlValue::make_string(std::move(out));
        }

        if (style == '|') {
            for (size_t i = 0; i < lines.size(); ++i) {
                if (i > 0) out.push_back('\n');
                if (!lines[i].blank) {
                    out.append(lines[i].text.data(), lines[i].text.size());
                } else if (content_indent >= 0 && lines[i].indent > content_indent) {
                    out.append(static_cast<size_t>(lines[i].indent - content_indent), ' ');
                }
            }
        } else {
            // Folded (`>`)
            bool prev_more_indented = false;
            size_t pending_blanks = 0;
            for (size_t i = 0; i < lines.size(); ++i) {
                if (lines[i].blank) {
                    ++pending_blanks;
                    continue;
                }
                bool more_indented = lines[i].indent > content_indent;
                if (i > 0) {
                    if (pending_blanks > 0) {
                        out.append(pending_blanks, '\n');
                        if (prev_more_indented || more_indented) out.push_back('\n');
                    } else if (prev_more_indented || more_indented) {
                        out.push_back('\n');
                    } else {
                        out.push_back(' ');
                    }
                }
                pending_blanks = 0;
                out.append(lines[i].text.data(), lines[i].text.size());
                prev_more_indented = more_indented;
            }
        }

        if (chomp == Chomp::Clip) {
            out.push_back('\n');
        } else if (chomp == Chomp::Keep) {
            out.push_back('\n');
            out.append(trailing_blanks, '\n');
        }
        return YamlValue::make_string(std::move(out));
    }

    // -----------------------------------------------------------------------
    // Quoted strings
    // -----------------------------------------------------------------------

    uint32_t parse_hex_digits(int count) {
        uint32_t v = 0;
        for (int i = 0; i < count; ++i) {
            char c = advance();
            v <<= 4;
            if (c >= '0' && c <= '9') v |= static_cast<uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') v |= static_cast<uint32_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= static_cast<uint32_t>(c - 'A' + 10);
            else { error("invalid hex escape in double-quoted string"); return 0; }
        }
        return v;
    }

    std::string parse_double_quoted() {
        advance(); // consume '"'
        std::string out;
        while (!eof()) {
            char c = peek();
            if (c == '"') {
                advance();
                return out;
            }
            if (c == '\\') {
                advance();
                if (eof()) { error("unterminated escape in double-quoted string"); return {}; }
                char e = advance();
                switch (e) {
                    case '"':  out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/':  out.push_back('/'); break;
                    case '0':  out.push_back('\0'); break;
                    case 'a':  out.push_back('\a'); break;
                    case 'b':  out.push_back('\b'); break;
                    case 't':
                    case '\t': out.push_back('\t'); break;
                    case 'n':  out.push_back('\n'); break;
                    case 'v':  out.push_back('\v'); break;
                    case 'f':  out.push_back('\f'); break;
                    case 'r':  out.push_back('\r'); break;
                    case 'e':  out.push_back('\x1B'); break;
                    case ' ':  out.push_back(' '); break;
                    case 'N':  append_utf8(out, 0x85); break;
                    case '_':  append_utf8(out, 0xA0); break;
                    case 'L':  append_utf8(out, 0x2028); break;
                    case 'P':  append_utf8(out, 0x2029); break;
                    case 'x':  append_utf8(out, parse_hex_digits(2)); break;
                    case 'u': {
                        uint32_t cp = parse_hex_digits(4);
                        if (cp >= 0xD800u && cp <= 0xDBFFu && peek() == '\\' && peek(1) == 'u') {
                            advance(); advance();
                            uint32_t lo = parse_hex_digits(4);
                            cp = 0x10000u + (((cp - 0xD800u) << 10) | (lo - 0xDC00u));
                        }
                        append_utf8(out, cp);
                        break;
                    }
                    case 'U':  append_utf8(out, parse_hex_digits(8)); break;
                    case '\n':
                        // Escaped line break: skip leading whitespace on next line.
                        while (!eof() && is_blank(peek())) advance();
                        break;
                    default:
                        error(std::string("unknown escape sequence \\") + e);
                        return {};
                }
            } else if (is_eol(c)) {
                // YAML double-quoted line folding.
                while (!out.empty() && (out.back() == ' ' || out.back() == '\t')) out.pop_back();
                int newlines = 0;
                while (!eof() && (is_eol(peek()) || is_blank(peek()))) {
                    if (is_eol(peek())) { advance(); ++newlines; }
                    else advance();
                }
                if (newlines == 1) out.push_back(' ');
                else out.append(static_cast<size_t>(newlines - 1), '\n');
            } else {
                out.push_back(advance());
            }
        }
        error("unterminated double-quoted string");
        return {};
    }

    std::string parse_single_quoted() {
        advance(); // consume '\''
        std::string out;
        while (!eof()) {
            char c = peek();
            if (c == '\'') {
                advance();
                if (peek() == '\'') {
                    advance();
                    out.push_back('\'');
                } else {
                    return out;
                }
            } else if (is_eol(c)) {
                while (!out.empty() && (out.back() == ' ' || out.back() == '\t')) out.pop_back();
                int newlines = 0;
                while (!eof() && (is_eol(peek()) || is_blank(peek()))) {
                    if (is_eol(peek())) { advance(); ++newlines; }
                    else advance();
                }
                if (newlines == 1) out.push_back(' ');
                else out.append(static_cast<size_t>(newlines - 1), '\n');
            } else {
                out.push_back(advance());
            }
        }
        error("unterminated single-quoted string");
        return {};
    }

    // -----------------------------------------------------------------------
    // Flow collections (`{ ... }`, `[ ... ]`)
    // -----------------------------------------------------------------------

    static bool is_flow_indicator(char c) noexcept {
        return c == ',' || c == '[' || c == ']' || c == '{' || c == '}';
    }

    YamlValue parse_flow_seq() {
        advance(); // consume '['
        YamlValue::Seq seq;
        while (true) {
            skip_flow_ws();
            if (has_error()) return YamlValue::make_null();
            if (eof()) { error("unterminated flow sequence '['"); return YamlValue::make_null(); }
            if (peek() == ']') {
                advance();
                return YamlValue::make_seq(std::move(seq));
            }
            seq.push_back(parse_flow_value());
            if (has_error()) return YamlValue::make_null();
            skip_flow_ws();
            if (eof()) { error("unterminated flow sequence '['"); return YamlValue::make_null(); }
            if (peek() == ',') {
                advance();
            } else if (peek() == ']') {
                advance();
                return YamlValue::make_seq(std::move(seq));
            } else {
                error("expected ',' or ']' in flow sequence");
                return YamlValue::make_null();
            }
        }
    }

    YamlValue parse_flow_map() {
        advance(); // consume '{'
        YamlValue::Map map;
        map.reserve(4);
        while (true) {
            skip_flow_ws();
            if (has_error()) return YamlValue::make_null();
            if (eof()) { error("unterminated flow mapping '{'"); return YamlValue::make_null(); }
            if (peek() == '}') {
                advance();
                return YamlValue::make_map(std::move(map));
            }

            std::string key;
            bool quoted_key = false;
            if (peek() == '"') {
                key = parse_double_quoted();
                quoted_key = true;
            } else if (peek() == '\'') {
                key = parse_single_quoted();
                quoted_key = true;
            } else {
                key = parse_flow_plain_key();
            }
            if (has_error()) return YamlValue::make_null();

            skip_flow_ws();
            YamlValue val = YamlValue::make_null();
            if (peek() == ':') {
                char after = peek(1);
                if (quoted_key || is_blank_or_eol(after) || is_flow_indicator(after)) {
                    advance(); // consume ':'
                    skip_flow_ws();
                    if (!eof() && peek() != ',' && peek() != '}') {
                        val = parse_flow_value();
                        if (has_error()) return YamlValue::make_null();
                    }
                } else {
                    error("expected whitespace after ':' in flow mapping");
                    return YamlValue::make_null();
                }
            } else if (peek() != ',' && peek() != '}') {
                error("expected ':', ',' or '}' in flow mapping");
                return YamlValue::make_null();
            }

            map_insert_or_assign(map, std::move(key), std::move(val));

            skip_flow_ws();
            if (eof()) { error("unterminated flow mapping '{'"); return YamlValue::make_null(); }
            if (peek() == ',') {
                advance();
            } else if (peek() == '}') {
                advance();
                return YamlValue::make_map(std::move(map));
            } else {
                error("expected ',' or '}' in flow mapping");
                return YamlValue::make_null();
            }
        }
    }

    std::string parse_flow_plain_key() {
        size_t start = pos_;
        while (!eof()) {
            char c = peek();
            if (is_flow_indicator(c) || is_eol(c)) break;
            if (c == '#' && pos_ > start && is_blank(src_[pos_ - 1])) break;
            if (c == ':') {
                char next = peek(1);
                if (is_blank_or_eol(next) || is_flow_indicator(next)) break;
            }
            advance();
        }
        std::string_view raw = trim_ascii(src_.substr(start, pos_ - start));
        if (raw.empty()) { error("empty key in flow mapping"); return {}; }
        return std::string(raw);
    }

    YamlValue parse_flow_value() {
        char c = peek();
        if (c == '{') return parse_flow_map();
        if (c == '[') return parse_flow_seq();
        if (c == '"') return YamlValue::make_string(parse_double_quoted());
        if (c == '\'') return YamlValue::make_string(parse_single_quoted());

        // Zero-allocation fast path for single-line flow plain scalars.
        auto scan_seg = [&]() -> std::string_view {
            size_t seg_start = pos_;
            while (!eof() && !is_eol(peek())) {
                char ch = peek();
                if (is_flow_indicator(ch)) break;
                if (ch == '#' && pos_ > seg_start && is_blank(src_[pos_ - 1])) break;
                if (ch == ':') {
                    char next = peek(1);
                    if (is_blank_or_eol(next) || is_flow_indicator(next)) break;
                }
                advance();
            }
            return trim_ascii(src_.substr(seg_start, pos_ - seg_start));
        };

        std::string_view first = scan_seg();
        if (eof() || !is_eol(peek())) {
            return resolve_plain_scalar(first);
        }

        std::string accum;
        bool multiline = false;
        while (!eof()) {
            char ch = peek();
            if (ch == '#' || is_flow_indicator(ch) || ch == ':') break;
            if (is_eol(ch)) {
                size_t save_pos = pos_;
                int save_line = line_;
                int save_col = col_;
                skip_flow_ws();
                if (eof() || is_flow_indicator(peek())) {
                    pos_ = save_pos; line_ = save_line; col_ = save_col;
                    break;
                }
                if (!multiline) {
                    accum.assign(first.data(), first.size());
                    multiline = true;
                }
                std::string_view part = scan_seg();
                if (!accum.empty() && !part.empty()) accum.push_back(' ');
                accum.append(part.data(), part.size());
                continue;
            }
            break;
        }
        return resolve_plain_scalar(multiline ? std::string_view(accum) : first);
    }
};

} // namespace

Result<YamlValue> parse_yaml_document(std::string_view text) {
    YamlParser parser(text);
    auto strict = parser.parse();
    if (strict.has_value()) return strict;

    std::string repaired = repair_unquoted_type_values(text);
    if (repaired != text) {
        YamlParser retry_parser(repaired);
        auto retried = retry_parser.parse();
        if (retried.has_value()) return retried;
    }
    return strict;
}

} // namespace maque::codegen
