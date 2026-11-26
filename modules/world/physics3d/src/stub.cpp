/* 3D 物理 stub 后端（未启用 Rapier3D 时的链接面）：
 * - create 返回 NULL、features = 0，runtime 因此不建世界（脚本 API 返回 -1）。
 * - 全部入口保持 ABI 语义（不崩溃、不偷偷改状态），把"未编译"显式暴露给调用方。
 * 真正的实现见 rust/（Rapier3D staticlib，MAQUE_PHYSICS3D_BACKEND=rapier）。 */
#include "physics3d/mq_physics3d.h"

extern "C" {

mq_physics3d_world* mq_physics3d_create(const mq_physics3d_config*) { return nullptr; }
void mq_physics3d_destroy(mq_physics3d_world*) {}
uint32_t mq_physics3d_features() { return 0; }

int mq_physics3d_add_body(mq_physics3d_world*, const mq_physics3d_body_desc*, mq_physics3d_body*) {
    return MQ_PHYSICS3D_ERR_NOT_SUPPORTED;
}
int mq_physics3d_remove_body(mq_physics3d_world*, mq_physics3d_body) {
    return MQ_PHYSICS3D_ERR_NOT_SUPPORTED;
}
int mq_physics3d_body_count(mq_physics3d_world*) { return -1; }
int mq_physics3d_body_valid(mq_physics3d_world*, mq_physics3d_body) { return -1; }

int mq_physics3d_get_transform(mq_physics3d_world*, mq_physics3d_body, mq_physics3d_vec3*,
                               mq_physics3d_quat*) {
    return MQ_PHYSICS3D_ERR_NOT_SUPPORTED;
}
int mq_physics3d_set_transform(mq_physics3d_world*, mq_physics3d_body, const mq_physics3d_vec3*,
                               const mq_physics3d_quat*) {
    return MQ_PHYSICS3D_ERR_NOT_SUPPORTED;
}
int mq_physics3d_get_velocity(mq_physics3d_world*, mq_physics3d_body, mq_physics3d_vec3*,
                              mq_physics3d_vec3*) {
    return MQ_PHYSICS3D_ERR_NOT_SUPPORTED;
}
int mq_physics3d_set_velocity(mq_physics3d_world*, mq_physics3d_body, const mq_physics3d_vec3*,
                              const mq_physics3d_vec3*) {
    return MQ_PHYSICS3D_ERR_NOT_SUPPORTED;
}
int mq_physics3d_apply_force(mq_physics3d_world*, mq_physics3d_body, const mq_physics3d_vec3*,
                             const mq_physics3d_vec3*) {
    return MQ_PHYSICS3D_ERR_NOT_SUPPORTED;
}
int mq_physics3d_apply_impulse(mq_physics3d_world*, mq_physics3d_body, const mq_physics3d_vec3*,
                               const mq_physics3d_vec3*) {
    return MQ_PHYSICS3D_ERR_NOT_SUPPORTED;
}
int mq_physics3d_apply_torque(mq_physics3d_world*, mq_physics3d_body, const mq_physics3d_vec3*) {
    return MQ_PHYSICS3D_ERR_NOT_SUPPORTED;
}
int mq_physics3d_apply_angular_impulse(mq_physics3d_world*, mq_physics3d_body,
                                       const mq_physics3d_vec3*) {
    return MQ_PHYSICS3D_ERR_NOT_SUPPORTED;
}
int mq_physics3d_set_body_properties(mq_physics3d_world*, mq_physics3d_body, float, float, float,
                                     float) {
    return MQ_PHYSICS3D_ERR_NOT_SUPPORTED;
}
int mq_physics3d_set_body_type(mq_physics3d_world*, mq_physics3d_body, uint32_t) {
    return MQ_PHYSICS3D_ERR_NOT_SUPPORTED;
}
int mq_physics3d_set_body_ccd(mq_physics3d_world*, mq_physics3d_body, int) {
    return MQ_PHYSICS3D_ERR_NOT_SUPPORTED;
}
int mq_physics3d_set_body_sleeping(mq_physics3d_world*, mq_physics3d_body, int) {
    return MQ_PHYSICS3D_ERR_NOT_SUPPORTED;
}
int mq_physics3d_set_collider_material(mq_physics3d_world*, mq_physics3d_body, float, float) {
    return MQ_PHYSICS3D_ERR_NOT_SUPPORTED;
}
int mq_physics3d_set_collider_filter(mq_physics3d_world*, mq_physics3d_body, uint32_t, uint32_t) {
    return MQ_PHYSICS3D_ERR_NOT_SUPPORTED;
}
int mq_physics3d_set_collider_sensor(mq_physics3d_world*, mq_physics3d_body, int) {
    return MQ_PHYSICS3D_ERR_NOT_SUPPORTED;
}
int mq_physics3d_set_collider_offset(mq_physics3d_world*, mq_physics3d_body,
                                     const mq_physics3d_vec3*, const mq_physics3d_quat*) {
    return MQ_PHYSICS3D_ERR_NOT_SUPPORTED;
}
int mq_physics3d_step(mq_physics3d_world*) { return MQ_PHYSICS3D_ERR_NOT_SUPPORTED; }
uint32_t mq_physics3d_step_count(mq_physics3d_world*) { return 0; }
uint64_t mq_physics3d_checksum(mq_physics3d_world*) { return 0; }
uint32_t mq_physics3d_contact_count(mq_physics3d_world*) { return 0; }
int mq_physics3d_contact_at(mq_physics3d_world*, uint32_t, mq_physics3d_contact*) {
    return MQ_PHYSICS3D_ERR_NOT_SUPPORTED;
}
int mq_physics3d_raycast(mq_physics3d_world*, const mq_physics3d_ray*, mq_physics3d_ray_hit*) {
    return MQ_PHYSICS3D_ERR_NOT_SUPPORTED;
}
int mq_physics3d_raycast_filter(mq_physics3d_world*, const mq_physics3d_ray*, uint32_t, uint32_t,
                                mq_physics3d_ray_hit*) {
    return MQ_PHYSICS3D_ERR_NOT_SUPPORTED;
}
int mq_physics3d_overlap_sphere(mq_physics3d_world*, const mq_physics3d_vec3*, float, uint32_t,
                                uint32_t, mq_physics3d_body*, uint32_t, uint32_t*) {
    return MQ_PHYSICS3D_ERR_NOT_SUPPORTED;
}
int mq_physics3d_stats(mq_physics3d_world*, mq_physics3d_world_stats*) {
    return MQ_PHYSICS3D_ERR_NOT_SUPPORTED;
}

}  // extern "C"