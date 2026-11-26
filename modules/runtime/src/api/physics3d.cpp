/* 宿主 API · 3D 物理（maque.physics3d；stub 构建全部返回 -1 / 0）
 *
 * 与 2D `api/physics.cpp` 同构：语义在 runtime，脚本只表达玩法。
 * 实体 ↔ 3D 体映射来自 physics.RigidBody3D + physics.Collider3D 组件（装配期建体）。
 */
#include "../runtime_engine.h"

#include <cmath>

using namespace maque::rt;

namespace host {

namespace {

int body_of(Engine* eng, float id, mq_physics3d_body* out) {
    if (!eng || !eng->physics3d) return 0;
    return eng->physics3d_body_of_entity((int)id, out);
}

math::Vec3 vec3_of(mq_physics3d_vec3 v) {
    return {v.x, v.y, v.z};
}

}  // namespace

float physics3d_body_count(void* ctx) {
    auto* eng = (Engine*)ctx;
    if (!eng || !eng->physics3d) return -1.0F;
    return (float)mq_physics3d_body_count(eng->physics3d);
}

float physics3d_apply_impulse(void* ctx, float id, math::Vec3 impulse) {
    auto* eng = (Engine*)ctx;
    mq_physics3d_body body{};
    if (!body_of(eng, id, &body)) return -1.0F;
    const mq_physics3d_vec3 v{impulse.x, impulse.y, impulse.z};
    return mq_physics3d_apply_impulse(eng->physics3d, body, &v, nullptr) == MQ_PHYSICS3D_OK
               ? 1.0F
               : -1.0F;
}

float physics3d_apply_force(void* ctx, float id, math::Vec3 force) {
    auto* eng = (Engine*)ctx;
    mq_physics3d_body body{};
    if (!body_of(eng, id, &body)) return -1.0F;
    const mq_physics3d_vec3 v{force.x, force.y, force.z};
    return mq_physics3d_apply_force(eng->physics3d, body, &v, nullptr) == MQ_PHYSICS3D_OK
               ? 1.0F
               : -1.0F;
}

float physics3d_set_velocity(void* ctx, float id, math::Vec3 velocity) {
    auto* eng = (Engine*)ctx;
    mq_physics3d_body body{};
    if (!body_of(eng, id, &body)) return -1.0F;
    const mq_physics3d_vec3 v{velocity.x, velocity.y, velocity.z};
    return mq_physics3d_set_velocity(eng->physics3d, body, &v, nullptr) == MQ_PHYSICS3D_OK
               ? 1.0F
               : -1.0F;
}

math::Vec3 physics3d_get_velocity(void* ctx, float id) {
    auto* eng = (Engine*)ctx;
    mq_physics3d_body body{};
    if (!body_of(eng, id, &body)) return {0.0F, 0.0F, 0.0F};
    mq_physics3d_vec3 lin{};
    if (mq_physics3d_get_velocity(eng->physics3d, body, &lin, nullptr) != MQ_PHYSICS3D_OK)
        return {0.0F, 0.0F, 0.0F};
    return vec3_of(lin);
}

math::Vec3 physics3d_get_angular_velocity(void* ctx, float id) {
    auto* eng = (Engine*)ctx;
    mq_physics3d_body body{};
    if (!body_of(eng, id, &body)) return {0.0F, 0.0F, 0.0F};
    mq_physics3d_vec3 ang{};
    if (mq_physics3d_get_velocity(eng->physics3d, body, nullptr, &ang) != MQ_PHYSICS3D_OK)
        return {0.0F, 0.0F, 0.0F};
    return vec3_of(ang);
}

float physics3d_teleport(void* ctx, float id, math::Vec3 position) {
    auto* eng = (Engine*)ctx;
    mq_physics3d_body body{};
    if (!body_of(eng, id, &body)) return -1.0F;
    const mq_physics3d_vec3 p{position.x, position.y, position.z};
    return mq_physics3d_set_transform(eng->physics3d, body, &p, nullptr) == MQ_PHYSICS3D_OK
               ? 1.0F
               : -1.0F;
}

/* 射线：命中结果缓存到 Engine（physics3d_hit_point/hit_normal 读最近一次）。 */
float physics3d_raycast(void* ctx, float ox, float oy, float oz, float dx, float dy, float dz,
                        float max_distance) {
    auto* eng = (Engine*)ctx;
    if (!eng || !eng->physics3d) return -1.0F;
    eng->physics3d_last_hit = {};
    if (!(max_distance > 0.0F)) max_distance = 1.0e9F;
    mq_physics3d_ray ray{ox, oy, oz, dx, dy, dz, max_distance};
    mq_physics3d_ray_hit hit{};
    if (mq_physics3d_raycast(eng->physics3d, &ray, &hit) != MQ_PHYSICS3D_OK) return -1.0F;
    if (!hit.has_hit) return -1.0F;
    for (const auto& [eid, body] : eng->physics3d_role_bodies) {
        if (body.index == hit.body.index) {
            eng->physics3d_last_hit.entity = eid;
            break;
        }
    }
    eng->physics3d_last_hit.point = vec3_of(hit.point);
    eng->physics3d_last_hit.normal = vec3_of(hit.normal);
    return (float)eng->physics3d_last_hit.entity;
}

math::Vec3 physics3d_hit_point(void* ctx) {
    auto* eng = (Engine*)ctx;
    return eng ? eng->physics3d_last_hit.point : math::Vec3{0.0F, 0.0F, 0.0F};
}

math::Vec3 physics3d_hit_normal(void* ctx) {
    auto* eng = (Engine*)ctx;
    return eng ? eng->physics3d_last_hit.normal : math::Vec3{0.0F, 0.0F, 0.0F};
}

float physics3d_contact_count(void* ctx) {
    auto* eng = (Engine*)ctx;
    if (!eng) return 0.0F;
    eng->physics3d_refresh_contacts();
    return (float)eng->physics3d_contacts.size();
}

bool physics3d_contact_pair(void* ctx, float i) {
    auto* eng = (Engine*)ctx;
    if (!eng) return false;
    eng->physics3d_refresh_contacts();
    const int k = (int)i;
    if (k < 0 || (size_t)k >= eng->physics3d_contacts.size()) return false;
    const auto& c = eng->physics3d_contacts[(size_t)k];
    return c.a >= 0 && c.b >= 0;
}

float physics3d_contact_a(void* ctx, float i) {
    auto* eng = (Engine*)ctx;
    if (!eng) return -1.0F;
    eng->physics3d_refresh_contacts();
    const int k = (int)i;
    return (k >= 0 && (size_t)k < eng->physics3d_contacts.size())
               ? (float)eng->physics3d_contacts[(size_t)k].a
               : -1.0F;
}

float physics3d_contact_b(void* ctx, float i) {
    auto* eng = (Engine*)ctx;
    if (!eng) return -1.0F;
    eng->physics3d_refresh_contacts();
    const int k = (int)i;
    return (k >= 0 && (size_t)k < eng->physics3d_contacts.size())
               ? (float)eng->physics3d_contacts[(size_t)k].b
               : -1.0F;
}

math::Vec3 physics3d_contact_normal(void* ctx, float i) {
    auto* eng = (Engine*)ctx;
    if (!eng) return {0.0F, 0.0F, 0.0F};
    eng->physics3d_refresh_contacts();
    const int k = (int)i;
    if (k < 0 || (size_t)k >= eng->physics3d_contacts.size()) return {0.0F, 0.0F, 0.0F};
    return eng->physics3d_contacts[(size_t)k].normal;
}

}  // namespace host