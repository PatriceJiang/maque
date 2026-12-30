/* MQM v1 DSL 编译器（纯 CPU）：词法/递归下降直接求值 → 网格桶 + 材质表。
 *
 * 设计目标是"够用的声明式运行时建模"：参数、图元、变换、材质调色板、分组枢轴、
 * 阵列/径向/inst 展开、自动平滑法线，以及镜像/对齐/CSG/倒角/壳体/挤出/
 * 旋转体/放样/扫掠/齿轮等几何算子；未实现的 CAD 算子仍给出明确诊断。
 * 详见 docs/40-运行时模型DSL.md 与 model_dsl.h。 */
#include "model_dsl.h"

#include "model_csg.h"
#include "model_geometry.h"
#include "model_mesh.h"
#include "model_topology.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <csetjmp>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace maque::rt::mdl {
namespace {

constexpr double kPi = 3.14159265358979323846;

struct ParseError {
    int line = 1;
    int col = 1;
    std::string msg;
};

/* Windows clang-cl 的 ASan 运行时与本机 MSVC STL 的 C++ 异常展开不兼容（抛 std::string
 * 异常会在 catch 里读到已损坏的字符串）。仅在该组合下改用 setjmp/longjmp 传递编译错误；
 * 其他平台/构建继续用异常（错误路径不泄漏临时对象）。 */
#if defined(_MSC_VER) && defined(__has_feature)
#if __has_feature(address_sanitizer)
#define MQM_ASAN_LONGJMP 1
#endif
#endif

#ifdef MQM_ASAN_LONGJMP
thread_local std::jmp_buf* g_mqm_parse_jmp = nullptr;
thread_local ParseError g_mqm_parse_error;
[[noreturn]] void fail_at(int line, int col, const std::string& msg) {
    g_mqm_parse_error = ParseError{ line < 1 ? 1 : line, col < 1 ? 1 : col, msg };
    if (g_mqm_parse_jmp) std::longjmp(*g_mqm_parse_jmp, 1);
    std::abort();
}
#else
[[noreturn]] void fail_at(int line, int col, const std::string& msg) {
    throw ParseError{ line < 1 ? 1 : line, col < 1 ? 1 : col, msg };
}
#endif

std::string lower_ascii(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    }
    return s;
}

double srgb_to_linear(double c) {
    c = std::clamp(c, 0.0, 1.0);
    return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
}

// ---------------------------------------------------------------------------
// 词法
// ---------------------------------------------------------------------------
enum class Tk { End, Newline, Ident, Number, String, Punct };

struct Token {
    Tk kind = Tk::End;
    int line = 1;
    int col = 1;
    std::string text;
    double num = 0.0;
    char punct = 0;
};

class Lexer {
public:
    explicit Lexer(const std::string& src) { lex(src); }
    std::vector<Token> tokens;

private:
    void lex(const std::string& src) {
        size_t i = 0;
        int line = 1;
        int col = 1;
        // UTF-8 BOM
        if (src.size() >= 3 && (unsigned char)src[0] == 0xEF && (unsigned char)src[1] == 0xBB &&
            (unsigned char)src[2] == 0xBF) {
            i = 3;
        }
        auto push = [&](Tk k, int l, int c, std::string t = {}, char p = 0, double n = 0.0) {
            Token tk;
            tk.kind = k;
            tk.line = l;
            tk.col = c;
            tk.text = std::move(t);
            tk.punct = p;
            tk.num = n;
            tokens.push_back(std::move(tk));
        };
        while (i < src.size()) {
            const unsigned char ch = (unsigned char)src[i];
            if (ch == ' ' || ch == '\t' || ch == '\r') { ++i; ++col; continue; }
            if (ch == '\n') {
                push(Tk::Newline, line, col);
                ++i; ++line; col = 1;
                continue;
            }
            if (ch == '#') {
                while (i < src.size() && src[i] != '\n') { ++i; ++col; }
                continue;
            }
            if (ch == ';') {
                push(Tk::Newline, line, col);
                ++i; ++col;
                continue;
            }
            if (ch == '"') {
                const int sl = line, sc = col;
                ++i; ++col;
                std::string out;
                bool closed = false;
                while (i < src.size()) {
                    const char c = src[i];
                    if (c == '"') { ++i; ++col; closed = true; break; }
                    if (c == '\n') fail_at(sl, sc, "字符串未闭合（不能跨行）");
                    if (c == '\\') {
                        if (i + 1 >= src.size()) break;
                        const char e = src[i + 1];
                        i += 2; col += 2;
                        switch (e) {
                            case 'n': out.push_back('\n'); break;
                            case 't': out.push_back('\t'); break;
                            case 'r': out.push_back('\r'); break;
                            case '"': out.push_back('"'); break;
                            case '\\': out.push_back('\\'); break;
                            default: fail_at(sl, sc, std::string("不支持的字符串转义 \\") + e);
                        }
                        continue;
                    }
                    out.push_back(c);
                    ++i; ++col;
                }
                if (!closed) fail_at(sl, sc, "字符串未闭合");
                push(Tk::String, sl, sc, std::move(out));
                continue;
            }
            if ((ch >= '0' && ch <= '9') || (ch == '.' && i + 1 < src.size() &&
                                             src[i + 1] >= '0' && src[i + 1] <= '9')) {
                const int sl = line, sc = col;
                const size_t start = i;
                bool seen_dot = false;
                while (i < src.size()) {
                    const char c = src[i];
                    if (c >= '0' && c <= '9') { ++i; ++col; continue; }
                    if (c == '.' && !seen_dot) { seen_dot = true; ++i; ++col; continue; }
                    break;
                }
                if (i < src.size() && (src[i] == 'e' || src[i] == 'E')) {
                    size_t j = i + 1;
                    if (j < src.size() && (src[j] == '+' || src[j] == '-')) ++j;
                    if (j < src.size() && src[j] >= '0' && src[j] <= '9') {
                        while (j < src.size() && src[j] >= '0' && src[j] <= '9') ++j;
                        col += (int)(j - i);
                        i = j;
                    }
                }
                if (i < src.size() && (std::isalnum((unsigned char)src[i]) || src[i] == '_')) {
                    fail_at(sl, sc, "数字后紧跟非法字符");
                }
                const std::string text = src.substr(start, i - start);
                char* endp = nullptr;
                const double v = std::strtod(text.c_str(), &endp);
                if (!endp || *endp != '\0' || !std::isfinite(v)) {
                    fail_at(sl, sc, "非法数字 '" + text + "'");
                }
                push(Tk::Number, sl, sc, text, 0, v);
                continue;
            }
            if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || ch == '_') {
                const int sl = line, sc = col;
                const size_t start = i;
                while (i < src.size()) {
                    const char c = src[i];
                    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                        (c >= '0' && c <= '9') || c == '_') {
                        ++i; ++col; continue;
                    }
                    break;
                }
                push(Tk::Ident, sl, sc, src.substr(start, i - start));
                continue;
            }
            const char p = (char)ch;
            if (std::strchr("+-*/%()[],=|", p) != nullptr) {
                push(Tk::Punct, line, col, std::string(1, p), p);
                ++i; ++col;
                continue;
            }
            fail_at(line, col, std::string("无法识别的字符 '") + p + "'");
        }
        push(Tk::End, line, col);
    }
};

// ---------------------------------------------------------------------------
// 参数 JSON（仅顶层对象 + 标量/数字数组；够用于 param 覆盖）
// ---------------------------------------------------------------------------
struct JVal {
    enum class Kind { Null, Bool, Num, Str, Arr, Obj };
    Kind kind = Kind::Null;
    bool b = false;
    double num = 0.0;
    std::string str;
    std::vector<JVal> arr;
    std::map<std::string, JVal> obj;
};

class JsonParser {
public:
    explicit JsonParser(const std::string& text) : s_(text) {}
    JVal parse() {
        skip_ws();
        JVal v = value();
        skip_ws();
        if (p_ != s_.size()) json_fail("多余内容");
        return v;
    }

private:
    const std::string& s_;
    size_t p_ = 0;

    [[noreturn]] void json_fail(const std::string& msg) const {
        fail_at(1, 1, "params JSON：" + msg + "（偏移 " + std::to_string(p_) + "）");
    }
    void skip_ws() {
        while (p_ < s_.size() && (s_[p_] == ' ' || s_[p_] == '\t' || s_[p_] == '\n' || s_[p_] == '\r')) ++p_;
    }
    bool eat(char c) {
        if (p_ < s_.size() && s_[p_] == c) { ++p_; return true; }
        return false;
    }
    std::string string() {
        if (!eat('"')) json_fail("期望字符串");
        std::string out;
        while (p_ < s_.size()) {
            const char c = s_[p_++];
            if (c == '"') return out;
            if (c == '\\') {
                if (p_ >= s_.size()) json_fail("字符串转义不完整");
                const char e = s_[p_++];
                switch (e) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'n': out.push_back('\n'); break;
                    case 't': out.push_back('\t'); break;
                    case 'r': out.push_back('\r'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    default: json_fail("不支持的字符串转义");
                }
                continue;
            }
            out.push_back(c);
        }
        json_fail("字符串未闭合");
    }
    JVal value() {
        skip_ws();
        if (p_ >= s_.size()) json_fail("意外结束");
        const char c = s_[p_];
        if (c == '{') {
            ++p_;
            JVal v; v.kind = JVal::Kind::Obj;
            skip_ws();
            if (eat('}')) return v;
            for (;;) {
                skip_ws();
                const std::string key = string();
                skip_ws();
                if (!eat(':')) json_fail("期望 ':'");
                v.obj[key] = value();
                skip_ws();
                if (eat('}')) break;
                if (!eat(',')) json_fail("期望 ',' 或 '}'");
            }
            return v;
        }
        if (c == '[') {
            ++p_;
            JVal v; v.kind = JVal::Kind::Arr;
            skip_ws();
            if (eat(']')) return v;
            for (;;) {
                v.arr.push_back(value());
                skip_ws();
                if (eat(']')) break;
                if (!eat(',')) json_fail("期望 ',' 或 ']'");
            }
            return v;
        }
        if (c == '"') {
            JVal v; v.kind = JVal::Kind::Str; v.str = string(); return v;
        }
        if (s_.compare(p_, 4, "true") == 0) { p_ += 4; JVal v; v.kind = JVal::Kind::Bool; v.b = true; return v; }
        if (s_.compare(p_, 5, "false") == 0) { p_ += 5; JVal v; v.kind = JVal::Kind::Bool; v.b = false; return v; }
        if (s_.compare(p_, 4, "null") == 0) { p_ += 4; return JVal{}; }
        if (c == '-' || (c >= '0' && c <= '9')) {
            const size_t start = p_;
            if (s_[p_] == '-') ++p_;
            while (p_ < s_.size() && s_[p_] >= '0' && s_[p_] <= '9') ++p_;
            if (p_ < s_.size() && s_[p_] == '.') {
                ++p_;
                while (p_ < s_.size() && s_[p_] >= '0' && s_[p_] <= '9') ++p_;
            }
            if (p_ < s_.size() && (s_[p_] == 'e' || s_[p_] == 'E')) {
                ++p_;
                if (p_ < s_.size() && (s_[p_] == '+' || s_[p_] == '-')) ++p_;
                while (p_ < s_.size() && s_[p_] >= '0' && s_[p_] <= '9') ++p_;
            }
            const std::string text = s_.substr(start, p_ - start);
            char* endp = nullptr;
            const double d = std::strtod(text.c_str(), &endp);
            if (!endp || *endp != '\0' || !std::isfinite(d)) json_fail("非法数字");
            JVal v; v.kind = JVal::Kind::Num; v.num = d; return v;
        }
        json_fail("非法值");
    }
};

// ---------------------------------------------------------------------------
// 值
// ---------------------------------------------------------------------------
struct MeshValue {
    MeshData geo;
    int32_t material = -1;
    std::string group;
    float smooth_deg = kDefaultSmoothAngle;
};

struct Value {
    enum class Type { Null, Number, String, Bool, Tuple, List, Mesh };
    Type type = Type::Null;
    double num = 0.0;
    std::string str;
    bool boolean = false;
    std::vector<double> tuple;
    std::vector<Value> list;
    std::shared_ptr<MeshValue> mesh;

    static Value number(double v) { Value x; x.type = Type::Number; x.num = v; return x; }
    static Value string(std::string v) { Value x; x.type = Type::String; x.str = std::move(v); return x; }
    static Value boolean_value(bool v) { Value x; x.type = Type::Bool; x.boolean = v; return x; }
    static Value tuple_value(std::vector<double> v) { Value x; x.type = Type::Tuple; x.tuple = std::move(v); return x; }
    static Value list_value(std::vector<Value> v) { Value x; x.type = Type::List; x.list = std::move(v); return x; }
    static Value mesh_value(std::shared_ptr<MeshValue> m) { Value x; x.type = Type::Mesh; x.mesh = std::move(m); return x; }
};

const char* value_type_name(Value::Type t) {
    switch (t) {
        case Value::Type::Null: return "空值";
        case Value::Type::Number: return "数字";
        case Value::Type::String: return "字符串";
        case Value::Type::Bool: return "布尔";
        case Value::Type::Tuple: return "元组";
        case Value::Type::List: return "列表";
        case Value::Type::Mesh: return "网格";
    }
    return "值";
}

struct ArgVal {
    Value value;
    Token tok;
};

struct Args {
    std::vector<ArgVal> pos;
    std::map<std::string, ArgVal> named;
};

// 模板/分组辅助
struct GroupSpec {
    enum class PivotKind { Origin, Base, Center, Explicit };
    bool has_pivot = false;
    PivotKind kind = PivotKind::Origin;
    double xyz[3] = { 0.0, 0.0, 0.0 };
};

struct SourcePart {
    std::string name;
    std::shared_ptr<MeshValue> mesh;
};

bool valid_material_name(const std::string& s) {
    if (s.empty() || s == "." || s == "..") return false;
    const char f = s[0];
    if (!((f >= 'A' && f <= 'Z') || (f >= 'a' && f <= 'z') || f == '_')) return false;
    for (char c : s) {
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                        c == '_' || c == '.' || c == '-';
        if (!ok) return false;
    }
    return true;
}

/* 选择器裸符号白名单：当标识符不是已定义变量时解析为字符串（如 bevel(vertical, 0.1)）。
 * 函数调用（min(...)/max(...)）在 parse_primary 中优先匹配；同名变量优先于符号。 */
bool is_selector_symbol(const std::string& n) {
    static const std::unordered_set<std::string> kSelectorSymbols = {
        "x", "y", "z", "min", "center", "max", "top", "bottom", "front", "back", "left", "right",
        "sides", "all", "vertical", "horizontal", "sharp", "top_rim", "bottom_rim", "boundary",
    };
    return kSelectorSymbols.find(n) != kSelectorSymbols.end();
}

bool is_reserved_name(const std::string& n) {
    static const std::unordered_set<std::string> kReserved = {
        "box", "cyl", "cone", "sphere", "capsule", "torus", "pipe", "move", "rot", "scale",
        "array", "radial", "inst", "mat", "group", "smooth", "flat", "units", "true", "false",
        "pi", "version", "param", "sqrt", "abs", "min", "max", "clamp", "pow", "floor", "ceil",
        "round", "sin", "cos", "tan", "asin", "acos", "atan", "atan2", "rad", "deg", "len", "sum",
        "lerp", "def", "del", "assert", "import", "include", "load", "add", "cut", "intersect",
        "mirror", "align", "align_z0", "on", "bevel", "shell", "extrude", "extrude2d", "revolve",
        "loft", "sweep", "gear",
    };
    return kReserved.find(n) != kReserved.end();
}

bool is_unsupported_name(const std::string& n) {
    static const std::unordered_set<std::string> kUnsupported = {
        "smooth_add", "smooth_cut", "smooth_intersect",
        "inset", "subsurf", "text3d", "tube", "thread", "arc_tube", "sheet",
        "section", "features", "clearance", "deform", "remesh", "repair", "bisect",
        "decimate", "vcolor", "unwrap", "solidify", "map_surface", "decal_anchor", "intent",
        "load", "import", "include", "load_scene", "load_solid", "load_csv", "load_json",
        "def", "del", "assert", "rand", "range", "pattern_linear", "pattern_radial", "facets",
    };
    return kUnsupported.find(n) != kUnsupported.end();
}

[[noreturn]] void fail_unsupported(const std::string& name, const Token& loc) {
    if (name == "smooth_add" || name == "smooth_cut" || name == "smooth_intersect") {
        fail_at(loc.line, loc.col, "MQM v1 暂不支持平滑布尔 '" + name +
                                       "'（add/cut/intersect 已支持；smooth_* 尚未实现）");
    }
    if (name == "load" || name == "import" || name == "include" || name == "load_scene" ||
        name == "load_solid" || name == "load_csv" || name == "load_json") {
        fail_at(loc.line, loc.col, "MQM v1 不支持 '" + name + "'；一个 .mqm 文件必须自包含，贴图请写材质贴图字段");
    }
    if (name == "inset" || name == "subsurf" || name == "text3d" || name == "tube" ||
        name == "thread" || name == "arc_tube" || name == "sheet") {
        fail_at(loc.line, loc.col, "MQM v1 不支持 CAD 算子 '" + name +
                                       "'；请用图元/分组/inst 组合，或使用离线 Sculta→GLB 资产");
    }
    if (name == "pattern_linear" || name == "pattern_radial") {
        fail_at(loc.line, loc.col, "MQM v1 暂不支持 '" + name + "'；请用 array/radial 或分组枢轴实现");
    }
    fail_at(loc.line, loc.col, "MQM v1 不支持 '" + name + "'");
}

[[noreturn]] void fail_geometry(const Token& loc, const char* op, const std::string& err) {
    fail_at(loc.line, loc.col, std::string(op) + " 失败：" +
                                   (err.empty() ? std::string("几何算法返回失败") : err));
}

Material default_material(const std::string& name) {
    Material m;
    m.name = name;
    m.defined = true;
    m.base_color[0] = m.base_color[1] = m.base_color[2] = m.base_color[3] = 1.0F;
    m.metallic = 0.0F;
    m.roughness = 0.5F;
    m.emissive[0] = m.emissive[1] = m.emissive[2] = 0.0F;
    m.emissive_intensity = 1.0F;
    m.alpha_mode = 0;
    m.alpha_cutoff = 0.5F;
    m.double_sided = false;
    m.side = 0;
    m.shading_model = 0;
    m.clearcoat = 0.0F;
    m.clearcoat_roughness = 0.03F;
    m.transmission_factor = 0.0F;
    m.ior = 1.5F;
    m.env_intensity = 1.0F;
    m.normal_scale = 1.0F;
    m.occlusion_strength = 1.0F;
    m.uv_scale[0] = m.uv_scale[1] = 1.0F;
    m.uv_offset[0] = m.uv_offset[1] = 0.0F;
    return m;
}

bool approx_eq(double a, double b) { return std::fabs(a - b) <= 1e-6; }

std::string parent_path(const std::string& p) {
    const size_t s = p.rfind('/');
    return s == std::string::npos ? std::string() : p.substr(0, s);
}
std::string leaf_name(const std::string& p) {
    const size_t s = p.rfind('/');
    return s == std::string::npos ? p : p.substr(s + 1);
}
int path_depth(const std::string& p) {
    if (p.empty()) return 0;
    return (int)std::count(p.begin(), p.end(), '/') + 1;
}

// ---------------------------------------------------------------------------
// 编译器（解析即求值）
// ---------------------------------------------------------------------------
class Compiler {
public:
    Compiler(const std::string& source, CompileOptions options) : src_(source), opts_(std::move(options)) {}
    ModelAsset run();

private:
    // --- token/IO helpers ---
    const Token& peek(size_t k = 0) const { return toks_[std::min(pos_ + k, toks_.size() - 1)]; }
    bool at(Tk k, size_t off = 0) const { return peek(off).kind == k; }
    bool at_punct(char c, size_t off = 0) const { return at(Tk::Punct, off) && peek(off).punct == c; }
    bool at_ident(const char* s, size_t off = 0) const { return at(Tk::Ident, off) && peek(off).text == s; }
    Token take() {
        Token t = peek();
        if (pos_ + 1 < toks_.size()) ++pos_;
        return t;
    }
    void skip_newlines() { while (at(Tk::Newline)) take(); }
    Token expect_ident(const char* what);
    void expect_punct(char c, const char* what);
    void expect_newline_or_end();
    [[noreturn]] void err_here(const std::string& msg) const { fail_at(peek().line, peek().col, msg); }

    // --- statements ---
    void parse_program();
    void parse_statement();
    void parse_param();
    void parse_version();
    void assign_name(const Token& name, Value v);
    void emit_part(const std::string& name, const std::shared_ptr<MeshValue>& m);

    // --- expressions ---
    Value parse_expr();
    Value parse_add();
    Value parse_mul();
    Value parse_unary();
    Value parse_primary();
    Args parse_call_args();
    Value call_function(const std::string& name, Args& args, const Token& loc);
    Value pipe_stage(Value lhs, const Token& pipe_tok);

    // --- value helpers ---
    double as_number(const Value& v, const Token& t, const char* what) const;
    int as_int(const Value& v, const Token& t, const char* what) const;
    bool as_bool(const Value& v, const Token& t, const char* what) const;
    std::string as_string(const Value& v, const Token& t, const char* what) const;
    std::vector<double> as_tuple(const Value& v, size_t n, const Token& t, const char* what) const;
    const ArgVal& pos_arg(const Args& a, size_t i, const Token& loc, const char* fn) const;
    void no_extra_pos(const Args& a, size_t used, const Token& loc, const char* fn) const;
    void check_named(const Args& a, std::initializer_list<const char*> allowed, const Token& loc,
                     const char* fn) const;

    // --- primitives / ops ---
    Value primitive(const std::string& name, Args& args, const Token& loc);
    Value transform_op(const std::string& name, Args& args, const Token& loc);
    Value geometry_op(const std::string& name, Args& args, const Token& loc);
    Value direct_geometry_op(const std::string& name, Args& args, const Token& loc);
    std::shared_ptr<MeshValue> resolve_mesh_arg(const Value& v, const Token& t, const char* what) const;
    Value array_op(Args& args, const Token& loc);
    Value radial_op(Args& args, const Token& loc);
    Value inst_op(Args& args, const Token& loc);
    Value smooth_op(Args& args, const Token& loc, bool flat);
    Value mat_op(Args& args, const Token& loc);
    Value group_op(Args& args, const Token& loc);

    // --- materials / groups / units ---
    std::string declare_group(const std::string& raw, const Value* pivot, const Token& loc);
    int32_t find_or_define_material(const std::string& name, const Args* named_args, bool piped,
                                    const Token& loc);
    int32_t ensure_default_material(const Token& loc);
    void parse_units(const std::string& u, const Token& loc);

    // --- params ---
    void load_params_json();
    Value coerce_param(const Value& def, const Value& over, const Token& loc, const std::string& name) const;
    ModelAsset build_asset();

    std::string src_;
    CompileOptions opts_;
    std::vector<Token> toks_;
    size_t pos_ = 0;

    int stmt_count_ = 0;
    int depth_ = 0;
    std::map<std::string, Value> env_;
    std::map<std::string, Value> overrides_;
    std::set<std::string> overrides_used_;

    std::vector<Material> palette_;
    std::unordered_map<std::string, int32_t> palette_index_;
    std::map<std::string, GroupSpec> groups_;
    std::vector<SourcePart> sources_;

    bool geometry_created_ = false;
    bool units_set_ = false;
    float unit_scale_ = 1.0F;
    bool version_seen_ = false;
    bool any_statement_ = false;
    int auto_part_seq_ = 0;
    int param_count_ = 0;
};

// ---------------------------------------------------------------------------
// 基础解析工具
// ---------------------------------------------------------------------------
Token Compiler::expect_ident(const char* what) {
    if (!at(Tk::Ident)) err_here(std::string("期望") + what);
    return take();
}

void Compiler::expect_punct(char c, const char* what) {
    if (!at_punct(c)) err_here(std::string("期望 '") + c + "'" + (what ? std::string("（") + what + "）" : ""));
    take();
}

void Compiler::expect_newline_or_end() {
    if (at(Tk::Newline) || at(Tk::End)) return;
    err_here("语句之间需要换行或分号");
}

double Compiler::as_number(const Value& v, const Token& t, const char* what) const {
    if (v.type != Value::Type::Number || !std::isfinite(v.num)) {
        fail_at(t.line, t.col, std::string(what) + " 需要有限数字，实际是" + value_type_name(v.type));
    }
    return v.num;
}

int Compiler::as_int(const Value& v, const Token& t, const char* what) const {
    const double d = as_number(v, t, what);
    const double r = std::round(d);
    if (std::fabs(d - r) > 1e-9 || r < -2147483647.0 || r > 2147483647.0) {
        fail_at(t.line, t.col, std::string(what) + " 需要整数");
    }
    return (int)r;
}

bool Compiler::as_bool(const Value& v, const Token& t, const char* what) const {
    if (v.type == Value::Type::Bool) return v.boolean;
    if (v.type == Value::Type::Number) return v.num != 0.0;
    fail_at(t.line, t.col, std::string(what) + " 需要布尔值（true/false）");
}

std::string Compiler::as_string(const Value& v, const Token& t, const char* what) const {
    if (v.type != Value::Type::String) {
        fail_at(t.line, t.col, std::string(what) + " 需要字符串，实际是" + value_type_name(v.type));
    }
    return v.str;
}

std::vector<double> Compiler::as_tuple(const Value& v, size_t n, const Token& t, const char* what) const {
    if (v.type != Value::Type::Tuple || v.tuple.size() != n) {
        fail_at(t.line, t.col, std::string(what) + " 需要 " + std::to_string(n) + " 元组");
    }
    return v.tuple;
}

const ArgVal& Compiler::pos_arg(const Args& a, size_t i, const Token& loc, const char* fn) const {
    if (i >= a.pos.size()) {
        fail_at(loc.line, loc.col, std::string(fn) + " 缺少第 " + std::to_string(i + 1) + " 个位置参数");
    }
    return a.pos[i];
}

void Compiler::no_extra_pos(const Args& a, size_t used, const Token& loc, const char* fn) const {
    if (a.pos.size() > used) {
        const ArgVal& e = a.pos[used];
        fail_at(e.tok.line, e.tok.col, std::string(fn) + " 位置参数过多");
    }
}

void Compiler::check_named(const Args& a, std::initializer_list<const char*> allowed, const Token& loc,
                           const char* fn) const {
    for (const auto& [k, av] : a.named) {
        bool ok = false;
        for (const char* s : allowed) if (k == s) { ok = true; break; }
        if (!ok) {
            std::string list;
            for (const char* s : allowed) { if (!list.empty()) list += ", "; list += s; }
            fail_at(av.tok.line, av.tok.col, std::string(fn) + " 不支持参数 '" + k + "'（可用：" + list + "）");
        }
    }
}

// ---------------------------------------------------------------------------
// 参数 JSON
// ---------------------------------------------------------------------------
void Compiler::load_params_json() {
    if (opts_.params_json.empty()) return;
    bool only_ws = true;
    for (char c : opts_.params_json) {
        if (c != ' ' && c != '\t' && c != '\n' && c != '\r') { only_ws = false; break; }
    }
    if (only_ws) return;
    JsonParser jp(opts_.params_json);
    JVal root = jp.parse();
    if (root.kind != JVal::Kind::Obj) fail_at(1, 1, "params JSON 必须是对象");
    auto conv = [&](const std::string& key, const JVal& j) -> Value {
        switch (j.kind) {
            case JVal::Kind::Num: return Value::number(j.num);
            case JVal::Kind::Str: return Value::string(j.str);
            case JVal::Kind::Bool: return Value::boolean_value(j.b);
            case JVal::Kind::Arr: {
                std::vector<double> nums;
                for (const JVal& e : j.arr) {
                    if (e.kind != JVal::Kind::Num) {
                        fail_at(1, 1, "params JSON：参数 '" + key + "' 的数组只能包含数字");
                    }
                    nums.push_back(e.num);
                }
                if (nums.size() != 3 && nums.size() != 4) {
                    fail_at(1, 1, "params JSON：参数 '" + key + "' 的数组长度必须是 3 或 4");
                }
                return Value::tuple_value(std::move(nums));
            }
            default:
                fail_at(1, 1, "params JSON：参数 '" + key + "' 只支持数字/字符串/布尔/3-4 元组");
        }
    };
    for (const auto& [k, v] : root.obj) overrides_[k] = conv(k, v);
}

Value Compiler::coerce_param(const Value& def, const Value& over, const Token& loc,
                             const std::string& name) const {
    const bool same_kind = def.type == over.type;
    if (!same_kind) {
        fail_at(loc.line, loc.col, "参数 '" + name + "' 的覆盖类型与默认值不一致（默认" +
                                   value_type_name(def.type) + "，覆盖" + value_type_name(over.type) + "）");
    }
    if (def.type == Value::Type::Tuple && def.tuple.size() != over.tuple.size()) {
        fail_at(loc.line, loc.col, "参数 '" + name + "' 的元组长度与默认值不一致");
    }
    return over;
}

// ---------------------------------------------------------------------------
// 材质
// ---------------------------------------------------------------------------
struct MatPatch {
    bool color = false; double srgb[3] = { 1, 1, 1 }; double color_alpha = 1.0;
    bool alpha = false; double alpha_value = 1.0;
    bool metallic = false; double metallic_v = 0.0;
    bool roughness = false; double roughness_v = 0.5;
    bool emissive = false; double emissive_srgb[3] = { 0, 0, 0 };
    bool emissive_strength = false; double emissive_strength_v = 1.0;
    bool double_sided = false; bool double_sided_v = false;
    bool unlit = false; bool unlit_v = false;
    bool shading_model = false; int32_t shading_model_v = 0;
    bool alpha_mode = false; int32_t alpha_mode_v = 0;
    bool alpha_cutoff = false; double alpha_cutoff_v = 0.5;
    bool clearcoat = false; double clearcoat_v = 0.0;
    bool clearcoat_roughness = false; double clearcoat_roughness_v = 0.03;
    bool transmission = false; double transmission_v = 0.0;
    bool ior = false; double ior_v = 1.5;
    bool env_intensity = false; double env_intensity_v = 1.0;
    bool normal_scale = false; double normal_scale_v = 1.0;
    bool occlusion_strength = false; double occlusion_strength_v = 1.0;
    bool uv_scale = false; double uv_scale_v[2] = { 1, 1 };
    bool uv_offset = false; double uv_offset_v[2] = { 0, 0 };
    bool tex_base = false; std::string tex_base_v;
    bool tex_mr = false; std::string tex_mr_v;
    bool tex_normal = false; std::string tex_normal_v;
    bool tex_ao = false; std::string tex_ao_v;
    bool tex_emissive = false; std::string tex_emissive_v;
    bool tex_matcap = false; std::string tex_matcap_v;
};

bool parse_hex_color(const std::string& s, double out[4]) {
    if (s.size() < 4 || s[0] != '#') return false;
    std::string h = s.substr(1);
    for (char& c : h) {
        if (c >= 'A' && c <= 'F') c = (char)(c - 'A' + 'a');
        else if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    auto hex = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        return c - 'a' + 10;
    };
    if (h.size() == 3 || h.size() == 4) {
        out[0] = hex(h[0]) * 17.0 / 255.0;
        out[1] = hex(h[1]) * 17.0 / 255.0;
        out[2] = hex(h[2]) * 17.0 / 255.0;
        out[3] = h.size() == 4 ? hex(h[3]) * 17.0 / 255.0 : 1.0;
        return true;
    }
    if (h.size() == 6 || h.size() == 8) {
        out[0] = (hex(h[0]) * 16 + hex(h[1])) / 255.0;
        out[1] = (hex(h[2]) * 16 + hex(h[3])) / 255.0;
        out[2] = (hex(h[4]) * 16 + hex(h[5])) / 255.0;
        out[3] = h.size() == 8 ? (hex(h[6]) * 16 + hex(h[7])) / 255.0 : 1.0;
        return true;
    }
    return false;
}

void parse_color_value(const Value& v, const Token& t, const char* what, double out[4]) {
    if (v.type == Value::Type::String) {
        if (!parse_hex_color(v.str, out)) {
            fail_at(t.line, t.col, std::string(what) + " 不是合法颜色（用 #rrggbb / #rrggbbaa 或 3-4 元组）");
        }
        return;
    }
    if (v.type == Value::Type::Tuple && (v.tuple.size() == 3 || v.tuple.size() == 4)) {
        for (size_t i = 0; i < v.tuple.size(); ++i) {
            if (!std::isfinite(v.tuple[i])) fail_at(t.line, t.col, std::string(what) + " 含 NaN/Inf");
            out[i] = std::clamp(v.tuple[i], 0.0, 1.0);
        }
        if (v.tuple.size() == 3) out[3] = 1.0;
        return;
    }
    fail_at(t.line, t.col, std::string(what) + " 需要 #rrggbb 字符串或 3-4 元组");
}

int32_t parse_shading_model(const Value& v, const Token& t) {
    if (v.type == Value::Type::Number) {
        const int i = (int)std::llround(v.num);
        if (i < 0 || i > 9) fail_at(t.line, t.col, "shading_model 数字必须在 0..9");
        return i;
    }
    if (v.type == Value::Type::String) {
        const std::string s = lower_ascii(v.str);
        if (s == "standard") return 0;
        if (s == "physical") return 1;
        if (s == "basic" || s == "unlit") return 2;
        if (s == "lambert") return 3;
        if (s == "phong") return 4;
        if (s == "toon") return 5;
        if (s == "normal") return 6;
        if (s == "matcap") return 7;
        if (s == "depth") return 8;
        if (s == "shadow") return 9;
        fail_at(t.line, t.col, "未知 shading_model '" + v.str + "'");
    }
    fail_at(t.line, t.col, "shading_model 需要字符串或整数");
}

int32_t parse_alpha_mode(const Value& v, const Token& t) {
    if (v.type == Value::Type::Number) {
        const int i = (int)std::llround(v.num);
        if (i < 0 || i > 2) fail_at(t.line, t.col, "alpha_mode 数字必须在 0..2（opaque/mask/blend）");
        return i;
    }
    if (v.type == Value::Type::String) {
        const std::string s = lower_ascii(v.str);
        if (s == "opaque") return 0;
        if (s == "mask" || s == "cutout") return 1;
        if (s == "blend") return 2;
        fail_at(t.line, t.col, "未知 alpha_mode '" + v.str + "'（opaque/mask/blend）");
    }
    fail_at(t.line, t.col, "alpha_mode 需要字符串或整数");
}

std::pair<double, double> parse_vec2(const Value& v, const Token& t, const char* what) {
    if (v.type == Value::Type::Number) return { v.num, v.num };
    if (v.type == Value::Type::Tuple && v.tuple.size() == 2) return { v.tuple[0], v.tuple[1] };
    fail_at(t.line, t.col, std::string(what) + " 需要数字或 2 元组");
}

double value_number(const Value& v, const Token& t, const char* what) {
    if (v.type != Value::Type::Number || !std::isfinite(v.num)) {
        fail_at(t.line, t.col, std::string(what) + " 需要有限数字，实际是" + value_type_name(v.type));
    }
    return v.num;
}

bool value_bool(const Value& v, const Token& t, const char* what) {
    if (v.type == Value::Type::Bool) return v.boolean;
    if (v.type == Value::Type::Number) return v.num != 0.0;
    fail_at(t.line, t.col, std::string(what) + " 需要布尔值（true/false）");
}

std::string value_string(const Value& v, const Token& t, const char* what) {
    if (v.type != Value::Type::String) {
        fail_at(t.line, t.col, std::string(what) + " 需要字符串，实际是" + value_type_name(v.type));
    }
    return v.str;
}

// ---------------------------------------------------------------------------
// 几何算子参数：轴/模式/平面选择器与 2D/3D 坐标列表
// ---------------------------------------------------------------------------
int parse_axis_symbol(const Value& v, const Token& t, const char* what) {
    if (v.type != Value::Type::String) {
        fail_at(t.line, t.col, std::string(what) + " 需要轴 x/y/z（字符串或裸符号 x/y/z），实际是" +
                                       value_type_name(v.type));
    }
    const std::string s = lower_ascii(v.str);
    if (s == "x") return 0;
    if (s == "y") return 1;
    if (s == "z") return 2;
    fail_at(t.line, t.col, std::string(what) + " 只支持 x/y/z，实际 '" + v.str + "'");
}

int parse_align_mode_symbol(const Value& v, const Token& t, const char* what) {
    if (v.type != Value::Type::String) {
        fail_at(t.line, t.col, std::string(what) + " 需要 min/center/max（字符串或裸符号），实际是" +
                                       value_type_name(v.type));
    }
    const std::string s = lower_ascii(v.str);
    if (s == "min") return 0;
    if (s == "center") return 1;
    if (s == "max") return 2;
    fail_at(t.line, t.col, std::string(what) + " 只支持 min/center/max，实际 '" + v.str + "'");
}

Plane2D parse_plane_symbol(const Value& v, const Token& t, const char* what) {
    if (v.type != Value::Type::String) {
        fail_at(t.line, t.col, std::string(what) + " 需要 \"xy\" / \"xz\" / \"yz\" 字符串，实际是" +
                                       value_type_name(v.type));
    }
    const std::string s = lower_ascii(v.str);
    if (s == "xy") return Plane2D::XY;
    if (s == "xz") return Plane2D::XZ;
    if (s == "yz") return Plane2D::YZ;
    fail_at(t.line, t.col, std::string(what) + " 只支持 \"xy\" / \"xz\" / \"yz\"，实际 '" + v.str + "'");
}

std::vector<Vec2> as_vec2_list(const Value& v, const Token& t, const char* what) {
    if (v.type != Value::Type::List) {
        fail_at(t.line, t.col, std::string(what) + " 需要由 (u,v) 二元组组成的列表，实际是" +
                                       value_type_name(v.type));
    }
    std::vector<Vec2> out;
    out.reserve(v.list.size());
    for (size_t i = 0; i < v.list.size(); ++i) {
        const Value& e = v.list[i];
        if (e.type != Value::Type::Tuple || e.tuple.size() != 2) {
            fail_at(t.line, t.col, std::string(what) + " 的第 " + std::to_string(i + 1) +
                                           " 项必须是 (u,v) 二元组");
        }
        if (!std::isfinite(e.tuple[0]) || !std::isfinite(e.tuple[1])) {
            fail_at(t.line, t.col, std::string(what) + " 含 NaN/Inf");
        }
        out.push_back(Vec2{ (float)e.tuple[0], (float)e.tuple[1] });
    }
    return out;
}

std::vector<Vec3> as_vec3_list(const Value& v, const Token& t, const char* what) {
    if (v.type != Value::Type::List) {
        fail_at(t.line, t.col, std::string(what) + " 需要由 (x,y,z) 三元组组成的列表，实际是" +
                                       value_type_name(v.type));
    }
    std::vector<Vec3> out;
    out.reserve(v.list.size());
    for (size_t i = 0; i < v.list.size(); ++i) {
        const Value& e = v.list[i];
        if (e.type != Value::Type::Tuple || e.tuple.size() != 3) {
            fail_at(t.line, t.col, std::string(what) + " 的第 " + std::to_string(i + 1) +
                                           " 项必须是 (x,y,z) 三元组");
        }
        if (!std::isfinite(e.tuple[0]) || !std::isfinite(e.tuple[1]) || !std::isfinite(e.tuple[2])) {
            fail_at(t.line, t.col, std::string(what) + " 含 NaN/Inf");
        }
        out.push_back(Vec3{ (float)e.tuple[0], (float)e.tuple[1], (float)e.tuple[2] });
    }
    return out;
}

std::vector<std::vector<Vec2>> as_holes_list(const Value& v, const Token& t, const char* what) {
    if (v.type != Value::Type::List) {
        fail_at(t.line, t.col, std::string(what) +
                                       " 需要由多个 2D 轮廓组成的列表（每个轮廓是 (u,v) 二元组列表），实际是" +
                                       value_type_name(v.type));
    }
    std::vector<std::vector<Vec2>> out;
    out.reserve(v.list.size());
    for (size_t i = 0; i < v.list.size(); ++i) {
        const std::string sub = std::string(what) + " 的第 " + std::to_string(i + 1) + " 个洞";
        out.push_back(as_vec2_list(v.list[i], t, sub.c_str()));
    }
    return out;
}

std::vector<LoftSection> as_loft_sections(const Value& v, const Token& t) {
    if (v.type != Value::Type::List) {
        fail_at(t.line, t.col, "loft 的 sections 需要 [(y, profile), ...] 列表，实际是" +
                                       std::string(value_type_name(v.type)));
    }
    std::vector<LoftSection> out;
    out.reserve(v.list.size());
    for (size_t i = 0; i < v.list.size(); ++i) {
        const Value& sec = v.list[i];
        const std::string idx = "loft 的 sections 第 " + std::to_string(i + 1) + " 项";
        // `(y, profile)` 含非数字元素，解析为 2 元素列表；也接受 `[y, profile]`。
        if (sec.type != Value::Type::List || sec.list.size() != 2) {
            fail_at(t.line, t.col, idx + " 需要 (y, profile)：y 为数字，profile 为 (x,z) 二元组列表");
        }
        if (sec.list[0].type != Value::Type::Number || !std::isfinite(sec.list[0].num)) {
            fail_at(t.line, t.col, idx + " 的 y 必须是有限数字，实际是" +
                                           value_type_name(sec.list[0].type));
        }
        LoftSection s;
        s.y = (float)sec.list[0].num;
        s.profile = as_vec2_list(sec.list[1], t, (idx + " 的 profile").c_str());
        out.push_back(std::move(s));
    }
    return out;
}

bool looks_like_at_value(const Value& v) {
    if (v.type == Value::Type::Tuple) return v.tuple.size() == 3;
    if (v.type != Value::Type::List || v.list.empty()) return false;
    for (const Value& e : v.list) {
        if (e.type != Value::Type::Tuple || e.tuple.size() != 3) return false;
    }
    return true;
}

/* at：单个 (x,y,z) 或 [(x,y,z), ...]；空列表拒绝；上限同 inst。 */
std::vector<std::array<double, 3>> parse_at_triples(const Value& v, const Token& t, const char* what) {
    std::vector<std::array<double, 3>> out;
    auto push_one = [&](const Value& e) {
        if (!std::isfinite(e.tuple[0]) || !std::isfinite(e.tuple[1]) || !std::isfinite(e.tuple[2])) {
            fail_at(t.line, t.col, std::string(what) + " 含 NaN/Inf");
        }
        out.push_back({ e.tuple[0], e.tuple[1], e.tuple[2] });
    };
    if (v.type == Value::Type::Tuple) {
        if (v.tuple.size() != 3) {
            fail_at(t.line, t.col, std::string(what) + " 需要 (x,y,z) 三元组");
        }
        push_one(v);
        return out;
    }
    if (v.type != Value::Type::List) {
        fail_at(t.line, t.col, std::string(what) + " 需要 (x,y,z) 三元组或三元组列表，实际是" +
                                       value_type_name(v.type));
    }
    if (v.list.empty()) fail_at(t.line, t.col, std::string(what) + " 不能为空列表");
    if (v.list.size() > (size_t)kMqmMaxPlacements) {
        fail_at(t.line, t.col, std::string(what) + " 的数量超过上限 " + std::to_string(kMqmMaxPlacements));
    }
    for (size_t i = 0; i < v.list.size(); ++i) {
        const Value& e = v.list[i];
        if (e.type != Value::Type::Tuple || e.tuple.size() != 3) {
            fail_at(t.line, t.col, std::string(what) + " 的第 " + std::to_string(i + 1) +
                                           " 项必须是 (x,y,z) 三元组");
        }
        push_one(e);
    }
    return out;
}

MatPatch build_mat_patch(const Args& args, const Token& loc) {
    static const std::set<std::string> kAllowed = {
        "color", "alpha", "metallic", "roughness", "emissive", "emissive_strength",
        "double_sided", "unlit", "shading_model", "alpha_mode", "alpha_cutoff", "clearcoat",
        "clearcoat_roughness", "transmission", "ior", "env_intensity", "normal_scale",
        "occlusion_strength", "uv_scale", "uv_offset", "texture", "base_color_texture",
        "normal_texture", "metallic_roughness_texture", "occlusion_texture", "emissive_texture",
        "matcap_texture",
    };
    for (const auto& [k, av] : args.named) {
        if (kAllowed.find(k) == kAllowed.end()) {
            fail_at(av.tok.line, av.tok.col, "mat 不支持参数 '" + k + "'");
        }
    }
    if (args.named.count("texture") && args.named.count("base_color_texture")) {
        fail_at(loc.line, loc.col, "mat 的 texture 与 base_color_texture 只能二选一");
    }
    if (args.named.count("unlit") && args.named.count("shading_model")) {
        fail_at(loc.line, loc.col, "mat 的 unlit 与 shading_model 只能二选一");
    }
    MatPatch p;
    auto get = [&](const char* k) -> const ArgVal* {
        auto it = args.named.find(k);
        return it == args.named.end() ? nullptr : &it->second;
    };
    if (const ArgVal* a = get("color")) {
        double c[4];
        parse_color_value(a->value, a->tok, "color", c);
        p.color = true;
        p.srgb[0] = c[0]; p.srgb[1] = c[1]; p.srgb[2] = c[2];
        p.color_alpha = c[3];
    }
    if (const ArgVal* a = get("alpha")) {
        p.alpha = true;
        p.alpha_value = std::clamp(value_number(a->value, a->tok, "alpha"), 0.0, 1.0);
    }
    if (const ArgVal* a = get("metallic")) {
        p.metallic = true;
        p.metallic_v = std::clamp(value_number(a->value, a->tok, "metallic"), 0.0, 1.0);
    }
    if (const ArgVal* a = get("roughness")) {
        p.roughness = true;
        p.roughness_v = std::clamp(value_number(a->value, a->tok, "roughness"), 0.02, 1.0);
    }
    if (const ArgVal* a = get("emissive")) {
        double c[4];
        parse_color_value(a->value, a->tok, "emissive", c);
        p.emissive = true;
        p.emissive_srgb[0] = c[0]; p.emissive_srgb[1] = c[1]; p.emissive_srgb[2] = c[2];
    }
    if (const ArgVal* a = get("emissive_strength")) {
        p.emissive_strength = true;
        p.emissive_strength_v = value_number(a->value, a->tok, "emissive_strength");
        if (p.emissive_strength_v < 0.0) fail_at(a->tok.line, a->tok.col, "emissive_strength 必须 >= 0");
    }
    if (const ArgVal* a = get("double_sided")) {
        p.double_sided = true;
        p.double_sided_v = value_bool(a->value, a->tok, "double_sided");
    }
    if (const ArgVal* a = get("unlit")) {
        p.unlit = true;
        p.unlit_v = value_bool(a->value, a->tok, "unlit");
    }
    if (const ArgVal* a = get("shading_model")) {
        p.shading_model = true;
        p.shading_model_v = parse_shading_model(a->value, a->tok);
    }
    if (const ArgVal* a = get("alpha_mode")) {
        p.alpha_mode = true;
        p.alpha_mode_v = parse_alpha_mode(a->value, a->tok);
    }
    if (const ArgVal* a = get("alpha_cutoff")) {
        p.alpha_cutoff = true;
        p.alpha_cutoff_v = std::clamp(value_number(a->value, a->tok, "alpha_cutoff"), 0.0, 1.0);
    }
    if (const ArgVal* a = get("clearcoat")) {
        p.clearcoat = true;
        p.clearcoat_v = std::clamp(value_number(a->value, a->tok, "clearcoat"), 0.0, 1.0);
    }
    if (const ArgVal* a = get("clearcoat_roughness")) {
        p.clearcoat_roughness = true;
        p.clearcoat_roughness_v = std::clamp(value_number(a->value, a->tok, "clearcoat_roughness"), 0.0, 1.0);
    }
    if (const ArgVal* a = get("transmission")) {
        p.transmission = true;
        p.transmission_v = std::clamp(value_number(a->value, a->tok, "transmission"), 0.0, 1.0);
    }
    if (const ArgVal* a = get("ior")) {
        p.ior = true;
        p.ior_v = value_number(a->value, a->tok, "ior");
        if (p.ior_v <= 0.0) fail_at(a->tok.line, a->tok.col, "ior 必须 > 0");
    }
    if (const ArgVal* a = get("env_intensity")) {
        p.env_intensity = true;
        p.env_intensity_v = value_number(a->value, a->tok, "env_intensity");
        if (p.env_intensity_v < 0.0) fail_at(a->tok.line, a->tok.col, "env_intensity 必须 >= 0");
    }
    if (const ArgVal* a = get("normal_scale")) {
        p.normal_scale = true;
        p.normal_scale_v = value_number(a->value, a->tok, "normal_scale");
    }
    if (const ArgVal* a = get("occlusion_strength")) {
        p.occlusion_strength = true;
        p.occlusion_strength_v = std::clamp(value_number(a->value, a->tok, "occlusion_strength"), 0.0, 1.0);
    }
    if (const ArgVal* a = get("uv_scale")) {
        p.uv_scale = true;
        auto uv = parse_vec2(a->value, a->tok, "uv_scale");
        p.uv_scale_v[0] = uv.first; p.uv_scale_v[1] = uv.second;
    }
    if (const ArgVal* a = get("uv_offset")) {
        p.uv_offset = true;
        auto uv = parse_vec2(a->value, a->tok, "uv_offset");
        p.uv_offset_v[0] = uv.first; p.uv_offset_v[1] = uv.second;
    }
    auto tex = [&](const char* key, bool& flag, std::string& out) {
        if (const ArgVal* a = get(key)) {
            flag = true;
            out = value_string(a->value, a->tok, key);
        }
    };
    tex("texture", p.tex_base, p.tex_base_v);
    tex("base_color_texture", p.tex_base, p.tex_base_v);
    tex("normal_texture", p.tex_normal, p.tex_normal_v);
    tex("metallic_roughness_texture", p.tex_mr, p.tex_mr_v);
    tex("occlusion_texture", p.tex_ao, p.tex_ao_v);
    tex("emissive_texture", p.tex_emissive, p.tex_emissive_v);
    tex("matcap_texture", p.tex_matcap, p.tex_matcap_v);
    return p;
}

Material apply_mat_patch(const std::string& name, const MatPatch& p) {
    Material m = default_material(name);
    if (p.color) {
        m.base_color[0] = (float)srgb_to_linear(p.srgb[0]);
        m.base_color[1] = (float)srgb_to_linear(p.srgb[1]);
        m.base_color[2] = (float)srgb_to_linear(p.srgb[2]);
    }
    if (p.color || p.alpha) {
        const double ca = p.color ? p.color_alpha : 1.0;
        const double aa = p.alpha ? p.alpha_value : 1.0;
        m.base_color[3] = (float)std::clamp(ca * aa, 0.0, 1.0);
    }
    if (p.metallic) m.metallic = (float)p.metallic_v;
    if (p.roughness) m.roughness = (float)p.roughness_v;
    if (p.emissive) {
        m.emissive[0] = (float)srgb_to_linear(p.emissive_srgb[0]);
        m.emissive[1] = (float)srgb_to_linear(p.emissive_srgb[1]);
        m.emissive[2] = (float)srgb_to_linear(p.emissive_srgb[2]);
    }
    if (p.emissive_strength) m.emissive_intensity = (float)p.emissive_strength_v;
    if (p.double_sided) {
        m.double_sided = p.double_sided_v;
        m.side = p.double_sided_v ? 2 : 0;
    }
    if (p.unlit) m.shading_model = p.unlit_v ? 2 : 0;
    if (p.shading_model) m.shading_model = p.shading_model_v;
    if (p.alpha_mode) m.alpha_mode = p.alpha_mode_v;
    if (p.alpha_cutoff) m.alpha_cutoff = (float)p.alpha_cutoff_v;
    if (p.clearcoat) m.clearcoat = (float)p.clearcoat_v;
    if (p.clearcoat_roughness) m.clearcoat_roughness = (float)p.clearcoat_roughness_v;
    if (p.transmission) m.transmission_factor = (float)p.transmission_v;
    if (p.ior) m.ior = (float)p.ior_v;
    if (p.env_intensity) m.env_intensity = (float)p.env_intensity_v;
    if (p.normal_scale) m.normal_scale = (float)p.normal_scale_v;
    if (p.occlusion_strength) m.occlusion_strength = (float)p.occlusion_strength_v;
    if (p.uv_scale) { m.uv_scale[0] = (float)p.uv_scale_v[0]; m.uv_scale[1] = (float)p.uv_scale_v[1]; }
    if (p.uv_offset) { m.uv_offset[0] = (float)p.uv_offset_v[0]; m.uv_offset[1] = (float)p.uv_offset_v[1]; }
    if (p.tex_base) m.base_color_texture = p.tex_base_v;
    if (p.tex_mr) m.metallic_roughness_texture = p.tex_mr_v;
    if (p.tex_normal) m.normal_texture = p.tex_normal_v;
    if (p.tex_ao) m.occlusion_texture = p.tex_ao_v;
    if (p.tex_emissive) m.emissive_texture = p.tex_emissive_v;
    if (p.tex_matcap) m.matcap_texture = p.tex_matcap_v;
    // alpha < 1 且没有显式 alpha_mode 时自动进 Blend；显式 alpha_mode 优先。
    if (!p.alpha_mode && (p.color || p.alpha) && m.base_color[3] < 0.999999F) m.alpha_mode = 2;
    return m;
}

bool material_matches(const Material& existing, const Material& cand, const MatPatch& p) {
    auto eqf = [](float a, float b) { return approx_eq(a, b); };
    if (p.color) {
        for (int i = 0; i < 4; ++i) if (!eqf(existing.base_color[i], cand.base_color[i])) return false;
    } else if (p.alpha) {
        if (!eqf(existing.base_color[3], cand.base_color[3])) return false;
    }
    if ((p.color || p.alpha) && !p.alpha_mode && cand.alpha_mode == 2 && existing.alpha_mode != 2) return false;
    if (p.metallic && !eqf(existing.metallic, cand.metallic)) return false;
    if (p.roughness && !eqf(existing.roughness, cand.roughness)) return false;
    if (p.emissive) {
        for (int i = 0; i < 3; ++i) if (!eqf(existing.emissive[i], cand.emissive[i])) return false;
    }
    if (p.emissive_strength && !eqf(existing.emissive_intensity, cand.emissive_intensity)) return false;
    if (p.double_sided && (existing.double_sided != cand.double_sided || existing.side != cand.side)) return false;
    if ((p.unlit || p.shading_model) && existing.shading_model != cand.shading_model) return false;
    if (p.alpha_mode && existing.alpha_mode != cand.alpha_mode) return false;
    if (p.alpha_cutoff && !eqf(existing.alpha_cutoff, cand.alpha_cutoff)) return false;
    if (p.clearcoat && !eqf(existing.clearcoat, cand.clearcoat)) return false;
    if (p.clearcoat_roughness && !eqf(existing.clearcoat_roughness, cand.clearcoat_roughness)) return false;
    if (p.transmission && !eqf(existing.transmission_factor, cand.transmission_factor)) return false;
    if (p.ior && !eqf(existing.ior, cand.ior)) return false;
    if (p.env_intensity && !eqf(existing.env_intensity, cand.env_intensity)) return false;
    if (p.normal_scale && !eqf(existing.normal_scale, cand.normal_scale)) return false;
    if (p.occlusion_strength && !eqf(existing.occlusion_strength, cand.occlusion_strength)) return false;
    if (p.uv_scale && (!eqf(existing.uv_scale[0], cand.uv_scale[0]) || !eqf(existing.uv_scale[1], cand.uv_scale[1]))) return false;
    if (p.uv_offset && (!eqf(existing.uv_offset[0], cand.uv_offset[0]) || !eqf(existing.uv_offset[1], cand.uv_offset[1]))) return false;
    if (p.tex_base && existing.base_color_texture != cand.base_color_texture) return false;
    if (p.tex_mr && existing.metallic_roughness_texture != cand.metallic_roughness_texture) return false;
    if (p.tex_normal && existing.normal_texture != cand.normal_texture) return false;
    if (p.tex_ao && existing.occlusion_texture != cand.occlusion_texture) return false;
    if (p.tex_emissive && existing.emissive_texture != cand.emissive_texture) return false;
    if (p.tex_matcap && existing.matcap_texture != cand.matcap_texture) return false;
    return true;
}

}  // namespace

int32_t Compiler::find_or_define_material(const std::string& name, const Args* named_args, bool /*piped*/,
                                          const Token& loc) {
    if (!valid_material_name(name)) {
        fail_at(loc.line, loc.col, "材质名非法 '" + name + "'（字母/数字/_ . -，且不能含 /）");
    }
    MatPatch patch;
    if (named_args) patch = build_mat_patch(*named_args, loc);
    auto it = palette_index_.find(name);
    if (it != palette_index_.end()) {
        const Material& existing = palette_[(size_t)it->second];
        if (!named_args || named_args->named.empty()) return it->second;
        const Material cand = apply_mat_patch(name, patch);
        if (!material_matches(existing, cand, patch)) {
            fail_at(loc.line, loc.col, "材质 '" + name + "' 已定义且参数不同（同名材质首个定义生效）");
        }
        return it->second;
    }
    if ((int)palette_.size() >= kMqmMaxMaterials) {
        fail_at(loc.line, loc.col, "材质数量超过上限 " + std::to_string(kMqmMaxMaterials));
    }
    Material m = apply_mat_patch(name, patch);
    const int32_t idx = (int32_t)palette_.size();
    palette_.push_back(std::move(m));
    palette_index_[name] = idx;
    return idx;
}

int32_t Compiler::ensure_default_material(const Token& loc) {
    auto it = palette_index_.find("default");
    if (it != palette_index_.end()) return it->second;
    if ((int)palette_.size() >= kMqmMaxMaterials) {
        fail_at(loc.line, loc.col, "材质数量超过上限 " + std::to_string(kMqmMaxMaterials));
    }
    const int32_t idx = (int32_t)palette_.size();
    palette_.push_back(default_material("default"));
    palette_index_["default"] = idx;
    return idx;
}

Value Compiler::mat_op(Args& args, const Token& loc) {
    size_t base = 0;
    bool piped = false;
    if (!args.pos.empty() && args.pos[0].value.type == Value::Type::Mesh) {
        piped = true;
        base = 1;
    }
    const ArgVal& name_arg = pos_arg(args, base, loc, "mat");
    no_extra_pos(args, base + 1, loc, "mat");
    const std::string name = as_string(name_arg.value, name_arg.tok, "mat 的材质名");
    const int32_t idx = find_or_define_material(name, &args, piped, loc);
    if (!piped) return Value{};
    auto copy = std::make_shared<MeshValue>(*args.pos[0].value.mesh);
    copy->material = idx;
    return Value::mesh_value(copy);
}

// ---------------------------------------------------------------------------
// 分组 / 单位
// ---------------------------------------------------------------------------
static GroupSpec parse_group_pivot(const Value& v, const Token& t) {
    GroupSpec spec;
    spec.has_pivot = true;
    if (v.type == Value::Type::String) {
        const std::string s = lower_ascii(v.str);
        if (s == "origin") spec.kind = GroupSpec::PivotKind::Origin;
        else if (s == "base") spec.kind = GroupSpec::PivotKind::Base;
        else if (s == "center") spec.kind = GroupSpec::PivotKind::Center;
        else fail_at(t.line, t.col, "group pivot 只支持 \"origin\" / \"base\" / \"center\" 或 (x,y,z)");
        return spec;
    }
    if (v.type == Value::Type::Tuple && v.tuple.size() == 3) {
        spec.kind = GroupSpec::PivotKind::Explicit;
        for (int i = 0; i < 3; ++i) {
            if (!std::isfinite(v.tuple[i])) fail_at(t.line, t.col, "group pivot 含 NaN/Inf");
            spec.xyz[i] = v.tuple[i];
        }
        return spec;
    }
    fail_at(t.line, t.col, "group pivot 只支持 \"origin\" / \"base\" / \"center\" 或 (x,y,z)");
}

static bool same_pivot(const GroupSpec& a, const GroupSpec& b) {
    if (a.kind != b.kind) return false;
    if (a.kind != GroupSpec::PivotKind::Explicit) return true;
    for (int i = 0; i < 3; ++i) if (!approx_eq(a.xyz[i], b.xyz[i])) return false;
    return true;
}

std::string Compiler::declare_group(const std::string& raw, const Value* pivot, const Token& loc) {
    if (raw.empty()) fail_at(loc.line, loc.col, "group 路径不能为空");
    std::vector<std::string> segs;
    size_t start = 0;
    while (start <= raw.size()) {
        const size_t slash = raw.find('/', start);
        const std::string seg = raw.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
        if (seg.empty() || seg == "." || seg == "..") {
            fail_at(loc.line, loc.col, "group 路径非法 '" + raw + "'（不能有空段/./..）");
        }
        if (seg.find_first_of(" \t\r\n") != std::string::npos) {
            fail_at(loc.line, loc.col, "group 路径段不能包含空白 '" + seg + "'");
        }
        segs.push_back(seg);
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
    std::string path;
    for (const std::string& seg : segs) {
        if (!path.empty()) path += '/';
        path += seg;
        if (groups_.find(path) == groups_.end()) {
            if ((int)groups_.size() >= kMqmMaxGroups) {
                fail_at(loc.line, loc.col, "分组数量超过上限 " + std::to_string(kMqmMaxGroups));
            }
            groups_[path] = GroupSpec{};
        }
    }
    if (pivot != nullptr) {
        GroupSpec want = parse_group_pivot(*pivot, loc);
        GroupSpec& cur = groups_[path];
        if (cur.has_pivot && !same_pivot(cur, want)) {
            fail_at(loc.line, loc.col, "分组 '" + path + "' 的 pivot 已被定义为不同值");
        }
        cur = want;
        cur.has_pivot = true;
    }
    return path;
}

Value Compiler::group_op(Args& args, const Token& loc) {
    size_t base = 0;
    bool piped = false;
    if (!args.pos.empty() && args.pos[0].value.type == Value::Type::Mesh) {
        piped = true;
        base = 1;
    }
    const ArgVal& path_arg = pos_arg(args, base, loc, "group");
    no_extra_pos(args, base + 1, loc, "group");
    check_named(args, { "pivot" }, loc, "group");
    const std::string raw = as_string(path_arg.value, path_arg.tok, "group 路径");
    const Value* pivot = nullptr;
    Value computed_pivot;
    if (auto it = args.named.find("pivot"); it != args.named.end()) {
        pivot = &it->second.value;
        // pivot="base"/"center" 绑定到**当前被分组的网格**的包围盒（与 Sculta 语义一致）；
        // 这样同一分组里后续追加的几何（如炮管）不会改变已经设定的枢轴。
        if (piped && pivot->type == Value::Type::String) {
            const std::string s = lower_ascii(pivot->str);
            if (s == "base" || s == "center") {
                const MeshBounds b = mesh_bounds(args.pos[0].value.mesh->geo);
                const double cx = ((double)b.min[0] + (double)b.max[0]) * 0.5;
                const double cy = s == "base" ? (double)b.min[1] : ((double)b.min[1] + (double)b.max[1]) * 0.5;
                const double cz = ((double)b.min[2] + (double)b.max[2]) * 0.5;
                computed_pivot = Value::tuple_value({ cx, cy, cz });
                pivot = &computed_pivot;
            }
        }
    }
    const std::string path = declare_group(raw, pivot, loc);
    if (!piped) return Value{};
    auto copy = std::make_shared<MeshValue>(*args.pos[0].value.mesh);
    copy->group = path;
    return Value::mesh_value(copy);
}

void Compiler::parse_units(const std::string& u, const Token& loc) {
    if (geometry_created_) fail_at(loc.line, loc.col, "units() 必须写在任何几何之前");
    if (units_set_) fail_at(loc.line, loc.col, "units() 只能出现一次");
    const std::string s = lower_ascii(u);
    float scale = 1.0F;
    if (s == "m") scale = 1.0F;
    else if (s == "cm") scale = 0.01F;
    else if (s == "mm") scale = 0.001F;
    else if (s == "um") scale = 0.000001F;
    else if (s == "in") scale = 0.0254F;
    else if (s == "ft") scale = 0.3048F;
    else fail_at(loc.line, loc.col, "units 只支持 m/cm/mm/um/in/ft，实际 '" + u + "'");
    units_set_ = true;
    unit_scale_ = scale;
}

// ---------------------------------------------------------------------------
// 表达式解析（解析即求值）
// ---------------------------------------------------------------------------
Args Compiler::parse_call_args() {
    Args args;
    expect_punct('(', "函数参数");
    skip_newlines();
    if (at_punct(')')) {
        take();
        return args;
    }
    bool seen_kw = false;
    for (;;) {
        skip_newlines();
        const size_t save = pos_;
        bool is_kw = false;
        Token key_tok;
        if (at(Tk::Ident)) {
            key_tok = take();
            skip_newlines();
            if (at_punct('=')) {
                take();
                skip_newlines();
                is_kw = true;
            } else {
                pos_ = save;
                key_tok = Token{};
            }
        }
        if (is_kw) {
            seen_kw = true;
            if (args.named.count(key_tok.text)) {
                fail_at(key_tok.line, key_tok.col, "参数 '" + key_tok.text + "' 重复");
            }
            Value v = parse_expr();
            args.named[key_tok.text] = ArgVal{ std::move(v), key_tok };
        } else {
            if (seen_kw) err_here("位置参数不能出现在关键字参数之后");
            const Token start_tok = peek();
            Value v = parse_expr();
            args.pos.push_back(ArgVal{ std::move(v), start_tok });
        }
        skip_newlines();
        if (at_punct(',')) {
            take();
            skip_newlines();
            if (at_punct(')')) { take(); break; }
            continue;
        }
        if (at_punct(')')) { take(); break; }
        err_here("函数参数缺少 ',' 或 ')'");
    }
    return args;
}

Value Compiler::parse_primary() {
    const Token t = peek();
    if (t.kind == Tk::Number) {
        take();
        return Value::number(t.num);
    }
    if (t.kind == Tk::String) {
        take();
        return Value::string(t.text);
    }
    if (t.kind == Tk::Punct && t.punct == '(') {
        take();
        skip_newlines();
        if (at_punct(')')) err_here("空括号不是合法表达式");
        Value first = parse_expr();
        skip_newlines();
        if (at_punct(',')) {
            std::vector<Value> items;
            items.push_back(std::move(first));
            while (at_punct(',')) {
                take();
                skip_newlines();
                if (at_punct(')')) break;
                items.push_back(parse_expr());
                skip_newlines();
            }
            expect_punct(')', "元组");
            // 全数字 → 元组（坐标/at/rot）；含非数字（如 loft 的 (y, profile)）→ 2 元素列表。
            bool all_numbers = true;
            for (const Value& it : items) {
                if (it.type != Value::Type::Number) { all_numbers = false; break; }
            }
            if (all_numbers) {
                std::vector<double> nums;
                nums.reserve(items.size());
                for (const Value& it : items) nums.push_back(it.num);
                return Value::tuple_value(std::move(nums));
            }
            return Value::list_value(std::move(items));
        }
        expect_punct(')', "括号");
        return first;
    }
    if (t.kind == Tk::Punct && t.punct == '[') {
        take();
        skip_newlines();
        std::vector<Value> items;
        if (at_punct(']')) {
            take();
            return Value::list_value(std::move(items));
        }
        for (;;) {
            skip_newlines();
            items.push_back(parse_expr());
            skip_newlines();
            if (at_punct(',')) {
                take();
                skip_newlines();
                if (at_punct(']')) { take(); break; }
                continue;
            }
            expect_punct(']', "列表");
            break;
        }
        return Value::list_value(std::move(items));
    }
    if (t.kind == Tk::Ident) {
        take();
        if (at_punct('(')) {
            if (is_unsupported_name(t.text)) fail_unsupported(t.text, t);
            Args args = parse_call_args();
            return call_function(t.text, args, t);
        }
        if (t.text == "true") return Value::boolean_value(true);
        if (t.text == "false") return Value::boolean_value(false);
        if (t.text == "pi") return Value::number(kPi);
        auto it = env_.find(t.text);
        if (it != env_.end()) return it->second;
        if (is_selector_symbol(t.text)) return Value::string(t.text);
        if (is_unsupported_name(t.text)) {
            fail_at(t.line, t.col, "MQM v1 不支持 '" + t.text + "'");
        }
        fail_at(t.line, t.col, "未定义变量 '" + t.text + "'");
    }
    if (t.kind == Tk::Newline) err_here("表达式不完整（此处需要值）");
    fail_at(t.line, t.col, "需要表达式");
}

Value Compiler::parse_unary() {
    if (at_punct('-') || at_punct('+')) {
        const Token op = take();
        const Token vt = peek();
        Value v = parse_unary();
        const double d = as_number(v, vt, "一元运算");
        return Value::number(op.punct == '-' ? -d : d);
    }
    return parse_primary();
}

Value Compiler::parse_mul() {
    Value lhs = parse_unary();
    for (;;) {
        if (!(at_punct('*') || at_punct('/') || at_punct('%'))) break;
        const Token op = take();
        const Token rhs_tok = peek();
        Value rhs = parse_unary();
        const double a = as_number(lhs, op, "算术运算");
        const double b = as_number(rhs, rhs_tok, "算术运算");
        if ((op.punct == '/' || op.punct == '%') && b == 0.0) {
            fail_at(op.line, op.col, "除数为 0");
        }
        double r = 0.0;
        if (op.punct == '*') r = a * b;
        else if (op.punct == '/') r = a / b;
        else r = std::fmod(a, b);
        if (!std::isfinite(r)) fail_at(op.line, op.col, "算术结果不是有限数");
        lhs = Value::number(r);
    }
    return lhs;
}

Value Compiler::parse_add() {
    Value lhs = parse_mul();
    for (;;) {
        if (!(at_punct('+') || at_punct('-'))) break;
        const Token op = take();
        const Token rhs_tok = peek();
        Value rhs = parse_mul();
        if (op.punct == '+' && lhs.type == Value::Type::String && rhs.type == Value::Type::String) {
            lhs = Value::string(lhs.str + rhs.str);
            continue;
        }
        const double a = as_number(lhs, op, "算术运算");
        const double b = as_number(rhs, rhs_tok, "算术运算");
        const double r = op.punct == '+' ? a + b : a - b;
        if (!std::isfinite(r)) fail_at(op.line, op.col, "算术结果不是有限数");
        lhs = Value::number(r);
    }
    return lhs;
}

Value Compiler::parse_expr() {
    struct DepthGuard {
        int& d;
        explicit DepthGuard(int& x) : d(x) {
            if (++d > 64) fail_at(1, 1, "表达式嵌套超过上限 64");
        }
        ~DepthGuard() { --d; }
    } guard(depth_);
    Value lhs = parse_add();
    for (;;) {
        const size_t save = pos_;
        skip_newlines();
        if (!at_punct('|')) {
            pos_ = save;
            break;
        }
        const Token pipe_tok = take();
        skip_newlines();
        if (!at(Tk::Ident)) err_here("管道右侧必须是函数调用（例如 | move(...)）");
        const Token fn_tok = take();
        if (!at_punct('(')) err_here("管道右侧必须是函数调用（例如 | move(...)）");
        if (is_unsupported_name(fn_tok.text)) fail_unsupported(fn_tok.text, fn_tok);
        Args args = parse_call_args();
        args.pos.insert(args.pos.begin(), ArgVal{ lhs, pipe_tok });
        lhs = call_function(fn_tok.text, args, fn_tok);
    }
    return lhs;
}

void Compiler::emit_part(const std::string& name, const std::shared_ptr<MeshValue>& m) {
    if (sources_.size() >= 1024) {
        err_here("部件数量超过上限 1024");
    }
    if (!m) err_here("内部错误：空网格");
    sources_.push_back(SourcePart{ name, m });
}

void Compiler::assign_name(const Token& name, Value v) {
    if (is_reserved_name(name.text)) {
        fail_at(name.line, name.col, "'" + name.text + "' 是保留名字，不能赋值");
    }
    if (env_.count(name.text)) {
        fail_at(name.line, name.col, "名称 '" + name.text + "' 已定义（MQM 不支持重定义/覆盖）");
    }
    if (v.type == Value::Type::Null) {
        fail_at(name.line, name.col, "表达式没有可赋值的值");
    }
    env_[name.text] = v;
    if (v.type == Value::Type::Mesh && !name.text.empty() && name.text[0] != '_') {
        emit_part(name.text, v.mesh);
    }
}

void Compiler::parse_version() {
    const Token kw = take();
    if (version_seen_) fail_at(kw.line, kw.col, "version 只能出现一次");
    if (!at(Tk::Number)) err_here("version 后需要版本号（当前只支持 version 1）");
    const Token num = take();
    const int v = as_int(Value::number(num.num), num, "version");
    if (v != kMqmVersion) fail_at(num.line, num.col, "不支持的 MQM 版本 " + std::to_string(v) + "（只支持 1）");
    version_seen_ = true;
}

void Compiler::parse_param() {
    const Token kw = take();
    if (!at(Tk::Ident)) err_here("param 后需要参数名");
    const Token name = take();
    if (is_reserved_name(name.text)) fail_at(name.line, name.col, "param 名 '" + name.text + "' 是保留名字");
    if (env_.count(name.text)) fail_at(name.line, name.col, "名称 '" + name.text + "' 已定义");
    if (!at_punct('=')) err_here("param 需要 '= 默认值'");
    take();
    skip_newlines();
    Value def = parse_expr();
    const bool type_ok = def.type == Value::Type::Number || def.type == Value::Type::String ||
                         def.type == Value::Type::Bool ||
                         (def.type == Value::Type::Tuple && (def.tuple.size() == 3 || def.tuple.size() == 4));
    if (!type_ok) {
        fail_at(name.line, name.col, "param 默认值只支持数字/字符串/布尔/3-4 元组");
    }
    if (++param_count_ > kMqmMaxParams) {
        fail_at(kw.line, kw.col, "参数数量超过上限 " + std::to_string(kMqmMaxParams));
    }
    Value v = def;
    auto oit = overrides_.find(name.text);
    if (oit != overrides_.end()) {
        v = coerce_param(def, oit->second, name, name.text);
        overrides_used_.insert(name.text);
    }
    env_[name.text] = v;
}

void Compiler::parse_statement() {
    if (++stmt_count_ > 4096) err_here("语句数量超过上限 4096");
    if (at_ident("version")) {
        if (any_statement_ || version_seen_) err_here("version 必须是文件第一条语句");
        parse_version();
        any_statement_ = true;
        return;
    }
    if (at_ident("param")) {
        parse_param();
        any_statement_ = true;
        return;
    }
    if (at_ident("def") || at_ident("assert") || at_ident("import") || at_ident("include")) {
        const Token t = peek();
        fail_at(t.line, t.col, "MQM v1 不支持 '" + t.text + "' 语句");
    }
    if (at(Tk::Ident) && at_punct('=', 1)) {
        const Token name = take();
        take();
        skip_newlines();
        Value v = parse_expr();
        assign_name(name, std::move(v));
        any_statement_ = true;
        return;
    }
    Value v = parse_expr();
    if (v.type == Value::Type::Mesh) {
        emit_part("part" + std::to_string(++auto_part_seq_), v.mesh);
    }
    any_statement_ = true;
}

// ---------------------------------------------------------------------------
// 图元 / 变换 / 阵列 / inst
// ---------------------------------------------------------------------------
Value Compiler::primitive(const std::string& name, Args& args, const Token& loc) {
    if (!args.pos.empty() && args.pos[0].value.type == Value::Type::Mesh) {
        fail_at(loc.line, loc.col, "图元 '" + name + "' 只能直接调用，不能放在管道右侧");
    }
    check_named(args, { "at", "y0", "segs", "rings" }, loc, name.c_str());
    auto maybe_named = [&](const char* k) -> const ArgVal* {
        auto it = args.named.find(k);
        return it == args.named.end() ? nullptr : &it->second;
    };
    const ArgVal* seg_named = maybe_named("segs");
    const ArgVal* ring_named = maybe_named("rings");
    auto num = [&](size_t i, const char* what) -> double {
        const ArgVal& a = pos_arg(args, i, loc, name.c_str());
        return as_number(a.value, a.tok, what);
    };
    auto take_int = [&](size_t i, const ArgVal* named, const char* what, int lo, int hi, int def) -> int {
        int v = def;
        if (i < args.pos.size()) {
            if (named) fail_at(loc.line, loc.col, std::string(name) + " 的 " + what + " 同时给了位置参数和关键字参数");
            v = as_int(args.pos[i].value, args.pos[i].tok, what);
        } else if (named) {
            v = as_int(named->value, named->tok, what);
        }
        if (v < lo || v > hi) {
            fail_at(loc.line, loc.col, std::string(name) + " 的 " + what + " 必须在 " +
                                           std::to_string(lo) + ".." + std::to_string(hi));
        }
        return v;
    };
    auto add_at_y0 = [&](MeshData& geo) {
        const ArgVal* at = maybe_named("at");
        const ArgVal* y0 = maybe_named("y0");
        if (!at && !y0) return;
        double tx = 0.0, ty = 0.0, tz = 0.0;
        bool have_at = false;
        if (at) {
            auto t = as_tuple(at->value, 3, at->tok, "at");
            tx = t[0]; ty = t[1]; tz = t[2];
            have_at = true;
        }
        if (y0) {
            const double yy = as_number(y0->value, y0->tok, "y0");
            const MeshBounds b = mesh_bounds(geo);
            tx = have_at ? tx : 0.0;
            tz = have_at ? tz : 0.0;
            ty = yy - (double)b.min[1];
        }
        mesh_transform(geo, mat_translate((float)tx, (float)ty, (float)tz));
    };

    MeshData geo;
    if (name == "box") {
        if (args.pos.size() < 3) err_here("box 需要 box(sx, sy, sz)");
        const double sx = num(0, "box.sx"), sy = num(1, "box.sy"), sz = num(2, "box.sz");
        if (sx <= 0 || sy <= 0 || sz <= 0) fail_at(loc.line, loc.col, "box 尺寸必须 > 0");
        no_extra_pos(args, 3, loc, "box");
        if (seg_named || ring_named) fail_at(loc.line, loc.col, "box 不支持 segs/rings");
        geo = mesh_box((float)sx, (float)sy, (float)sz);
    } else if (name == "cyl") {
        if (args.pos.size() < 2) err_here("cyl 需要 cyl(r, h, segs=24)");
        const double r = num(0, "cyl.r"), h = num(1, "cyl.h");
        if (r <= 0 || h <= 0) fail_at(loc.line, loc.col, "cyl 的 r/h 必须 > 0");
        const int segs = take_int(2, seg_named, "segs", 3, 128, 24);
        if (ring_named) fail_at(loc.line, loc.col, "cyl 不支持 rings");
        no_extra_pos(args, 3, loc, "cyl");
        geo = mesh_cyl((float)r, (float)h, segs);
    } else if (name == "cone") {
        if (args.pos.size() < 3) err_here("cone 需要 cone(r0, r1, h, segs=24)");
        const double r0 = num(0, "cone.r0"), r1 = num(1, "cone.r1"), h = num(2, "cone.h");
        if (r0 < 0 || r1 < 0 || r0 + r1 <= 0 || h <= 0) fail_at(loc.line, loc.col, "cone 的半径/高度非法");
        const int segs = take_int(3, seg_named, "segs", 3, 128, 24);
        if (ring_named) fail_at(loc.line, loc.col, "cone 不支持 rings");
        no_extra_pos(args, 4, loc, "cone");
        geo = mesh_cone((float)r0, (float)r1, (float)h, segs);
    } else if (name == "sphere") {
        if (args.pos.size() < 1) err_here("sphere 需要 sphere(r, segs=24, rings=12)");
        const double r = num(0, "sphere.r");
        if (r <= 0) fail_at(loc.line, loc.col, "sphere.r 必须 > 0");
        const int segs = take_int(2, seg_named, "segs", 3, 128, 24);
        const int rings = take_int(3, ring_named, "rings", 3, 64, 12);
        no_extra_pos(args, 4, loc, "sphere");
        geo = mesh_sphere((float)r, segs, rings);
    } else if (name == "capsule") {
        if (args.pos.size() < 2) err_here("capsule 需要 capsule(r, h, segs=24, rings=8)");
        const double r = num(0, "capsule.r"), h = num(1, "capsule.h");
        if (r <= 0 || h <= 0) fail_at(loc.line, loc.col, "capsule 的 r/h 必须 > 0");
        if (h + 1e-9 < 2.0 * r) fail_at(loc.line, loc.col, "capsule 的总高 h 必须 >= 2r");
        const int segs = take_int(2, seg_named, "segs", 3, 128, 24);
        const int rings = take_int(3, ring_named, "rings", 3, 64, 8);
        no_extra_pos(args, 4, loc, "capsule");
        geo = mesh_capsule((float)r, (float)h, segs, rings);
    } else if (name == "torus") {
        if (args.pos.size() < 2) err_here("torus 需要 torus(R, r, segs=24, rings=12)");
        const double R = num(0, "torus.R"), r = num(1, "torus.r");
        if (R <= 0 || r <= 0) fail_at(loc.line, loc.col, "torus 的 R/r 必须 > 0");
        const int segs = take_int(2, seg_named, "segs", 3, 128, 24);
        const int rings = take_int(3, ring_named, "rings", 3, 64, 12);
        no_extra_pos(args, 4, loc, "torus");
        geo = mesh_torus((float)R, (float)r, segs, rings);
    } else if (name == "pipe") {
        if (args.pos.size() < 3) err_here("pipe 需要 pipe(r_out, r_in, h, segs=24)");
        const double ro = num(0, "pipe.r_out"), ri = num(1, "pipe.r_in"), h = num(2, "pipe.h");
        if (ro <= 0 || ri <= 0 || h <= 0 || ro <= ri) {
            fail_at(loc.line, loc.col, "pipe 需要 r_out > r_in > 0 且 h > 0");
        }
        const int segs = take_int(3, seg_named, "segs", 3, 128, 24);
        if (ring_named) fail_at(loc.line, loc.col, "pipe 不支持 rings");
        no_extra_pos(args, 4, loc, "pipe");
        geo = mesh_pipe((float)ro, (float)ri, (float)h, segs);
    } else {
        fail_at(loc.line, loc.col, "未知图元 '" + name + "'");
    }
    add_at_y0(geo);
    geometry_created_ = true;
    auto mv = std::make_shared<MeshValue>();
    mv->geo = std::move(geo);
    return Value::mesh_value(mv);
}

Value Compiler::transform_op(const std::string& name, Args& args, const Token& loc) {
    if (args.pos.empty() || args.pos[0].value.type != Value::Type::Mesh) {
        fail_at(loc.line, loc.col, name + " 只能用于管道（例如 box(1,1,1) | " + name + "(...)）");
    }
    check_named(args, {}, loc, name.c_str());
    auto copy = std::make_shared<MeshValue>(*args.pos[0].value.mesh);
    const ArgVal* a1 = args.pos.size() > 1 ? &args.pos[1] : nullptr;
    if (!a1) fail_at(loc.line, loc.col, name + " 缺少参数");
    Mat4f xf = mat_identity();
    if (name == "move" || name == "rot") {
        std::vector<double> v;
        if (a1->value.type == Value::Type::Tuple) {
            v = as_tuple(a1->value, 3, a1->tok, name.c_str());
            no_extra_pos(args, 2, loc, name.c_str());
        } else {
            if (args.pos.size() != 4) fail_at(loc.line, loc.col, name + " 需要 (x, y, z) 或三元组");
            for (size_t i = 1; i < 4; ++i) {
                v.push_back(as_number(args.pos[i].value, args.pos[i].tok, name.c_str()));
            }
        }
        xf = name == "move" ? mat_translate((float)v[0], (float)v[1], (float)v[2])
                            : mat_rotate_deg((float)v[0], (float)v[1], (float)v[2]);
    } else if (name == "scale") {
        std::vector<double> v;
        if (a1->value.type == Value::Type::Tuple) {
            v = as_tuple(a1->value, 3, a1->tok, "scale");
            no_extra_pos(args, 2, loc, "scale");
        } else if (args.pos.size() == 2) {
            const double s = as_number(a1->value, a1->tok, "scale");
            v = { s, s, s };
        } else if (args.pos.size() == 4) {
            for (size_t i = 1; i < 4; ++i) v.push_back(as_number(args.pos[i].value, args.pos[i].tok, "scale"));
        } else {
            fail_at(loc.line, loc.col, "scale 需要 (s) 或 (sx, sy, sz)");
        }
        for (double s : v) if (!(s > 0.0)) fail_at(loc.line, loc.col, "scale 只支持正缩放（> 0）");
        xf = mat_scale((float)v[0], (float)v[1], (float)v[2]);
    } else {
        fail_at(loc.line, loc.col, "未知变换 '" + name + "'");
    }
    mesh_transform(copy->geo, xf);
    return Value::mesh_value(copy);
}

std::shared_ptr<MeshValue> Compiler::resolve_mesh_arg(const Value& v, const Token& t, const char* what) const {
    if (v.type == Value::Type::Mesh) {
        if (!v.mesh) fail_at(t.line, t.col, std::string(what) + " 是空网格");
        return v.mesh;
    }
    if (v.type == Value::Type::String) {
        auto it = env_.find(v.str);
        if (it == env_.end() || it->second.type != Value::Type::Mesh || !it->second.mesh) {
            fail_at(t.line, t.col, std::string(what) + " 引用的变量 '" + v.str + "' 不是已定义的网格");
        }
        return it->second.mesh;
    }
    fail_at(t.line, t.col, std::string(what) + " 需要网格值或网格变量名，实际是" + value_type_name(v.type));
}

// ---------------------------------------------------------------------------
// 几何算子（管道）：mirror / align / align_z0 / on / add / cut / intersect /
//                    bevel / shell / extrude
// 结果一律继承 lhs 的 material/group/smooth 元数据；B 的材质被忽略。
// ---------------------------------------------------------------------------
Value Compiler::geometry_op(const std::string& name, Args& args, const Token& loc) {
    if (args.pos.empty() || args.pos[0].value.type != Value::Type::Mesh) {
        fail_at(loc.line, loc.col, name + " 只能用于管道（例如 box(1,1,1) | " + name + "(...)）");
    }
    const std::shared_ptr<MeshValue> lhs = args.pos[0].value.mesh;
    auto finish = [&](MeshData&& out) -> Value {
        auto mv = std::make_shared<MeshValue>(*lhs);
        mv->geo = std::move(out);
        geometry_created_ = true;
        return Value::mesh_value(mv);
    };

    if (name == "mirror") {
        check_named(args, {}, loc, "mirror");
        const ArgVal& axis_arg = pos_arg(args, 1, loc, "mirror");
        no_extra_pos(args, 2, loc, "mirror");
        const int axis = parse_axis_symbol(axis_arg.value, axis_arg.tok, "mirror 的 axis");
        MeshData out;
        std::string err;
        if (!mesh_mirror(lhs->geo, axis, out, err)) fail_geometry(loc, "mirror", err);
        return finish(std::move(out));
    }
    if (name == "align") {
        check_named(args, {}, loc, "align");
        const ArgVal& axis_arg = pos_arg(args, 1, loc, "align");
        const ArgVal& mode_arg = pos_arg(args, 2, loc, "align");
        const ArgVal& value_arg = pos_arg(args, 3, loc, "align");
        no_extra_pos(args, 4, loc, "align");
        const int axis = parse_axis_symbol(axis_arg.value, axis_arg.tok, "align 的 axis");
        const int mode = parse_align_mode_symbol(mode_arg.value, mode_arg.tok, "align 的 mode");
        const double value = as_number(value_arg.value, value_arg.tok, "align 的 value");
        MeshData out;
        std::string err;
        if (!mesh_align(lhs->geo, axis, mode, (float)value, out, err)) fail_geometry(loc, "align", err);
        return finish(std::move(out));
    }
    if (name == "align_z0") {
        check_named(args, {}, loc, "align_z0");
        const ArgVal& value_arg = pos_arg(args, 1, loc, "align_z0");
        no_extra_pos(args, 2, loc, "align_z0");
        const double value = as_number(value_arg.value, value_arg.tok, "align_z0 的 value");
        MeshData out;
        std::string err;
        if (!mesh_align_min_y(lhs->geo, (float)value, out, err)) fail_geometry(loc, "align_z0", err);
        return finish(std::move(out));
    }
    if (name == "on") {
        check_named(args, { "gap" }, loc, "on");
        const ArgVal& base_arg = pos_arg(args, 1, loc, "on");
        const std::shared_ptr<MeshValue> base = resolve_mesh_arg(base_arg.value, base_arg.tok, "on 的 base");
        double gap = 0.0;
        if (args.pos.size() >= 3) {
            if (args.named.count("gap")) {
                fail_at(loc.line, loc.col, "on 的 gap 同时给了位置参数和关键字参数");
            }
            gap = as_number(args.pos[2].value, args.pos[2].tok, "on 的 gap");
            no_extra_pos(args, 3, loc, "on");
        } else if (auto git = args.named.find("gap"); git != args.named.end()) {
            gap = as_number(git->second.value, git->second.tok, "on 的 gap");
        }
        MeshData out;
        std::string err;
        if (!mesh_on(lhs->geo, base->geo, (float)gap, out, err)) fail_geometry(loc, "on", err);
        return finish(std::move(out));
    }
    if (name == "add" || name == "cut" || name == "intersect") {
        check_named(args, { "at" }, loc, name.c_str());
        const ArgVal& other_arg = pos_arg(args, 1, loc, name.c_str());
        const std::string other_what = name + " 的 other";
        const std::shared_ptr<MeshValue> other = resolve_mesh_arg(other_arg.value, other_arg.tok, other_what.c_str());
        const std::string at_what = name + " 的 at";
        std::vector<std::array<double, 3>> placements;
        if (args.pos.size() >= 3) {
            if (args.named.count("at")) {
                fail_at(loc.line, loc.col, name + " 的 at 同时给了位置参数和关键字参数");
            }
            placements = parse_at_triples(args.pos[2].value, args.pos[2].tok, at_what.c_str());
            no_extra_pos(args, 3, loc, name.c_str());
        } else if (auto ait = args.named.find("at"); ait != args.named.end()) {
            placements = parse_at_triples(ait->second.value, ait->second.tok, at_what.c_str());
        } else {
            placements.push_back({ 0.0, 0.0, 0.0 });
        }
        MeshData cur = lhs->geo;
        for (const auto& p : placements) {
            const MeshData placed = mesh_copy_transformed(
                other->geo, mat_translate((float)p[0], (float)p[1], (float)p[2]));
            MeshData next;
            std::string err;
            bool ok = false;
            if (name == "add") ok = mesh_csg_union(cur, placed, next, err);
            else if (name == "cut") ok = mesh_csg_subtract(cur, placed, next, err);
            else ok = mesh_csg_intersect(cur, placed, next, err);
            if (!ok) fail_geometry(loc, name.c_str(), err);
            cur = std::move(next);
        }
        return finish(std::move(cur));
    }
    if (name == "bevel") {
        check_named(args, { "segs" }, loc, "bevel");
        const ArgVal& selector_arg = pos_arg(args, 1, loc, "bevel");
        const ArgVal& width_arg = pos_arg(args, 2, loc, "bevel");
        const std::string selector = as_string(selector_arg.value, selector_arg.tok, "bevel 的 selector");
        const double width = as_number(width_arg.value, width_arg.tok, "bevel 的 width");
        if (!(width > 0.0)) fail_at(width_arg.tok.line, width_arg.tok.col, "bevel 的 width 必须 > 0");
        int segs = 1;
        if (args.pos.size() >= 4) {
            if (args.named.count("segs")) {
                fail_at(loc.line, loc.col, "bevel 的 segs 同时给了位置参数和关键字参数");
            }
            segs = as_int(args.pos[3].value, args.pos[3].tok, "bevel 的 segs");
            no_extra_pos(args, 4, loc, "bevel");
        } else if (auto sit = args.named.find("segs"); sit != args.named.end()) {
            segs = as_int(sit->second.value, sit->second.tok, "bevel 的 segs");
        }
        if (segs < 1) fail_at(loc.line, loc.col, "bevel 的 segs 必须 >= 1");
        MeshData out;
        std::string err;
        if (!mesh_bevel(lhs->geo, selector, (float)width, segs, out, err)) fail_geometry(loc, "bevel", err);
        return finish(std::move(out));
    }
    if (name == "shell") {
        check_named(args, { "open_top" }, loc, "shell");
        const ArgVal& thickness_arg = pos_arg(args, 1, loc, "shell");
        const double thickness = as_number(thickness_arg.value, thickness_arg.tok, "shell 的 thickness");
        if (!(thickness > 0.0)) {
            fail_at(thickness_arg.tok.line, thickness_arg.tok.col, "shell 的 thickness 必须 > 0");
        }
        bool open_top = true;
        if (args.pos.size() >= 3) {
            if (args.named.count("open_top")) {
                fail_at(loc.line, loc.col, "shell 的 open_top 同时给了位置参数和关键字参数");
            }
            open_top = as_bool(args.pos[2].value, args.pos[2].tok, "shell 的 open_top");
            no_extra_pos(args, 3, loc, "shell");
        } else if (auto oit = args.named.find("open_top"); oit != args.named.end()) {
            open_top = as_bool(oit->second.value, oit->second.tok, "shell 的 open_top");
        }
        MeshData out;
        std::string err;
        if (!mesh_shell(lhs->geo, (float)thickness, open_top, out, err)) fail_geometry(loc, "shell", err);
        return finish(std::move(out));
    }
    if (name == "extrude") {
        check_named(args, {}, loc, "extrude");
        const ArgVal& faces_arg = pos_arg(args, 1, loc, "extrude");
        const ArgVal& distance_arg = pos_arg(args, 2, loc, "extrude");
        no_extra_pos(args, 3, loc, "extrude");
        const std::string faces = as_string(faces_arg.value, faces_arg.tok, "extrude 的 faces");
        const double distance = as_number(distance_arg.value, distance_arg.tok, "extrude 的 distance");
        MeshData out;
        std::string err;
        if (!mesh_extrude_faces(lhs->geo, faces, (float)distance, out, err)) {
            fail_geometry(loc, "extrude", err);
        }
        return finish(std::move(out));
    }
    fail_at(loc.line, loc.col, "未知几何操作 '" + name + "'");
}

// ---------------------------------------------------------------------------
// 直接几何图元（不要求管道，但可赋值后再参与管道）：
//   extrude2d / revolve / loft / sweep / gear
// 结果 material=-1、group=""、smooth=35；B 类元数据一律不继承。
// ---------------------------------------------------------------------------
Value Compiler::direct_geometry_op(const std::string& name, Args& args, const Token& loc) {
    if (!args.pos.empty() && args.pos[0].value.type == Value::Type::Mesh) {
        fail_at(loc.line, loc.col, "图元 '" + name + "' 只能直接调用，不能放在管道右侧");
    }
    auto maybe_named = [&](const char* k) -> const ArgVal* {
        auto it = args.named.find(k);
        return it == args.named.end() ? nullptr : &it->second;
    };
    auto read_opt_num = [&](size_t pos_index, const char* key, double def, const char* what) -> double {
        const ArgVal* named = maybe_named(key);
        if (pos_index < args.pos.size()) {
            if (named) {
                fail_at(loc.line, loc.col, name + " 的 " + what + " 同时给了位置参数和关键字参数");
            }
            return as_number(args.pos[pos_index].value, args.pos[pos_index].tok, what);
        }
        if (named) return as_number(named->value, named->tok, what);
        return def;
    };
    auto read_opt_int = [&](size_t pos_index, const char* key, int def, const char* what) -> int {
        const ArgVal* named = maybe_named(key);
        if (pos_index < args.pos.size()) {
            if (named) {
                fail_at(loc.line, loc.col, name + " 的 " + what + " 同时给了位置参数和关键字参数");
            }
            return as_int(args.pos[pos_index].value, args.pos[pos_index].tok, what);
        }
        if (named) return as_int(named->value, named->tok, what);
        return def;
    };
    auto read_opt_bool = [&](size_t pos_index, const char* key, bool def, const char* what) -> bool {
        const ArgVal* named = maybe_named(key);
        if (pos_index < args.pos.size()) {
            if (named) {
                fail_at(loc.line, loc.col, name + " 的 " + what + " 同时给了位置参数和关键字参数");
            }
            return as_bool(args.pos[pos_index].value, args.pos[pos_index].tok, what);
        }
        if (named) return as_bool(named->value, named->tok, what);
        return def;
    };
    auto make_result = [&](MeshData&& geo) -> Value {
        geometry_created_ = true;
        auto mv = std::make_shared<MeshValue>();
        mv->geo = std::move(geo);
        return Value::mesh_value(mv);
    };
    /* at/y0 语义与其它图元一致：y0 把最低 Y 放到指定值并覆盖 at.y；at 做平移。
     * 这里 at 也接受多个三元组：每个位置生成一份平移副本并合并（extrude2d/gear）。 */
    auto apply_at = [&](const MeshData& base, const ArgVal* at_arg, const ArgVal* y0_arg,
                        const char* what) -> MeshData {
        const std::string at_what = std::string(what) + " 的 at";
        std::vector<std::array<double, 3>> placements;
        if (at_arg) placements = parse_at_triples(at_arg->value, at_arg->tok, at_what.c_str());
        else placements.push_back({ 0.0, 0.0, 0.0 });
        double y0_shift = 0.0;
        bool have_y0 = false;
        if (y0_arg) {
            const std::string y0_what = std::string(what) + " 的 y0";
            const double y0 = as_number(y0_arg->value, y0_arg->tok, y0_what.c_str());
            const MeshBounds b = mesh_bounds(base);
            y0_shift = y0 - (double)b.min[1];
            have_y0 = true;
        }
        MeshData out;
        for (const auto& p : placements) {
            const double ty = have_y0 ? y0_shift : p[1];
            mesh_append(out, base, mat_translate((float)p[0], (float)ty, (float)p[2]));
        }
        return out;
    };

    if (name == "extrude2d") {
        check_named(args, { "d0", "d1", "holes", "plane", "at" }, loc, "extrude2d");
        const ArgVal& profile_arg = pos_arg(args, 0, loc, "extrude2d");
        const std::vector<Vec2> profile = as_vec2_list(profile_arg.value, profile_arg.tok, "extrude2d 的 profile");
        if (args.pos.size() < 2 && args.named.count("d1") == 0) {
            fail_at(loc.line, loc.col,
                    "extrude2d 缺少挤出距离（需要 1 或 2 个数字，例如 extrude2d(profile, 2) 或 extrude2d(profile, 0, 2)）");
        }
        double d0 = 0.0;
        double d1 = 0.0;
        size_t next = 1;
        if (args.pos.size() >= 2) {
            if (args.named.count("d0") || args.named.count("d1")) {
                fail_at(loc.line, loc.col, "extrude2d 的 d0/d1 同时给了位置参数和关键字参数");
            }
            if (args.pos.size() >= 3 && args.pos[2].value.type == Value::Type::Number) {
                d0 = as_number(args.pos[1].value, args.pos[1].tok, "extrude2d 的 d0");
                d1 = as_number(args.pos[2].value, args.pos[2].tok, "extrude2d 的 d1");
                next = 3;
            } else {
                d0 = 0.0;
                d1 = as_number(args.pos[1].value, args.pos[1].tok, "extrude2d 的 d1");
                next = 2;
            }
        } else {
            const ArgVal* n0 = maybe_named("d0");
            const ArgVal* n1 = maybe_named("d1");
            d0 = n0 ? as_number(n0->value, n0->tok, "extrude2d 的 d0") : 0.0;
            d1 = as_number(n1->value, n1->tok, "extrude2d 的 d1");
        }

        std::vector<std::vector<Vec2>> holes;
        bool have_holes = false;
        bool have_plane = false;
        Plane2D plane = Plane2D::XY;
        const ArgVal* at_arg = nullptr;
        auto set_holes = [&](const Value& v, const Token& t) {
            if (have_holes) fail_at(t.line, t.col, "extrude2d 的 holes 重复指定");
            holes = as_holes_list(v, t, "extrude2d 的 holes");
            have_holes = true;
        };
        auto set_plane = [&](const Value& v, const Token& t) {
            if (have_plane) fail_at(t.line, t.col, "extrude2d 的 plane 重复指定");
            plane = parse_plane_symbol(v, t, "extrude2d 的 plane");
            have_plane = true;
        };
        auto set_at = [&](const ArgVal& a) {
            if (at_arg) fail_at(a.tok.line, a.tok.col, "extrude2d 的 at 重复指定");
            at_arg = &a;
        };
        // 位置参数（距离之后）：holes / plane / at 按值的形态识别，顺序不限。
        for (size_t i = next; i < args.pos.size(); ++i) {
            const ArgVal& a = args.pos[i];
            if (a.value.type == Value::Type::String) {
                set_plane(a.value, a.tok);
            } else if (looks_like_at_value(a.value)) {
                set_at(a);
            } else if (a.value.type == Value::Type::List) {
                set_holes(a.value, a.tok);
            } else {
                fail_at(a.tok.line, a.tok.col,
                        "extrude2d 的位置参数应为 holes=[...]、plane=\"xy\" 或 at=(x,y,z)");
            }
        }
        if (auto it = args.named.find("holes"); it != args.named.end()) {
            set_holes(it->second.value, it->second.tok);
        }
        if (auto it = args.named.find("plane"); it != args.named.end()) {
            set_plane(it->second.value, it->second.tok);
        }
        if (auto it = args.named.find("at"); it != args.named.end()) {
            set_at(it->second);
        }
        MeshData base;
        std::string err;
        if (!mesh_extrude2d(profile, holes, (float)d0, (float)d1, plane, base, err)) {
            fail_geometry(loc, "extrude2d", err);
        }
        return make_result(apply_at(base, at_arg, nullptr, "extrude2d"));
    }
    if (name == "revolve") {
        check_named(args, { "segs" }, loc, "revolve");
        const ArgVal& profile_arg = pos_arg(args, 0, loc, "revolve");
        const std::vector<Vec2> profile = as_vec2_list(profile_arg.value, profile_arg.tok, "revolve 的 profile");
        const int segs = read_opt_int(1, "segs", 32, "revolve 的 segs");
        no_extra_pos(args, 2, loc, "revolve");
        MeshData out;
        std::string err;
        if (!mesh_revolve(profile, segs, out, err)) fail_geometry(loc, "revolve", err);
        return make_result(std::move(out));
    }
    if (name == "loft") {
        check_named(args, { "segs", "exact" }, loc, "loft");
        const ArgVal& sections_arg = pos_arg(args, 0, loc, "loft");
        const std::vector<LoftSection> sections = as_loft_sections(sections_arg.value, sections_arg.tok);
        const int segs = read_opt_int(1, "segs", 24, "loft 的 segs");
        const bool exact = read_opt_bool(2, "exact", false, "loft 的 exact");
        no_extra_pos(args, 3, loc, "loft");
        MeshData out;
        std::string err;
        if (!mesh_loft(sections, segs, exact, out, err)) fail_geometry(loc, "loft", err);
        return make_result(std::move(out));
    }
    if (name == "sweep") {
        check_named(args, { "scale_end", "twist", "closed" }, loc, "sweep");
        const ArgVal& profile_arg = pos_arg(args, 0, loc, "sweep");
        const ArgVal& path_arg = pos_arg(args, 1, loc, "sweep");
        const std::vector<Vec2> profile = as_vec2_list(profile_arg.value, profile_arg.tok, "sweep 的 profile");
        const std::vector<Vec3> path = as_vec3_list(path_arg.value, path_arg.tok, "sweep 的 path");
        const double scale_end = read_opt_num(2, "scale_end", 1.0, "sweep 的 scale_end");
        const double twist = read_opt_num(3, "twist", 0.0, "sweep 的 twist");
        const bool closed = read_opt_bool(4, "closed", false, "sweep 的 closed");
        no_extra_pos(args, 5, loc, "sweep");
        MeshData out;
        std::string err;
        if (!mesh_sweep(profile, path, (float)scale_end, (float)twist, closed, out, err)) {
            fail_geometry(loc, "sweep", err);
        }
        return make_result(std::move(out));
    }
    if (name == "gear") {
        check_named(args, { "module", "h", "pressure_angle", "bore", "at", "y0" }, loc, "gear");
        const ArgVal& teeth_arg = pos_arg(args, 0, loc, "gear");
        const int teeth = as_int(teeth_arg.value, teeth_arg.tok, "gear 的 teeth");
        const double module = read_opt_num(1, "module", 1.0, "gear 的 module");
        const double h = read_opt_num(2, "h", 1.0, "gear 的 h");
        const double pressure_angle = read_opt_num(3, "pressure_angle", 20.0, "gear 的 pressure_angle");
        const double bore = read_opt_num(4, "bore", 0.0, "gear 的 bore");
        no_extra_pos(args, 5, loc, "gear");
        MeshData base;
        std::string err;
        if (!mesh_gear(teeth, (float)module, (float)h, (float)pressure_angle, (float)bore, base, err)) {
            fail_geometry(loc, "gear", err);
        }
        return make_result(apply_at(base, maybe_named("at"), maybe_named("y0"), "gear"));
    }
    fail_at(loc.line, loc.col, "未知几何图元 '" + name + "'");
}

Value Compiler::array_op(Args& args, const Token& loc) {
    if (args.pos.empty() || args.pos[0].value.type != Value::Type::Mesh) {
        fail_at(loc.line, loc.col, "array 只能用于管道（例如 box(...) | array(3, (1,0,0))）");
    }
    check_named(args, { "step" }, loc, "array");
    const ArgVal& narg = pos_arg(args, 1, loc, "array");
    const int n = as_int(narg.value, narg.tok, "array.n");
    if (n < 1 || n > kMqmMaxPlacements) fail_at(narg.tok.line, narg.tok.col, "array.n 必须在 1..256");
    std::vector<double> step;
    auto sit = args.named.find("step");
    if (args.pos.size() >= 3) {
        if (sit != args.named.end()) fail_at(loc.line, loc.col, "array 的 step 同时给了位置参数和关键字参数");
        step = as_tuple(args.pos[2].value, 3, args.pos[2].tok, "array.step");
        no_extra_pos(args, 3, loc, "array");
    } else if (sit != args.named.end()) {
        step = as_tuple(sit->second.value, 3, sit->second.tok, "array.step");
        no_extra_pos(args, 2, loc, "array");
    } else {
        fail_at(loc.line, loc.col, "array 需要 step=(dx,dy,dz)");
    }
    const auto& src = *args.pos[0].value.mesh;
    MeshData out;
    for (int k = 0; k < n; ++k) {
        const Mat4f xf = mat_translate((float)(step[0] * k), (float)(step[1] * k), (float)(step[2] * k));
        mesh_append(out, src.geo, xf);
    }
    auto mv = std::make_shared<MeshValue>(*args.pos[0].value.mesh);
    mv->geo = std::move(out);
    return Value::mesh_value(mv);
}

Value Compiler::radial_op(Args& args, const Token& loc) {
    if (args.pos.empty() || args.pos[0].value.type != Value::Type::Mesh) {
        fail_at(loc.line, loc.col, "radial 只能用于管道（例如 cyl(...) | radial(6, 0.5)）");
    }
    check_named(args, { "r", "axis" }, loc, "radial");
    const ArgVal& narg = pos_arg(args, 1, loc, "radial");
    const int n = as_int(narg.value, narg.tok, "radial.n");
    if (n < 1 || n > kMqmMaxPlacements) fail_at(narg.tok.line, narg.tok.col, "radial.n 必须在 1..256");
    auto rit = args.named.find("r");
    double radius = 0.0;
    if (args.pos.size() >= 3) {
        if (rit != args.named.end()) fail_at(loc.line, loc.col, "radial 的 r 同时给了位置参数和关键字参数");
        radius = as_number(args.pos[2].value, args.pos[2].tok, "radial.r");
        no_extra_pos(args, 3, loc, "radial");
    } else if (rit != args.named.end()) {
        radius = as_number(rit->second.value, rit->second.tok, "radial.r");
        no_extra_pos(args, 2, loc, "radial");
    } else {
        fail_at(loc.line, loc.col, "radial 需要半径 r（例如 radial(6, 0.5)）");
    }
    if (radius < 0.0) fail_at(loc.line, loc.col, "radial.r 必须 >= 0");
    std::string axis = "y";
    if (auto ait = args.named.find("axis"); ait != args.named.end()) {
        axis = lower_ascii(as_string(ait->second.value, ait->second.tok, "radial.axis"));
        if (axis != "x" && axis != "y" && axis != "z") fail_at(ait->second.tok.line, ait->second.tok.col, "radial.axis 只支持 x/y/z");
    }
    const auto& src = *args.pos[0].value.mesh;
    MeshData out;
    for (int k = 0; k < n; ++k) {
        const double a = 2.0 * kPi * (double)k / (double)n;
        double px = 0.0, py = 0.0, pz = 0.0;
        if (axis == "y") { px = radius * std::cos(a); pz = -radius * std::sin(a); }
        else if (axis == "x") { py = radius * std::cos(a); pz = radius * std::sin(a); }
        else { px = radius * std::cos(a); py = radius * std::sin(a); }
        mesh_append(out, src.geo, mat_translate((float)px, (float)py, (float)pz));
    }
    auto mv = std::make_shared<MeshValue>(*args.pos[0].value.mesh);
    mv->geo = std::move(out);
    return Value::mesh_value(mv);
}

Value Compiler::inst_op(Args& args, const Token& loc) {
    check_named(args, { "at", "rot", "scale", "group" }, loc, "inst");
    const ArgVal& proto_arg = pos_arg(args, 0, loc, "inst");
    no_extra_pos(args, 1, loc, "inst");
    std::shared_ptr<MeshValue> proto;
    if (proto_arg.value.type == Value::Type::Mesh) {
        proto = proto_arg.value.mesh;
    } else if (proto_arg.value.type == Value::Type::String) {
        auto it = env_.find(proto_arg.value.str);
        if (it == env_.end() || it->second.type != Value::Type::Mesh) {
            fail_at(proto_arg.tok.line, proto_arg.tok.col, "inst 的原型 '" + proto_arg.value.str + "' 不是网格变量");
        }
        proto = it->second.mesh;
    } else {
        fail_at(proto_arg.tok.line, proto_arg.tok.col, "inst 需要网格原型（变量或管道结果）");
    }
    auto ait = args.named.find("at");
    if (ait == args.named.end()) fail_at(loc.line, loc.col, "inst 需要 at=[(x,y,z), ...]");
    std::vector<std::array<double, 3>> atts;
    auto read_triples = [&](const ArgVal& av, const char* what, bool allow_single) {
        std::vector<std::array<double, 3>> out;
        if (av.value.type == Value::Type::Tuple) {
            if (!allow_single) fail_at(av.tok.line, av.tok.col, std::string(what) + " 需要列表");
            auto t = as_tuple(av.value, 3, av.tok, what);
            out.push_back({ t[0], t[1], t[2] });
            return out;
        }
        if (av.value.type != Value::Type::List) fail_at(av.tok.line, av.tok.col, std::string(what) + " 需要三元组列表");
        if (av.value.list.size() > (size_t)kMqmMaxPlacements) {
            fail_at(av.tok.line, av.tok.col, std::string(what) + " 的数量超过上限 256");
        }
        for (const Value& e : av.value.list) {
            if (e.type != Value::Type::Tuple || e.tuple.size() != 3) {
                fail_at(av.tok.line, av.tok.col, std::string(what) + " 的每一项必须是 (x,y,z) 三元组");
            }
            out.push_back({ e.tuple[0], e.tuple[1], e.tuple[2] });
        }
        return out;
    };
    atts = read_triples(ait->second, "inst.at", true);
    if (atts.empty() || atts.size() > (size_t)kMqmMaxPlacements) {
        fail_at(ait->second.tok.line, ait->second.tok.col, "inst.at 需要 1..256 个位置");
    }
    std::vector<std::array<double, 3>> rots(atts.size(), { 0.0, 0.0, 0.0 });
    if (auto rit = args.named.find("rot"); rit != args.named.end()) {
        auto rv = read_triples(rit->second, "inst.rot", true);
        if (rv.size() == 1) {
            rots.assign(atts.size(), rv[0]);
        } else if (rv.size() == atts.size()) {
            rots = std::move(rv);
        } else {
            fail_at(rit->second.tok.line, rit->second.tok.col, "inst.rot 要么是单个三元组，要么与 at 等长");
        }
    }
    std::array<double, 3> scl = { 1.0, 1.0, 1.0 };
    if (auto sit = args.named.find("scale"); sit != args.named.end()) {
        if (sit->second.value.type == Value::Type::Tuple) {
            auto t = as_tuple(sit->second.value, 3, sit->second.tok, "inst.scale");
            scl = { t[0], t[1], t[2] };
        } else {
            const double s = as_number(sit->second.value, sit->second.tok, "inst.scale");
            scl = { s, s, s };
        }
        for (double s : scl) if (!(s > 0.0)) fail_at(sit->second.tok.line, sit->second.tok.col, "inst.scale 只支持正缩放");
    }
    std::string group = proto->group;
    if (auto git = args.named.find("group"); git != args.named.end()) {
        group = declare_group(as_string(git->second.value, git->second.tok, "inst.group"), nullptr, git->second.tok);
    }
    MeshData out;
    for (size_t i = 0; i < atts.size(); ++i) {
        const Mat4f t = mat_translate((float)atts[i][0], (float)atts[i][1], (float)atts[i][2]);
        const Mat4f r = mat_rotate_deg((float)rots[i][0], (float)rots[i][1], (float)rots[i][2]);
        const Mat4f s = mat_scale((float)scl[0], (float)scl[1], (float)scl[2]);
        const Mat4f xf = mat_mul(t, mat_mul(r, s));
        mesh_append(out, proto->geo, xf);
    }
    auto mv = std::make_shared<MeshValue>();
    mv->geo = std::move(out);
    mv->material = proto->material;
    mv->group = group;
    mv->smooth_deg = proto->smooth_deg;
    geometry_created_ = true;
    return Value::mesh_value(mv);
}

Value Compiler::smooth_op(Args& args, const Token& loc, bool flat) {
    if (args.pos.empty() || args.pos[0].value.type != Value::Type::Mesh) {
        fail_at(loc.line, loc.col, (flat ? "flat" : "smooth") + std::string(" 只能用于管道"));
    }
    check_named(args, { "angle" }, loc, flat ? "flat" : "smooth");
    auto copy = std::make_shared<MeshValue>(*args.pos[0].value.mesh);
    if (flat) {
        no_extra_pos(args, 1, loc, "flat");
        if (args.named.count("angle")) fail_at(loc.line, loc.col, "flat 不接受 angle");
        copy->smooth_deg = 0.0F;
        return Value::mesh_value(copy);
    }
    double angle = kDefaultSmoothAngle;
    auto ait = args.named.find("angle");
    if (args.pos.size() >= 2) {
        if (ait != args.named.end()) fail_at(loc.line, loc.col, "smooth 的 angle 同时给了位置参数和关键字参数");
        angle = as_number(args.pos[1].value, args.pos[1].tok, "smooth.angle");
        no_extra_pos(args, 2, loc, "smooth");
    } else if (ait != args.named.end()) {
        angle = as_number(ait->second.value, ait->second.tok, "smooth.angle");
        no_extra_pos(args, 1, loc, "smooth");
    }
    if (angle < 0.0 || angle > 180.0) fail_at(loc.line, loc.col, "smooth.angle 必须在 0..180 度");
    copy->smooth_deg = (float)angle;
    return Value::mesh_value(copy);
}

Value Compiler::call_function(const std::string& name, Args& args, const Token& loc) {
    if (name == "box" || name == "cyl" || name == "cone" || name == "sphere" || name == "capsule" ||
        name == "torus" || name == "pipe") {
        return primitive(name, args, loc);
    }
    if (name == "extrude2d" || name == "revolve" || name == "loft" || name == "sweep" || name == "gear") {
        return direct_geometry_op(name, args, loc);
    }
    if (name == "move" || name == "rot" || name == "scale") return transform_op(name, args, loc);
    if (name == "mirror" || name == "align" || name == "align_z0" || name == "on" || name == "add" ||
        name == "cut" || name == "intersect" || name == "bevel" || name == "shell" || name == "extrude") {
        return geometry_op(name, args, loc);
    }
    if (name == "array") return array_op(args, loc);
    if (name == "radial") return radial_op(args, loc);
    if (name == "inst") return inst_op(args, loc);
    if (name == "smooth") return smooth_op(args, loc, false);
    if (name == "flat") return smooth_op(args, loc, true);
    if (name == "mat") return mat_op(args, loc);
    if (name == "group") return group_op(args, loc);
    if (name == "units") {
        if (!args.pos.empty() && args.pos[0].value.type == Value::Type::Mesh) {
            fail_at(loc.line, loc.col, "units() 必须单独成句，不能放在管道中");
        }
        check_named(args, {}, loc, "units");
        const ArgVal& u = pos_arg(args, 0, loc, "units");
        no_extra_pos(args, 1, loc, "units");
        parse_units(as_string(u.value, u.tok, "units 单位"), u.tok);
        return Value{};
    }
    if (is_unsupported_name(name)) {
        fail_unsupported(name, loc);
    }

    check_named(args, {}, loc, name.c_str());
    auto num = [&](size_t i) -> double {
        const ArgVal& a = pos_arg(args, i, loc, name.c_str());
        return as_number(a.value, a.tok, name.c_str());
    };
    auto npos = [&](size_t n) {
        if (args.pos.size() != n) {
            fail_at(loc.line, loc.col, name + " 需要 " + std::to_string(n) + " 个参数，实际 " +
                                           std::to_string(args.pos.size()));
        }
    };
    if (name == "sqrt") { npos(1); const double x = num(0); if (x < 0) fail_at(loc.line, loc.col, "sqrt 参数不能为负"); return Value::number(std::sqrt(x)); }
    if (name == "abs") { npos(1); return Value::number(std::fabs(num(0))); }
    if (name == "floor") { npos(1); return Value::number(std::floor(num(0))); }
    if (name == "ceil") { npos(1); return Value::number(std::ceil(num(0))); }
    if (name == "round") { npos(1); return Value::number(std::round(num(0))); }
    if (name == "sin") { npos(1); return Value::number(std::sin(num(0))); }
    if (name == "cos") { npos(1); return Value::number(std::cos(num(0))); }
    if (name == "tan") { npos(1); return Value::number(std::tan(num(0))); }
    if (name == "asin") { npos(1); const double x = num(0); if (x < -1 || x > 1) fail_at(loc.line, loc.col, "asin 参数需要在 -1..1"); return Value::number(std::asin(x)); }
    if (name == "acos") { npos(1); const double x = num(0); if (x < -1 || x > 1) fail_at(loc.line, loc.col, "acos 参数需要在 -1..1"); return Value::number(std::acos(x)); }
    if (name == "atan") { npos(1); return Value::number(std::atan(num(0))); }
    if (name == "atan2") { npos(2); return Value::number(std::atan2(num(0), num(1))); }
    if (name == "rad") { npos(1); return Value::number(num(0) * kPi / 180.0); }
    if (name == "deg") { npos(1); return Value::number(num(0) * 180.0 / kPi); }
    if (name == "pow") { npos(2); const double r = std::pow(num(0), num(1)); if (!std::isfinite(r)) fail_at(loc.line, loc.col, "pow 结果不是有限数"); return Value::number(r); }
    if (name == "clamp") {
        npos(3);
        const double x = num(0), lo = num(1), hi = num(2);
        if (lo > hi) fail_at(loc.line, loc.col, "clamp 的 lo 不能大于 hi");
        return Value::number(std::clamp(x, lo, hi));
    }
    if (name == "lerp") { npos(3); return Value::number(num(0) + (num(1) - num(0)) * num(2)); }
    if (name == "min" || name == "max") {
        if (args.pos.empty()) fail_at(loc.line, loc.col, name + " 至少需要一个参数");
        std::vector<double> vals;
        if (args.pos.size() == 1 && (args.pos[0].value.type == Value::Type::Tuple ||
                                     args.pos[0].value.type == Value::Type::List)) {
            const Value& v = args.pos[0].value;
            if (v.type == Value::Type::Tuple) vals = v.tuple;
            else {
                for (const Value& e : v.list) vals.push_back(as_number(e, args.pos[0].tok, name.c_str()));
            }
            if (vals.empty()) fail_at(loc.line, loc.col, name + " 的列表不能为空");
        } else {
            for (const ArgVal& a : args.pos) vals.push_back(as_number(a.value, a.tok, name.c_str()));
        }
        double r = vals[0];
        for (double v : vals) r = name == "min" ? std::min(r, v) : std::max(r, v);
        return Value::number(r);
    }
    if (name == "len") {
        npos(1);
        const Value& v = args.pos[0].value;
        if (v.type == Value::Type::Tuple) return Value::number((double)v.tuple.size());
        if (v.type == Value::Type::List) return Value::number((double)v.list.size());
        fail_at(loc.line, loc.col, "len 需要元组或列表");
    }
    if (name == "sum") {
        npos(1);
        const Value& v = args.pos[0].value;
        double s = 0.0;
        if (v.type == Value::Type::Tuple) {
            for (double x : v.tuple) s += x;
        } else if (v.type == Value::Type::List) {
            for (const Value& e : v.list) s += as_number(e, args.pos[0].tok, "sum");
        } else {
            fail_at(loc.line, loc.col, "sum 需要元组或列表");
        }
        return Value::number(s);
    }
    if (is_unsupported_name(name)) {
        fail_unsupported(name, loc);
    }
    fail_at(loc.line, loc.col, "未知函数 '" + name + "'");
}

// ---------------------------------------------------------------------------
// 最终装配：分组枢轴 → (group, material) 桶 → 资产
// ---------------------------------------------------------------------------
namespace {
struct BoundsAcc {
    bool valid = false;
    float mn[3] = { 0.0F, 0.0F, 0.0F };
    float mx[3] = { 0.0F, 0.0F, 0.0F };
    void expand(const float src_mn[3], const float src_mx[3]) {
        if (!valid) {
            for (int i = 0; i < 3; ++i) { mn[i] = src_mn[i]; mx[i] = src_mx[i]; }
            valid = true;
            return;
        }
        for (int i = 0; i < 3; ++i) {
            mn[i] = std::min(mn[i], src_mn[i]);
            mx[i] = std::max(mx[i], src_mx[i]);
        }
    }
};
}  // namespace

ModelAsset Compiler::build_asset() {
    const Token eof = peek();
    std::vector<SourcePart> live;
    live.reserve(sources_.size());
    for (const SourcePart& s : sources_) {
        if (!s.mesh) continue;
        if (s.mesh->geo.indices.empty()) continue;
        live.push_back(s);
    }
    if (live.empty()) fail_at(eof.line, eof.col, "模型没有几何：至少需要一个图元部件（例如 box(...)）");
    if (live.size() > 1024) fail_at(eof.line, eof.col, "部件数量超过上限 1024");

    std::map<std::string, BoundsAcc> group_bounds;
    std::map<std::string, BoundsAcc> direct_bounds;
    BoundsAcc overall;
    bool need_default = false;
    for (const SourcePart& s : live) {
        const MeshBounds mb = mesh_bounds(s.mesh->geo);
        float smn[3], smx[3];
        for (int i = 0; i < 3; ++i) {
            smn[i] = mb.min[i] * unit_scale_;
            smx[i] = mb.max[i] * unit_scale_;
        }
        overall.expand(smn, smx);
        std::string p = s.mesh->group;
        if (!p.empty()) direct_bounds[p].expand(smn, smx);
        while (!p.empty()) {
            group_bounds[p].expand(smn, smx);
            p = parent_path(p);
        }
        if (s.mesh->material < 0) need_default = true;
        else if ((size_t)s.mesh->material >= palette_.size()) {
            fail_at(eof.line, eof.col, "内部错误：材质下标越界");
        }
    }
    const int32_t default_idx = need_default ? ensure_default_material(eof) : -1;

    // 分组枢轴（米）。未显式给 pivot 的默认 origin（模型原点）。
    std::map<std::string, std::array<float, 3>> pivot_m;
    for (const auto& [path, spec] : groups_) {
        double v[3] = { 0.0, 0.0, 0.0 };
        if (spec.kind == GroupSpec::PivotKind::Explicit) {
            v[0] = spec.xyz[0]; v[1] = spec.xyz[1]; v[2] = spec.xyz[2];
        } else if (spec.kind == GroupSpec::PivotKind::Base || spec.kind == GroupSpec::PivotKind::Center) {
            auto bit = direct_bounds.find(path);
            if (bit == direct_bounds.end() || !bit->second.valid) {
                bit = group_bounds.find(path);
            }
            if (bit != group_bounds.end() && bit->second.valid) {
                const BoundsAcc& b = bit->second;
                if (spec.kind == GroupSpec::PivotKind::Base) {
                    v[0] = (b.mn[0] + b.mx[0]) * 0.5;
                    v[1] = b.mn[1];
                    v[2] = (b.mn[2] + b.mx[2]) * 0.5;
                } else {
                    for (int i = 0; i < 3; ++i) v[i] = (b.mn[i] + b.mx[i]) * 0.5;
                }
            }
        }
        pivot_m[path] = { (float)(v[0] * unit_scale_), (float)(v[1] * unit_scale_), (float)(v[2] * unit_scale_) };
    }

    std::vector<std::string> group_paths;
    group_paths.reserve(groups_.size());
    for (const auto& [path, spec] : groups_) { (void)spec; group_paths.push_back(path); }
    std::sort(group_paths.begin(), group_paths.end(), [](const std::string& a, const std::string& b) {
        const int da = path_depth(a), db = path_depth(b);
        if (da != db) return da < db;
        return a < b;
    });

    ModelAsset asset;
    asset.name = opts_.name.empty() ? "model" : opts_.name;
    asset.base_dir = opts_.base_dir;
    asset.groups.reserve(group_paths.size());
    for (const std::string& path : group_paths) {
        Group g;
        g.path = path;
        g.parent = parent_path(path);
        g.name = leaf_name(path);
        const auto& pv = pivot_m[path];
        for (int i = 0; i < 3; ++i) g.pivot[i] = pv[i];
        float pp[3] = { 0.0F, 0.0F, 0.0F };
        if (!g.parent.empty()) {
            auto pit = pivot_m.find(g.parent);
            if (pit != pivot_m.end()) for (int i = 0; i < 3; ++i) pp[i] = pit->second[i];
        }
        for (int i = 0; i < 3; ++i) g.local_position[i] = pv[i] - pp[i];
        asset.groups.push_back(std::move(g));
    }

    struct BucketAcc {
        std::vector<float> verts;
        std::vector<uint32_t> indices;
        BoundsAcc bounds;
    };
    std::map<std::pair<std::string, int32_t>, BucketAcc> buckets;
    uint64_t total_vertices = 0;
    uint64_t total_triangles = 0;
    for (const SourcePart& s : live) {
        const int32_t mat = s.mesh->material < 0 ? default_idx : s.mesh->material;
        const FinalMesh fm = mesh_finalize(s.mesh->geo, s.mesh->smooth_deg, unit_scale_);
        if (fm.indices.empty()) continue;
        if ((int)buckets.size() > kMqmMaxBuckets) {
            fail_at(eof.line, eof.col, "网格桶数量超过上限 " + std::to_string(kMqmMaxBuckets));
        }
        total_vertices += fm.vertex_count;
        total_triangles += fm.triangle_count;
        if (total_vertices > kMqmMaxVertices) {
            fail_at(eof.line, eof.col, "模型顶点数超过上限 " + std::to_string(kMqmMaxVertices));
        }
        if (total_triangles > kMqmMaxTriangles) {
            fail_at(eof.line, eof.col, "模型三角形数超过上限 " + std::to_string(kMqmMaxTriangles));
        }
        const std::string& group = s.mesh->group;
        float pivot[3] = { 0.0F, 0.0F, 0.0F };
        if (!group.empty()) {
            auto pit = pivot_m.find(group);
            if (pit != pivot_m.end()) for (int i = 0; i < 3; ++i) pivot[i] = pit->second[i];
        }
        BucketAcc& acc = buckets[{ group, mat }];
        const uint32_t base = (uint32_t)(acc.verts.size() / 12);
        acc.verts.reserve(acc.verts.size() + fm.vertices.size());
        for (size_t i = 0; i < fm.vertices.size(); i += 12) {
            acc.verts.push_back(fm.vertices[i + 0] - pivot[0]);
            acc.verts.push_back(fm.vertices[i + 1] - pivot[1]);
            acc.verts.push_back(fm.vertices[i + 2] - pivot[2]);
            for (size_t k = 3; k < 12; ++k) acc.verts.push_back(fm.vertices[i + k]);
        }
        acc.indices.reserve(acc.indices.size() + fm.indices.size());
        for (uint32_t idx : fm.indices) acc.indices.push_back(idx + base);
        float bmn[3], bmx[3];
        for (int i = 0; i < 3; ++i) { bmn[i] = fm.bounds.min[i] - pivot[i]; bmx[i] = fm.bounds.max[i] - pivot[i]; }
        acc.bounds.expand(bmn, bmx);
    }
    if (buckets.empty()) fail_at(eof.line, eof.col, "模型没有有效三角形");
    if (buckets.size() > (size_t)kMqmMaxBuckets) {
        fail_at(eof.line, eof.col, "网格桶数量超过上限 " + std::to_string(kMqmMaxBuckets));
    }

    // 同级节点重名校验：分组段名与材质叶名不能相同（否则 node_find_path 歧义）。
    std::map<std::string, std::set<std::string>> child_groups;
    for (const auto& [path, spec] : groups_) {
        (void)spec;
        child_groups[parent_path(path)].insert(leaf_name(path));
    }
    std::map<std::string, std::set<std::string>> leaves;
    for (const auto& [key, acc] : buckets) {
        (void)acc;
        if ((size_t)key.second >= palette_.size()) fail_at(eof.line, eof.col, "内部错误：材质下标越界");
        leaves[key.first].insert(palette_[(size_t)key.second].name);
    }
    for (const auto& [parent, leaves_set] : leaves) {
        auto cit = child_groups.find(parent);
        if (cit == child_groups.end()) continue;
        for (const std::string& leaf : leaves_set) {
            if (cit->second.count(leaf)) {
                fail_at(eof.line, eof.col, "同级分组与材质叶节点重名 '" + leaf + "'（请改材质名或分组名）");
            }
        }
    }

    asset.parts.reserve(buckets.size());
    for (auto& [key, acc] : buckets) {
        if (acc.verts.empty() || acc.indices.empty()) continue;
        Part p;
        p.group = key.first;
        p.material = key.second;
        p.node_name = palette_[(size_t)key.second].name;
        p.name = p.group.empty() ? p.node_name : (p.group + "/" + p.node_name);
        p.vertices = std::move(acc.verts);
        p.indices = std::move(acc.indices);
        if (acc.bounds.valid) {
            for (int i = 0; i < 3; ++i) { p.bounds_min[i] = acc.bounds.mn[i]; p.bounds_max[i] = acc.bounds.mx[i]; }
        }
        asset.parts.push_back(std::move(p));
    }
    if (asset.parts.empty()) fail_at(eof.line, eof.col, "模型没有有效三角形");
    asset.materials = palette_;
    for (int i = 0; i < 3; ++i) {
        asset.bounds_min[i] = overall.valid ? overall.mn[i] : 0.0F;
        asset.bounds_max[i] = overall.valid ? overall.mx[i] : 0.0F;
    }
    asset.vertex_count = (uint32_t)total_vertices;
    asset.triangle_count = (uint32_t)total_triangles;
    (void)units_set_;
    return asset;
}

ModelAsset Compiler::run() {
    if (src_.size() > kMqmMaxSourceBytes) {
        fail_at(1, 1, "源码超过上限 " + std::to_string(kMqmMaxSourceBytes) + " 字节");
    }
    Lexer lx(src_);
    toks_ = std::move(lx.tokens);
    if (toks_.empty()) toks_.push_back(Token{});
    load_params_json();
    while (true) {
        skip_newlines();
        if (at(Tk::End)) break;
        parse_statement();
        expect_newline_or_end();
    }
    for (const auto& [k, v] : overrides_) {
        (void)v;
        if (!overrides_used_.count(k)) {
            fail_at(peek().line, peek().col, "未知的参数覆盖 '" + k + "'（没有同名 param 声明）");
        }
    }
    return build_asset();
}

bool compile_model(const std::string& source, const CompileOptions& options, ModelAsset& out, CompileError& error) {
#ifdef MQM_ASAN_LONGJMP
    /* 见 fail_at 上方说明：ASan(MSVC) 下不抛 C++ 异常，用 longjmp 返回错误。
     * 错误路径会跳过解析帧的局部临时对象析构；Compiler 自身在堆上，会被显式释放。 */
    g_mqm_parse_error = ParseError{};
    Compiler* volatile compiler = nullptr;
    std::jmp_buf env;
    g_mqm_parse_jmp = &env;
    if (std::setjmp(env) != 0) {
        g_mqm_parse_jmp = nullptr;
        error.line = g_mqm_parse_error.line;
        error.column = g_mqm_parse_error.col;
        error.message = g_mqm_parse_error.msg;
        if (compiler) delete compiler;
        return false;
    }
    compiler = new Compiler(source, options);
    ModelAsset asset = compiler->run();
    delete compiler;
    compiler = nullptr;
    g_mqm_parse_jmp = nullptr;
    out = std::move(asset);
    error = CompileError{};
    return true;
#else
    try {
        Compiler compiler(source, options);
        ModelAsset asset = compiler.run();
        out = std::move(asset);
        error = CompileError{};
        return true;
    } catch (const ParseError& e) {
        error.line = e.line;
        error.column = e.col;
        error.message = e.msg;
        return false;
    } catch (const std::exception& e) {
        error.line = 1;
        error.column = 1;
        error.message = std::string("内部错误：") + e.what();
        return false;
    } catch (...) {
        error.line = 1;
        error.column = 1;
        error.message = "内部错误";
        return false;
    }
#endif
}

}  // namespace maque::rt::mdl
