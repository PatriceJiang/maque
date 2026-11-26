// Rapier 2D 后端测试（仅在 MAQUE_PHYSICS_BACKEND=rapier 时构建）。
// 断言后端无关的物理语义，不做 native 求解器的逐位数值断言。
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

#include "abi/physics.h"

static int g_failures = 0;
#define CHECK(cond)                                                                     \
    do {                                                                                \
        if (!(cond)) {                                                                  \
            std::printf("CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            ++g_failures;                                                               \
        }                                                                               \
    } while (0)

static bool near(float a, float b, float eps = 0.05f) { return std::fabs(a - b) <= eps; }

static mq_physics_world* make_world(int max_bodies = 64) {
    mq_physics_config cfg{};
    cfg.struct_size = sizeof cfg;
    cfg.gravity_y = -900.0f;
    cfg.fixed_dt = 1.0f / 60.0f;
    cfg.solver_iterations = 4;
    cfg.max_bodies = (uint32_t)max_bodies;
    mq_physics_world* w = mq_physics_create(&cfg);
    if (w) mq_physics_set_bounds(w, 0, 0, 320, 240);
    return w;
}

static mq_physics_body add_box(mq_physics_world* w, uint32_t type, float x, float y, float hw,
                               float hh, float friction = 0.4f, float restitution = 0.0f) {
    mq_physics_body_desc d{};
    d.struct_size = sizeof d;
    d.type = type;
    d.shape = MQ_PHYSICS_SHAPE_CUBOID;
    d.x = x; d.y = y;
    d.half_w = hw; d.half_h = hh;
    d.mass = 1.0f;
    d.friction = friction;
    d.restitution = restitution;
    mq_physics_body b{};
    CHECK(mq_physics_add_body(w, &d, &b) == MQ_PHYSICS_OK);
    return b;
}

static mq_physics_body add_ball(mq_physics_world* w, uint32_t type, float x, float y, float r,
                                float friction = 0.4f, float restitution = 0.0f) {
    mq_physics_body_desc d{};
    d.struct_size = sizeof d;
    d.type = type;
    d.shape = MQ_PHYSICS_SHAPE_BALL;
    d.x = x; d.y = y;
    d.radius = r;
    d.mass = 1.0f;
    d.friction = friction;
    d.restitution = restitution;
    mq_physics_body b{};
    CHECK(mq_physics_add_body(w, &d, &b) == MQ_PHYSICS_OK);
    return b;
}

static void test_fall_and_contacts() {
    mq_physics_world* w = make_world();
    CHECK(w != nullptr);
    add_box(w, MQ_PHYSICS_BODY_STATIC, 160, 20, 100, 10);
    mq_physics_body ball = add_ball(w, MQ_PHYSICS_BODY_DYNAMIC, 160, 180, 8);
    for (int i = 0; i < 180; ++i) CHECK(mq_physics_step(w) == MQ_PHYSICS_OK);
    float x = 0, y = 0, vx = 0, vy = 0;
    CHECK(mq_physics_get_transform(w, ball, &x, &y) == MQ_PHYSICS_OK);
    CHECK(mq_physics_get_velocity(w, ball, &vx, &vy) == MQ_PHYSICS_OK);
    CHECK(near(x, 160.0f, 0.5f));
    CHECK(near(y, 38.0f, 1.0f));
    CHECK(near(vy, 0.0f, 0.1f));
    CHECK(mq_physics_contact_count(w) >= 1);
    CHECK(mq_physics_body_count(w) == 2);

    mq_physics_world_stats st{};
    CHECK(mq_physics_stats(w, &st) == MQ_PHYSICS_OK);
    CHECK(st.body_count == 2);
    CHECK(st.collider_count >= 2);
    CHECK(st.step_count == 180);
    CHECK(mq_physics_step_count(w) == 180);

    mq_physics_ray ray{};
    ray.ox = 0; ray.oy = 20; ray.dx = 1; ray.dy = 0; ray.max_toi = 500;
    mq_physics_ray_hit hit{};
    CHECK(mq_physics_raycast(w, &ray, &hit) == MQ_PHYSICS_OK);
    CHECK(hit.has_hit == 1);
    CHECK(near(hit.toi, 60.0f, 0.5f));
    CHECK(near(hit.nx, -1.0f, 0.01f));

    mq_physics_destroy(w);
}

static void test_rotation_impulse_and_properties() {
    mq_physics_world* w = make_world();
    mq_physics_body ball = add_ball(w, MQ_PHYSICS_BODY_DYNAMIC, 100, 120, 8);
    CHECK(mq_physics_set_body_properties(w, ball, 2.0f, 0.1f, 0.2f, 0.0f) == MQ_PHYSICS_OK);
    float mass = 0;
    CHECK(mq_physics_set_body_rotation(w, ball, 0.25f) == MQ_PHYSICS_OK);
    float angle = 0;
    CHECK(mq_physics_get_body_rotation(w, ball, &angle) == MQ_PHYSICS_OK);
    CHECK(near(angle, 0.25f));

    CHECK(mq_physics_set_body_angular_velocity(w, ball, 2.0f) == MQ_PHYSICS_OK);
    for (int i = 0; i < 10; ++i) CHECK(mq_physics_step(w) == MQ_PHYSICS_OK);
    CHECK(mq_physics_get_body_rotation(w, ball, &angle) == MQ_PHYSICS_OK);
    CHECK(angle > 0.25f);
    CHECK(mq_physics_get_body_mass(w, ball, &mass) == MQ_PHYSICS_OK);
    CHECK(near(mass, 2.0f, 0.01f));

    float vx = 0, vy = 0;
    CHECK(mq_physics_apply_impulse(w, ball, 10.0f, 0.0f, 0.0f, 0.0f) == MQ_PHYSICS_OK);
    for (int i = 0; i < 2; ++i) CHECK(mq_physics_step(w) == MQ_PHYSICS_OK);
    CHECK(mq_physics_get_velocity(w, ball, &vx, &vy) == MQ_PHYSICS_OK);
    CHECK(vx > 0.1f);

    CHECK(mq_physics_apply_force(w, ball, 10.0f, 0.0f, 0.0f, 0.0f) == MQ_PHYSICS_OK);
    CHECK(mq_physics_apply_torque(w, ball, 1.0f) == MQ_PHYSICS_OK);
    CHECK(mq_physics_apply_angular_impulse(w, ball, 1.0f) == MQ_PHYSICS_OK);
    CHECK(mq_physics_step(w) == MQ_PHYSICS_OK);

    CHECK(mq_physics_set_body_type(w, ball, MQ_PHYSICS_BODY_STATIC) == MQ_PHYSICS_OK);
    CHECK(mq_physics_set_body_type(w, ball, MQ_PHYSICS_BODY_DYNAMIC) == MQ_PHYSICS_OK);
    CHECK(mq_physics_set_body_ccd(w, ball, 1) == MQ_PHYSICS_OK);
    CHECK(mq_physics_set_body_sleeping(w, ball, 1) == MQ_PHYSICS_OK);
    CHECK(mq_physics_set_body_sleeping(w, ball, 0) == MQ_PHYSICS_OK);

    mq_physics_destroy(w);
}

static void test_capsule_filter_and_sensor() {
    mq_physics_world* w = make_world();
    mq_physics_body_desc cd{};
    cd.struct_size = sizeof cd;
    cd.type = MQ_PHYSICS_BODY_STATIC;
    cd.shape = MQ_PHYSICS_SHAPE_CAPSULE;
    cd.x = 100; cd.y = 120;
    cd.half_w = 10; cd.radius = 5;
    cd.mass = 1; cd.friction = 0.5f; cd.restitution = 0.0f;
    mq_physics_body capsule{};
    CHECK(mq_physics_add_body(w, &cd, &capsule) == MQ_PHYSICS_OK);
    CHECK(mq_physics_set_collider_sensor(w, capsule, 1) == MQ_PHYSICS_OK);
    CHECK(mq_physics_set_collider_filter(w, capsule, 2, 2) == MQ_PHYSICS_OK);

    mq_physics_ray ray{};
    ray.ox = 0; ray.oy = 120; ray.dx = 1; ray.dy = 0; ray.max_toi = 500;
    mq_physics_ray_hit hit{};
    CHECK(mq_physics_raycast_filter(w, &ray, 2, 2, &hit) == MQ_PHYSICS_OK);
    CHECK(hit.has_hit == 1);
    CHECK(hit.body.index == capsule.index);

    mq_physics_ray_hit miss{};
    CHECK(mq_physics_raycast_filter(w, &ray, 1, 1, &miss) == MQ_PHYSICS_OK);
    CHECK(miss.has_hit == 0);

    mq_physics_destroy(w);
}

static void test_joints() {
    mq_physics_world* w = make_world();
    mq_physics_body a = add_box(w, MQ_PHYSICS_BODY_DYNAMIC, 100, 120, 10, 10);
    mq_physics_body b = add_box(w, MQ_PHYSICS_BODY_DYNAMIC, 140, 120, 10, 10);
    mq_physics_joint_desc jd{};
    jd.struct_size = sizeof jd;
    jd.joint_type = 1; // revolute
    jd.anchor_ax = 10; jd.anchor_ay = 0;
    jd.anchor_bx = -10; jd.anchor_by = 0;
    mq_physics_joint joint{};
    CHECK(mq_physics_add_joint(w, a, b, &jd, &joint) == MQ_PHYSICS_OK);
    CHECK(mq_physics_joint_count(w) == 1);
    for (int i = 0; i < 30; ++i) CHECK(mq_physics_step(w) == MQ_PHYSICS_OK);
    CHECK(mq_physics_remove_joint(w, joint) == MQ_PHYSICS_OK);
    CHECK(mq_physics_joint_count(w) == 0);
    mq_physics_destroy(w);
}

static void test_raycast_edges() {
    mq_physics_world* w = make_world();
    mq_physics_body wall = add_box(w, MQ_PHYSICS_BODY_STATIC, 160, 120, 20, 20);
    mq_physics_ray ray{};
    ray.ox = 0; ray.oy = 120; ray.dx = 1; ray.dy = 0; ray.max_toi = 500;
    mq_physics_ray_hit hit{};
    CHECK(mq_physics_raycast(w, &ray, &hit) == MQ_PHYSICS_OK);
    CHECK(hit.has_hit == 1 && hit.body.index == wall.index);
    CHECK(near(hit.toi, 140.0f, 0.5f));

    ray.max_toi = 100;
    CHECK(mq_physics_raycast(w, &ray, &hit) == MQ_PHYSICS_OK);
    CHECK(hit.has_hit == 0);

    ray.oy = 200;
    ray.max_toi = 500;
    CHECK(mq_physics_raycast(w, &ray, &hit) == MQ_PHYSICS_OK);
    CHECK(hit.has_hit == 0);

    ray.ox = 160; ray.oy = 120;
    CHECK(mq_physics_raycast(w, &ray, &hit) == MQ_PHYSICS_OK);
    CHECK(hit.has_hit == 1 && hit.body.index == wall.index);
    CHECK(near(hit.toi, 0.0f, 0.01f));
    mq_physics_destroy(w);
}

static void test_collider_offset_and_combine() {
    mq_physics_world* w = make_world();
    mq_physics_body wall = add_box(w, MQ_PHYSICS_BODY_STATIC, 100, 120, 10, 10);
    CHECK(mq_physics_set_collider_offset(w, wall, 50.0f, 0.0f, 0.0f) == MQ_PHYSICS_OK);
    CHECK(mq_physics_set_collider_combine(w, wall, 3, 3) == MQ_PHYSICS_OK); // Max/Max
    CHECK(mq_physics_step(w) == MQ_PHYSICS_OK);   // parent-relative pose 在 step 后同步到 collider
    mq_physics_ray ray{};
    ray.ox = 0; ray.oy = 120; ray.dx = 1; ray.dy = 0; ray.max_toi = 500;
    mq_physics_ray_hit hit{};
    CHECK(mq_physics_raycast(w, &ray, &hit) == MQ_PHYSICS_OK);
    CHECK(hit.has_hit == 1);
    CHECK(hit.body.index == wall.index);
    CHECK(near(hit.toi, 140.0f, 0.5f));   // 100 + offset 50 - half 10
    CHECK(mq_physics_set_collider_combine(w, wall, 9, 0) == MQ_PHYSICS_ERR_INVALID_ARG);
    mq_physics_destroy(w);
}

static void test_overlap_query() {
    mq_physics_world* w = make_world();
    mq_physics_body wall = add_box(w, MQ_PHYSICS_BODY_STATIC, 100, 120, 10, 10);
    CHECK(mq_physics_set_collider_filter(w, wall, 1, 0xFFFFFFFFu) == MQ_PHYSICS_OK);
    mq_physics_body hits[4]{};
    uint32_t count = 0;
    CHECK(mq_physics_overlap_shape(w, 100, 120, MQ_PHYSICS_SHAPE_BALL, 15, 0, 0, 1, 0xFFFFFFFFu,
                                   hits, 4, &count) == MQ_PHYSICS_OK);
    CHECK(count == 1);
    CHECK(hits[0].index == wall.index);
    count = 0;
    CHECK(mq_physics_overlap_shape(w, 0, 0, MQ_PHYSICS_SHAPE_BALL, 15, 0, 0, 1, 0xFFFFFFFFu,
                                   hits, 4, &count) == MQ_PHYSICS_OK);
    CHECK(count == 0);
    count = 0;   // layer 2 / mask 2 与默认 layer 1 不相交
    CHECK(mq_physics_overlap_shape(w, 100, 120, MQ_PHYSICS_SHAPE_BALL, 15, 0, 0, 2, 2,
                                   hits, 4, &count) == MQ_PHYSICS_OK);
    CHECK(count == 0);
    count = 0;
    CHECK(mq_physics_overlap_shape(w, 100, 120, MQ_PHYSICS_SHAPE_CUBOID, 0, 15, 15, 1,
                                   0xFFFFFFFFu, hits, 4, &count) == MQ_PHYSICS_OK);
    CHECK(count == 1);
    count = 0;
    CHECK(mq_physics_overlap_shape(w, 100, 120, MQ_PHYSICS_SHAPE_CAPSULE, 12, 0, 5, 1,
                                   0xFFFFFFFFu, hits, 4, &count) == MQ_PHYSICS_OK);
    CHECK(count == 1);
    count = 0;
    CHECK(mq_physics_overlap_shape(w, 100, 120, 9, 15, 15, 15, 1, 0xFFFFFFFFu, hits, 4,
                                   &count) == MQ_PHYSICS_ERR_INVALID_ARG);
    mq_physics_destroy(w);
}

static void test_character_controller() {
    mq_physics_world* w = make_world();
    add_box(w, MQ_PHYSICS_BODY_STATIC, 100, 50, 100, 10);
    mq_physics_body hero = add_box(w, MQ_PHYSICS_BODY_KINEMATIC, 100, 100, 8, 16);
    CHECK(mq_physics_step(w) == MQ_PHYSICS_OK);       // 让 broadphase 收录 collider
    float dx = 0, dy = 0, nx = 0, ny = 0;
    uint32_t flags = 0;
    CHECK(mq_physics_character_move(w, hero, 0, -50, 0, 1, 45, 8, 4,
                                    &dx, &dy, &flags, &nx, &ny) == MQ_PHYSICS_OK);
    CHECK(dy < -20.0f);                                // 从 y=100 下落到地面附近
    CHECK((flags & 1u) != 0u);                          // grounded
    CHECK(ny > 0.5f);
    float x = 0, y = 0;
    CHECK(mq_physics_get_transform(w, hero, &x, &y) == MQ_PHYSICS_OK);
    CHECK(y < 80.0f && y > 70.0f);
    mq_physics_destroy(w);
}

static void test_snapshot_and_determinism() {
    mq_physics_world* a = make_world();
    add_box(a, MQ_PHYSICS_BODY_STATIC, 160, 20, 100, 10);
    mq_physics_body ball = add_ball(a, MQ_PHYSICS_BODY_DYNAMIC, 160, 180, 8);
    for (int i = 0; i < 90; ++i) CHECK(mq_physics_step(a) == MQ_PHYSICS_OK);
    CHECK(mq_physics_set_body_rotation(a, ball, 0.5f) == MQ_PHYSICS_OK);
    CHECK(mq_physics_set_body_angular_velocity(a, ball, 1.0f) == MQ_PHYSICS_OK);

    size_t size = mq_physics_state_size(a);
    std::vector<unsigned char> blob(size);
    CHECK(mq_physics_save_state(a, blob.data(), blob.size()) == size);

    mq_physics_world* b = make_world();
    CHECK(mq_physics_load_state(b, blob.data(), blob.size()) == MQ_PHYSICS_OK);
    float ax = 0, ay = 0, bx = 0, by = 0, aa = 0, ba = 0;
    CHECK(mq_physics_get_transform(a, ball, &ax, &ay) == MQ_PHYSICS_OK);
    CHECK(mq_physics_get_transform(b, ball, &bx, &by) == MQ_PHYSICS_OK);
    CHECK(mq_physics_get_body_rotation(a, ball, &aa) == MQ_PHYSICS_OK);
    CHECK(mq_physics_get_body_rotation(b, ball, &ba) == MQ_PHYSICS_OK);
    CHECK(near(ax, bx));
    CHECK(near(ay, by));
    CHECK(near(aa, ba));
    CHECK(mq_physics_checksum(a) == mq_physics_checksum(b));

    mq_physics_world* c = make_world();
    mq_physics_world* d = make_world();
    for (mq_physics_world* w : {c, d}) {
        add_box(w, MQ_PHYSICS_BODY_STATIC, 160, 20, 100, 10);
        add_ball(w, MQ_PHYSICS_BODY_DYNAMIC, 160, 180, 8);
        for (int i = 0; i < 120; ++i) CHECK(mq_physics_step(w) == MQ_PHYSICS_OK);
    }
    CHECK(mq_physics_checksum(c) == mq_physics_checksum(d));
    mq_physics_destroy(a);
    mq_physics_destroy(b);
    mq_physics_destroy(c);
    mq_physics_destroy(d);
}

int main() {
    CHECK((mq_physics_features() & MQ_PHYSICS_FEATURE_ROTATION) != 0);
    CHECK((mq_physics_features() & MQ_PHYSICS_FEATURE_JOINTS) != 0);
    test_fall_and_contacts();
    test_rotation_impulse_and_properties();
    test_capsule_filter_and_sensor();
    test_raycast_edges();
    test_collider_offset_and_combine();
    test_overlap_query();
    test_character_controller();
    test_joints();
    test_snapshot_and_determinism();
    if (g_failures == 0) {
        std::printf("physics_rapier_test: all checks passed\n");
        return 0;
    }
    std::printf("physics_rapier_test: %d checks failed\n", g_failures);
    return 1;
}