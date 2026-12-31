/* maque_mqm_cli — CPU-only MQM v1 analyzer used by the maque_mqm_mcp server.
 *
 * Usage:
 *   maque_mqm_cli analyze <model.mqm> [--params <json>] [--json]
 *   maque_mqm_cli --version
 *
 * stdout is always one JSON document (stdout is switched to binary on Windows so
 * UTF-8 diagnostics survive pipes).  Exit codes: 0 = model compiled, 1 = compile
 * error, 2 = usage / I/O error.
 */
#include "model_dsl.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <print>
#include <string>
#include <string_view>
#include <vector>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

using namespace maque::rt::mdl;

namespace {

std::string json_escape(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    static constexpr char hex[] = "0123456789abcdef";
                    out += "\\u00";
                    out.push_back(hex[c >> 4]);
                    out.push_back(hex[c & 0x0f]);
                } else {
                    out.push_back(static_cast<char>(c));
                }
        }
    }
    return out;
}

std::string jstr(std::string_view s) { return "\"" + json_escape(s) + "\""; }

std::string path_utf8(const std::filesystem::path& p) {
    const auto u = p.u8string();
    return std::string(reinterpret_cast<const char*>(u.data()), u.size());
}

std::string jnum(double v) {
    if (v == 0.0) return "0";
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.6g", v);
    return buf;
}

template <size_t N>
std::string jarr(const float (&v)[N]) {
    std::string s = "[";
    for (size_t i = 0; i < N; ++i) {
        if (i) s += ",";
        s += jnum(static_cast<double>(v[i]));
    }
    s += "]";
    return s;
}

std::string write_usage() {
    return R"({"ok":false,"error":{"code":"usage","message":"usage: maque_mqm_cli analyze <model.mqm> [--params <json>] [--json] | --version"}})";
}

std::string read_text_file(const std::filesystem::path& path, std::string& err) {
        std::ifstream in(path, std::ios::binary);
    if (!in) {
        err = "无法打开文件: " + path_utf8(path);
        return {};
    }
    std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (in.bad()) {
        err = "读取文件失败: " + path_utf8(path);
        return {};
    }
    return data;
}

std::string error_json(const std::string& path, const std::string& code, const std::string& message,
                       int line = 0, int column = 0) {
    std::string s = "{\"ok\":false,\"path\":" + jstr(path) + ",\"error\":{\"code\":" + jstr(code) +
                    ",\"message\":" + jstr(message);
    if (line > 0) {
        s += ",\"line\":" + std::to_string(line) + ",\"column\":" + std::to_string(column) +
             ",\"formatted\":" + jstr(path + ":" + std::to_string(line) + ":" + std::to_string(column) + ": " + message);
    }
    s += "}}";
    return s;
}

std::string asset_json(const ModelAsset& asset, const std::string& path, size_t source_bytes, size_t source_lines,
                       int param_count, int statement_count, int source_max_bytes) {
    std::string s = "{\"ok\":true";
    s += ",\"path\":" + jstr(path);
    s += ",\"name\":" + jstr(asset.name);
    s += ",\"base_dir\":" + jstr(asset.base_dir);
    s += ",\"limits\":{\"source_bytes\":" + std::to_string(source_max_bytes) + "}";
    s += ",\"source\":{\"bytes\":" + std::to_string(source_bytes) + ",\"lines\":" + std::to_string(source_lines) +
         ",\"params\":" + std::to_string(param_count) + ",\"statements\":" + std::to_string(statement_count) + "}";
    s += ",\"stats\":{\"materials\":" + std::to_string(asset.materials.size()) +
         ",\"groups\":" + std::to_string(asset.groups.size()) + ",\"parts\":" + std::to_string(asset.parts.size()) +
         ",\"vertices\":" + std::to_string(asset.vertex_count) + ",\"triangles\":" + std::to_string(asset.triangle_count) +
         "}";
    s += ",\"bounds\":{\"min\":" + jarr(asset.bounds_min) + ",\"max\":" + jarr(asset.bounds_max) + ",\"size\":[" +
         jnum(asset.bounds_max[0] - asset.bounds_min[0]) + "," + jnum(asset.bounds_max[1] - asset.bounds_min[1]) + "," +
         jnum(asset.bounds_max[2] - asset.bounds_min[2]) + "],\"center\":[" +
         jnum((asset.bounds_min[0] + asset.bounds_max[0]) * 0.5) + "," +
         jnum((asset.bounds_min[1] + asset.bounds_max[1]) * 0.5) + "," +
         jnum((asset.bounds_min[2] + asset.bounds_max[2]) * 0.5) + "]}";

    s += ",\"materials\":[";
    for (size_t i = 0; i < asset.materials.size(); ++i) {
        const Material& m = asset.materials[i];
        if (i) s += ",";
        s += "{\"index\":" + std::to_string(i) + ",\"name\":" + jstr(m.name) +
             ",\"defined\":" + (m.defined ? "true" : "false") +
             ",\"base_color\":" + jarr(m.base_color) +
             ",\"metallic\":" + jnum(m.metallic) + ",\"roughness\":" + jnum(m.roughness) +
             ",\"emissive\":" + jarr(m.emissive) + ",\"emissive_intensity\":" + jnum(m.emissive_intensity) +
             ",\"alpha_mode\":" + std::to_string(m.alpha_mode) + ",\"alpha_cutoff\":" + jnum(m.alpha_cutoff) +
             ",\"double_sided\":" + (m.double_sided ? "true" : "false") +
             ",\"shading_model\":" + std::to_string(m.shading_model) +
             ",\"clearcoat\":" + jnum(m.clearcoat) + ",\"clearcoat_roughness\":" + jnum(m.clearcoat_roughness) +
             ",\"env_intensity\":" + jnum(m.env_intensity) +
             ",\"textures\":{";
        bool first_tex = true;
        auto add_tex = [&](const char* key, const std::string& value) {
            if (value.empty()) return;
            if (!first_tex) s += ",";
            first_tex = false;
            s += jstr(key) + ":" + jstr(value);
        };
        add_tex("base_color", m.base_color_texture);
        add_tex("metallic_roughness", m.metallic_roughness_texture);
        add_tex("normal", m.normal_texture);
        add_tex("occlusion", m.occlusion_texture);
        add_tex("emissive", m.emissive_texture);
        add_tex("matcap", m.matcap_texture);
        s += "}}";
    }
    s += "]";

    s += ",\"groups\":[";
    for (size_t i = 0; i < asset.groups.size(); ++i) {
        const Group& g = asset.groups[i];
        if (i) s += ",";
        s += "{\"path\":" + jstr(g.path) + ",\"parent\":" + jstr(g.parent) + ",\"name\":" + jstr(g.name) +
             ",\"pivot\":" + jarr(g.pivot) + ",\"local_position\":" + jarr(g.local_position) + "}";
    }
    s += "]";

    s += ",\"parts\":[";
    for (size_t i = 0; i < asset.parts.size(); ++i) {
        const Part& p = asset.parts[i];
        // Bucket vertices are stored relative to the owning group pivot.  Expose
        // world-space bounds for users/tools, and keep local bounds for debugging.
        float pivot[3] = {0.0F, 0.0F, 0.0F};
        for (const Group& g : asset.groups) {
            if (g.path == p.group) {
                pivot[0] = g.pivot[0];
                pivot[1] = g.pivot[1];
                pivot[2] = g.pivot[2];
                break;
            }
        }
        float wmin[3] = {p.bounds_min[0] + pivot[0], p.bounds_min[1] + pivot[1], p.bounds_min[2] + pivot[2]};
        float wmax[3] = {p.bounds_max[0] + pivot[0], p.bounds_max[1] + pivot[1], p.bounds_max[2] + pivot[2]};
        if (i) s += ",";
        s += "{\"index\":" + std::to_string(i) + ",\"name\":" + jstr(p.name) + ",\"group\":" + jstr(p.group) +
             ",\"material\":" + jstr(p.material >= 0 && static_cast<size_t>(p.material) < asset.materials.size()
                                          ? asset.materials[static_cast<size_t>(p.material)].name
                                          : std::string()) +
             ",\"material_index\":" + std::to_string(p.material) + ",\"node_name\":" + jstr(p.node_name) +
             ",\"vertices\":" + std::to_string(p.vertices.size() / 12) +
             ",\"triangles\":" + std::to_string(p.indices.size() / 3) +
             ",\"pivot\":" + jarr(pivot) +
             ",\"bounds\":{\"min\":" + jarr(wmin) + ",\"max\":" + jarr(wmax) + "}" +
             ",\"local_bounds\":{\"min\":" + jarr(p.bounds_min) + ",\"max\":" + jarr(p.bounds_max) + "}}";
    }
    s += "]}";
    return s;
}

}  // namespace

int main(int argc, char** argv) {
#ifdef _WIN32
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    if (argc == 2 && (std::strcmp(argv[1], "--version") == 0 || std::strcmp(argv[1], "-V") == 0)) {
        std::print("{{\"ok\":true,\"tool\":\"maque_mqm_cli\",\"version\":\"0.1.0\",\"mqm_version\":{}}}\n",
                   kMqmVersion);
        return 0;
    }
    if (argc < 3 || std::strcmp(argv[1], "analyze") != 0) {
        std::print("{}\n", write_usage());
        return 2;
    }

    const std::string file_arg = argv[2];
    std::string params_json;
    for (int i = 3; i < argc; ++i) {
        if (std::strcmp(argv[i], "--params") == 0 && i + 1 < argc) {
            params_json = argv[++i];
        } else if (std::strcmp(argv[i], "--json") == 0) {
            // accepted for compatibility; output is always JSON
        } else {
            std::print("{}\n", write_usage());
            return 2;
        }
    }

    std::error_code ec;
    std::filesystem::path path = std::filesystem::absolute(std::filesystem::u8path(file_arg), ec);
    if (ec) path = std::filesystem::u8path(file_arg);
    path = path.lexically_normal();
    std::string read_err;
    std::string source = read_text_file(path, read_err);
    if (!read_err.empty()) {
        std::print("{}\n", error_json(path_utf8(path), "io", read_err));
        return 2;
    }

    size_t lines = 1;
    for (char c : source) lines += (c == '\n');

    CompileOptions opts;
    opts.name = path_utf8(path.stem());
    std::string base_dir = path_utf8(path.parent_path());
    for (char& c : base_dir) {
        if (c == '\\') c = '/';
    }
    if (!base_dir.empty() && base_dir.back() != '/') base_dir.push_back('/');
    opts.base_dir = base_dir;
    opts.params_json = params_json;

    ModelAsset asset;
    CompileError cerr;
    const bool ok = compile_model(source, opts, asset, cerr);
    if (!ok) {
        std::print("{}\n", error_json(path_utf8(path), "compile", cerr.message, cerr.line, cerr.column));
        return 1;
    }

    // Count only top-level statements (same cheap convention used by gen_* tools).
    int statements = 0;
    int param_count = 0;
    {
        std::string_view sv(source);
        size_t pos = 0;
        while (pos < sv.size()) {
            size_t end = sv.find('\n', pos);
            if (end == std::string_view::npos) end = sv.size();
            std::string_view line = sv.substr(pos, end - pos);
            size_t first = line.find_first_not_of(" \t\r");
            const bool indented = !line.empty() && (line[0] == ' ' || line[0] == '\t' || line[0] == '|');
            if (!indented && first != std::string_view::npos && line[first] != '#') {
                ++statements;
                if (line.substr(first, 6) == "param ") ++param_count;
            }
            pos = end + 1;
        }
    }

    std::print("{}\n", asset_json(asset, path_utf8(path), source.size(), lines, param_count, statements,
                                  static_cast<int>(kMqmMaxSourceBytes)));
    return 0;
}
