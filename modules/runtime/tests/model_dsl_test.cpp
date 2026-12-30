/* MQM v1 DSL 纯 CPU 单测：解析/参数/材质/图元/枢轴/阵列/平滑/错误路径。
 * 不依赖 Engine/GPU；直接编译 src/model/model_dsl.cpp + model_mesh.cpp。 */
#include "model/model_dsl.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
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

static ModelAsset compile_ok(const std::string& src, const std::string& params = "",
                             const std::string& name = "test") {
    CompileOptions opts;
    opts.name = name;
    opts.params_json = params;
    ModelAsset asset;
    CompileError err;
    const bool ok = compile_model(src, opts, asset, err);
    if (!ok) {
        std::printf("unexpected compile error %d:%d: %s\n", err.line, err.column, err.message.c_str());
        ++g_fail;
    }
    return asset;
}

static CompileError compile_err(const std::string& src, const std::string& params = "") {
    CompileOptions opts;
    opts.name = "test";
    opts.params_json = params;
    ModelAsset asset;
    CompileError err;
    const bool ok = compile_model(src, opts, asset, err);
    if (ok) {
        std::printf("expected compile failure but succeeded\n");
        ++g_fail;
    }
    return err;
}

static bool near(double a, double b, double eps = 1e-4) { return std::fabs(a - b) <= eps; }
static bool nearf(float a, float b, float eps = 1e-4F) { return std::fabs(a - b) <= eps; }

static const Part* find_part(const ModelAsset& m, const std::string& name) {
    for (const Part& p : m.parts) {
        if (p.name == name) return &p;
    }
    return nullptr;
}

/* 用三角面计算有符号体积（用于验证绕序/法线朝外）。 */
static double signed_volume(const Part& p) {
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

static bool all_finite(const Part& p) {
    for (float f : p.vertices) if (!std::isfinite(f)) return false;
    return true;
}

static void check_common(const ModelAsset& m, const char* label) {
    CHECK(!m.parts.empty(), label);
    for (const Part& p : m.parts) {
        CHECK(p.vertices.size() % 12 == 0, label);
        CHECK(p.indices.size() % 3 == 0, label);
        CHECK(!p.indices.empty(), label);
        CHECK(all_finite(p), label);
        CHECK(p.material >= 0 && (size_t)p.material < m.materials.size(), label);
        for (uint32_t idx : p.indices) CHECK((size_t)idx * 12 < p.vertices.size(), label);
        // tangent 固定 (1,0,0,1)
        for (size_t v = 0; v < p.vertices.size(); v += 12) {
            CHECK(nearf(p.vertices[v + 6], 1.0F) && nearf(p.vertices[v + 7], 0.0F) &&
                      nearf(p.vertices[v + 8], 0.0F) && nearf(p.vertices[v + 9], 1.0F),
                  label);
        }
    }
}

static void test_box_material(void) {
    ModelAsset m = compile_ok(
        "version 1\n"
        "mat(\"steel\", color=\"#804020\", metallic=0.8, roughness=0.4)\n"
        "body = box(1, 2, 3) | mat(\"steel\") | group(\"base\")\n");
    check_common(m, "box/material");
    CHECK(m.parts.size() == 1, "one bucket");
    CHECK(m.materials.size() == 1, "palette size");
    CHECK(m.materials[0].name == "steel", "material name");
    // #804020 sRGB -> linear
    CHECK(near(m.materials[0].base_color[0], 0.2158605, 1e-5), "srgb->linear r");
    CHECK(near(m.materials[0].base_color[1], 0.0512695, 1e-5), "srgb->linear g");
    CHECK(near(m.materials[0].base_color[2], 0.0144438, 1e-5), "srgb->linear b");
    CHECK(near(m.materials[0].base_color[3], 1.0, 1e-6), "alpha 1");
    CHECK(near(m.materials[0].metallic, 0.8, 1e-5), "metallic");
    CHECK(near(m.materials[0].roughness, 0.4, 1e-5), "roughness");
    CHECK(m.materials[0].side == 0 && !m.materials[0].double_sided, "single sided default");
    CHECK(m.groups.size() == 1 && m.groups[0].path == "base", "group");
    const Part* p = find_part(m, "base/steel");
    CHECK(p != nullptr, "bucket name base/steel");
    if (p) {
        CHECK(p->node_name == "steel", "leaf name is material");
        CHECK(nearf(p->bounds_min[0], -0.5F) && nearf(p->bounds_max[0], 0.5F), "bounds x");
        CHECK(nearf(p->bounds_min[1], -1.0F) && nearf(p->bounds_max[1], 1.0F), "bounds y");
        CHECK(nearf(p->bounds_min[2], -1.5F) && nearf(p->bounds_max[2], 1.5F), "bounds z");
        CHECK(near(signed_volume(*p), 6.0, 1e-3), "box volume positive 6 (CCW)");
        // box: 6 个平面，每个面 4 顶点 => 24 顶点 / 12 三角（自动平滑后硬边）
        CHECK(p->vertices.size() / 12 == 24, "box 24 verts");
        CHECK(p->indices.size() / 3 == 12, "box 12 tris");
        // 每个法线应是某个坐标轴方向（±X/±Y/±Z）
        for (size_t v = 0; v < p->vertices.size(); v += 12) {
            const float nx = p->vertices[v + 3], ny = p->vertices[v + 4], nz = p->vertices[v + 5];
            const float sum = std::fabs(nx) + std::fabs(ny) + std::fabs(nz);
            CHECK(nearf(sum, 1.0F, 1e-4F), "box face normal axis aligned");
        }
    }
    CHECK(m.vertex_count == 24 && m.triangle_count == 12, "stats");
    CHECK(near(m.bounds_min[0], -0.5, 1e-5) && near(m.bounds_max[1], 1.0, 1e-5), "model bounds");
}

static void test_units_and_params(void) {
    ModelAsset m = compile_ok(
        "version 1\n"
        "units(\"mm\")\n"
        "param width = 100\n"
        "param paint = \"#ff0000\"\n"
        "mat(\"paint\", color=paint, roughness=0.7)\n"
        "plate = box(width, 200, 300) | mat(\"paint\")\n");
    const Part* p = find_part(m, "paint");
    CHECK(p != nullptr, "mm part");
    if (p) {
        CHECK(nearf(p->bounds_min[0], -0.05F) && nearf(p->bounds_max[0], 0.05F), "mm x");
        CHECK(nearf(p->bounds_min[1], -0.1F) && nearf(p->bounds_max[1], 0.1F), "mm y");
        CHECK(nearf(p->bounds_min[2], -0.15F) && nearf(p->bounds_max[2], 0.15F), "mm z");
    }
    ModelAsset o = compile_ok(
        "version 1\n"
        "units(\"mm\")\n"
        "param width = 100\n"
        "param paint = \"#ff0000\"\n"
        "mat(\"paint\", color=paint, roughness=0.7)\n"
        "plate = box(width, 200, 300) | mat(\"paint\")\n",
        "{\"width\": 400, \"paint\": \"#0000ff\"}");
    const Part* q = find_part(o, "paint");
    CHECK(q != nullptr, "override part");
    if (q) {
        CHECK(nearf(q->bounds_min[0], -0.2F) && nearf(q->bounds_max[0], 0.2F), "override width");
    }
    CHECK(o.materials.size() == 1 && near(o.materials[0].base_color[2], 1.0, 1e-5) &&
              near(o.materials[0].base_color[0], 0.0, 1e-6),
          "override color");
    CHECK(near(o.materials[0].roughness, 0.7, 1e-5), "roughness kept");

    // 参数派生：前一个参数可用于后一个默认值
    ModelAsset d = compile_ok(
        "version 1\n"
        "param w = 2\n"
        "param h = w * 2\n"
        "mat(\"m\", color=(0.1, 0.2, 0.3))\n"
        "part = box(w, h, 1) | mat(\"m\")\n");
    (void)d;
    CHECK(compile_err("version 1\npart = box(1,1,1)\nunits(\"mm\")\n").message.find("units") != std::string::npos,
          "units after geometry rejected");
    CHECK(compile_err("version 1\nunits(\"mm\")\nunits(\"m\")\npart = box(1,1,1)\n").message.find("一次") != std::string::npos,
          "units twice rejected");
    CHECK(compile_err("version 1\nparam w = 2\npart = box(w,1,1)\n", "{\"w\": \"x\"}").message.find("类型") != std::string::npos,
          "param type mismatch");
    CHECK(compile_err("version 1\nparam w = 2\npart = box(w,1,1)\n", "{\"nope\": 1}").message.find("未知") != std::string::npos,
          "unknown param override");
}

static void test_pivots_and_buckets(void) {
    ModelAsset m = compile_ok(
        "version 1\n"
        "mat(\"armor\", color=\"#5b6673\", metallic=0.85, roughness=0.38)\n"
        "mat(\"lens\", color=\"#ffb020\", emissive=\"#ff7a10\", emissive_strength=2.5)\n"
        "base = box(1, 0.2, 1, y0=0) | mat(\"armor\") | group(\"base\")\n"
        "housing = box(1, 0.4, 1, at=(0, 0.4, 0)) | mat(\"armor\") | group(\"yaw\", pivot=\"base\")\n"
        "glass = box(0.2, 0.1, 0.05, at=(0, 0.4, 0.6)) | mat(\"lens\") | group(\"yaw\")\n"
        "barrel = box(0.1, 0.1, 1.0, at=(0, 0.4, 1.0)) | mat(\"armor\") | group(\"yaw/barrel\", pivot=(0, 0.4, 0.5))\n");
    check_common(m, "pivots");
    // yaw 分组 pivot = base：y 最小 = 0.2（housing 底），x/z 中心 = 0；yaw 子树含 housing/glass/barrel（barrel z 0.5..1.5）
    auto git = [&](const char* path) -> const Group* {
        for (const Group& g : m.groups) if (g.path == path) return &g;
        return nullptr;
    };
    const Group* gy = git("yaw");
    CHECK(gy != nullptr, "yaw group exists");
    if (gy) {
        CHECK(nearf(gy->pivot[0], 0.0F) && nearf(gy->pivot[1], 0.2F) && nearf(gy->pivot[2], 0.0F), "yaw base pivot");
        CHECK(nearf(gy->local_position[1], 0.2F), "yaw local pos");
    }
    const Group* gb = git("yaw/barrel");
    CHECK(gb != nullptr, "barrel group exists");
    if (gb) {
        CHECK(nearf(gb->pivot[0], 0.0F) && nearf(gb->pivot[1], 0.4F) && nearf(gb->pivot[2], 0.5F), "barrel pivot");
        CHECK(nearf(gb->local_position[1], 0.2F) && nearf(gb->local_position[2], 0.5F), "barrel local pos");
    }
    // yaw 下 armor 桶合并 housing (+ barrel，如果 barrel group 是 yaw/barrel，则不在 yaw 桶)
    const Part* pa = find_part(m, "yaw/armor");
    const Part* pl = find_part(m, "yaw/lens");
    const Part* pb = find_part(m, "yaw/barrel/armor");
    CHECK(pa && pl && pb, "buckets by (group, material)");
    if (pa) {
        // housing 在 yaw 枢轴（housing 自身 base=(0,0.2,0)）下：y 相对 0..0.4；桶里不应含 barrel
        CHECK(pa->vertices.size() / 12 == 24, "housing-only bucket");
        CHECK(nearf(pa->bounds_min[1], 0.0F) && nearf(pa->bounds_max[1], 0.4F), "housing local y");
    }
    if (pb) {
        // barrel 中心 (0,0.4,1.0)，相对 pivot (0,0.4,0.5) => z 0..1
        CHECK(nearf(pb->bounds_min[2], 0.0F) && nearf(pb->bounds_max[2], 1.0F), "barrel local z");
    }
    CHECK(m.materials.size() == 2, "palette");
    CHECK(near(m.materials[1].emissive_intensity, 2.5, 1e-5), "emissive strength");
    // lens 的 color #ffb020 转线性；emissive #ff7a10
    CHECK(near(m.materials[1].emissive[0], 1.0, 1e-5), "emissive r linear");
    CHECK(m.materials[1].emissive[2] > 0.0, "emissive b");
}

static void test_instancing_and_material_defaults(void) {
    ModelAsset m = compile_ok(
        "version 1\n"
        "mat(\"brass\", color=\"#c9973f\", metallic=0.9, roughness=0.3)\n"
        "_bolt = box(0.2, 0.2, 0.2) | mat(\"brass\")\n"
        "row = _bolt | array(3, (1, 0, 0))\n"
        "ring = _bolt | radial(4, 2, axis=\"y\")\n"
        "inst(_bolt, at=[(-1, 0, 0), (1, 0, 0)], group=\"g\")\n"
        "plain = box(0.1, 0.1, 0.1)\n");
    check_common(m, "instancing");
    CHECK(m.groups.size() == 1 && m.groups[0].path == "g", "inst group declared");
    const Part* root_brass = find_part(m, "brass");
    const Part* g_brass = find_part(m, "g/brass");
    const Part* plain = find_part(m, "default");
    CHECK(root_brass && g_brass && plain, "buckets root/g/default");
    if (root_brass) {
        // 3 copies array + 4 copies radial = 7 boxes -> 168 verts / 84 tris
        CHECK(root_brass->vertices.size() / 12 == 168, "7 boxes merged in root brass bucket");
        CHECK(root_brass->indices.size() / 3 == 84, "7 boxes tris");
        CHECK(nearf(root_brass->bounds_min[0], -2.1F), "array+radial x min");
        CHECK(nearf(root_brass->bounds_max[0], 2.1F), "array x max");
        CHECK(nearf(root_brass->bounds_max[2], 2.1F), "radial z max");
    }
    if (g_brass) {
        CHECK(g_brass->vertices.size() / 12 == 48, "2 inst boxes");
        CHECK(nearf(g_brass->bounds_min[0], -1.1F) && nearf(g_brass->bounds_max[0], 1.1F), "inst bounds");
    }
    CHECK(m.materials.size() == 2 && m.materials[1].name == "default", "implicit default appended");
    CHECK(m.materials[0].name == "brass", "palette order");

    // 分组名与材质叶名同级冲突
    CompileError e = compile_err(
        "version 1\n"
        "mat(\"g\", color=\"#ffffff\")\n"
        "a = box(1,1,1) | mat(\"g\")\n"
        "b = box(1,1,1) | mat(\"g\") | group(\"g\")\n");
    CHECK(e.message.find("重名") != std::string::npos, "group/material collision rejected");
}

static void test_smoothing(void) {
    // 低段数圆柱：默认 35° 时侧面为平面硬边；smooth(60) 后平滑（顶点数更少）
    ModelAsset hard = compile_ok(
        "version 1\n"
        "mat(\"m\", color=\"#808080\")\n"
        "a = cyl(1, 2, segs=6) | mat(\"m\")\n");
    ModelAsset soft = compile_ok(
        "version 1\n"
        "mat(\"m\", color=\"#808080\")\n"
        "a = cyl(1, 2, segs=6) | smooth(60) | mat(\"m\")\n");
    ModelAsset flat = compile_ok(
        "version 1\n"
        "mat(\"m\", color=\"#808080\")\n"
        "a = cyl(1, 2, segs=6) | flat() | mat(\"m\")\n");
    check_common(hard, "hard cylinder");
    check_common(soft, "soft cylinder");
    check_common(flat, "flat cylinder");
    CHECK(hard.parts.size() == 1 && soft.parts.size() == 1 && flat.parts.size() == 1, "cyl compiled");
    if (hard.parts.empty() || soft.parts.empty() || flat.parts.empty()) return;
    CHECK(hard.parts.size() == 1 && soft.parts.size() == 1 && flat.parts.size() == 1, "cyl parts");
    CHECK(hard.parts[0].vertices.size() > soft.parts[0].vertices.size(), "smooth(60) merges side verts");
    CHECK(flat.parts[0].vertices.size() > soft.parts[0].vertices.size(), "flat keeps hard edges");
    CHECK(hard.parts[0].vertices.size() == flat.parts[0].vertices.size(), "35deg vs flat same for 6-seg cylinder");
    CHECK(near(signed_volume(hard.parts[0]), 6.0 * std::sqrt(3.0) / 4.0 * 2.0, 0.02), "cyl volume");

    // 球面法线径向
    ModelAsset s = compile_ok("version 1\nmat(\"m\", color=\"#ffffff\")\na = sphere(1, segs=16, rings=8) | mat(\"m\")\n");
    check_common(s, "sphere");
    CHECK(s.parts.size() == 1, "sphere compiled");
    if (s.parts.empty()) return;
    const Part& sp = s.parts[0];
    bool radial = true;
    for (size_t v = 0; v < sp.vertices.size(); v += 12) {
        const float x = sp.vertices[v], y = sp.vertices[v + 1], z = sp.vertices[v + 2];
        const float nx = sp.vertices[v + 3], ny = sp.vertices[v + 4], nz = sp.vertices[v + 5];
        const float len = std::sqrt(x * x + y * y + z * z);
        if (len > 1e-4F) {
            const float dot = (x * nx + y * ny + z * nz) / len;
            if (dot < 0.98F) radial = false;
        }
    }
    CHECK(radial, "sphere normals radial");
    CHECK(signed_volume(sp) > 3.7 && signed_volume(sp) < 4.25, "sphere volume positive");
}

static void test_errors(void) {
    CompileError e = compile_err("version 1\na = box(1,1,1) | cut(box(0.5,0.5,0.5))\n");
    CHECK(e.message.find("布尔") != std::string::npos, "cut targeted error");
    CHECK(compile_err("version 1\nab = box(1,1,1) | bevel(vertical, 0.1)\n").message.find("bevel") != std::string::npos,
          "bevel targeted error");
    CHECK(compile_err("version 1\nload(\"x.glb\")\n").message.find("自包含") != std::string::npos, "load targeted error");
    CHECK(compile_err("version 2\na = box(1,1,1)\n").message.find("版本") != std::string::npos, "version error");
    CHECK(compile_err("version 1\nmat(\"x\", color=\"#ff0000\")\nmat(\"x\", color=\"#00ff00\")\na = box(1,1,1) | mat(\"x\")\n").message.find("参数不同") != std::string::npos,
          "material redefinition conflict");
    CHECK(compile_err("version 1\na = box(1,1,1) | nope(1)\n").message.find("未知函数") != std::string::npos, "unknown function");
    CompileError ae = compile_err("version 1\na = box(1,1,1) + 2\n");
    CHECK(ae.line == 2 && !ae.message.empty(), "mesh arithmetic rejected");
    CompileError line_err = compile_err("version 1\n\n\na = box(1,\n");
    CHECK(line_err.line >= 4, "error line number");
    CHECK(compile_err("version 1\n").message.find("几何") != std::string::npos, "empty model rejected");
    CHECK(compile_err("version 1\nmat(\"x\", color=\"not-a-color\")\na = box(1,1,1) | mat(\"x\")\n").message.find("颜色") != std::string::npos,
          "bad color rejected");
    CHECK(compile_err("version 1\na = box(1,0,1)\n").message.find("> 0") != std::string::npos, "zero size rejected");
    CHECK(compile_err("version 1\na = box(1,1,1) | scale(-1,1,1)\n").message.find("正缩放") != std::string::npos, "negative scale rejected");
    CHECK(compile_err("version 1\na = box(1,1,1) | array(300, (1,0,0))\n").message.find("256") != std::string::npos, "array limit");
    CHECK(compile_err("version 1\na = box(1,1,1) | group(\"\")\n").message.find("group") != std::string::npos, "empty group");
}

static void test_inst_rot_scale(void) {
    ModelAsset m = compile_ok(
        "version 1\n"
        "_bar = box(2, 0.2, 0.2) | mat(\"m\")\n"
        "inst(_bar, at=[(0, 0, 0), (0, 0, 2)], rot=[(0, 90, 0), (0, 0, 0)], group=\"bars\")\n"
        "mat(\"m\", color=\"#ffffff\")\n");
    check_common(m, "inst rot");
    const Part* p = find_part(m, "bars/m");
    CHECK(p != nullptr, "inst group bucket");
    if (p) {
        // 第一个绕 Y 旋转 90°：长轴从 X 变 Z，中心在原点；第二个在 z=2，长轴 X => x ±1, z [1.9,2.1]
        CHECK(nearf(p->bounds_min[0], -1.0F) && nearf(p->bounds_max[0], 1.0F), "inst rot+translate bounds x");
        CHECK(nearf(p->bounds_min[2], -1.0F) && nearf(p->bounds_max[2], 2.1F), "inst bounds z");
        CHECK(p->vertices.size() / 12 == 48, "two boxes");
    }
}

static void test_primitives_and_material_fields(void) {
    // 所有图元都应生成正向体积、有限坐标的闭合/可渲染几何（具体尺寸见 model_mesh 自测）。
    const char* prims[] = {
        "cyl(0.4, 1.0, segs=12)",
        "cone(0.5, 0.2, 1.0)",
        "cone(0.5, 0.0, 1.0)",
        "sphere(0.5, segs=12, rings=6)",
        "capsule(0.3, 1.0)",
        "torus(1.0, 0.2)",
        "pipe(0.5, 0.3, 1.0)",
    };
    for (const char* prim : prims) {
        const std::string src = std::string("version 1\nmat(\"m\", color=\"#808080\")\na = ") + prim +
                                " | mat(\"m\")\n";
        ModelAsset m = compile_ok(src);
        CHECK(m.parts.size() == 1, prim);
        if (m.parts.empty()) continue;
        check_common(m, prim);
        CHECK(signed_volume(m.parts[0]) > 0.0, prim);
    }

    ModelAsset m = compile_ok(
        "version 1\n"
        "mat(\"glass\", color=(0.2, 0.4, 0.6, 0.5), double_sided=true, base_color_texture=\"tex/panel.png\", uv_scale=(2, 3))\n"
        "mat(\"mask\", color=\"#ffffff\", alpha=0.4, alpha_mode=\"mask\", alpha_cutoff=0.3)\n"
        "a = box(1, 1, 1) | mat(\"glass\")\n"
        "b = box(1, 1, 1) | mat(\"mask\")\n");
    CHECK(m.materials.size() == 2, "material fields palette");
    if (m.materials.size() == 2) {
        const Material& g = m.materials[0];
        CHECK(near(g.base_color[0], 0.0331048, 1e-5), "tuple color r linear");
        CHECK(near(g.base_color[1], 0.1328683, 1e-5), "tuple color g linear");
        CHECK(near(g.base_color[2], 0.3185468, 1e-5), "tuple color b linear");
        CHECK(near(g.base_color[3], 0.5, 1e-6), "alpha auto blend");
        CHECK(g.alpha_mode == 2, "alpha_mode auto blend");
        CHECK(g.double_sided && g.side == 2, "double sided writes side");
        CHECK(g.base_color_texture == "tex/panel.png", "texture ref kept raw");
        CHECK(near(g.uv_scale[0], 2.0, 1e-6) && near(g.uv_scale[1], 3.0, 1e-6), "uv_scale");
        const Material& k = m.materials[1];
        CHECK(k.alpha_mode == 1 && near(k.alpha_cutoff, 0.3, 1e-6), "explicit mask");
        CHECK(near(k.base_color[3], 0.4, 1e-6), "alpha factor");
    }
}

int main() {
    test_box_material();
    test_units_and_params();
    test_pivots_and_buckets();
    test_instancing_and_material_defaults();
    test_smoothing();
    test_inst_rot_scale();
    test_primitives_and_material_fields();
    test_errors();
    if (g_fail == 0) {
        std::printf("model_dsl: all checks passed\n");
        return 0;
    }
    std::printf("model_dsl: %d check(s) failed\n", g_fail);
    return 1;
}
