//! Rapier 3D backend for the maque `maque.physics3d.v1` C ABI.
//!
//! 与 2D `maque_physics_rapier` 同构：所有状态在 `MqPhysics3dWorld` 内部（无全局），
//! 世代句柄防悬垂、按 index 升序遍历保证确定性、Rust 分配 Rust 释放。
//! 单位约定：米 / 秒 / 千克；世界 y 向上（与 3D 渲染一致）。
//!
//! 第一版范围：球/盒/胶囊/圆柱、Static/Kinematic/Dynamic、重力/阻尼/质量/CCD/睡眠/
//! 逐轴锁定、力/冲量/力矩、layer/mask、sensor、局部 collider offset、raycast、
//! 球形 overlap、接触对、统计与 checksum。关节/角色控制器/三角网格留给后续阶段。

use std::panic::{catch_unwind, AssertUnwindSafe};

use rapier3d::prelude::*;

pub const MQ_PHYSICS3D_OK: i32 = 0;
pub const MQ_PHYSICS3D_ERR_INVALID_ARG: i32 = 1;
pub const MQ_PHYSICS3D_ERR_INVALID_HANDLE: i32 = 2;
pub const MQ_PHYSICS3D_ERR_OUT_OF_MEMORY: i32 = 3;
pub const MQ_PHYSICS3D_ERR_CAPACITY: i32 = 4;
pub const MQ_PHYSICS3D_ERR_NOT_SUPPORTED: i32 = 5;

pub const BODY_STATIC: u32 = 0;
pub const BODY_KINEMATIC: u32 = 1;
pub const BODY_DYNAMIC: u32 = 2;

pub const SHAPE_SPHERE: u32 = 0;
pub const SHAPE_CUBOID: u32 = 1;
pub const SHAPE_CAPSULE: u32 = 2;
pub const SHAPE_CYLINDER: u32 = 3;

pub const BF_LOCK_ROTATION: u32 = 1 << 0;
pub const BF_DISABLE_GRAVITY: u32 = 1 << 1;
pub const BF_CCD: u32 = 1 << 2;
pub const BF_LOCK_TRANS_X: u32 = 1 << 3;
pub const BF_LOCK_TRANS_Y: u32 = 1 << 4;
pub const BF_LOCK_TRANS_Z: u32 = 1 << 5;
pub const BF_LOCK_ROT_X: u32 = 1 << 6;
pub const BF_LOCK_ROT_Y: u32 = 1 << 7;
pub const BF_LOCK_ROT_Z: u32 = 1 << 8;

pub const FEATURE_ROTATION: u32 = 1 << 0;
pub const FEATURE_BODY_PROPERTIES: u32 = 1 << 1;
pub const FEATURE_IMPULSE: u32 = 1 << 2;
pub const FEATURE_COLLIDER_FILTER: u32 = 1 << 3;
pub const FEATURE_SENSOR: u32 = 1 << 4;
pub const FEATURE_STATS: u32 = 1 << 5;
pub const FEATURE_CAPSULE: u32 = 1 << 6;
pub const FEATURE_CYLINDER: u32 = 1 << 7;
pub const FEATURE_RAY_FILTER: u32 = 1 << 8;
pub const FEATURE_COLLIDER_OFFSET: u32 = 1 << 9;
pub const FEATURE_OVERLAP: u32 = 1 << 10;

const DEFAULT_GRAVITY_Y: f32 = -9.81;
const DEFAULT_DT: f32 = 1.0 / 60.0;
const DEFAULT_ITERATIONS: u32 = 4;
const DEFAULT_MAX_BODIES: u32 = 512;
const MAX_BODIES: u32 = 65_535;
const CONTACT_SLOP: f32 = 0.01;

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Vec3 {
    pub x: f32,
    pub y: f32,
    pub z: f32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Quat {
    pub x: f32,
    pub y: f32,
    pub z: f32,
    pub w: f32,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct MqPhysics3dBody {
    pub index: u32,
    pub generation: u32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct MqPhysics3dConfig {
    pub struct_size: u32,
    pub gravity_x: f32,
    pub gravity_y: f32,
    pub gravity_z: f32,
    pub fixed_dt: f32,
    pub solver_iterations: u32,
    pub max_bodies: u32,
    pub seed: u64,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct MqPhysics3dBodyDesc {
    pub struct_size: u32,
    pub type_: u32,
    pub shape: u32,
    pub position: Vec3,
    pub rotation: Quat,
    pub linear_velocity: Vec3,
    pub angular_velocity: Vec3,
    pub radius: f32,
    pub half_extents: Vec3,
    pub half_height: f32,
    pub mass: f32,
    pub friction: f32,
    pub restitution: f32,
    pub flags: u32,
    pub layer: u32,
    pub mask: u32,
    pub sensor: u32,
    pub can_sleep: u32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct MqPhysics3dRay {
    pub ox: f32,
    pub oy: f32,
    pub oz: f32,
    pub dx: f32,
    pub dy: f32,
    pub dz: f32,
    pub max_toi: f32,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct MqPhysics3dRayHit {
    pub has_hit: u32,
    pub body: MqPhysics3dBody,
    pub toi: f32,
    pub point: Vec3,
    pub normal: Vec3,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct MqPhysics3dContact {
    pub a_index: u32,
    pub b_index: u32,
    pub normal: Vec3,
    pub depth: f32,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct MqPhysics3dStats {
    pub body_count: u32,
    pub collider_count: u32,
    pub contact_count: u32,
    pub awake_body_count: u32,
    pub step_count: u64,
}

#[derive(Clone, Copy)]
struct Slot {
    live: bool,
    generation: u32,
    body: Option<RigidBodyHandle>,
    collider: Option<ColliderHandle>,
    body_type: u32,
    shape: u32,
    flags: u32,
    position: Vec3,
    rotation: Quat,
    prev_position: Vec3,
    prev_rotation: Quat,
    linear: Vec3,
    angular: Vec3,
    radius: f32,
    half_extents: Vec3,
    half_height: f32,
    mass: f32,
    friction: f32,
    restitution: f32,
    linear_damping: f32,
    angular_damping: f32,
    gravity_scale: f32,
    layer: u32,
    mask: u32,
    sensor: bool,
    can_sleep: bool,
    sleeping: bool,
    ccd: bool,
}

impl Default for Slot {
    fn default() -> Self {
        Self {
            live: false,
            generation: 0,
            body: None,
            collider: None,
            body_type: BODY_STATIC,
            shape: SHAPE_SPHERE,
            flags: 0,
            position: Vec3::default(),
            rotation: Quat { x: 0.0, y: 0.0, z: 0.0, w: 1.0 },
            prev_position: Vec3::default(),
            prev_rotation: Quat { x: 0.0, y: 0.0, z: 0.0, w: 1.0 },
            linear: Vec3::default(),
            angular: Vec3::default(),
            radius: 0.0,
            half_extents: Vec3::default(),
            half_height: 0.0,
            mass: 1.0,
            friction: 0.7,
            restitution: 0.0,
            linear_damping: 0.05,
            angular_damping: 0.05,
            gravity_scale: 1.0,
            layer: 1,
            mask: u32::MAX,
            sensor: false,
            can_sleep: true,
            sleeping: false,
            ccd: false,
        }
    }
}

pub struct MqPhysics3dWorld {
    world: PhysicsWorld,
    slots: Vec<Slot>,
    live: Vec<u32>,
    max_bodies: u32,
    generation_base: u32,
    step_count: u64,
    contacts: Vec<MqPhysics3dContact>,
}

fn fnv_u32(mut h: u32, v: u32) -> u32 {
    for b in v.to_le_bytes() {
        h ^= b as u32;
        h = h.wrapping_mul(16_777_619);
    }
    h
}

fn fnv_u64(h: u32, v: u64) -> u32 {
    fnv_u32(fnv_u32(h, v as u32), (v >> 32) as u32)
}

fn fnv_f32(h: u32, v: f32) -> u32 {
    fnv_u32(h, v.to_bits())
}

fn normalize_quat(q: Quat) -> Quat {
    let len = (q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w).sqrt();
    if len > 1.0e-8 && len.is_finite() {
        Quat { x: q.x / len, y: q.y / len, z: q.z / len, w: q.w / len }
    } else {
        Quat { x: 0.0, y: 0.0, z: 0.0, w: 1.0 }
    }
}

fn rot_from_quat(q: Quat) -> Rotation {
    let q = normalize_quat(q);
    Rotation::from_xyzw(q.x, q.y, q.z, q.w).normalize()
}

fn quat_from_rot(r: &Rotation) -> Quat {
    Quat { x: r.x, y: r.y, z: r.z, w: r.w }
}

fn vec3(v: Vector) -> Vec3 {
    Vec3 { x: v.x, y: v.y, z: v.z }
}

fn vector(v: Vec3) -> Vector {
    Vector::new(v.x, v.y, v.z)
}

fn valid_quat(q: &Quat) -> bool {
    q.x.is_finite() && q.y.is_finite() && q.z.is_finite() && q.w.is_finite()
}

fn groups(layer: u32, mask: u32) -> InteractionGroups {
    InteractionGroups::new(
        Group::from_bits_truncate(layer),
        Group::from_bits_truncate(mask),
        InteractionTestMode::And,
    )
}

impl MqPhysics3dWorld {
    fn new(cfg: &MqPhysics3dConfig) -> Option<Self> {
        let cap = if cfg.max_bodies == 0 { DEFAULT_MAX_BODIES } else { cfg.max_bodies };
        if cap > MAX_BODIES || !(cfg.fixed_dt > 0.0) {
            return None;
        }
        let mut world = PhysicsWorld::default();
        world.gravity = Vector::new(cfg.gravity_x, cfg.gravity_y, cfg.gravity_z);
        world.integration_parameters.dt = cfg.fixed_dt;
        world.integration_parameters.num_solver_iterations = cfg.solver_iterations.max(1) as usize;
        let mut slots = Vec::with_capacity(cap as usize);
        slots.resize(cap as usize, Slot::default());
        Some(Self {
            world,
            slots,
            live: Vec::new(),
            max_bodies: cap,
            generation_base: 0,
            step_count: 0,
            contacts: Vec::new(),
        })
    }

    fn lookup(&self, h: MqPhysics3dBody) -> Option<usize> {
        if h.index == 0 || h.index >= self.max_bodies {
            return None;
        }
        let s = &self.slots[h.index as usize];
        (s.live && s.generation == h.generation).then_some(h.index as usize)
    }

    fn body_index_for_collider(&self, c: ColliderHandle) -> Option<u32> {
        self.slots
            .iter()
            .enumerate()
            .skip(1)
            .find_map(|(i, s)| (s.live && s.collider == Some(c)).then_some(i as u32))
    }

    fn live_insert(&mut self, index: u32) {
        let pos = self.live.partition_point(|&v| v < index);
        self.live.insert(pos, index);
    }

    fn live_erase(&mut self, index: u32) {
        if let Ok(pos) = self.live.binary_search(&index) {
            self.live.remove(pos);
        }
    }

    fn find_free_body_slot(&self) -> Option<u32> {
        (1..self.max_bodies).find(|&i| !self.slots[i as usize].live)
    }

    fn next_generation(&mut self, index: u32) -> Option<u32> {
        let slot = &mut self.slots[index as usize];
        if slot.generation == 0 {
            if self.generation_base == u32::MAX {
                return None;
            }
            self.generation_base = self.generation_base.wrapping_add(1);
            slot.generation = self.generation_base;
        }
        Some(slot.generation)
    }

    fn make_body(&self, d: &MqPhysics3dBodyDesc) -> RigidBodyBuilder {
        let mut rb = match d.type_ {
            BODY_STATIC => RigidBodyBuilder::fixed(),
            BODY_KINEMATIC => RigidBodyBuilder::kinematic_position_based(),
            _ => RigidBodyBuilder::dynamic(),
        }
        .translation(vector(d.position))
        .pose(Pose::from_parts(vector(d.position), rot_from_quat(d.rotation)))
        .linvel(vector(d.linear_velocity))
        .angvel(vector(d.angular_velocity))
        .linear_damping(0.05)
        .angular_damping(0.05)
        .can_sleep(d.can_sleep != 0);

        if d.flags & BF_DISABLE_GRAVITY != 0 {
            rb = rb.gravity_scale(0.0);
        }
        if d.flags & BF_CCD != 0 {
            rb = rb.ccd_enabled(true);
        }
        let tx = d.flags & BF_LOCK_TRANS_X == 0;
        let ty = d.flags & BF_LOCK_TRANS_Y == 0;
        let tz = d.flags & BF_LOCK_TRANS_Z == 0;
        if !(tx && ty && tz) {
            rb = rb.enabled_translations(tx, ty, tz);
        }
        let lock_all_rot = d.flags & BF_LOCK_ROTATION != 0;
        let rx = !lock_all_rot && d.flags & BF_LOCK_ROT_X == 0;
        let ry = !lock_all_rot && d.flags & BF_LOCK_ROT_Y == 0;
        let rz = !lock_all_rot && d.flags & BF_LOCK_ROT_Z == 0;
        if !(rx && ry && rz) {
            rb = rb.enabled_rotations(rx, ry, rz);
        }
        rb
    }

    fn make_collider(&self, d: &MqPhysics3dBodyDesc) -> Option<ColliderBuilder> {
        let cb = match d.shape {
            SHAPE_SPHERE => ColliderBuilder::ball(d.radius),
            SHAPE_CUBOID => ColliderBuilder::cuboid(
                d.half_extents.x,
                d.half_extents.y,
                d.half_extents.z,
            ),
            SHAPE_CAPSULE => ColliderBuilder::capsule_y(d.half_height, d.radius),
            SHAPE_CYLINDER => ColliderBuilder::cylinder(d.half_height, d.radius),
            _ => return None,
        };
        Some(
            cb.friction(d.friction)
                .restitution(d.restitution)
                .friction_combine_rule(CoefficientCombineRule::Max)
                .restitution_combine_rule(CoefficientCombineRule::Max)
                .mass(if d.mass > 0.0 { d.mass } else { 1.0 })
                .sensor(d.sensor != 0)
                .collision_groups(groups(d.layer, d.mask)),
        )
    }

    fn add_body_internal(&mut self, d: &MqPhysics3dBodyDesc) -> Result<MqPhysics3dBody, i32> {
        if d.struct_size != 0
            && (d.struct_size as usize) < std::mem::size_of::<MqPhysics3dBodyDesc>()
        {
            return Err(MQ_PHYSICS3D_ERR_INVALID_ARG);
        }
        if d.type_ > BODY_DYNAMIC || d.shape > SHAPE_CYLINDER {
            return Err(MQ_PHYSICS3D_ERR_NOT_SUPPORTED);
        }
        if !d.position.x.is_finite()
            || !d.position.y.is_finite()
            || !d.position.z.is_finite()
            || !valid_quat(&d.rotation)
            || !d.linear_velocity.x.is_finite()
            || !d.linear_velocity.y.is_finite()
            || !d.linear_velocity.z.is_finite()
            || !d.angular_velocity.x.is_finite()
            || !d.angular_velocity.y.is_finite()
            || !d.angular_velocity.z.is_finite()
        {
            return Err(MQ_PHYSICS3D_ERR_INVALID_ARG);
        }
        if !(0.0..=1.0).contains(&d.restitution) || !(0.0..=1.0).contains(&d.friction) {
            return Err(MQ_PHYSICS3D_ERR_INVALID_ARG);
        }
        let valid_shape = match d.shape {
            SHAPE_SPHERE => d.radius > 0.0,
            SHAPE_CUBOID => {
                d.half_extents.x > 0.0 && d.half_extents.y > 0.0 && d.half_extents.z > 0.0
            }
            SHAPE_CAPSULE | SHAPE_CYLINDER => d.radius > 0.0 && d.half_height > 0.0,
            _ => false,
        };
        if !valid_shape {
            return Err(MQ_PHYSICS3D_ERR_INVALID_ARG);
        }
        let Some(index) = self.find_free_body_slot() else {
            return Err(MQ_PHYSICS3D_ERR_CAPACITY);
        };
        let Some(generation) = self.next_generation(index) else {
            return Err(MQ_PHYSICS3D_ERR_CAPACITY);
        };
        let Some(cb) = self.make_collider(d) else {
            return Err(MQ_PHYSICS3D_ERR_NOT_SUPPORTED);
        };
        let rb = self.make_body(d);
        let (bh, ch) = self.world.insert(rb, cb);
        self.slots[index as usize] = Slot {
            live: true,
            generation,
            body: Some(bh),
            collider: Some(ch),
            body_type: d.type_,
            shape: d.shape,
            flags: d.flags,
            position: d.position,
            rotation: normalize_quat(d.rotation),
            prev_position: d.position,
            prev_rotation: normalize_quat(d.rotation),
            linear: d.linear_velocity,
            angular: d.angular_velocity,
            radius: d.radius,
            half_extents: d.half_extents,
            half_height: d.half_height,
            mass: if d.mass > 0.0 { d.mass } else { 1.0 },
            friction: d.friction,
            restitution: d.restitution,
            gravity_scale: if d.flags & BF_DISABLE_GRAVITY != 0 { 0.0 } else { 1.0 },
            layer: d.layer,
            mask: d.mask,
            sensor: d.sensor != 0,
            can_sleep: d.can_sleep != 0,
            ccd: d.flags & BF_CCD != 0,
            ..Slot::default()
        };
        self.live_insert(index);
        Ok(MqPhysics3dBody { index, generation })
    }

    fn sync_from_rapier(&mut self) {
        for &i in &self.live {
            let slot = &mut self.slots[i as usize];
            let Some(bh) = slot.body else { continue };
            let Some(body) = self.world.bodies.get(bh) else { continue };
            slot.position = vec3(body.translation());
            slot.rotation = quat_from_rot(body.rotation());
            slot.linear = vec3(body.linvel());
            slot.angular = vec3(body.angvel());
            slot.sleeping = body.is_sleeping();
        }
    }

    fn refresh_contacts(&mut self) {
        use std::collections::BTreeMap;
        let mut map: BTreeMap<(u32, u32), MqPhysics3dContact> = BTreeMap::new();
        for pair in self.world.narrow_phase.contact_pairs() {
            if !pair.has_any_active_contact() {
                continue;
            }
            let Some((manifold, _)) = pair.find_deepest_contact() else {
                continue;
            };
            let mut depth = 0.0f32;
            for sc in manifold.data.solver_contacts.iter() {
                let d = -sc.dist;
                if d > depth {
                    depth = d;
                }
            }
            if depth < -CONTACT_SLOP {
                continue;
            }
            let depth = depth.max(0.0);
            let (i1, i2) = (
                self.body_index_for_collider(pair.collider1),
                self.body_index_for_collider(pair.collider2),
            );
            let (Some(a), Some(b)) = (i1, i2) else { continue };
            if a == b {
                continue;
            }
            let (a, b, flip) = if a < b { (a, b, false) } else { (b, a, true) };
            let mut n = manifold.data.normal;
            if flip {
                n = -n;
            }
            let c = MqPhysics3dContact {
                a_index: a,
                b_index: b,
                normal: Vec3 { x: n.x, y: n.y, z: n.z },
                depth,
            };
            map.entry((a, b))
                .and_modify(|old| {
                    if c.depth > old.depth {
                        *old = c;
                    }
                })
                .or_insert(c);
        }
        self.contacts.clear();
        self.contacts.extend(map.into_values());
    }

    fn step(&mut self) {
        for &i in &self.live {
            let slot = &mut self.slots[i as usize];
            slot.prev_position = slot.position;
            slot.prev_rotation = slot.rotation;
        }
        self.world.step();
        for &i in &self.live {
            let slot = &self.slots[i as usize];
            if let Some(bh) = slot.body {
                if let Some(body) = self.world.bodies.get_mut(bh) {
                    body.reset_forces(false);
                    body.reset_torques(false);
                }
            }
        }
        self.sync_from_rapier();
        self.step_count = self.step_count.wrapping_add(1);
        self.refresh_contacts();
    }

    fn checksum(&self) -> u64 {
        let mut h: u32 = 2_166_136_261;
        h = fnv_u32(h, self.max_bodies);
        h = fnv_u32(h, self.live.len() as u32);
        h = fnv_u64(h, self.step_count);
        for &i in &self.live {
            let s = &self.slots[i as usize];
            h = fnv_u32(h, i);
            h = fnv_u32(h, s.generation);
            h = fnv_u32(h, s.body_type);
            h = fnv_u32(h, s.shape);
            h = fnv_u32(h, s.flags);
            h = fnv_f32(h, s.position.x);
            h = fnv_f32(h, s.position.y);
            h = fnv_f32(h, s.position.z);
            h = fnv_f32(h, s.rotation.x);
            h = fnv_f32(h, s.rotation.y);
            h = fnv_f32(h, s.rotation.z);
            h = fnv_f32(h, s.rotation.w);
            h = fnv_f32(h, s.linear.x);
            h = fnv_f32(h, s.linear.y);
            h = fnv_f32(h, s.linear.z);
            h = fnv_f32(h, s.angular.x);
            h = fnv_f32(h, s.angular.y);
            h = fnv_f32(h, s.angular.z);
            h = fnv_f32(h, s.radius);
            h = fnv_f32(h, s.half_extents.x);
            h = fnv_f32(h, s.half_extents.y);
            h = fnv_f32(h, s.half_extents.z);
            h = fnv_f32(h, s.half_height);
            h = fnv_f32(h, s.mass);
            h = fnv_f32(h, s.friction);
            h = fnv_f32(h, s.restitution);
            h = fnv_f32(h, s.linear_damping);
            h = fnv_f32(h, s.angular_damping);
            h = fnv_f32(h, s.gravity_scale);
            h = fnv_u32(h, s.layer);
            h = fnv_u32(h, s.mask);
            h = fnv_u32(h, s.sensor as u32);
            h = fnv_u32(h, s.sleeping as u32);
            h = fnv_u32(h, s.can_sleep as u32);
            h = fnv_u32(h, s.ccd as u32);
        }
        h as u64
    }
}

fn raycast_impl(
    world: &MqPhysics3dWorld,
    r: &MqPhysics3dRay,
    filter: Option<InteractionGroups>,
    out: &mut MqPhysics3dRayHit,
) -> i32 {
    if !(r.max_toi > 0.0)
        || !r.ox.is_finite()
        || !r.oy.is_finite()
        || !r.oz.is_finite()
        || !r.dx.is_finite()
        || !r.dy.is_finite()
        || !r.dz.is_finite()
    {
        return MQ_PHYSICS3D_ERR_INVALID_ARG;
    }
    let len = (r.dx * r.dx + r.dy * r.dy + r.dz * r.dz).sqrt();
    if !(len > 1.0e-6) {
        return MQ_PHYSICS3D_ERR_INVALID_ARG;
    }
    let dir = Vector::new(r.dx / len, r.dy / len, r.dz / len);
    let ray = Ray::new(Vector::new(r.ox, r.oy, r.oz), dir);

    let mut best: Option<(ColliderHandle, f32)> = None;
    for &i in &world.live {
        let slot = &world.slots[i as usize];
        let Some(ch) = slot.collider else { continue };
        let Some(collider) = world.world.colliders.get(ch) else { continue };
        if let Some(g) = filter {
            if !g.test(collider.collision_groups()) {
                continue;
            }
        }
        if let Some(hit) =
            collider
                .shape()
                .cast_ray_and_get_normal(collider.position(), &ray, r.max_toi, true)
        {
            if best.map_or(true, |b| hit.time_of_impact < b.1) {
                best = Some((ch, hit.time_of_impact));
            }
        }
    }
    let Some((collider, toi)) = best else {
        *out = MqPhysics3dRayHit::default();
        return MQ_PHYSICS3D_OK;
    };
    let Some(body_index) = world.body_index_for_collider(collider) else {
        *out = MqPhysics3dRayHit::default();
        return MQ_PHYSICS3D_OK;
    };
    let normal = world
        .world
        .colliders
        .get(collider)
        .and_then(|c| c.shape().cast_ray_and_get_normal(c.position(), &ray, r.max_toi, true))
        .map(|h| h.normal)
        .unwrap_or_else(|| Vector::new(0.0, 0.0, 0.0));
    *out = MqPhysics3dRayHit {
        has_hit: 1,
        body: MqPhysics3dBody {
            index: body_index,
            generation: world.slots[body_index as usize].generation,
        },
        toi,
        point: Vec3 {
            x: r.ox + dir.x * toi,
            y: r.oy + dir.y * toi,
            z: r.oz + dir.z * toi,
        },
        normal: vec3(normal),
    };
    MQ_PHYSICS3D_OK
}

// ---------------------------------------------------------------------------
// C ABI
// ---------------------------------------------------------------------------

#[no_mangle]
pub unsafe extern "C" fn mq_physics3d_create(
    cfg: *const MqPhysics3dConfig,
) -> *mut MqPhysics3dWorld {
    catch_unwind(AssertUnwindSafe(|| {
        let mut resolved = MqPhysics3dConfig {
            struct_size: std::mem::size_of::<MqPhysics3dConfig>() as u32,
            gravity_x: 0.0,
            gravity_y: DEFAULT_GRAVITY_Y,
            gravity_z: 0.0,
            fixed_dt: DEFAULT_DT,
            solver_iterations: DEFAULT_ITERATIONS,
            max_bodies: DEFAULT_MAX_BODIES,
            seed: 0,
        };
        if !cfg.is_null() {
            let c = &*cfg;
            if c.struct_size != 0 {
                if (c.struct_size as usize) < std::mem::size_of::<MqPhysics3dConfig>() {
                    return std::ptr::null_mut();
                }
                resolved = *c;
            }
        }
        if !resolved.gravity_x.is_finite()
            || !resolved.gravity_y.is_finite()
            || !resolved.gravity_z.is_finite()
        {
            return std::ptr::null_mut();
        }
        match MqPhysics3dWorld::new(&resolved) {
            Some(w) => Box::into_raw(Box::new(w)),
            None => std::ptr::null_mut(),
        }
    }))
    .unwrap_or(std::ptr::null_mut())
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics3d_destroy(w: *mut MqPhysics3dWorld) {
    if !w.is_null() {
        let _ = catch_unwind(AssertUnwindSafe(|| drop(Box::from_raw(w))));
    }
}

#[no_mangle]
pub extern "C" fn mq_physics3d_features() -> u32 {
    FEATURE_ROTATION
        | FEATURE_BODY_PROPERTIES
        | FEATURE_IMPULSE
        | FEATURE_COLLIDER_FILTER
        | FEATURE_SENSOR
        | FEATURE_STATS
        | FEATURE_CAPSULE
        | FEATURE_CYLINDER
        | FEATURE_RAY_FILTER
        | FEATURE_COLLIDER_OFFSET
        | FEATURE_OVERLAP
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics3d_add_body(
    w: *mut MqPhysics3dWorld,
    d: *const MqPhysics3dBodyDesc,
    out: *mut MqPhysics3dBody,
) -> i32 {
    if w.is_null() || d.is_null() || out.is_null() {
        return MQ_PHYSICS3D_ERR_INVALID_ARG;
    }
    catch_unwind(AssertUnwindSafe(|| {
        let world = &mut *w;
        match world.add_body_internal(&*d) {
            Ok(b) => {
                *out = b;
                MQ_PHYSICS3D_OK
            }
            Err(e) => e,
        }
    }))
    .unwrap_or(MQ_PHYSICS3D_ERR_INVALID_ARG)
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics3d_remove_body(
    w: *mut MqPhysics3dWorld,
    b: MqPhysics3dBody,
) -> i32 {
    if w.is_null() {
        return MQ_PHYSICS3D_ERR_INVALID_ARG;
    }
    let world = &mut *w;
    let Some(i) = world.lookup(b) else {
        return MQ_PHYSICS3D_ERR_INVALID_HANDLE;
    };
    if let Some(bh) = world.slots[i].body {
        world.world.remove_body_with_colliders(bh, true);
    }
    world.live_erase(b.index);
    let next = world.slots[i].generation.wrapping_add(1).max(1);
    world.slots[i] = Slot { generation: next, ..Slot::default() };
    MQ_PHYSICS3D_OK
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics3d_body_count(w: *mut MqPhysics3dWorld) -> i32 {
    if w.is_null() {
        -1
    } else {
        (*w).live.len() as i32
    }
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics3d_body_valid(
    w: *mut MqPhysics3dWorld,
    b: MqPhysics3dBody,
) -> i32 {
    if w.is_null() {
        -1
    } else {
        (*w).lookup(b).is_some() as i32
    }
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics3d_get_transform(
    w: *mut MqPhysics3dWorld,
    b: MqPhysics3dBody,
    position: *mut Vec3,
    rotation: *mut Quat,
) -> i32 {
    if w.is_null() {
        return MQ_PHYSICS3D_ERR_INVALID_ARG;
    }
    let world = &*w;
    let Some(i) = world.lookup(b) else {
        return MQ_PHYSICS3D_ERR_INVALID_HANDLE;
    };
    let slot = &world.slots[i];
    if let Some(bh) = slot.body {
        if let Some(body) = world.world.bodies.get(bh) {
            if !position.is_null() {
                *position = vec3(body.translation());
            }
            if !rotation.is_null() {
                *rotation = quat_from_rot(body.rotation());
            }
            return MQ_PHYSICS3D_OK;
        }
    }
    if !position.is_null() {
        *position = slot.position;
    }
    if !rotation.is_null() {
        *rotation = slot.rotation;
    }
    MQ_PHYSICS3D_OK
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics3d_set_transform(
    w: *mut MqPhysics3dWorld,
    b: MqPhysics3dBody,
    position: *const Vec3,
    rotation: *const Quat,
) -> i32 {
    if w.is_null() || position.is_null() {
        return MQ_PHYSICS3D_ERR_INVALID_ARG;
    }
    let world = &mut *w;
    let Some(i) = world.lookup(b) else {
        return MQ_PHYSICS3D_ERR_INVALID_HANDLE;
    };
    let p = *position;
    if !p.x.is_finite() || !p.y.is_finite() || !p.z.is_finite() {
        return MQ_PHYSICS3D_ERR_INVALID_ARG;
    }
    let r = if rotation.is_null() { None } else { Some(*rotation) };
    if let Some(q) = r {
        if !valid_quat(&q) {
            return MQ_PHYSICS3D_ERR_INVALID_ARG;
        }
    }
    world.slots[i].position = p;
    if let Some(q) = r {
        world.slots[i].rotation = normalize_quat(q);
    }
    let rot = rot_from_quat(world.slots[i].rotation);
    if let Some(bh) = world.slots[i].body {
        if let Some(body) = world.world.bodies.get_mut(bh) {
            if body.is_kinematic() {
                // 运动学：设**下一**位姿，Rapier 由此算速度并推动动态体（移动平台语义）。
                body.set_next_kinematic_position(Pose::from_parts(vector(p), rot));
            } else {
                body.set_translation(vector(p), true);
                body.set_rotation(rot, true);
            }
        }
    }
    MQ_PHYSICS3D_OK
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics3d_get_velocity(
    w: *mut MqPhysics3dWorld,
    b: MqPhysics3dBody,
    linear: *mut Vec3,
    angular: *mut Vec3,
) -> i32 {
    if w.is_null() {
        return MQ_PHYSICS3D_ERR_INVALID_ARG;
    }
    let world = &*w;
    let Some(i) = world.lookup(b) else {
        return MQ_PHYSICS3D_ERR_INVALID_HANDLE;
    };
    if !linear.is_null() {
        *linear = world.slots[i].linear;
    }
    if !angular.is_null() {
        *angular = world.slots[i].angular;
    }
    if let Some(bh) = world.slots[i].body {
        if let Some(body) = world.world.bodies.get(bh) {
            if !linear.is_null() {
                *linear = vec3(body.linvel());
            }
            if !angular.is_null() {
                *angular = vec3(body.angvel());
            }
        }
    }
    MQ_PHYSICS3D_OK
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics3d_set_velocity(
    w: *mut MqPhysics3dWorld,
    b: MqPhysics3dBody,
    linear: *const Vec3,
    angular: *const Vec3,
) -> i32 {
    if w.is_null() {
        return MQ_PHYSICS3D_ERR_INVALID_ARG;
    }
    let world = &mut *w;
    let Some(i) = world.lookup(b) else {
        return MQ_PHYSICS3D_ERR_INVALID_HANDLE;
    };
    if !linear.is_null() {
        let v = *linear;
        if !v.x.is_finite() || !v.y.is_finite() || !v.z.is_finite() {
            return MQ_PHYSICS3D_ERR_INVALID_ARG;
        }
        world.slots[i].linear = v;
        if let Some(bh) = world.slots[i].body {
            if let Some(body) = world.world.bodies.get_mut(bh) {
                body.set_linvel(vector(v), true);
            }
        }
    }
    if !angular.is_null() {
        let v = *angular;
        if !v.x.is_finite() || !v.y.is_finite() || !v.z.is_finite() {
            return MQ_PHYSICS3D_ERR_INVALID_ARG;
        }
        world.slots[i].angular = v;
        if let Some(bh) = world.slots[i].body {
            if let Some(body) = world.world.bodies.get_mut(bh) {
                body.set_angvel(vector(v), true);
            }
        }
    }
    MQ_PHYSICS3D_OK
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics3d_apply_force(
    w: *mut MqPhysics3dWorld,
    b: MqPhysics3dBody,
    force: *const Vec3,
    point: *const Vec3,
) -> i32 {
    if w.is_null() || force.is_null() {
        return MQ_PHYSICS3D_ERR_INVALID_ARG;
    }
    let world = &mut *w;
    let Some(i) = world.lookup(b) else {
        return MQ_PHYSICS3D_ERR_INVALID_HANDLE;
    };
    let f = *force;
    if !f.x.is_finite() || !f.y.is_finite() || !f.z.is_finite() {
        return MQ_PHYSICS3D_ERR_INVALID_ARG;
    }
    if let Some(bh) = world.slots[i].body {
        if let Some(body) = world.world.bodies.get_mut(bh) {
            if point.is_null() {
                body.add_force(vector(f), true);
            } else {
                let p = *point;
                body.add_force_at_point(vector(f), vector(p), true);
            }
        }
    }
    MQ_PHYSICS3D_OK
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics3d_apply_impulse(
    w: *mut MqPhysics3dWorld,
    b: MqPhysics3dBody,
    impulse: *const Vec3,
    point: *const Vec3,
) -> i32 {
    if w.is_null() || impulse.is_null() {
        return MQ_PHYSICS3D_ERR_INVALID_ARG;
    }
    let world = &mut *w;
    let Some(i) = world.lookup(b) else {
        return MQ_PHYSICS3D_ERR_INVALID_HANDLE;
    };
    let v = *impulse;
    if !v.x.is_finite() || !v.y.is_finite() || !v.z.is_finite() {
        return MQ_PHYSICS3D_ERR_INVALID_ARG;
    }
    if let Some(bh) = world.slots[i].body {
        if let Some(body) = world.world.bodies.get_mut(bh) {
            if point.is_null() {
                body.apply_impulse(vector(v), true);
            } else {
                let p = *point;
                body.apply_impulse_at_point(vector(v), vector(p), true);
            }
        }
    }
    MQ_PHYSICS3D_OK
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics3d_apply_torque(
    w: *mut MqPhysics3dWorld,
    b: MqPhysics3dBody,
    torque: *const Vec3,
) -> i32 {
    if w.is_null() || torque.is_null() {
        return MQ_PHYSICS3D_ERR_INVALID_ARG;
    }
    let world = &mut *w;
    let Some(i) = world.lookup(b) else {
        return MQ_PHYSICS3D_ERR_INVALID_HANDLE;
    };
    let t = *torque;
    if !t.x.is_finite() || !t.y.is_finite() || !t.z.is_finite() {
        return MQ_PHYSICS3D_ERR_INVALID_ARG;
    }
    if let Some(bh) = world.slots[i].body {
        if let Some(body) = world.world.bodies.get_mut(bh) {
            body.add_torque(vector(t), true);
        }
    }
    MQ_PHYSICS3D_OK
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics3d_apply_angular_impulse(
    w: *mut MqPhysics3dWorld,
    b: MqPhysics3dBody,
    impulse: *const Vec3,
) -> i32 {
    if w.is_null() || impulse.is_null() {
        return MQ_PHYSICS3D_ERR_INVALID_ARG;
    }
    let world = &mut *w;
    let Some(i) = world.lookup(b) else {
        return MQ_PHYSICS3D_ERR_INVALID_HANDLE;
    };
    let v = *impulse;
    if !v.x.is_finite() || !v.y.is_finite() || !v.z.is_finite() {
        return MQ_PHYSICS3D_ERR_INVALID_ARG;
    }
    if let Some(bh) = world.slots[i].body {
        if let Some(body) = world.world.bodies.get_mut(bh) {
            body.apply_torque_impulse(vector(v), true);
        }
    }
    MQ_PHYSICS3D_OK
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics3d_set_body_properties(
    w: *mut MqPhysics3dWorld,
    b: MqPhysics3dBody,
    mass: f32,
    linear_damping: f32,
    angular_damping: f32,
    gravity_scale: f32,
) -> i32 {
    if w.is_null() {
        return MQ_PHYSICS3D_ERR_INVALID_ARG;
    }
    let world = &mut *w;
    let Some(i) = world.lookup(b) else {
        return MQ_PHYSICS3D_ERR_INVALID_HANDLE;
    };
    if !linear_damping.is_finite()
        || !angular_damping.is_finite()
        || !gravity_scale.is_finite()
        || !mass.is_finite()
    {
        return MQ_PHYSICS3D_ERR_INVALID_ARG;
    }
    let slot = &mut world.slots[i];
    if mass > 0.0 {
        slot.mass = mass;
        if let Some(ch) = slot.collider {
            if let Some(c) = world.world.colliders.get_mut(ch) {
                c.set_mass(mass);
            }
        }
    }
    if linear_damping >= 0.0 {
        slot.linear_damping = linear_damping;
    }
    if angular_damping >= 0.0 {
        slot.angular_damping = angular_damping;
    }
    if gravity_scale >= 0.0 {
        slot.gravity_scale = gravity_scale;
    }
    let (ld, ad, gs) = (slot.linear_damping, slot.angular_damping, slot.gravity_scale);
    if let Some(bh) = slot.body {
        if let Some(body) = world.world.bodies.get_mut(bh) {
            body.set_linear_damping(ld);
            body.set_angular_damping(ad);
            body.set_gravity_scale(gs, true);
        }
    }
    MQ_PHYSICS3D_OK
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics3d_set_body_type(
    w: *mut MqPhysics3dWorld,
    b: MqPhysics3dBody,
    body_type: u32,
) -> i32 {
    if w.is_null() || body_type > BODY_DYNAMIC {
        return MQ_PHYSICS3D_ERR_INVALID_ARG;
    }
    let world = &mut *w;
    let Some(i) = world.lookup(b) else {
        return MQ_PHYSICS3D_ERR_INVALID_HANDLE;
    };
    world.slots[i].body_type = body_type;
    let rb_type = match body_type {
        BODY_STATIC => RigidBodyType::Fixed,
        BODY_KINEMATIC => RigidBodyType::KinematicPositionBased,
        _ => RigidBodyType::Dynamic,
    };
    if let Some(bh) = world.slots[i].body {
        if let Some(body) = world.world.bodies.get_mut(bh) {
            body.set_body_type(rb_type, true);
        }
    }
    MQ_PHYSICS3D_OK
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics3d_set_body_ccd(
    w: *mut MqPhysics3dWorld,
    b: MqPhysics3dBody,
    enabled: i32,
) -> i32 {
    if w.is_null() {
        return MQ_PHYSICS3D_ERR_INVALID_ARG;
    }
    let world = &mut *w;
    let Some(i) = world.lookup(b) else {
        return MQ_PHYSICS3D_ERR_INVALID_HANDLE;
    };
    world.slots[i].ccd = enabled != 0;
    if let Some(bh) = world.slots[i].body {
        if let Some(body) = world.world.bodies.get_mut(bh) {
            body.enable_ccd(enabled != 0);
        }
    }
    MQ_PHYSICS3D_OK
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics3d_set_body_sleeping(
    w: *mut MqPhysics3dWorld,
    b: MqPhysics3dBody,
    sleeping: i32,
) -> i32 {
    if w.is_null() {
        return MQ_PHYSICS3D_ERR_INVALID_ARG;
    }
    let world = &mut *w;
    let Some(i) = world.lookup(b) else {
        return MQ_PHYSICS3D_ERR_INVALID_HANDLE;
    };
    let want = sleeping != 0;
    world.slots[i].sleeping = want;
    if let Some(bh) = world.slots[i].body {
        if let Some(body) = world.world.bodies.get_mut(bh) {
            if want {
                body.sleep();
            } else {
                body.wake_up(true);
            }
        }
    }
    MQ_PHYSICS3D_OK
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics3d_set_collider_material(
    w: *mut MqPhysics3dWorld,
    b: MqPhysics3dBody,
    friction: f32,
    restitution: f32,
) -> i32 {
    if w.is_null() || !(0.0..=1.0).contains(&friction) || !(0.0..=1.0).contains(&restitution) {
        return MQ_PHYSICS3D_ERR_INVALID_ARG;
    }
    let world = &mut *w;
    let Some(i) = world.lookup(b) else {
        return MQ_PHYSICS3D_ERR_INVALID_HANDLE;
    };
    world.slots[i].friction = friction;
    world.slots[i].restitution = restitution;
    if let Some(ch) = world.slots[i].collider {
        if let Some(c) = world.world.colliders.get_mut(ch) {
            c.set_friction(friction);
            c.set_restitution(restitution);
        }
    }
    MQ_PHYSICS3D_OK
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics3d_set_collider_filter(
    w: *mut MqPhysics3dWorld,
    b: MqPhysics3dBody,
    layer: u32,
    mask: u32,
) -> i32 {
    if w.is_null() {
        return MQ_PHYSICS3D_ERR_INVALID_ARG;
    }
    let world = &mut *w;
    let Some(i) = world.lookup(b) else {
        return MQ_PHYSICS3D_ERR_INVALID_HANDLE;
    };
    world.slots[i].layer = layer;
    world.slots[i].mask = mask;
    if let Some(ch) = world.slots[i].collider {
        if let Some(c) = world.world.colliders.get_mut(ch) {
            c.set_collision_groups(groups(layer, mask));
        }
    }
    MQ_PHYSICS3D_OK
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics3d_set_collider_sensor(
    w: *mut MqPhysics3dWorld,
    b: MqPhysics3dBody,
    sensor: i32,
) -> i32 {
    if w.is_null() {
        return MQ_PHYSICS3D_ERR_INVALID_ARG;
    }
    let world = &mut *w;
    let Some(i) = world.lookup(b) else {
        return MQ_PHYSICS3D_ERR_INVALID_HANDLE;
    };
    world.slots[i].sensor = sensor != 0;
    if let Some(ch) = world.slots[i].collider {
        if let Some(c) = world.world.colliders.get_mut(ch) {
            c.set_sensor(sensor != 0);
        }
    }
    MQ_PHYSICS3D_OK
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics3d_set_collider_offset(
    w: *mut MqPhysics3dWorld,
    b: MqPhysics3dBody,
    position: *const Vec3,
    rotation: *const Quat,
) -> i32 {
    if w.is_null() || position.is_null() {
        return MQ_PHYSICS3D_ERR_INVALID_ARG;
    }
    let world = &mut *w;
    let Some(i) = world.lookup(b) else {
        return MQ_PHYSICS3D_ERR_INVALID_HANDLE;
    };
    let p = *position;
    if !p.x.is_finite() || !p.y.is_finite() || !p.z.is_finite() {
        return MQ_PHYSICS3D_ERR_INVALID_ARG;
    }
    if let Some(ch) = world.slots[i].collider {
        if let Some(c) = world.world.colliders.get_mut(ch) {
            let rot = if rotation.is_null() {
                c.position_wrt_parent().map(|p| p.rotation).unwrap_or(Rotation::IDENTITY)
            } else {
                let q = *rotation;
                if !valid_quat(&q) {
                    return MQ_PHYSICS3D_ERR_INVALID_ARG;
                }
                rot_from_quat(q)
            };
            c.set_position_wrt_parent(Pose::from_parts(vector(p), rot));
        }
    }
    MQ_PHYSICS3D_OK
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics3d_step(w: *mut MqPhysics3dWorld) -> i32 {
    if w.is_null() {
        return MQ_PHYSICS3D_ERR_INVALID_ARG;
    }
    catch_unwind(AssertUnwindSafe(|| (*w).step()))
        .map(|_| MQ_PHYSICS3D_OK)
        .unwrap_or(MQ_PHYSICS3D_ERR_INVALID_ARG)
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics3d_step_count(w: *mut MqPhysics3dWorld) -> u32 {
    if w.is_null() {
        0
    } else {
        (*w).step_count as u32
    }
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics3d_checksum(w: *mut MqPhysics3dWorld) -> u64 {
    if w.is_null() {
        2_166_136_261
    } else {
        (*w).checksum()
    }
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics3d_contact_count(w: *mut MqPhysics3dWorld) -> u32 {
    if w.is_null() {
        0
    } else {
        (*w).contacts.len() as u32
    }
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics3d_contact_at(
    w: *mut MqPhysics3dWorld,
    i: u32,
    out: *mut MqPhysics3dContact,
) -> i32 {
    if w.is_null() || out.is_null() {
        return MQ_PHYSICS3D_ERR_INVALID_ARG;
    }
    let world = &*w;
    let Some(c) = world.contacts.get(i as usize) else {
        return MQ_PHYSICS3D_ERR_INVALID_ARG;
    };
    *out = *c;
    MQ_PHYSICS3D_OK
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics3d_raycast(
    w: *mut MqPhysics3dWorld,
    ray: *const MqPhysics3dRay,
    out: *mut MqPhysics3dRayHit,
) -> i32 {
    if w.is_null() || ray.is_null() || out.is_null() {
        return MQ_PHYSICS3D_ERR_INVALID_ARG;
    }
    catch_unwind(AssertUnwindSafe(|| raycast_impl(&*w, &*ray, None, &mut *out)))
        .unwrap_or(MQ_PHYSICS3D_ERR_INVALID_ARG)
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics3d_raycast_filter(
    w: *mut MqPhysics3dWorld,
    ray: *const MqPhysics3dRay,
    layer: u32,
    mask: u32,
    out: *mut MqPhysics3dRayHit,
) -> i32 {
    if w.is_null() || ray.is_null() || out.is_null() {
        return MQ_PHYSICS3D_ERR_INVALID_ARG;
    }
    catch_unwind(AssertUnwindSafe(|| {
        raycast_impl(&*w, &*ray, Some(groups(layer, mask)), &mut *out)
    }))
    .unwrap_or(MQ_PHYSICS3D_ERR_INVALID_ARG)
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics3d_overlap_sphere(
    w: *mut MqPhysics3dWorld,
    center: *const Vec3,
    radius: f32,
    layer: u32,
    mask: u32,
    out: *mut MqPhysics3dBody,
    cap: u32,
    count: *mut u32,
) -> i32 {
    if w.is_null() || center.is_null() || count.is_null() || (cap > 0 && out.is_null()) {
        return MQ_PHYSICS3D_ERR_INVALID_ARG;
    }
    let c = *center;
    if !c.x.is_finite() || !c.y.is_finite() || !c.z.is_finite() || !(radius > 0.0) {
        return MQ_PHYSICS3D_ERR_INVALID_ARG;
    }
    let world = &*w;
    let query: SharedShape = SharedShape::ball(radius);
    let pose = Pose::from_translation(vector(c));
    let g = groups(layer, mask);
    let mut total = 0u32;
    for &i in &world.live {
        let slot = &world.slots[i as usize];
        let Some(ch) = slot.collider else { continue };
        let Some(collider) = world.world.colliders.get(ch) else { continue };
        if !g.test(collider.collision_groups()) {
            continue;
        }
        let intersects =
            rapier3d::parry::query::intersection_test(&pose, &*query, collider.position(), collider.shape())
                .map(|r| r.intersecting)
                .unwrap_or(false);
        if !intersects {
            continue;
        }
        if total < cap {
            *out.add(total as usize) =
                MqPhysics3dBody { index: i, generation: slot.generation };
        }
        total += 1;
    }
    *count = total;
    MQ_PHYSICS3D_OK
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics3d_stats(
    w: *mut MqPhysics3dWorld,
    out: *mut MqPhysics3dStats,
) -> i32 {
    if w.is_null() || out.is_null() {
        return MQ_PHYSICS3D_ERR_INVALID_ARG;
    }
    let world = &*w;
    let mut awake = 0u32;
    for &i in &world.live {
        if !world.slots[i as usize].sleeping {
            awake += 1;
        }
    }
    *out = MqPhysics3dStats {
        body_count: world.live.len() as u32,
        collider_count: world.live.len() as u32,
        contact_count: world.contacts.len() as u32,
        awake_body_count: awake,
        step_count: world.step_count,
    };
    MQ_PHYSICS3D_OK
}

// 编译期布局守护：与 abi/physics3d.h 的 C 结构逐字段一致（C++ 侧另有一份 static_assert）。
const _: () = {
    assert!(std::mem::size_of::<Vec3>() == 12);
    assert!(std::mem::size_of::<Quat>() == 16);
    assert!(std::mem::size_of::<MqPhysics3dBody>() == 8);
    assert!(std::mem::size_of::<MqPhysics3dConfig>() == 40);
    assert!(std::mem::size_of::<MqPhysics3dBodyDesc>() == 116);
    assert!(std::mem::size_of::<MqPhysics3dRay>() == 28);
    assert!(std::mem::size_of::<MqPhysics3dRayHit>() == 40);
    assert!(std::mem::size_of::<MqPhysics3dContact>() == 24);
    assert!(std::mem::size_of::<MqPhysics3dStats>() == 24);
};
