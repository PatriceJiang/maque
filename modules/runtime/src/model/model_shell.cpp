/* MQM 拓扑算子：shell（抽壳/空心壳）与 extrude(faces)（按面挤出）。
 *
 * 实现概要（纯 CPU、无 Engine 依赖、无全局可变状态）：
 *   1. 位置焊接（相对容差 1e-6·尺寸）→ 过滤退化三角形 → 校验输入为闭合、绕序一致的
 *      可定向多面体；体积为负时整体翻面（统一视为 CCW 朝外）。
 *   2. 按“共享边 + 共面”做区域生长，把三角形汤重建为多边形面：面积加权法线/平面/
 *      质心 + 有向边界环（外环 CCW、孔洞 CW）。带孔面（如带轴孔的端盖）在 shell 与
 *      extrude(faces) 中均按“外环 + 孔洞环”处理；孔洞环同样生成内壁/侧壁。
 *   3. shell：对每个焊接顶点收集相邻面的偏移平面（n·x = d - t）求内缩顶点：
 *      3 个平面解 3x3；>3 个用法方程最小二乘；2 个平面取最小范数解（等价于沿
 *      角平分线内缩）；退化/平行时回退到沿平均法线内缩。open_top=true 时最高一组
 *      朝上顶面被移除，这些面的平面约束保持原平面 d（不内缩），因此开口边界顶点
 *      落在原顶面内，封边（rim）是原顶面平面内的平环，内腔延伸到原顶面——与 Sculta
 *      shell(open_top=true) 的几何一致。被移除顶面集合的并集边界（外环 + 孔洞环）
 *      逐边生成封边四边形；外表面保持原绕序，内表面使用内缩顶点并反向绕序。
 *      封闭壳（open_top=false）= 外表面 + 反向内表面，得到两个闭合曲面（外壳 + 腔体）。
 *   4. extrude(faces)：选择器 top/bottom/front/back/left/right 按面法线主轴（阈值 0.7
 *      且该轴分量不小于其它两轴）分类；sides = 非 top 且非 bottom；all = 全部面。
 *      选中面被移除，其外环+孔洞环平移到 (d + distance) 平面成为新封盖（用
 *      triangulate_polygon 三角化，孔洞保留），并沿每个边界环（外环与孔洞环）逐边
 *      生成侧壁四边形。未选中面原样保留。多个相邻面同时被选中时各自独立挤出：
 *      共享边处会生成重叠/重复侧壁，且可能出现开放接缝（不承诺布尔并）；单面选择
 *      （或互不共享边界的多面选择）结果是闭合实体。
 *
 * 约定与限制（v1）：
 *   - 输入必须是闭合、绕序一致的三角网格（每个无向边恰好被两个三角形反向共享）。
 *   - shell 厚度必须为有限正数；extrude 距离必须为有限正数。负距离“内缩”未实现
 *     （独立挤出无法正确裁剪相邻面），返回明确中文错误；model_topology.h 中
 *     “distance 可为负”的注释在当前实现下不成立。
 *   - 厚度/距离过小（< 1e-5·模型尺寸）或过大（相对面内缩平面相交、内表面翻转、
 *     内缩顶点跑出实体、腔体退化等）返回错误，不输出自交/翻转的壳。
 *   - 生成结果使用平面投影 UV（按面/侧壁法线的主轴：Y→(x,z)、Z→(x,y)、X→(z,y)，
 *     单位为模型单位）；不保留输入 UV 布局。shell 的外表面/内表面也重新生成 UV。
 *   - open_top=true 需要存在朝上顶面（法线 +Y 主导且 ny >= 0.7）；没有则报错
 *     （例如尖端朝上的圆锥没有顶面；封闭壳 open_top=false 不受此限制）。
 *   - 仅处理“平面片”多面体；曲面由小平面片组成（如球）时逐面处理，因顶点偏移
 *     采用平面最小二乘，曲面壳为近似等距，不保证精确球面。
 */
#include "model_topology.h"
#include "model_poly.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace maque::rt::mdl {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kTopCos = 0.7;
constexpr double kDirEps = 1e-9;

struct V3 {
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
};

inline V3 operator+(const V3& a, const V3& b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
inline V3 operator-(const V3& a, const V3& b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
inline V3 operator*(const V3& a, double s) { return { a.x * s, a.y * s, a.z * s }; }
inline V3 operator/(const V3& a, double s) { return { a.x / s, a.y / s, a.z / s }; }
inline double dotv(const V3& a, const V3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline V3 crossv(const V3& a, const V3& b) {
    return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
}
inline double lenv(const V3& a) { return std::sqrt(dotv(a, a)); }
inline V3 normalizev(const V3& a) {
    const double l = lenv(a);
    return l > 1e-300 ? a / l : V3{ 0.0, 0.0, 0.0 };
}
inline bool finitev(const V3& a) {
    const double lim = static_cast<double>(std::numeric_limits<float>::max());
    return std::isfinite(a.x) && std::isfinite(a.y) && std::isfinite(a.z) && std::fabs(a.x) <= lim &&
           std::fabs(a.y) <= lim && std::fabs(a.z) <= lim;
}

/* ------------------------------------------------------------------ */
/* 位置焊接 + 闭合校验                                                  */
/* ------------------------------------------------------------------ */

struct CellKey {
    int64_t x = 0;
    int64_t y = 0;
    int64_t z = 0;
    bool operator==(const CellKey& o) const { return x == o.x && y == o.y && z == o.z; }
};

struct CellHash {
    size_t operator()(const CellKey& k) const noexcept {
        uint64_t h = 1469598103934665603ULL;
        auto mix = [&h](int64_t v) {
            const uint64_t u = static_cast<uint64_t>(v);
            h ^= u;
            h *= 1099511628211ULL;
            h ^= u >> 32;
            h *= 1099511628211ULL;
        };
        mix(k.x);
        mix(k.y);
        mix(k.z);
        return static_cast<size_t>(h);
    }
};

struct InputMesh {
    std::vector<V3> pos;                       /* 焊接后的位置 */
    std::vector<std::array<uint32_t, 3>> tris; /* 焊接后的三角形（CCW 朝外） */
    double ext = 0.0;                          /* bbox 最大边长 */
    V3 bmin{};
    V3 bmax{};
};

inline uint64_t edge_key(uint32_t a, uint32_t b) {
    const uint32_t lo = std::min(a, b);
    const uint32_t hi = std::max(a, b);
    return (static_cast<uint64_t>(lo) << 32) | static_cast<uint64_t>(hi);
}

/* 焊接位置并读取三角形；不修改绕序、不校验闭合。所有失败写中文 err。 */
bool weld_mesh(const MeshData& in, InputMesh& out, std::string& err) {
    out = InputMesh{};
    if (in.vertices.empty() || in.indices.empty()) {
        err = "网格为空（没有顶点或三角形）";
        return false;
    }
    if (in.indices.size() % 3 != 0) {
        err = "网格索引数量不是 3 的倍数";
        return false;
    }
    const size_t vcount = in.vertices.size();
    double minx = std::numeric_limits<double>::max();
    double miny = std::numeric_limits<double>::max();
    double minz = std::numeric_limits<double>::max();
    double maxx = -std::numeric_limits<double>::max();
    double maxy = -std::numeric_limits<double>::max();
    double maxz = -std::numeric_limits<double>::max();
    for (const auto& v : in.vertices) {
        if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z)) {
            err = "网格顶点包含非有限坐标";
            return false;
        }
        minx = std::min(minx, static_cast<double>(v.x));
        miny = std::min(miny, static_cast<double>(v.y));
        minz = std::min(minz, static_cast<double>(v.z));
        maxx = std::max(maxx, static_cast<double>(v.x));
        maxy = std::max(maxy, static_cast<double>(v.y));
        maxz = std::max(maxz, static_cast<double>(v.z));
    }
    out.bmin = { minx, miny, minz };
    out.bmax = { maxx, maxy, maxz };
    out.ext = std::max({ maxx - minx, maxy - miny, maxz - minz });
    if (!(out.ext > 1e-12)) {
        err = "网格尺寸退化（包围盒最大边长为 0）";
        return false;
    }

    const double weld_eps = std::max(1e-9, out.ext * 1e-6);
    const double cell_size = weld_eps * 2.0;
    const double eps2 = weld_eps * weld_eps;
    std::unordered_map<CellKey, std::vector<uint32_t>, CellHash> grid;
    grid.reserve(vcount * 2 + 16);
    out.pos.reserve(vcount);
    std::vector<uint32_t> remap(vcount, 0);

    auto cell_of = [&](double v) -> int64_t {
        return static_cast<int64_t>(std::floor(v / cell_size));
    };
    for (size_t i = 0; i < vcount; ++i) {
        const auto& v = in.vertices[i];
        const CellKey c{ cell_of(v.x), cell_of(v.y), cell_of(v.z) };
        int best = -1;
        for (int dx = -1; dx <= 1; ++dx) {
            for (int dy = -1; dy <= 1; ++dy) {
                for (int dz = -1; dz <= 1; ++dz) {
                    const CellKey nk{ c.x + dx, c.y + dy, c.z + dz };
                    auto it = grid.find(nk);
                    if (it == grid.end()) continue;
                    for (uint32_t id : it->second) {
                        const V3& q = out.pos[id];
                        const double ddx = q.x - v.x;
                        const double ddy = q.y - v.y;
                        const double ddz = q.z - v.z;
                        if (ddx * ddx + ddy * ddy + ddz * ddz <= eps2 &&
                            (best < 0 || static_cast<int>(id) < best)) {
                            best = static_cast<int>(id);
                        }
                    }
                }
            }
        }
        if (best >= 0) {
            remap[i] = static_cast<uint32_t>(best);
        } else {
            const uint32_t id = static_cast<uint32_t>(out.pos.size());
            out.pos.push_back({ static_cast<double>(v.x), static_cast<double>(v.y), static_cast<double>(v.z) });
            grid[c].push_back(id);
            remap[i] = id;
        }
    }

    out.tris.reserve(in.indices.size() / 3);
    for (size_t i = 0; i + 2 < in.indices.size(); i += 3) {
        const uint32_t a = in.indices[i];
        const uint32_t b = in.indices[i + 1];
        const uint32_t c = in.indices[i + 2];
        if (a >= vcount || b >= vcount || c >= vcount) {
            err = "网格索引越界";
            return false;
        }
        out.tris.push_back({ remap[a], remap[b], remap[c] });
    }
    if (out.tris.empty()) {
        err = "网格没有有效三角形";
        return false;
    }
    return true;
}

struct EdgeRec {
    int count = 0;
    uint32_t a = 0;
    uint32_t b = 0;
    int t0 = -1;
    int t1 = -1;
};

/* 闭合流形校验：每条无向边恰好被两个三角形以相反方向共享。失败时 why 写原因。 */
bool check_edges(const InputMesh& im, std::string* why) {
    std::unordered_map<uint64_t, EdgeRec> edges;
    edges.reserve(im.tris.size() * 2 + 16);
    for (size_t ti = 0; ti < im.tris.size(); ++ti) {
        const auto& t = im.tris[ti];
        for (int k = 0; k < 3; ++k) {
            const uint32_t a = t[k];
            const uint32_t b = t[(k + 1) % 3];
            if (a == b) {
                if (why) *why = "存在退化三角形（顶点重复）";
                return false;
            }
            const uint64_t key = edge_key(a, b);
            auto it = edges.find(key);
            if (it == edges.end()) {
                EdgeRec rec;
                rec.count = 1;
                rec.a = a;
                rec.b = b;
                rec.t0 = static_cast<int>(ti);
                edges.emplace(key, rec);
            } else {
                EdgeRec& rec = it->second;
                if (rec.count >= 2) {
                    if (why) *why = "存在非流形边（被多于两个三角形共享）";
                    return false;
                }
                if (rec.a == a && rec.b == b) {
                    if (why) *why = "相邻三角形绕序不一致（共享边同向）";
                    return false;
                }
                rec.count = 2;
                rec.t1 = static_cast<int>(ti);
            }
        }
    }
    for (const auto& kv : edges) {
        if (kv.second.count != 2) {
            if (why) *why = "存在开放边（每个无向边必须恰好被两个三角形共享）";
            return false;
        }
    }
    return true;
}

double signed_volume(const InputMesh& im) {
    double sum = 0.0;
    for (const auto& t : im.tris) {
        const V3& a = im.pos[t[0]];
        const V3& b = im.pos[t[1]];
        const V3& c = im.pos[t[2]];
        sum += dotv(a, crossv(b, c));
    }
    return sum / 6.0;
}

/* 读取输入：焊接 → 过滤退化三角形 → 校验闭合 → 体积为负时整体翻面。 */
bool prepare_input(const MeshData& in, InputMesh& im, std::string& err) {
    if (!weld_mesh(in, im, err)) return false;

    std::vector<std::array<uint32_t, 3>> keep;
    keep.reserve(im.tris.size());
    const double area_eps = 1e-14 * im.ext * im.ext;
    for (const auto& t : im.tris) {
        if (t[0] == t[1] || t[1] == t[2] || t[0] == t[2]) continue;
        const V3& a = im.pos[t[0]];
        const V3& b = im.pos[t[1]];
        const V3& c = im.pos[t[2]];
        if (lenv(crossv(b - a, c - a)) <= area_eps) continue;
        keep.push_back(t);
    }
    im.tris.swap(keep);
    if (im.tris.size() < 4) {
        err = "输入网格三角形不足，无法构成闭合实体";
        return false;
    }
    std::string why;
    if (!check_edges(im, &why)) {
        err = "输入不是有效的闭合多面体：" + why;
        return false;
    }
    const double vol = signed_volume(im);
    const double vol_eps = 1e-12 * im.ext * im.ext * im.ext;
    if (std::fabs(vol) <= vol_eps) {
        err = "输入网格体积退化（零体积或自交）";
        return false;
    }
    if (vol < 0.0) {
        for (auto& t : im.tris) std::swap(t[1], t[2]);
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* 共面面片提取 + 边界环                                               */
/* ------------------------------------------------------------------ */

struct Loop {
    std::vector<uint32_t> verts; /* 有向闭环：边 verts[i] -> verts[i+1] */
    double area = 0.0;           /* 在面平面基 (u,v) 下的有符号面积；外环 > 0，孔洞 < 0 */
};

struct Face {
    std::vector<uint32_t> tris; /* 指向 InputMesh::tris 的下标 */
    V3 normal{};
    double d = 0.0;
    V3 centroid{};
    double area = 0.0;
    std::vector<Loop> loops;
    int outer = -1;
    std::vector<int> holes;
};

/* 建立面平面正交基：u × v = n。 */
void plane_basis(const V3& n, V3& u, V3& v) {
    V3 ref{ 1.0, 0.0, 0.0 };
    if (std::fabs(n.y) <= std::fabs(n.x) && std::fabs(n.y) <= std::fabs(n.z)) {
        ref = { 0.0, 1.0, 0.0 };
    } else if (std::fabs(n.z) <= std::fabs(n.x) && std::fabs(n.z) <= std::fabs(n.y)) {
        ref = { 0.0, 0.0, 1.0 };
    }
    u = normalizev(crossv(ref, n));
    v = crossv(n, u);
}

double loop_area(const InputMesh& im, const std::vector<uint32_t>& loop, const V3& u, const V3& v) {
    std::vector<Vec2> pts;
    pts.reserve(loop.size());
    for (uint32_t id : loop) {
        const V3& p = im.pos[id];
        pts.push_back({ static_cast<float>(dotv(p, u)), static_cast<float>(dotv(p, v)) });
    }
    return polygon_area_signed(pts);
}

/* 从一组三角形（同一面或若干被移除面的并集）提取有向边界环。
 * 面内部边（两三角形反向共享）抵消；只出现一次的边按原方向进入边界。
 * 输出环按三角形下标升序、边顺序确定，保证确定性。 */
bool extract_loops(const InputMesh& im, const std::vector<uint32_t>& tri_ids_in,
                   std::vector<std::vector<uint32_t>>& loops, std::string& err) {
    loops.clear();
    std::vector<uint32_t> tri_ids = tri_ids_in;
    std::sort(tri_ids.begin(), tri_ids.end());
    tri_ids.erase(std::unique(tri_ids.begin(), tri_ids.end()), tri_ids.end());

    struct DirEc {
        int fwd = 0;
        int rev = 0;
        uint32_t a = 0;
        uint32_t b = 0;
    };
    std::unordered_map<uint64_t, DirEc> ec;
    ec.reserve(tri_ids.size() * 2 + 16);
    for (uint32_t ti : tri_ids) {
        const auto& t = im.tris[ti];
        for (int k = 0; k < 3; ++k) {
            const uint32_t a = t[k];
            const uint32_t b = t[(k + 1) % 3];
            if (a == b) {
                err = "面内存在退化边";
                return false;
            }
            const uint64_t key = edge_key(a, b);
            auto it = ec.find(key);
            if (it == ec.end()) {
                DirEc e;
                e.a = a;
                e.b = b;
                if (a < b) e.fwd = 1; else e.rev = 1;
                ec.emplace(key, e);
            } else {
                if (a < b) it->second.fwd += 1; else it->second.rev += 1;
            }
        }
    }
    for (const auto& kv : ec) {
        const DirEc& e = kv.second;
        if (e.fwd > 1 || e.rev > 1 || e.fwd + e.rev > 2) {
            err = "面内边被重复使用（非流形或绕序错误）";
            return false;
        }
    }

    struct DEdge {
        uint32_t a = 0;
        uint32_t b = 0;
    };
    std::vector<DEdge> bedges;
    bedges.reserve(tri_ids.size());
    for (uint32_t ti : tri_ids) {
        const auto& t = im.tris[ti];
        for (int k = 0; k < 3; ++k) {
            const uint32_t a = t[k];
            const uint32_t b = t[(k + 1) % 3];
            const auto& e = ec[edge_key(a, b)];
            if (e.fwd + e.rev == 1) bedges.push_back({ a, b });
        }
    }
    if (bedges.empty()) {
        err = "面没有边界环（可能覆盖了整个闭合曲面）";
        return false;
    }

    std::unordered_map<uint32_t, std::vector<int>> outgoing;
    outgoing.reserve(bedges.size() * 2 + 16);
    for (size_t i = 0; i < bedges.size(); ++i) outgoing[bedges[i].a].push_back(static_cast<int>(i));
    std::vector<uint8_t> used(bedges.size(), 0);
    for (size_t start_edge = 0; start_edge < bedges.size(); ++start_edge) {
        if (used[start_edge]) continue;
        std::vector<uint32_t> loop;
        const uint32_t start_v = bedges[start_edge].a;
        int cur = static_cast<int>(start_edge);
        bool closed = false;
        while (true) {
            if (used[static_cast<size_t>(cur)]) break;
            used[static_cast<size_t>(cur)] = 1;
            loop.push_back(bedges[static_cast<size_t>(cur)].a);
            const uint32_t next_v = bedges[static_cast<size_t>(cur)].b;
            if (next_v == start_v) {
                closed = true;
                break;
            }
            int nxt = -1;
            auto it = outgoing.find(next_v);
            if (it != outgoing.end()) {
                for (int e2 : it->second) {
                    if (!used[static_cast<size_t>(e2)]) {
                        nxt = e2;
                        break;
                    }
                }
            }
            if (nxt < 0) break;
            cur = nxt;
            if (loop.size() > bedges.size()) break;
        }
        if (!closed || loop.size() < 3) {
            err = "面边界环未闭合或退化（可能是非流形面或绕序错误）";
            return false;
        }
        loops.push_back(std::move(loop));
    }
    return true;
}

/* 共面区域生长：把三角形汤重建为多边形面（含面积加权法线/平面/质心与边界环）。 */
bool extract_faces(const InputMesh& im, std::vector<Face>& faces, std::string& err) {
    faces.clear();
    const size_t nt = im.tris.size();
    std::vector<V3> tri_n(nt);
    std::vector<double> tri_d(nt);
    const double area_eps = 1e-14 * im.ext * im.ext;
    for (size_t ti = 0; ti < nt; ++ti) {
        const auto& t = im.tris[ti];
        const V3& a = im.pos[t[0]];
        const V3& b = im.pos[t[1]];
        const V3& c = im.pos[t[2]];
        const V3 cr = crossv(b - a, c - a);
        const double l = lenv(cr);
        if (l <= area_eps) {
            err = "输入包含退化三角形（面积为零）";
            return false;
        }
        tri_n[ti] = cr / l;
        tri_d[ti] = dotv(tri_n[ti], a);
    }

    std::unordered_map<uint64_t, std::array<int, 2>> em;
    em.reserve(nt * 2 + 16);
    for (size_t ti = 0; ti < nt; ++ti) {
        const auto& t = im.tris[ti];
        for (int k = 0; k < 3; ++k) {
            const uint64_t key = edge_key(t[k], t[(k + 1) % 3]);
            auto it = em.find(key);
            if (it == em.end()) {
                em.emplace(key, std::array<int, 2>{ static_cast<int>(ti), -1 });
            } else {
                it->second[1] = static_cast<int>(ti);
            }
        }
    }
    std::vector<std::array<int, 3>> nbr(nt);
    for (size_t ti = 0; ti < nt; ++ti) {
        const auto& t = im.tris[ti];
        for (int k = 0; k < 3; ++k) {
            const auto& e = em[edge_key(t[k], t[(k + 1) % 3])];
            const int other = (e[0] == static_cast<int>(ti)) ? e[1] : e[0];
            nbr[ti][static_cast<size_t>(k)] = other;
        }
    }

    const double cos_tol = 1.0 - 5e-7; /* ~0.057°，低于 1024 段圆柱相邻侧面的 0.35° */
    const double plane_tol = 1e-5 * im.ext + 1e-7;
    std::vector<int> face_of(nt, -1);
    faces.reserve(nt / 2 + 4);
    std::vector<uint32_t> queue;
    for (size_t seed = 0; seed < nt; ++seed) {
        if (face_of[seed] >= 0) continue;
        const int fid = static_cast<int>(faces.size());
        Face face;
        queue.clear();
        queue.push_back(static_cast<uint32_t>(seed));
        face_of[seed] = fid;
        for (size_t qi = 0; qi < queue.size(); ++qi) {
            const uint32_t t = queue[qi];
            face.tris.push_back(t);
            for (int k = 0; k < 3; ++k) {
                const int t2 = nbr[t][static_cast<size_t>(k)];
                if (t2 < 0 || face_of[static_cast<size_t>(t2)] >= 0) continue;
                if (dotv(tri_n[seed], tri_n[static_cast<size_t>(t2)]) >= cos_tol &&
                    std::fabs(tri_d[static_cast<size_t>(t2)] - tri_d[seed]) <= plane_tol) {
                    face_of[static_cast<size_t>(t2)] = fid;
                    queue.push_back(static_cast<uint32_t>(t2));
                }
            }
        }

        V3 nsum{};
        V3 csum{};
        double asum = 0.0;
        for (uint32_t ti : face.tris) {
            const auto& t = im.tris[ti];
            const V3& a = im.pos[t[0]];
            const V3& b = im.pos[t[1]];
            const V3& c = im.pos[t[2]];
            const V3 cr = crossv(b - a, c - a);
            const double area = 0.5 * lenv(cr);
            nsum = nsum + cr;
            csum = csum + ((a + b + c) * (area / 3.0));
            asum += area;
        }
        if (!(asum > area_eps) || lenv(nsum) <= 1e-14 * im.ext * im.ext) {
            err = "面面积或法线退化";
            return false;
        }
        face.normal = normalizev(nsum);
        face.centroid = csum / asum;
        face.d = dotv(face.normal, face.centroid);
        face.area = asum;

        V3 u{};
        V3 v{};
        plane_basis(face.normal, u, v);
        std::vector<std::vector<uint32_t>> raw_loops;
        if (!extract_loops(im, face.tris, raw_loops, err)) return false;
        const double loop_area_eps = 1e-12 * im.ext * im.ext;
        int positive = 0;
        int outer = -1;
        for (const auto& vl : raw_loops) {
            Loop loop;
            loop.verts = vl;
            loop.area = loop_area(im, vl, u, v);
            if (std::fabs(loop.area) <= loop_area_eps) {
                err = "面边界环面积退化（可能为自交或退化面）";
                return false;
            }
            const int idx = static_cast<int>(face.loops.size());
            if (loop.area > 0.0) {
                ++positive;
                if (outer < 0 || loop.area > face.loops[static_cast<size_t>(outer)].area) outer = idx;
            } else {
                face.holes.push_back(idx);
            }
            face.loops.push_back(std::move(loop));
        }
        if (positive != 1) {
            err = "面边界环绕序异常（外轮廓数量不为 1）";
            return false;
        }
        face.outer = outer;
        faces.push_back(std::move(face));
    }
    return true;
}

/* 面法线是否沿指定轴方向（+1 为正方向，-1 为负方向）：分量 >= 0.7 且为主轴。 */
bool face_direction(const V3& n, int axis, double sign) {
    double c[3] = { n.x, n.y, n.z };
    const double main = c[axis] * sign;
    if (main < kTopCos) return false;
    for (int k = 0; k < 3; ++k) {
        if (k == axis) continue;
        if (std::fabs(c[k]) > main + kDirEps) return false;
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* 输出构建（每三角形独立顶点 + 主轴平面投影 UV）                        */
/* ------------------------------------------------------------------ */

struct OutBuilder {
    MeshData mesh;
    bool ok = true;

    static bool finite_out(double v) {
        return std::isfinite(v) && std::fabs(v) <= static_cast<double>(std::numeric_limits<float>::max());
    }

    void add_tri(const V3& a, const V3& b, const V3& c, const V3& uv_n) {
        if (!ok) return;
        const double ax = std::fabs(uv_n.x);
        const double ay = std::fabs(uv_n.y);
        const double az = std::fabs(uv_n.z);
        int axis = 1;
        if (ax >= ay && ax >= az) axis = 0;
        else if (az >= ax && az >= ay) axis = 2;
        const V3* ps[3] = { &a, &b, &c };
        const uint32_t base = static_cast<uint32_t>(mesh.vertices.size());
        for (int i = 0; i < 3; ++i) {
            const V3& p = *ps[i];
            double u = 0.0;
            double v = 0.0;
            if (axis == 0) {
                u = p.z;
                v = p.y;
            } else if (axis == 2) {
                u = p.x;
                v = p.y;
            } else {
                u = p.x;
                v = p.z;
            }
            if (!finite_out(p.x) || !finite_out(p.y) || !finite_out(p.z) || !finite_out(u) || !finite_out(v)) {
                ok = false;
                return;
            }
            MeshData::Vertex vert;
            vert.x = static_cast<float>(p.x);
            vert.y = static_cast<float>(p.y);
            vert.z = static_cast<float>(p.z);
            vert.u = static_cast<float>(u);
            vert.v = static_cast<float>(v);
            mesh.vertices.push_back(vert);
        }
        mesh.indices.push_back(base);
        mesh.indices.push_back(base + 1);
        mesh.indices.push_back(base + 2);
    }
};

/* 校验输出网格：闭合性、总体积；闭合且体积为负时整体翻面。 */
bool analyze_output(MeshData& mesh, bool& closed, double& volume, double& out_ext, std::string& why) {
    closed = false;
    volume = 0.0;
    out_ext = 0.0;
    why.clear();
    InputMesh om;
    std::string werr;
    if (!weld_mesh(mesh, om, werr)) {
        why = werr;
        return false;
    }
    out_ext = om.ext;
    closed = check_edges(om, &why);
    volume = signed_volume(om);
    if (closed && volume < 0.0) {
        for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
            std::swap(mesh.indices[i + 1], mesh.indices[i + 2]);
        }
        volume = -volume;
    }
    return true;
}

/* 点是否在闭合实体内部（立体角/绕数法；对非凸、多连通实体内外判定稳定；
 * 内部约为 ±4π，外部约为 0，表面约为 ±2π，这里取 3π 为界）。 */
double solid_angle_sum(const InputMesh& im, const V3& p) {
    double total = 0.0;
    for (const auto& t : im.tris) {
        const V3 a = im.pos[t[0]] - p;
        const V3 b = im.pos[t[1]] - p;
        const V3 c = im.pos[t[2]] - p;
        const double la = lenv(a);
        const double lb = lenv(b);
        const double lc = lenv(c);
        if (la <= 1e-300 || lb <= 1e-300 || lc <= 1e-300) continue;
        const double num = dotv(a, crossv(b, c));
        const double den = la * lb * lc + dotv(a, b) * lc + dotv(b, c) * la + dotv(c, a) * lb;
        if (num == 0.0 && den == 0.0) continue;
        total += 2.0 * std::atan2(num, den);
    }
    return total;
}

bool point_inside(const InputMesh& im, const V3& p) {
    return std::fabs(solid_angle_sum(im, p)) > 3.0 * kPi;
}

/* ------------------------------------------------------------------ */
/* shell                                                              */
/* ------------------------------------------------------------------ */

/* 求内缩顶点：约束为 n·x = b（单位法线 n）。3 个平面解 3x3，>3 个用法方程最小二乘，
 * 2 个平面取最小范数解，退化时回退到沿平均法线内缩 thickness。 */
bool solve_inner_vertex(const V3& p, const std::vector<std::pair<V3, double>>& planes, const V3& avg_n,
                        double thickness, V3& out) {
    const size_t k = planes.size();
    if (k == 0) {
        out = p - avg_n * thickness;
        return finitev(out);
    }
    if (k == 1) {
        const V3& n = planes[0].first;
        const double r = planes[0].second - dotv(n, p);
        out = p + n * r;
        return finitev(out);
    }
    if (k == 2) {
        const V3& n0 = planes[0].first;
        const V3& n1 = planes[1].first;
        const double r0 = planes[0].second - dotv(n0, p);
        const double r1 = planes[1].second - dotv(n1, p);
        const double c = dotv(n0, n1);
        const double det = 1.0 - c * c;
        if (det > 1e-9) {
            const double l0 = (r0 - c * r1) / det;
            const double l1 = (r1 - c * r0) / det;
            out = p + n0 * l0 + n1 * l1;
            return finitev(out);
        }
        out = p - avg_n * thickness;
        return finitev(out);
    }

    double m[3][3] = { { 0.0, 0.0, 0.0 }, { 0.0, 0.0, 0.0 }, { 0.0, 0.0, 0.0 } };
    double rhs[3] = { 0.0, 0.0, 0.0 };
    for (const auto& pl : planes) {
        const V3& n = pl.first;
        const double r = pl.second - dotv(n, p);
        m[0][0] += n.x * n.x;
        m[0][1] += n.x * n.y;
        m[0][2] += n.x * n.z;
        m[1][1] += n.y * n.y;
        m[1][2] += n.y * n.z;
        m[2][2] += n.z * n.z;
        rhs[0] += n.x * r;
        rhs[1] += n.y * r;
        rhs[2] += n.z * r;
    }
    m[1][0] = m[0][1];
    m[2][0] = m[0][2];
    m[2][1] = m[1][2];
    auto det3 = [](const double a[3][3]) {
        return a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) -
               a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0]) +
               a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
    };
    const double det = det3(m);
    const double scale = (m[0][0] + m[1][1] + m[2][2]) / 3.0;
    const double lim = std::max(1.0, scale * scale * scale);
    if (!(std::fabs(det) > 1e-12 * lim)) {
        out = p - avg_n * thickness;
        return finitev(out);
    }
    double delta[3] = { 0.0, 0.0, 0.0 };
    for (int col = 0; col < 3; ++col) {
        double a[3][3];
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 3; ++c) a[r][c] = (c == col) ? rhs[r] : m[r][c];
        }
        delta[col] = det3(a) / det;
    }
    out = p + V3{ delta[0], delta[1], delta[2] };
    return finitev(out);
}

}  // namespace

bool mesh_shell(const MeshData& in, float thickness, bool open_top, MeshData& out, std::string& err) {
    err.clear();
    out = MeshData{};
    if (!std::isfinite(thickness) || thickness <= 0.0F) {
        err = "shell 厚度必须为有限正数";
        return false;
    }
    const double t = static_cast<double>(thickness);

    InputMesh im;
    if (!prepare_input(in, im, err)) return false;
    if (t < 1e-5 * im.ext) {
        err = "shell 厚度过小（相对模型尺寸不足 1e-5），无法生成可靠内壁";
        return false;
    }

    std::vector<Face> faces;
    if (!extract_faces(im, faces, err)) return false;
    if (faces.empty()) {
        err = "未能从输入中提取任何面";
        return false;
    }

    /* 1) open_top：选出最高一组朝上顶面，作为被移除的开口面集合 R。 */
    std::vector<uint8_t> removed(faces.size(), 0);
    V3 top_n{ 0.0, 1.0, 0.0 };
    bool flat_top = true;
    if (open_top) {
        int seed = -1;
        double max_y = -std::numeric_limits<double>::max();
        for (size_t fi = 0; fi < faces.size(); ++fi) {
            const Face& f = faces[fi];
            if (!face_direction(f.normal, 1, 1.0)) continue;
            if (seed < 0 || f.centroid.y > max_y + 1e-12) {
                seed = static_cast<int>(fi);
                max_y = f.centroid.y;
            }
        }
        if (seed < 0) {
            err = "open_top=true 但输入中没有朝上的顶面（法线 +Y 主导且 ny >= 0.7）";
            return false;
        }
        /* 移除所有“最高的一组”朝上顶面（同一水平顶面；球面等曲面的最高小面片
         * 可能不共面，顶点约束会在下面合并为一个平均平面约束，避免互相冲突）。 */
        const double y_tol = 1e-5 * im.ext + 1e-7;
        V3 sum{};
        for (size_t fi = 0; fi < faces.size(); ++fi) {
            const Face& f = faces[fi];
            if (face_direction(f.normal, 1, 1.0) && f.centroid.y >= max_y - y_tol) {
                removed[fi] = 1;
                sum = sum + f.normal * f.area;
            }
        }
        if (lenv(sum) > 1e-300) top_n = normalizev(sum);
        /* 共面顶面（箱体/圆柱/圆台/挤出体等）：开口边界顶点钉在原顶面平面上，
         * 封边为原顶面内的平环（与 Sculta shell(open_top=true) 一致）。
         * 非共面顶面（球面等曲面顶部）：不做钉面约束，全部相邻面按 d-t 内缩，封边是
         * 连接外表面边界与内缩边界的小斜环；否则近共面的相邻约束会把顶点沿切向拉飞。 */
        const double plane_tol = 1e-5 * im.ext + 1e-7;
        const V3 seed_n = faces[static_cast<size_t>(seed)].normal;
        const double seed_d = faces[static_cast<size_t>(seed)].d;
        for (size_t fi = 0; fi < faces.size(); ++fi) {
            if (!removed[fi]) continue;
            if (dotv(faces[fi].normal, seed_n) < 1.0 - 5e-7 || std::fabs(faces[fi].d - seed_d) > plane_tol) {
                flat_top = false;
                break;
            }
        }
    }

    /* 2) 每个焊接顶点的相邻面表。 */
    std::vector<std::vector<int>> vfaces(im.pos.size());
    for (size_t fi = 0; fi < faces.size(); ++fi) {
        for (uint32_t ti : faces[fi].tris) {
            for (int k = 0; k < 3; ++k) vfaces[im.tris[ti][static_cast<size_t>(k)]].push_back(static_cast<int>(fi));
        }
    }
    for (auto& vf : vfaces) {
        std::sort(vf.begin(), vf.end());
        vf.erase(std::unique(vf.begin(), vf.end()), vf.end());
    }

    /* 3) 内缩顶点：OPEN_TOP 时被移除顶面的平面保持原 d（不内缩），其余面偏移 d - t。
     *    一个顶点若同时属于多个被移除面（球面等非平面开口），把这些面的法线合并为
     *    一个过原顶点的平均平面约束，避免多个近共面约束把顶点沿切向拉飞。 */
    std::vector<V3> inner(im.pos.size());
    std::vector<uint8_t> has_removed(im.pos.size(), 0);
    for (size_t v = 0; v < im.pos.size(); ++v) {
        std::vector<std::pair<V3, double>> planes;
        planes.reserve(vfaces[v].size());
        V3 avg{};
        bool any_kept = false;
        V3 all_avg{};
        V3 removed_n{};
        for (int fi : vfaces[v]) {
            const Face& f = faces[static_cast<size_t>(fi)];
            all_avg = all_avg + f.normal;
            if (open_top && flat_top && removed[static_cast<size_t>(fi)]) {
                removed_n = removed_n + f.normal;
                has_removed[v] = 1;
            } else {
                planes.emplace_back(f.normal, f.d - t);
                avg = avg + f.normal;
                any_kept = true;
            }
        }
        if (open_top && flat_top && has_removed[v]) {
            const V3 rn = normalizev(removed_n);
            if (lenv(rn) > 0.5) {
                planes.emplace_back(rn, dotv(rn, im.pos[v])); /* 过原顶点的平均顶面平面 */
            }
        }
        if (!any_kept) avg = all_avg;
        V3 avg_n = normalizev(avg);
        if (lenv(avg_n) <= 0.5) avg_n = V3{ 0.0, 1.0, 0.0 };
        if (!solve_inner_vertex(im.pos[v], planes, avg_n, t, inner[v])) {
            err = "内缩顶点计算失败（厚度过大或局部法线退化）";
            return false;
        }
    }

    /* 4) 厚度校验：相对平行面之间必须容得下 2t；内缩顶点必须仍在实体内。 */
    const double gap_eps = 1e-9 * im.ext;
    for (size_t i = 0; i < faces.size(); ++i) {
        if (removed[i]) continue;
        for (size_t j = i + 1; j < faces.size(); ++j) {
            if (removed[j]) continue;
            if (dotv(faces[i].normal, faces[j].normal) > -0.9995) continue;
            const double gap = faces[i].d + faces[j].d;
            if (gap > 0.0 && gap <= 2.0 * t + gap_eps) {
                err = "shell 厚度过大：相对面的内缩平面相交或腔体消失（局部厚度不足 2*thickness）";
                return false;
            }
        }
    }
    for (size_t v = 0; v < im.pos.size(); ++v) {
        if (vfaces[v].empty()) continue;
        if (open_top && flat_top && has_removed[v]) continue; /* 开口边界顶点位于原顶面平面上，跳过内部测试 */
        if (!point_inside(im, inner[v])) {
            err = "shell 厚度过大：内缩顶点越出实体（局部壁厚不足以容纳该厚度）";
            return false;
        }
    }

    /* 5) 封闭壳的腔体体积校验（内表面闭合，反向绕序 -> 腔体体积应 > 0 且 < 外壳体积）。 */
    if (!open_top) {
        double cavity = 0.0;
        for (size_t fi = 0; fi < faces.size(); ++fi) {
            for (uint32_t ti : faces[fi].tris) {
                const auto& tr = im.tris[ti];
                const V3& a = inner[tr[0]];
                const V3& b = inner[tr[1]];
                const V3& c = inner[tr[2]];
                /* 内缩顶点按原绕序 (a,b,c) 构成腔体的朝外表面，体积为正。 */
                cavity += dotv(a, crossv(b, c)) / 6.0;
            }
        }
        const double outer_vol = signed_volume(im);
        const double v_eps = 1e-9 * im.ext * im.ext * im.ext;
        if (!(cavity > v_eps)) {
            err = "shell 厚度过大：内部腔体退化或翻转";
            return false;
        }
        if (!(cavity < outer_vol - v_eps)) {
            err = "shell 厚度过大：腔体体积不小于外壳体积";
            return false;
        }
    }

    /* 6) 生成外表面 + 反向内表面（跳过被移除顶面）；校验内表面三角形未翻转/退化。 */
    OutBuilder ob;
    const double tri_area_eps = 1e-12 * im.ext * im.ext;
    for (size_t fi = 0; fi < faces.size(); ++fi) {
        if (removed[fi]) continue;
        const Face& f = faces[fi];
        for (uint32_t ti : f.tris) {
            const auto& tr = im.tris[ti];
            ob.add_tri(im.pos[tr[0]], im.pos[tr[1]], im.pos[tr[2]], f.normal);
            if (!ob.ok) {
                err = "shell 输出包含非有限坐标或 UV";
                return false;
            }
        }
        for (uint32_t ti : f.tris) {
            const auto& tr = im.tris[ti];
            const V3& ia = inner[tr[0]];
            const V3& ib = inner[tr[1]];
            const V3& ic = inner[tr[2]];
            const V3 cr = crossv(ib - ia, ic - ia);
            const double l = lenv(cr);
            if (l <= tri_area_eps) {
                err = "shell 厚度过大：内表面三角形退化";
                return false;
            }
            if (dotv(cr / l, f.normal) <= 0.5) {
                err = "shell 厚度过大：内表面发生翻转或自交";
                return false;
            }
            /* 反向绕序：外表面 (a,b,c) -> 内表面 (c,b,a)，法线朝腔体。 */
            ob.add_tri(ic, ib, ia, f.normal);
            if (!ob.ok) {
                err = "shell 输出包含非有限坐标或 UV";
                return false;
            }
        }
    }

    /* 7) open_top：移除面集合 R 的并集边界（外环 + 孔洞环）逐边生成平封边四边形。
     *    四边形 (a, b, inner_b, inner_a) 的法线约为被移除顶面的法线（朝上/朝外）。 */
    if (open_top) {
        std::vector<uint32_t> r_tris;
        for (size_t fi = 0; fi < faces.size(); ++fi) {
            if (!removed[fi]) continue;
            r_tris.insert(r_tris.end(), faces[fi].tris.begin(), faces[fi].tris.end());
        }
        std::vector<std::vector<uint32_t>> r_loops;
        std::string lerr;
        if (!extract_loops(im, r_tris, r_loops, lerr)) {
            err = "顶面开口边界提取失败：" + lerr;
            return false;
        }
        for (const auto& loop : r_loops) {
            const size_t n = loop.size();
            for (size_t k = 0; k < n; ++k) {
                const uint32_t a = loop[k];
                const uint32_t b = loop[(k + 1) % n];
                const V3& pa = im.pos[a];
                const V3& pb = im.pos[b];
                const V3& pia = inner[a];
                const V3& pib = inner[b];
                const V3 cr = crossv(pb - pa, pib - pa);
                const double l = lenv(cr);
                if (l <= tri_area_eps) {
                    err = "shell 厚度过大或顶面边界退化：开口封边面积为零";
                    return false;
                }
                const V3 qn = cr / l;
                if (dotv(qn, top_n) <= 0.0) {
                    err = "shell 顶面封边方向异常（顶面边界绕序不一致或顶面不共面）";
                    return false;
                }
                ob.add_tri(pa, pb, pib, qn);
                ob.add_tri(pa, pib, pia, qn);
                if (!ob.ok) {
                    err = "shell 输出包含非有限坐标或 UV";
                    return false;
                }
            }
        }
    }

    /* 8) 校验输出闭合与定向；闭合且体积为负时自动翻面。 */
    out = std::move(ob.mesh);
    bool closed = false;
    double volume = 0.0;
    double out_ext = 0.0;
    std::string why;
    if (!analyze_output(out, closed, volume, out_ext, why)) {
        err = "shell 结果网格无法解析：" + why;
        return false;
    }
    if (!closed) {
        err = "shell 结果不闭合：" + why;
        return false;
    }
    if (!(volume > 1e-12 * out_ext * out_ext * out_ext)) {
        err = "shell 结果体积退化（厚度过大或几何异常）";
        return false;
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* extrude(faces)                                                     */
/* ------------------------------------------------------------------ */

namespace {

enum class FaceSel { Top, Bottom, Front, Back, Left, Right, Sides, All };

bool parse_selector(const std::string& raw, FaceSel& sel) {
    size_t a = 0;
    size_t b = raw.size();
    while (a < b && (raw[a] == ' ' || raw[a] == '\t' || raw[a] == '\r' || raw[a] == '\n')) ++a;
    while (b > a && (raw[b - 1] == ' ' || raw[b - 1] == '\t' || raw[b - 1] == '\r' || raw[b - 1] == '\n')) --b;
    const std::string s = raw.substr(a, b - a);
    if (s == "top") sel = FaceSel::Top;
    else if (s == "bottom") sel = FaceSel::Bottom;
    else if (s == "front") sel = FaceSel::Front;
    else if (s == "back") sel = FaceSel::Back;
    else if (s == "left") sel = FaceSel::Left;
    else if (s == "right") sel = FaceSel::Right;
    else if (s == "sides") sel = FaceSel::Sides;
    else if (s == "all") sel = FaceSel::All;
    else return false;
    return true;
}

bool face_selected(const Face& f, FaceSel sel) {
    switch (sel) {
    case FaceSel::Top: return face_direction(f.normal, 1, 1.0);
    case FaceSel::Bottom: return face_direction(f.normal, 1, -1.0);
    case FaceSel::Front: return face_direction(f.normal, 2, 1.0);
    case FaceSel::Back: return face_direction(f.normal, 2, -1.0);
    case FaceSel::Left: return face_direction(f.normal, 0, -1.0);
    case FaceSel::Right: return face_direction(f.normal, 0, 1.0);
    case FaceSel::Sides:
        return !face_direction(f.normal, 1, 1.0) && !face_direction(f.normal, 1, -1.0);
    case FaceSel::All: return true;
    }
    return false;
}

}  // namespace

bool mesh_extrude_faces(const MeshData& in, const std::string& face_selector, float distance, MeshData& out,
                        std::string& err) {
    err.clear();
    out = MeshData{};
    FaceSel sel{};
    if (!parse_selector(face_selector, sel)) {
        err = "不支持的 face 选择器 '" + face_selector + "'（支持 top/bottom/front/back/left/right/sides/all）";
        return false;
    }
    if (!std::isfinite(distance) || distance <= 0.0F) {
        err = "extrude 距离必须 > 0（当前不支持负距离或零距离内缩）";
        return false;
    }
    const double dist = static_cast<double>(distance);

    InputMesh im;
    if (!prepare_input(in, im, err)) return false;
    if (dist < 1e-5 * im.ext) {
        err = "extrude 距离过小（相对模型尺寸不足 1e-5）";
        return false;
    }

    std::vector<Face> faces;
    if (!extract_faces(im, faces, err)) return false;
    if (faces.empty()) {
        err = "未能从输入中提取任何面";
        return false;
    }

    std::vector<uint8_t> selected(faces.size(), 0);
    size_t selected_count = 0;
    for (size_t fi = 0; fi < faces.size(); ++fi) {
        if (face_selected(faces[fi], sel)) {
            selected[fi] = 1;
            ++selected_count;
        }
    }
    if (selected_count == 0) {
        err = "未选中任何面（face_selector='" + face_selector + "'）";
        return false;
    }

    OutBuilder ob;
    const double tri_area_eps = 1e-12 * im.ext * im.ext;
    for (size_t fi = 0; fi < faces.size(); ++fi) {
        const Face& f = faces[fi];
        if (!selected[fi]) {
            for (uint32_t ti : f.tris) {
                const auto& tr = im.tris[ti];
                ob.add_tri(im.pos[tr[0]], im.pos[tr[1]], im.pos[tr[2]], f.normal);
                if (!ob.ok) {
                    err = "extrude 输出包含非有限坐标或 UV";
                    return false;
                }
            }
            continue;
        }

        const V3& n = f.normal;
        V3 u{};
        V3 v{};
        plane_basis(n, u, v);

        /* 新封盖：外环 + 孔洞环投影到面平面，三角化后平移到 n·x = d + dist。 */
        auto to2 = [&](uint32_t id) -> Vec2 {
            const V3& p = im.pos[id];
            return { static_cast<float>(dotv(p, u)), static_cast<float>(dotv(p, v)) };
        };
        const Loop& outer_loop = f.loops[static_cast<size_t>(f.outer)];
        std::vector<Vec2> outer2;
        outer2.reserve(outer_loop.verts.size());
        for (uint32_t id : outer_loop.verts) outer2.push_back(to2(id));
        std::vector<std::vector<Vec2>> holes2;
        holes2.reserve(f.holes.size());
        for (int hi : f.holes) {
            const Loop& hl = f.loops[static_cast<size_t>(hi)];
            std::vector<Vec2> h2;
            h2.reserve(hl.verts.size());
            for (uint32_t id : hl.verts) h2.push_back(to2(id));
            holes2.push_back(std::move(h2));
        }
        std::vector<Vec2> cap_pts;
        std::vector<std::array<uint32_t, 3>> cap_tris;
        std::string terr;
        if (!triangulate_polygon(outer2, holes2, cap_pts, cap_tris, &terr)) {
            err = "面挤出封盖三角化失败：" + terr;
            return false;
        }
        const double d_cap = f.d + dist;
        for (const auto& ct : cap_tris) {
            V3 cp[3];
            for (int k = 0; k < 3; ++k) {
                const Vec2& q = cap_pts[ct[static_cast<size_t>(k)]];
                cp[k] = u * static_cast<double>(q.x) + v * static_cast<double>(q.y) + n * d_cap;
            }
            const V3 cr = crossv(cp[1] - cp[0], cp[2] - cp[0]);
            const double l = lenv(cr);
            if (l <= tri_area_eps) continue; /* 三角化输出中的数值退化三角形直接跳过 */
            if (dotv(cr / l, n) <= 0.5) {
                err = "面挤出封盖三角形朝向异常";
                return false;
            }
            ob.add_tri(cp[0], cp[1], cp[2], n);
            if (!ob.ok) {
                err = "extrude 输出包含非有限坐标或 UV";
                return false;
            }
        }

        /* 侧壁：沿每个边界环（外环 + 孔洞环）逐边生成四边形 (a, b, b+d·n, a+d·n)。
         * 绕序给出法线 e × n = 面边界向外的方向：外环朝实体外，孔洞环朝孔洞内。 */
        for (const Loop& loop : f.loops) {
            const size_t m = loop.verts.size();
            for (size_t k = 0; k < m; ++k) {
                const uint32_t a = loop.verts[k];
                const uint32_t b = loop.verts[(k + 1) % m];
                const V3& pa = im.pos[a];
                const V3& pb = im.pos[b];
                const V3 pa2 = pa + n * dist;
                const V3 pb2 = pb + n * dist;
                const V3 e = pb - pa;
                const V3 cr = crossv(e, pa2 - pa); /* = dist * (e × n) */
                const double l = lenv(cr);
                if (l <= tri_area_eps) {
                    err = "面挤出侧壁退化（边界边退化或距离过小）";
                    return false;
                }
                const V3 qn = cr / l;
                ob.add_tri(pa, pb, pb2, qn);
                ob.add_tri(pa, pb2, pa2, qn);
                if (!ob.ok) {
                    err = "extrude 输出包含非有限坐标或 UV";
                    return false;
                }
            }
        }
    }

    out = std::move(ob.mesh);
    bool closed = false;
    double volume = 0.0;
    double out_ext = 0.0;
    std::string why;
    if (!analyze_output(out, closed, volume, out_ext, why)) {
        err = "extrude 结果网格无法解析：" + why;
        return false;
    }
    if (closed) {
        if (!(volume > 1e-12 * out_ext * out_ext * out_ext)) {
            err = "extrude 结果体积退化（距离过小或几何异常）";
            return false;
        }
    } else {
        /* 单面选择应保持闭合；多面/相邻面独立挤出允许存在接缝（sides/all 与多选）。 */
        const bool allow_open = selected_count > 1 || sel == FaceSel::Sides || sel == FaceSel::All;
        if (!allow_open) {
            err = "extrude 结果不闭合：" + why + "（所选面可能相邻/非流形或边界异常）";
            return false;
        }
    }
    return true;
}

}  // namespace maque::rt::mdl
