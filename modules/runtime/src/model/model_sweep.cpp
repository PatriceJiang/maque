/* MQM v1 放样（loft）与扫掠（sweep）算子（纯 CPU、无 Engine 依赖）。
 *
 * 约定（与 model_geometry.h 一致）：
 *   - Y-up、右手系；输入输出均为 DSL 单位，不做单位换算。
 *   - 截面轮廓先去连续重复点/闭合重复点，并统一成 2D 逆时针（有符号面积 > 0）：
 *     loft 的 (x,z) 平面与 sweep 的局部 (u,v) 平面都按同一约定；输出三角形最后用
 *     有符号体积检查，若为负则整体翻转，保证实体朝外。
 *   - loft：截面 (y, [(x,z)...])，按 y 严格递增或严格递减给出；递减时本实现会整体
 *     反转成递增（保持截面与轮廓内容不变），并始终在最小 y / 最大 y 处封盖。
 *     顶点数相同（去掉连续重复点后的原始拐角数）直接按原顺序连接，不旋转起点，也不
 *     丢弃共线拐角；顶点数不同且 exact=false 时按周长等弧长重采样到 segs 点
 *     （segs=0 视为缺省 24）。重采样前先清掉共线冗余点，起点取每个截面面积质心指向
 *     +X 方向上最近的顶点（并列时取角度较小者），使各截面的 0 号点方向一致、避免额外
 *     扭转。侧壁 u=弧长/周长，v=累计截面 y 距离；封盖 UV=(x,z)。
 *   - sweep：局部截面 (u,v) 统一为逆时针；路径相邻点距离必须大于零，首尾不重合
 *     （closed=true 时至少 3 个路径点，避免两点沿原路来回重叠）。初始标架严格按
 *     头文件：T=首段方向，|T·Y|<0.99 时
 *     U=normalize(Y×T)，否则 U 取 +X 在 T 法平面上的投影（T=±Y 时即 +X），V=T×U。
 *     路径点切线：首点=首段方向、末点=末段方向，中间点=相邻两段单位方向的角平分线
 *     （使折弯处截面居中；180° 折返视为退化并报错）；相邻切线间用最小旋转（Rodrigues）
 *     平行输运 U/V，因此路径不产生额外扭转。scale=lerp(1, scale_end, s/L)，
 *     twist 绕当点切线按右手定则旋转 U/V。s/L 按输入折线的累计长度计算（closed=true
 *     也按开放折线计算，再首尾连接并补一圈截面，接缝处允许可见的缩放/扭转跳变）。
 *     侧壁 u=轮廓周长参数，v=累计路径长度（closed 时接缝一圈 v 继续累计到闭合周长）；
 *     封盖 UV=局部 (u,v) 平面坐标。
 *   - 封盖先用 triangulate_polygon 三角化。重采样会在直边上留下共线点，而
 *     triangulate_polygon 内部会清掉共线点；为保持与侧壁同一组边界顶点（避免 T 形
 *     接缝），本文件把三角化结果在外边界上细分到侧壁轮廓的每个点（细分三角形用
 *     质心扇形，非退化），内部对角线保持不变。
 *   - 限制：loft 不支持带洞截面 / 首尾环形闭合（始终有两端盖）；sweep 不支持带洞
 *     截面，也不检查扫掠面自交（仅检查输入轮廓、路径相邻段与最终体积）；closed=true
 *     的接缝标架按约定沿用开放折线计算，因此首末段切线不一致时接缝处会有扭转。
 */
#include "model_geometry.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace maque::rt::mdl {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr int kLoftDefaultSegs = 24;
constexpr int kLoftMinSegs = 8;
constexpr int kLoftMaxSegs = 128;
/* 路径相邻点（或闭合首尾）距离不超过该值视为零长度；远小于正常 DSL 尺寸。 */
constexpr double kMinPathSegment = 1e-9;
/* 退化三角形阈值，与 model_mesh.cpp 的 MeshBuilder 保持一致（叉积长度平方）。 */
constexpr double kMinTriangleCrossSq = 1e-30;

bool finite_float(double v) {
    return std::isfinite(v) && std::fabs(v) <= static_cast<double>(std::numeric_limits<float>::max());
}

bool finite_vec2(const Vec2& p) {
    return std::isfinite(p.x) && std::isfinite(p.y);
}

bool finite_vec3(const Vec3& p) {
    return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
}

/* 内部用 double 做标架/插值，避免平行输运与长路径累计的浮点漂移。 */
struct Vec3d {
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
};

inline Vec3d operator+(const Vec3d& a, const Vec3d& b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
inline Vec3d operator-(const Vec3d& a, const Vec3d& b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
inline Vec3d operator*(const Vec3d& a, double s) { return { a.x * s, a.y * s, a.z * s }; }
inline Vec3d operator/(const Vec3d& a, double s) { return { a.x / s, a.y / s, a.z / s }; }
inline double dotv(const Vec3d& a, const Vec3d& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3d crossv(const Vec3d& a, const Vec3d& b) {
    return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
}
inline double lenv(const Vec3d& a) { return std::sqrt(dotv(a, a)); }
inline Vec3d normalizev(const Vec3d& a) {
    const double l = lenv(a);
    return l > 1e-12 ? a / l : Vec3d{};
}

inline Vec3d to3d(const Vec3& p) { return { p.x, p.y, p.z }; }

Vec3d rotate_about(const Vec3d& v, const Vec3d& axis, double angle) {
    const double c = std::cos(angle);
    const double s = std::sin(angle);
    return v * c + crossv(axis, v) * s + axis * (dotv(axis, v) * (1.0 - c));
}

double distance2(const Vec2& a, const Vec2& b) {
    const double dx = static_cast<double>(b.x) - static_cast<double>(a.x);
    const double dy = static_cast<double>(b.y) - static_cast<double>(a.y);
    return std::sqrt(dx * dx + dy * dy);
}

bool same2_exact(const Vec2& a, const Vec2& b) {
    return a.x == b.x && a.y == b.y;
}

/* 网格构建器：只写 pos+uv 与索引；跳过近零面积三角形；记录非有限坐标。 */
struct MeshBuilder {
    MeshData mesh;
    bool finite = true;

    void reserve(size_t verts, size_t tris) {
        mesh.vertices.reserve(verts);
        mesh.indices.reserve(tris * 3);
    }

    uint32_t add(double x, double y, double z, double u, double v) {
        if (mesh.vertices.size() >= static_cast<size_t>(std::numeric_limits<uint32_t>::max())) {
            finite = false;
            return 0;
        }
        auto comp = [this](double value) -> float {
            if (!finite_float(value)) {
                finite = false;
                return 0.0F;
            }
            return static_cast<float>(value);
        };
        MeshData::Vertex vert;
        vert.x = comp(x);
        vert.y = comp(y);
        vert.z = comp(z);
        vert.u = comp(u);
        vert.v = comp(v);
        mesh.vertices.push_back(vert);
        return static_cast<uint32_t>(mesh.vertices.size() - 1);
    }

    void tri(uint32_t a, uint32_t b, uint32_t c) {
        const size_t n = mesh.vertices.size();
        if (a == b || b == c || a == c || a >= n || b >= n || c >= n) return;
        const MeshData::Vertex& va = mesh.vertices[a];
        const MeshData::Vertex& vb = mesh.vertices[b];
        const MeshData::Vertex& vc = mesh.vertices[c];
        const double ux = static_cast<double>(vb.x) - static_cast<double>(va.x);
        const double uy = static_cast<double>(vb.y) - static_cast<double>(va.y);
        const double uz = static_cast<double>(vb.z) - static_cast<double>(va.z);
        const double vx = static_cast<double>(vc.x) - static_cast<double>(va.x);
        const double vy = static_cast<double>(vc.y) - static_cast<double>(va.y);
        const double vz = static_cast<double>(vc.z) - static_cast<double>(va.z);
        const double cx = uy * vz - uz * vy;
        const double cy = uz * vx - ux * vz;
        const double cz = ux * vy - uy * vx;
        const double len2 = cx * cx + cy * cy + cz * cz;
        if (!(len2 > kMinTriangleCrossSq) || !std::isfinite(len2)) return;
        mesh.indices.push_back(a);
        mesh.indices.push_back(b);
        mesh.indices.push_back(c);
    }
};

/* 有符号体积（散度定理）。以首顶点为参考点，对闭合网格平移不变且数值更稳。 */
double signed_volume(const MeshData& mesh) {
    if (mesh.vertices.empty() || mesh.indices.size() < 3) return 0.0;
    const MeshData::Vertex& ref = mesh.vertices[0];
    double sum = 0.0;
    const size_t vn = mesh.vertices.size();
    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        const uint32_t ia = mesh.indices[i];
        const uint32_t ib = mesh.indices[i + 1];
        const uint32_t ic = mesh.indices[i + 2];
        if (ia >= vn || ib >= vn || ic >= vn) continue;
        const MeshData::Vertex& a = mesh.vertices[ia];
        const MeshData::Vertex& b = mesh.vertices[ib];
        const MeshData::Vertex& c = mesh.vertices[ic];
        const double ax = static_cast<double>(a.x) - static_cast<double>(ref.x);
        const double ay = static_cast<double>(a.y) - static_cast<double>(ref.y);
        const double az = static_cast<double>(a.z) - static_cast<double>(ref.z);
        const double bx = static_cast<double>(b.x) - static_cast<double>(ref.x);
        const double by = static_cast<double>(b.y) - static_cast<double>(ref.y);
        const double bz = static_cast<double>(b.z) - static_cast<double>(ref.z);
        const double cx = static_cast<double>(c.x) - static_cast<double>(ref.x);
        const double cy = static_cast<double>(c.y) - static_cast<double>(ref.y);
        const double cz = static_cast<double>(c.z) - static_cast<double>(ref.z);
        sum += ax * (by * cz - bz * cy) - ay * (bx * cz - bz * cx) + az * (bx * cy - by * cx);
    }
    return sum / 6.0;
}

/* 输出实体最终定向：有符号体积为负则翻转所有三角形；体积为零/非有限报错。 */
bool finish_solid(MeshData& mesh, const char* what, std::string& err) {
    const double volume = signed_volume(mesh);
    if (!std::isfinite(volume)) {
        err = std::string(what) + " 生成结果有符号体积非有限（坐标可能溢出）";
        return false;
    }
    if (volume < 0.0) {
        for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
            std::swap(mesh.indices[i + 1], mesh.indices[i + 2]);
        }
    }
    if (!(std::fabs(volume) > 0.0)) {
        err = std::string(what) + " 生成结果体积退化（可能自交、共面或输入退化）";
        return false;
    }
    return true;
}

/* 只去除连续重复点与首尾重复（闭合点），保留共线拐角；不改变绕序。 */
std::vector<Vec2> dedupe_loop(const std::vector<Vec2>& raw) {
    std::vector<Vec2> out;
    if (raw.empty()) return out;
    float scale = 1.0F;
    for (const Vec2& p : raw) scale = std::max(scale, std::max(std::fabs(p.x), std::fabs(p.y)));
    const float eps = 1e-7F * scale;
    auto close = [eps](const Vec2& a, const Vec2& b) {
        return std::fabs(a.x - b.x) <= eps && std::fabs(a.y - b.y) <= eps;
    };
    for (const Vec2& p : raw) {
        if (out.empty() || !close(out.back(), p)) out.push_back(p);
    }
    while (out.size() > 1 && close(out.front(), out.back())) out.pop_back();
    return out;
}

/* 去连续重复点并把方向统一成有符号面积 > 0（CCW）。共线冗余点保留：等顶点数放样
 * 要按原拐角顺序直接连接；封盖三角化会自行清理共线点，再由 emit_cap 补回边界。 */
bool prepare_loop(const std::vector<Vec2>& raw, std::vector<Vec2>& loop, std::string& why) {
    loop.clear();
    why.clear();
    if (raw.size() < 3) {
        why = "轮廓少于 3 个点";
        return false;
    }
    for (const Vec2& p : raw) {
        if (!finite_vec2(p)) {
            why = "轮廓包含非有限坐标";
            return false;
        }
    }
    loop = dedupe_loop(raw);
    if (loop.size() < 3) {
        why = "去除重复点后有效顶点少于 3 个";
        return false;
    }
    const double area = polygon_area_signed(loop);
    if (!std::isfinite(area) || !(std::fabs(area) > 0.0)) {
        why = "轮廓面积退化";
        return false;
    }
    if (area < 0.0) std::reverse(loop.begin(), loop.end());
    return true;
}

/* 闭合轮廓的 u 参数：u[i] = 从 0 号点到 i 号点的累计弧长 / 周长。 */
bool compute_u_fractions(const std::vector<Vec2>& loop, std::vector<double>& u) {
    const size_t n = loop.size();
    u.assign(n, 0.0);
    if (n < 3) return false;
    std::vector<double> cum(n + 1, 0.0);
    for (size_t i = 0; i < n; ++i) cum[i + 1] = cum[i] + distance2(loop[i], loop[(i + 1) % n]);
    const double total = cum[n];
    if (!(total > 0.0) || !std::isfinite(total)) return false;
    for (size_t i = 0; i < n; ++i) u[i] = cum[i] / total;
    return true;
}

/* 闭合轮廓按等弧长重采样为 segs 个点，起点取面积质心 +X 方向上最近的顶点。 */
std::vector<Vec2> resample_loop(const std::vector<Vec2>& loop, int segs) {
    const size_t n = loop.size();
    std::vector<Vec2> out;
    if (n < 3 || segs < 3) return out;

    /* 面积质心（输入已归一化为 CCW；退化时退回顶点平均）。 */
    double area2 = 0.0;
    double sx = 0.0;
    double sz = 0.0;
    for (size_t i = 0; i < n; ++i) {
        const Vec2& p = loop[i];
        const Vec2& q = loop[(i + 1) % n];
        const double cr = static_cast<double>(p.x) * static_cast<double>(q.y) -
                          static_cast<double>(p.y) * static_cast<double>(q.x);
        area2 += cr;
        sx += (static_cast<double>(p.x) + static_cast<double>(q.x)) * cr;
        sz += (static_cast<double>(p.y) + static_cast<double>(q.y)) * cr;
    }
    double cx = 0.0;
    double cz = 0.0;
    if (std::isfinite(area2) && std::fabs(area2) > 1e-18) {
        cx = sx / (3.0 * area2);
        cz = sz / (3.0 * area2);
    } else {
        for (const Vec2& p : loop) {
            cx += p.x;
            cz += p.y;
        }
        cx /= static_cast<double>(n);
        cz /= static_cast<double>(n);
    }

    size_t start = 0;
    double best_dist = std::numeric_limits<double>::infinity();
    double best_angle = std::numeric_limits<double>::infinity();
    for (size_t i = 0; i < n; ++i) {
        const double dx = static_cast<double>(loop[i].x) - cx;
        const double dz = static_cast<double>(loop[i].y) - cz;
        if (!(std::sqrt(dx * dx + dz * dz) > 0.0)) continue;
        double ang = std::atan2(dz, dx);
        if (ang < 0.0) ang += 2.0 * kPi;
        const double dist = std::min(ang, 2.0 * kPi - ang);
        if (dist < best_dist - 1e-12 || (std::fabs(dist - best_dist) <= 1e-12 && ang < best_angle)) {
            best_dist = dist;
            best_angle = ang;
            start = i;
        }
    }

    std::vector<Vec2> rot(n);
    for (size_t k = 0; k < n; ++k) rot[k] = loop[(start + k) % n];
    std::vector<double> cum(n + 1, 0.0);
    for (size_t k = 0; k < n; ++k) cum[k + 1] = cum[k] + distance2(rot[k], rot[(k + 1) % n]);
    const double total = cum[n];
    if (!(total > 0.0) || !std::isfinite(total)) return out;

    out.reserve(static_cast<size_t>(segs));
    size_t edge = 0;
    for (int k = 0; k < segs; ++k) {
        const double s = total * static_cast<double>(k) / static_cast<double>(segs);
        while (edge + 1 < n && s > cum[edge + 1]) ++edge;
        const double edge_len = cum[edge + 1] - cum[edge];
        double f = edge_len > 0.0 ? (s - cum[edge]) / edge_len : 0.0;
        if (f < 0.0) f = 0.0;
        if (f > 1.0) f = 1.0;
        const Vec2& a = rot[edge];
        const Vec2& b = rot[(edge + 1) % n];
        out.push_back({ static_cast<float>(static_cast<double>(a.x) + (static_cast<double>(b.x) - a.x) * f),
                        static_cast<float>(static_cast<double>(a.y) + (static_cast<double>(b.y) - a.y) * f) });
    }
    return out;
}

/* 封盖：用 triangulate_polygon 的结果，并把三角形外边界细分到 loop 的每个顶点。
 * loop 是侧壁使用的闭合轮廓（已去重并归一化为 CCW，可含共线拐角）；cap_points/cap_tris
 * 是 triangulate_polygon 对 loop 的输出（可能移除了共线点）。add_vertex 负责写入位置/UV 并返回顶点索引；
 * reverse=true 时反转整体绕序（用于 loft 顶盖与 sweep 起始盖）。
 * 若某三角面有边界边跨过被清理的共线点，则在该面质心处加一个内点做扇形细分，
 * 使外边界逐段与侧壁顶点一致；无跨点的面原样输出。 */
template <typename AddVertex>
bool emit_cap(MeshBuilder& builder, const std::vector<Vec2>& loop, const std::vector<Vec2>& cap_points,
              const std::vector<std::array<uint32_t, 3>>& cap_tris, bool reverse, AddVertex&& add_vertex,
              std::string& err) {
    err.clear();
    const size_t n = loop.size();
    if (n < 3 || cap_points.size() < 3 || cap_tris.empty()) {
        err = "三角化结果为空";
        return false;
    }

    std::vector<uint32_t> cap_vid(n);
    for (size_t i = 0; i < n; ++i) cap_vid[i] = add_vertex(loop[i]);

    /* 将 cap_points 按顺序映射回 loop 下标（cap_points 是 loop 的有序子集）。 */
    std::vector<size_t> to_side(cap_points.size(), n);
    std::vector<uint8_t> is_cap(n, 0);
    size_t si = n;
    for (size_t i = 0; i < n; ++i) {
        if (same2_exact(loop[i], cap_points[0])) {
            si = i;
            break;
        }
    }
    if (si == n) {
        err = "封盖顶点与侧壁轮廓不一致";
        return false;
    }
    for (size_t ci = 0; ci < cap_points.size(); ++ci) {
        size_t guard = 0;
        while (guard < n && !same2_exact(loop[si], cap_points[ci])) {
            si = (si + 1) % n;
            ++guard;
        }
        if (guard == n || is_cap[si]) {
            err = "封盖顶点与侧壁轮廓不一致";
            return false;
        }
        to_side[ci] = si;
        is_cap[si] = 1;
        si = (si + 1) % n;
    }

    auto edge_key = [](uint32_t a, uint32_t b) -> uint64_t {
        const uint32_t lo = a < b ? a : b;
        const uint32_t hi = a < b ? b : a;
        return (static_cast<uint64_t>(lo) << 32) | static_cast<uint64_t>(hi);
    };
    std::map<uint64_t, int> edge_count;
    for (const auto& t : cap_tris) {
        for (int k = 0; k < 3; ++k) {
            const uint32_t a = t[k];
            const uint32_t b = t[(k + 1) % 3];
            if (a >= cap_points.size() || b >= cap_points.size() || a == b) {
                err = "封盖三角形索引无效";
                return false;
            }
            ++edge_count[edge_key(a, b)];
        }
    }

    for (const auto& t : cap_tris) {
        /* 该三角形外边界上的完整顶点序列（loop 下标，CCW）；内部边不插点。 */
        std::vector<size_t> seq;
        seq.reserve(8);
        for (int k = 0; k < 3; ++k) {
            const uint32_t a = t[k];
            const uint32_t b = t[(k + 1) % 3];
            const size_t sa = to_side[a];
            const size_t sb = to_side[b];
            const size_t mark = seq.size();
            seq.push_back(sa);
            if (edge_count[edge_key(a, b)] != 1) continue;  /* 内部对角线 */
            size_t cur = sa;
            bool reached = false;
            for (size_t step = 0; step < n; ++step) {
                cur = (cur + 1) % n;
                if (cur == sb) {
                    reached = true;
                    break;
                }
                if (is_cap[cur]) break;  /* 正常情况下不会跨过另一个 cap 点 */
                seq.push_back(cur);
            }
            if (!reached) seq.resize(mark + 1);  /* 保守回退：只保留直边 */
        }

        if (seq.size() == 3) {
            const uint32_t v0 = cap_vid[seq[0]];
            const uint32_t v1 = cap_vid[seq[1]];
            const uint32_t v2 = cap_vid[seq[2]];
            if (reverse) {
                builder.tri(v0, v2, v1);
            } else {
                builder.tri(v0, v1, v2);
            }
            continue;
        }

        /* 边界被细分：在原始三角形质心处加内点，扇形覆盖整个三角形；边界段逐一保留。 */
        const Vec2& a = cap_points[t[0]];
        const Vec2& b = cap_points[t[1]];
        const Vec2& c = cap_points[t[2]];
        const Vec2 center{ static_cast<float>((static_cast<double>(a.x) + b.x + c.x) / 3.0),
                           static_cast<float>((static_cast<double>(a.y) + b.y + c.y) / 3.0) };
        const uint32_t cv = add_vertex(center);
        const size_t m = seq.size();
        for (size_t j = 0; j < m; ++j) {
            const uint32_t v1 = cap_vid[seq[j]];
            const uint32_t v2 = cap_vid[seq[(j + 1) % m]];
            if (reverse) {
                builder.tri(cv, v2, v1);
            } else {
                builder.tri(cv, v1, v2);
            }
        }
    }
    return true;
}

}  // namespace

bool mesh_loft(const std::vector<LoftSection>& sections, int segs, bool exact, MeshData& out, std::string& err) {
    out = MeshData{};
    err.clear();
    auto fail = [&](std::string message) {
        err = std::move(message);
        out = MeshData{};
        return false;
    };

    const size_t nsec = sections.size();
    if (nsec < 2) return fail("loft 至少需要 2 个截面");
    for (size_t i = 0; i < nsec; ++i) {
        if (!std::isfinite(sections[i].y)) {
            return fail("loft 第 " + std::to_string(i + 1) + " 个截面的 y 坐标非有限");
        }
        if (sections[i].profile.size() < 3) {
            return fail("loft 第 " + std::to_string(i + 1) + " 个截面轮廓少于 3 个点");
        }
        for (const Vec2& p : sections[i].profile) {
            if (!finite_vec2(p)) {
                return fail("loft 第 " + std::to_string(i + 1) + " 个截面轮廓包含非有限坐标");
            }
        }
    }

    const bool ascending = sections[1].y > sections[0].y;
    const bool descending = sections[1].y < sections[0].y;
    if (!ascending && !descending) {
        return fail("loft 截面 y 必须严格递增或严格递减（第 1 与第 2 个截面 y 相等）");
    }
    for (size_t i = 1; i < nsec; ++i) {
        if (ascending && !(sections[i].y > sections[i - 1].y)) {
            return fail("loft 截面 y 必须严格递增（第 " + std::to_string(i) + " 与第 " +
                        std::to_string(i + 1) + " 个截面）");
        }
        if (descending && !(sections[i].y < sections[i - 1].y)) {
            return fail("loft 截面 y 必须严格递减（第 " + std::to_string(i) + " 与第 " +
                        std::to_string(i + 1) + " 个截面）");
        }
    }

    /* 统一成 y 递增的顺序；order[pos] 指向原始输入下标，用于报错。 */
    std::vector<size_t> order(nsec);
    for (size_t pos = 0; pos < nsec; ++pos) order[pos] = ascending ? pos : (nsec - 1 - pos);

    std::vector<std::vector<Vec2>> profiles(nsec);
    for (size_t pos = 0; pos < nsec; ++pos) {
        const size_t oi = order[pos];
        std::string why;
        if (!prepare_loop(sections[oi].profile, profiles[pos], why)) {
            return fail("loft 第 " + std::to_string(oi + 1) + " 个截面无效：" + why);
        }
    }

    /* 每个截面先做一次三角化校验（同时检查自交/退化）；首末截面留作封盖数据。 */
    std::vector<std::vector<Vec2>> cap_points(nsec);
    std::vector<std::vector<std::array<uint32_t, 3>>> cap_tris(nsec);
    for (size_t pos = 0; pos < nsec; ++pos) {
        std::vector<Vec2> cpts;
        std::vector<std::array<uint32_t, 3>> ctris;
        std::string terr;
        if (!triangulate_polygon(profiles[pos], {}, cpts, ctris, &terr)) {
            return fail("loft 第 " + std::to_string(order[pos] + 1) + " 个截面轮廓无效：" + terr);
        }
        if (pos == 0 || pos + 1 == nsec) {
            cap_points[pos] = std::move(cpts);
            cap_tris[pos] = std::move(ctris);
        }
    }

    size_t ring_n = profiles[0].size();
    bool same_count = true;
    size_t first_diff = 0;
    for (size_t pos = 1; pos < nsec; ++pos) {
        if (profiles[pos].size() != ring_n) {
            same_count = false;
            first_diff = pos;
            break;
        }
    }

    if (!same_count) {
        if (exact) {
            return fail("loft 截面顶点数不一致（第 " + std::to_string(order[0] + 1) + " 个截面 " +
                        std::to_string(ring_n) + " 个顶点，第 " + std::to_string(order[first_diff] + 1) +
                        " 个截面 " + std::to_string(profiles[first_diff].size()) +
                        " 个顶点），exact=true 要求所有截面顶点数相同");
        }
        const int segs_eff = segs == 0 ? kLoftDefaultSegs : segs;
        if (segs_eff < kLoftMinSegs || segs_eff > kLoftMaxSegs) {
            return fail("loft 截面顶点数不一致，需要重采样；segs 必须在 8..128 之间（当前 " +
                        std::to_string(segs) + "）");
        }
        for (size_t pos = 0; pos < nsec; ++pos) {
            /* 重采样前清掉共线冗余点，让“+X 方向最近顶点”的起点只在有效拐角上选择，
             * 避免某截面恰在 +X 边中间多一个共线采样点而与其他截面错开相位。 */
            const std::vector<Vec2> src = clean_loop(profiles[pos]);
            if (src.size() < 3) {
                return fail("loft 第 " + std::to_string(order[pos] + 1) + " 个截面重采样前轮廓退化");
            }
            std::vector<Vec2> rs = resample_loop(src, segs_eff);
            if (rs.size() != static_cast<size_t>(segs_eff)) {
                return fail("loft 第 " + std::to_string(order[pos] + 1) + " 个截面重采样失败");
            }
            const double area = polygon_area_signed(rs);
            if (!std::isfinite(area) || !(area > 0.0)) {
                return fail("loft 第 " + std::to_string(order[pos] + 1) + " 个截面重采样后轮廓退化");
            }
            profiles[pos] = std::move(rs);
        }
        ring_n = static_cast<size_t>(segs_eff);
        for (size_t pos = 0; pos < nsec; ++pos) {
            std::vector<Vec2> cpts;
            std::vector<std::array<uint32_t, 3>> ctris;
            std::string terr;
            if (!triangulate_polygon(profiles[pos], {}, cpts, ctris, &terr)) {
                return fail("loft 第 " + std::to_string(order[pos] + 1) + " 个截面重采样后轮廓无效：" + terr);
            }
            if (pos == 0 || pos + 1 == nsec) {
                cap_points[pos] = std::move(cpts);
                cap_tris[pos] = std::move(ctris);
            }
        }
    }

    std::vector<std::vector<double>> u_frac(nsec);
    for (size_t pos = 0; pos < nsec; ++pos) {
        if (!compute_u_fractions(profiles[pos], u_frac[pos])) {
            return fail("loft 第 " + std::to_string(order[pos] + 1) + " 个截面轮廓退化（周长为零）");
        }
    }

    std::vector<double> v(nsec, 0.0);
    for (size_t pos = 1; pos < nsec; ++pos) {
        const double dy = static_cast<double>(sections[order[pos]].y) - static_cast<double>(sections[order[pos - 1]].y);
        v[pos] = v[pos - 1] + dy;
    }

    MeshBuilder builder;
    builder.reserve(nsec * (ring_n + 1) + 2 * (ring_n + 8),
                    (nsec - 1) * ring_n * 2 + 2 * (ring_n * 2 + 8));

    /* 侧壁：每截面存 ring_n+1 列（最后列复制 0 号点且 u=1，保证 UV 接缝）。 */
    std::vector<uint32_t> row_base(nsec);
    for (size_t pos = 0; pos < nsec; ++pos) {
        row_base[pos] = static_cast<uint32_t>(builder.mesh.vertices.size());
        const double y = static_cast<double>(sections[order[pos]].y);
        for (size_t k = 0; k <= ring_n; ++k) {
            const size_t li = k == ring_n ? 0 : k;
            const Vec2& p = profiles[pos][li];
            const double u = k == ring_n ? 1.0 : u_frac[pos][k];
            builder.add(static_cast<double>(p.x), y, static_cast<double>(p.y), u, v[pos]);
        }
    }
    for (size_t pos = 0; pos + 1 < nsec; ++pos) {
        for (size_t k = 0; k < ring_n; ++k) {
            const uint32_t a = row_base[pos] + static_cast<uint32_t>(k);
            const uint32_t b = a + 1;
            const uint32_t d = row_base[pos + 1] + static_cast<uint32_t>(k);
            const uint32_t c = d + 1;
            /* (x,z) 轮廓为 CCW、y 递增：quad(a,d,c,b) 朝外。 */
            builder.tri(a, d, c);
            builder.tri(a, c, b);
        }
    }

    /* 封盖：下盖 (-Y) 保持 2D CCW 绕序；上盖 (+Y) 反转。 */
    std::string cap_err;
    auto add_bottom = [&](const Vec2& p) -> uint32_t {
        return builder.add(static_cast<double>(p.x), static_cast<double>(sections[order[0]].y),
                           static_cast<double>(p.y), static_cast<double>(p.x), static_cast<double>(p.y));
    };
    if (!emit_cap(builder, profiles[0], cap_points[0], cap_tris[0], false, add_bottom, cap_err)) {
        return fail("loft 下盖生成失败：" + cap_err);
    }
    auto add_top = [&](const Vec2& p) -> uint32_t {
        return builder.add(static_cast<double>(p.x), static_cast<double>(sections[order[nsec - 1]].y),
                           static_cast<double>(p.y), static_cast<double>(p.x), static_cast<double>(p.y));
    };
    if (!emit_cap(builder, profiles[nsec - 1], cap_points[nsec - 1], cap_tris[nsec - 1], true, add_top, cap_err)) {
        return fail("loft 上盖生成失败：" + cap_err);
    }

    if (!builder.finite) return fail("loft 生成坐标超出浮点范围");
    MeshData mesh = std::move(builder.mesh);
    if (!finish_solid(mesh, "loft", err)) {
        out = MeshData{};
        return false;
    }
    out = std::move(mesh);
    err.clear();
    return true;
}

bool mesh_sweep(const std::vector<Vec2>& profile, const std::vector<Vec3>& path, float scale_end, float twist_deg,
                bool closed, MeshData& out, std::string& err) {
    out = MeshData{};
    err.clear();
    auto fail = [&](std::string message) {
        err = std::move(message);
        out = MeshData{};
        return false;
    };

    if (profile.size() < 3) return fail("sweep 截面轮廓少于 3 个点");
    for (const Vec2& p : profile) {
        if (!finite_vec2(p)) return fail("sweep 截面轮廓包含非有限坐标");
    }
    if (!std::isfinite(scale_end) || !(scale_end > 0.0F)) {
        return fail("sweep scale_end 必须为正的有限数");
    }
    if (!std::isfinite(twist_deg)) return fail("sweep twist_deg 必须为有限数");
    if (path.size() < 2) return fail("sweep 路径至少需要 2 个点");
    if (closed && path.size() < 3) {
        return fail("sweep 闭合路径至少需要 3 个点（两点闭合会沿原路来回重叠，无法形成闭合环）");
    }
    for (const Vec3& p : path) {
        if (!finite_vec3(p)) return fail("sweep 路径包含非有限坐标");
    }

    const size_t pcount = path.size();
    std::vector<double> seg_len(pcount - 1, 0.0);
    std::vector<double> cum(pcount, 0.0);
    for (size_t i = 0; i + 1 < pcount; ++i) {
        const Vec3d d = to3d(path[i + 1]) - to3d(path[i]);
        const double len = lenv(d);
        if (!std::isfinite(len) || !(len > kMinPathSegment)) {
            return fail("sweep 路径第 " + std::to_string(i + 1) + " 段长度为 0（相邻点重合或过近）");
        }
        seg_len[i] = len;
        cum[i + 1] = cum[i] + len;
    }
    const double open_len = cum[pcount - 1];
    if (!std::isfinite(open_len) || !(open_len > 0.0)) return fail("sweep 路径长度无效");

    double closing_len = 0.0;
    if (closed) {
        const Vec3d d = to3d(path[0]) - to3d(path[pcount - 1]);
        closing_len = lenv(d);
        if (!std::isfinite(closing_len) || !(closing_len > kMinPathSegment)) {
            return fail("sweep 闭合路径要求首尾不重合（首尾距离过近）");
        }
    }
    const double loop_len = closed ? open_len + closing_len : open_len;
    if (!std::isfinite(loop_len)) return fail("sweep 路径长度溢出");

    std::vector<Vec2> loop;
    std::string why;
    if (!prepare_loop(profile, loop, why)) return fail("sweep 截面轮廓无效：" + why);
    std::vector<Vec2> cap_points;
    std::vector<std::array<uint32_t, 3>> cap_tris;
    std::string terr;
    if (!triangulate_polygon(loop, {}, cap_points, cap_tris, &terr)) {
        return fail("sweep 截面轮廓无效：" + terr);
    }
    const size_t ring_n = loop.size();

    std::vector<double> u_frac;
    if (!compute_u_fractions(loop, u_frac)) return fail("sweep 截面轮廓退化（周长为零）");

    /* 各路径点切线：端点用首/末段，中间点用相邻段单位方向之和（角平分线）。 */
    std::vector<Vec3d> seg_dir(pcount - 1);
    for (size_t i = 0; i + 1 < pcount; ++i) seg_dir[i] = normalizev(to3d(path[i + 1]) - to3d(path[i]));
    std::vector<Vec3d> tangents(pcount);
    tangents[0] = seg_dir[0];
    tangents[pcount - 1] = seg_dir[pcount - 2];
    for (size_t i = 1; i + 1 < pcount; ++i) {
        const Vec3d sum = seg_dir[i - 1] + seg_dir[i];
        const double sl = lenv(sum);
        if (!(sl > 1e-6)) {
            return fail("sweep 路径第 " + std::to_string(i + 1) + " 个点处相邻段方向相反（180° 折返）");
        }
        tangents[i] = sum / sl;
    }

    /* 初始标架：按头文件公式；近 ±Y 时把 +X 投影到 T 的法平面以保持正交（T=±Y 时即 +X）。 */
    struct Frame {
        Vec3d T;
        Vec3d U;
        Vec3d V;
    };
    Vec3d U0;
    if (std::fabs(tangents[0].y) < 0.99) {
        U0 = normalizev(crossv(Vec3d{ 0.0, 1.0, 0.0 }, tangents[0]));
    } else {
        U0 = Vec3d{ 1.0, 0.0, 0.0 } - tangents[0] * tangents[0].x;
        if (!(lenv(U0) > 1e-9)) U0 = Vec3d{ 0.0, 0.0, 1.0 } - tangents[0] * tangents[0].z;
        U0 = normalizev(U0);
    }
    Vec3d V0 = normalizev(crossv(tangents[0], U0));
    if (!(lenv(U0) > 0.5) || !(lenv(V0) > 0.5)) return fail("sweep 起始标架退化");

    std::vector<Frame> frames(pcount);
    frames[0] = Frame{ tangents[0], U0, V0 };
    for (size_t i = 1; i < pcount; ++i) {
        const Vec3d Tnew = tangents[i];
        const Frame& prev = frames[i - 1];
        double c = dotv(prev.T, Tnew);
        if (c > 1.0) c = 1.0;
        if (c < -1.0) c = -1.0;
        Vec3d axis = crossv(prev.T, Tnew);
        const double s = lenv(axis);
        Vec3d U = prev.U;
        if (s > 1e-12) {
            axis = axis / s;
            const double angle = std::atan2(s, c);
            U = rotate_about(prev.U, axis, angle);
        }
        /* 正交化 U，并用 V=T×U 重建右手标架；s≈0 时（同向或反向）保留前一帧的 U。 */
        U = U - Tnew * dotv(U, Tnew);
        double ul = lenv(U);
        if (!(ul > 1e-9)) {
            Vec3d alt = std::fabs(Tnew.x) < 0.9 ? Vec3d{ 1.0, 0.0, 0.0 } : Vec3d{ 0.0, 0.0, 1.0 };
            U = alt - Tnew * dotv(alt, Tnew);
            ul = lenv(U);
            if (!(ul > 1e-9)) return fail("sweep 平行输运标架退化");
        }
        U = U / ul;
        Vec3d V = crossv(Tnew, U);
        if (!(lenv(V) > 0.5)) return fail("sweep 平行输运标架退化");
        frames[i] = Frame{ Tnew, U, V };
    }

    /* 每个路径点一个截面环；closed=true 时末尾补一个复制 0 号环的接缝环。
     * 弧长参数 t 按开放折线累计长度计算（与“开放折线后再连接”的标架约定一致）。 */
    const size_t rows = closed ? pcount + 1 : pcount;
    struct Ring {
        Vec3d origin;
        Vec3d U;
        Vec3d V;
        double scale = 1.0;
        double v = 0.0;
    };
    std::vector<Ring> rings(rows);
    for (size_t r = 0; r < rows; ++r) {
        size_t pi = r;
        double t = 0.0;
        double vv = 0.0;
        if (closed && r == pcount) {
            pi = 0;
            t = 0.0;
            vv = loop_len;
        } else {
            pi = r;
            t = cum[r] / open_len;
            vv = cum[r];
        }
        Frame f = frames[pi];
        const double ang = static_cast<double>(twist_deg) * t * kPi / 180.0;
        if (ang != 0.0) {
            const double cs = std::cos(ang);
            const double sn = std::sin(ang);
            const Vec3d Ut = f.U * cs + f.V * sn;
            const Vec3d Vt = f.V * cs - f.U * sn;
            f.U = Ut;
            f.V = Vt;
        }
        const double sc = 1.0 + (static_cast<double>(scale_end) - 1.0) * t;
        rings[r] = Ring{ to3d(path[pi]), f.U, f.V, sc, vv };
    }
    auto ring_point = [&](size_t r, const Vec2& p) -> Vec3d {
        const Ring& rg = rings[r];
        return rg.origin + rg.U * (static_cast<double>(p.x) * rg.scale) +
               rg.V * (static_cast<double>(p.y) * rg.scale);
    };

    MeshBuilder builder;
    builder.reserve(rows * (ring_n + 1) + 2 * (ring_n + 8),
                    (rows - 1) * ring_n * 2 + 2 * (ring_n * 2 + 8));

    std::vector<uint32_t> row_base(rows);
    for (size_t r = 0; r < rows; ++r) {
        row_base[r] = static_cast<uint32_t>(builder.mesh.vertices.size());
        for (size_t k = 0; k <= ring_n; ++k) {
            const size_t li = k == ring_n ? 0 : k;
            const Vec2& p = loop[li];
            const double u = k == ring_n ? 1.0 : u_frac[k];
            const Vec3d pos = ring_point(r, p);
            builder.add(pos.x, pos.y, pos.z, u, rings[r].v);
        }
    }
    for (size_t r = 0; r + 1 < rows; ++r) {
        for (size_t k = 0; k < ring_n; ++k) {
            const uint32_t a = row_base[r] + static_cast<uint32_t>(k);
            const uint32_t b = a + 1;
            const uint32_t c = row_base[r + 1] + static_cast<uint32_t>(k + 1);
            const uint32_t d = row_base[r + 1] + static_cast<uint32_t>(k);
            /* 轮廓 (u,v) 为 CCW、标架 U×V=T：quad(a,b,c,d) 朝外。 */
            builder.tri(a, b, c);
            builder.tri(a, c, d);
        }
    }

    if (!closed) {
        /* 非闭合路径：起始盖朝 -T0（反转），末端盖朝 +T_last（保持）。封盖 UV=局部 (u,v)。 */
        std::string cap_err;
        auto add_start = [&](const Vec2& p) -> uint32_t {
            const Vec3d pos = ring_point(0, p);
            return builder.add(pos.x, pos.y, pos.z, static_cast<double>(p.x), static_cast<double>(p.y));
        };
        if (!emit_cap(builder, loop, cap_points, cap_tris, true, add_start, cap_err)) {
            return fail("sweep 起始封盖生成失败：" + cap_err);
        }
        auto add_end = [&](const Vec2& p) -> uint32_t {
            const Vec3d pos = ring_point(rows - 1, p);
            return builder.add(pos.x, pos.y, pos.z, static_cast<double>(p.x), static_cast<double>(p.y));
        };
        if (!emit_cap(builder, loop, cap_points, cap_tris, false, add_end, cap_err)) {
            return fail("sweep 末端封盖生成失败：" + cap_err);
        }
    }

    if (!builder.finite) return fail("sweep 生成坐标超出浮点范围");
    MeshData mesh = std::move(builder.mesh);
    if (!finish_solid(mesh, "sweep", err)) {
        out = MeshData{};
        return false;
    }
    out = std::move(mesh);
    err.clear();
    return true;
}

}  // namespace maque::rt::mdl
