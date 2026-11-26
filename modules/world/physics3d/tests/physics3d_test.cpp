// Rapier 3D 后端测试（仅在 MAQUE_PHYSICS3D_BACKEND=rapier 时构建）。
// 断言 maque.physics3d.v1 的语义：落地/堆叠、四元数、冲量、射线、重叠、过滤、
// 逐轴锁定、同输入两次运行 checksum 相同。
#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>

#include "abi/physics3d.h"

static int g_failures = 0;
#define CHECK(cond)                                                                     \
    do {                                                                                \
        if (!(cond)) {                                                                  \
            std::printf("CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            ++g_failures;                                                               \
        }                                                                               \
    } while (0)

static bool near(float a, float b, float eps = 0.05f) { return std::fabs(a - b) <= eps; }

static mq_physics3d_world* make_world(uint32_t max_bodies = 128) {
    mq_physics3d_config cfg{};
    cfg.struct_size = sizeof cfg;
    cfg.gravity_x = 0.0f;
    cfg.gravity_y = -9.81f;
    cfg.gravity_z = 0.0f;
    cfg.fixed_dt = 1.0f / 60.0f;
    cfg.solver_iterations = 4;
    cfg.max_bodies = max_bodies;
    return mq_physics3d_create(&cfg);
}

static mq_physics3d_body add_body(mq_physics3d_world* w, uint32_t type, uint32_t shape, float x,
                                  float y, float z) {
    mq_physics3d_body_desc d{};
    d.struct_size = sizeof d;
    d.type = type;
    d.shape = shape;
    d.position = {x, y, z};
    d.rotation = {0, 0, 0, 1};
    d.mass = 1.0f;
    d.friction = 0.8f;
    d.restitution = 0.0f;
    d.layer = 1;
    d.mask = 0xFFFFFFFFu;
    d.can_sleep = 1;
    if (shape == MQ_PHYSICS3D_SHAPE_SPHERE) {
        d.radius = 0.5f;
    } else if (shape == MQ_PHYSICS3D_SHAPE_CUBOID) {
        d.half_extents = {0.5f, 0.5f, 0.5f};
    } else {
        d.radius = 0.25f;
        d.half_height = 0.5f;
    }
    mq_physics3d_body b{};
    CHECK(mq_physics3d_add_body(w, &d, &b) == MQ_PHYSICS3D_OK);
    return b;
}

static mq_physics3d_body add_ground(mq_physics3d_world* w, float y = 0.0f) {
    mq_physics3d_body_desc d{};
    d.struct_size = sizeof d;
    d.type = MQ_PHYSICS3D_BODY_STATIC;
    d.shape = MQ_PHYSICS3D_SHAPE_CUBOID;
    d.position = {0.0f, y - 0.5f, 0.0f};
    d.rotation = {0, 0, 0, 1};
    d.half_extents = {20.0f, 0.5f, 20.0f};
    d.friction = 0.9f;
    d.restitution = 0.0f;
    d.mask = 0xFFFFFFFFu;
    d.layer = 1;
    mq_physics3d_body b{};
    CHECK(mq_physics3d_add_body(w, &d, &b) == MQ_PHYSICS3D_OK);
    return b;
}

static void test_fall_and_contacts() {
    mq_physics3d_world* w = make_world();
    CHECK(w != nullptr);
    if (!w) return;
    CHECK(mq_physics3d_body_count(w) == 0);
    add_ground(w);
    const mq_physics3d_body ball = add_body(w, MQ_PHYSICS3D_BODY_DYNAMIC,
                                            MQ_PHYSICS3D_SHAPE_SPHERE, 0.0f, 4.0f, 0.0f);
    CHECK(mq_physics3d_body_count(w) == 2);
    for (int i = 0; i < 240; ++i) CHECK(mq_physics3d_step(w) == MQ_PHYSICS3D_OK);
    mq_physics3d_vec3 p{};
    mq_physics3d_quat q{};
    CHECK(mq_physics3d_get_transform(w, ball, &p, &q) == MQ_PHYSICS3D_OK);
    CHECK(near(p.y, 0.5f, 0.08f));
    CHECK(near(p.x, 0.0f, 0.08f));
    CHECK(near(p.z, 0.0f, 0.08f));
    mq_physics3d_vec3 lin{}, ang{};
    CHECK(mq_physics3d_get_velocity(w, ball, &lin, &ang) == MQ_PHYSICS3D_OK);
    CHECK(std::fabs(lin.y) < 0.2f);
    CHECK(mq_physics3d_contact_count(w) >= 1);
    mq_physics3d_world_stats st{};
    CHECK(mq_physics3d_stats(w, &st) == MQ_PHYSICS3D_OK);
    CHECK(st.body_count == 2);
    CHECK(st.step_count == 240);
    mq_physics3d_destroy(w);
}

static void test_stack_and_determinism() {
    mq_physics3d_world* a = make_world();
    mq_physics3d_world* b = make_world();
    CHECK(a && b);
    if (!a || !b) return;
    for (mq_physics3d_world* w : {a, b}) {
        add_ground(w);
        for (int i = 0; i < 5; ++i)
            add_body(w, MQ_PHYSICS3D_BODY_DYNAMIC, MQ_PHYSICS3D_SHAPE_CUBOID, 0.0f,
                     1.0f + (float)i * 0.62f, 0.0f);
    }
    for (int i = 0; i < 300; ++i) {
        CHECK(mq_physics3d_step(a) == MQ_PHYSICS3D_OK);
        CHECK(mq_physics3d_step(b) == MQ_PHYSICS3D_OK);
    }
    CHECK(mq_physics3d_checksum(a) == mq_physics3d_checksum(b));
    mq_physics3d_world_stats sa{};
    CHECK(mq_physics3d_stats(a, &sa) == MQ_PHYSICS3D_OK);
    CHECK(sa.contact_count >= 1);
    mq_physics3d_destroy(a);
    mq_physics3d_destroy(b);
}

static void test_rotation_impulse_and_lock() {
    mq_physics3d_world* w = make_world();
    CHECK(w != nullptr);
    if (!w) return;
    add_ground(w);
    const mq_physics3d_body box = add_body(w, MQ_PHYSICS3D_BODY_DYNAMIC,
                                           MQ_PHYSICS3D_SHAPE_CUBOID, 0.0f, 0.6f, 0.0f);
    // 45° yaw：旋转必须经四元数往返（不是 2D 角度）。
    const float s = std::sqrt(0.5f);
    const mq_physics3d_vec3 p{0.0f, 0.6f, 0.0f};
    const mq_physics3d_quat q{0.0f, s, 0.0f, s};
    CHECK(mq_physics3d_set_transform(w, box, &p, &q) == MQ_PHYSICS3D_OK);
    mq_physics3d_quat got{};
    CHECK(mq_physics3d_get_transform(w, box, nullptr, &got) == MQ_PHYSICS3D_OK);
    CHECK(near(got.y, s, 0.02f));
    CHECK(near(got.w, s, 0.02f));

    const mq_physics3d_vec3 imp{2.0f, 0.0f, 0.0f};
    CHECK(mq_physics3d_apply_impulse(w, box, &imp, nullptr) == MQ_PHYSICS3D_OK);
    mq_physics3d_vec3 lin{};
    CHECK(mq_physics3d_get_velocity(w, box, &lin, nullptr) == MQ_PHYSICS3D_OK);
    CHECK(lin.x > 0.5f);

    // set_velocity 立即生效（不 step）。
    const mq_physics3d_vec3 v{0.0f, 0.0f, -1.5f};
    CHECK(mq_physics3d_set_velocity(w, box, &v, nullptr) == MQ_PHYSICS3D_OK);
    CHECK(mq_physics3d_get_velocity(w, box, &lin, nullptr) == MQ_PHYSICS3D_OK);
    CHECK(near(lin.z, -1.5f, 1e-3f));

    // 锁定 X 平移：施加 X 冲量后 X 速度仍为 0。
    mq_physics3d_body_desc d{};
    d.struct_size = sizeof d;
    d.type = MQ_PHYSICS3D_BODY_DYNAMIC;
    d.shape = MQ_PHYSICS3D_SHAPE_CUBOID;
    d.position = {3.0f, 3.0f, 0.0f};
    d.rotation = {0, 0, 0, 1};
    d.half_extents = {0.5f, 0.5f, 0.5f};
    d.mass = 1.0f;
    d.friction = 0.5f;
    d.flags = MQ_PHYSICS3D_BF_LOCK_TRANS_X;
    mq_physics3d_body locked{};
    CHECK(mq_physics3d_add_body(w, &d, &locked) == MQ_PHYSICS3D_OK);
    const mq_physics3d_vec3 ix{5.0f, 0.0f, 0.0f};
    CHECK(mq_physics3d_apply_impulse(w, locked, &ix, nullptr) == MQ_PHYSICS3D_OK);
    CHECK(mq_physics3d_get_velocity(w, locked, &lin, nullptr) == MQ_PHYSICS3D_OK);
    CHECK(near(lin.x, 0.0f, 1e-4f));
    mq_physics3d_destroy(w);
}

static void test_raycast_overlap_filter() {
    mq_physics3d_world* w = make_world();
    CHECK(w != nullptr);
    if (!w) return;
    add_ground(w);
    const mq_physics3d_body ball = add_body(w, MQ_PHYSICS3D_BODY_DYNAMIC,
                                            MQ_PHYSICS3D_SHAPE_SPHERE, 0.0f, 1.0f, 0.0f);
    for (int i = 0; i < 60; ++i) mq_physics3d_step(w);

    mq_physics3d_ray ray{0.0f, 10.0f, 0.0f, 0.0f, -1.0f, 0.0f, 20.0f};
    mq_physics3d_ray_hit hit{};
    CHECK(mq_physics3d_raycast(w, &ray, &hit) == MQ_PHYSICS3D_OK);
    CHECK(hit.has_hit == 1);
    CHECK(hit.body.index == ball.index);
    CHECK(near(hit.toi, 9.0f, 0.15f));             // 球心 y≈0.5、半径 0.5 → 顶面 y≈1.0
    CHECK(std::fabs(hit.normal.y) > 0.9f);

    // 射线朝反方向：未命中。
    mq_physics3d_ray up{0.0f, 10.0f, 0.0f, 0.0f, 1.0f, 0.0f, 5.0f};
    CHECK(mq_physics3d_raycast(w, &up, &hit) == MQ_PHYSICS3D_OK);
    CHECK(hit.has_hit == 0);

    // 角度未归一化也可用（后端内部归一化）。
    mq_physics3d_ray longdir{0.0f, 10.0f, 0.0f, 0.0f, -4.0f, 0.0f, 20.0f};
    CHECK(mq_physics3d_raycast(w, &longdir, &hit) == MQ_PHYSICS3D_OK);
    CHECK(hit.has_hit == 1);

    // 过滤：layer=2 / mask=2 的查询不应命中 layer=1 的体（交互组双向匹配）。
    mq_physics3d_ray filter{0.0f, 10.0f, 0.0f, 0.0f, -1.0f, 0.0f, 20.0f};
    CHECK(mq_physics3d_raycast_filter(w, &filter, 2u, 2u, &hit) == MQ_PHYSICS3D_OK);
    CHECK(hit.has_hit == 0);

    // 球形 overlap：地面附近应至少命中地面。
    const mq_physics3d_vec3 c{0.0f, 0.0f, 0.0f};
    mq_physics3d_body out[8]{};
    uint32_t count = 0;
    CHECK(mq_physics3d_overlap_sphere(w, &c, 1.0f, 1u, 0xFFFFFFFFu, out, 8, &count) ==
          MQ_PHYSICS3D_OK);
    CHECK(count >= 1);
    mq_physics3d_destroy(w);
}

static void test_removal_and_generation() {
    mq_physics3d_world* w = make_world(16);
    CHECK(w != nullptr);
    if (!w) return;
    add_ground(w);
    mq_physics3d_body b = add_body(w, MQ_PHYSICS3D_BODY_DYNAMIC, MQ_PHYSICS3D_SHAPE_SPHERE,
                                   0.0f, 2.0f, 0.0f);
    CHECK(mq_physics3d_body_valid(w, b) == 1);
    CHECK(mq_physics3d_remove_body(w, b) == MQ_PHYSICS3D_OK);
    CHECK(mq_physics3d_body_valid(w, b) == 0);
    mq_physics3d_body b2 = add_body(w, MQ_PHYSICS3D_BODY_DYNAMIC, MQ_PHYSICS3D_SHAPE_SPHERE,
                                    0.0f, 2.0f, 0.0f);
    CHECK(b2.generation != b.generation);           // 槽位复用 → generation 递增
    CHECK(mq_physics3d_body_valid(w, b) == 0);
    CHECK(mq_physics3d_body_valid(w, b2) == 1);
    CHECK(mq_physics3d_remove_body(w, b) == MQ_PHYSICS3D_ERR_INVALID_HANDLE);
    mq_physics3d_destroy(w);
}

static void test_capsule_and_cylinder() {
    mq_physics3d_world* w = make_world();
    CHECK(w != nullptr);
    if (!w) return;
    add_ground(w);
    // 胶囊（Y 轴）：平躺在支撑面上时中心 y ≈ radius + half_height = 0.25 + 0.5。
    mq_physics3d_body_desc d{};
    d.struct_size = sizeof d;
    d.type = MQ_PHYSICS3D_BODY_DYNAMIC;
    d.shape = MQ_PHYSICS3D_SHAPE_CAPSULE;
    d.position = {0.0f, 3.0f, 0.0f};
    d.rotation = {0, 0, 0, 1};
    d.radius = 0.25f;
    d.half_height = 0.5f;
    d.mass = 1.0f;
    d.friction = 0.9f;
    d.layer = 1;
    d.mask = 0xFFFFFFFFu;
    d.can_sleep = 1;
    mq_physics3d_body capsule{};
    CHECK(mq_physics3d_add_body(w, &d, &capsule) == MQ_PHYSICS3D_OK);

    d.shape = MQ_PHYSICS3D_SHAPE_CYLINDER;
    d.position = {2.0f, 3.0f, 0.0f};
    d.radius = 0.3f;
    d.half_height = 0.5f;
    mq_physics3d_body cylinder{};
    CHECK(mq_physics3d_add_body(w, &d, &cylinder) == MQ_PHYSICS3D_OK);

    for (int i = 0; i < 300; ++i) CHECK(mq_physics3d_step(w) == MQ_PHYSICS3D_OK);
    mq_physics3d_vec3 p{};
    CHECK(mq_physics3d_get_transform(w, capsule, &p, nullptr) == MQ_PHYSICS3D_OK);
    CHECK(p.y > 0.5f && p.y < 1.1f);       // 竖直或侧躺都落在这个范围
    CHECK(mq_physics3d_get_transform(w, cylinder, &p, nullptr) == MQ_PHYSICS3D_OK);
    CHECK(p.y > 0.3f && p.y < 1.1f);
    mq_physics3d_destroy(w);
}

static void test_invalid_args() {
    mq_physics3d_world* defaults = mq_physics3d_create(nullptr);
    CHECK(defaults != nullptr);
    mq_physics3d_destroy(defaults);
    mq_physics3d_world* w = make_world();
    CHECK(w != nullptr);
    if (!w) return;
    mq_physics3d_body out{};
    CHECK(mq_physics3d_add_body(w, nullptr, &out) == MQ_PHYSICS3D_ERR_INVALID_ARG);
    mq_physics3d_body_desc d{};
    d.struct_size = sizeof d;
    d.type = MQ_PHYSICS3D_BODY_DYNAMIC;
    d.shape = MQ_PHYSICS3D_SHAPE_SPHERE;
    d.radius = 0.0f;                                 // 非法半径
    CHECK(mq_physics3d_add_body(w, &d, &out) == MQ_PHYSICS3D_ERR_INVALID_ARG);
    d.radius = 0.5f;
    d.shape = 99;                                    // 未知形状
    CHECK(mq_physics3d_add_body(w, &d, &out) == MQ_PHYSICS3D_ERR_NOT_SUPPORTED);
    mq_physics3d_ray badray{0, 0, 0, 0, 0, 0, 10.0f};
    mq_physics3d_ray_hit hit{};
    CHECK(mq_physics3d_raycast(w, &badray, &hit) == MQ_PHYSICS3D_ERR_INVALID_ARG);
    mq_physics3d_destroy(w);
    mq_physics3d_destroy(nullptr);                   // 幂等
}

int main() {
    // 布局守护：C 结构必须与 Rust #[repr(C)] 一致（Rust 侧有同样的 const assert）。
    static_assert(sizeof(mq_physics3d_vec3) == 12);
    static_assert(sizeof(mq_physics3d_quat) == 16);
    static_assert(sizeof(mq_physics3d_body) == 8);
    static_assert(sizeof(mq_physics3d_config) == 40);
    static_assert(sizeof(mq_physics3d_body_desc) == 116);
    static_assert(sizeof(mq_physics3d_ray) == 28);
    static_assert(sizeof(mq_physics3d_ray_hit) == 40);
    static_assert(sizeof(mq_physics3d_contact) == 24);
    static_assert(sizeof(mq_physics3d_world_stats) == 24);

    CHECK((mq_physics3d_features() & MQ_PHYSICS3D_FEATURE_ROTATION) != 0);
    CHECK((mq_physics3d_features() & MQ_PHYSICS3D_FEATURE_CAPSULE) != 0);
    CHECK((mq_physics3d_features() & MQ_PHYSICS3D_FEATURE_OVERLAP) != 0);

    test_fall_and_contacts();
    test_stack_and_determinism();
    test_rotation_impulse_and_lock();
    test_raycast_overlap_filter();
    test_capsule_and_cylinder();
    test_removal_and_generation();
    test_invalid_args();

    if (g_failures == 0) {
        std::printf("physics3d_test: all checks passed\n");
        return 0;
    }
    std::printf("physics3d_test: %d checks failed\n", g_failures);
    return 1;
}