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
#include <limits>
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

bool physics_body_of_entity(const Engine& eng, int id, mq_physics_body* out) {
    for (const auto& [eid, body] : eng.physics_role_bodies) {
        if (eid == id) {
            if (out) *out = body;
            return true;
        }
    }
    return false;
}

struct AreaShape {
    int kind = 0;                 // 0 circle / 1 box / 2 capsule(按包围圆)
    float x = 0.0F, y = 0.0F;
    float angle = 0.0F;           // radians
    float hw = 0.0F, hh = 0.0F;
    float radius = 0.0F;
};

bool circle_box_overlap(float cx, float cy, float r, const AreaShape& box) {
    const float c = std::cos(box.angle), s = std::sin(box.angle);
    const float dx = cx - box.x, dy = cy - box.y;
    const float lx = dx * c + dy * s;
    const float ly = -dx * s + dy * c;
    const float qx = std::clamp(lx, -box.hw, box.hw);
    const float qy = std::clamp(ly, -box.hh, box.hh);
    const float ex = lx - qx, ey = ly - qy;
    return ex * ex + ey * ey <= r * r;
}

bool box_box_overlap(const AreaShape& a, const AreaShape& b) {
    const float ca = std::cos(a.angle), sa = std::sin(a.angle);
    const float cb = std::cos(b.angle), sb = std::sin(b.angle);
    const float dx = b.x - a.x, dy = b.y - a.y;
    const float axes[4][2] = {
        {ca, sa}, {-sa, ca}, {cb, sb}, {-sb, cb},
    };
    for (const auto& axis : axes) {
        const float ra = a.hw * std::fabs(axis[0] * ca + axis[1] * sa) +
                         a.hh * std::fabs(axis[0] * -sa + axis[1] * ca);
        const float rb = b.hw * std::fabs(axis[0] * cb + axis[1] * sb) +
                         b.hh * std::fabs(axis[0] * -sb + axis[1] * cb);
        if (std::fabs(dx * axis[0] + dy * axis[1]) > ra + rb) return false;
    }
    return true;
}

bool area_shape_overlap(const AreaShape& a, const AreaShape& b) {
    if (a.kind == 0 && b.kind == 0) {
        const float dx = a.x - b.x, dy = a.y - b.y;
        const float r = a.radius + b.radius;
        return dx * dx + dy * dy <= r * r;
    }
    if (a.kind == 0 && b.kind == 1) return circle_box_overlap(a.x, a.y, a.radius, b);
    if (a.kind == 1 && b.kind == 0) return circle_box_overlap(b.x, b.y, b.radius, a);
    if (a.kind == 1 && b.kind == 1) return box_box_overlap(a, b);
    const float dx = a.x - b.x, dy = a.y - b.y;       // capsule 等按包围圆
    const float r = a.radius + b.radius;
    return dx * dx + dy * dy <= r * r;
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
    double offset_x = 0.0, offset_y = 0.0, offset_angle = 0.0;
    uint32_t friction_rule = 0, restitution_rule = 0;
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
            offset_x = collider->offset_position.x;
            offset_y = collider->offset_position.y;
            /* 2D 只取绕 Z 的偏航；四元数 (x,y,z,w) 的纯 Z 旋转：angle=2*atan2(z,w)。 */
            offset_angle = 2.0 * std::atan2((double)collider->offset_rotation.z,
                                            (double)collider->offset_rotation.w);
            friction_rule = (uint32_t)collider->friction_combine;
            restitution_rule = (uint32_t)collider->restitution_combine;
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
    /* schema 规定 bit0=rx, bit2=rz(4)；2D 绕 Z 旋转兼容 bit0(历史) 与 bit2(规范)。 */
    if ((rb->locked_rotation & (1u | 4u)) != 0) desc.flags |= MQ_PHYSICS_BF_LOCK_ROTATION;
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
    if (physics_features & MQ_PHYSICS_FEATURE_COLLIDER_OFFSET)
        mq_physics_set_collider_offset(physics, out_body, (float)offset_x, (float)offset_y,
                                       (float)offset_angle);
    if (physics_features & MQ_PHYSICS_FEATURE_COMBINE_RULE)
        mq_physics_set_collider_combine(physics, out_body, friction_rule, restitution_rule);
    physics_role_bodies.push_back({ id, out_body });
    return true;
}

/* 装配期：按 role 建体（刚体/碰撞体组件）。 */
void Engine::physics_components_setup() {
    physics_role_bodies.clear();
    physics_role_joints.clear();
    physics_features = mq_physics_features();
    if (!scene || !physics) return;
    std::vector<int> ids;
    scene->collect_preorder(ids);
    for (int id : ids) physics_add_entity_body(id);
    std::sort(physics_role_bodies.begin(), physics_role_bodies.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });
    physics_components_sync_joints();
    physics_area_step();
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
    physics_components_sync_joints();
}

void Engine::physics_components_sync_joints() {
    if (!scene || !physics) return;
    if (!(physics_features & MQ_PHYSICS_FEATURE_JOINTS)) return;

    /* 先清理：实体/组件没了，或求解器已因 remove_body 丢弃了关节。 */
    for (auto it = physics_role_joints.begin(); it != physics_role_joints.end();) {
        SceneNode* e = scene->at(it->entity);
        auto* j = e ? component_of<physics::Joint>(e) : nullptr;
        const bool bodies_alive = mq_physics_body_valid(physics, it->a) == 1 &&
                                  mq_physics_body_valid(physics, it->b) == 1;
        if (!j || !bodies_alive) {
            mq_physics_remove_joint(physics, it->joint);
            it = physics_role_joints.erase(it);
        } else {
            ++it;
        }
    }

    std::vector<int> ids;
    scene->collect_preorder(ids);
    static bool warned_type = false;
    static bool warned_world = false;
    for (int id : ids) {
        SceneNode* e = scene->at(id);
        auto* j = e ? component_of<physics::Joint>(e) : nullptr;
        if (!j) continue;
        bool exists = false;
        for (const auto& binding : physics_role_joints) {
            if (binding.entity == id) { exists = true; break; }
        }
        if (exists) continue;

        const int a_id = j->body_a.id == 0 ? id : (int)j->body_a.id;
        const int b_id = (int)j->body_b.id;
        if (b_id == 0) {
            if (!warned_world) {
                std::print(stderr, "runtime: physics.Joint body_b=0（世界静态锚）暂不支持；请显式指定另一物理实体 id\n");
                warned_world = true;
            }
            continue;                                   // world anchor 暂不支持
        }
        if (a_id == b_id) continue;                     // 自连接
        mq_physics_body a{}, b{};
        if (!physics_body_of_entity(*this, a_id, &a) || !physics_body_of_entity(*this, b_id, &b)) continue;
        const uint32_t type = (uint32_t)j->joint_type;
        if (type > 2) {                                // 只支持 Fixed/Revolute/Prismatic
            if (!warned_type) {
                std::print(stderr, "runtime: physics.Joint type={} 暂不支持（仅 Fixed/Revolute/Prismatic）\n",
                           type);
                warned_type = true;
            }
            continue;
        }
        mq_physics_joint_desc d{};
        d.struct_size = (uint32_t)sizeof d;
        d.joint_type = type;
        d.anchor_ax = j->anchor_a.x; d.anchor_ay = j->anchor_a.y;
        d.anchor_bx = j->anchor_b.x; d.anchor_by = j->anchor_b.y;
        d.axis_x = j->axis.x; d.axis_y = j->axis.y;
        d.limit_min = j->limit_min; d.limit_max = j->limit_max;
        d.motor_target_vel = j->motor_target_vel;
        d.motor_max_force = j->motor_max_force;
        d.limits_enabled = j->limits_enabled ? 1u : 0u;
        d.motor_enabled = j->motor_enabled ? 1u : 0u;
        mq_physics_joint out{};
        if (mq_physics_add_joint(physics, a, b, &d, &out) == MQ_PHYSICS_OK) {
            physics_role_joints.push_back({ id, out, a, b });
            j->joint_handle = ((uint64_t)out.generation << 32) | (uint64_t)out.index;
        }
    }
}

void Engine::physics_area_step() {
    physics_area_overlaps.clear();
    if (!scene || !physics) return;
    std::vector<int> ids;
    scene->collect_preorder(ids);
    for (int id : ids) {
        SceneNode* e = scene->at(id);
        auto* area = e ? component_of<physics::Area>(e) : nullptr;
        if (!area) continue;
        PhysicsAreaOverlap state;
        state.area = id;
        area->overlap_count = 0;
        if (!(physics_features & MQ_PHYSICS_FEATURE_OVERLAP) || !area->monitoring) {
            physics_area_overlaps.push_back(std::move(state));
            continue;
        }
        auto* col_blob = comp_by_role(*this, id, MQ_ROLE_PHYSICS_COLLIDER);
        const mq_type_desc* cd = role_desc(e, MQ_ROLE_PHYSICS_COLLIDER);
        const auto* collider = cd && col_blob ? as_component<physics::Collider>(cd, col_blob->data())
                                              : nullptr;
        if (!collider) {
            physics_area_overlaps.push_back(std::move(state));
            continue;
        }
        uint32_t qshape = 0;
        float radius = 0.0F, half_w = 0.0F, half_h = 0.0F;
        switch ((int)collider->shape_type) {
            case 0: qshape = 1; half_w = collider->half_extents.x; half_h = collider->half_extents.y; break;
            case 1: qshape = 0; radius = collider->radius; break;
            case 2: qshape = 2; radius = collider->radius; half_h = collider->half_height; break;
            case 3: qshape = 1; half_w = collider->half_extents.x; half_h = collider->half_height; break;
            default: physics_area_overlaps.push_back(std::move(state)); continue;
        }
        const float qx = e->world_x + collider->offset_position.x;
        const float qy = e->world_y + collider->offset_position.y;
        uint32_t count = 0;
        if (mq_physics_overlap_shape(physics, qx, qy, qshape, radius, half_w, half_h,
                                     area->collision_layer, area->collision_mask, nullptr, 0,
                                     &count) != MQ_PHYSICS_OK || count == 0) {
            physics_area_overlaps.push_back(std::move(state));
            continue;
        }
        std::vector<mq_physics_body> handles(count);
        if (mq_physics_overlap_shape(physics, qx, qy, qshape, radius, half_w, half_h,
                                     area->collision_layer, area->collision_mask, handles.data(),
                                     count, &count) != MQ_PHYSICS_OK) {
            physics_area_overlaps.push_back(std::move(state));
            continue;
        }
        for (uint32_t i = 0; i < count && i < handles.size(); ++i) {
            for (const auto& [eid, body] : physics_role_bodies) {
                if (eid != id && body.index == handles[i].index &&
                    body.generation == handles[i].generation) {
                    state.bodies.push_back(eid);
                    break;
                }
            }
            for (const auto& ball : balls) {
                if (ball.body.index == handles[i].index &&
                    ball.body.generation == handles[i].generation) {
                    state.bodies.push_back(ball.id);
                    break;
                }
            }
        }
        area->overlap_count = (uint32_t)state.bodies.size();
        physics_area_overlaps.push_back(std::move(state));
    }

    /* Area-Area：monitoring 的 Area 检测 monitorable 的其它 Area；Box/Circle 精确，
     * Capsule/Cylinder 按包围圆近似。 */
    if (physics_features & MQ_PHYSICS_FEATURE_OVERLAP) {
        struct AreaInfo {
            int id = -1;
            AreaShape shape;
            bool monitoring = false;
            bool monitorable = false;
        };
        std::vector<AreaInfo> infos;
        for (int id : ids) {
            SceneNode* e = scene->at(id);
            auto* area = e ? component_of<physics::Area>(e) : nullptr;
            if (!area) continue;
            auto* col_blob = comp_by_role(*this, id, MQ_ROLE_PHYSICS_COLLIDER);
            const mq_type_desc* cd = role_desc(e, MQ_ROLE_PHYSICS_COLLIDER);
            const auto* collider = cd && col_blob
                                       ? as_component<physics::Collider>(cd, col_blob->data())
                                       : nullptr;
            if (!collider) continue;
            AreaInfo info;
            info.id = id;
            info.monitoring = area->monitoring;
            info.monitorable = area->monitorable;
            info.shape.x = e->world_x + collider->offset_position.x;
            info.shape.y = e->world_y + collider->offset_position.y;
            info.shape.angle = world_angle_of(scene, e) * 3.14159265358979323846F / 180.0F;
            switch ((int)collider->shape_type) {
                case 0:
                    info.shape.kind = 1;
                    info.shape.hw = collider->half_extents.x;
                    info.shape.hh = collider->half_extents.y;
                    break;
                case 1:
                    info.shape.kind = 0;
                    info.shape.radius = collider->radius;
                    break;
                case 2:
                    info.shape.kind = 2;
                    info.shape.radius = collider->radius + collider->half_height;
                    break;
                case 3:
                    info.shape.kind = 1;
                    info.shape.hw = collider->half_extents.x;
                    info.shape.hh = collider->half_height;
                    break;
                default:
                    continue;
            }
            infos.push_back(info);
        }
        for (auto& state : physics_area_overlaps) {
            const AreaInfo* self = nullptr;
            for (const auto& info : infos) {
                if (info.id == state.area) { self = &info; break; }
            }
            if (!self || !self->monitoring) continue;
            for (const auto& other : infos) {
                if (other.id == state.area || !other.monitorable) continue;
                if (area_shape_overlap(self->shape, other.shape))
                    state.areas.push_back(other.id);
            }
            SceneNode* e = scene->at(state.area);
            if (auto* area = e ? component_of<physics::Area>(e) : nullptr)
                area->overlap_count = (uint32_t)(state.bodies.size() + state.areas.size());
        }
    }
}

void Engine::physics_character_step() {
    if (!physics || !scene || !(physics_features & MQ_PHYSICS_FEATURE_CHARACTER)) return;
    constexpr float kDt = 1.0F / 60.0F;
    for (auto& [id, body] : physics_role_bodies) {
        SceneNode* e = scene->at(id);
        auto* cb = e ? component_of<physics::CharacterBody>(e) : nullptr;
        if (!cb || entity_body_type(e) != MQ_PHYSICS_BODY_KINEMATIC) continue;
        float vx = cb->desired_velocity.x;
        float vy = cb->desired_velocity.y;
        if (cb->auto_apply_gravity) {
            vy = cb->velocity.y + scene->desc.gravity_y * cb->gravity_scale * kDt;
            if (cb->desired_velocity.y != 0.0F) vy = cb->desired_velocity.y;  // 跳跃输入优先
        }
        uint32_t flags = 0;
        float out_dx = 0.0F, out_dy = 0.0F, nx = 0.0F, ny = 0.0F;
        if (mq_physics_character_move(physics, body, vx * kDt, vy * kDt,
                                      cb->up_direction.x, cb->up_direction.y,
                                      cb->floor_max_angle, cb->step_height, cb->snap_length,
                                      &out_dx, &out_dy, &flags, &nx, &ny) != MQ_PHYSICS_OK)
            continue;
        cb->velocity.x = out_dx / kDt;
        cb->velocity.y = out_dy / kDt;
        cb->velocity.z = 0.0F;
        cb->on_floor = (flags & 1u) != 0u;
        cb->on_wall = !cb->on_floor && std::fabs(nx) > 0.5F;
        cb->on_ceiling = !cb->on_floor && ny < -0.5F;
        cb->floor_normal.x = cb->on_floor ? nx : 0.0F;
        cb->floor_normal.y = cb->on_floor ? ny : 0.0F;
        cb->floor_normal.z = 0.0F;
        cb->controller_handle = ((uint64_t)body.generation << 32) | (uint64_t)body.index;
    }
}

void Engine::physics_sync_kinematic() {
    if (!physics || !scene) return;
    constexpr float kDegToRad = 3.14159265358979323846F / 180.0F;
    for (auto& [id, body] : physics_role_bodies) {
        SceneNode* e = scene->at(id);
        if (!e) continue;
        if (entity_body_type(e) != MQ_PHYSICS_BODY_KINEMATIC) continue;
        if ((physics_features & MQ_PHYSICS_FEATURE_CHARACTER) && component_of<physics::CharacterBody>(e))
            continue;   // 由 character controller 驱动；native 回退到实体位置驱动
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
                    if (impulse) {
                        cf->impulse_consumed = true;
                        mq_physics_apply_impulse(physics, body, fx, fy, 0.0F, 0.0F);
                        if (cf->torque.z != 0.0F)
                            mq_physics_apply_angular_impulse(physics, body, cf->torque.z);
                    } else {
                        mq_physics_apply_force(physics, body, fx, fy, 0.0F, 0.0F);
                        if (cf->torque.z != 0.0F) mq_physics_apply_torque(physics, body, cf->torque.z);
                    }
                }
            }
        }

        /* DampingOverride + Area 阻尼：每步统一写回（Area 按 priority 最高者覆盖）。
         * mass/gravity 传 0/-1 = 保持原值。 */
        if (physics_features & MQ_PHYSICS_FEATURE_BODY_PROPERTIES) {
            const mq_type_desc* bd = role_desc(e, MQ_ROLE_PHYSICS_BODY);
            auto* body_blob = comp_by_role(*this, id, MQ_ROLE_PHYSICS_BODY);
            const auto* rb = bd && body_blob ? as_component<physics::RigidBody>(bd, body_blob->data())
                                             : nullptr;
            float linear_damping = rb ? rb->linear_damping : 0.0F;
            float angular_damping = rb ? rb->angular_damping : 0.0F;
            if (auto* d = component_of<physics::DampingOverride>(e); d && d->enabled) {
                linear_damping = d->linear_damping;
                angular_damping = d->angular_damping;
            }
            const physics::Area* damping_area = nullptr;
            const physics::Area* gravity_area = nullptr;
            int damping_prio = std::numeric_limits<int>::min();
            int gravity_prio = std::numeric_limits<int>::min();
            for (const auto& state : physics_area_overlaps) {
                if (std::find(state.bodies.begin(), state.bodies.end(), id) == state.bodies.end())
                    continue;
                SceneNode* ae = scene ? scene->at(state.area) : nullptr;
                auto* area = ae ? component_of<physics::Area>(ae) : nullptr;
                if (!area) continue;
                if ((area->linear_damping_override != 0.0F ||
                     area->angular_damping_override != 0.0F) &&
                    area->priority > damping_prio) {
                    damping_prio = area->priority;
                    damping_area = area;
                }
                if (area->gravity_space_override != physics::SpaceOverride::Disabled &&
                    area->priority > gravity_prio) {
                    gravity_prio = area->priority;
                    gravity_area = area;
                }
            }
            if (damping_area) {
                if (damping_area->linear_damping_override != 0.0F)
                    linear_damping = damping_area->linear_damping_override;
                if (damping_area->angular_damping_override != 0.0F)
                    angular_damping = damping_area->angular_damping_override;
            }
            mq_physics_set_body_properties(physics, body, 0.0F, linear_damping, angular_damping,
                                           -1.0F);

            /* Area 重力：Combine 叠加到世界重力；Replace 替换。用 mass * (target - world) 补偿。 */
            if (rb && gravity_area && entity_body_type(e) == MQ_PHYSICS_BODY_DYNAMIC &&
                (physics_features & MQ_PHYSICS_FEATURE_MASS)) {
                float mass = 0.0F;
                if (mq_physics_get_body_mass(physics, body, &mass) == MQ_PHYSICS_OK && mass > 0.0F) {
                    float gx = gravity_area->gravity_direction.x;
                    float gy = gravity_area->gravity_direction.y;
                    const float glen = std::sqrt(gx * gx + gy * gy);
                    if (glen > 1.0e-6F) {
                        gx /= glen;
                        gy /= glen;
                    } else {
                        gx = 0.0F;
                        gy = -1.0F;
                    }
                    gx *= gravity_area->gravity;
                    gy *= gravity_area->gravity;
                    const float world_gy = scene->desc.gravity_y * rb->gravity_scale;
                    if (gravity_area->gravity_space_override == physics::SpaceOverride::Combine)
                        gy += world_gy;
                    const float fx = mass * gx;
                    const float fy = mass * (gy - world_gy);
                    if (std::fabs(fx) > 1.0e-6F || std::fabs(fy) > 1.0e-6F)
                        mq_physics_apply_force(physics, body, fx, fy, 0.0F, 0.0F);
                }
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
    if (!physics_role_bodies.empty()) {

    /* Kinematic：由实体位置驱动（脚本 entity_set_pos / 补间 / 父链），不靠求解器积分。 */
    physics_sync_kinematic();

    if (!physics_stepped_frame) {
        physics_apply_component_effects();          // 每帧一次（脚本已 step 时由脚本路径施加）
        mq_physics_step(physics);                   // 固定步长在世界配置里（docs/10 D1）
        physics_stepped_frame = true;
    }
    physics_character_step();                       // 角色控制器在 step 后移动（broadphase 已更新）
    physics_apply_velocity_limits();                // step 后夹紧，保证本帧速度不超过上限

    /* 诊断（MAQUE_TRACE_PHYSICS=1）：逐帧打印实体位置 + 本帧接触对 */
    if (cfg.trace_physics) {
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
            float lx = x, ly = y;
            if (e->parent >= 0) {
                if (SceneNode* p = scene->at(e->parent)) { lx -= p->world_x; ly -= p->world_y; }
            }
            host::entity_set_pos(this, (float)id, lx, ly);   // 写回局部 Transform2D（扣除父世界偏移）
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
    } // physics_role_bodies
    physics_area_step();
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
        if (ea < 0 || eb < 0) {
            for (const auto& b : balls) {
                if (ea < 0 && b.body.index == c.a_index) ea = b.id;
                if (eb < 0 && b.body.index == c.b_index) eb = b.id;
            }
        }
        contact_entities.emplace_back(ea, eb);
    }
}

}  // namespace maque::rt
