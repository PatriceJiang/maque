/* MQM 布尔运算：add / cut / intersect（csg.js 风格 BSP，三角形 BSP CSG）。
 *
 * 约定与边界（与 model_csg.h 一致）：
 *  - 输入 MeshData 为 DSL 单位、Y-up、三角形 CCW 朝外；调用方已把部件摆到目标位置（不做平移）。
 *  - 输入必须是闭合实体：按包围盒/坐标量级缩放容差焊接位置后，每条无向边恰好被 2 个三角形共享，
 *    且相邻三角形绕序相反；不满足时返回 false 并写中文 err（"add/cut/intersect 需要闭合实体..."）。
 *  - 内部用 double 计算，平面/焊接容差按整体包围盒与坐标量级缩放；BSP 用 arena 节点 + 显式栈，
 *    并限制输入三角形数、BSP 深度、节点数与中间/输出多边形数，避免病态输入拖爆内存/时间。
 *  - 算法严格按 csg.js：splitPolygon / clipPolygons / clipTo / invert / allPolygons / build，
 *    以及 union / subtract / intersect 的固定调用次序（见 csg_boolean）。
 *  - 输出按凸多边形扇形三角化，位置与 UV 线性插值；跳过退化三角形；再用 T-junction 修复把
 *    BSP 拆分不同步造成的开放边切开补齐（输出典型情况下水密、可继续参与下一次布尔），并按
 *    焊接代表位置落点；用有符号体积校正朝向，体积为零视为空结果（cut/intersect 报错）。
 *    共面/贴合面沿用 csg.js 的 coplanar 规则（同向 coplanarFront 归前侧、反向 coplanarBack
 *    归后侧），自交/极薄/非流形输入仍可能留下数值瑕疵；本算子定位为“视觉 CSG”，不承诺
 *    Sculta 级水密 B-rep。
 *  - 无全局可变状态、无并发；同一输入的多边形/顶点/三角形顺序确定（不使用哈希表迭代序）。 */
#include "model_csg.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace maque::rt::mdl {
namespace {

/* 硬上限：输入三角形、BSP 深度/节点/中间多边形、输出三角形。 */
constexpr size_t kMaxInputTriangles = 100000;
constexpr size_t kMaxOutputTriangles = 2000000;
constexpr size_t kMaxBspPolygons = 500000;
constexpr size_t kMaxBspNodes = 500000;
constexpr size_t kMaxWorkPolygons = 8000000;
constexpr int kMaxBspDepth = 512;
constexpr int kMaxRepairPasses = 64;

/* ============================================================================
 * 基础数学（double）
 * ==========================================================================*/

struct Vec3d {
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
};

struct Vec2d {
    double u = 0.0;
    double v = 0.0;
};

inline Vec3d operator+(const Vec3d& a, const Vec3d& b) {
    return Vec3d{ a.x + b.x, a.y + b.y, a.z + b.z };
}

inline Vec3d operator-(const Vec3d& a, const Vec3d& b) {
    return Vec3d{ a.x - b.x, a.y - b.y, a.z - b.z };
}

inline Vec3d operator*(const Vec3d& a, double s) {
    return Vec3d{ a.x * s, a.y * s, a.z * s };
}

inline double dot(const Vec3d& a, const Vec3d& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

inline Vec3d cross(const Vec3d& a, const Vec3d& b) {
    return Vec3d{ a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
}

inline bool finite3(const Vec3d& v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

/* ============================================================================
 * 尺度与容差
 * ==========================================================================*/

struct ScaleInfo {
    double extent = 1.0;      /* 两输入合并包围盒的最大轴跨度（下限 1e-6） */
    double weld_tol = 1e-5;   /* 位置焊接/输出闭合检查容差 */
    double plane_eps = 1e-6;  /* BSP 平面分类容差 */
    double min_cross = 1e-12; /* 退化三角形判据：|cross| <= min_cross 视为零面积 */
};

ScaleInfo compute_scale(const MeshData& a, const MeshData& b) {
    double mn[3] = { std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity(),
                     std::numeric_limits<double>::infinity() };
    double mx[3] = { -std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity(),
                     -std::numeric_limits<double>::infinity() };
    double mag = 0.0;
    bool any = false;
    auto scan = [&](const MeshData& mesh) {
        for (const MeshData::Vertex& v : mesh.vertices) {
            if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z)) continue;
            const double p[3] = { v.x, v.y, v.z };
            for (int i = 0; i < 3; ++i) {
                mn[i] = std::min(mn[i], p[i]);
                mx[i] = std::max(mx[i], p[i]);
            }
            mag = std::max(mag, std::max({ std::fabs(p[0]), std::fabs(p[1]), std::fabs(p[2]) }));
            any = true;
        }
    };
    scan(a);
    scan(b);
    ScaleInfo s;
    if (!any) return s;
    double ext = 0.0;
    for (int i = 0; i < 3; ++i) ext = std::max(ext, mx[i] - mn[i]);
    ext = std::max(ext, 1e-6);
    /* float 坐标在该量级上的 ulp：2^(e-23)（float 尾数 24 位）。远原点的大坐标需要更宽容差。 */
    double ulp = 0.0;
    if (mag > 0.0) ulp = std::ldexp(1.0, std::ilogb(mag) - 23);
    s.extent = ext;
    s.weld_tol = std::max(1e-5 * ext, 8.0 * ulp);
    s.plane_eps = std::max(1e-6 * ext, 4.0 * ulp);
    s.min_cross = 1e-12 * ext * ext;
    return s;
}

/* ============================================================================
 * 位置焊接（网格单元哈希 + 并查集；容差内的点归为同一顶点，用于闭合性校验）
 * ==========================================================================*/

struct CellKey {
    int64_t x = 0;
    int64_t y = 0;
    int64_t z = 0;
    bool operator==(const CellKey& o) const noexcept { return x == o.x && y == o.y && z == o.z; }
};

struct CellKeyHash {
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

class PositionWelder {
public:
    explicit PositionWelder(double tol) : tol_(tol), inv_(1.0 / tol) {}

    uint32_t add(double x, double y, double z) {
        const Vec3d p{ x, y, z };
        const int64_t cx = cell_of(x);
        const int64_t cy = cell_of(y);
        const int64_t cz = cell_of(z);
        uint32_t best = kNone;
        std::vector<uint32_t> hit;
        for (int dx = -1; dx <= 1; ++dx) {
            for (int dy = -1; dy <= 1; ++dy) {
                for (int dz = -1; dz <= 1; ++dz) {
                    auto it = cells_.find(CellKey{ cx + dx, cy + dy, cz + dz });
                    if (it == cells_.end()) continue;
                    for (uint32_t id : it->second) {
                        if (id >= rep_.size()) continue;
                        const Vec3d& r = rep_[id];
                        if (std::fabs(r.x - p.x) <= tol_ && std::fabs(r.y - p.y) <= tol_ &&
                            std::fabs(r.z - p.z) <= tol_) {
                            hit.push_back(id);
                            if (best == kNone || id < best) best = id;
                        }
                    }
                }
            }
        }
        if (best == kNone) {
            const uint32_t id = static_cast<uint32_t>(rep_.size());
            rep_.push_back(p);
            parent_.push_back(id);
            cells_[CellKey{ cx, cy, cz }].push_back(id);
            return id;
        }
        for (uint32_t id : hit) {
            if (id != best) unite(best, id);
        }
        return best;
    }

    /* 所有 add 完成后再取根（并查集可能把先前的 id 合并到更小的 id）。 */
    uint32_t root(uint32_t id) {
        uint32_t r = id;
        while (parent_[r] != r) r = parent_[r];
        while (parent_[id] != r) {
            const uint32_t next = parent_[id];
            parent_[id] = r;
            id = next;
        }
        return r;
    }

    /* 焊接簇的代表坐标（该簇首次出现的点）。 */
    Vec3d representative(uint32_t id) const { return rep_[id]; }

    size_t size() const { return rep_.size(); }

private:
    static constexpr uint32_t kNone = 0xFFFFFFFFu;

    int64_t cell_of(double v) const {
        const double c = std::floor(v * inv_);
        if (c <= -9.0e18) return -9000000000000000000LL;
        if (c >= 9.0e18) return 9000000000000000000LL;
        return static_cast<int64_t>(c);
    }

    void unite(uint32_t a, uint32_t b) {
        uint32_t ra = a;
        while (parent_[ra] != ra) ra = parent_[ra];
        uint32_t rb = b;
        while (parent_[rb] != rb) rb = parent_[rb];
        if (ra == rb) return;
        if (ra < rb) {
            parent_[rb] = ra;
        } else {
            parent_[ra] = rb;
        }
    }

    double tol_ = 1e-5;
    double inv_ = 1e5;
    std::vector<Vec3d> rep_;
    std::vector<uint32_t> parent_;
    std::unordered_map<CellKey, std::vector<uint32_t>, CellKeyHash> cells_;
};

/* ============================================================================
 * 输入校验：闭合实体（焊接后每条无向边恰好 2 个三角形、绕序相反）
 * ==========================================================================*/

struct PreparedMesh {
    std::vector<uint32_t> tris; /* 保留下来的三角形顶点下标（3 个/三角形），原始绕序 */
    double volume = 0.0;        /* 输入有符号体积（按原始绕序） */
};

struct EdgeRecord {
    uint32_t tri = 0;   /* 首次出现的三角形序号（已保留三角形，0 基） */
    uint32_t count = 0; /* 共享该无向边的三角形数 */
    uint8_t dirs = 0;   /* bit0: 低->高；bit1: 高->低 */
};

const char* const kNeedSolidPrefix = "add/cut/intersect 需要闭合实体：";

bool prepare_mesh(const MeshData& mesh, const char* label, const ScaleInfo& sc, PreparedMesh& out,
                  std::string& err) {
    const size_t vcount = mesh.vertices.size();
    const size_t icount = mesh.indices.size();
    if (vcount == 0 || icount == 0) {
        err = std::string(kNeedSolidPrefix) + label + " 网格为空（没有三角形）";
        return false;
    }
    if (icount % 3 != 0) {
        err = std::string(kNeedSolidPrefix) + label + " 的索引数量不是 3 的倍数";
        return false;
    }
    for (size_t i = 0; i < vcount; ++i) {
        const MeshData::Vertex& v = mesh.vertices[i];
        if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z) || !std::isfinite(v.u) ||
            !std::isfinite(v.v)) {
            err = std::string(kNeedSolidPrefix) + label + " 含有非有限坐标/UV（NaN 或 Inf）";
            return false;
        }
    }
    for (uint32_t idx : mesh.indices) {
        if (idx >= vcount) {
            err = std::string(kNeedSolidPrefix) + label + " 的三角形索引越界";
            return false;
        }
    }

    /* 位置焊接：容差内坐标视为同一顶点（图元的面/接缝重复顶点、CSG 拆分产生的浮点噪声）。 */
    PositionWelder welder(sc.weld_tol);
    std::vector<uint32_t> wid(vcount);
    for (size_t i = 0; i < vcount; ++i) {
        const MeshData::Vertex& v = mesh.vertices[i];
        wid[i] = welder.add(v.x, v.y, v.z);
    }
    for (size_t i = 0; i < vcount; ++i) wid[i] = welder.root(wid[i]);

    const size_t tri_total = icount / 3;
    out.tris.clear();
    out.tris.reserve(icount);
    double volume = 0.0;
    const double min_cross_sq = sc.min_cross * sc.min_cross;

    auto pos_of = [&](uint32_t i) {
        const MeshData::Vertex& v = mesh.vertices[i];
        return Vec3d{ v.x, v.y, v.z };
    };

    for (size_t t = 0; t < tri_total; ++t) {
        const uint32_t ia = mesh.indices[3 * t + 0];
        const uint32_t ib = mesh.indices[3 * t + 1];
        const uint32_t ic = mesh.indices[3 * t + 2];
        const uint32_t a = wid[ia];
        const uint32_t b = wid[ib];
        const uint32_t c = wid[ic];
        if (a == b || b == c || a == c) continue; /* 焊接后退化（零面积/重复顶点）三角形丢弃 */
        const Vec3d pa = pos_of(ia);
        const Vec3d pb = pos_of(ib);
        const Vec3d pc = pos_of(ic);
        const Vec3d n = cross(pb - pa, pc - pa);
        const double l2 = dot(n, n);
        if (!(l2 > min_cross_sq)) continue; /* 零面积/近零面积三角形丢弃 */
        out.tris.push_back(ia);
        out.tris.push_back(ib);
        out.tris.push_back(ic);
        volume += dot(pa, cross(pb, pc)) / 6.0;
    }

    if (out.tris.empty()) {
        err = std::string(kNeedSolidPrefix) + label + " 没有有效三角形（全部退化）";
        return false;
    }

    /* 无向边计数 + 方向校验。按首次出现顺序报错，结果确定。 */
    std::unordered_map<uint64_t, uint32_t> slot;
    std::vector<EdgeRecord> edges;
    slot.reserve(out.tris.size());
    edges.reserve(out.tris.size());
    auto add_edge = [&](uint32_t a, uint32_t b, uint32_t tri_idx) {
        const uint32_t lo = a < b ? a : b;
        const uint32_t hi = a < b ? b : a;
        const uint64_t key = (static_cast<uint64_t>(lo) << 32) | static_cast<uint64_t>(hi);
        auto it = slot.find(key);
        uint32_t slot_idx = 0;
        if (it == slot.end()) {
            slot_idx = static_cast<uint32_t>(edges.size());
            slot.emplace(key, slot_idx);
            edges.push_back(EdgeRecord{ tri_idx, 0, 0 });
        } else {
            slot_idx = it->second;
        }
        EdgeRecord& rec = edges[slot_idx];
        ++rec.count;
        rec.dirs = static_cast<uint8_t>(rec.dirs | (a < b ? 1u : 2u));
    };

    const size_t kept_tris = out.tris.size() / 3;
    for (size_t k = 0; k < kept_tris; ++k) {
        const uint32_t a = wid[out.tris[3 * k + 0]];
        const uint32_t b = wid[out.tris[3 * k + 1]];
        const uint32_t c = wid[out.tris[3 * k + 2]];
        add_edge(a, b, static_cast<uint32_t>(k));
        add_edge(b, c, static_cast<uint32_t>(k));
        add_edge(c, a, static_cast<uint32_t>(k));
    }

    for (const EdgeRecord& rec : edges) {
        if (rec.count != 2) {
            err = std::string(kNeedSolidPrefix) + label + " 不是封闭网格：第 " + std::to_string(rec.tri + 1) +
                  " 个三角形处的一条无向边被 " + std::to_string(rec.count) +
                  " 个三角形共享（闭合实体要求每条无向边恰好被 2 个三角形共享，不能有开放边/非流形边/重复面）";
            return false;
        }
        if (rec.dirs != 3) {
            err = std::string(kNeedSolidPrefix) + label + " 的三角形绕序不一致：第 " +
                  std::to_string(rec.tri + 1) +
                  " 个三角形处的一条边被相邻三角形同向遍历（闭合实体要求法线统一朝外）";
            return false;
        }
    }

    out.volume = volume;
    return true;
}

/* ============================================================================
 * BSP 数据结构与 csg.js 算法
 * ==========================================================================*/

struct Vertex {
    Vec3d pos;
    Vec2d uv;
};

struct Plane {
    Vec3d normal{ 0.0, 0.0, 1.0 };
    double w = 0.0;
};

struct Polygon {
    std::vector<Vertex> verts;
    Plane plane;
};

bool plane_from_triangle(const Vertex& a, const Vertex& b, const Vertex& c, Plane& out) {
    const Vec3d n = cross(b.pos - a.pos, c.pos - a.pos);
    const double l2 = dot(n, n);
    if (!(l2 > 0.0) || !std::isfinite(l2)) return false;
    const double inv = 1.0 / std::sqrt(l2);
    out.normal = n * inv;
    out.w = dot(out.normal, a.pos);
    return finite3(out.normal) && std::isfinite(out.w);
}

void flip_polygon(Polygon& p) {
    std::reverse(p.verts.begin(), p.verts.end());
    p.plane.normal = Vec3d{ -p.plane.normal.x, -p.plane.normal.y, -p.plane.normal.z };
    p.plane.w = -p.plane.w;
}

/* 工作预算：BSP 中间/输出多边形总数上限（跨整次布尔运算累计）。 */
struct CsgBudget {
    size_t work = 0;
    std::string err;

    bool charge() {
        ++work;
        if (work > kMaxWorkPolygons) {
            err = "add/cut/intersect 计算量过大：BSP 中间多边形超过上限（" + std::to_string(kMaxWorkPolygons) +
                  "），输入过于复杂或包含大量共面/退化面";
            return false;
        }
        return true;
    }
};

constexpr int kCoplanar = 0;
constexpr int kFront = 1;
constexpr int kBack = 2;
constexpr int kSpanning = 3;

/* csg.js Plane.splitPolygon：
 *  - COPLANAR：与平面同向 -> coplanar_front，反向 -> coplanar_back；
 *  - FRONT / BACK：整体归一侧；
 *  - SPANNING：按顶点侧别切成 f / b 两个凸多边形，交点线性插值 pos 与 uv；子多边形复用原平面
 *    （比 csg.js 用前 3 点重算平面更稳，避免截出短边时法线抖动）。
 * 返回 false 仅表示超出工作预算（budget.err 已填）。 */
bool split_polygon(const Plane& plane, const Polygon& poly, double eps,
                   std::vector<Polygon>& coplanar_front, std::vector<Polygon>& coplanar_back,
                   std::vector<Polygon>& front, std::vector<Polygon>& back, CsgBudget& budget) {
    const Vec3d& pn = plane.normal;
    auto classify = [&](const Vec3d& p) {
        const double d = dot(pn, p) - plane.w;
        return d < -eps ? kBack : (d > eps ? kFront : kCoplanar);
    };

    int poly_class = kCoplanar;
    for (const Vertex& v : poly.verts) poly_class |= classify(v.pos);

    switch (poly_class) {
    case kCoplanar: {
        std::vector<Polygon>& target = (dot(pn, poly.plane.normal) > 0.0) ? coplanar_front : coplanar_back;
        if (!budget.charge()) return false;
        target.push_back(poly);
        return true;
    }
    case kFront:
        if (!budget.charge()) return false;
        front.push_back(poly);
        return true;
    case kBack:
        if (!budget.charge()) return false;
        back.push_back(poly);
        return true;
    default:
        break;
    }

    const size_t n = poly.verts.size();
    std::vector<Vertex> f;
    std::vector<Vertex> b;
    f.reserve(n + 2);
    b.reserve(n + 2);
    for (size_t i = 0; i < n; ++i) {
        const size_t j = (i + 1) % n;
        const Vertex& vi = poly.verts[i];
        const Vertex& vj = poly.verts[j];
        const int ti = classify(vi.pos);
        const int tj = classify(vj.pos);
        if (ti != kBack) f.push_back(vi);
        if (ti != kFront) b.push_back(vi);
        if ((ti | tj) == kSpanning) {
            const double denom = dot(pn, vj.pos - vi.pos);
            if (std::fabs(denom) > 1e-300) {
                double t = (plane.w - dot(pn, vi.pos)) / denom;
                if (t < 0.0) t = 0.0;
                if (t > 1.0) t = 1.0;
                Vertex v;
                v.pos = vi.pos + (vj.pos - vi.pos) * t;
                v.uv.u = vi.uv.u + (vj.uv.u - vi.uv.u) * t;
                v.uv.v = vi.uv.v + (vj.uv.v - vi.uv.v) * t;
                f.push_back(v);
                b.push_back(v);
            }
        }
    }
    if (f.size() >= 3) {
        if (!budget.charge()) return false;
        Polygon p;
        p.verts = std::move(f);
        p.plane = poly.plane;
        front.push_back(std::move(p));
    }
    if (b.size() >= 3) {
        if (!budget.charge()) return false;
        Polygon p;
        p.verts = std::move(b);
        p.plane = poly.plane;
        back.push_back(std::move(p));
    }
    return true;
}

struct BspNode {
    Plane plane;
    bool has_plane = false;
    std::vector<Polygon> polygons;
    int front = -1;
    int back = -1;
};

class BspTree {
public:
    explicit BspTree(double plane_eps) : eps_(plane_eps) { nodes_.emplace_back(); }

    /* Node::build（csg.js）：可在已有树上继续插入多边形。显式栈 + 深度守卫，避免深递归。 */
    bool build(std::vector<Polygon> polys, CsgBudget& budget, std::string& err) {
        struct Task {
            int node = 0;
            std::vector<Polygon> polys;
            int depth = 0;
        };
        std::vector<Task> stack;
        stack.push_back(Task{ 0, std::move(polys), 0 });
        while (!stack.empty()) {
            Task task = std::move(stack.back());
            stack.pop_back();
            if (task.polys.empty()) continue;
            if (task.depth > kMaxBspDepth) {
                err = depth_error();
                return false;
            }
            if (!nodes_[task.node].has_plane) {
                nodes_[task.node].plane = task.polys.front().plane;
                nodes_[task.node].has_plane = true;
            }
            const Plane plane = nodes_[task.node].plane;
            std::vector<Polygon> front;
            std::vector<Polygon> back;
            front.reserve(task.polys.size());
            back.reserve(task.polys.size());
            const size_t before = nodes_[task.node].polygons.size();
            for (const Polygon& p : task.polys) {
                if (!split_polygon(plane, p, eps_, nodes_[task.node].polygons, nodes_[task.node].polygons,
                                   front, back, budget)) {
                    err = budget.err;
                    return false;
                }
            }
            stored_ += nodes_[task.node].polygons.size() - before;
            if (stored_ > kMaxBspPolygons) {
                err = polygon_error();
                return false;
            }
            if (!front.empty()) {
                int child = nodes_[task.node].front;
                if (child < 0) {
                    if (nodes_.size() >= kMaxBspNodes) {
                        err = node_error();
                        return false;
                    }
                    child = static_cast<int>(nodes_.size());
                    nodes_.emplace_back();
                    nodes_[task.node].front = child;
                }
                stack.push_back(Task{ child, std::move(front), task.depth + 1 });
            }
            if (!back.empty()) {
                int child = nodes_[task.node].back;
                if (child < 0) {
                    if (nodes_.size() >= kMaxBspNodes) {
                        err = node_error();
                        return false;
                    }
                    child = static_cast<int>(nodes_.size());
                    nodes_.emplace_back();
                    nodes_[task.node].back = child;
                }
                stack.push_back(Task{ child, std::move(back), task.depth + 1 });
            }
        }
        return true;
    }

    /* Node::clipPolygons（csg.js）：保留多边形在实体外的部分（含 coplanarFront；删除 coplanarBack
     * 及后侧区域）。front 无子节点时整段保留，back 无子节点时整段丢弃。 */
    std::vector<Polygon> clip_polygons(int node_idx, std::vector<Polygon> polys, CsgBudget& budget,
                                       std::string& err, int depth) const {
        if (!budget.err.empty()) return {};
        if (node_idx < 0 || !nodes_[node_idx].has_plane) return polys;
        if (depth > kMaxBspDepth + 8) {
            err = depth_error();
            return {};
        }
        const BspNode& node = nodes_[node_idx];
        std::vector<Polygon> front;
        std::vector<Polygon> back;
        front.reserve(polys.size());
        back.reserve(polys.size());
        for (const Polygon& p : polys) {
            if (!split_polygon(node.plane, p, eps_, front, back, front, back, budget)) {
                err = budget.err;
                return {};
            }
        }
        if (node.front >= 0) front = clip_polygons(node.front, std::move(front), budget, err, depth + 1);
        if (!budget.err.empty() || !err.empty()) return {};
        if (node.back >= 0) {
            back = clip_polygons(node.back, std::move(back), budget, err, depth + 1);
        } else {
            back.clear();
        }
        if (!budget.err.empty() || !err.empty()) return {};
        if (front.empty()) return back;
        if (back.empty()) return front;
        front.insert(front.end(), std::make_move_iterator(back.begin()), std::make_move_iterator(back.end()));
        return front;
    }

    /* Node::clipTo：对树中每个节点的多边形做 clipPolygons。遍历用显式栈。 */
    bool clip_to(const BspTree& bsp, CsgBudget& budget, std::string& err) {
        std::vector<int> stack;
        stack.push_back(0);
        while (!stack.empty()) {
            const int idx = stack.back();
            stack.pop_back();
            BspNode& node = nodes_[idx];
            if (!node.polygons.empty()) {
                stored_ -= node.polygons.size();
                std::vector<Polygon> clipped = bsp.clip_polygons(0, std::move(node.polygons), budget, err, 0);
                if (!budget.err.empty() || !err.empty()) return false;
                stored_ += clipped.size();
                node.polygons = std::move(clipped);
                if (stored_ > kMaxBspPolygons) {
                    err = polygon_error();
                    return false;
                }
            }
            if (node.front >= 0) stack.push_back(node.front);
            if (node.back >= 0) stack.push_back(node.back);
        }
        return true;
    }

    /* Node::invert：翻转每个节点的平面与多边形，并交换 front/back。显式栈。 */
    void invert() {
        std::vector<int> stack;
        stack.push_back(0);
        while (!stack.empty()) {
            const int idx = stack.back();
            stack.pop_back();
            BspNode& node = nodes_[idx];
            for (Polygon& p : node.polygons) flip_polygon(p);
            if (node.has_plane) {
                node.plane.normal = Vec3d{ -node.plane.normal.x, -node.plane.normal.y, -node.plane.normal.z };
                node.plane.w = -node.plane.w;
            }
            std::swap(node.front, node.back);
            if (node.front >= 0) stack.push_back(node.front);
            if (node.back >= 0) stack.push_back(node.back);
        }
    }

    /* Node::allPolygons：先根节点多边形，再 front 子树、后 back 子树（前序；csg.js 次序）。 */
    std::vector<Polygon> all_polygons() const {
        std::vector<Polygon> out;
        std::vector<int> stack;
        stack.push_back(0);
        while (!stack.empty()) {
            const int idx = stack.back();
            stack.pop_back();
            const BspNode& node = nodes_[idx];
            out.insert(out.end(), node.polygons.begin(), node.polygons.end());
            if (node.back >= 0) stack.push_back(node.back);
            if (node.front >= 0) stack.push_back(node.front);
        }
        return out;
    }

private:
    static std::string depth_error() {
        return "add/cut/intersect BSP 深度超过上限（512），输入过于复杂或包含大量共面/退化面";
    }
    static std::string node_error() {
        return "add/cut/intersect 计算量过大：BSP 节点数超过上限（500000），输入过于复杂";
    }
    static std::string polygon_error() {
        return "add/cut/intersect 计算量过大：BSP 多边形数超过上限（500000），共面/退化输入可能造成爆炸";
    }

    double eps_ = 1e-6;
    std::vector<BspNode> nodes_;
    size_t stored_ = 0;
};

/* ============================================================================
 * MeshData <-> Polygon
 * ==========================================================================*/

std::vector<Polygon> mesh_to_polygons(const MeshData& mesh, const PreparedMesh& prep, bool flip_winding) {
    std::vector<Polygon> polys;
    polys.reserve(prep.tris.size() / 3);
    const size_t tri_count = prep.tris.size() / 3;
    for (size_t t = 0; t < tri_count; ++t) {
        uint32_t ia = prep.tris[3 * t + 0];
        uint32_t ib = prep.tris[3 * t + 1];
        uint32_t ic = prep.tris[3 * t + 2];
        if (flip_winding) std::swap(ib, ic);
        Polygon p;
        p.verts.resize(3);
        for (int k = 0; k < 3; ++k) {
            const uint32_t vi = k == 0 ? ia : (k == 1 ? ib : ic);
            const MeshData::Vertex& src = mesh.vertices[vi];
            p.verts[static_cast<size_t>(k)].pos = Vec3d{ src.x, src.y, src.z };
            p.verts[static_cast<size_t>(k)].uv = Vec2d{ src.u, src.v };
        }
        if (!plane_from_triangle(p.verts[0], p.verts[1], p.verts[2], p.plane)) continue;
        polys.push_back(std::move(p));
    }
    return polys;
}

/* 输出顶点去重键：(pos, uv) 的 5 个 float 位模式；-0.0 归一为 +0.0。
 * 只做精确位去重，顶点顺序按首次出现写出，保持确定性。 */
struct OutKey {
    std::array<uint32_t, 5> bits{};
    bool operator==(const OutKey& o) const noexcept { return bits == o.bits; }
};

struct OutKeyHash {
    size_t operator()(const OutKey& k) const noexcept {
        uint64_t h = 1469598103934665603ULL;
        for (uint32_t v : k.bits) {
            h ^= v;
            h *= 1099511628211ULL;
        }
        return static_cast<size_t>(h);
    }
};

inline uint32_t float_bits(float v) {
    if (v == 0.0F) v = 0.0F; /* 清掉 -0.0 的符号位 */
    uint32_t bits = 0;
    std::memcpy(&bits, &v, sizeof bits);
    return bits;
}

inline bool double_to_float(double d, float& f) {
    if (!std::isfinite(d)) return false;
    f = static_cast<float>(d);
    return std::isfinite(f);
}

/* 输出三角形（double pos + uv）：T-junction 修复与最终转换都在这一层完成。 */
struct OutTri {
    Vertex v[3];
    uint32_t wid[3] = { 0, 0, 0 }; /* 修复阶段：焊接后的顶点 id（插入顶点沿用已有 id） */
};

inline int64_t grid_coord(double v, double cell) {
    const double c = std::floor(v / cell);
    if (c <= -9.0e18) return -9000000000000000000LL;
    if (c >= 9.0e18) return 9000000000000000000LL;
    return static_cast<int64_t>(c);
}

/* 消除 BSP 输出里的 T-junction：BSP 对相邻面的拆分不一定同步（某面在某平面处 coplanar 提前
 * 终止，邻面继续被该平面切开），会出现“一侧边上有顶点、另一侧边完整”的开放边。这里按焊接后
 * 的顶点集合，把落在开放边内部的顶点插入该边（位置取该顶点原值、UV 沿该边线性插值），把拥有
 * 该边的三角形切开；多轮迭代直到没有可切的开放边。只修“边上有点”的开放边；真开口（丢面）
 * 与重复面/非流形边不在修复范围。返回 false 仅表示输出规模超限。 */
bool repair_t_junctions(std::vector<OutTri>& tris, const ScaleInfo& sc, std::string& err) {
    if (tris.empty()) return true;
    const double tol = sc.weld_tol;
    const double tol2 = tol * 2.0;

    PositionWelder welder(tol);
    const size_t corners = tris.size() * 3;
    std::vector<uint32_t> wid(corners);
    for (size_t i = 0; i < corners; ++i) {
        const Vec3d& p = tris[i / 3].v[i % 3].pos;
        wid[i] = welder.add(p.x, p.y, p.z);
    }
    for (size_t i = 0; i < corners; ++i) wid[i] = welder.root(wid[i]);
    for (size_t t = 0; t < tris.size(); ++t) {
        tris[t].wid[0] = wid[3 * t + 0];
        tris[t].wid[1] = wid[3 * t + 1];
        tris[t].wid[2] = wid[3 * t + 2];
    }

    const size_t weld_n = welder.size();
    std::vector<uint8_t> seen(weld_n, 0);
    std::vector<Vec3d> vpos(weld_n);
    std::vector<uint32_t> roots;
    roots.reserve(weld_n);
    for (size_t i = 0; i < corners; ++i) {
        const uint32_t r = wid[i];
        if (seen[r] == 0) {
            seen[r] = 1;
            vpos[r] = welder.representative(r);
            roots.push_back(r);
        }
    }
    /* 落点到焊接代表位置：同一焊接簇的顶点坐标完全一致，后续切边插入的顶点也取代表位置，
     * 输出自然满足“按容差焊接后每条边恰好 2 个三角形”的水密条件（位移 <= weld_tol）。 */
    for (size_t i = 0; i < corners; ++i) tris[i / 3].v[i % 3].pos = vpos[wid[i]];

    /* 顶点网格：单元 ~ extent/8，开放边按 bbox 查候选顶点（每个轴至多十来个单元）。 */
    const double cell = std::max(sc.extent / 8.0, tol * 8.0);
    std::unordered_map<CellKey, std::vector<uint32_t>, CellKeyHash> grid;
    grid.reserve(roots.size());
    for (uint32_t r : roots) {
        const Vec3d& p = vpos[r];
        grid[CellKey{ grid_coord(p.x, cell), grid_coord(p.y, cell), grid_coord(p.z, cell) }].push_back(r);
    }

    auto edge_key = [](uint32_t a, uint32_t b) -> uint64_t {
        const uint32_t lo = a < b ? a : b;
        const uint32_t hi = a < b ? b : a;
        return (static_cast<uint64_t>(lo) << 32) | static_cast<uint64_t>(hi);
    };

    for (int pass = 0; pass < kMaxRepairPasses; ++pass) {
        std::unordered_map<uint64_t, uint32_t> edge_count;
        edge_count.reserve(tris.size() * 2);
        for (size_t t = 0; t < tris.size(); ++t) {
            const uint32_t i0 = tris[t].wid[0];
            const uint32_t i1 = tris[t].wid[1];
            const uint32_t i2 = tris[t].wid[2];
            if (i0 == i1 || i1 == i2 || i0 == i2) continue;
            ++edge_count[edge_key(i0, i1)];
            ++edge_count[edge_key(i1, i2)];
            ++edge_count[edge_key(i2, i0)];
        }
        std::vector<OutTri> next;
        next.reserve(tris.size() + 64);
        bool changed = false;
        for (size_t t = 0; t < tris.size(); ++t) {
            const uint32_t ids[3] = { tris[t].wid[0], tris[t].wid[1], tris[t].wid[2] };
            bool split_done = false;
            if (!(ids[0] == ids[1] || ids[1] == ids[2] || ids[0] == ids[2])) {
                for (int e = 0; e < 3 && !split_done; ++e) {
                    const uint32_t ia = ids[e];
                    const uint32_t ib = ids[(e + 1) % 3];
                    const auto eit = edge_count.find(edge_key(ia, ib));
                    if (eit == edge_count.end() || eit->second != 1) continue; /* 只修开放边 */
                    const Vec3d pa = vpos[ia];
                    const Vec3d pb = vpos[ib];
                    const Vec3d ab = pb - pa;
                    const double len2 = dot(ab, ab);
                    if (!(len2 > tol2 * tol2)) continue;
                    const double len = std::sqrt(len2);
                    std::vector<std::pair<double, uint32_t>> hits;
                    const int64_t lo_x = grid_coord(std::min(pa.x, pb.x) - tol2, cell);
                    const int64_t hi_x = grid_coord(std::max(pa.x, pb.x) + tol2, cell);
                    const int64_t lo_y = grid_coord(std::min(pa.y, pb.y) - tol2, cell);
                    const int64_t hi_y = grid_coord(std::max(pa.y, pb.y) + tol2, cell);
                    const int64_t lo_z = grid_coord(std::min(pa.z, pb.z) - tol2, cell);
                    const int64_t hi_z = grid_coord(std::max(pa.z, pb.z) + tol2, cell);
                    for (int64_t cx = lo_x; cx <= hi_x; ++cx) {
                        for (int64_t cy = lo_y; cy <= hi_y; ++cy) {
                            for (int64_t cz = lo_z; cz <= hi_z; ++cz) {
                                const auto git = grid.find(CellKey{ cx, cy, cz });
                                if (git == grid.end()) continue;
                                for (uint32_t v : git->second) {
                                    if (v == ia || v == ib) continue;
                                    const Vec3d pv = vpos[v];
                                    const double tt = dot(pv - pa, ab) / len2;
                                    if (!(tt > 0.0 && tt < 1.0)) continue;
                                    const double along = tt * len;
                                    if (along <= tol || len - along <= tol) continue;
                                    const Vec3d d = pv - (pa + ab * tt);
                                    if (dot(d, d) > tol2 * tol2) continue;
                                    hits.emplace_back(tt, v);
                                }
                            }
                        }
                    }
                    if (hits.empty()) continue;
                    std::sort(hits.begin(), hits.end(),
                              [](const std::pair<double, uint32_t>& l, const std::pair<double, uint32_t>& r) {
                                  if (l.first != r.first) return l.first < r.first;
                                  return l.second < r.second;
                              });
                    const int e1 = (e + 1) % 3;
                    const int e2 = (e + 2) % 3;
                    const Vertex a = tris[t].v[e];
                    const Vertex b = tris[t].v[e1];
                    const Vertex c = tris[t].v[e2];
                    Vertex prev = a;
                    uint32_t prev_id = ia;
                    double last_t = 0.0;
                    for (const auto& h : hits) {
                        if (h.first - last_t < 1e-9) continue; /* 参数几乎相同的候选只取第一个 */
                        Vertex nv;
                        nv.pos = vpos[h.second];
                        nv.uv.u = a.uv.u + (b.uv.u - a.uv.u) * h.first;
                        nv.uv.v = a.uv.v + (b.uv.v - a.uv.v) * h.first;
                        OutTri nt;
                        nt.v[0] = prev;
                        nt.v[1] = nv;
                        nt.v[2] = c;
                        nt.wid[0] = prev_id;
                        nt.wid[1] = h.second;
                        nt.wid[2] = ids[e2];
                        next.push_back(nt);
                        prev = nv;
                        prev_id = h.second;
                        last_t = h.first;
                    }
                    OutTri tail;
                    tail.v[0] = prev;
                    tail.v[1] = b;
                    tail.v[2] = c;
                    tail.wid[0] = prev_id;
                    tail.wid[1] = ib;
                    tail.wid[2] = ids[e2];
                    next.push_back(tail);
                    split_done = true;
                    changed = true;
                }
            }
            if (!split_done) next.push_back(tris[t]);
        }
        tris.swap(next);
        if (!changed) break;
        if (tris.size() > kMaxOutputTriangles) {
            err = "add/cut/intersect 结果三角形过多（超过上限 2000000），输入过于复杂";
            return false;
        }
    }
    return true;
}

/* 输出多边形 -> 三角形：凸多边形以顶点 0 为中心扇形三角化，跳过零面积三角形；同时累计有符号体积。 */
bool polygons_to_triangles(const std::vector<Polygon>& polys, const ScaleInfo& sc, std::vector<OutTri>& tris,
                           double& volume, std::string& err) {
    tris.clear();
    volume = 0.0;
    const double min_cross_sq = sc.min_cross * sc.min_cross;
    for (const Polygon& poly : polys) {
        const size_t n = poly.verts.size();
        if (n < 3) continue;
        const Vertex& v0 = poly.verts[0];
        for (size_t i = 1; i + 1 < n; ++i) {
            const Vertex& v1 = poly.verts[i];
            const Vertex& v2 = poly.verts[i + 1];
            const Vec3d c = cross(v1.pos - v0.pos, v2.pos - v0.pos);
            if (!(dot(c, c) > min_cross_sq)) continue; /* 退化扇形三角形丢弃 */
            OutTri tri;
            tri.v[0] = v0;
            tri.v[1] = v1;
            tri.v[2] = v2;
            tris.push_back(tri);
            volume += dot(v0.pos, cross(v1.pos, v2.pos)) / 6.0;
            if (tris.size() > kMaxOutputTriangles) {
                err = "add/cut/intersect 结果三角形过多（超过上限 2000000），输入过于复杂";
                return false;
            }
        }
    }
    return true;
}

/* 三角形 -> MeshData：负体积翻转绕序；位置/UV 转 float；按 (pos,uv) 精确位去重；顶点/三角形顺序
 * 按首次出现写出。空结果由调用方按体积判定。 */
bool triangles_to_mesh(std::vector<OutTri>& tris, double volume, MeshData& out, std::string& err) {
    out = MeshData{};
    if (!std::isfinite(volume)) {
        err = "add/cut/intersect 结果体积不是有限数（输入坐标尺度异常）";
        return false;
    }
    if (volume < 0.0) {
        for (OutTri& t : tris) std::swap(t.v[1], t.v[2]);
    }
    std::unordered_map<OutKey, uint32_t, OutKeyHash> dedupe;
    dedupe.reserve(std::min<size_t>(tris.size() * 3 + 16, 1u << 20));
    out.vertices.reserve(std::min<size_t>(tris.size() * 2 + 8, 1u << 22));
    out.indices.reserve(tris.size() * 3);
    for (const OutTri& t : tris) {
        for (int k = 0; k < 3; ++k) {
            const Vertex& v = t.v[k];
            MeshData::Vertex mv;
            if (!double_to_float(v.pos.x, mv.x) || !double_to_float(v.pos.y, mv.y) ||
                !double_to_float(v.pos.z, mv.z) || !double_to_float(v.uv.u, mv.u) ||
                !double_to_float(v.uv.v, mv.v)) {
                err = "add/cut/intersect 结果包含非有限坐标/UV（数值溢出）";
                out = MeshData{};
                return false;
            }
            OutKey key;
            key.bits[0] = float_bits(mv.x);
            key.bits[1] = float_bits(mv.y);
            key.bits[2] = float_bits(mv.z);
            key.bits[3] = float_bits(mv.u);
            key.bits[4] = float_bits(mv.v);
            auto it = dedupe.find(key);
            uint32_t id = 0;
            if (it != dedupe.end()) {
                id = it->second;
            } else {
                if (out.vertices.size() >= 0xFFFFFFF0u) {
                    err = "add/cut/intersect 结果顶点数超过上限";
                    out = MeshData{};
                    return false;
                }
                id = static_cast<uint32_t>(out.vertices.size());
                out.vertices.push_back(mv);
                dedupe.emplace(key, id);
            }
            out.indices.push_back(id);
        }
    }
    return true;
}

/* ============================================================================
 * 布尔运算驱动
 * ==========================================================================*/

enum class CsgOp { Union, Subtract, Intersect };

std::string empty_result_message(CsgOp op) {
    switch (op) {
    case CsgOp::Union: return "add 结果为空：布尔运算没有生成有效表面";
    case CsgOp::Subtract: return "cut 结果为空：被减实体被完全切除（两个实体没有剩余体积）";
    case CsgOp::Intersect: return "intersect 结果为空：两个实体没有重叠部分";
    }
    return "add/cut/intersect 结果为空";
}

bool csg_boolean(const MeshData& a, const MeshData& b, CsgOp op, MeshData& out, std::string& err) {
    err.clear();

    /* 输入规模上限（先看三角形数，避免对超大输入做焊接/哈希）。 */
    const size_t tri_a = a.indices.size() / 3;
    const size_t tri_b = b.indices.size() / 3;
    if (tri_a > kMaxInputTriangles || tri_b > kMaxInputTriangles) {
        err = "add/cut/intersect 输入三角形过多（A=" + std::to_string(tri_a) + "，B=" + std::to_string(tri_b) +
              "；单侧上限 100000）";
        return false;
    }

    const ScaleInfo sc = compute_scale(a, b);

    PreparedMesh pa;
    PreparedMesh pb;
    if (!prepare_mesh(a, "A", sc, pa, err)) return false;
    if (!prepare_mesh(b, "B", sc, pb, err)) return false;

    /* 输入绕序整体朝内（有符号体积为负）时内部翻转，BSP 始终按“外侧为前”工作。 */
    std::vector<Polygon> polys_a = mesh_to_polygons(a, pa, pa.volume < 0.0);
    std::vector<Polygon> polys_b = mesh_to_polygons(b, pb, pb.volume < 0.0);
    if (polys_a.empty() || polys_b.empty()) {
        err = std::string(kNeedSolidPrefix) + "输入没有有效表面";
        return false;
    }

    BspTree tree_a(sc.plane_eps);
    BspTree tree_b(sc.plane_eps);
    CsgBudget budget;
    if (!tree_a.build(std::move(polys_a), budget, err)) return false;
    if (!tree_b.build(std::move(polys_b), budget, err)) return false;

    /* 固定调用次序与 csg.js 完全一致（a=左实体，b=右实体）。 */
    switch (op) {
    case CsgOp::Union:
        if (!tree_a.clip_to(tree_b, budget, err)) return false;
        if (!tree_b.clip_to(tree_a, budget, err)) return false;
        tree_b.invert();
        if (!tree_b.clip_to(tree_a, budget, err)) return false;
        tree_b.invert();
        if (!tree_a.build(tree_b.all_polygons(), budget, err)) return false;
        break;
    case CsgOp::Subtract:
        tree_a.invert();
        if (!tree_a.clip_to(tree_b, budget, err)) return false;
        if (!tree_b.clip_to(tree_a, budget, err)) return false;
        tree_b.invert();
        if (!tree_b.clip_to(tree_a, budget, err)) return false;
        tree_b.invert();
        if (!tree_a.build(tree_b.all_polygons(), budget, err)) return false;
        tree_a.invert();
        break;
    case CsgOp::Intersect:
        tree_a.invert();
        if (!tree_b.clip_to(tree_a, budget, err)) return false;
        tree_b.invert();
        if (!tree_a.clip_to(tree_b, budget, err)) return false;
        if (!tree_b.clip_to(tree_a, budget, err)) return false;
        if (!tree_a.build(tree_b.all_polygons(), budget, err)) return false;
        tree_a.invert();
        break;
    }

    std::vector<Polygon> result = tree_a.all_polygons();
    std::vector<OutTri> tris;
    double volume = 0.0;
    if (!polygons_to_triangles(result, sc, tris, volume, err)) return false;
    if (!std::isfinite(volume)) {
        err = "add/cut/intersect 结果体积不是有限数（输入坐标尺度异常）";
        return false;
    }
    /* 空结果阈值：相对整体尺度的立方；贴合/共面求交只剩零体积片时按空处理。 */
    const double empty_eps = 1e-9 * sc.extent * sc.extent * sc.extent;
    if (tris.empty() || std::fabs(volume) <= empty_eps) {
        err = empty_result_message(op);
        return false;
    }
    if (!repair_t_junctions(tris, sc, err)) return false;
    double repaired_volume = 0.0;
    for (const OutTri& t : tris) repaired_volume += dot(t.v[0].pos, cross(t.v[1].pos, t.v[2].pos)) / 6.0;
    MeshData mesh;
    if (!triangles_to_mesh(tris, repaired_volume, mesh, err)) return false;
    if (mesh.indices.empty()) {
        err = empty_result_message(op);
        return false;
    }
    out = std::move(mesh);
    return true;
}

}  // namespace

bool mesh_csg_union(const MeshData& a, const MeshData& b, MeshData& out, std::string& err) {
    MeshData result;
    if (!csg_boolean(a, b, CsgOp::Union, result, err)) {
        out = MeshData{};
        return false;
    }
    out = std::move(result);
    return true;
}

bool mesh_csg_subtract(const MeshData& a, const MeshData& b, MeshData& out, std::string& err) {
    MeshData result;
    if (!csg_boolean(a, b, CsgOp::Subtract, result, err)) {
        out = MeshData{};
        return false;
    }
    out = std::move(result);
    return true;
}

bool mesh_csg_intersect(const MeshData& a, const MeshData& b, MeshData& out, std::string& err) {
    MeshData result;
    if (!csg_boolean(a, b, CsgOp::Intersect, result, err)) {
        out = MeshData{};
        return false;
    }
    out = std::move(result);
    return true;
}

}  // namespace maque::rt::mdl
