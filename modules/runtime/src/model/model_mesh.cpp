/* MQM v1 几何构建核心（纯 CPU、无 Engine 依赖）。
 *
 * 约定（与 model_mesh.h 一致）：
 *   - Y-up、右手系；图元居中于原点，尺寸为 DSL 单位，本文件不做任何单位换算。
 *   - 绕 Y 轴的周向参数 θ 从 +Z 起转向 +X：x = r·sinθ、z = r·cosθ；接缝列在 θ=0 与
 *     θ=2π 各存一份（UV 不同），由 mesh_finalize 按位置焊接法线、再按 (pos,normal,uv) 去重。
 *   - 侧面 UV（模型单位）：u = θ·r（锥取 max(r0,r1)），v 为轴向坐标或表面弧长。
 *     圆柱/锥/管 v=y；球 v=polar_angle·r；胶囊 v 为自顶极沿表面的弧长；圆环 u=α·R、v=β·r。
 *   - 平面 UV（box 各面、柱/锥/管端盖）：以面心为原点的面内模型单位坐标（u 向右、v 向上；
 *     端盖 u=x、v=z）。与侧面一样在 mesh_finalize 中统一乘 unit_scale。
 *   - 所有图元三角形 CCW 朝外（法线 = cross(p1-p0, p2-p0)）；退化三角形在生成时跳过。
 *   - segs/rings 由调用方夹好；本文件仍做防御性上下限（segs 3..1024、rings 1..1024），
 *     非正/非有限尺寸返回空网格，保证不产生 NaN/Inf。
 */
#include "model_mesh.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace maque::rt::mdl {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr int kMaxSegs = 1024;
constexpr int kMaxRings = 1024;
/* 最终法线累计的退化阈值：|cross| <= 1e-12（单位米）视为退化三角形丢弃。 */
constexpr double kMinCrossLen = 1e-12;
/* 位置焊接网格：1e-5 米（0.01 mm）。 */
constexpr double kWeldInvCell = 100000.0;

inline bool finite_float(double v) {
    return std::isfinite(v) && std::fabs(v) <= static_cast<double>(std::numeric_limits<float>::max());
}

inline int clamp_count(int v, int lo, int hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

struct Vec3 {
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
};

inline Vec3 operator-(const Vec3& a, const Vec3& b) {
    return Vec3{ a.x - b.x, a.y - b.y, a.z - b.z };
}

inline double dot(const Vec3& a, const Vec3& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

inline Vec3 cross(const Vec3& a, const Vec3& b) {
    return Vec3{ a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
}

/* 周向（闭合）第 i/count 列的 sin/cos；接缝列 i==count 强制返回精确的 (0,1)，
 * 避免 sin(2π) 的浮点残差把接缝两列位置错开。 */
void ring_sc(int i, int count, double& s, double& c) {
    if (i >= count) {
        s = 0.0;
        c = 1.0;
        return;
    }
    const double a = (2.0 * kPi * static_cast<double>(i)) / static_cast<double>(count);
    s = std::sin(a);
    c = std::cos(a);
}

/* 球/胶囊的极角（自 +Y 极起）：两端强制精确 (0,±1)，保证极点重合。 */
void polar_sc(int j, int rings, double& s, double& c) {
    if (j <= 0) {
        s = 0.0;
        c = 1.0;
        return;
    }
    if (j >= rings) {
        s = 0.0;
        c = -1.0;
        return;
    }
    const double a = (kPi * static_cast<double>(j)) / static_cast<double>(rings);
    s = std::sin(a);
    c = std::cos(a);
}

/* 图元构建器：只写 pos+uv 与索引；自动跳过零面积三角形（极点/锥尖/内径 0 的端盖中心），
 * 并记录非有限坐标，收尾时整块丢弃（不把 NaN/Inf 泄漏给调用方）。 */
struct MeshBuilder {
    MeshData mesh;
    bool finite = true;

    void reserve(size_t verts, size_t tris) {
        mesh.vertices.reserve(verts);
        mesh.indices.reserve(tris * 3);
    }

    uint32_t add(double x, double y, double z, double u, double v) {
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
        const size_t vert_count = mesh.vertices.size();
        if (a == b || b == c || a == c || a >= vert_count || b >= vert_count || c >= vert_count) return;
        const MeshData::Vertex& va = mesh.vertices[a];
        const MeshData::Vertex& vb = mesh.vertices[b];
        const MeshData::Vertex& vc = mesh.vertices[c];
        const Vec3 pa{ va.x, va.y, va.z };
        const Vec3 pb{ vb.x, vb.y, vb.z };
        const Vec3 pc{ vc.x, vc.y, vc.z };
        const Vec3 fn = cross(pb - pa, pc - pa);
        if (!(dot(fn, fn) > 1e-30)) return;  /* 零面积（或数值上等价零）三角形 */
        mesh.indices.push_back(a);
        mesh.indices.push_back(b);
        mesh.indices.push_back(c);
    }

    void quad(uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
        tri(a, b, c);
        tri(a, c, d);
    }

    MeshData finish() {
        if (!finite) return MeshData{};
        return std::move(mesh);
    }
};

inline void transform_point(const Mat4f& xf, float x, float y, float z, float& ox, float& oy, float& oz) {
    const double dx = x;
    const double dy = y;
    const double dz = z;
    const double rx = static_cast<double>(xf.m[0]) * dx + static_cast<double>(xf.m[4]) * dy +
                      static_cast<double>(xf.m[8]) * dz + static_cast<double>(xf.m[12]);
    const double ry = static_cast<double>(xf.m[1]) * dx + static_cast<double>(xf.m[5]) * dy +
                      static_cast<double>(xf.m[9]) * dz + static_cast<double>(xf.m[13]);
    const double rz = static_cast<double>(xf.m[2]) * dx + static_cast<double>(xf.m[6]) * dy +
                      static_cast<double>(xf.m[10]) * dz + static_cast<double>(xf.m[14]);
    ox = static_cast<float>(rx);
    oy = static_cast<float>(ry);
    oz = static_cast<float>(rz);
}

/* 圆柱/圆台共用：r0 为底（-Y）半径、r1 为顶（+Y）半径；r0/r1 为 0 时该端收成尖点。
 * 侧面接缝复制（u=0 与 u=2π·u_radius），端盖为独立平面环（中心 + 一圈，不复制接缝）。 */
MeshData build_frustum(double r0, double r1, double h, int segs) {
    segs = clamp_count(segs, 3, kMaxSegs);
    const double hy = 0.5 * h;
    const double u_radius = std::max(r0, r1);
    MeshBuilder b;
    b.reserve(static_cast<size_t>(4 * (segs + 1)), static_cast<size_t>(4 * segs));

    const uint32_t side_bottom = static_cast<uint32_t>(b.mesh.vertices.size());
    for (int i = 0; i <= segs; ++i) {
        double s = 0.0;
        double c = 0.0;
        ring_sc(i, segs, s, c);
        const double u = (2.0 * kPi * static_cast<double>(i) / static_cast<double>(segs)) * u_radius;
        b.add(r0 * s, -hy, r0 * c, u, -hy);
    }
    const uint32_t side_top = static_cast<uint32_t>(b.mesh.vertices.size());
    for (int i = 0; i <= segs; ++i) {
        double s = 0.0;
        double c = 0.0;
        ring_sc(i, segs, s, c);
        const double u = (2.0 * kPi * static_cast<double>(i) / static_cast<double>(segs)) * u_radius;
        b.add(r1 * s, hy, r1 * c, u, hy);
    }
    for (int i = 0; i < segs; ++i) {
        const uint32_t a = side_bottom + static_cast<uint32_t>(i);
        const uint32_t bb = a + 1;
        const uint32_t d = side_top + static_cast<uint32_t>(i);
        const uint32_t c = d + 1;
        /* A=(θ,-Y) B=(θ+,-Y) C=(θ+,+Y) D=(θ,+Y)：CCW 朝外。尖点处自动退化掉一半。 */
        b.tri(a, bb, c);
        b.tri(a, c, d);
    }

    /* 顶盖（+Y）：中心 + 环，三角形 (center, θ, θ+)。平面 UV 取 (x,z)。 */
    if (r1 > 0.0) {
        const uint32_t center = b.add(0.0, hy, 0.0, 0.0, 0.0);
        const uint32_t ring = static_cast<uint32_t>(b.mesh.vertices.size());
        for (int i = 0; i < segs; ++i) {
            double s = 0.0;
            double c = 0.0;
            ring_sc(i, segs, s, c);
            b.add(r1 * s, hy, r1 * c, r1 * s, r1 * c);
        }
        for (int i = 0; i < segs; ++i) {
            b.tri(center, ring + static_cast<uint32_t>(i),
                  ring + static_cast<uint32_t>((i + 1) % segs));
        }
    }
    /* 底盖（-Y）：中心 + 环，三角形 (center, θ+, θ)。 */
    if (r0 > 0.0) {
        const uint32_t center = b.add(0.0, -hy, 0.0, 0.0, 0.0);
        const uint32_t ring = static_cast<uint32_t>(b.mesh.vertices.size());
        for (int i = 0; i < segs; ++i) {
            double s = 0.0;
            double c = 0.0;
            ring_sc(i, segs, s, c);
            b.add(r0 * s, -hy, r0 * c, r0 * s, r0 * c);
        }
        for (int i = 0; i < segs; ++i) {
            b.tri(center, ring + static_cast<uint32_t>((i + 1) % segs),
                  ring + static_cast<uint32_t>(i));
        }
    }
    return b.finish();
}

/* 自动平滑的最终三角形（坐标已乘 unit_scale、法线/角已按最终绕序计算）。 */
struct FinalTri {
    float pos[3][3] = {};
    float uv[3][2] = {};
    double n[3] = {};
    double angle[3] = {};
    uint32_t weld[3] = {};
};

struct WeldKey {
    int64_t x = 0;
    int64_t y = 0;
    int64_t z = 0;
    bool operator==(const WeldKey& o) const { return x == o.x && y == o.y && z == o.z; }
};

struct WeldKeyHash {
    size_t operator()(const WeldKey& k) const noexcept {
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

/* 输出顶点去重键：(pos, normal, uv) 的 8 个 float 位模式；-0.0 归一为 +0.0。
 * 只用于查找/去重，最终顶点顺序按三角形/角首次出现顺序写出，保持确定性。 */
using OutKey = std::array<uint32_t, 8>;

struct OutKeyHash {
    size_t operator()(const OutKey& k) const noexcept {
        uint64_t h = 1469598103934665603ULL;
        for (uint32_t v : k) {
            h ^= v;
            h *= 1099511628211ULL;
        }
        return static_cast<size_t>(h);
    }
};

inline uint32_t float_bits(float v) {
    if (v == 0.0F) v = 0.0F;  /* 清掉 -0.0 的符号位 */
    uint32_t bits = 0;
    std::memcpy(&bits, &v, sizeof bits);
    return bits;
}

inline int64_t quantize_weld(double p) {
    const double q = p * kWeldInvCell;
    if (q >= 9.0e18) return 9000000000000000000LL;
    if (q <= -9.0e18) return -9000000000000000000LL;
    return static_cast<int64_t>(std::llround(q));
}

struct Incident {
    uint32_t tri = 0;
    double angle = 0.0;
};

}  // namespace

/* ============================================================================
 * 矩阵（列主序，M * v；mat_mul(a,b) 先 b 后 a）
 * ==========================================================================*/

Mat4f mat_identity() {
    return Mat4f{};
}

Mat4f mat_translate(float x, float y, float z) {
    Mat4f m = Mat4f{};
    m.m[12] = x;
    m.m[13] = y;
    m.m[14] = z;
    return m;
}

Mat4f mat_rotate_deg(float rx, float ry, float rz) {
    const double dx = static_cast<double>(rx) * kPi / 180.0;
    const double dy = static_cast<double>(ry) * kPi / 180.0;
    const double dz = static_cast<double>(rz) * kPi / 180.0;
    const double sx = std::sin(dx), cx = std::cos(dx);
    const double sy = std::sin(dy), cy = std::cos(dy);
    const double sz = std::sin(dz), cz = std::cos(dz);
    /* R = Rz * Ry * Rx（行主序元素见注释；列主序写入 m[c*4+r]）。 */
    const double r00 = cz * cy;
    const double r01 = cz * sy * sx - sz * cx;
    const double r02 = cz * sy * cx + sz * sx;
    const double r10 = sz * cy;
    const double r11 = sz * sy * sx + cz * cx;
    const double r12 = sz * sy * cx - cz * sx;
    const double r20 = -sy;
    const double r21 = cy * sx;
    const double r22 = cy * cx;
    Mat4f m = Mat4f{};
    m.m[0] = static_cast<float>(r00);
    m.m[1] = static_cast<float>(r10);
    m.m[2] = static_cast<float>(r20);
    m.m[4] = static_cast<float>(r01);
    m.m[5] = static_cast<float>(r11);
    m.m[6] = static_cast<float>(r21);
    m.m[8] = static_cast<float>(r02);
    m.m[9] = static_cast<float>(r12);
    m.m[10] = static_cast<float>(r22);
    return m;
}

Mat4f mat_scale(float sx, float sy, float sz) {
    Mat4f m = Mat4f{};
    m.m[0] = sx;
    m.m[5] = sy;
    m.m[10] = sz;
    return m;
}

Mat4f mat_mul(const Mat4f& a, const Mat4f& b) {
    Mat4f r = Mat4f{};
    for (int c = 0; c < 4; ++c) {
        for (int row = 0; row < 4; ++row) {
            double sum = 0.0;
            for (int k = 0; k < 4; ++k) {
                sum += static_cast<double>(a.m[k * 4 + row]) * static_cast<double>(b.m[c * 4 + k]);
            }
            r.m[c * 4 + row] = static_cast<float>(sum);
        }
    }
    return r;
}

/* ============================================================================
 * 网格变换 / 合并 / 包围盒
 * ==========================================================================*/

void mesh_transform(MeshData& mesh, const Mat4f& xf) {
    for (MeshData::Vertex& v : mesh.vertices) {
        float ox = 0.0F;
        float oy = 0.0F;
        float oz = 0.0F;
        transform_point(xf, v.x, v.y, v.z, ox, oy, oz);
        v.x = ox;
        v.y = oy;
        v.z = oz;
    }
}

MeshData mesh_copy_transformed(const MeshData& mesh, const Mat4f& xf) {
    MeshData out = mesh;
    mesh_transform(out, xf);
    return out;
}

void mesh_append(MeshData& dst, const MeshData& src, const Mat4f& xf) {
    if (&dst == &src) {
        const MeshData copy = src;
        mesh_append(dst, copy, xf);
        return;
    }
    if (src.vertices.empty()) return;
    const uint64_t base = static_cast<uint64_t>(dst.vertices.size());
    if (base + static_cast<uint64_t>(src.vertices.size()) > 0xFFFFFFFFULL) return;  /* 索引放不下：保持原状 */
    dst.vertices.reserve(dst.vertices.size() + src.vertices.size());
    dst.indices.reserve(dst.indices.size() + src.indices.size());
    for (const MeshData::Vertex& v : src.vertices) {
        MeshData::Vertex out = v;
        transform_point(xf, v.x, v.y, v.z, out.x, out.y, out.z);
        dst.vertices.push_back(out);
    }
    const uint32_t offset = static_cast<uint32_t>(base);
    for (uint32_t idx : src.indices) dst.indices.push_back(idx + offset);
}

MeshBounds mesh_bounds(const MeshData& mesh) {
    MeshBounds b;
    bool any = false;
    for (const MeshData::Vertex& v : mesh.vertices) {
        if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z)) continue;
        const float p[3] = { v.x, v.y, v.z };
        if (!any) {
            for (int i = 0; i < 3; ++i) {
                b.min[i] = p[i];
                b.max[i] = p[i];
            }
            any = true;
            continue;
        }
        for (int i = 0; i < 3; ++i) {
            if (p[i] < b.min[i]) b.min[i] = p[i];
            if (p[i] > b.max[i]) b.max[i] = p[i];
        }
    }
    return b;
}

/* ============================================================================
 * 图元（Y-up，居中；尺寸为 DSL 单位）
 * ==========================================================================*/

MeshData mesh_box(float sx, float sy, float sz) {
    if (!std::isfinite(sx) || !std::isfinite(sy) || !std::isfinite(sz) || sx <= 0.0F || sy <= 0.0F ||
        sz <= 0.0F) {
        return MeshData{};
    }
    const double hx = 0.5 * static_cast<double>(sx);
    const double hy = 0.5 * static_cast<double>(sy);
    const double hz = 0.5 * static_cast<double>(sz);
    /* 每面 4 顶点、UV 为面内模型单位坐标（以面心为原点）；顶点序保证 CCW 朝外。
     * 面顺序与内建 cube 一致：+Z, -Z, +X, -X, +Y, -Y。 */
    struct Face {
        double p[4][3];
        double uv[4][2];
    };
    const Face faces[6] = {
        /* +Z: u=x, v=y */
        { { { -hx, -hy, hz }, { hx, -hy, hz }, { hx, hy, hz }, { -hx, hy, hz } },
          { { -hx, -hy }, { hx, -hy }, { hx, hy }, { -hx, hy } } },
        /* -Z: u=-x, v=y */
        { { { hx, -hy, -hz }, { -hx, -hy, -hz }, { -hx, hy, -hz }, { hx, hy, -hz } },
          { { -hx, -hy }, { hx, -hy }, { hx, hy }, { -hx, hy } } },
        /* +X: u=-z, v=y */
        { { { hx, -hy, hz }, { hx, -hy, -hz }, { hx, hy, -hz }, { hx, hy, hz } },
          { { -hz, -hy }, { hz, -hy }, { hz, hy }, { -hz, hy } } },
        /* -X: u=z, v=y */
        { { { -hx, -hy, -hz }, { -hx, -hy, hz }, { -hx, hy, hz }, { -hx, hy, -hz } },
          { { -hz, -hy }, { hz, -hy }, { hz, hy }, { -hz, hy } } },
        /* +Y: u=x, v=-z */
        { { { -hx, hy, hz }, { hx, hy, hz }, { hx, hy, -hz }, { -hx, hy, -hz } },
          { { -hx, -hz }, { hx, -hz }, { hx, hz }, { -hx, hz } } },
        /* -Y: u=x, v=z */
        { { { -hx, -hy, -hz }, { hx, -hy, -hz }, { hx, -hy, hz }, { -hx, -hy, hz } },
          { { -hx, -hz }, { hx, -hz }, { hx, hz }, { -hx, hz } } },
    };
    MeshBuilder b;
    b.reserve(24, 12);
    for (const Face& f : faces) {
        const uint32_t base = static_cast<uint32_t>(b.mesh.vertices.size());
        for (int i = 0; i < 4; ++i) {
            b.add(f.p[i][0], f.p[i][1], f.p[i][2], f.uv[i][0], f.uv[i][1]);
        }
        b.tri(base, base + 1, base + 2);
        b.tri(base, base + 2, base + 3);
    }
    return b.finish();
}

MeshData mesh_cyl(float r, float h, int segs) {
    if (!std::isfinite(r) || !std::isfinite(h) || r <= 0.0F || h <= 0.0F) return MeshData{};
    return build_frustum(static_cast<double>(r), static_cast<double>(r), static_cast<double>(h), segs);
}

MeshData mesh_cone(float r0, float r1, float h, int segs) {
    if (!std::isfinite(r0) || !std::isfinite(r1) || !std::isfinite(h)) return MeshData{};
    if (r0 < 0.0F || r1 < 0.0F || h <= 0.0F) return MeshData{};
    if (r0 <= 0.0F && r1 <= 0.0F) return MeshData{};
    return build_frustum(static_cast<double>(r0), static_cast<double>(r1), static_cast<double>(h), segs);
}

MeshData mesh_sphere(float r, int segs, int rings) {
    if (!std::isfinite(r) || r <= 0.0F) return MeshData{};
    segs = clamp_count(segs, 3, kMaxSegs);
    rings = clamp_count(rings, 2, kMaxRings);
    const double R = static_cast<double>(r);
    MeshBuilder b;
    b.reserve(static_cast<size_t>(segs + 1) * static_cast<size_t>(rings + 1),
              static_cast<size_t>(2 * segs * (rings - 1)));
    for (int j = 0; j <= rings; ++j) {
        double sp = 0.0;
        double cp = 0.0;
        polar_sc(j, rings, sp, cp);
        const double rr = R * sp;
        const double y = R * cp;
        const double v = (kPi * static_cast<double>(j) / static_cast<double>(rings)) * R;
        for (int i = 0; i <= segs; ++i) {
            double st = 0.0;
            double ct = 0.0;
            ring_sc(i, segs, st, ct);
            const double u = (2.0 * kPi * static_cast<double>(i) / static_cast<double>(segs)) * R;
            b.add(rr * st, y, rr * ct, u, v);
        }
    }
    const uint32_t row = static_cast<uint32_t>(segs + 1);
    for (int j = 0; j < rings; ++j) {
        for (int i = 0; i < segs; ++i) {
            const uint32_t a = static_cast<uint32_t>(j) * row + static_cast<uint32_t>(i);
            const uint32_t bb = a + 1;
            const uint32_t d = a + row;
            const uint32_t c = d + 1;
            /* 行自 +Y 极向 -Y 极、列 θ 递增：(A,D,B)/(B,D,C) 朝外；两极处各退化掉一半。 */
            b.tri(a, d, bb);
            b.tri(bb, d, c);
        }
    }
    return b.finish();
}

MeshData mesh_capsule(float r, float h, int segs, int rings) {
    if (!std::isfinite(r) || !std::isfinite(h) || r <= 0.0F || h <= 0.0F) return MeshData{};
    segs = clamp_count(segs, 3, kMaxSegs);
    rings = clamp_count(rings, 1, kMaxRings);
    const double R = static_cast<double>(r);
    const double total = static_cast<double>(h);
    /* 圆柱段长度：h<2r 时夹到 0，退化为半径 r 的球（不崩溃、不产生负高度）。 */
    const double cyl = std::max(0.0, total - 2.0 * R);
    const double hy = 0.5 * cyl;
    struct Row {
        double y;
        double rad;
        double v;
    };
    std::vector<Row> rows;
    rows.reserve(static_cast<size_t>(2 * rings + 2));
    rows.push_back(Row{ hy + R, 0.0, 0.0 });  /* 顶极：v=0 */
    for (int j = 1; j <= rings; ++j) {
        const double phi = 0.5 * kPi * static_cast<double>(j) / static_cast<double>(rings);
        rows.push_back(Row{ hy + R * std::cos(phi), R * std::sin(phi), R * phi });
    }
    const double v_eq_top = 0.5 * kPi * R;
    if (cyl > 0.0) rows.push_back(Row{ -hy, R, v_eq_top + cyl });
    for (int k = 1; k <= rings; ++k) {
        const double phi = 0.5 * kPi * static_cast<double>(k) / static_cast<double>(rings);
        rows.push_back(Row{ -hy - R * std::sin(phi), R * std::cos(phi), v_eq_top + cyl + R * phi });
    }
    const size_t band_count = rows.size() - 1;
    MeshBuilder b;
    b.reserve(rows.size() * static_cast<size_t>(segs + 1),
              static_cast<size_t>(2 * segs) * band_count);
    for (const Row& row : rows) {
        for (int i = 0; i <= segs; ++i) {
            double st = 0.0;
            double ct = 0.0;
            ring_sc(i, segs, st, ct);
            const double u = (2.0 * kPi * static_cast<double>(i) / static_cast<double>(segs)) * R;
            b.add(row.rad * st, row.y, row.rad * ct, u, row.v);
        }
    }
    const uint32_t row_n = static_cast<uint32_t>(segs + 1);
    for (size_t j = 0; j + 1 < rows.size(); ++j) {
        for (int i = 0; i < segs; ++i) {
            const uint32_t a = static_cast<uint32_t>(j) * row_n + static_cast<uint32_t>(i);
            const uint32_t bb = a + 1;
            const uint32_t d = a + row_n;
            const uint32_t c = d + 1;
            b.tri(a, d, bb);
            b.tri(bb, d, c);
        }
    }
    return b.finish();
}

MeshData mesh_torus(float major_r, float minor_r, int segs, int rings) {
    if (!std::isfinite(major_r) || !std::isfinite(minor_r) || major_r <= 0.0F || minor_r <= 0.0F) {
        return MeshData{};
    }
    segs = clamp_count(segs, 3, kMaxSegs);
    rings = clamp_count(rings, 3, kMaxRings);
    const double R = static_cast<double>(major_r);
    const double r = static_cast<double>(minor_r);
    MeshBuilder b;
    b.reserve(static_cast<size_t>(segs + 1) * static_cast<size_t>(rings + 1),
              static_cast<size_t>(2 * segs * rings));
    for (int i = 0; i <= segs; ++i) {
        double sa = 0.0;
        double ca = 0.0;
        ring_sc(i, segs, sa, ca);
        const double u = (2.0 * kPi * static_cast<double>(i) / static_cast<double>(segs)) * R;
        for (int j = 0; j <= rings; ++j) {
            double sb = 0.0;
            double cb = 0.0;
            ring_sc(j, rings, sb, cb);
            const double v = (2.0 * kPi * static_cast<double>(j) / static_cast<double>(rings)) * r;
            const double rad = R + r * cb;
            /* α（主环，自 +Z 转向 +X）· β（管截面，β=0 为外侧）：x=(R+r cosβ)sinα、y=r sinβ、z=(R+r cosβ)cosα */
            b.add(rad * sa, r * sb, rad * ca, u, v);
        }
    }
    const uint32_t row_n = static_cast<uint32_t>(rings + 1);
    for (int i = 0; i < segs; ++i) {
        for (int j = 0; j < rings; ++j) {
            const uint32_t a = static_cast<uint32_t>(i) * row_n + static_cast<uint32_t>(j);
            const uint32_t bb = a + row_n; /* α+ */
            const uint32_t c = bb + 1;     /* α+ β+ */
            const uint32_t d = a + 1;      /* β+ */
            /* (A,B,C)/(A,C,D)：cross(∂α,∂β) 即外法线（β=0 外侧、β=π/2 顶部） */
            b.tri(a, bb, c);
            b.tri(a, c, d);
        }
    }
    return b.finish();
}

MeshData mesh_pipe(float r_out, float r_in, float h, int segs) {
    if (!std::isfinite(r_out) || !std::isfinite(r_in) || !std::isfinite(h)) return MeshData{};
    if (r_out <= 0.0F || r_in < 0.0F || h <= 0.0F || r_in >= r_out) return MeshData{};
    segs = clamp_count(segs, 3, kMaxSegs);
    const double ro = static_cast<double>(r_out);
    const double ri = static_cast<double>(r_in);
    const double hy = 0.5 * static_cast<double>(h);
    const bool hollow = ri > 0.0;
    MeshBuilder b;
    b.reserve(static_cast<size_t>(4 * (segs + 1) + 4 * segs), static_cast<size_t>(8 * segs));

    /* 外壁（向外）：与圆柱侧面同绕序。u=θ·r_out、v=y。 */
    const uint32_t ob = static_cast<uint32_t>(b.mesh.vertices.size());
    for (int i = 0; i <= segs; ++i) {
        double s = 0.0;
        double c = 0.0;
        ring_sc(i, segs, s, c);
        const double u = (2.0 * kPi * static_cast<double>(i) / static_cast<double>(segs)) * ro;
        b.add(ro * s, -hy, ro * c, u, -hy);
    }
    for (int i = 0; i <= segs; ++i) {
        double s = 0.0;
        double c = 0.0;
        ring_sc(i, segs, s, c);
        const double u = (2.0 * kPi * static_cast<double>(i) / static_cast<double>(segs)) * ro;
        b.add(ro * s, hy, ro * c, u, hy);
    }
    {
        const uint32_t row = static_cast<uint32_t>(segs + 1);
        for (int i = 0; i < segs; ++i) {
            const uint32_t a = ob + static_cast<uint32_t>(i);
            const uint32_t bb = a + 1;
            const uint32_t d = ob + row + static_cast<uint32_t>(i);
            const uint32_t c = d + 1;
            b.tri(a, bb, c);
            b.tri(a, c, d);
        }
    }

    /* 内壁（朝内）：同一批位置、反向绕序。u=θ·r_in、v=y。r_in=0 时整段跳过。 */
    if (hollow) {
        const uint32_t ib = static_cast<uint32_t>(b.mesh.vertices.size());
        for (int i = 0; i <= segs; ++i) {
            double s = 0.0;
            double c = 0.0;
            ring_sc(i, segs, s, c);
            const double u = (2.0 * kPi * static_cast<double>(i) / static_cast<double>(segs)) * ri;
            b.add(ri * s, -hy, ri * c, u, -hy);
        }
        for (int i = 0; i <= segs; ++i) {
            double s = 0.0;
            double c = 0.0;
            ring_sc(i, segs, s, c);
            const double u = (2.0 * kPi * static_cast<double>(i) / static_cast<double>(segs)) * ri;
            b.add(ri * s, hy, ri * c, u, hy);
        }
        const uint32_t row = static_cast<uint32_t>(segs + 1);
        for (int i = 0; i < segs; ++i) {
            const uint32_t a = ib + static_cast<uint32_t>(i);
            const uint32_t bb = a + 1;
            const uint32_t d = ib + row + static_cast<uint32_t>(i);
            const uint32_t c = d + 1;
            b.tri(a, c, bb);
            b.tri(a, d, c);
        }
    }

    /* 顶盖（+Y）环带：quad(inner_i, outer_i, outer_i+1, inner_i+1)。
     * 平面 UV 取 (x,z)；r_in=0 时内环收成中心、另一条三角形自动退化，等价于整圆盘。 */
    {
        const uint32_t inner = static_cast<uint32_t>(b.mesh.vertices.size());
        for (int i = 0; i < segs; ++i) {
            double s = 0.0;
            double c = 0.0;
            ring_sc(i, segs, s, c);
            b.add(ri * s, hy, ri * c, ri * s, ri * c);
        }
        const uint32_t outer = static_cast<uint32_t>(b.mesh.vertices.size());
        for (int i = 0; i < segs; ++i) {
            double s = 0.0;
            double c = 0.0;
            ring_sc(i, segs, s, c);
            b.add(ro * s, hy, ro * c, ro * s, ro * c);
        }
        for (int i = 0; i < segs; ++i) {
            const uint32_t i0 = static_cast<uint32_t>(i);
            const uint32_t i1 = static_cast<uint32_t>((i + 1) % segs);
            b.quad(inner + i0, outer + i0, outer + i1, inner + i1);
        }
    }

    /* 底盖（-Y）环带：quad(inner_i, inner_i+1, outer_i+1, outer_i)。 */
    {
        const uint32_t inner = static_cast<uint32_t>(b.mesh.vertices.size());
        for (int i = 0; i < segs; ++i) {
            double s = 0.0;
            double c = 0.0;
            ring_sc(i, segs, s, c);
            b.add(ri * s, -hy, ri * c, ri * s, ri * c);
        }
        const uint32_t outer = static_cast<uint32_t>(b.mesh.vertices.size());
        for (int i = 0; i < segs; ++i) {
            double s = 0.0;
            double c = 0.0;
            ring_sc(i, segs, s, c);
            b.add(ro * s, -hy, ro * c, ro * s, ro * c);
        }
        for (int i = 0; i < segs; ++i) {
            const uint32_t i0 = static_cast<uint32_t>(i);
            const uint32_t i1 = static_cast<uint32_t>((i + 1) % segs);
            b.quad(inner + i0, inner + i1, outer + i1, outer + i0);
        }
    }
    return b.finish();
}

/* ============================================================================
 * mesh_finalize：单位换算 + 二面角自动平滑 + 48B 顶点打包
 * ==========================================================================*/

FinalMesh mesh_finalize(const MeshData& mesh, float smooth_angle_deg, float unit_scale) {
    FinalMesh out;
    /* 非法角度按 0（全平面）；unit_scale 非正/非有限按 1（避免镜像翻面或 NaN）。 */
    float smooth = smooth_angle_deg;
    if (!std::isfinite(smooth) || smooth < 0.0F || smooth > 180.0F) smooth = 0.0F;
    float scale = unit_scale;
    if (!std::isfinite(scale) || scale <= 0.0F) scale = 1.0F;
    double cos_threshold = 1.0;
    if (smooth >= 180.0F) {
        cos_threshold = -1.0;
    } else if (smooth > 0.0F) {
        cos_threshold = std::cos(static_cast<double>(smooth) * kPi / 180.0);
    }

    /* 1) 缩放位置、由最终绕序算面法线、算每个角的内角、丢弃退化/越界/非有限三角形。 */
    std::vector<FinalTri> tris;
    tris.reserve(mesh.indices.size() / 3);
    const size_t in_vertex_count = mesh.vertices.size();
    for (size_t t = 0; t + 2 < mesh.indices.size(); t += 3) {
        const uint32_t ia = mesh.indices[t];
        const uint32_t ib = mesh.indices[t + 1];
        const uint32_t ic = mesh.indices[t + 2];
        if (ia >= in_vertex_count || ib >= in_vertex_count || ic >= in_vertex_count) continue;
        const MeshData::Vertex* src[3] = { &mesh.vertices[ia], &mesh.vertices[ib], &mesh.vertices[ic] };
        FinalTri tri;
        bool ok = true;
        for (int k = 0; k < 3; ++k) {
            tri.pos[k][0] = src[k]->x * scale;
            tri.pos[k][1] = src[k]->y * scale;
            tri.pos[k][2] = src[k]->z * scale;
            if (!std::isfinite(tri.pos[k][0]) || !std::isfinite(tri.pos[k][1]) || !std::isfinite(tri.pos[k][2])) {
                ok = false;
                break;
            }
            const double u = static_cast<double>(src[k]->u) * static_cast<double>(scale);
            const double v = static_cast<double>(src[k]->v) * static_cast<double>(scale);
            tri.uv[k][0] = finite_float(u) ? static_cast<float>(u) : 0.0F;
            tri.uv[k][1] = finite_float(v) ? static_cast<float>(v) : 0.0F;
        }
        if (!ok) continue;
        const Vec3 p0{ tri.pos[0][0], tri.pos[0][1], tri.pos[0][2] };
        const Vec3 p1{ tri.pos[1][0], tri.pos[1][1], tri.pos[1][2] };
        const Vec3 p2{ tri.pos[2][0], tri.pos[2][1], tri.pos[2][2] };
        const Vec3 nrm = cross(p1 - p0, p2 - p0);
        const double len2 = dot(nrm, nrm);
        if (!(len2 > kMinCrossLen * kMinCrossLen)) continue;  /* 退化三角形 */
        const double inv_len = 1.0 / std::sqrt(len2);
        tri.n[0] = nrm.x * inv_len;
        tri.n[1] = nrm.y * inv_len;
        tri.n[2] = nrm.z * inv_len;
        if (!std::isfinite(tri.n[0]) || !std::isfinite(tri.n[1]) || !std::isfinite(tri.n[2])) continue;
        const Vec3 p[3] = { p0, p1, p2 };
        for (int k = 0; k < 3; ++k) {
            const Vec3 a = p[(k + 1) % 3] - p[k];
            const Vec3 bb = p[(k + 2) % 3] - p[k];
            const double la = std::sqrt(dot(a, a));
            const double lb = std::sqrt(dot(bb, bb));
            double c = 0.0;
            if (la > 0.0 && lb > 0.0) c = dot(a, bb) / (la * lb);
            if (c > 1.0) c = 1.0;
            if (c < -1.0) c = -1.0;
            tri.angle[k] = std::acos(c);
        }
        tris.push_back(tri);
    }

    /* 2) 按位置量化焊接（1e-5 m），建立“焊接点 → 入射面（含该点处内角和权重）”。 */
    std::unordered_map<WeldKey, uint32_t, WeldKeyHash> weld_map;
    weld_map.reserve(tris.size() * 2 + 1);
    std::vector<std::vector<Incident>> incidence;
    for (size_t ti = 0; ti < tris.size(); ++ti) {
        FinalTri& tri = tris[ti];
        for (int k = 0; k < 3; ++k) {
            const WeldKey key{ quantize_weld(tri.pos[k][0]), quantize_weld(tri.pos[k][1]),
                               quantize_weld(tri.pos[k][2]) };
            const uint32_t next_id = static_cast<uint32_t>(incidence.size());
            auto [it, inserted] = weld_map.try_emplace(key, next_id);
            if (inserted) incidence.emplace_back();
            tri.weld[k] = it->second;
        }
        for (int k = 0; k < 3; ++k) {
            bool seen = false;
            for (int j = 0; j < k; ++j) {
                if (tri.weld[j] == tri.weld[k]) {
                    seen = true;
                    break;
                }
            }
            if (seen) continue;  /* 同一面在这个焊接点只算一次（量化后两边重合的极薄三角形） */
            double weight = tri.angle[k];
            for (int j = k + 1; j < 3; ++j) {
                if (tri.weld[j] == tri.weld[k]) weight += tri.angle[j];
            }
            incidence[tri.weld[k]].push_back(Incident{ static_cast<uint32_t>(ti), weight });
        }
    }

    /* 3) 每个角：累加“与该面法线夹角不超过阈值”的入射面法线 × 该面在此角处的内角；
     *    归一化失败（零向量/非有限）回退到本面法线。角 0 只收同向面；180 全收。 */
    std::vector<std::array<float, 3>> corner_normals(tris.size() * 3);
    for (size_t ti = 0; ti < tris.size(); ++ti) {
        const FinalTri& tri = tris[ti];
        for (int k = 0; k < 3; ++k) {
            double ax = 0.0;
            double ay = 0.0;
            double az = 0.0;
            for (const Incident& inc : incidence[tri.weld[k]]) {
                const double* gn = tris[inc.tri].n;
                double d = tri.n[0] * gn[0] + tri.n[1] * gn[1] + tri.n[2] * gn[2];
                if (d > 1.0) d = 1.0;
                if (d < -1.0) d = -1.0;
                if (d >= cos_threshold) {
                    ax += gn[0] * inc.angle;
                    ay += gn[1] * inc.angle;
                    az += gn[2] * inc.angle;
                }
            }
            double nx = tri.n[0];
            double ny = tri.n[1];
            double nz = tri.n[2];
            const double acc2 = ax * ax + ay * ay + az * az;
            if (std::isfinite(acc2) && acc2 > 1e-24) {
                const double inv = 1.0 / std::sqrt(acc2);
                nx = ax * inv;
                ny = ay * inv;
                nz = az * inv;
            }
            corner_normals[ti * 3 + static_cast<size_t>(k)] = {
                static_cast<float>(nx), static_cast<float>(ny), static_cast<float>(nz)
            };
        }
    }

    /* 4) 按 (pos, normal, uv) 去重写出：pos3|normal3|tangent4|uv2（12 float）。
     *    硬边/接缝因 normal 或 uv 不同而分裂，平滑区域的共享角合并。 */
    std::unordered_map<OutKey, uint32_t, OutKeyHash> out_map;
    out_map.reserve(tris.size() * 3 + 1);
    out.vertices.reserve(tris.size() * 3 * 12);
    out.indices.reserve(tris.size() * 3);
    for (size_t ti = 0; ti < tris.size(); ++ti) {
        const FinalTri& tri = tris[ti];
        for (int k = 0; k < 3; ++k) {
            const std::array<float, 3>& n = corner_normals[ti * 3 + static_cast<size_t>(k)];
            const OutKey key{
                float_bits(tri.pos[k][0]), float_bits(tri.pos[k][1]), float_bits(tri.pos[k][2]),
                float_bits(n[0]),          float_bits(n[1]),          float_bits(n[2]),
                float_bits(tri.uv[k][0]),  float_bits(tri.uv[k][1]),
            };
            const uint32_t next_index = static_cast<uint32_t>(out.vertices.size() / 12);
            auto [it, inserted] = out_map.try_emplace(key, next_index);
            if (inserted) {
                out.vertices.insert(out.vertices.end(),
                                    { tri.pos[k][0], tri.pos[k][1], tri.pos[k][2],
                                      n[0], n[1], n[2],
                                      1.0F, 0.0F, 0.0F, 1.0F,
                                      tri.uv[k][0], tri.uv[k][1] });
            }
            out.indices.push_back(it->second);
        }
    }

    /* 5) 包围盒（缩放后，基于写出顶点）与计数。空网格保持零值。 */
    if (!out.vertices.empty()) {
        for (int a = 0; a < 3; ++a) {
            out.bounds.min[a] = out.vertices[a];
            out.bounds.max[a] = out.vertices[a];
        }
        for (size_t i = 12; i + 2 < out.vertices.size(); i += 12) {
            for (int a = 0; a < 3; ++a) {
                const float v = out.vertices[i + static_cast<size_t>(a)];
                if (v < out.bounds.min[a]) out.bounds.min[a] = v;
                if (v > out.bounds.max[a]) out.bounds.max[a] = v;
            }
        }
    }
    out.vertex_count = static_cast<uint32_t>(out.vertices.size() / 12);
    out.triangle_count = static_cast<uint32_t>(out.indices.size() / 3);
    return out;
}

}  // namespace maque::rt::mdl
