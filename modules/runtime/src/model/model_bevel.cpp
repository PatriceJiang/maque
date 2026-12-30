/* MQM bevel（等宽倒角；segs=1）。自包含的轻量多边形拓扑实现：
 *   三角汤 → 焊接 → 共面区域生长为多边形面 → 有向边界环（外环 CCW）→ 按选择器选边 →
 *   每个面内缩选中边（沿面内左侧偏移 width）→ 相邻面之间的倒角四边带 → 顶点角补片。
 *
 * 支持简单面（一个外环，不允许洞）；选择器 all / sharp / sharp:<deg> / vertical / horizontal /
 * top_rim / bottom_rim / boundary。segs>1 明确报错。生成面使用平面投影 UV。
 * 凸多面体的 vertical 选择器改走倒角平面半空间裁剪（避免未选边面的角补片缺口）；
 * 其余选择器与非凸实体的 all 走逐面内缩 + 倒角带 + 角补片。
 * 这覆盖 box/cylinder/extrude2d/revolve/gear 等常见多面体；带孔面（如 CSG 开孔后的顶面）会明确报错。 */
#include "model_topology.h"
#include "model_poly.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace maque::rt::mdl {
namespace {

constexpr double kPi = 3.14159265358979323846;

struct V3 {
    double x = 0.0, y = 0.0, z = 0.0;
};
V3 operator+(const V3& a, const V3& b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
V3 operator-(const V3& a, const V3& b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
V3 operator*(const V3& a, double s) { return { a.x * s, a.y * s, a.z * s }; }
double dot(const V3& a, const V3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
V3 cross(const V3& a, const V3& b) {
    return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
}
double len(const V3& a) { return std::sqrt(dot(a, a)); }
V3 norm(const V3& a) {
    const double l = len(a);
    return l > 1e-15 ? a * (1.0 / l) : V3{};
}

struct Face {
    std::vector<int> loop;      // 焊接顶点索引；CCW（相对 face.normal）
    V3 normal;
    V3 origin;                  // 平面上一点
    std::vector<V3> inset;      // 与 loop 同序的倒角后角点
};

struct Input {
    std::vector<V3> pos;
    std::vector<std::array<int, 3>> tris;
    double ext = 1.0;
    double min_y = 0.0, max_y = 0.0;
};

bool weld_input(const MeshData& in, Input& out, double& eps, std::string& err) {
    out = Input{};
    if (in.vertices.empty() || in.indices.empty() || in.indices.size() % 3 != 0) {
        err = "bevel：输入网格为空或索引不是 3 的倍数";
        return false;
    }
    double mn[3] = { 1e300, 1e300, 1e300 }, mx[3] = { -1e300, -1e300, -1e300 };
    for (const auto& v : in.vertices) {
        if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z)) {
            err = "bevel：输入顶点含 NaN/Inf";
            return false;
        }
        mn[0] = std::min(mn[0], (double)v.x); mx[0] = std::max(mx[0], (double)v.x);
        mn[1] = std::min(mn[1], (double)v.y); mx[1] = std::max(mx[1], (double)v.y);
        mn[2] = std::min(mn[2], (double)v.z); mx[2] = std::max(mx[2], (double)v.z);
    }
    out.ext = std::max({ mx[0] - mn[0], mx[1] - mn[1], mx[2] - mn[2], 1e-6 });
    out.min_y = mn[1];
    out.max_y = mx[1];
    eps = std::max(1e-7, out.ext * 1e-6);
    std::map<std::array<int64_t, 3>, int> ids;
    auto id_of = [&](const MeshData::Vertex& v) {
        const std::array<int64_t, 3> k{ (int64_t)std::llround(v.x / eps), (int64_t)std::llround(v.y / eps),
                                        (int64_t)std::llround(v.z / eps) };
        auto it = ids.find(k);
        if (it != ids.end()) return it->second;
        const int id = (int)out.pos.size();
        ids.emplace(k, id);
        out.pos.push_back({ v.x, v.y, v.z });
        return id;
    };
    for (size_t i = 0; i + 2 < in.indices.size(); i += 3) {
        const int a = id_of(in.vertices[in.indices[i]]);
        const int b = id_of(in.vertices[in.indices[i + 1]]);
        const int c = id_of(in.vertices[in.indices[i + 2]]);
        if (a == b || b == c || a == c) continue;
        out.tris.push_back({ a, b, c });
    }
    if (out.tris.empty()) {
        err = "bevel：输入网格没有有效三角形";
        return false;
    }
    // 闭合性：每条无向边两端三角形数必须为 2。
    std::map<std::pair<int, int>, int> und;
    for (const auto& t : out.tris) {
        for (int k = 0; k < 3; ++k) {
            int a = t[k], b = t[(k + 1) % 3];
            und[{ std::min(a, b), std::max(a, b) }]++;
        }
    }
    for (const auto& [e, n] : und) {
        if (n != 2) {
            err = "bevel：输入必须是闭合多面体（存在开放边或非流形边）";
            return false;
        }
    }
    return true;
}

bool build_faces(const Input& im, std::vector<Face>& faces, double eps, std::string& err) {
    const int nt = (int)im.tris.size();
    std::vector<V3> fn(nt);
    for (int i = 0; i < nt; ++i) {
        const auto& t = im.tris[i];
        fn[i] = cross(im.pos[t[1]] - im.pos[t[0]], im.pos[t[2]] - im.pos[t[0]]);
    }
    // 共享边 → 三角形邻接
    std::map<std::pair<int, int>, std::vector<int>> edge_tris;
    for (int i = 0; i < nt; ++i) {
        for (int k = 0; k < 3; ++k) {
            int a = im.tris[i][k], b = im.tris[i][(k + 1) % 3];
            edge_tris[{ std::min(a, b), std::max(a, b) }].push_back(i);
        }
    }
    std::vector<int> group(nt, -1);
    for (int seed = 0; seed < nt; ++seed) {
        if (group[seed] >= 0) continue;
        const V3 n0 = norm(fn[seed]);
        if (len(fn[seed]) <= 1e-18) continue;
        const double d0 = dot(n0, im.pos[im.tris[seed][0]]);
        std::vector<int> stack{ seed };
        group[seed] = (int)faces.size();
        std::vector<int> tris;
        while (!stack.empty()) {
            const int ti = stack.back();
            stack.pop_back();
            tris.push_back(ti);
            for (int k = 0; k < 3; ++k) {
                int a = im.tris[ti][k], b = im.tris[ti][(k + 1) % 3];
                auto it = edge_tris.find({ std::min(a, b), std::max(a, b) });
                if (it == edge_tris.end()) continue;
                for (int tj : it->second) {
                    if (tj == ti || group[tj] >= 0) continue;
                    const V3 nj = norm(fn[tj]);
                    if (dot(n0, nj) < 0.9999) continue;  // > ~0.8° 视为不同面片
                    if (std::fabs(dot(n0, im.pos[im.tris[tj][0]]) - d0) > 1e-4 * im.ext) continue;
                    group[tj] = (int)faces.size();
                    stack.push_back(tj);
                }
            }
        }
        // 面法线（面积加权）与有向边界
        V3 nsum{};
        for (int ti : tris) nsum = nsum + fn[ti];
        Face f;
        f.normal = norm(nsum);
        if (len(f.normal) < 0.5) {
            err = "bevel：存在退化面（面积/法线为零）";
            return false;
        }
        f.origin = im.pos[im.tris[tris[0]][0]];
        std::map<std::pair<int, int>, int> dir;
        for (int ti : tris) {
            for (int k = 0; k < 3; ++k) {
                int a = im.tris[ti][k], b = im.tris[ti][(k + 1) % 3];
                if (dir.count({ b, a })) {
                    if (--dir[{ b, a }] == 0) dir.erase({ b, a });
                } else {
                    dir[{ a, b }]++;
                }
            }
        }
        std::map<int, int> next;
        for (const auto& [e, c] : dir) {
            if (c <= 0) continue;
            if (next.count(e.first)) {
                err = "bevel：面边界分叉（非简单多边形面）";
                return false;
            }
            next[e.first] = e.second;
        }
        if (next.empty()) {
            err = "bevel：面的边界为空";
            return false;
        }
        // 沿有向边界走一圈；多于一个环 → 带孔面（本实现不支持）。
        std::vector<int> loop;
        const int start = next.begin()->first;
        int cur = start;
        for (size_t guard = 0; guard <= next.size(); ++guard) {
            loop.push_back(cur);
            auto it = next.find(cur);
            if (it == next.end()) {
                err = "bevel：面边界不闭合";
                return false;
            }
            cur = it->second;
            if (cur == start) break;
            if (loop.size() > next.size() + 1) {
                err = "bevel：面边界成环失败";
                return false;
            }
        }
        if (loop.size() != next.size()) {
            err = "bevel：面含多个边界环（带孔面暂不支持 bevel）";
            return false;
        }
        f.loop = std::move(loop);
        faces.push_back(std::move(f));
    }
    if (faces.empty()) {
        err = "bevel：未找到可处理的面";
        return false;
    }
    return true;
}

struct Basis {
    V3 u, v;
};
Basis plane_basis(const V3& n) {
    V3 ref = std::fabs(n.y) < 0.9 ? V3{ 0.0, 1.0, 0.0 } : V3{ 1.0, 0.0, 0.0 };
    Basis b;
    b.u = norm(cross(ref, n));
    if (len(b.u) < 0.5) b.u = norm(cross(V3{ 1.0, 0.0, 0.0 }, n));
    b.v = norm(cross(n, b.u));
    return b;
}
Vec2 to2(const V3& p, const Face& f, const Basis& b) {
    const V3 d = p - f.origin;
    return { (float)dot(d, b.u), (float)dot(d, b.v) };
}
V3 to3(const Vec2& p, const Face& f, const Basis& b) {
    return f.origin + b.u * (double)p.x + b.v * (double)p.y;
}

struct Sel {
    enum Kind { All, Sharp, Vertical, Horizontal, TopRim, BottomRim, Boundary } kind = All;
    double sharp_deg = 30.0;
};

bool parse_selector(const std::string& raw, Sel& s, std::string& err) {
    std::string t = raw;
    for (char& c : t) if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    if (t == "all") { s.kind = Sel::All; return true; }
    if (t == "vertical") { s.kind = Sel::Vertical; return true; }
    if (t == "horizontal") { s.kind = Sel::Horizontal; return true; }
    if (t == "top_rim") { s.kind = Sel::TopRim; return true; }
    if (t == "bottom_rim") { s.kind = Sel::BottomRim; return true; }
    if (t == "boundary") { s.kind = Sel::Boundary; return true; }
    if (t == "sharp") { s.kind = Sel::Sharp; s.sharp_deg = 30.0; return true; }
    if (t.rfind("sharp:", 0) == 0) {
        try {
            size_t used = 0;
            const double d = std::stod(t.substr(6), &used);
            if (used != t.size() - 6 || !std::isfinite(d) || d < 0.0 || d > 180.0) throw std::invalid_argument("x");
            s.kind = Sel::Sharp;
            s.sharp_deg = d;
            return true;
        } catch (...) {
            err = "bevel：sharp:<deg> 角度非法（0..180）";
            return false;
        }
    }
    err = "bevel：不支持的边选择器 '" + raw + "'（支持 all/sharp/sharp:<deg>/vertical/horizontal/top_rim/bottom_rim/boundary）";
    return false;
}

void planar_uv(const V3& p, const V3& n, float& u, float& v) {
    const double ax = std::fabs(n.x), ay = std::fabs(n.y), az = std::fabs(n.z);
    if (ay >= ax && ay >= az) { u = (float)p.x; v = (float)p.z; }
    else if (ax >= az) { u = (float)p.z; v = (float)p.y; }
    else { u = (float)p.x; v = (float)p.y; }
}

struct OutMesh {
    MeshData mesh;
    bool add_tri(V3 a, V3 b, V3 c, const V3& hint) {
        V3 n = cross(b - a, c - a);
        if (len(n) <= 1e-16) return true;
        if (dot(n, hint) < 0.0) {
            std::swap(b, c);
            n = n * -1.0;
        }
        n = norm(n);
        const V3 pts[3] = { a, b, c };
        const uint32_t base = (uint32_t)mesh.vertices.size();
        for (int i = 0; i < 3; ++i) {
            MeshData::Vertex v;
            v.x = (float)pts[i].x; v.y = (float)pts[i].y; v.z = (float)pts[i].z;
            planar_uv(pts[i], n, v.u, v.v);
            mesh.vertices.push_back(v);
        }
        mesh.indices.push_back(base); mesh.indices.push_back(base + 1); mesh.indices.push_back(base + 2);
        return true;
    }
    double volume() const {
        double v = 0.0;
        for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
            const auto& A = mesh.vertices[mesh.indices[i]];
            const auto& B = mesh.vertices[mesh.indices[i + 1]];
            const auto& C = mesh.vertices[mesh.indices[i + 2]];
            v += (double)A.x * ((double)B.y * C.z - (double)B.z * C.y) -
                 (double)A.y * ((double)B.x * C.z - (double)B.z * C.x) +
                 (double)A.z * ((double)B.x * C.y - (double)B.y * C.x);
        }
        return v / 6.0;
    }
};

bool is_convex_solid(const Input& im, const std::vector<Face>& faces, double eps) {
    for (const Face& f : faces) {
        const double d = dot(f.normal, f.origin);
        for (const V3& p : im.pos) {
            if (dot(f.normal, p) > d + eps) return false;
        }
    }
    return true;
}

V3 face_centroid(const Input& im, const Face& f) {
    V3 c{};
    if (f.loop.empty()) return c;
    for (int v : f.loop) c = c + im.pos[v];
    return c * (1.0 / (double)f.loop.size());
}

/* 凸多面体：把每个选中边的倒角平面作为半空间，依次切掉角。这是凸体倒角的精确做法
 * （顶点/面角自动裁剪，不会出现“未选边面保持原角”的补片问题）。 */
bool bevel_convex_clip(const Input& im, const std::vector<Face>& faces,
                       const std::vector<std::pair<int, int>>& edges,
                       const std::map<std::pair<int, int>, std::vector<int>>& edge_faces,
                       double width, double ext, OutMesh& outm, std::string& err) {
    struct Plane { V3 n; double c; };
    std::vector<Plane> planes;
    const double eps_cut = std::max(1e-9, ext * 1e-7);
    std::vector<std::vector<V3>> polys;
    polys.reserve(faces.size());
    for (const Face& f : faces) {
        std::vector<V3> p;
        p.reserve(f.loop.size());
        for (int v : f.loop) p.push_back(im.pos[v]);
        polys.push_back(std::move(p));
    }
    for (const auto& e : edges) {
        auto fit = edge_faces.find(e);
        if (fit == edge_faces.end() || fit->second.size() != 2) {
            err = "bevel：选中边必须恰好被两个面共享";
            return false;
        }
        const int fa = fit->second[0], fb = fit->second[1];
        const Face& A = faces[fa];
        const Face& B = faces[fb];
        const V3 P0 = im.pos[e.first];
        const V3 dir = norm(im.pos[e.second] - P0);
        if (len(dir) < 0.5) {
            err = "bevel：选中边长度为零";
            return false;
        }
        V3 tA = norm(cross(A.normal, dir));
        if (dot(tA, face_centroid(im, A) - P0) < 0.0) tA = tA * -1.0;
        V3 tB = norm(cross(B.normal, dir));
        if (dot(tB, face_centroid(im, B) - P0) < 0.0) tB = tB * -1.0;
        const V3 PA = P0 + tA * width;
        const V3 PB = P0 + tB * width;
        V3 m = norm(cross(dir, PB - PA));
        if (len(m) < 0.5) {
            err = "bevel：倒角平面退化（宽度过大或面角异常）";
            return false;
        }
        if (dot(m, A.normal + B.normal) < 0.0) m = m * -1.0;
        const double c = dot(m, PA);
        bool cuts = false;
        for (const V3& v : im.pos) {
            if (dot(m, v) > c + eps_cut) { cuts = true; break; }
        }
        if (cuts) planes.push_back({ m, c });
    }
    if (planes.empty()) {
        err = "bevel：选择器没有实际切到任何几何";
        return false;
    }
    for (const Plane& pl : planes) {
        std::vector<std::vector<V3>> next;
        std::vector<V3> cutpts;
        for (const auto& poly : polys) {
            std::vector<V3> out;
            const size_t n = poly.size();
            for (size_t i = 0; i < n; ++i) {
                const V3 P = poly[i], Q = poly[(i + 1) % n];
                const double dP = dot(pl.n, P) - pl.c;
                const double dQ = dot(pl.n, Q) - pl.c;
                if (dP <= eps_cut) out.push_back(P);
                if ((dP > eps_cut && dQ < -eps_cut) || (dP < -eps_cut && dQ > eps_cut)) {
                    const double t = dP / (dP - dQ);
                    const V3 I = P + (Q - P) * t;
                    out.push_back(I);
                    cutpts.push_back(I);
                }
            }
            if (out.size() >= 3) next.push_back(std::move(out));
        }
        // 截面：收集到的交点去重并按平面内角度排序（凸体截面为凸多边形）。
        std::vector<V3> cap;
        for (const V3& p : cutpts) {
            bool dup = false;
            for (const V3& q : cap) if (len(p - q) <= eps_cut * 4.0) { dup = true; break; }
            if (!dup) cap.push_back(p);
        }
        if (cap.size() >= 3) {
            const Basis b = plane_basis(pl.n);
            V3 cen{};
            for (const V3& p : cap) cen = cen + p;
            cen = cen * (1.0 / (double)cap.size());
            std::vector<std::pair<double, V3>> ang;
            for (const V3& p : cap) {
                const V3 d = p - cen;
                ang.push_back({ std::atan2(dot(d, b.v), dot(d, b.u)), p });
            }
            std::sort(ang.begin(), ang.end(), [](const auto& a, const auto& c) { return a.first < c.first; });
            std::vector<V3> loop;
            for (const auto& [a, p] : ang) loop.push_back(p);
            // 保证截面法线朝 +pl.n。
            V3 gn{};
            for (size_t i = 0; i < loop.size(); ++i) gn = gn + cross(loop[i] - cen, loop[(i + 1) % loop.size()] - cen);
            if (dot(gn, pl.n) < 0.0) std::reverse(loop.begin(), loop.end());
            next.push_back(std::move(loop));
        }
        polys.swap(next);
        if (polys.empty()) {
            err = "bevel：宽度过大，实体被完全切掉";
            return false;
        }
    }
    for (const auto& poly : polys) {
        if (poly.size() < 3) continue;
        V3 gn{};
        for (size_t i = 0; i < poly.size(); ++i) gn = gn + cross(poly[i] - poly[0], poly[(i + 1) % poly.size()] - poly[0]);
        if (len(gn) <= 1e-18) continue;
        const V3 n = norm(gn);
        for (size_t i = 1; i + 1 < poly.size(); ++i) outm.add_tri(poly[0], poly[i], poly[i + 1], n);
    }
    if (outm.mesh.indices.empty()) {
        err = "bevel：凸体裁剪后结果为空";
        return false;
    }
    return true;
}

}  // namespace

bool mesh_bevel(const MeshData& in, const std::string& edge_selector, float width, int segs,
                MeshData& out, std::string& err) {
    err.clear();
    out = MeshData{};
    if (segs != 1) {
        err = "bevel：segs 目前只支持 1（等宽倒角；seg>1 的圆角尚未实现）";
        return false;
    }
    if (!(width > 0.0F) || !std::isfinite(width)) {
        err = "bevel：宽度必须 > 0";
        return false;
    }
    Sel sel;
    if (!parse_selector(edge_selector, sel, err)) return false;

    Input im;
    double eps = 0.0;
    if (!weld_input(in, im, eps, err)) return false;
    std::vector<Face> faces;
    if (!build_faces(im, faces, eps, err)) return false;

    // 面邻接边表：无向边 → 相邻面。
    std::map<std::pair<int, int>, std::vector<int>> edge_faces;
    for (int fi = 0; fi < (int)faces.size(); ++fi) {
        const auto& l = faces[fi].loop;
        for (size_t i = 0; i < l.size(); ++i) {
            int a = l[i], b = l[(i + 1) % l.size()];
            edge_faces[{ std::min(a, b), std::max(a, b) }].push_back(fi);
        }
    }

    const double tol_y = std::max(1e-5, im.ext * 1e-3);
    std::map<std::pair<int, int>, bool> selected;
    std::vector<std::pair<int, int>> selected_edges;
    int selected_count = 0;
    for (const auto& [e, fs] : edge_faces) {
        const V3 pa = im.pos[e.first], pb = im.pos[e.second];
        const V3 dir = pb - pa;
        const double l = len(dir);
        bool pick = false;
        switch (sel.kind) {
            case Sel::All: pick = fs.size() == 2; break;
            case Sel::Boundary: pick = fs.size() == 1; break;
            case Sel::Vertical: pick = l > 1e-12 && std::fabs(dir.y) / l >= 0.98; break;
            case Sel::Horizontal: pick = l > 1e-12 && std::fabs(dir.y) / l <= 0.02; break;
            case Sel::TopRim: pick = pa.y >= im.max_y - tol_y && pb.y >= im.max_y - tol_y; break;
            case Sel::BottomRim: pick = pa.y <= im.min_y + tol_y && pb.y <= im.min_y + tol_y; break;
            case Sel::Sharp: {
                if (fs.size() == 2) {
                    const double c = std::clamp(dot(faces[fs[0]].normal, faces[fs[1]].normal), -1.0, 1.0);
                    const double deg = std::acos(c) * 180.0 / kPi;
                    pick = deg >= sel.sharp_deg - 1e-6;
                }
                break;
            }
        }
        if (!pick) continue;
        if (fs.size() != 2) {
            err = "bevel：选中的边必须是两个面的公共边（不能是开放边界）";
            return false;
        }
        selected[e] = true;
        selected_edges.push_back(e);
        ++selected_count;
    }
    if (selected_count == 0) {
        err = "bevel：选择器 '" + edge_selector + "' 没有匹配到任何可倒角的边";
        return false;
    }

    // 凸多面体：per-face inset 对 vertical 会在“未选边面”的角部留下未裁剪补片，
    // 因此 vertical 改用半空间裁剪；其余选择器（all/sharp/top_rim/...）用 inset 路径，
    // 它给出的倒角带宽与角补片和 Sculta 一致（box all=7.5627）。
    const bool convex = is_convex_solid(im, faces, std::max(1e-7, im.ext * 1e-6));
    if (convex && sel.kind == Sel::Vertical) {
        OutMesh cm;
        if (!bevel_convex_clip(im, faces, selected_edges, edge_faces, (double)width, im.ext, cm, err)) return false;
        for (const auto& v : cm.mesh.vertices) {
            if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z) || !std::isfinite(v.u) || !std::isfinite(v.v)) {
                err = "bevel：生成结果含 NaN/Inf";
                return false;
            }
        }
        double vol = cm.volume();
        if (!(std::fabs(vol) > 1e-12)) {
            err = "bevel：结果体积为零（宽度过大或几何退化）";
            return false;
        }
        if (vol < 0.0) {
            for (size_t i = 0; i + 2 < cm.mesh.indices.size(); i += 3)
                std::swap(cm.mesh.indices[i + 1], cm.mesh.indices[i + 2]);
        }
        out = std::move(cm.mesh);
        return true;
    }
    if (!convex && sel.kind != Sel::All) {
        err = "bevel：非凸实体的 '" + edge_selector +
              "' 选择器暂不支持（仅 all；凸多面体支持全部选择器）";
        return false;
    }

    // 逐面内缩：每条选中边向内（面内左侧）偏移 width；相邻偏移线求交得到新角点。
    for (Face& f : faces) {
        const Basis b = plane_basis(f.normal);
        const size_t n = f.loop.size();
        std::vector<Vec2> p2(n);
        for (size_t i = 0; i < n; ++i) p2[i] = to2(im.pos[f.loop[i]], f, b);
        double area0 = 0.0;
        for (size_t i = 0; i < n; ++i) {
            const Vec2& a = p2[i]; const Vec2& c = p2[(i + 1) % n];
            area0 += (double)a.x * c.y - (double)a.y * c.x;
        }
        if (std::fabs(area0) <= 1e-12) {
            err = "bevel：存在退化面";
            return false;
        }
        if (area0 < 0.0) {
            // 面环方向与法线相反（异常输入）；翻转为 CCW。
            std::reverse(f.loop.begin(), f.loop.end());
            std::reverse(p2.begin(), p2.end());
        }
        struct Line { Vec2 a, b; };
        std::vector<Line> lines(n);
        for (size_t i = 0; i < n; ++i) {
            const Vec2 A = p2[i], B = p2[(i + 1) % n];
            Vec2 e{ B.x - A.x, B.y - A.y };
            const float el = std::sqrt(e.x * e.x + e.y * e.y);
            if (el <= 1e-12F) {
                err = "bevel：面边界包含零长度边";
                return false;
            }
            Vec2 left{ -e.y / el, e.x / el };
            const bool on = selected.count({ std::min(f.loop[i], f.loop[(i + 1) % n]),
                                             std::max(f.loop[i], f.loop[(i + 1) % n]) }) > 0;
            const float d = on ? width : 0.0F;
            lines[i] = { { A.x + left.x * d, A.y + left.y * d }, { B.x + left.x * d, B.y + left.y * d } };
        }
        f.inset.resize(n);
        std::vector<Vec2> q2(n);
        for (size_t i = 0; i < n; ++i) {
            const Line& l0 = lines[(i + n - 1) % n];
            const Line& l1 = lines[i];
            const Vec2 r{ l0.b.x - l0.a.x, l0.b.y - l0.a.y };
            const Vec2 s{ l1.b.x - l1.a.x, l1.b.y - l1.a.y };
            const float den = r.x * s.y - r.y * s.x;
            Vec2 q;
            const float rl = std::sqrt(r.x * r.x + r.y * r.y);
            const float sl = std::sqrt(s.x * s.x + s.y * s.y);
            if (std::fabs(den) <= 1e-9F * std::max(1.0F, rl * sl)) {
                // 相邻边平行（共线）：直接取两边偏移后的中点；通常只发生在未选边的直线上。
                // 若两条平行线偏移量不同，直接报宽度过大/退化。
                const Vec2 off0{ l0.a.x - p2[(i + n - 1) % n].x, l0.a.y - p2[(i + n - 1) % n].y };
                const Vec2 off1{ l1.a.x - p2[i].x, l1.a.y - p2[i].y };
                if (std::fabs(off0.x - off1.x) > 1e-5F || std::fabs(off0.y - off1.y) > 1e-5F) {
                    err = "bevel：相邻共线边偏移冲突（宽度过大或轮廓退化）";
                    return false;
                }
                q = l1.a;
            } else {
                const Vec2 t{ l1.a.x - l0.a.x, l1.a.y - l0.a.y };
                const float u = (t.x * s.y - t.y * s.x) / den;
                q = { l0.a.x + r.x * u, l0.a.y + r.y * u };
            }
            q2[i] = q;
            f.inset[i] = to3(q, f, b);
        }
        // 内缩环必须保持 CCW、非退化、且不是自交爆炸（面积 > 0；triangulate 再做最终验证）。
        double area1 = 0.0;
        for (size_t i = 0; i < n; ++i) {
            const Vec2& a = q2[i]; const Vec2& c = q2[(i + 1) % n];
            area1 += (double)a.x * c.y - (double)a.y * c.x;
        }
        if (!(area1 > 1e-10 * std::max(1.0, std::fabs(area0) * 1e-6)) || area1 > std::fabs(area0) * 1.0001 + 1e-9) {
            err = "bevel：宽度过大（面内缩后翻转或退化；请减小 bevel 宽度）";
            return false;
        }
    }

    OutMesh outm;
    // 1) 面内缩多边形三角化（局部 2D）。
    for (const Face& f : faces) {
        const Basis b = plane_basis(f.normal);
        std::vector<Vec2> poly2;
        poly2.reserve(f.inset.size());
        for (const V3& p : f.inset) poly2.push_back(to2(p, f, b));
        std::vector<Vec2> pts;
        std::vector<std::array<uint32_t, 3>> tris;
        std::string perr;
        if (!triangulate_polygon(poly2, {}, pts, tris, &perr)) {
            err = "bevel：face 内缩三角化失败（宽度过大/面退化）：" + perr;
            return false;
        }
        for (const auto& t : tris) {
            const V3 a = to3(pts[t[0]], f, b), bb = to3(pts[t[1]], f, b), c = to3(pts[t[2]], f, b);
            outm.add_tri(a, bb, c, f.normal);
        }
    }

    // 2) 倒角带：选中边连接相邻两面的内缩边。
    for (const auto& [e, on] : selected) {
        if (!on) continue;
        auto fit = edge_faces.find(e);
        if (fit == edge_faces.end() || fit->second.size() != 2) continue;
        const int fa = fit->second[0], fb = fit->second[1];
        auto corner_of = [&](int fi, int vid) -> const V3* {
            const Face& f = faces[fi];
            for (size_t i = 0; i < f.loop.size(); ++i) if (f.loop[i] == vid) return &f.inset[i];
            return nullptr;
        };
        const V3* aA = corner_of(fa, e.first); const V3* bA = corner_of(fa, e.second);
        const V3* aB = corner_of(fb, e.first); const V3* bB = corner_of(fb, e.second);
        if (!aA || !bA || !aB || !bB) {
            err = "bevel：内部错误（边的面角点缺失）";
            return false;
        }
        const V3 hint = norm(faces[fa].normal + faces[fb].normal);
        // 四边形 aA-bA-bB-aB；拆两个三角，方向由 hint 校正。
        outm.add_tri(*aA, *bA, *bB, hint);
        outm.add_tri(*aA, *bB, *aB, hint);
    }

    // 3) 顶点角补片：收集每个原始顶点在相邻面内缩后的角点，沿顶点法线排序成多边形。
    std::map<int, std::vector<const V3*>> corner_by_vertex;
    std::map<int, V3> normal_sum;
    for (const Face& f : faces) {
        for (size_t i = 0; i < f.loop.size(); ++i) {
            const int v = f.loop[i];
            corner_by_vertex[v].push_back(&f.inset[i]);
            normal_sum[v] = normal_sum[v] + f.normal;
        }
    }
    for (const auto& [v, pts] : corner_by_vertex) {
        const V3 n = norm(normal_sum[v]);
        if (len(n) < 0.5) continue;
        std::vector<V3> uniq;
        for (const V3* p : pts) {
            bool dup = false;
            for (const V3& q : uniq) if (len(*p - q) <= 1e-7 * im.ext) { dup = true; break; }
            if (!dup) uniq.push_back(*p);
        }
        if (uniq.size() < 3) continue;
        const Basis b = plane_basis(n);
        const V3 base = im.pos[v];
        std::vector<std::pair<double, V3>> ang;
        bool has_base = false;
        for (const V3& p : uniq) {
            const V3 d = p - base;
            if (len(d) <= 1e-7 * im.ext) {
                has_base = true;
                continue;
            }
            const double x = dot(d, b.u), y = dot(d, b.v);
            if (x * x + y * y <= 1e-18) continue;
            ang.push_back({ std::atan2(y, x), p });
        }
        if (ang.size() + (has_base ? 1 : 0) < 3) continue;
        std::sort(ang.begin(), ang.end(), [](const auto& a, const auto& c) { return a.first < c.first; });
        std::vector<V3> poly;
        // 若某个相邻面没有选中边，它的内缩角点就是原始顶点；把它放在环首。
        // 对三角补片（valence 3，box 竖边倒角的典型情况）这样就是正确的环序；
        // 更高 valence 且含未选边面的角补片可能会略偏，但方向由法线校正。
        if (has_base) poly.push_back(base);
        for (const auto& [a, p] : ang) poly.push_back(p);
        // 保证多边形法线与 n 同向；再按扇形三角化。
        V3 gn{};
        for (size_t i = 0; i < poly.size(); ++i) gn = gn + cross(poly[i] - base, poly[(i + 1) % poly.size()] - base);
        if (dot(gn, n) < 0.0) std::reverse(poly.begin(), poly.end());
        for (size_t i = 1; i + 1 < poly.size(); ++i) outm.add_tri(poly[0], poly[i], poly[i + 1], n);
    }

    if (outm.mesh.indices.empty()) {
        err = "bevel：生成结果为空";
        return false;
    }
    for (const auto& v : outm.mesh.vertices) {
        if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z) || !std::isfinite(v.u) || !std::isfinite(v.v)) {
            err = "bevel：生成结果含 NaN/Inf";
            return false;
        }
    }
    double vol = outm.volume();
    if (!(std::fabs(vol) > 1e-12)) {
        err = "bevel：结果体积为零（宽度过大或几何退化）";
        return false;
    }
    if (vol < 0.0) {
        for (size_t i = 0; i + 2 < outm.mesh.indices.size(); i += 3)
            std::swap(outm.mesh.indices[i + 1], outm.mesh.indices[i + 2]);
    }
    out = std::move(outm.mesh);
    return true;
}

}  // namespace maque::rt::mdl
