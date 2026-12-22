/* 3D 物理系统（maque.physics3d / Rapier3D；plans/13 阶段 3D）
 *
 * 与 2D `systems/physics.cpp` 并存但独立：
 *   · 组件：physics.RigidBody3D（role physics_body3d）+ physics.Collider3D（role physics_collider3d）
 *   · 装配期按 role 建体（世界坐标 = node world matrix 的平移/旋转）
 *   · 帧内 mq_physics3d_step 后把 Dynamic 体的位姿写回 scene.Transform3D.local
 *     （parent 逆变换补偿；世界矩阵由 Scene::update_world3d 重算）
 *   · stub 构建（MAQUE_PHYSICS3D_BACKEND=none）features=0：不建世界，全链路静默跳过
 *
 * 单位：米/秒/千克；世界 y 向上（与 3D 渲染一致）。2D 的像素重力（gravity_y）不参与。
 */
#include "../runtime_engine.h"

#include "math/mq_math.h"   // to_euler_xyz（四元数 → Transform3D 的 XYZ 欧拉）

#include <algorithm>
#include <cmath>
#include <vector>

namespace maque::rt {

namespace {

const mq_type_desc* role_desc_of(SceneNode* e, uint32_t role) {
    if (!e) return nullptr;
    for (auto& [tid, blob] : e->comps) {
        (void)tid;
        const mq_type_desc* d = blob.desc;
        if (d && (d->role & role)) return d;
    }
    return nullptr;
}

template <typename T>
T* component_of(SceneNode* e) {
    if (!e) return nullptr;
    for (auto& [tid, blob] : e->comps) {
        (void)tid;
        if (auto* p = as_component_mut<T>(blob.desc, blob.data())) return p;
    }
    return nullptr;
}

uint32_t map_body_type(physics::BodyType t) {
    switch (t) {
        case physics::BodyType::Dynamic: return MQ_PHYSICS3D_BODY_DYNAMIC;
        case physics::BodyType::Kinematic: return MQ_PHYSICS3D_BODY_KINEMATIC;
        default: return MQ_PHYSICS3D_BODY_STATIC;
    }
}

bool map_shape(physics::ShapeType3D s, uint32_t* out) {
    switch (s) {
        case physics::ShapeType3D::Sphere: *out = MQ_PHYSICS3D_SHAPE_SPHERE; return true;
        case physics::ShapeType3D::Cuboid: *out = MQ_PHYSICS3D_SHAPE_CUBOID; return true;
        case physics::ShapeType3D::Capsule: *out = MQ_PHYSICS3D_SHAPE_CAPSULE; return true;
        case physics::ShapeType3D::Cylinder: *out = MQ_PHYSICS3D_SHAPE_CYLINDER; return true;
        default: return false;
    }
}

math::Vec3 node_world_position(const SceneNode* e) {
    return {e->world_m[12], e->world_m[13], e->world_m[14]};
}

math::Quat quat_identity_or(const math::Quat& q) {
    const float len2 = q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w;
    if (!(len2 > 1.0e-12F)) return {0.0F, 0.0F, 0.0F, 1.0F};
    return q;
}

void warn_once(bool& flag, const char* msg) {
    if (flag) return;
    flag = true;
    std::print(stderr, "runtime: {}\n", msg);
}

}  // namespace

int Engine::physics3d_body_of_entity(int id, mq_physics3d_body* out) const {
    for (const auto& [eid, body] : physics3d_role_bodies) {
        if (eid == id) {
            if (out) *out = body;
            return 1;
        }
    }
    return 0;
}

bool Engine::physics3d_add_entity_body(int id) {
    if (!physics3d) return false;                            // 未编译/建世界失败
    SceneNode* e = scene ? scene->at(id) : nullptr;
    if (!e) return false;
    if (physics3d_body_of_entity(id, nullptr)) return true;   // 已建体

    auto* body_blob = comp_by_role(*this, id, MQ_ROLE_PHYSICS_BODY3D);
    if (!body_blob) return false;
    const mq_type_desc* bd = role_desc_of(e, MQ_ROLE_PHYSICS_BODY3D);
    auto* rb = bd ? as_component_mut<physics::RigidBody3D>(bd, body_blob->data()) : nullptr;
    if (!rb) return false;

    auto* col_blob = comp_by_role(*this, id, MQ_ROLE_PHYSICS_COLLIDER3D);
    const mq_type_desc* cd = role_desc_of(e, MQ_ROLE_PHYSICS_COLLIDER3D);
    auto* col = (cd && col_blob) ? as_component<physics::Collider3D>(cd, col_blob->data()) : nullptr;
    static bool warned_no_collider = false;
    if (!col) {
        warn_once(warned_no_collider,
                  "physics.RigidBody3D 缺少同实体的 physics.Collider3D；该实体不建 3D 体");
        return false;
    }

    uint32_t shape = 0;
    if (!map_shape(col->shape_type, &shape)) {
        static bool warned_shape = false;
        warn_once(warned_shape,
                  "physics.Collider3D.shape_type=Convex/TriMesh 在 3D 物理首版不支持；该实体跳过");
        return false;
    }

    // 仅在该实体 Transform3D 标记脏时刷新派生矩阵（批量建体由调用方统一刷新，避免 O(N^2)）。
    if (auto* t3 = component_of<scene::Transform3D>(e); t3 && t3->world_dirty) {
        scene->update_world3d(*this);
    }
    const math::Vec3 wp = node_world_position(e);
    const math::Quat wq = quat_from_m4(e->world_m);

    mq_physics3d_body_desc d{};
    d.struct_size = (uint32_t)sizeof d;
    d.type = map_body_type(rb->body_type);
    d.shape = shape;
    d.position = {wp.x, wp.y, wp.z};
    d.rotation = {wq.x, wq.y, wq.z, wq.w};
    d.linear_velocity = {rb->linear_velocity.x, rb->linear_velocity.y, rb->linear_velocity.z};
    d.angular_velocity = {rb->angular_velocity.x, rb->angular_velocity.y, rb->angular_velocity.z};
    d.radius = col->radius;
    d.half_extents = {col->half_extents.x, col->half_extents.y, col->half_extents.z};
    d.half_height = col->half_height;
    d.mass = rb->mass;
    d.friction = col->friction;
    d.restitution = col->restitution;
    d.layer = col->collision_layer;
    d.mask = col->collision_mask;
    d.sensor = col->is_sensor ? 1u : 0u;
    d.can_sleep = rb->can_sleep ? 1u : 0u;
    d.flags = 0;
    if (rb->locked_translation & 1u) d.flags |= MQ_PHYSICS3D_BF_LOCK_TRANS_X;
    if (rb->locked_translation & 2u) d.flags |= MQ_PHYSICS3D_BF_LOCK_TRANS_Y;
    if (rb->locked_translation & 4u) d.flags |= MQ_PHYSICS3D_BF_LOCK_TRANS_Z;
    if (rb->locked_rotation & 1u) d.flags |= MQ_PHYSICS3D_BF_LOCK_ROT_X;
    if (rb->locked_rotation & 2u) d.flags |= MQ_PHYSICS3D_BF_LOCK_ROT_Y;
    if (rb->locked_rotation & 4u) d.flags |= MQ_PHYSICS3D_BF_LOCK_ROT_Z;
    if (rb->locked_rotation == 7u) d.flags |= MQ_PHYSICS3D_BF_LOCK_ROTATION;
    if (rb->ccd_enabled) d.flags |= MQ_PHYSICS3D_BF_CCD;

    mq_physics3d_body out{};
    const int rc = mq_physics3d_add_body(physics3d, &d, &out);
    if (rc != MQ_PHYSICS3D_OK) {
        std::print(stderr, "runtime: entity {} '{}' 建 3D 体失败（rc={}，shape={}）\n",
                   id, e->name.c_str(), rc, (int)col->shape_type);
        return false;
    }
    if (physics3d_features & MQ_PHYSICS3D_FEATURE_BODY_PROPERTIES) {
        mq_physics3d_set_body_properties(physics3d, out, rb->mass, rb->linear_damping,
                                         rb->angular_damping, rb->gravity_scale);
        if (rb->ccd_enabled) mq_physics3d_set_body_ccd(physics3d, out, 1);
    }
    if (physics3d_features & MQ_PHYSICS3D_FEATURE_COLLIDER_OFFSET) {
        const math::Quat oq = quat_identity_or(col->offset_rotation);
        const bool has_offset = col->offset_position.x != 0.0F || col->offset_position.y != 0.0F ||
                                col->offset_position.z != 0.0F ||
                                oq.x != 0.0F || oq.y != 0.0F || oq.z != 0.0F || oq.w != 1.0F;
        if (has_offset) {
            const mq_physics3d_vec3 p{col->offset_position.x, col->offset_position.y,
                                      col->offset_position.z};
            const mq_physics3d_quat q{oq.x, oq.y, oq.z, oq.w};
            mq_physics3d_set_collider_offset(physics3d, out, &p, &q);
        }
    }
    rb->body_handle = ((uint64_t)out.generation << 32) | (uint64_t)out.index;
    physics3d_role_bodies.emplace_back(id, out);
    return true;
}

bool Engine::physics3d_create_world() {
    if (physics3d) return true;
    if (!scene || physics3d_features == 0) return false;
    mq_physics3d_config cfg{};
    cfg.struct_size = (uint32_t)sizeof cfg;
    cfg.gravity_x = scene->desc.gravity_3d.x;
    cfg.gravity_y = scene->desc.gravity_3d.y;
    cfg.gravity_z = scene->desc.gravity_3d.z;
    cfg.fixed_dt = 1.0F / 60.0F;
    cfg.solver_iterations = 4;
    cfg.max_bodies = 1024;
    cfg.seed = scene->desc.seed;
    physics3d = mq_physics3d_create(&cfg);
    return physics3d != nullptr;
}

void Engine::physics3d_components_setup() {
    physics3d_role_bodies.clear();
    physics3d_contacts.clear();
    physics3d_contacts_dirty = true;
    physics3d_last_hit = {};
    physics3d_features = mq_physics3d_features();
    if (physics3d) {
        mq_physics3d_destroy(physics3d);
        physics3d = nullptr;
    }
    if (!scene) return;

    std::vector<int> ids;
    scene->collect_preorder(ids);
    bool has_3d = false;
    for (int id : ids) {
        if (comp_by_role(*this, id, MQ_ROLE_PHYSICS_BODY3D)) {
            has_3d = true;
            break;
        }
    }
    if (physics3d_features == 0) {
        if (has_3d) {
            static bool warned = false;
            warn_once(warned,
                      "场景含 3D 物理组件，但本构建未启用 Rapier3D（MAQUE_PHYSICS3D_BACKEND=none）；"
                      "3D 刚体不会模拟（physics3d_* 返回 -1）");
        }
        return;
    }
    /* 世界**总是**在装配期建好（即使当前没有 3D 组件）：运行期 entity_spawn 后挂
     * physics.RigidBody3D/Collider3D 也能在下一帧补建体（与 2D 路径一致）。 */
    if (!physics3d_create_world()) {
        std::print(stderr, "runtime: mq_physics3d_create 失败；3D 物理禁用\n");
        return;
    }
    if (!has_3d) return;

    scene->update_world3d(*this);
    for (int id : ids) physics3d_add_entity_body(id);
    std::sort(physics3d_role_bodies.begin(), physics3d_role_bodies.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });
    std::print("runtime: {} 3D physics body(ies) (features=0x{:x}, gravity=({:.2f},{:.2f},{:.2f}))\n",
               physics3d_role_bodies.size(), physics3d_features, scene->desc.gravity_3d.x,
               scene->desc.gravity_3d.y, scene->desc.gravity_3d.z);
}

void Engine::physics3d_components_sync() {
    if (!scene || !physics3d) return;
    scene->update_world3d(*this);
    std::vector<int> ids;
    scene->collect_preorder(ids);
    for (int id : ids) physics3d_add_entity_body(id);
    for (auto it = physics3d_role_bodies.begin(); it != physics3d_role_bodies.end();) {
        SceneNode* e = scene->at(it->first);
        const bool still = e && comp_by_role(*this, it->first, MQ_ROLE_PHYSICS_BODY3D);
        if (!still) {
            mq_physics3d_remove_body(physics3d, it->second);
            it = physics3d_role_bodies.erase(it);
        } else {
            ++it;
        }
    }
    std::sort(physics3d_role_bodies.begin(), physics3d_role_bodies.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });
}

void Engine::physics3d_sync_kinematic() {
    if (!scene || !physics3d) return;
    for (auto& [id, body] : physics3d_role_bodies) {
        SceneNode* e = scene->at(id);
        if (!e) continue;
        auto* rb = component_of<physics::RigidBody3D>(e);
        if (!rb || rb->body_type != physics::BodyType::Kinematic) continue;
        const math::Vec3 wp = node_world_position(e);
        const math::Quat wq = quat_from_m4(e->world_m);
        const mq_physics3d_vec3 p{wp.x, wp.y, wp.z};
        const mq_physics3d_quat q{wq.x, wq.y, wq.z, wq.w};
        mq_physics3d_set_transform(physics3d, body, &p, &q);
    }
}

void Engine::physics3d_components_step(float) {
    if (!scene || !physics3d) return;
    /* 同步增删刚体：清理已销毁/卸载实体的 3D 物理刚体，杜绝幽灵碰撞体与槽位泄漏。 */
    physics3d_components_sync();
    if (physics3d_role_bodies.empty()) return;

    // Kinematic 由实体驱动；step 前同步，避免求解器用上一帧位姿。
    physics3d_sync_kinematic();
    if (!physics3d_stepped_frame) {
        mq_physics3d_step(physics3d);
        physics3d_stepped_frame = true;
        physics3d_contacts_dirty = true;
    }

    for (auto& [id, body] : physics3d_role_bodies) {
        SceneNode* e = scene->at(id);
        if (!e) continue;
        auto* rb = component_of<physics::RigidBody3D>(e);
        mq_physics3d_vec3 pos{};
        mq_physics3d_quat rot{};
        if (mq_physics3d_get_transform(physics3d, body, &pos, &rot) != MQ_PHYSICS3D_OK) continue;

        mq_physics3d_vec3 lin{};
        mq_physics3d_vec3 ang{};
        if (mq_physics3d_get_velocity(physics3d, body, &lin, &ang) == MQ_PHYSICS3D_OK && rb) {
            rb->linear_velocity = {lin.x, lin.y, lin.z};
            rb->angular_velocity = {ang.x, ang.y, ang.z};
        }

        const bool dynamic = rb && rb->body_type == physics::BodyType::Dynamic;
        if (!dynamic) continue;

        auto* t3 = component_of<scene::Transform3D>(e);
        if (!t3) {
            static bool warned_no_transform = false;
            warn_once(warned_no_transform,
                      "3D 物理实体缺少 scene.Transform3D；位姿无法写回（请挂 Transform3D）");
            continue;
        }

        /* 世界位姿 → 局部（父链逆变换）。缩放不参与物理；写回只改 position/rotation，
         * 保留组件原有 scale。 */
        float body_m[16];
        const float q[4] = {rot.x, rot.y, rot.z, rot.w};
        m4_from_quat_trs(math::Vec3{pos.x, pos.y, pos.z}, q, math::Vec3{1.0F, 1.0F, 1.0F}, body_m);
        float local_m[16];
        if (e->parent >= 0) {
            if (SceneNode* p = scene->at(e->parent)) {
                float inv[16];
                if (m4_invert(p->world_m, inv)) m4_mul(inv, body_m, local_m);
                else std::memcpy(local_m, body_m, sizeof local_m);
            } else {
                std::memcpy(local_m, body_m, sizeof local_m);
            }
        } else {
            std::memcpy(local_m, body_m, sizeof local_m);
        }
        t3->local.position = {local_m[12], local_m[13], local_m[14]};
        t3->local.rotation = math::to_euler_xyz(quat_from_m4(local_m));
        t3->world_dirty = 1;
    }
    // 位姿写回后立刻重算派生矩阵：脚本本帧读 node_world_position、渲染提取都看到新位置。
    scene->update_world3d(*this);
}

void Engine::physics3d_refresh_contacts() {
    if (!physics3d_contacts_dirty) return;
    physics3d_contacts_dirty = false;
    physics3d_contacts.clear();
    if (!physics3d) return;
    const uint32_t n = mq_physics3d_contact_count(physics3d);
    physics3d_contacts.reserve(n);
    for (uint32_t i = 0; i < n; ++i) {
        mq_physics3d_contact c{};
        Physics3dContactEntities ce;
        if (mq_physics3d_contact_at(physics3d, i, &c) != MQ_PHYSICS3D_OK) {
            physics3d_contacts.push_back(ce);
            continue;
        }
        for (const auto& [eid, body] : physics3d_role_bodies) {
            if (body.index == c.a_index) ce.a = eid;
            if (body.index == c.b_index) ce.b = eid;
        }
        ce.normal = {c.normal.x, c.normal.y, c.normal.z};
        physics3d_contacts.push_back(ce);
    }
}

}  // namespace maque::rt
