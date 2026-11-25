/* 物理系统（docs/15 §3）：组件建体、逐帧步进与变换回写、接触查询缓存
 *
 * 从 runtime.cpp 拆出（plans/25 第 1 阶段，纯搬运）；Rapier 后端接入时补：
 *   · Kinematic 正确映射（此前被建成 Dynamic）
 *   · 运行期新增实体补建体 / 销毁实体清体
 *   · 扩展接口（质量/阻尼/旋转/传感器/过滤/胶囊）按 capability 使用
 *   · 渲染写回角度；Kinematic 由实体位置驱动
 */
#include "../runtime_engine.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace maque::rt {

namespace {

const mq_type_desc* role_desc(SceneNode* e, uint32_t role) {
    if (!e) return nullptr;
    for (auto& [tid, blob] : e->comps) {
        const mq_type_desc* d = blob.desc;
        if (d && (d->role & role)) return d;
    }
    return nullptr;
}

uint32_t entity_body_type(SceneNode* e) {
    const mq_type_desc* d = role_desc(e, MQ_ROLE_PHYSICS_BODY);
    if (!d) return MQ_PHYSICS_BODY_STATIC;
    auto it = e->comps.find(d->type_id);
    if (it == e->comps.end()) return MQ_PHYSICS_BODY_STATIC;
    if (const auto* rb = as_component<physics::RigidBody>(d, it->second.data()))
        return (uint32_t)rb->body_type;
    return MQ_PHYSICS_BODY_STATIC;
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

float world_angle_of(Scene* scene, SceneNode* e) {
    if (!e) return 0.0F;
    float a = e->angle;
    if (e->parent >= 0) {
        if (SceneNode* p = scene->at(e->parent)) a += p->world_angle;
    }
    return a;
}

} // namespace

bool Engine::physics_add_entity_body(int id) {
    SceneNode* e = scene ? scene->at(id) : nullptr;
    if (!e) return false;
    for (const auto& [eid, body] : physics_role_bodies) {
        (void)body;
        if (eid == id) return true;              // 已建体
    }
    auto* body_blob = comp_by_role(*this, id, MQ_ROLE_PHYSICS_BODY);
    if (!body_blob) return false;
    const mq_type_desc* bd = role_desc(e, MQ_ROLE_PHYSICS_BODY);
    const auto* rb = bd ? as_component<physics::RigidBody>(bd, body_blob->data()) : nullptr;
    if (!rb) return false;

    /* BodyType: Static=0 / Kinematic=1 / Dynamic=2。此前 Kinematic 被错误建成
     * Dynamic（注释还写"按 static 处理"），组件路径实际无法表达 Kinematic。 */
    const uint32_t body_type = rb->body_type == physics::BodyType::Static
                                   ? MQ_PHYSICS_BODY_STATIC
                                   : (rb->body_type == physics::BodyType::Kinematic
                                          ? MQ_PHYSICS_BODY_KINEMATIC
                                          : MQ_PHYSICS_BODY_DYNAMIC);

    double shape_type = 0.0, friction = 0.5, restitution = 0.0;
    double radius = 0.0, hw = 0.0, hh = 0.0;
    bool sensor = false;
    uint32_t layer = 1, mask = 0xFFFFFFFFu;
    if (auto* col = comp_by_role(*this, id, MQ_ROLE_PHYSICS_COLLIDER)) {
        const mq_type_desc* cd = role_desc(e, MQ_ROLE_PHYSICS_COLLIDER);
        if (const auto* collider = cd ? as_component<physics::Collider>(cd, col->data()) : nullptr) {
            shape_type = (double)collider->shape_type;
            radius = collider->radius;
            friction = collider->friction;
            restitution = collider->restitution;
            hw = collider->half_extents.x;
            hh = collider->half_extents.y;
            sensor = collider->is_sensor;
            layer = collider->collision_layer;
            mask = collider->collision_mask;
            if (shape_type == 2.0) {             // Capsule：轴向半高在 half_height
                hw = collider->half_height;
                hh = 0.0;
            } else if (shape_type == 3.0) {      // Cylinder：2D 下按盒处理
                hh = collider->half_height;
            }
        }
    }

    /* 形状按声明的 shape_type 决定，而不是靠"radius 是否 > 0"猜。 */
    uint32_t shape = MQ_PHYSICS_SHAPE_CUBOID;
    if (shape_type == 1.0) {
        shape = MQ_PHYSICS_SHAPE_BALL;
        hw = hh = 0.0;
        if (radius <= 0.0) {
            std::print(stderr, "runtime: entity {} '{}' 的 Collider 是 Circle 但 radius<=0；已按 8 兜底\n",
                       id, e->name);
            radius = 8.0;
        }
    } else if (shape_type == 2.0) {
        if ((physics_features & MQ_PHYSICS_FEATURE_CAPSULE) && radius > 0.0 && hw > 0.0) {
            shape = MQ_PHYSICS_SHAPE_CAPSULE;
        } else {
            /* 后端不支持胶囊，或尺寸非法：退化为圆（旧行为）。 */
            shape = MQ_PHYSICS_SHAPE_BALL;
            hw = hh = 0.0;
            if (radius <= 0.0) radius = 8.0;
            if (physics_features & MQ_PHYSICS_FEATURE_CAPSULE)
                std::print(stderr, "runtime: entity {} '{}' 的 Capsule 尺寸非法（radius={:.2f} half_height={:.2f}）；已按圆处理\n",
                           id, e->name, radius, hw);
        }
    } else if (shape_type >= 4.0) {
        std::print(stderr, "runtime: entity {} '{}' 的 Collider.shape_type={} 在 2D 求解器下不支持；"
                           "已按 Box 处理\n", id, e->name, (int)shape_type);
        shape = MQ_PHYSICS_SHAPE_CUBOID;
    } else {
        shape = MQ_PHYSICS_SHAPE_CUBOID;
    }
    if (shape == MQ_PHYSICS_SHAPE_CUBOID && (hw <= 0.0 || hh <= 0.0)) {
        std::print(stderr, "runtime: entity {} '{}' 的 Collider 是 Box 但 half_extents 非正"
                           "（{:.2f},{:.2f}）；已按半径 8 的圆兜底 —— 请显式声明尺寸\n",
                   id, e->name, hw, hh);
        shape = MQ_PHYSICS_SHAPE_BALL;
        hw = hh = 0.0;
        radius = 8.0;
    }

    mq_physics_body_desc desc{};
    desc.struct_size = (uint32_t)sizeof desc;
    desc.type = body_type;
    desc.shape = shape;
    desc.x = e->world_x;
    desc.y = e->world_y;
    desc.radius = (float)radius;
    desc.half_w = (float)hw;
    desc.half_h = (float)hh;
    desc.mass = rb->mass > 0.0F ? rb->mass : 1.0F;
    desc.restitution = (float)restitution;
    desc.friction = (float)friction;
    if ((rb->locked_rotation & 1u) != 0) desc.flags |= MQ_PHYSICS_BF_LOCK_ROTATION;
    if (rb->gravity_scale == 0.0F) desc.flags |= MQ_PHYSICS_BF_DISABLE_GRAVITY;
    if (rb->ccd_enabled) desc.flags |= MQ_PHYSICS_BF_CCD;

    mq_physics_body out_body{};
    if (mq_physics_add_body(physics, &desc, &out_body) != MQ_PHYSICS_OK) return false;

    if (physics_features & MQ_PHYSICS_FEATURE_BODY_PROPERTIES) {
        mq_physics_set_body_properties(physics, out_body, rb->mass, rb->linear_damping,
                                       rb->angular_damping, rb->gravity_scale);
        mq_physics_set_body_ccd(physics, out_body, rb->ccd_enabled ? 1 : 0);
    }
    if (physics_features & MQ_PHYSICS_FEATURE_ROTATION) {
        float world_angle = e->angle;
        if (e->parent >= 0) {
            if (SceneNode* p = scene->at(e->parent)) world_angle += p->world_angle;
        }
        mq_physics_set_body_rotation(physics, out_body,
                                     world_angle * 3.14159265358979323846F / 180.0F);
    }
    if (physics_features & MQ_PHYSICS_FEATURE_SENSOR)
        mq_physics_set_collider_sensor(physics, out_body, sensor ? 1 : 0);
    if (physics_features & MQ_PHYSICS_FEATURE_COLLIDER_FILTER)
        mq_physics_set_collider_filter(physics, out_body, layer, mask);
    physics_role_bodies.push_back({ id, out_body });
    return true;
}

/* 装配期：按 role 建体（刚体/碰撞体组件）。 */
void Engine::physics_components_setup() {
    physics_role_bodies.clear();
    physics_features = mq_physics_features();
    if (!scene || !physics) return;
    std::vector<int> ids;
    scene->collect_preorder(ids);
    for (int id : ids) physics_add_entity_body(id);
    std::sort(physics_role_bodies.begin(), physics_role_bodies.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });
}

/* 运行期新增/销毁实体：脚本 entity_spawn + attach_component 后也能建体；
 * 节点销毁/角色移除后清掉求解器里的体（generation 句柄防悬垂）。 */
void Engine::physics_components_sync() {
    if (!scene || !physics) return;
    std::vector<int> ids;
    scene->collect_preorder(ids);
    for (int id : ids) physics_add_entity_body(id);
    for (auto it = physics_role_bodies.begin(); it != physics_role_bodies.end();) {
        SceneNode* e = scene->at(it->first);
        bool still = e && comp_by_role(*this, it->first, MQ_ROLE_PHYSICS_BODY);
        if (!still) {
            mq_physics_remove_body(physics, it->second);
            it = physics_role_bodies.erase(it);
        } else {
            ++it;
        }
    }
    std::sort(physics_role_bodies.begin(), physics_role_bodies.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });
}

void Engine::physics_sync_kinematic() {
    if (!physics || !scene) return;
    constexpr float kDegToRad = 3.14159265358979323846F / 180.0F;
    for (auto& [id, body] : physics_role_bodies) {
        SceneNode* e = scene->at(id);
        if (!e) continue;
        if (entity_body_type(e) != MQ_PHYSICS_BODY_KINEMATIC) continue;
        mq_physics_set_transform(physics, body, e->world_x, e->world_y);
        if (physics_features & MQ_PHYSICS_FEATURE_ROTATION)
            mq_physics_set_body_rotation(physics, body, world_angle_of(scene, e) * kDegToRad);
    }
}

void Engine::physics_apply_component_effects() {
    if (!physics) return;
    constexpr float kDegToRad = 3.14159265358979323846F / 180.0F;
    for (auto& [id, body] : physics_role_bodies) {
        SceneNode* e = scene ? scene->at(id) : nullptr;
        if (!e) continue;

        /* ConstantForce：Continuous 每步施加；Impulse 只施加一次（impulse_consumed）。 */
        if (physics_features & MQ_PHYSICS_FEATURE_IMPULSE) {
            if (auto* cf = component_of<physics::ConstantForce>(e)) {
                const bool impulse = cf->apply_mode == physics::ForceApplyMode::Impulse;
                if (cf->enabled && !(impulse && cf->impulse_consumed)) {
                    float fx = cf->force.x, fy = cf->force.y;
                    if (cf->space == physics::ForceSpace::Local) {
                        const float a = world_angle_of(scene, e) * kDegToRad;
                        const float c = std::cos(a), s = std::sin(a);
                        const float lx = fx, ly = fy;
                        fx = lx * c - ly * s;
                        fy = lx * s + ly * c;
                    }
                    if (impulse) cf->impulse_consumed = true;
                    mq_physics_apply_force(physics, body, fx, fy, 0.0F, 0.0F);
                    if (cf->torque.z != 0.0F) mq_physics_apply_torque(physics, body, cf->torque.z);
                }
            }
        }

        /* DampingOverride：每步覆盖体阻尼（mass/gravity 传 0/-1 = 保持原值）。 */
        if (physics_features & MQ_PHYSICS_FEATURE_BODY_PROPERTIES) {
            if (auto* d = component_of<physics::DampingOverride>(e); d && d->enabled) {
                mq_physics_set_body_properties(physics, body, 0.0F, d->linear_damping,
                                               d->angular_damping, -1.0F);
            }
        }
    }
}

void Engine::physics_apply_velocity_limits() {
    if (!physics) return;
    for (auto& [id, body] : physics_role_bodies) {
        SceneNode* e = scene ? scene->at(id) : nullptr;
        if (!e) continue;
        auto* lv = component_of<physics::LinearVelocityLimit>(e);
        if (!lv || !lv->enabled) continue;
        float vx = 0.0F, vy = 0.0F;
        if (mq_physics_get_velocity(physics, body, &vx, &vy) == MQ_PHYSICS_OK) {
            float speed = std::sqrt(vx * vx + vy * vy);
            if (lv->max_linear_speed > 0.0F && speed > lv->max_linear_speed) {
                const float k = lv->max_linear_speed / speed;
                vx *= k; vy *= k; speed = lv->max_linear_speed;
                mq_physics_set_velocity(physics, body, vx, vy);
            }
            lv->linear_speed = speed;
        }
        if ((physics_features & MQ_PHYSICS_FEATURE_ROTATION) && lv->max_angular_speed > 0.0F) {
            float av = 0.0F;
            if (mq_physics_get_body_angular_velocity(physics, body, &av) == MQ_PHYSICS_OK) {
                if (std::fabs(av) > lv->max_angular_speed) {
                    av = av > 0.0F ? lv->max_angular_speed : -lv->max_angular_speed;
                    mq_physics_set_body_angular_velocity(physics, body, av);
                }
                lv->angular_speed = av;
            }
        }
    }
}

void Engine::physics_components_step(float) {
    static bool reported = false;
    if (!reported && !physics_role_bodies.empty()) {
        std::print("runtime: {} physics body(ies) from components (features=0x{:x})\n",
                   physics_role_bodies.size(), physics_features);
        reported = true;
    }
    contacts_dirty = true;                          // 新一轮 step 后接触对需重建（见 refresh_contacts）
    if (!scene || !physics) return;
    physics_components_sync();
    if (physics_role_bodies.empty()) return;

    /* Kinematic：由实体位置驱动（脚本 entity_set_pos / 补间 / 父链），不靠求解器积分。 */
    physics_sync_kinematic();

    if (!physics_stepped_frame) {
        physics_apply_component_effects();          // 每帧一次（脚本已 step 时由脚本路径施加）
        mq_physics_step(physics);                   // 固定步长在世界配置里（docs/10 D1）
        physics_stepped_frame = true;
    }
    physics_apply_velocity_limits();                // step 后夹紧，保证本帧速度不超过上限

    /* 诊断（MAQUE_TRACE_PHYSICS=1）：逐帧打印实体位置 + 本帧接触对 */
    if (std::getenv("MAQUE_TRACE_PHYSICS")) {
        static int trace_n = 0;
        if (trace_n < 40) {
            std::print(stderr, "[phys] f{}", trace_n);
            for (auto& [id, body] : physics_role_bodies) {
                float x = 0, y = 0, vx = 0, vy = 0;
                mq_physics_get_transform(physics, body, &x, &y);
                mq_physics_get_velocity(physics, body, &vx, &vy);
                std::print(stderr, " e{}@({:.1f},{:.1f})v({:.0f},{:.0f})", id, x, y, vx, vy);
            }
            const uint32_t nc = mq_physics_contact_count(physics);
            std::print(stderr, " contacts={}", nc);
            for (uint32_t i = 0; i < nc; ++i) {
                mq_physics_contact c{};
                if (mq_physics_contact_at(physics, i, &c) == 0)
                    std::print(stderr, " [a={} b={} n=({:.1f},{:.1f}) d={:.2f}]",
                               c.a_index, c.b_index, c.nx, c.ny, c.depth);
            }
            std::print(stderr, "\n");
            ++trace_n;
        }
    }

    constexpr float kRadToDeg = 180.0F / 3.14159265358979323846F;
    for (auto& [id, body] : physics_role_bodies) {
        SceneNode* e = scene->at(id);
        if (!e) continue;
        float x = e->world_x, y = e->world_y;
        if (mq_physics_get_transform(physics, body, &x, &y) == MQ_PHYSICS_OK) {
            e->world_x = x;
            e->world_y = y;
            host::entity_set_pos(this, (float)id, x, y);   // 写回 Transform2D（否则被 update_world 覆盖）
        }
        if ((physics_features & MQ_PHYSICS_FEATURE_ROTATION) &&
            entity_body_type(e) == MQ_PHYSICS_BODY_DYNAMIC) {
            float angle = 0.0F;
            if (mq_physics_get_body_rotation(physics, body, &angle) == MQ_PHYSICS_OK) {
                float parent_angle = 0.0F;
                if (e->parent >= 0) {
                    if (SceneNode* p = scene->at(e->parent)) parent_angle = p->world_angle;
                }
                e->angle = angle * kRadToDeg - parent_angle;
            }
        }
    }
}

/* 把求解器**本帧**的接触对映射回实体 id（docs/15 §3、docs/19）。
 * 设计取舍：只提供查询、不提供回调；结果保持求解器顺序；惰性重建。 */
void Engine::refresh_contacts() {
    if (!contacts_dirty) return;
    contacts_dirty = false;
    contact_entities.clear();
    if (!physics) return;
    const uint32_t n = mq_physics_contact_count(physics);
    contact_entities.reserve(n);
    for (uint32_t i = 0; i < n; ++i) {
        mq_physics_contact c{};
        if (mq_physics_contact_at(physics, i, &c) != 0) {
            contact_entities.emplace_back(-1, -1);
            continue;
        }
        int ea = -1, eb = -1;
        for (const auto& [id, body] : physics_role_bodies) {
            if (body.index == c.a_index) ea = id;
            if (body.index == c.b_index) eb = id;
        }
        contact_entities.emplace_back(ea, eb);
    }
}

}  // namespace maque::rt