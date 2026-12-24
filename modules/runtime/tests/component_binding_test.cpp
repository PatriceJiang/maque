/* Schema 驱动的 JS / Lua 组件属性 getter/setter 绑定综合单测 + 微基准：
 * 覆盖：
 *   ① node_add_component / node_get_component 原生对象返回 + null/nil 失败语义 + <=0 历史兼容
 *   ② 值构造器（vec2/vec3/vec4/color/rgba/quat/rect，含 schema 默认值如 color(r,g,b).a==1）
 *   ③ 全字段种类：float/int/uint/bool(true/false & 0/1)/enum(整数/枚举常量/字符串名)/string/
 *      char[N]/扁平 POD struct/深层嵌套 struct(Transform3D.local.position)/固定数组/动态数组/
 *      entity_ref/asset_ref
 *   ④ 活子结构代理写回（mat.base_color.r = 0.25、tf.local.position.x = 7）+ 句柄间拷贝 +
 *      传入既有值类型 API（node_local_to_world）
 *   ⑤ readonly 标量与 readonly 嵌套结构写保护
 *   ⑥ 陈旧句柄安全（node_remove_component / Scene::remove / 同组件重挂后的 epoch 失效，ASan 零 UAF）
 *   ⑦ JS JSON.stringify & Lua pairs()
 *   ⑧ 与旧慢路径 node_set_number 的等价性校验 + 微基准对比 */
#include "runtime_engine.h"

#include <chrono>
#include <cmath>
#include <cstring>
#include <print>
#include <string>

using namespace maque::rt;

namespace {

int g_fail = 0;
#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) {                                                  \
            std::print("FAIL {}:{}  {}\n", __FILE__, __LINE__, #cond);  \
            ++g_fail;                                                   \
        }                                                               \
    } while (0)

bool near(float a, float b, float eps = 1e-4F) {
    return std::fabs(a - b) <= eps;
}

struct TestEngine {
    Engine eng;
    TestEngine() {
        eng.reflect = mq_reflect_create();
        mq_reflect_load_schema(eng.reflect);
        eng.scene = new Scene();
        eng.scene->eng = &eng;
    }
    ~TestEngine() {
        delete eng.scene;
        eng.scene = nullptr;
        mq_reflect_destroy(eng.reflect);
        eng.reflect = nullptr;
    }
};

void test_js_bindings() {
    TestEngine te;
    mq_script_vm* vm = te.eng.make_script_vm("js", "test_comp.js");
    CHECK(vm != nullptr);
    if (!vm) return;

    const char* src = R"JS(
        function run_all() {
            // 1) 值构造器与 schema 默认值
            const v2 = vec2(3, 4);
            if (v2.x !== 3 || v2.y !== 4) return 101;
            const v3 = vec3(1.5, 2.5, 3.5);
            if (v3.x !== 1.5 || v3.y !== 2.5 || v3.z !== 3.5) return 102;
            v3.x = 4.5;
            if (v3.x !== 4.5) return 109;
            const v3json = JSON.parse(JSON.stringify(v3));
            if (v3json.x !== 4.5 || v3json.y !== 2.5 || v3json.z !== 3.5) return 110;
            const v3m = math.vec3(7, 8, 9);
            if (v3m.x !== 7 || v3m.y !== 8 || v3m.z !== 9) return 103;
            const c3 = color(0.85, 0.35, 0.25);
            if (Math.abs(c3.r - 0.85) > 1e-5 || Math.abs(c3.a - 1.0) > 1e-5) return 104;
            const c4 = color(0.1, 0.2, 0.3, 0.4);
            if (Math.abs(c4.a - 0.4) > 1e-5) return 105;
            const c0 = color();
            if (c0.r !== 1 || c0.g !== 1 || c0.b !== 1 || c0.a !== 1) return 106;
            const q0 = quat();
            if (q0.x !== 0 || q0.y !== 0 || q0.z !== 0 || q0.w !== 1) return 107;
            const rc = rect(1, 2, 100, 50);
            if (rc.x !== 1 || rc.y !== 2 || rc.width !== 100 || rc.height !== 50) return 108;

            // 2) node_add_component / node_get_component + 历史 <=0 兼容
            const id = entity_spawn();
            node_set_name(id, "hero_box");
            if (node_add_component(99999, "render.MeshRenderer") !== null) return 201;
            if (!(node_add_component(99999, "render.MeshRenderer") <= 0)) return 202;
            if (node_get_component(id, "render.MeshRenderer") !== null) return 203;

            const mr = node_add_component(id, "render.MeshRenderer");
            if (!mr || mr <= 0 || !(mr > 0)) return 204;
            if (!mr.valid || mr.entity_id !== id || mr.type_name !== "render.MeshRenderer") return 205;

            // 3) 标量 / 枚举 / 布尔 / 字符串 / Vec3 / entity_ref / asset_ref
            mr.geometry = 0;
            if (mr.geometry !== 0) return 301;
            mr.geometry = render.MeshGeometry.Sphere;
            if (mr.geometry !== 1) return 302;
            mr.geometry = "Torus";
            if (mr.geometry !== 5) return 303;
            mr.geometry = 0;

            mr.geometry_size = vec3(1.5, 2.5, 3.5);
            if (Math.abs(mr.geometry_size.x - 1.5) > 1e-5 ||
                Math.abs(mr.geometry_size.y - 2.5) > 1e-5 ||
                Math.abs(mr.geometry_size.z - 3.5) > 1e-5) return 304;

            // 活子结构代理直接写回
            mr.geometry_size.y = 9.25;
            if (Math.abs(mr.geometry_size.y - 9.25) > 1e-5) return 305;

            // 数组字面量赋值
            mr.geometry_segments = [24, 12, 4];
            if (mr.geometry_segments.x !== 24 || mr.geometry_segments.y !== 12 || mr.geometry_segments.z !== 4) return 306;

            mr.max_draw_distance = 32.5;
            if (Math.abs(mr.max_draw_distance - 32.5) > 1e-5) return 307;

            mr.occlusion_culled = false;
            if (mr.occlusion_culled !== false || typeof mr.occlusion_culled !== "boolean") return 308;
            mr.occlusion_culled = 1;
            if (mr.occlusion_culled !== true) return 309;

            mr.mesh_path = "assets/box.glb";
            if (mr.mesh_path !== "assets/box.glb") return 310;
            mr.mesh = 42;
            mr.layer = 7;
            if (mr.mesh !== 42 || mr.layer !== 7) return 311;

            // 4) PbrMaterial + Color 默认 alpha=1 + 部分对象字面量 + 句柄间拷贝 + JSON.stringify
            const mat = node_add_component(id, "asset.PbrMaterial");
            mat.base_color = color(0.85, 0.35, 0.25);
            if (Math.abs(mat.base_color.r - 0.85) > 1e-5 ||
                Math.abs(mat.base_color.g - 0.35) > 1e-5 ||
                Math.abs(mat.base_color.b - 0.25) > 1e-5 ||
                Math.abs(mat.base_color.a - 1.0) > 1e-5) return 401;
            mat.roughness = 0.68;
            mat.alpha_mode = "PbrAlphaMode::Blend";
            if (mat.alpha_mode !== asset.PbrAlphaMode.Blend) return 402;
            mat.base_color = { r: 0.2, g: 0.4, b: 0.6 };
            if (Math.abs(mat.base_color.a - 1.0) > 1e-5 || Math.abs(mat.base_color.r - 0.2) > 1e-5) return 403;
            mat.base_color.r = 0.75;
            const parsedColor = JSON.parse(JSON.stringify(mat.base_color));
            if (Math.abs(parsedColor.r - 0.75) > 1e-5 || Math.abs(parsedColor.a - 1.0) > 1e-5) return 404;

            const id2 = entity_spawn();
            const mat2 = node_add_component(id2, "asset.PbrMaterial");
            mat2.base_color = mat.base_color;
            mat.base_color.r = 0.1;
            if (Math.abs(mat2.base_color.r - 0.75) > 1e-5) return 405; // 值拷贝，不互相串改

            // 与旧 node_get_number / node_set_number 读写同一底层内存
            if (Math.abs(node_get_number(id, "render.MeshRenderer", "max_draw_distance") - 32.5) > 1e-4) return 406;
            node_set_number(id, "render.MeshRenderer", "max_draw_distance", 77.0);
            if (Math.abs(mr.max_draw_distance - 77.0) > 1e-4) return 407;

            // node_get_component 取回既有组件
            const mrSame = node_get_component(id, "render.MeshRenderer");
            if (!mrSame || Math.abs(mrSame.max_draw_distance - 77.0) > 1e-4) return 408;

            // 5) 深层嵌套结构体（scene.Transform3D → local → position → x）+ 传入 node_local_to_world
            const tf = node_add_component(id, "scene.Transform3D");
            tf.local.position = vec3(10, 20, 30);
            tf.local.scale.y = 2.5;
            if (tf.local.position.x !== 10 || tf.local.scale.y !== 2.5 || tf.local.scale.x !== 1) return 501;
            const wp = node_local_to_world(id, tf.local.position);
            if (Math.abs(wp.x - 20) > 1e-4 || Math.abs(wp.y - 70) > 1e-4 || Math.abs(wp.z - 60) > 1e-4) return 502;
            tf.local = { position: vec3(1, 2, 3) };
            if (tf.local.position.z !== 3 || tf.local.scale.y !== 1) return 503;

            // 6) char[N] 固定字符串 + 动态数组（string[] / uint32_t[] / struct[]）
            const nm = node_add_component(id, "scene.Name");
            nm.value = "fixed_name_ok";
            if (nm.value !== "fixed_name_ok") return 601;

            const ap = node_add_component(id, "scn.AnimationPlayer");
            ap.clips = ["walk.clip.json", "run.clip.json"];
            if (ap.clips.length !== 2 || ap.clips[0] !== "walk.clip.json" || ap.clips[1] !== "run.clip.json") return 602;

            const tm = node_add_component(id, "render.TileMap");
            tm.tile_ids = [10, 20, 30];
            if (tm.tile_ids.length !== 3 || tm.tile_ids[2] !== 30) return 603;

            const gfx = node_add_component(id, "render.Graphics");
            gfx.points = [vec2(1, 2), vec2(3, 4)];
            if (gfx.points.length !== 2 || gfx.points[1].x !== 3 || gfx.points[1].y !== 4) return 604;

            // 7) readonly 标量与 readonly 嵌套结构写保护
            const pf = node_add_component(id, "render.ParticleField3D");
            let roThrew = false;
            try { (function() { "use strict"; pf.count = 99; })(); } catch (e) { roThrew = true; }
            if (!roThrew || pf.count !== 0) return 701;

            const rb = node_add_component(id, "physics.RigidBody3D");
            let roSubThrew = false;
            try { (function() { "use strict"; rb.linear_velocity.x = 5; })(); } catch (e) { roSubThrew = true; }
            if (!roSubThrew || rb.linear_velocity.x !== 0) return 702;

            // 8) 陈旧句柄安全（移除组件 / 重挂组件）
            const szRef = mr.geometry_size;
            node_remove_component(id, "render.MeshRenderer");
            if (mr.valid !== false || szRef.valid !== false) return 801;
            if (mr.max_draw_distance !== undefined || szRef.x !== undefined) return 802;
            mr.max_draw_distance = 123; // 安全空操作，不可 UAF
            szRef.x = 456;

            // 重挂同组件后旧句柄经 epoch 重解析指向新组件（默认值，非陈旧内存）
            const mrNew = node_add_component(id, "render.MeshRenderer");
            if (!mrNew || mr.valid !== true || mr.max_draw_distance !== 0) return 803;

            return 0;
        }
    )JS";
    CHECK(mq_script_eval(vm, src, "test_comp.js") == 0);
    double rc = -1.0;
    CHECK(mq_script_call0(vm, "run_all", &rc) == 0);
    if (rc != 0.0) std::print("JS run_all failed at code {}\n", (int)rc);
    CHECK(rc == 0.0);

    // 验证 C++ 侧真实写入了组件结构体内存（零偏差）
    SceneNode* n0 = te.eng.scene->at(0);
    CHECK(n0 != nullptr);
    if (n0) {
        auto* mat = component<asset::PbrMaterial>(*n0);
        CHECK(mat != nullptr);
        if (mat) {
            CHECK(near(mat->base_color.r, 0.1F));
            CHECK(near(mat->base_color.g, 0.4F));
            CHECK(near(mat->base_color.b, 0.6F));
            CHECK(near(mat->base_color.a, 1.0F));
            CHECK(near(mat->roughness, 0.68F));
        }
        auto* tf = component<scene::Transform3D>(*n0);
        CHECK(tf != nullptr && near(tf->local.position.x, 1.0F) && near(tf->local.position.z, 3.0F));
    }

    mq_script_vm_destroy(vm);
}

void test_lua_bindings() {
    TestEngine te;
    mq_script_vm* vm = te.eng.make_script_vm("lua", "test_comp.lua");
    CHECK(vm != nullptr);
    if (!vm) return;

    const char* src = R"LUA(
        function run_all()
            -- 1) 值构造器与 schema 默认值
            local v3 = vec3(1.5, 2.5, 3.5)
            if v3.x ~= 1.5 or v3.y ~= 2.5 or v3.z ~= 3.5 then return 101 end
            v3.x = 4.5
            if v3.x ~= 4.5 then return 105 end
            local vc = 0
            for k, v in pairs(color(0.1, 0.2, 0.3)) do vc = vc + 1 end
            if vc ~= 4 then return 106 end
            local v3m = math.vec3(7, 8, 9)
            if v3m.x ~= 7 or v3m.y ~= 8 or v3m.z ~= 9 then return 102 end
            local c3 = color(0.85, 0.35, 0.25)
            if math.abs(c3.r - 0.85) > 1e-5 or math.abs(c3.a - 1.0) > 1e-5 then return 103 end
            local q0 = quat()
            if q0.w ~= 1 or q0.x ~= 0 then return 104 end

            -- 2) node_add_component / node_get_component
            local id = entity_spawn()
            node_set_name(id, "lua_box")
            if node_add_component(99999, "render.MeshRenderer") ~= nil then return 201 end
            if node_get_component(id, "render.MeshRenderer") ~= nil then return 202 end

            local mr = node_add_component(id, "render.MeshRenderer")
            if not mr or not mr.valid or mr.entity_id ~= id or mr.type_name ~= "render.MeshRenderer" then
                return 203
            end

            -- 3) 标量 / 枚举 / 布尔 / 字符串 / Vec3
            mr.geometry = render.MeshGeometry.Cylinder
            if mr.geometry ~= 3 then return 301 end
            mr.geometry = "Capsule"
            if mr.geometry ~= 6 then return 302 end
            mr.geometry = 0

            mr.geometry_size = vec3(2.0, 3.0, 4.0)
            if mr.geometry_size.x ~= 2.0 or mr.geometry_size.y ~= 3.0 or mr.geometry_size.z ~= 4.0 then return 303 end
            mr.geometry_size.z = 8.5
            if mr.geometry_size.z ~= 8.5 then return 304 end

            mr.max_draw_distance = 40.0
            if mr.max_draw_distance ~= 40.0 then return 305 end

            mr.occlusion_culled = false
            if mr.occlusion_culled ~= false or type(mr.occlusion_culled) ~= "boolean" then return 306 end
            mr.occlusion_culled = 0
            if mr.occlusion_culled ~= false then return 307 end
            mr.occlusion_culled = 1
            if mr.occlusion_culled ~= true then return 308 end

            mr.mesh_path = "assets/lua.glb"
            if mr.mesh_path ~= "assets/lua.glb" then return 309 end

            -- 4) PbrMaterial + Color + pairs() + 句柄拷贝
            local mat = node_add_component(id, "asset.PbrMaterial")
            mat.base_color = color(0.85, 0.35, 0.25)
            mat.roughness = 0.68
            if math.abs(mat.base_color.r - 0.85) > 1e-5 or math.abs(mat.base_color.a - 1.0) > 1e-5 then return 401 end
            mat.base_color = { r = 0.2, g = 0.4, b = 0.6 }
            if math.abs(mat.base_color.a - 1.0) > 1e-5 then return 402 end
            local count_keys = 0
            for k, v in pairs(mat.base_color) do count_keys = count_keys + 1 end
            if count_keys ~= 4 then return 403 end

            local id2 = entity_spawn()
            local mat2 = node_add_component(id2, "asset.PbrMaterial")
            mat2.base_color = mat.base_color
            mat.base_color.r = 0.9
            if math.abs(mat2.base_color.r - 0.2) > 1e-5 then return 404 end

            -- 5) 深层嵌套 + 传入 node_local_to_world
            local tf = node_add_component(id, "scene.Transform3D")
            -- 注：Lua 中 local 是保留关键字，用 tf["local"] 访问
            tf["local"].position = vec3(5, 6, 7)
            local wp = node_local_to_world(id, tf["local"].position)
            if math.abs(wp.x - 10) > 1e-4 or math.abs(wp.y - 12) > 1e-4 or math.abs(wp.z - 14) > 1e-4 then return 501 end

            -- 6) 动态数组（string[] / struct[]）
            local ap = node_add_component(id, "scn.AnimationPlayer")
            ap.clips = { "a.clip", "b.clip" }
            if #ap.clips ~= 2 or ap.clips[1] ~= "a.clip" or ap.clips[2] ~= "b.clip" then return 601 end

            local gfx = node_add_component(id, "render.Graphics")
            gfx.points = { vec2(1, 2), vec2(3, 4) }
            if #gfx.points ~= 2 or gfx.points[2].y ~= 4 then return 602 end

            -- 7) readonly 保护（pcall 捕获）
            local pf = node_add_component(id, "render.ParticleField3D")
            local ok1 = pcall(function() pf.count = 99 end)
            if ok1 or pf.count ~= 0 then return 701 end

            local rb = node_add_component(id, "physics.RigidBody3D")
            local ok2 = pcall(function() rb.linear_velocity.x = 5 end)
            if ok2 or rb.linear_velocity.x ~= 0 then return 702 end

            -- 8) 陈旧句柄安全
            local sz = mr.geometry_size
            node_remove_component(id, "render.MeshRenderer")
            if mr.valid ~= false or sz.valid ~= false then return 801 end
            if mr.max_draw_distance ~= nil or sz.x ~= nil then return 802 end
            mr.max_draw_distance = 999
            sz.x = 888

            local mrNew = node_add_component(id, "render.MeshRenderer")
            if not mrNew or not mr.valid or mr.max_draw_distance ~= 0 then return 803 end

            return 0
        end
    )LUA";
    CHECK(mq_script_eval(vm, src, "test_comp.lua") == 0);
    double rc = -1.0;
    CHECK(mq_script_call0(vm, "run_all", &rc) == 0);
    if (rc != 0.0) std::print("Lua run_all failed at code {}\n", (int)rc);
    CHECK(rc == 0.0);

    mq_script_vm_destroy(vm);
}

void bench_old_vs_new(const char* lang) {
    TestEngine te;
    mq_script_vm* vm = te.eng.make_script_vm(lang, std::strcmp(lang, "lua") == 0 ? "bench.lua" : "bench.js");
    CHECK(vm != nullptr);
    if (!vm) return;

    const char* js_bench = R"JS(
        const id = entity_spawn();
        const mr = node_add_component(id, "render.MeshRenderer");
        const mat = node_add_component(id, "asset.PbrMaterial");
        function run_old(n) {
            for (let i = 0; i < n; ++i) {
                node_set_number(id, "render.MeshRenderer", "geometry", 0);
                node_set_number(id, "render.MeshRenderer", "geometry_size.x", 1.5);
                node_set_number(id, "render.MeshRenderer", "geometry_size.y", 2.5);
                node_set_number(id, "render.MeshRenderer", "geometry_size.z", 3.5);
                node_set_number(id, "render.MeshRenderer", "max_draw_distance", 32.0);
                node_set_bool(id, "render.MeshRenderer", "occlusion_culled", 1);
                node_set_number(id, "asset.PbrMaterial", "base_color.r", 0.85);
                node_set_number(id, "asset.PbrMaterial", "base_color.g", 0.35);
                node_set_number(id, "asset.PbrMaterial", "base_color.b", 0.25);
                node_set_number(id, "asset.PbrMaterial", "roughness", 0.68);
            }
            return 1;
        }
        function run_new(n) {
            for (let i = 0; i < n; ++i) {
                mr.geometry = 0;
                mr.geometry_size = vec3(1.5, 2.5, 3.5);
                mr.max_draw_distance = 32.0;
                mr.occlusion_culled = true;
                mat.base_color = color(0.85, 0.35, 0.25);
                mat.roughness = 0.68;
            }
            return 1;
        }
    )JS";

    const char* lua_bench = R"LUA(
        local id = entity_spawn()
        local mr = node_add_component(id, "render.MeshRenderer")
        local mat = node_add_component(id, "asset.PbrMaterial")
        function run_old(n)
            for i = 1, n do
                node_set_number(id, "render.MeshRenderer", "geometry", 0)
                node_set_number(id, "render.MeshRenderer", "geometry_size.x", 1.5)
                node_set_number(id, "render.MeshRenderer", "geometry_size.y", 2.5)
                node_set_number(id, "render.MeshRenderer", "geometry_size.z", 3.5)
                node_set_number(id, "render.MeshRenderer", "max_draw_distance", 32.0)
                node_set_bool(id, "render.MeshRenderer", "occlusion_culled", 1)
                node_set_number(id, "asset.PbrMaterial", "base_color.r", 0.85)
                node_set_number(id, "asset.PbrMaterial", "base_color.g", 0.35)
                node_set_number(id, "asset.PbrMaterial", "base_color.b", 0.25)
                node_set_number(id, "asset.PbrMaterial", "roughness", 0.68)
            end
            return 1
        end
        function run_new(n)
            for i = 1, n do
                mr.geometry = 0
                mr.geometry_size = vec3(1.5, 2.5, 3.5)
                mr.max_draw_distance = 32.0
                mr.occlusion_culled = true
                mat.base_color = color(0.85, 0.35, 0.25)
                mat.roughness = 0.68
            end
            return 1
        end
    )LUA";

    CHECK(mq_script_eval(vm, std::strcmp(lang, "lua") == 0 ? lua_bench : js_bench, "bench") == 0);
    const double N = 5000.0;
    double ret = 0.0;
    auto t0 = std::chrono::steady_clock::now();
    CHECK(mq_script_call1(vm, "run_old", N, &ret) == 0);
    auto t1 = std::chrono::steady_clock::now();
    CHECK(mq_script_call1(vm, "run_new", N, &ret) == 0);
    auto t2 = std::chrono::steady_clock::now();
    const double old_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    const double new_ms = std::chrono::duration<double, std::milli>(t2 - t1).count();
    std::print("[bench:{}] {} iters: old node_set_* = {:.2f} ms, new generated prop = {:.2f} ms (speedup = {:.2f}x)\n",
               lang, (int)N, old_ms, new_ms, new_ms > 0.0 ? old_ms / new_ms : 0.0);
    CHECK(new_ms < old_ms);
    mq_script_vm_destroy(vm);
}

}  // namespace

int main() {
    test_js_bindings();
    bench_old_vs_new("js");
    char backends[64] = { 0 };
    if (mq_script_backends(backends, (int)sizeof backends) == 0 && std::strstr(backends, "lua") != nullptr) {
        test_lua_bindings();
        bench_old_vs_new("lua");
    }

    if (g_fail == 0) {
        std::print("component_binding_test: all checks passed\n");
        return 0;
    }
    std::print("component_binding_test: {} failure(s)\n", g_fail);
    return 1;
}
