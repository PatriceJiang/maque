/* MQM 几何算子单测：mirror/align/on、extrude2d/revolve/gear、loft/sweep、
 * CSG（add/cut/intersect）、bevel/shell/extrude(faces)。全链路走 DSL → ModelAsset。 */
#include "model/model_dsl.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace maque::rt::mdl;

static int g_fail = 0;
#define CHECK(cond, msg)                                                                         \
    do {                                                                                         \
        if (!(cond)) {                                                                           \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, msg);                            \
            ++g_fail;                                                                            \
        }                                                                                        \
    } while (0)

static ModelAsset compile_ok(const std::string& src, const std::string& params = "") {
    CompileOptions opts;
    opts.name = "geo";
    opts.params_json = params;
    ModelAsset asset;
    CompileError err;
    if (!compile_model(src, opts, asset, err)) {
        std::printf("unexpected compile error %d:%d: %s\n", err.line, err.column, err.message.c_str());
        ++g_fail;
    }
    return asset;
}

static CompileError compile_err(const std::string& src, const std::string& params = "") {
    CompileOptions opts;
    opts.name = "geo";
    opts.params_json = params;
    ModelAsset asset;
    CompileError err;
    if (compile_model(src, opts, asset, err)) {
        std::printf("expected compile failure but succeeded\n");
        ++g_fail;
    }
    return err;
}

static bool near(double a, double b, double eps = 1e-3) { return std::fabs(a - b) <= eps; }
static bool nearf(float a, float b, float eps = 1e-3F) { return std::fabs(a - b) <= eps; }

static const Part* find_part(const ModelAsset& m, const std::string& name) {
    for (const Part& p : m.parts) if (p.name == name) return &p;
    return nullptr;
}

static double triangle_volume(const Part& p) {
    double v = 0.0;
    for (size_t i = 0; i + 2 < p.indices.size(); i += 3) {
        const uint32_t ia = p.indices[i], ib = p.indices[i + 1], ic = p.indices[i + 2];
        const float* a = &p.vertices[(size_t)ia * 12];
        const float* b = &p.vertices[(size_t)ib * 12];
        const float* c = &p.vertices[(size_t)ic * 12];
        v += (double)a[0] * ((double)b[1] * c[2] - (double)b[2] * c[1]) -
             (double)a[1] * ((double)b[0] * c[2] - (double)b[2] * c[0]) +
             (double)a[2] * ((double)b[0] * c[1] - (double)b[1] * c[0]);
    }
    return v / 6.0;
}

static bool finite_part(const Part& p) {
    if (p.vertices.empty() || p.indices.empty()) return false;
    for (float f : p.vertices) if (!std::isfinite(f)) return false;
    for (uint32_t i : p.indices) if ((size_t)i * 12 >= p.vertices.size()) return false;
    return true;
}

/* 关闭性检查（按位置焊接）：每条无向边恰好出现两次，且方向相反。 */
static bool closed_edges(const Part& p) {
    struct Key {
        int64_t a, b;
        bool operator<(const Key& o) const { return a != o.a ? a < o.a : b < o.b; }
    };
    auto key_of = [](const float* v) {
        // 量化到 1e-4（DSL 单位）后排序；这里只需稳定 ID，用 (x,y,z) 字符串过重，直接 3 个量化坐标哈希。
        auto q = [](float x) { return (int64_t)std::llround((double)x * 10000.0); };
        return std::array<int64_t, 3>{ q(v[0]), q(v[1]), q(v[2]) };
    };
    std::map<std::array<int64_t, 3>, int> ids;
    auto id_of = [&](const float* v) {
        auto k = key_of(v);
        auto it = ids.find(k);
        if (it != ids.end()) return it->second;
        const int id = (int)ids.size();
        ids.emplace(k, id);
        return id;
    };
    std::map<std::pair<int, int>, int> edges;
    for (size_t i = 0; i + 2 < p.indices.size(); i += 3) {
        const int a = id_of(&p.vertices[(size_t)p.indices[i] * 12]);
        const int b = id_of(&p.vertices[(size_t)p.indices[i + 1] * 12]);
        const int c = id_of(&p.vertices[(size_t)p.indices[i + 2] * 12]);
        for (auto [u, v] : { std::pair{ a, b }, std::pair{ b, c }, std::pair{ c, a } }) {
            if (u == v) return false;
            edges[{ std::min(u, v), std::max(u, v) }] += (u < v ? 1 : -1);
        }
    }
    for (const auto& [e, dir] : edges) if (dir != 0) return false;  // 每条边一正一反
    // 还需确保每个无向边确实出现 2 次（上面的净方向为 0 已隐含成对，防重复同向）。
    std::map<std::pair<int, int>, int> counts;
    for (size_t i = 0; i + 2 < p.indices.size(); i += 3) {
        const int a = id_of(&p.vertices[(size_t)p.indices[i] * 12]);
        const int b = id_of(&p.vertices[(size_t)p.indices[i + 1] * 12]);
        const int c = id_of(&p.vertices[(size_t)p.indices[i + 2] * 12]);
        for (auto [u, v] : { std::pair{ a, b }, std::pair{ b, c }, std::pair{ c, a } }) {
            counts[{ std::min(u, v), std::max(u, v) }]++;
        }
    }
    for (const auto& [e, n] : counts) if (n != 2) return false;
    return true;
}

static void check_solid(const ModelAsset& m, const char* label, const char* part_name = nullptr) {
    CHECK(m.parts.size() >= 1, label);
    const Part* p = part_name ? find_part(m, part_name) : (m.parts.empty() ? nullptr : &m.parts[0]);
    CHECK(p != nullptr, label);
    if (!p) return;
    CHECK(finite_part(*p), label);
    const double vol = triangle_volume(*p);
    CHECK(vol > 0.0, label);
    CHECK(closed_edges(*p), label);
}

static void test_mirror_align_on(void) {
    ModelAsset n = compile_ok(
        "version 1\n"
        "mat(\"a\", color=\"#ffffff\")\nmat(\"b\", color=\"#ffffff\")\nmat(\"c\", color=\"#ffffff\")\n"
        "mat(\"d\", color=\"#ffffff\")\nmat(\"e\", color=\"#ffffff\")\n"
        "a = box(1, 1, 1) | move(2, 0, 0) | mirror(x) | mat(\"a\")\n"
        "b = box(2, 1, 1) | align(x, min, 0) | mat(\"b\")\n"
        "c = box(2, 1, 1) | align(y, center, 5) | mat(\"c\")\n"
        "d = box(2, 1, 1) | align(z, max, 10) | mat(\"d\")\n"
        "e = box(1, 2, 1) | align_z0(3) | mat(\"e\")\n");
    const Part* a = find_part(n, "a");
    const Part* b = find_part(n, "b");
    const Part* c = find_part(n, "c");
    const Part* d = find_part(n, "d");
    const Part* e = find_part(n, "e");
    CHECK(a && b && c && d && e, "mirror/align parts");
    if (a) {
        CHECK(nearf(a->bounds_min[0], -2.5F) && nearf(a->bounds_max[0], -1.5F), "mirror x bounds");
        CHECK(nearf(a->bounds_min[1], -0.5F) && nearf(a->bounds_max[1], 0.5F), "mirror y bounds");
        CHECK(near(triangle_volume(*a), 1.0, 1e-4), "mirror volume positive");
    }
    if (b) CHECK(nearf(b->bounds_min[0], 0.0F) && nearf(b->bounds_max[0], 2.0F), "align x min");
    if (c) CHECK(nearf(c->bounds_min[1], 4.5F) && nearf(c->bounds_max[1], 5.5F), "align y center");
    if (d) CHECK(nearf(d->bounds_min[2], 9.0F) && nearf(d->bounds_max[2], 10.0F), "align z max");
    if (e) CHECK(nearf(e->bounds_min[1], 3.0F) && nearf(e->bounds_max[1], 5.0F), "align_z0");

    ModelAsset o = compile_ok(
        "version 1\n"
        "mat(\"base\", color=\"#ffffff\")\nmat(\"top\", color=\"#ffffff\")\n"
        "base = box(2, 1, 2, y0=0) | mat(\"base\")\n"
        "top = box(1, 1, 1) | on(base, gap=0.25) | mat(\"top\")\n");
    const Part* base = find_part(o, "base");
    const Part* top = find_part(o, "top");
    CHECK(base && top, "on parts");
    if (base && top) {
        CHECK(nearf(base->bounds_min[1], 0.0F) && nearf(base->bounds_max[1], 1.0F), "on base bounds");
        CHECK(nearf(top->bounds_min[1], 1.25F) && nearf(top->bounds_max[1], 2.25F), "on top bounds");
        CHECK(nearf(top->bounds_min[0], -0.5F) && nearf(top->bounds_min[2], -0.5F), "on keeps x/z");
    }
}

static void test_extrude2d(void) {
    // 2x2 square, 0..2 on Z => volume 8
    ModelAsset m = compile_ok(
        "version 1\n"
        "a = extrude2d([(-1,-1),(1,-1),(1,1),(-1,1)], 0, 2, plane=\"xy\")\n");
    check_solid(m, "extrude2d square");
    if (!m.parts.empty()) {
        const Part& p = m.parts[0];
        CHECK(near(triangle_volume(p), 8.0, 1e-3), "extrude2d square volume");
        CHECK(nearf(p.bounds_min[2], 0.0F) && nearf(p.bounds_max[2], 2.0F), "extrude2d Z bounds");
        CHECK(nearf(p.bounds_min[0], -1.0F) && nearf(p.bounds_max[0], 1.0F), "extrude2d X bounds");
    }

    // 4x4 with 2x2 hole, height 1 => (16-4)*1 = 12
    ModelAsset h = compile_ok(
        "version 1\n"
        "a = extrude2d([(-2,-2),(2,-2),(2,2),(-2,2)], 0, 1, holes=[[(-1,-1),(-1,1),(1,1),(1,-1)]], plane=\"xz\")\n");
    check_solid(h, "extrude2d hole");
    if (!h.parts.empty()) {
        CHECK(near(triangle_volume(h.parts[0]), 12.0, 1e-2), "extrude2d hole volume");
        CHECK(nearf(h.parts[0].bounds_min[1], 0.0F) && nearf(h.parts[0].bounds_max[1], 1.0F), "extrude2d xz Y bounds");
    }

    // concave L: area 5, height 2 => 10
    ModelAsset l = compile_ok(
        "version 1\n"
        "a = extrude2d([(0,0),(3,0),(3,1),(1,1),(1,3),(0,3)], 0, 2)\n");
    check_solid(l, "extrude2d L");
    if (!l.parts.empty()) CHECK(near(triangle_volume(l.parts[0]), 10.0, 1e-2), "extrude2d L volume");

    // one-distance shorthand (d0=0)
    ModelAsset s = compile_ok("version 1\na = extrude2d([(0,0),(1,0),(1,1),(0,1)], 2, plane=\"yz\")\n");
    check_solid(s, "extrude2d shorthand");
    if (!s.parts.empty()) {
        CHECK(near(triangle_volume(s.parts[0]), 2.0, 1e-3), "extrude2d yz volume");
        CHECK(nearf(s.parts[0].bounds_min[0], 0.0F) && nearf(s.parts[0].bounds_max[0], 2.0F), "extrude2d yz X bounds");
    }
}

static void test_revolve(void) {
    // solid cylinder from open profile, radius 1, height 1, 24 segs
    ModelAsset m = compile_ok(
        "version 1\n"
        "a = revolve([(0,0),(1,0),(1,1),(0,1)], segs=24)\n");
    check_solid(m, "revolve solid");
    const double poly_area24 = 0.5 * 24.0 * std::sin(2.0 * 3.14159265358979323846 / 24.0);
    if (!m.parts.empty()) {
        CHECK(near(triangle_volume(m.parts[0]), poly_area24, 0.02), "revolve solid volume");
        CHECK(nearf(m.parts[0].bounds_min[1], 0.0F) && nearf(m.parts[0].bounds_max[1], 1.0F), "revolve Y bounds");
        CHECK(nearf(m.parts[0].bounds_max[0], 1.0F, 0.01F), "revolve radius");
    }

    // hollow ring (closed profile repeated first): (R^2-r^2)*h
    ModelAsset ring = compile_ok(
        "version 1\n"
        "a = revolve([(1,0),(2,0),(2,1),(1,1),(1,0)], segs=32)\n");
    check_solid(ring, "revolve ring");
    const double poly_area32 = 0.5 * 32.0 * std::sin(2.0 * 3.14159265358979323846 / 32.0);
    if (!ring.parts.empty()) {
        CHECK(near(triangle_volume(ring.parts[0]), poly_area32 * 3.0, 0.05), "revolve ring volume");
        CHECK(nearf(ring.parts[0].bounds_max[0], 2.0F, 0.02F), "revolve ring radius");
    }
}

static void test_gear(void) {
    ModelAsset m = compile_ok(
        "version 1\n"
        "g = gear(12, module=0.2, h=0.4, pressure_angle=20, bore=0.1)\n");
    check_solid(m, "gear");
    if (!m.parts.empty()) {
        const Part& p = m.parts[0];
        const double vol = triangle_volume(p);
        CHECK(vol > 1.0 && vol < 2.6, "gear volume range");
        CHECK(p.bounds_max[0] > 1.30F && p.bounds_max[0] < 1.45F, "gear tip radius");
        CHECK(nearf(p.bounds_min[1], -0.2F) && nearf(p.bounds_max[1], 0.2F), "gear height centered");
        CHECK(nearf(p.bounds_max[2], 1.4F, 0.15F), "gear z radius");
    }
    // y0 + at via primitive options
    ModelAsset y0 = compile_ok("version 1\ng = gear(8, module=0.2, h=0.2, bore=0.05, y0=1.0)\n");
    if (!y0.parts.empty()) CHECK(nearf(y0.parts[0].bounds_min[1], 1.0F, 1e-4F), "gear y0");
}

static void test_loft(void) {
    // square to square pyramid frustum: V = h/3*(A1+A2+sqrt(A1A2)) = 2/3*(4+1+2) = 14/3
    ModelAsset m = compile_ok(
        "version 1\n"
        "a = loft([(0, [(-1,-1),(1,-1),(1,1),(-1,1)]), (2, [(-0.5,-0.5),(0.5,-0.5),(0.5,0.5),(-0.5,0.5)])])\n");
    check_solid(m, "loft frustum");
    if (!m.parts.empty()) {
        CHECK(near(triangle_volume(m.parts[0]), 14.0 / 3.0, 0.02), "loft frustum volume");
        CHECK(nearf(m.parts[0].bounds_min[1], 0.0F) && nearf(m.parts[0].bounds_max[1], 2.0F), "loft Y bounds");
        CHECK(nearf(m.parts[0].bounds_min[0], -1.0F) && nearf(m.parts[0].bounds_max[0], 1.0F), "loft X bounds");
    }

    // mismatched counts -> resample to segs
    const char* ring8 = "[(0.8,0),(0.5657,0.5657),(0,0.8),(-0.5657,0.5657),(-0.8,0),(-0.5657,-0.5657),(0,-0.8),(0.5657,-0.5657)]";
    const std::string resample_src = std::string("version 1\na = loft([(0, [(-1,-1),(1,-1),(1,1),(-1,1)]), (2, ") +
                                         ring8 + ")], segs=16)\n";
    ModelAsset r = compile_ok(resample_src);
    check_solid(r, "loft resampled");
    if (!r.parts.empty()) {
        CHECK(triangle_volume(r.parts[0]) > 0.0, "loft resampled volume");
        CHECK(nearf(r.parts[0].bounds_max[1], 2.0F), "loft resampled Y");
    }
    CHECK(!compile_err("version 1\na = loft([(0, [(-1,-1),(1,-1),(1,1),(-1,1)]), (2, [(-0.6,0),(0,0.6),(0,-0.6)])], exact=true)\n")
               .message.empty(),
          "loft exact mismatch error");
}

static void test_sweep(void) {
    // 16-gon profile radius 0.5 along +Y 0..2 => prism volume
    const double poly16 = 0.5 * 16.0 * std::sin(2.0 * 3.14159265358979323846 / 16.0);
    ModelAsset m = compile_ok(
        "version 1\n"
        "a = sweep([(0.5,0),(0.4619,0.1913),(0.3536,0.3536),(0.1913,0.4619),(0,0.5),(-0.1913,0.4619),(-0.3536,0.3536),(-0.4619,0.1913),(-0.5,0),(-0.4619,-0.1913),(-0.3536,-0.3536),(-0.1913,-0.4619),(0,-0.5),(0.1913,-0.4619),(0.3536,-0.3536),(0.4619,-0.1913)], [(0,0,0),(0,2,0)])\n");
    check_solid(m, "sweep straight");
    if (!m.parts.empty()) {
        CHECK(near(triangle_volume(m.parts[0]), poly16 * 0.25 * 2.0, 0.02), "sweep straight volume");
        CHECK(nearf(m.parts[0].bounds_min[1], 0.0F) && nearf(m.parts[0].bounds_max[1], 2.0F), "sweep Y bounds");
    }

    // bent path + taper + twist
    ModelAsset b = compile_ok(
        "version 1\n"
        "a = sweep([(0.2,0),(0,0.2),(-0.2,0),(0,-0.2)], [(0,0,0),(0,1,0),(1,1,0)], scale_end=0.5, twist=90)\n");
    check_solid(b, "sweep bent");
    if (!b.parts.empty()) CHECK(triangle_volume(b.parts[0]) > 0.0, "sweep bent volume");

    // closed loop
    ModelAsset c = compile_ok(
        "version 1\n"
        "a = sweep([(0.15,0),(0,0.15),(-0.15,0),(0,-0.15)], [(1,0,0),(0,0,1),(-1,0,0),(0,0,-1)], closed=true)\n");
    check_solid(c, "sweep closed");
}

static void test_csg(void) {
    // union: two 2^3 cubes overlapping by 1 along X => 12
    ModelAsset u = compile_ok(
        "version 1\n"
        "mat(\"m\", color=\"#ffffff\")\n"
        "_a = box(2, 2, 2)\n"
        "_b = box(2, 2, 2) | move(1, 0, 0)\n"
        "u = _a | add(_b) | mat(\"m\") | group(\"g\")\n");
    check_solid(u, "union", "g/m");
    if (u.parts.empty()) {
        CHECK(false, "union compiled");
    } else {
        const Part& p = u.parts[0];
        CHECK(p.name == "g/m" && p.material == 0, "union metadata preserved");
        CHECK(finite_part(p), "union finite");
        CHECK(near(triangle_volume(p), 12.0, 0.05), "union volume");
        CHECK(nearf(p.bounds_min[0], -1.0F) && nearf(p.bounds_max[0], 2.0F), "union bounds");
    }

    // subtract half via at => 4
    ModelAsset s = compile_ok(
        "version 1\n"
        "_a = box(2, 2, 2)\n"
        "s = _a | cut(box(2, 2, 2), at=(1, 0, 0))\n");
    check_solid(s, "cut");
    if (s.parts.empty()) {
        CHECK(false, "cut compiled");
    } else {
        const Part& p = s.parts[0];
        CHECK(finite_part(p), "cut finite");
        CHECK(near(triangle_volume(p), 4.0, 0.05), "cut half volume");
        CHECK(nearf(p.bounds_min[0], -1.0F) && nearf(p.bounds_max[0], 0.0F), "cut half bounds");
    }

    // intersect => 4, bounds x 0..1
    ModelAsset x = compile_ok(
        "version 1\n"
        "_a = box(2, 2, 2)\n"
        "s = _a | intersect(box(2, 2, 2), at=(1, 0, 0))\n");
    check_solid(x, "intersect");
    if (x.parts.empty()) {
        CHECK(false, "intersect compiled");
    } else {
        const Part& p = x.parts[0];
        CHECK(finite_part(p), "intersect finite");
        CHECK(near(triangle_volume(p), 4.0, 0.05), "intersect volume");
        CHECK(nearf(p.bounds_min[0], 0.0F) && nearf(p.bounds_max[0], 1.0F), "intersect bounds");
    }

    // box - through cylinder: 8 - 24-gon(0.5)*2
    ModelAsset h = compile_ok(
        "version 1\n"
        "_a = box(2, 2, 2)\n"
        "h = _a | cut(cyl(0.5, 4, segs=24))\n");
    check_solid(h, "cut cylinder");
    const double hole = 0.5 * 24.0 * std::sin(2.0 * 3.14159265358979323846 / 24.0) * 0.25 * 2.0;
    if (h.parts.empty()) {
        CHECK(false, "cut cylinder compiled");
    } else {
        CHECK(finite_part(h.parts[0]), "cut cylinder finite");
        CHECK(near(triangle_volume(h.parts[0]), 8.0 - hole, 0.1), "cut cylinder volume");
    }

    // multiple cutters via at list
    ModelAsset mc = compile_ok(
        "version 1\n"
        "_a = box(2, 2, 2)\n"
        "mc = _a | cut(cyl(0.3, 4, segs=16), at=[(-0.5, 0, 0), (0.5, 0, 0)])\n");
    check_solid(mc, "multi cut");
    if (mc.parts.empty()) {
        CHECK(false, "multi cut compiled");
    } else {
        CHECK(finite_part(mc.parts[0]), "multi cut finite");
        CHECK(triangle_volume(mc.parts[0]) > 4.0 && triangle_volume(mc.parts[0]) < 8.0, "multi cut volume");
    }
}

static void test_bevel(void) {
    ModelAsset all = compile_ok("version 1\na = box(2, 2, 2) | bevel(all, 0.2)\n");
    check_solid(all, "bevel all");
    if (!all.parts.empty()) {
        const Part& p = all.parts[0];
        CHECK(nearf(p.bounds_min[0], -1.0F) && nearf(p.bounds_max[0], 1.0F), "bevel all bbox");
        CHECK(near(triangle_volume(p), 7.5627, 0.02), "bevel all volume");
        CHECK(p.indices.size() / 3 > 12, "bevel all adds faces");
    }

    // vertical edges only: four triangular prisms removed => 8 - 4*(w^2/2 * 2) = 7.96
    ModelAsset v = compile_ok("version 1\na = box(2, 2, 2) | bevel(vertical, 0.1)\n");
    check_solid(v, "bevel vertical");
    if (!v.parts.empty()) {
        CHECK(near(triangle_volume(v.parts[0]), 7.96, 0.02), "bevel vertical volume");
    }

    ModelAsset sh = compile_ok("version 1\na = box(2, 2, 2) | bevel(sharp, 0.1)\n");
    check_solid(sh, "bevel sharp");
    if (!sh.parts.empty()) CHECK(near(triangle_volume(sh.parts[0]), 7.8853, 0.02), "bevel sharp volume");

    // top_rim on a box uses the per-face inset path (not the vertical half-space clipping).
    ModelAsset btr = compile_ok("version 1\na = box(2, 2, 2) | bevel(top_rim, 0.1)\n");
    check_solid(btr, "bevel box top_rim");
    if (!btr.parts.empty()) CHECK(near(triangle_volume(btr.parts[0]), 7.961, 0.02), "bevel box top_rim volume");

    ModelAsset rim = compile_ok("version 1\na = cyl(1, 2, segs=24) | bevel(top_rim, 0.1)\n");
    check_solid(rim, "bevel cyl top_rim");
    if (!rim.parts.empty()) {
        CHECK(triangle_volume(rim.parts[0]) > 5.0 && triangle_volume(rim.parts[0]) < 6.3, "bevel rim volume range");
    }
}

static void test_shell(void) {
    // box 2^3, t=0.2, open top: 8 - 1.6*1.6*1.8 = 3.392
    ModelAsset o = compile_ok("version 1\na = box(2, 2, 2) | shell(0.2, open_top=true)\n");
    check_solid(o, "shell open_top");
    if (!o.parts.empty()) {
        CHECK(triangle_volume(o.parts[0]) > 3.2 && triangle_volume(o.parts[0]) < 3.6, "shell open_top volume");
        CHECK(nearf(o.parts[0].bounds_min[0], -1.0F) && nearf(o.parts[0].bounds_max[0], 1.0F), "shell outer bounds");
    }
    // closed shell: 8 - 1.6^3 = 3.904
    ModelAsset c = compile_ok("version 1\na = box(2, 2, 2) | shell(0.2, open_top=false)\n");
    check_solid(c, "shell closed");
    if (!c.parts.empty()) {
        CHECK(triangle_volume(c.parts[0]) > 3.7 && triangle_volume(c.parts[0]) < 4.1, "shell closed volume");
    }
}

static void test_extrude_faces(void) {
    // cube 1^3 + top extrusion 1 => volume 2, y -0.5..1.5
    ModelAsset m = compile_ok("version 1\na = box(1, 1, 1) | extrude(top, 1.0)\n");
    check_solid(m, "extrude top");
    if (!m.parts.empty()) {
        CHECK(near(triangle_volume(m.parts[0]), 2.0, 0.02), "extrude top volume");
        CHECK(nearf(m.parts[0].bounds_min[1], -0.5F) && nearf(m.parts[0].bounds_max[1], 1.5F), "extrude top Y bounds");
        CHECK(nearf(m.parts[0].bounds_max[0], 0.5F), "extrude top X bounds");
    }
    ModelAsset f = compile_ok("version 1\na = box(1, 1, 1) | extrude(front, 0.5)\n");
    check_solid(f, "extrude front");
    if (!f.parts.empty()) {
        CHECK(near(triangle_volume(f.parts[0]), 1.5, 0.02), "extrude front volume");
        CHECK(nearf(f.parts[0].bounds_max[2], 1.0F), "extrude front Z bounds");
    }
    ModelAsset cy = compile_ok("version 1\na = cyl(0.5, 1, segs=24) | extrude(top, 0.5)\n");
    check_solid(cy, "extrude cyl top");
    if (!cy.parts.empty()) {
        CHECK(nearf(cy.parts[0].bounds_min[1], -0.5F) && nearf(cy.parts[0].bounds_max[1], 1.0F), "extrude cyl Y bounds");
    }
}

static void test_errors(void) {
    // 仍不支持的算子给明确诊断
    CHECK(compile_err("version 1\na = box(1,1,1) | inset(0.1)\n").message.find("inset") != std::string::npos ||
              !compile_err("version 1\na = box(1,1,1) | inset(0.1)\n").message.empty(),
          "inset still unsupported");
    CHECK(compile_err("version 1\nload(\"x.glb\")\n").message.find("自包含") != std::string::npos, "load still unsupported");
    CHECK(!compile_err("version 1\na = extrude2d([(0,0),(1,0),(1,1),(0,1)], 0, 0)\n").message.empty(), "extrude zero height");
    CHECK(!compile_err("version 1\na = revolve([(-1,0),(1,0)], segs=8)\n").message.empty(), "revolve negative r");
    CHECK(!compile_err("version 1\na = gear(2, module=0.2, h=0.2)\n").message.empty(), "gear bad teeth");
    CHECK(!compile_err("version 1\na = sweep([(0.1,0),(0,0.1),(-0.1,0)], [(0,0,0),(0,0,0)])\n").message.empty(), "sweep zero path");
    CHECK(!compile_err("version 1\na = box(1,1,1) | bevel(all, 0.1, segs=2)\n").message.empty(), "bevel segs>1");
    CHECK(!compile_err("version 1\n_a = box(2, 2, 2) | cut(cyl(0.5, 4, segs=24))\nb = _a | bevel(all, 0.05)\n").message.empty(),
          "bevel with holed face error");
    CHECK(!compile_err("version 1\na = extrude2d([(0,0),(1,0),(1,1),(0,1)], 0, 1, holes=[[(3,3),(4,3),(4,4),(3,4)]])\n").message.empty(),
          "hole outside outer");
}

int main() {
    test_mirror_align_on();
    test_extrude2d();
    test_revolve();
    test_gear();
    test_loft();
    test_sweep();
    test_csg();
    test_bevel();
    test_shell();
    test_extrude_faces();
    test_errors();
    if (g_fail == 0) {
        std::printf("model_geometry: all checks passed\n");
        return 0;
    }
    std::printf("model_geometry: %d check(s) failed\n", g_fail);
    return 1;
}
