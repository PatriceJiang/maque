/* MQM 几何算子：镜像 / 对齐 / 挤出 / 旋转 / 齿轮（纯 CPU、无 Engine 依赖）。
 *
 * 约定（与 model_geometry.h 一致）：
 *   - 输入输出均为 MeshData（pos + uv，Y-up、右手系、DSL 单位）；本文件不做单位换算，
 *     法线由后续 mesh_finalize 按最终绕序统一计算。
 *   - 生成的闭合实体在收尾时用有符号体积 V = Σ p0·(p1×p2)/6 复核朝向：V<0 时整体翻转绕序，
 *     V<=0 或非有限则返回 false（不把退化/开口结果当成功交给调用方）。
 *   - 挤出平面映射（(a,b) 为 2D 轮廓坐标，d 为沿平面法线的挤出坐标）：
 *       XY: (a,b,d) -> (x=a, y=b, z=d)，d 沿 +Z；2D 轮廓到 3D 保向；
 *       XZ: (a,b,d) -> (x=a, y=d, z=b)，d 沿 +Y；2D 轮廓到 3D 反向（两端盖绕序互换）；
 *       YZ: (a,b,d) -> (x=d, y=a, z=b)，d 沿 +X；2D 轮廓到 3D 保向。
 *     端盖 UV = 2D 轮廓坐标；侧壁 u = 沿环累计周长（接缝复制一列，u=0..perimeter），
 *     v = 挤出深度坐标 d（d0..d1；与图元侧面 v=y 的约定一致，可为负）。
 *   - 旋转体：θ 从 +Z 起转向 +X（x=r·sinθ、z=r·cosθ），与 model_mesh.cpp 图元一致；
 *     接缝列（θ=0 与 θ=2π）复制顶点，u=θ·r_max；v=沿轮廓的累计弧长（轮廓接缝同样复制一列）。
 *   - 齿轮：轮廓在 XZ 平面按 (x,z) 逆时针构造，齿 0 中心在 +X；孔洞为圆；直接复用 mesh_extrude2d。
 *   - 全部逻辑确定性、无全局可变状态；所有失败路径写中文 err 并返回 false。
 */
#include "model_geometry.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace maque::rt::mdl {
namespace {

constexpr double kPi = 3.14159265358979323846;
/* 与 model_poly.cpp 一致的相对重合阈值：clean_loop 用 1e-7 * scale（scale 最小 1）。 */
constexpr double kSameEps = 1e-7;
/* 齿轮单侧齿廓的渐开线采样点数（含齿根/齿顶两个端点，落在 6..8 的建议区间内）。 */
constexpr int kGearFlankSamples = 7;
/* 齿根圆弧/齿顶圆弧的分段与孔洞圆的分段。 */
constexpr int kGearMaxRootSegs = 8;
constexpr int kGearTipSegs = 2;
constexpr int kGearBoreSegs = 32;
/* 防御性上限：避免脚本用离谱齿数把轮廓三角化拖到不可用（z=256 已远超常规游戏齿轮）。 */
constexpr int kGearMaxTeeth = 256;

inline bool finite_float(double v) {
    return std::isfinite(v) && std::fabs(v) <= static_cast<double>(std::numeric_limits<float>::max());
}

inline bool finite_vertex(const MeshData::Vertex& v) {
    return finite_float(v.x) && finite_float(v.y) && finite_float(v.z) && finite_float(v.u) && finite_float(v.v);
}

/* 输入网格校验：非空、三角形索引成组且合法、坐标/UV 有限。 */
bool validate_mesh(const MeshData& mesh, const char* who, std::string& err) {
    if (mesh.vertices.empty()) {
        err = std::string(who) + "：输入网格为空";
        return false;
    }
    if (mesh.indices.empty() || mesh.indices.size() % 3 != 0) {
        err = std::string(who) + "：输入网格没有有效三角形（索引为空或数量不是 3 的倍数）";
        return false;
    }
    const size_t vertex_count = mesh.vertices.size();
    for (uint32_t idx : mesh.indices) {
        if (static_cast<size_t>(idx) >= vertex_count) {
            err = std::string(who) + "：输入网格包含越界索引（" + std::to_string(idx) + " >= " +
                  std::to_string(vertex_count) + "）";
            return false;
        }
    }
    for (const MeshData::Vertex& v : mesh.vertices) {
        if (!finite_vertex(v)) {
            err = std::string(who) + "：输入网格包含非有限坐标或 UV";
            return false;
        }
    }
    return true;
}

double signed_volume_of(const MeshData& mesh) {
    double sum = 0.0;
    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        const MeshData::Vertex& a = mesh.vertices[mesh.indices[i]];
        const MeshData::Vertex& b = mesh.vertices[mesh.indices[i + 1]];
        const MeshData::Vertex& c = mesh.vertices[mesh.indices[i + 2]];
        const double ax = a.x, ay = a.y, az = a.z;
        const double bx = b.x, by = b.y, bz = b.z;
        const double cx = c.x, cy = c.y, cz = c.z;
        sum += ax * (by * cz - bz * cy) + ay * (bz * cx - bx * cz) + az * (bx * cy - by * cx);
    }
    return sum / 6.0;
}

void flip_winding(MeshData& mesh) {
    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        std::swap(mesh.indices[i + 1], mesh.indices[i + 2]);
    }
}

/* 去掉未被任何三角形引用的顶点并重映射索引。旋转体轴线上的顶点在退化面被跳过后会变成
 * 孤立点（每个环一份）；这里统一清掉，避免把无用顶点交给 mesh_finalize/顶点缓冲。 */
void compact_vertices(MeshData& mesh) {
    const size_t vertex_count = mesh.vertices.size();
    std::vector<uint32_t> remap(vertex_count, 0xFFFFFFFFU);
    uint32_t next = 0;
    std::vector<uint32_t> new_indices;
    new_indices.reserve(mesh.indices.size());
    for (uint32_t idx : mesh.indices) {
        if (static_cast<size_t>(idx) >= vertex_count) continue;
        if (remap[idx] == 0xFFFFFFFFU) remap[idx] = next++;
        new_indices.push_back(remap[idx]);
    }
    if (next == vertex_count) return; /* 所有顶点都被引用：保持原索引，不做任何重排。 */
    std::vector<MeshData::Vertex> new_vertices(next);
    for (size_t i = 0; i < vertex_count; ++i) {
        if (remap[i] != 0xFFFFFFFFU) new_vertices[remap[i]] = mesh.vertices[i];
    }
    mesh.vertices = std::move(new_vertices);
    mesh.indices = std::move(new_indices);
}

/* 闭合实体收尾：按有符号体积统一为 CCW 朝外；体积非正/非有限视为退化。 */
bool finalize_solid(MeshData& mesh, const char* who, std::string& err) {
    if (mesh.vertices.empty() || mesh.indices.empty()) {
        err = std::string(who) + "：生成结果为空";
        return false;
    }
    compact_vertices(mesh);
    if (mesh.vertices.empty() || mesh.indices.empty()) {
        err = std::string(who) + "：生成结果为空";
        return false;
    }
    double volume = signed_volume_of(mesh);
    if (!std::isfinite(volume)) {
        err = std::string(who) + "：生成结果体积非有限";
        return false;
    }
    if (volume < 0.0) {
        flip_winding(mesh);
        volume = -volume;
    }
    if (!(volume > 0.0)) {
        err = std::string(who) + "：生成结果体积为 0（轮廓退化或自交）";
        return false;
    }
    return true;
}

/* 轻量网格构建器：只写 pos+uv 与索引；生成阶段不丢非零面积三角形（避免在端盖/侧壁之间
 * 撕开裂缝），仅跳过顶点精确重合导致的零面积面（旋转体轴线上的退化四边形）。
 * 精确零面积判定用 double 计算 cross，只有三个分量都严格为 0 才跳过。 */
struct MeshBuilder {
    MeshData mesh;
    bool finite = true;

    uint32_t add(double x, double y, double z, double u, double v) {
        auto to_float = [this](double value) -> float {
            if (!finite_float(value)) {
                finite = false;
                return 0.0F;
            }
            return static_cast<float>(value);
        };
        MeshData::Vertex vert;
        vert.x = to_float(x);
        vert.y = to_float(y);
        vert.z = to_float(z);
        vert.u = to_float(u);
        vert.v = to_float(v);
        mesh.vertices.push_back(vert);
        return static_cast<uint32_t>(mesh.vertices.size() - 1);
    }

    void tri(uint32_t a, uint32_t b, uint32_t c) {
        const size_t count = mesh.vertices.size();
        if (a >= count || b >= count || c >= count || a == b || b == c || a == c) return;
        const MeshData::Vertex& va = mesh.vertices[a];
        const MeshData::Vertex& vb = mesh.vertices[b];
        const MeshData::Vertex& vc = mesh.vertices[c];
        const double ux = static_cast<double>(vb.x) - va.x;
        const double uy = static_cast<double>(vb.y) - va.y;
        const double uz = static_cast<double>(vb.z) - va.z;
        const double wx = static_cast<double>(vc.x) - va.x;
        const double wy = static_cast<double>(vc.y) - va.y;
        const double wz = static_cast<double>(vc.z) - va.z;
        const double cx = uy * wz - uz * wy;
        const double cy = uz * wx - ux * wz;
        const double cz = ux * wy - uy * wx;
        if (cx == 0.0 && cy == 0.0 && cz == 0.0) return;
        mesh.indices.push_back(a);
        mesh.indices.push_back(b);
        mesh.indices.push_back(c);
    }

    void quad(uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
        tri(a, b, c);
        tri(a, c, d);
    }
};

/* ============================================================================
 * 镜像 / 对齐 / 叠放
 * ==========================================================================*/

bool align_impl(const MeshData& in, int axis, int mode, float value, const char* who, MeshData& out,
                std::string& err) {
    err.clear();
    /* 注意：out 允许与 in 是同一对象（原地对齐），所以校验/读取 in 期间不能先清空 out。 */
    auto fail = [&](std::string message) {
        err = std::move(message);
        out = MeshData{};
        return false;
    };
    if (axis < 0 || axis > 2) {
        return fail(std::string(who) + "：轴参数无效（应为 0=X、1=Y、2=Z，实际 " + std::to_string(axis) + "）");
    }
    if (mode < 0 || mode > 2) {
        return fail(std::string(who) + "：对齐模式无效（应为 0=min、1=center、2=max，实际 " + std::to_string(mode) + "）");
    }
    if (!std::isfinite(value)) {
        return fail(std::string(who) + "：对齐目标值不是有限数值");
    }
    if (!validate_mesh(in, who, err)) {
        out = MeshData{};
        return false;
    }

    auto coord_of = [axis](const MeshData::Vertex& v) -> float {
        return axis == 0 ? v.x : (axis == 1 ? v.y : v.z);
    };
    float lo = coord_of(in.vertices[0]);
    float hi = lo;
    for (const MeshData::Vertex& v : in.vertices) {
        const float c = coord_of(v);
        if (c < lo) lo = c;
        if (c > hi) hi = c;
    }
    const double anchor = mode == 0 ? static_cast<double>(lo)
                                    : (mode == 1 ? 0.5 * (static_cast<double>(lo) + static_cast<double>(hi))
                                                 : static_cast<double>(hi));
    const double delta = static_cast<double>(value) - anchor;

    MeshData result = in;
    for (MeshData::Vertex& v : result.vertices) {
        float& c = axis == 0 ? v.x : (axis == 1 ? v.y : v.z);
        const double moved = static_cast<double>(c) + delta;
        if (!finite_float(moved)) {
            return fail(std::string(who) + "：平移后坐标超出浮点范围");
        }
        c = static_cast<float>(moved);
    }
    out = std::move(result);
    return true;
}

}  // namespace

bool mesh_mirror(const MeshData& in, int axis, MeshData& out, std::string& err) {
    err.clear();
    /* out 允许与 in 同对象：成功前不写 out。 */
    if (axis < 0 || axis > 2) {
        err = "镜像：轴参数无效（应为 0=X、1=Y、2=Z，实际 " + std::to_string(axis) + "）";
        out = MeshData{};
        return false;
    }
    if (!validate_mesh(in, "镜像", err)) {
        out = MeshData{};
        return false;
    }

    MeshData result = in;
    for (MeshData::Vertex& v : result.vertices) {
        if (axis == 0) {
            v.x = -v.x;
        } else if (axis == 1) {
            v.y = -v.y;
        } else {
            v.z = -v.z;
        }
    }
    /* 反射改变手性：反转每个三角形的 b/c，保持 CCW 朝外（UV 原样保留）。 */
    flip_winding(result);
    out = std::move(result);
    return true;
}

bool mesh_align(const MeshData& in, int axis, int mode, float value, MeshData& out, std::string& err) {
    return align_impl(in, axis, mode, value, "对齐", out, err);
}

bool mesh_align_min_y(const MeshData& in, float value, MeshData& out, std::string& err) {
    return align_impl(in, 1, 0, value, "底面 Y 对齐", out, err);
}

bool mesh_on(const MeshData& in, const MeshData& base, float gap, MeshData& out, std::string& err) {
    err.clear();
    /* out 允许与 in/base 之一同对象：成功前不写 out。 */
    auto fail = [&](std::string message) {
        err = std::move(message);
        out = MeshData{};
        return false;
    };
    if (!std::isfinite(gap)) {
        return fail("叠放：间距 gap 不是有限数值");
    }
    if (!validate_mesh(in, "叠放：被放置网格", err)) {
        out = MeshData{};
        return false;
    }
    if (!validate_mesh(base, "叠放：基准网格", err)) {
        out = MeshData{};
        return false;
    }

    float in_min_y = in.vertices[0].y;
    for (const MeshData::Vertex& v : in.vertices) in_min_y = std::min(in_min_y, v.y);
    float base_max_y = base.vertices[0].y;
    for (const MeshData::Vertex& v : base.vertices) base_max_y = std::max(base_max_y, v.y);

    const double target_min_y = static_cast<double>(base_max_y) + static_cast<double>(gap);
    if (!finite_float(target_min_y)) {
        return fail("叠放：目标高度超出浮点范围");
    }
    const double delta = target_min_y - static_cast<double>(in_min_y);

    MeshData result = in;
    for (MeshData::Vertex& v : result.vertices) {
        const double moved = static_cast<double>(v.y) + delta;
        if (!finite_float(moved)) {
            return fail("叠放：平移后坐标超出浮点范围");
        }
        v.y = static_cast<float>(moved);
    }
    out = std::move(result);
    return true;
}

/* ============================================================================
 * 挤出
 * ==========================================================================*/

bool mesh_extrude2d(const std::vector<Vec2>& profile, const std::vector<std::vector<Vec2>>& holes_in, float d0,
                    float d1, Plane2D plane, MeshData& out, std::string& err) {
    err.clear();
    out = MeshData{};
    auto fail = [&](std::string message) {
        err = std::move(message);
        return false;
    };

    if (!std::isfinite(d0) || !std::isfinite(d1)) return fail("挤出：深度 d0/d1 必须是有限数值");
    if (d0 == d1) return fail("挤出：深度为 0（d0 与 d1 相同）");
    switch (plane) {
        case Plane2D::XY:
        case Plane2D::XZ:
        case Plane2D::YZ:
            break;
        default:
            return fail("挤出：未知的平面（应为 XY/XZ/YZ）");
    }
    if (profile.size() < 3) {
        return fail("挤出：外轮廓至少需要 3 个点（当前 " + std::to_string(profile.size()) + " 个）");
    }
    for (const Vec2& p : profile) {
        if (!finite_float(p.x) || !finite_float(p.y)) return fail("挤出：外轮廓包含非有限坐标");
    }
    for (size_t h = 0; h < holes_in.size(); ++h) {
        const std::vector<Vec2>& hole = holes_in[h];
        const std::string tag = "挤出：第 " + std::to_string(h + 1) + " 个孔洞";
        if (hole.size() < 3) return fail(tag + "至少需要 3 个点（当前 " + std::to_string(hole.size()) + " 个）");
        for (const Vec2& p : hole) {
            if (!finite_float(p.x) || !finite_float(p.y)) return fail(tag + "包含非有限坐标");
        }
    }

    /* 清理并规范化绕序：外环 CCW、洞 CW。端盖与侧壁共用同一批清理后的顶点坐标，
     * 保证侧壁与端盖在位置上严格重合（无裂缝）；端盖三角化交由 triangulate_polygon。 */
    std::vector<Vec2> outer = clean_loop(profile);
    if (outer.size() < 3) return fail("挤出：外轮廓退化（有效顶点少于 3 个）");
    double scale = 1.0;
    for (const Vec2& p : outer) {
        scale = std::max(scale, std::max(std::fabs(static_cast<double>(p.x)), std::fabs(static_cast<double>(p.y))));
    }
    std::vector<std::vector<Vec2>> holes;
    holes.reserve(holes_in.size());
    for (size_t h = 0; h < holes_in.size(); ++h) {
        std::vector<Vec2> cleaned = clean_loop(holes_in[h]);
        const std::string tag = "挤出：第 " + std::to_string(h + 1) + " 个孔洞";
        if (cleaned.size() < 3) return fail(tag + "退化（有效顶点少于 3 个）");
        for (const Vec2& p : cleaned) {
            scale = std::max(scale,
                             std::max(std::fabs(static_cast<double>(p.x)), std::fabs(static_cast<double>(p.y))));
        }
        holes.push_back(std::move(cleaned));
    }
    /* 与 triangulate_polygon 的退化阈值保持一致：面积必须 > 1e-12 * scale²。 */
    const double area_eps = 1e-12 * scale * scale;
    if (!(std::fabs(polygon_area_signed(outer)) > area_eps)) {
        return fail("挤出：外轮廓面积退化（顶点可能共线）");
    }
    for (size_t h = 0; h < holes.size(); ++h) {
        if (!(std::fabs(polygon_area_signed(holes[h])) > area_eps)) {
            return fail("挤出：第 " + std::to_string(h + 1) + " 个孔洞面积退化（顶点可能共线）");
        }
    }
    if (polygon_area_signed(outer) < 0.0) std::reverse(outer.begin(), outer.end());
    for (std::vector<Vec2>& hole : holes) {
        if (polygon_area_signed(hole) > 0.0) std::reverse(hole.begin(), hole.end());
    }

    /* 端盖：孔洞在外轮廓内 / 桥接可见性 / 自交等错误原样传播（中文 err 来自 model_poly.cpp）。 */
    std::vector<Vec2> cap_points;
    std::vector<std::array<uint32_t, 3>> cap_tris;
    std::string poly_err;
    if (!triangulate_polygon(outer, holes, cap_points, cap_tris, &poly_err)) {
        return fail("挤出：端盖三角化失败（" + (poly_err.empty() ? std::string("轮廓无效") : poly_err) + "）");
    }
    if (cap_tris.empty() || cap_points.size() < 3) return fail("挤出：端盖三角化没有得到有效三角形");

    const double lo = std::min(static_cast<double>(d0), static_cast<double>(d1));
    const double hi = std::max(static_cast<double>(d0), static_cast<double>(d1));
    /* 右手系平面（XY/YZ）：2D CCW 映射后法线即 +挤出轴；XZ 平面映射 (x,z)->(x,d,z) 反向，
     * 两端盖与侧壁四边形都需要翻转绕序才能朝外。 */
    const bool left_handed = plane == Plane2D::XZ;

    MeshBuilder builder;
    auto add_extruded = [&](double a, double b, double depth, double u, double v) -> uint32_t {
        double x = 0.0;
        double y = 0.0;
        double z = 0.0;
        switch (plane) {
            case Plane2D::XY:
                x = a;
                y = b;
                z = depth;
                break;
            case Plane2D::XZ:
                x = a;
                y = depth;
                z = b;
                break;
            case Plane2D::YZ:
                x = depth;
                y = a;
                z = b;
                break;
        }
        return builder.add(x, y, z, u, v);
    };

    size_t side_vertex_budget = 0;
    size_t side_tri_budget = 0;
    side_vertex_budget += 2 * (outer.size() + 1);
    side_tri_budget += 4 * outer.size();
    for (const std::vector<Vec2>& hole : holes) {
        side_vertex_budget += 2 * (hole.size() + 1);
        side_tri_budget += 4 * hole.size();
    }
    builder.mesh.vertices.reserve(2 * cap_points.size() + side_vertex_budget);
    builder.mesh.indices.reserve(3 * (2 * cap_tris.size() + side_tri_budget));

    /* 端盖顶点：顶盖（坐标较大端 hi）与底盖（lo），UV = 2D 轮廓坐标。桥接重复点按原样保留。 */
    const uint32_t top_base = static_cast<uint32_t>(builder.mesh.vertices.size());
    for (const Vec2& p : cap_points) add_extruded(p.x, p.y, hi, p.x, p.y);
    const uint32_t bottom_base = static_cast<uint32_t>(builder.mesh.vertices.size());
    for (const Vec2& p : cap_points) add_extruded(p.x, p.y, lo, p.x, p.y);

    for (const std::array<uint32_t, 3>& tri : cap_tris) {
        const uint32_t ta = top_base + tri[0];
        const uint32_t tb = top_base + tri[1];
        const uint32_t tc = top_base + tri[2];
        const uint32_t ba = bottom_base + tri[0];
        const uint32_t bb = bottom_base + tri[1];
        const uint32_t bc = bottom_base + tri[2];
        if (left_handed) {
            builder.tri(ta, tc, tb); /* hi 端（+Y）朝外 */
            builder.tri(ba, bb, bc); /* lo 端（-Y）朝外 */
        } else {
            builder.tri(ta, tb, tc); /* hi 端（+Z 或 +X）朝外 */
            builder.tri(ba, bc, bb); /* lo 端朝外 */
        }
    }

    /* 侧壁：外环（CCW）与每个洞（CW）分别绕一圈；接缝多复制一列，使 u 从 0 连续增到周长。
     * 对右手系平面，沿环方向的行进四边形 (bottom_i, bottom_{i+1}, top_{i+1}, top_i) 法线指向
     * 环的右侧：外环 CCW -> 朝外，洞环 CW -> 朝洞内（即背离实体）；XZ 平面整体翻转。 */
    auto add_wall = [&](const std::vector<Vec2>& loop) {
        const size_t n = loop.size();
        std::vector<double> arc(n + 1, 0.0);
        for (size_t i = 0; i < n; ++i) {
            const Vec2& p = loop[i];
            const Vec2& q = loop[(i + 1) % n];
            arc[i + 1] = arc[i] + std::hypot(static_cast<double>(q.x) - p.x, static_cast<double>(q.y) - p.y);
        }
        std::vector<uint32_t> bottom(n + 1);
        std::vector<uint32_t> top(n + 1);
        for (size_t i = 0; i <= n; ++i) {
            const Vec2& p = loop[i % n];
            bottom[i] = add_extruded(p.x, p.y, lo, arc[i], lo);
            top[i] = add_extruded(p.x, p.y, hi, arc[i], hi);
        }
        for (size_t i = 0; i < n; ++i) {
            if (left_handed) {
                builder.quad(bottom[i], top[i], top[i + 1], bottom[i + 1]);
            } else {
                builder.quad(bottom[i], bottom[i + 1], top[i + 1], top[i]);
            }
        }
    };
    add_wall(outer);
    for (const std::vector<Vec2>& hole : holes) add_wall(hole);

    if (!builder.finite) return fail("挤出：生成结果包含非有限数值");
    MeshData result = std::move(builder.mesh);
    if (!finalize_solid(result, "挤出", err)) return false;
    out = std::move(result);
    return true;
}

/* ============================================================================
 * 旋转体
 * ==========================================================================*/

bool mesh_revolve(const std::vector<Vec2>& profile, int segs, MeshData& out, std::string& err) {
    err.clear();
    out = MeshData{};
    auto fail = [&](std::string message) {
        err = std::move(message);
        return false;
    };

    if (segs < 3 || segs > 128) {
        return fail("旋转体：段数 segs 必须在 3..128 之间（当前 " + std::to_string(segs) + "）");
    }
    if (profile.empty()) return fail("旋转体：轮廓为空");

    double scale = 1.0;
    for (size_t i = 0; i < profile.size(); ++i) {
        const Vec2& p = profile[i];
        if (!finite_float(p.x) || !finite_float(p.y)) {
            return fail("旋转体：轮廓包含非有限坐标（第 " + std::to_string(i + 1) + " 个点）");
        }
        scale = std::max(scale, std::max(std::fabs(static_cast<double>(p.x)), std::fabs(static_cast<double>(p.y))));
    }
    const double eps = kSameEps * scale;
    for (size_t i = 0; i < profile.size(); ++i) {
        /* 允许 -0.0 与极小负噪声（贴合轴线的浮点残差），明显为负则报错。 */
        if (static_cast<double>(profile[i].x) < -eps) {
            return fail("旋转体：轮廓半径 r 必须 >= 0（第 " + std::to_string(i + 1) +
                        " 个点 r=" + std::to_string(profile[i].x) + "）");
        }
    }

    /* 去掉连续重复点；首尾重合（在 eps 内）判定为闭轮廓并去掉重复尾点。 */
    std::vector<Vec2> loop;
    loop.reserve(profile.size());
    for (const Vec2& p : profile) {
        const Vec2 q{ p.x < 0.0F ? 0.0F : p.x, p.y };
        if (loop.empty() || std::fabs(static_cast<double>(loop.back().x) - q.x) > eps ||
            std::fabs(static_cast<double>(loop.back().y) - q.y) > eps) {
            loop.push_back(q);
        }
    }
    bool closed = false;
    if (loop.size() >= 2 && std::fabs(static_cast<double>(loop.front().x) - loop.back().x) <= eps &&
        std::fabs(static_cast<double>(loop.front().y) - loop.back().y) <= eps) {
        closed = true;
        loop.pop_back();
    }
    if (closed) {
        if (loop.size() < 3) {
            return fail("旋转体：闭合轮廓至少需要 3 个不重复点（当前 " + std::to_string(loop.size()) + " 个）");
        }
    } else {
        if (loop.size() < 2) {
            return fail("旋转体：轮廓至少需要 2 个不同点（当前 " + std::to_string(loop.size()) + " 个）");
        }
    }
    double max_r = 0.0;
    for (const Vec2& p : loop) max_r = std::max(max_r, static_cast<double>(p.x));
    if (!(max_r > 0.0)) return fail("旋转体：轮廓至少需要一个半径 r > 0 的点");

    /* 开轮廓：两端不在轴上时补 (0, y) 轴点，把轮廓闭合；补出的轴段旋转后是零面积面，
     * 由 MeshBuilder::tri 的精确零面积判定跳过。闭轮廓不补轴点、不额外封轴。 */
    if (!closed) {
        if (static_cast<double>(loop.front().x) > 0.0) {
            loop.insert(loop.begin(), Vec2{ 0.0F, loop.front().y });
        }
        if (static_cast<double>(loop.back().x) > 0.0) {
            loop.push_back(Vec2{ 0.0F, loop.back().y });
        }
    }

    /* 规范化轮廓绕序为 (r,y) 平面逆时针（正面积），此时外法线 = (dy, -dr) 对应向外。 */
    double area_sum = 0.0;
    const size_t n = loop.size();
    for (size_t i = 0; i < n; ++i) {
        const Vec2& a = loop[i];
        const Vec2& b = loop[(i + 1) % n];
        area_sum += static_cast<double>(a.x) * b.y - static_cast<double>(a.y) * b.x;
    }
    const double area = 0.5 * area_sum;
    if (!(std::fabs(area) > 1e-12 * scale * scale)) {
        return fail("旋转体：轮廓退化（面积为 0，无法生成闭合实体）");
    }
    if (area < 0.0) std::reverse(loop.begin(), loop.end());

    /* 轮廓累计弧长（v 坐标）：列 j=0..n，第 n 列回到 loop[0] 并取总弧长，使 UV 在轮廓接缝处连续。 */
    std::vector<double> arc(n + 1, 0.0);
    for (size_t j = 0; j < n; ++j) {
        const Vec2& a = loop[j];
        const Vec2& b = loop[(j + 1) % n];
        arc[j + 1] = arc[j] + std::hypot(static_cast<double>(b.x) - a.x, static_cast<double>(b.y) - a.y);
    }

    MeshBuilder builder;
    builder.mesh.vertices.reserve(static_cast<size_t>(segs + 1) * (n + 1));
    builder.mesh.indices.reserve(static_cast<size_t>(segs) * n * 6);
    for (int i = 0; i <= segs; ++i) {
        double sin_a = 0.0;
        double cos_a = 1.0;
        double angle = 0.0;
        if (i >= segs) {
            /* 接缝列强制精确的 2π（sin=0、cos=1），与 θ=0 列位置严格重合。 */
            angle = 2.0 * kPi;
            sin_a = 0.0;
            cos_a = 1.0;
        } else if (i > 0) {
            angle = 2.0 * kPi * static_cast<double>(i) / static_cast<double>(segs);
            sin_a = std::sin(angle);
            cos_a = std::cos(angle);
        }
        const double u = angle * max_r;
        for (size_t j = 0; j <= n; ++j) {
            const Vec2& p = loop[j % n];
            const double r = p.x;
            builder.add(r * sin_a, p.y, r * cos_a, u, arc[j]);
        }
    }

    auto vertex_id = [n](int ring, size_t col) -> uint32_t {
        return static_cast<uint32_t>(static_cast<size_t>(ring) * (n + 1) + col);
    };
    /* 轮廓环 CCW、θ 递增时：(i,j)->(i+1,j)->(i+1,j+1) 的法线为 r·Δθ·(dy·e_r - dr·Y)，即向外。
     * r=0 的轴点使四边形退化成三角形，零面积部分自动跳过。 */
    for (int i = 0; i < segs; ++i) {
        for (size_t j = 0; j < n; ++j) {
            const uint32_t a = vertex_id(i, j);
            const uint32_t b = vertex_id(i + 1, j);
            const uint32_t c = vertex_id(i + 1, j + 1);
            const uint32_t d = vertex_id(i, j + 1);
            builder.tri(a, b, c);
            builder.tri(a, c, d);
        }
    }

    if (!builder.finite) return fail("旋转体：生成结果包含非有限数值");
    MeshData result = std::move(builder.mesh);
    if (!finalize_solid(result, "旋转体", err)) return false;
    out = std::move(result);
    return true;
}

/* ============================================================================
 * 渐开线直齿圆柱齿轮
 * ==========================================================================*/

bool mesh_gear(int teeth, float module, float height, float pressure_angle_deg, float bore, MeshData& out,
               std::string& err) {
    err.clear();
    out = MeshData{};
    auto fail = [&](std::string message) {
        err = std::move(message);
        return false;
    };

    if (teeth < 3) return fail("齿轮：齿数 teeth 必须 >= 3（当前 " + std::to_string(teeth) + "）");
    if (teeth > kGearMaxTeeth) {
        return fail("齿轮：齿数过多（当前 " + std::to_string(teeth) + "，最多 " + std::to_string(kGearMaxTeeth) + "）");
    }
    if (!finite_float(module) || !(module > 0.0F)) return fail("齿轮：模数 module 必须 > 0");
    if (!finite_float(height) || !(height > 0.0F)) return fail("齿轮：高度 height 必须 > 0");
    if (!finite_float(pressure_angle_deg) || pressure_angle_deg < 5.0F || pressure_angle_deg > 35.0F) {
        return fail("齿轮：压力角 pressure_angle 必须在 5..35 度之间（当前 " +
                    std::to_string(pressure_angle_deg) + "）");
    }
    if (!finite_float(bore) || bore < 0.0F) return fail("齿轮：孔径 bore 必须 >= 0");

    const double m = static_cast<double>(module);
    const double z = static_cast<double>(teeth);
    const double alpha = static_cast<double>(pressure_angle_deg) * kPi / 180.0;
    const double rp = 0.5 * m * z;         /* 分度圆半径 */
    const double rb = rp * std::cos(alpha); /* 基圆半径 */
    const double ra = rp + m;              /* 齿顶圆半径 */
    const double rf = rp - 1.25 * m;       /* 齿根圆半径 */
    if (!(rf > 0.0) || !(ra > rb)) return fail("齿轮：参数超出适用范围（齿根圆/基圆退化）");
    if (!finite_float(rp) || !finite_float(ra) || !finite_float(rf)) {
        return fail("齿轮：尺寸过大（超出浮点范围）");
    }
    if (static_cast<double>(bore) >= rf) {
        return fail("齿轮：孔径 bore 必须小于齿根圆半径（bore=" + std::to_string(bore) +
                    "，齿根圆半径=" + std::to_string(rf) + "）");
    }

    /* 标准渐开线齿廓：分度圆处半齿角 ψ=π/(2z)，压力角 α_p=alpha；
     * 半径 r 处的半齿角 θ(r) = ψ + inv(α_p) - inv(α_r)，α_r=acos(rb/r)，inv(α)=tanα-α。
     * r<=rb 时 α_r=0，θ 取基圆处的最大半齿角（齿根在基圆内时用径向段连接，与渐开线在基圆处相切）。 */
    const double inv_p = std::tan(alpha) - alpha;
    const double half_pitch = kPi / (2.0 * z);
    auto theta_at = [&](double r) -> double {
        double cos_a = rb / r;
        if (cos_a > 1.0) cos_a = 1.0;
        const double a = std::acos(cos_a);
        return half_pitch + inv_p - (std::tan(a) - a);
    };

    /* 齿顶：常规参数在 ra 处有齿顶圆弧；齿数少/压力角大时渐开线在到达 ra 前已交于一点（尖齿），
     * 二分求 θ(r)=0 的尖点半径并截断，避免左右齿廓交叉（此时外径小于 ra）。 */
    double r_tip = ra;
    bool has_tip_arc = theta_at(ra) > 0.0;
    if (!has_tip_arc) {
        double lo = rb;
        double hi = ra;
        for (int iter = 0; iter < 80; ++iter) {
            const double mid = 0.5 * (lo + hi);
            if (theta_at(mid) > 0.0) {
                lo = mid;
            } else {
                hi = mid;
            }
        }
        r_tip = 0.5 * (lo + hi);
        if (!(r_tip > rb)) return fail("齿轮：齿顶退化（无法确定渐开线尖点）");
    }

    const double tooth_step = 2.0 * kPi / z;
    /* 齿根圆弧半径：正常为 rf。高压力角 + 大齿数时相邻齿的渐开线会在齿根圆之前相交
     * （齿根处齿槽角 2π/z - 2θ(rf) <= 0），此时把有效齿根半径抬到两相邻渐开线的交点
     * θ(r)=π/z 处，齿根退化为尖角而不是让齿廓自交；孔径校验仍按名义齿根圆 rf 执行。 */
    double theta_rf = theta_at(rf);
    double root_gap = tooth_step - 2.0 * theta_rf;
    double root_radius = rf;
    if (root_gap <= 0.0) {
        double lo = std::max(rf, rb);
        double hi = ra;
        for (int iter = 0; iter < 80; ++iter) {
            const double mid = 0.5 * (lo + hi);
            if (theta_at(mid) > 0.5 * tooth_step) {
                lo = mid;
            } else {
                hi = mid;
            }
        }
        root_radius = 0.5 * (lo + hi);
        theta_rf = theta_at(root_radius);
        root_gap = std::max(0.0, tooth_step - 2.0 * theta_rf);
    }

    /* 单侧齿廓：齿根 -> 齿顶；sign=-1 为低角侧、+1 为高角侧。 */
    auto build_flank = [&](double center, double sign) -> std::vector<Vec2> {
        std::vector<Vec2> pts;
        pts.reserve(static_cast<size_t>(kGearFlankSamples) + 1);
        double alpha_start = 0.0;
        if (root_radius < rb) {
            /* 齿根圆在基圆内：先沿径向从 root_radius 走到基圆（θ=ψ+inv(α_p) 不变）。 */
            const double ang = center + sign * (half_pitch + inv_p);
            pts.push_back(Vec2{ static_cast<float>(root_radius * std::cos(ang)),
                                static_cast<float>(root_radius * std::sin(ang)) });
            alpha_start = 0.0;
        } else {
            alpha_start = std::acos(std::min(1.0, rb / root_radius));
        }
        const double alpha_tip = std::acos(std::min(1.0, rb / r_tip));
        for (int k = 0; k < kGearFlankSamples; ++k) {
            const double t = static_cast<double>(k) / static_cast<double>(kGearFlankSamples - 1);
            const double a = alpha_start + (alpha_tip - alpha_start) * t;
            const double r = rb / std::cos(a);
            double theta = half_pitch + inv_p - (std::tan(a) - a);
            if (theta < 0.0) theta = 0.0;
            if (!has_tip_arc && k == kGearFlankSamples - 1) theta = 0.0; /* 尖点精确落在齿中心线上 */
            const double ang = center + sign * theta;
            pts.push_back(Vec2{ static_cast<float>(r * std::cos(ang)), static_cast<float>(r * std::sin(ang)) });
        }
        return pts;
    };

    int root_segs = static_cast<int>(std::ceil(root_gap / 0.25));
    root_segs = std::max(2, std::min(kGearMaxRootSegs, root_segs));

    /* 组装 XZ 平面闭合外轮廓（逆时针）：齿 0 中心在 +X（角度 0），各齿中心间隔 2π/z。 */
    std::vector<Vec2> profile;
    profile.reserve(static_cast<size_t>(teeth) * (2 * kGearFlankSamples + kGearTipSegs + root_segs + 2));
    for (int k = 0; k < teeth; ++k) {
        const double center = tooth_step * static_cast<double>(k);
        const std::vector<Vec2> lower = build_flank(center, -1.0);
        const std::vector<Vec2> upper = build_flank(center, +1.0);
        profile.insert(profile.end(), lower.begin(), lower.end());
        if (has_tip_arc) {
            const double theta_tip = theta_at(r_tip);
            /* 齿顶圆弧内部点（含齿中心线处的点，保证齿 0 的 +X 极值点存在）。 */
            for (int j = 1; j < kGearTipSegs; ++j) {
                const double ang = center - theta_tip + 2.0 * theta_tip * static_cast<double>(j) /
                                                          static_cast<double>(kGearTipSegs);
                profile.push_back(
                    Vec2{ static_cast<float>(r_tip * std::cos(ang)), static_cast<float>(r_tip * std::sin(ang)) });
            }
            /* 高角侧：齿顶 -> 齿根（upper 已含齿顶点，不重复添加）。 */
            for (auto it = upper.rbegin(); it != upper.rend(); ++it) profile.push_back(*it);
        } else {
            /* 尖齿：lower 末点即尖点；upper 的尖点与之重合，跳过。 */
            for (auto it = upper.rbegin() + 1; it != upper.rend(); ++it) profile.push_back(*it);
        }
        /* 齿根圆弧内部点：从本齿高角侧齿根到下一齿低角侧齿根。 */
        for (int j = 1; j < root_segs; ++j) {
            const double ang = center + theta_rf + root_gap * static_cast<double>(j) / static_cast<double>(root_segs);
            profile.push_back(
                Vec2{ static_cast<float>(root_radius * std::cos(ang)), static_cast<float>(root_radius * std::sin(ang)) });
        }
    }

    /* 轴孔：bore>0 时作为圆孔洞（方向任意，挤出内部规范化）。 */
    std::vector<std::vector<Vec2>> holes;
    if (bore > 0.0F) {
        const double b = static_cast<double>(bore);
        std::vector<Vec2> hole;
        hole.reserve(kGearBoreSegs);
        for (int i = 0; i < kGearBoreSegs; ++i) {
            const double ang = 2.0 * kPi * static_cast<double>(i) / static_cast<double>(kGearBoreSegs);
            hole.push_back(Vec2{ static_cast<float>(b * std::cos(ang)), static_cast<float>(b * std::sin(ang)) });
        }
        holes.push_back(std::move(hole));
    }

    /* 沿 Y 挤出 -h/2..+h/2（XZ 平面，d0<d1），居中于原点。 */
    const float half_height = 0.5F * height;
    std::string extrude_err;
    MeshData result;
    if (!mesh_extrude2d(profile, holes, -half_height, half_height, Plane2D::XZ, result, extrude_err)) {
        return fail("齿轮生成失败：" + extrude_err);
    }
    out = std::move(result);
    return true;
}

}  // namespace maque::rt::mdl
