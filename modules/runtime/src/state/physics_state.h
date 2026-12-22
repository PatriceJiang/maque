/* 物理子系统状态：2D 刚体/关节/区域重叠与 3D 物理接触/射线命中缓存。 */
#pragma once

#include "../runtime_scene.h"

namespace maque::rt {

struct PhysicsBall {
    int id;
    float vx, vy, radius;
    mq_physics_body body{};
};

struct PhysicsJointBinding {
    int entity = -1;
    mq_physics_joint joint{};
    mq_physics_body a{};
    mq_physics_body b{};
};

struct PhysicsAreaOverlap {
    int area = -1;
    std::vector<int> bodies;
    std::vector<int> areas;
};

struct Physics3dContactEntities {
    int a = -1;
    int b = -1;
    math::Vec3 normal{};
};

struct Physics3dLastHit {
    int entity = -1;
    math::Vec3 point{};
    math::Vec3 normal{};
};

}  // namespace maque::rt
