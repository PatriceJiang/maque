#pragma once

#include "maque/codegen/common.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace maque::codegen {

struct YamlValue;

// High-performance pre-allocated text builder (zero formatting overhead on hot paths).
class StringBuilder {
public:
    StringBuilder() = default;
    explicit StringBuilder(size_t reserve_bytes) { buf_.reserve(reserve_bytes); }

    void reserve(size_t bytes) { buf_.reserve(bytes); }
    size_t size() const noexcept { return buf_.size(); }
    bool empty() const noexcept { return buf_.empty(); }
    std::string_view view() const noexcept { return buf_; }
    const std::string& str() const noexcept { return buf_; }
    std::string take() noexcept { return std::move(buf_); }

    void push(char c) { buf_.push_back(c); }
    void append(std::string_view s) { buf_.append(s.data(), s.size()); }
    void append_repeat(char c, size_t count) { buf_.append(count, c); }

    void line() { buf_.push_back('\n'); }
    void line(std::string_view s) {
        buf_.append(s.data(), s.size());
        buf_.push_back('\n');
    }

    void append_u32(uint32_t v);
    void append_u64(uint64_t v);
    void append_i64(int64_t v);
    void append_hex32(uint32_t v); // 8 lowercase hex digits, zero-padded
    void append_js_double(double v);
    void append_padded(std::string_view s, size_t width);
    void append_json_string(std::string_view s);

    // Strip a single trailing '\n' if present (for generators whose JS counterpart had no trailing newline).
    void pop_trailing_newline() noexcept {
        if (!buf_.empty() && buf_.back() == '\n') buf_.pop_back();
    }

private:
    std::string buf_;
};

// Streaming 2-space-indented JSON writer (matches JSON.stringify(obj, null, 2) byte-for-byte).
// Zero intermediate DOM tree allocations.
class JsonWriter {
public:
    explicit JsonWriter(StringBuilder& out) : out_(out) {
        stack_.reserve(16);
    }

    void begin_object();
    void end_object();
    void begin_array();
    void end_array();

    void key(std::string_view k);

    void val_null();
    void val_bool(bool v);
    void val_i64(int64_t v);
    void val_u64(uint64_t v);
    void val_u32(uint32_t v) { val_u64(v); }
    void val_double(double v);
    void val_str(std::string_view v);
    void val_yaml(const YamlValue& v);

    // Convenience key + value helpers
    void kv_null(std::string_view k) { key(k); val_null(); }
    void kv_bool(std::string_view k, bool v) { key(k); val_bool(v); }
    void kv_i64(std::string_view k, int64_t v) { key(k); val_i64(v); }
    void kv_u64(std::string_view k, uint64_t v) { key(k); val_u64(v); }
    void kv_u32(std::string_view k, uint32_t v) { key(k); val_u32(v); }
    void kv_double(std::string_view k, double v) { key(k); val_double(v); }
    void kv_str(std::string_view k, std::string_view v) { key(k); val_str(v); }

    void finish_line() { out_.push('\n'); }

private:
    struct Frame {
        bool is_array;
        bool has_items;
    };

    void before_value();
    void write_indent(size_t level);

    StringBuilder& out_;
    std::vector<Frame> stack_;
    bool pending_key_ = false;
};

// Fast binary file read (pre-allocates exact size).
Result<std::string> read_file_binary(const std::filesystem::path& path);

// Idempotent atomic write: skips disk write when existing content is byte-identical.
// Otherwise writes to a temporary file in the same directory and atomically renames
// with bounded retry backoff (Windows concurrent build / AV safe).
// Returns true if the file was actually written/updated.
Result<bool> write_file_if_changed(const std::filesystem::path& target, std::string_view content);

} // namespace maque::codegen
