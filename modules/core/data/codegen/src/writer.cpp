#include "maque/codegen/writer.hpp"

#include "maque/codegen/common.hpp"
#include "maque/codegen/yaml.hpp"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#else
#  include <unistd.h>
#endif

namespace maque::codegen {

namespace {

uint64_t current_pid() noexcept {
#if defined(_WIN32)
    return static_cast<uint64_t>(GetCurrentProcessId());
#else
    return static_cast<uint64_t>(getpid());
#endif
}

std::atomic<uint64_t> g_tmp_seq{0};

} // namespace

// ---------------------------------------------------------------------------
// StringBuilder
// ---------------------------------------------------------------------------

void StringBuilder::append_u32(uint32_t v) {
    char tmp[16];
    auto [ptr, ec] = std::to_chars(tmp, tmp + sizeof(tmp), v);
    if (ec == std::errc{}) buf_.append(tmp, static_cast<size_t>(ptr - tmp));
}

void StringBuilder::append_u64(uint64_t v) {
    char tmp[24];
    auto [ptr, ec] = std::to_chars(tmp, tmp + sizeof(tmp), v);
    if (ec == std::errc{}) buf_.append(tmp, static_cast<size_t>(ptr - tmp));
}

void StringBuilder::append_i64(int64_t v) {
    char tmp[24];
    auto [ptr, ec] = std::to_chars(tmp, tmp + sizeof(tmp), v);
    if (ec == std::errc{}) buf_.append(tmp, static_cast<size_t>(ptr - tmp));
}

void StringBuilder::append_hex32(uint32_t v) {
    static constexpr char kHex[] = "0123456789abcdef";
    char tmp[8];
    for (int i = 7; i >= 0; --i) {
        tmp[i] = kHex[v & 0xFu];
        v >>= 4;
    }
    buf_.append(tmp, 8);
}

void StringBuilder::append_js_double(double v) {
    buf_.append(format_js_number(v));
}

void StringBuilder::append_padded(std::string_view s, size_t width) {
    buf_.append(s.data(), s.size());
    if (s.size() < width) buf_.append(width - s.size(), ' ');
}

void StringBuilder::append_json_string(std::string_view s) {
    buf_.push_back('"');
    const char* data = s.data();
    size_t n = s.size();
    size_t chunk_start = 0;

    for (size_t i = 0; i < n; ++i) {
        unsigned char c = static_cast<unsigned char>(data[i]);
        if (c >= 0x20 && c != '"' && c != '\\') continue;

        if (i > chunk_start) buf_.append(data + chunk_start, i - chunk_start);
        switch (c) {
            case '"':  buf_.append("\\\""); break;
            case '\\': buf_.append("\\\\"); break;
            case '\b': buf_.append("\\b"); break;
            case '\f': buf_.append("\\f"); break;
            case '\n': buf_.append("\\n"); break;
            case '\r': buf_.append("\\r"); break;
            case '\t': buf_.append("\\t"); break;
            default: {
                static constexpr char kHex[] = "0123456789abcdef";
                char esc[6] = {'\\', 'u', '0', '0', kHex[(c >> 4) & 0xF], kHex[c & 0xF]};
                buf_.append(esc, 6);
                break;
            }
        }
        chunk_start = i + 1;
    }
    if (n > chunk_start) buf_.append(data + chunk_start, n - chunk_start);
    buf_.push_back('"');
}

// ---------------------------------------------------------------------------
// JsonWriter
// ---------------------------------------------------------------------------

void JsonWriter::write_indent(size_t level) {
    out_.append_repeat(' ', level * 2);
}

void JsonWriter::before_value() {
    if (pending_key_) {
        pending_key_ = false;
        return;
    }
    if (!stack_.empty()) {
        auto& top = stack_.back();
        if (top.has_items) {
            out_.append(",\n");
        } else {
            out_.push('\n');
            top.has_items = true;
        }
        write_indent(stack_.size());
    }
}

void JsonWriter::begin_object() {
    before_value();
    out_.push('{');
    stack_.push_back({false, false});
}

void JsonWriter::end_object() {
    auto top = stack_.back();
    stack_.pop_back();
    if (top.has_items) {
        out_.push('\n');
        write_indent(stack_.size());
    }
    out_.push('}');
}

void JsonWriter::begin_array() {
    before_value();
    out_.push('[');
    stack_.push_back({true, false});
}

void JsonWriter::end_array() {
    auto top = stack_.back();
    stack_.pop_back();
    if (top.has_items) {
        out_.push('\n');
        write_indent(stack_.size());
    }
    out_.push(']');
}

void JsonWriter::key(std::string_view k) {
    auto& top = stack_.back();
    if (top.has_items) {
        out_.append(",\n");
    } else {
        out_.push('\n');
        top.has_items = true;
    }
    write_indent(stack_.size());
    out_.append_json_string(k);
    out_.append(": ");
    pending_key_ = true;
}

void JsonWriter::val_null() {
    before_value();
    out_.append("null");
}

void JsonWriter::val_bool(bool v) {
    before_value();
    out_.append(v ? "true" : "false");
}

void JsonWriter::val_i64(int64_t v) {
    before_value();
    out_.append_i64(v);
}

void JsonWriter::val_u64(uint64_t v) {
    before_value();
    out_.append_u64(v);
}

void JsonWriter::val_double(double v) {
    before_value();
    out_.append_js_double(v);
}

void JsonWriter::val_str(std::string_view v) {
    before_value();
    out_.append_json_string(v);
}

void JsonWriter::val_yaml(const YamlValue& v) {
    switch (v.kind()) {
        case YamlValue::Kind::Null:   val_null(); break;
        case YamlValue::Kind::Bool:   val_bool(v.as_bool()); break;
        case YamlValue::Kind::Int:    val_i64(v.as_int()); break;
        case YamlValue::Kind::Float:  val_double(v.as_float()); break;
        case YamlValue::Kind::String: val_str(v.as_string()); break;
        case YamlValue::Kind::Seq:
            begin_array();
            for (const auto& item : v.as_seq()) val_yaml(item);
            end_array();
            break;
        case YamlValue::Kind::Map:
            begin_object();
            for (const auto& [k, val] : v.as_map()) {
                key(k);
                val_yaml(val);
            }
            end_object();
            break;
    }
}

// ---------------------------------------------------------------------------
// File I/O
// ---------------------------------------------------------------------------

Result<std::string> read_file_binary(const std::filesystem::path& path) {
#if defined(_WIN32)
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return make_err("cannot open file: " + path.string());
    }
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 0) {
        CloseHandle(h);
        return make_err("cannot stat file: " + path.string());
    }
    std::string out(static_cast<size_t>(sz.QuadPart), '\0');
    size_t offset = 0;
    while (offset < out.size()) {
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(out.size() - offset, 0x7FFFFFFFu));
        DWORD got = 0;
        if (!ReadFile(h, out.data() + offset, chunk, &got, nullptr) || got == 0) {
            CloseHandle(h);
            return make_err("failed reading file: " + path.string());
        }
        offset += got;
    }
    CloseHandle(h);
    return out;
#else
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) {
        return make_err("cannot open file: " + path.string());
    }
    if (std::fseek(f, 0, SEEK_END) != 0) {
        std::fclose(f);
        return make_err("cannot stat file: " + path.string());
    }
    long end_pos = std::ftell(f);
    if (end_pos < 0) {
        std::fclose(f);
        return make_err("cannot stat file: " + path.string());
    }
    std::rewind(f);
    std::string out(static_cast<size_t>(end_pos), '\0');
    if (!out.empty() && std::fread(out.data(), 1, out.size(), f) != out.size()) {
        std::fclose(f);
        return make_err("failed reading file: " + path.string());
    }
    std::fclose(f);
    return out;
#endif
}

namespace {

bool file_content_equals(const std::filesystem::path& target, std::string_view content) {
#if defined(_WIN32)
    HANDLE h = CreateFileW(target.c_str(), GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 0 ||
        static_cast<size_t>(sz.QuadPart) != content.size()) {
        CloseHandle(h);
        return false;
    }
    if (content.empty()) {
        CloseHandle(h);
        return true;
    }
    // Compare in 64KB stack-friendly chunks to avoid allocating full buffer when early bytes differ.
    char buf[65536];
    size_t offset = 0;
    while (offset < content.size()) {
        DWORD want = static_cast<DWORD>(std::min<size_t>(sizeof(buf), content.size() - offset));
        DWORD got = 0;
        if (!ReadFile(h, buf, want, &got, nullptr) || got == 0) {
            CloseHandle(h);
            return false;
        }
        if (std::memcmp(buf, content.data() + offset, got) != 0) {
            CloseHandle(h);
            return false;
        }
        offset += got;
    }
    CloseHandle(h);
    return true;
#else
    std::FILE* f = std::fopen(target.c_str(), "rb");
    if (!f) return false;
    if (std::fseek(f, 0, SEEK_END) != 0) { std::fclose(f); return false; }
    long end_pos = std::ftell(f);
    if (end_pos < 0 || static_cast<size_t>(end_pos) != content.size()) {
        std::fclose(f);
        return false;
    }
    if (content.empty()) { std::fclose(f); return true; }
    std::rewind(f);
    char buf[65536];
    size_t offset = 0;
    while (offset < content.size()) {
        size_t want = std::min<size_t>(sizeof(buf), content.size() - offset);
        size_t got = std::fread(buf, 1, want, f);
        if (got == 0 || std::memcmp(buf, content.data() + offset, got) != 0) {
            std::fclose(f);
            return false;
        }
        offset += got;
    }
    std::fclose(f);
    return true;
#endif
}

bool write_all_bytes(const std::filesystem::path& p, std::string_view content) {
#if defined(_WIN32)
    HANDLE h = CreateFileW(p.c_str(), GENERIC_WRITE, 0, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    size_t offset = 0;
    while (offset < content.size()) {
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(content.size() - offset, 0x7FFFFFFFu));
        DWORD written = 0;
        if (!WriteFile(h, content.data() + offset, chunk, &written, nullptr) || written == 0) {
            CloseHandle(h);
            return false;
        }
        offset += written;
    }
    CloseHandle(h);
    return true;
#else
    std::FILE* f = std::fopen(p.c_str(), "wb");
    if (!f) return false;
    bool ok = content.empty() || std::fwrite(content.data(), 1, content.size(), f) == content.size();
    if (std::fclose(f) != 0) ok = false;
    return ok;
#endif
}

} // namespace

Result<bool> write_file_if_changed(const std::filesystem::path& target, std::string_view content) {
    namespace fs = std::filesystem;

    // Single-open idempotency check (size + chunked memcmp, zero heap allocation).
    if (file_content_equals(target, content)) {
        return false;
    }

    const uint64_t seq = g_tmp_seq.fetch_add(1, std::memory_order_relaxed);
    fs::path tmp = target;
    tmp += ".tmp" + std::to_string(current_pid()) + "." + std::to_string(seq);

    if (!write_all_bytes(tmp, content)) {
        // Parent directory might not exist yet when called standalone; create once and retry.
        std::error_code ec;
        if (target.has_parent_path()) fs::create_directories(target.parent_path(), ec);
        if (!write_all_bytes(tmp, content)) {
            std::error_code rm_ec;
            fs::remove(tmp, rm_ec);
            return make_err("failed writing temporary file: " + tmp.string());
        }
    }

    for (int attempt = 0; ; ++attempt) {
#if defined(_WIN32)
        if (MoveFileExW(tmp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            return true;
        }
        DWORD win_err = GetLastError();
        if (attempt >= 20) {
            std::error_code rm_ec;
            fs::remove(tmp, rm_ec);
            return make_err("failed to replace " + target.string() + " (Win32 error " + std::to_string(win_err) + ")");
        }
#else
        std::error_code ren_ec;
        fs::rename(tmp, target, ren_ec);
        if (!ren_ec) return true;
        if (attempt >= 20) {
            std::error_code rm_ec;
            fs::remove(tmp, rm_ec);
            return make_err("failed to replace " + target.string() + ": " + ren_ec.message());
        }
#endif
        std::this_thread::sleep_for(std::chrono::milliseconds(10 + attempt * 10));
    }
}

} // namespace maque::codegen
