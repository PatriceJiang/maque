//! Rapier 2D backend for the maque `maque.physics.v1` C ABI plus the
//! capability-gated extended 2D API.
//!
//! The public v1 surface is frozen (ball/cuboid, static/kinematic/dynamic,
//! contacts, raycast, snapshot).  The extended surface adds rotation, body
//! properties, forces/impulses, filters/sensors, stats, capsules and joints.
//! Native `mq_physics_features()` returns 0, so runtime code can use the same
//! headers and fall back to the v1 path.

use std::os::raw::c_char;
use std::panic::{catch_unwind, AssertUnwindSafe};

use rapier2d::prelude::*;
use rapier2d::control::{CharacterAutostep, CharacterLength, KinematicCharacterController};

pub const MQ_PHYSICS_OK: i32 = 0;
pub const MQ_PHYSICS_ERR_INVALID_ARG: i32 = 1;
pub const MQ_PHYSICS_ERR_INVALID_HANDLE: i32 = 2;
pub const MQ_PHYSICS_ERR_OUT_OF_MEMORY: i32 = 3;
pub const MQ_PHYSICS_ERR_CAPACITY: i32 = 4;
pub const MQ_PHYSICS_ERR_NOT_SUPPORTED: i32 = 5;

pub const MQ_PHYSICS_BODY_STATIC: u32 = 0;
pub const MQ_PHYSICS_BODY_KINEMATIC: u32 = 1;
pub const MQ_PHYSICS_BODY_DYNAMIC: u32 = 2;

pub const MQ_PHYSICS_SHAPE_BALL: u32 = 0;
pub const MQ_PHYSICS_SHAPE_CUBOID: u32 = 1;
pub const MQ_PHYSICS_SHAPE_CAPSULE: u32 = 2;

pub const MQ_PHYSICS_BF_LOCK_ROTATION: u32 = 1 << 0;
pub const MQ_PHYSICS_BF_DISABLE_GRAVITY: u32 = 1 << 1;
pub const MQ_PHYSICS_BF_CCD: u32 = 1 << 2;
pub const MQ_PHYSICS_PLANE_INDEX: u32 = 0xFFFF_FFFF;

pub const MQ_PHYSICS_FEATURE_ROTATION: u32 = 1 << 0;
pub const MQ_PHYSICS_FEATURE_BODY_PROPERTIES: u32 = 1 << 1;
pub const MQ_PHYSICS_FEATURE_IMPULSE: u32 = 1 << 2;
pub const MQ_PHYSICS_FEATURE_COLLIDER_FILTER: u32 = 1 << 3;
pub const MQ_PHYSICS_FEATURE_SENSOR: u32 = 1 << 4;
pub const MQ_PHYSICS_FEATURE_STATS: u32 = 1 << 5;
pub const MQ_PHYSICS_FEATURE_JOINTS: u32 = 1 << 6;
pub const MQ_PHYSICS_FEATURE_CAPSULE: u32 = 1 << 7;
pub const MQ_PHYSICS_FEATURE_RAY_FILTER: u32 = 1 << 8;
pub const MQ_PHYSICS_FEATURE_COLLIDER_OFFSET: u32 = 1 << 9;
pub const MQ_PHYSICS_FEATURE_COMBINE_RULE: u32 = 1 << 10;
pub const MQ_PHYSICS_FEATURE_OVERLAP: u32 = 1 << 11;
pub const MQ_PHYSICS_FEATURE_MASS: u32 = 1 << 12;
pub const MQ_PHYSICS_FEATURE_CHARACTER: u32 = 1 << 13;

const DEFAULT_GRAVITY_Y: f32 = -900.0;
const DEFAULT_DT: f32 = 1.0 / 60.0;
const DEFAULT_ITERATIONS: u32 = 4;
const DEFAULT_MAX_BODIES: u32 = 256;
const MAX_BODIES: u32 = 65_535;
const CONTACT_SLOP: f32 = 0.25;
const STATE_HEADER: usize = 24;
const STATE_RECORD_V1: usize = 68;
const STATE_RECORD_V2: usize = 112;

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct MqPhysicsBody {
    pub index: u32,
    pub generation: u32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct MqPhysicsConfig {
    pub struct_size: u32,
    pub gravity_x: f32,
    pub gravity_y: f32,
    pub fixed_dt: f32,
    pub solver_iterations: u32,
    pub max_bodies: u32,
    pub seed: u64,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct MqPhysicsBodyDesc {
    pub struct_size: u32,
    pub type_: u32,
    pub shape: u32,
    pub x: f32,
    pub y: f32,
    pub vx: f32,
    pub vy: f32,
    pub radius: f32,
    pub half_w: f32,
    pub half_h: f32,
    pub mass: f32,
    pub restitution: f32,
    pub friction: f32,
    pub flags: u32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct MqPhysicsRay {
    pub ox: f32,
    pub oy: f32,
    pub dx: f32,
    pub dy: f32,
    pub max_toi: f32,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct MqPhysicsRayHit {
    pub has_hit: u32,
    pub body: MqPhysicsBody,
    pub toi: f32,
    pub x: f32,
    pub y: f32,
    pub nx: f32,
    pub ny: f32,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct MqPhysicsContact {
    pub a_index: u32,
    pub b_index: u32,
    pub nx: f32,
    pub ny: f32,
    pub depth: f32,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct MqPhysicsWorldStats {
    pub body_count: u32,
    pub collider_count: u32,
    pub contact_count: u32,
    pub awake_body_count: u32,
    pub step_count: u64,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct MqPhysicsJoint {
    pub index: u32,
    pub generation: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct MqPhysicsJointDesc {
    pub struct_size: u32,
    pub joint_type: u32,
    pub anchor_ax: f32,
    pub anchor_ay: f32,
    pub anchor_bx: f32,
    pub anchor_by: f32,
    pub axis_x: f32,
    pub axis_y: f32,
    pub limit_min: f32,
    pub limit_max: f32,
    pub motor_target_vel: f32,
    pub motor_max_force: f32,
    pub limits_enabled: u32,
    pub motor_enabled: u32,
}

#[repr(C)]
pub struct MqPhysicsV1 {
    pub abi_version: u32,
    pub name: *const c_char,
    pub create: Option<unsafe extern "C" fn(*const MqPhysicsConfig) -> *mut MqPhysicsWorld>,
    pub destroy: Option<unsafe extern "C" fn(*mut MqPhysicsWorld)>,
    pub add_body: Option<
        unsafe extern "C" fn(
            *mut MqPhysicsWorld,
            *const MqPhysicsBodyDesc,
            *mut MqPhysicsBody,
        ) -> i32,
    >,
    pub remove_body: Option<unsafe extern "C" fn(*mut MqPhysicsWorld, MqPhysicsBody) -> i32>,
    pub step: Option<unsafe extern "C" fn(*mut MqPhysicsWorld) -> i32>,
    pub get_transform:
        Option<unsafe extern "C" fn(*mut MqPhysicsWorld, MqPhysicsBody, *mut f32, *mut f32) -> i32>,
    pub set_transform:
        Option<unsafe extern "C" fn(*mut MqPhysicsWorld, MqPhysicsBody, f32, f32) -> i32>,
    pub set_velocity:
        Option<unsafe extern "C" fn(*mut MqPhysicsWorld, MqPhysicsBody, f32, f32) -> i32>,
    pub checksum: Option<unsafe extern "C" fn(*mut MqPhysicsWorld) -> u64>,
}

unsafe impl Sync for MqPhysicsV1 {}

#[derive(Clone, Copy)]
struct Slot {
    live: bool,
    generation: u32,
    body: Option<RigidBodyHandle>,
    collider: Option<ColliderHandle>,
    body_type: u32,
    shape: u32,
    flags: u32,
    x: f32,
    y: f32,
    prev_x: f32,
    prev_y: f32,
    vx: f32,
    vy: f32,
    angle: f32,
    prev_angle: f32,
    angvel: f32,
    radius: f32,
    half_w: f32,
    half_h: f32,
    mass: f32,
    restitution: f32,
    friction: f32,
    linear_damping: f32,
    angular_damping: f32,
    gravity_scale: f32,
    ccd: bool,
    sleeping: bool,
    sensor: bool,
    layer: u32,
    mask: u32,
}

impl Default for Slot {
    fn default() -> Self {
        Self {
            live: false,
            generation: 0,
            body: None,
            collider: None,
            body_type: MQ_PHYSICS_BODY_STATIC,
            shape: MQ_PHYSICS_SHAPE_BALL,
            flags: 0,
            x: 0.0,
            y: 0.0,
            prev_x: 0.0,
            prev_y: 0.0,
            vx: 0.0,
            vy: 0.0,
            angle: 0.0,
            prev_angle: 0.0,
            angvel: 0.0,
            radius: 0.0,
            half_w: 0.0,
            half_h: 0.0,
            mass: 1.0,
            restitution: 0.5,
            friction: 0.2,
            linear_damping: 0.0,
            angular_damping: 0.0,
            gravity_scale: 1.0,
            ccd: false,
            sleeping: false,
            sensor: false,
            layer: 1,
            mask: u32::MAX,
        }
    }
}

#[derive(Clone, Copy, Default)]
struct JointSlot {
    live: bool,
    generation: u32,
    handle: Option<ImpulseJointHandle>,
}

#[derive(Clone, Copy)]
struct Bounds {
    min_x: f32,
    min_y: f32,
    max_x: f32,
    max_y: f32,
}

#[derive(Clone, Copy)]
enum BoundarySide {
    Left,
    Right,
    Bottom,
    Top,
}

impl BoundarySide {
    fn normal(self) -> (f32, f32) {
        match self {
            BoundarySide::Left => (-1.0, 0.0),
            BoundarySide::Right => (1.0, 0.0),
            BoundarySide::Bottom => (0.0, -1.0),
            BoundarySide::Top => (0.0, 1.0),
        }
    }
}

pub struct MqPhysicsWorld {
    world: PhysicsWorld,
    slots: Vec<Slot>,
    live: Vec<u32>,
    max_bodies: u32,
    generation_base: u32,
    step_count: u64,
    bounds: Option<Bounds>,
    boundary_bodies: Vec<RigidBodyHandle>,
    boundary_colliders: Vec<(ColliderHandle, BoundarySide)>,
    contacts: Vec<MqPhysicsContact>,
    joints: Vec<JointSlot>,
    joint_count: u32,
}

fn put_u32(out: &mut Vec<u8>, v: u32) {
    out.extend_from_slice(&v.to_le_bytes());
}
fn put_u64(out: &mut Vec<u8>, v: u64) {
    out.extend_from_slice(&v.to_le_bytes());
}
fn put_f32(out: &mut Vec<u8>, v: f32) {
    out.extend_from_slice(&v.to_bits().to_le_bytes());
}
fn read_u32(data: &[u8], off: &mut usize) -> u32 {
    let v = u32::from_le_bytes(data[*off..*off + 4].try_into().unwrap());
    *off += 4;
    v
}
fn read_u64(data: &[u8], off: &mut usize) -> u64 {
    let v = u64::from_le_bytes(data[*off..*off + 8].try_into().unwrap());
    *off += 8;
    v
}
fn read_f32(data: &[u8], off: &mut usize) -> f32 {
    f32::from_bits(read_u32(data, off))
}

fn fnv_u32(mut h: u32, v: u32) -> u32 {
    for b in v.to_le_bytes() {
        h ^= b as u32;
        h = h.wrapping_mul(16_777_619);
    }
    h
}
fn fnv_u64(mut h: u32, v: u64) -> u32 {
    for b in v.to_le_bytes() {
        h ^= b as u32;
        h = h.wrapping_mul(16_777_619);
    }
    h
}
fn fnv_f32(h: u32, v: f32) -> u32 {
    fnv_u32(h, v.to_bits())
}

impl MqPhysicsWorld {
    fn new(cfg: &MqPhysicsConfig) -> Option<Self> {
        let cap = if cfg.max_bodies == 0 {
            DEFAULT_MAX_BODIES
        } else {
            cfg.max_bodies
        };
        if cap > MAX_BODIES || !(cfg.fixed_dt > 0.0) {
            return None;
        }
        let mut world = PhysicsWorld::default();
        world.gravity = Vector::new(cfg.gravity_x, cfg.gravity_y);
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
            bounds: None,
            boundary_bodies: Vec::new(),
            boundary_colliders: Vec::new(),
            contacts: Vec::new(),
            joints: vec![JointSlot::default(); 256],
            joint_count: 0,
        })
    }

    fn lookup(&self, h: MqPhysicsBody) -> Option<usize> {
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

    fn boundary_side(&self, c: ColliderHandle) -> Option<BoundarySide> {
        self.boundary_colliders
            .iter()
            .find_map(|&(h, side)| (h == c).then_some(side))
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

    fn clear_boundaries(&mut self) {
        for h in self.boundary_bodies.drain(..) {
            self.world.remove_body_with_colliders(h, true);
        }
        self.boundary_colliders.clear();
    }

    fn build_boundaries(&mut self) {
        let Some(b) = self.bounds else { return };
        let mid_x = (b.min_x + b.max_x) * 0.5;
        let mid_y = (b.min_y + b.max_y) * 0.5;
        let span_x = (b.max_x - b.min_x).abs().max(1.0) * 0.5 + 10_000.0;
        let span_y = (b.max_y - b.min_y).abs().max(1.0) * 0.5 + 10_000.0;
        let t = 0.5;
        let planes = [
            (BoundarySide::Left, Vector::new(b.min_x - t, mid_y), Vector::new(t, span_y)),
            (BoundarySide::Right, Vector::new(b.max_x + t, mid_y), Vector::new(t, span_y)),
            (BoundarySide::Bottom, Vector::new(mid_x, b.min_y - t), Vector::new(span_x, t)),
            (BoundarySide::Top, Vector::new(mid_x, b.max_y + t), Vector::new(span_x, t)),
        ];
        for (side, pos, half) in planes {
            let rb = RigidBodyBuilder::fixed().translation(pos);
            let collider = ColliderBuilder::cuboid(half.x, half.y)
                .friction(0.5)
                .restitution(0.0)
                .friction_combine_rule(CoefficientCombineRule::Max)
                .restitution_combine_rule(CoefficientCombineRule::Max)
                // 世界边界对任何 layer/mask 都生效（与 native 的四平面语义一致）。
                .collision_groups(InteractionGroups::all());
            let (bh, ch) = self.world.insert(rb, collider);
            self.boundary_bodies.push(bh);
            self.boundary_colliders.push((ch, side));
        }
    }

    fn rebuild_boundaries(&mut self) {
        self.clear_boundaries();
        self.build_boundaries();
    }

    fn refresh_contacts(&mut self) {
        use std::collections::BTreeMap;
        let mut map: BTreeMap<(u32, u32), MqPhysicsContact> = BTreeMap::new();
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
            let normal = manifold.data.normal;
            let side1 = self.boundary_side(pair.collider1);
            let side2 = self.boundary_side(pair.collider2);
            let i1 = self.body_index_for_collider(pair.collider1);
            let i2 = self.body_index_for_collider(pair.collider2);
            let plane = |body: u32, side: BoundarySide| {
                let (nx, ny) = side.normal();
                (
                    (body, MQ_PHYSICS_PLANE_INDEX),
                    MqPhysicsContact {
                        a_index: body,
                        b_index: MQ_PHYSICS_PLANE_INDEX,
                        nx,
                        ny,
                        depth,
                    },
                )
            };
            match (side1, side2, i1, i2) {
                (Some(s), None, None, Some(body)) => {
                    let (k, c) = plane(body, s);
                    map.insert(k, c);
                }
                (None, Some(s), Some(body), None) => {
                    let (k, c) = plane(body, s);
                    map.insert(k, c);
                }
                (None, None, Some(a), Some(b)) if a != b => {
                    let (a, b, flip) = if a < b { (a, b, false) } else { (b, a, true) };
                    let (mut nx, mut ny) = (normal.x, normal.y);
                    if flip {
                        nx = -nx;
                        ny = -ny;
                    }
                    let c = MqPhysicsContact { a_index: a, b_index: b, nx, ny, depth };
                    map.entry((a, b))
                        .and_modify(|old| {
                            if c.depth > old.depth {
                                *old = c;
                            }
                        })
                        .or_insert(c);
                }
                _ => {}
            }
        }
        self.contacts.clear();
        self.contacts.extend(map.into_values());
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

    fn make_body(&self, body_type: u32, x: f32, y: f32, vx: f32, vy: f32, flags: u32) -> RigidBodyBuilder {
        let mut rb = match body_type {
            MQ_PHYSICS_BODY_STATIC => RigidBodyBuilder::fixed(),
            MQ_PHYSICS_BODY_KINEMATIC => RigidBodyBuilder::kinematic_position_based(),
            _ => RigidBodyBuilder::dynamic(),
        }
        .translation(Vector::new(x, y))
        .linvel(Vector::new(vx, vy))
        .can_sleep(false);
        if flags & MQ_PHYSICS_BF_DISABLE_GRAVITY != 0 {
            rb = rb.gravity_scale(0.0);
        }
        if flags & MQ_PHYSICS_BF_LOCK_ROTATION != 0 {
            rb = rb.locked_axes(LockedAxes::ROTATION_LOCKED);
        }
        if flags & MQ_PHYSICS_BF_CCD != 0 {
            rb = rb.ccd_enabled(true);
        }
        rb
    }

    fn make_collider(
        &self,
        shape: u32,
        radius: f32,
        half_w: f32,
        half_h: f32,
        mass: f32,
        friction: f32,
        restitution: f32,
    ) -> ColliderBuilder {
        let cb = match shape {
            MQ_PHYSICS_SHAPE_BALL => ColliderBuilder::ball(radius),
            MQ_PHYSICS_SHAPE_CAPSULE => ColliderBuilder::capsule_y(half_w, radius),
            _ => ColliderBuilder::cuboid(half_w, half_h),
        };
        cb.friction(friction)
            .restitution(restitution)
            .friction_combine_rule(CoefficientCombineRule::Max)
            .restitution_combine_rule(CoefficientCombineRule::Max)
            .mass(mass)
    }

    fn add_body_internal(&mut self, d: &MqPhysicsBodyDesc) -> Result<MqPhysicsBody, i32> {
        if d.struct_size != 0 && (d.struct_size as usize) < std::mem::size_of::<MqPhysicsBodyDesc>() {
            return Err(MQ_PHYSICS_ERR_INVALID_ARG);
        }
        if d.type_ > MQ_PHYSICS_BODY_DYNAMIC {
            return Err(MQ_PHYSICS_ERR_INVALID_ARG);
        }
        if d.shape > MQ_PHYSICS_SHAPE_CAPSULE {
            return Err(MQ_PHYSICS_ERR_NOT_SUPPORTED);
        }
        let valid_shape = match d.shape {
            MQ_PHYSICS_SHAPE_BALL => d.radius > 0.0,
            MQ_PHYSICS_SHAPE_CAPSULE => d.radius > 0.0 && d.half_w > 0.0,
            _ => d.half_w > 0.0 && d.half_h > 0.0,
        };
        if !valid_shape {
            return Err(MQ_PHYSICS_ERR_INVALID_ARG);
        }
        if !(0.0..=1.0).contains(&d.restitution) || !(0.0..=1.0).contains(&d.friction) {
            return Err(MQ_PHYSICS_ERR_INVALID_ARG);
        }
        let Some(index) = self.find_free_body_slot() else {
            return Err(MQ_PHYSICS_ERR_CAPACITY);
        };
        let Some(generation) = self.next_generation(index) else {
            return Err(MQ_PHYSICS_ERR_CAPACITY);
        };
        let mass = if d.mass > 0.0 { d.mass } else { 1.0 };
        let rb = self.make_body(d.type_, d.x, d.y, d.vx, d.vy, d.flags);
        let cb = self.make_collider(d.shape, d.radius, d.half_w, d.half_h, mass, d.friction, d.restitution);
        let (bh, ch) = self.world.insert(rb, cb);
        self.slots[index as usize] = Slot {
            live: true,
            generation,
            body: Some(bh),
            collider: Some(ch),
            body_type: d.type_,
            shape: d.shape,
            flags: d.flags,
            x: d.x,
            y: d.y,
            prev_x: d.x,
            prev_y: d.y,
            vx: d.vx,
            vy: d.vy,
            radius: d.radius,
            half_w: d.half_w,
            half_h: d.half_h,
            mass,
            restitution: d.restitution,
            friction: d.friction,
            gravity_scale: if d.flags & MQ_PHYSICS_BF_DISABLE_GRAVITY != 0 { 0.0 } else { 1.0 },
            ccd: d.flags & MQ_PHYSICS_BF_CCD != 0,
            ..Slot::default()
        };
        self.live_insert(index);
        Ok(MqPhysicsBody { index, generation })
    }

    fn sync_from_rapier(&mut self) {
        for &i in &self.live {
            let slot = &mut self.slots[i as usize];
            let Some(bh) = slot.body else { continue };
            let Some(body) = self.world.bodies.get(bh) else { continue };
            let t = body.translation();
            let v = body.linvel();
            slot.x = t.x;
            slot.y = t.y;
            slot.vx = v.x;
            slot.vy = v.y;
            slot.angle = body.rotation().angle();
            slot.angvel = body.angvel();
            slot.sleeping = body.is_sleeping();
        }
    }

    fn step(&mut self) {
        for &i in &self.live {
            let slot = &mut self.slots[i as usize];
            slot.prev_x = slot.x;
            slot.prev_y = slot.y;
            slot.prev_angle = slot.angle;
        }
        self.world.step();
        // Rapier 的 add_force/add_torque 是累积量，不会在 step 后自动清零；
        // 每步后复位，避免 Continuous 力逐帧叠加（外层每帧重新施加一次）。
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
            h = fnv_f32(h, s.x);
            h = fnv_f32(h, s.y);
            h = fnv_f32(h, s.prev_x);
            h = fnv_f32(h, s.prev_y);
            h = fnv_f32(h, s.vx);
            h = fnv_f32(h, s.vy);
            h = fnv_f32(h, s.angle);
            h = fnv_f32(h, s.angvel);
            h = fnv_f32(h, s.radius);
            h = fnv_f32(h, s.half_w);
            h = fnv_f32(h, s.half_h);
            let inv = if s.body_type == MQ_PHYSICS_BODY_DYNAMIC && s.mass > 0.0 {
                1.0 / s.mass
            } else {
                0.0
            };
            h = fnv_f32(h, inv);
            h = fnv_f32(h, s.restitution);
            h = fnv_f32(h, s.friction);
            h = fnv_f32(h, s.linear_damping);
            h = fnv_f32(h, s.angular_damping);
            h = fnv_f32(h, s.gravity_scale);
            h = fnv_u32(h, s.layer);
            h = fnv_u32(h, s.mask);
            h = fnv_u32(h, s.sensor as u32);
            h = fnv_u32(h, s.sleeping as u32);
        }
        h as u64
    }

    fn save_state(&self) -> Vec<u8> {
        let mut out = Vec::with_capacity(STATE_HEADER + self.live.len() * STATE_RECORD_V2);
        put_u32(&mut out, 0x5053_514D);
        put_u32(&mut out, 2);
        put_u32(&mut out, self.live.len() as u32);
        put_u32(&mut out, self.max_bodies);
        put_u64(&mut out, self.step_count);
        for &i in &self.live {
            let s = &self.slots[i as usize];
            put_u32(&mut out, i);
            put_u32(&mut out, s.generation);
            put_u32(&mut out, s.body_type);
            put_u32(&mut out, s.shape);
            put_u32(&mut out, s.flags);
            put_f32(&mut out, s.x);
            put_f32(&mut out, s.y);
            put_f32(&mut out, s.prev_x);
            put_f32(&mut out, s.prev_y);
            put_f32(&mut out, s.vx);
            put_f32(&mut out, s.vy);
            put_f32(&mut out, s.angle);
            put_f32(&mut out, s.prev_angle);
            put_f32(&mut out, s.angvel);
            put_f32(&mut out, s.radius);
            put_f32(&mut out, s.half_w);
            put_f32(&mut out, s.half_h);
            put_f32(&mut out, s.mass);
            put_f32(&mut out, s.restitution);
            put_f32(&mut out, s.friction);
            put_f32(&mut out, s.linear_damping);
            put_f32(&mut out, s.angular_damping);
            put_f32(&mut out, s.gravity_scale);
            put_u32(&mut out, s.sensor as u32);
            put_u32(&mut out, s.layer);
            put_u32(&mut out, s.mask);
            put_u32(&mut out, s.sleeping as u32);
            put_u32(&mut out, s.ccd as u32);
        }
        out
    }

    fn load_state(&mut self, data: &[u8]) -> i32 {
        struct Loaded {
            index: u32,
            generation: u32,
            body_type: u32,
            shape: u32,
            flags: u32,
            x: f32,
            y: f32,
            px: f32,
            py: f32,
            vx: f32,
            vy: f32,
            angle: f32,
            pangle: f32,
            angvel: f32,
            radius: f32,
            half_w: f32,
            half_h: f32,
            mass: f32,
            restitution: f32,
            friction: f32,
            linear_damping: f32,
            angular_damping: f32,
            gravity_scale: f32,
            sensor: bool,
            layer: u32,
            mask: u32,
            sleeping: bool,
            ccd: bool,
        }
        if data.len() < STATE_HEADER {
            return MQ_PHYSICS_ERR_INVALID_ARG;
        }
        let mut o = 0usize;
        let magic = read_u32(data, &mut o);
        let version = read_u32(data, &mut o);
        let body_count = read_u32(data, &mut o);
        let max_bodies = read_u32(data, &mut o);
        let step_count = read_u64(data, &mut o);
        if magic != 0x5053_514D
            || !(version == 1 || version == 2)
            || body_count > self.max_bodies
            || max_bodies > self.max_bodies
        {
            return MQ_PHYSICS_ERR_INVALID_ARG;
        }
        let rec_size = if version == 1 { STATE_RECORD_V1 } else { STATE_RECORD_V2 };
        if data.len() < STATE_HEADER + body_count as usize * rec_size {
            return MQ_PHYSICS_ERR_INVALID_ARG;
        }
        let mut records = Vec::with_capacity(body_count as usize);
        let mut prev = 0u32;
        for n in 0..body_count as usize {
            let mut r = STATE_HEADER + n * rec_size;
            let index = read_u32(data, &mut r);
            let generation = read_u32(data, &mut r);
            let body_type = read_u32(data, &mut r);
            let shape = read_u32(data, &mut r);
            let flags = read_u32(data, &mut r);
            let x = read_f32(data, &mut r);
            let y = read_f32(data, &mut r);
            let px = read_f32(data, &mut r);
            let py = read_f32(data, &mut r);
            let vx = read_f32(data, &mut r);
            let vy = read_f32(data, &mut r);
            let (angle, pangle, angvel, radius, half_w, half_h, mass, restitution, friction,
                 linear_damping, angular_damping, gravity_scale, sensor, layer, mask, sleeping,
                 ccd) = if version == 1 {
                let radius = read_f32(data, &mut r);
                let half_w = read_f32(data, &mut r);
                let half_h = read_f32(data, &mut r);
                let inv_mass = read_f32(data, &mut r);
                let restitution = read_f32(data, &mut r);
                let friction = read_f32(data, &mut r);
                (
                    0.0, 0.0, 0.0, radius, half_w, half_h,
                    if inv_mass > 0.0 { 1.0 / inv_mass } else { 1.0 },
                    restitution, friction, 0.0, 0.0, 1.0, false, 1, u32::MAX, false,
                    flags & MQ_PHYSICS_BF_CCD != 0,
                )
            } else {
                (
                    read_f32(data, &mut r),
                    read_f32(data, &mut r),
                    read_f32(data, &mut r),
                    read_f32(data, &mut r),
                    read_f32(data, &mut r),
                    read_f32(data, &mut r),
                    read_f32(data, &mut r),
                    read_f32(data, &mut r),
                    read_f32(data, &mut r),
                    read_f32(data, &mut r),
                    read_f32(data, &mut r),
                    read_f32(data, &mut r),
                    read_u32(data, &mut r) != 0,
                    read_u32(data, &mut r),
                    read_u32(data, &mut r),
                    read_u32(data, &mut r) != 0,
                    read_u32(data, &mut r) != 0,
                )
            };
            if index == 0
                || index >= self.max_bodies
                || index <= prev
                || generation == 0
                || body_type > MQ_PHYSICS_BODY_DYNAMIC
                || shape > MQ_PHYSICS_SHAPE_CAPSULE
            {
                return MQ_PHYSICS_ERR_INVALID_ARG;
            }
            prev = index;
            records.push(Loaded {
                index, generation, body_type, shape, flags, x, y, px, py, vx, vy, angle,
                pangle, angvel, radius, half_w, half_h, mass, restitution, friction,
                linear_damping, angular_damping, gravity_scale, sensor, layer, mask, sleeping,
                ccd,
            });
        }

        for &i in &self.live {
            let slot = &mut self.slots[i as usize];
            if let Some(bh) = slot.body {
                self.world.remove_body_with_colliders(bh, true);
            }
            *slot = Slot::default();
        }
        self.live.clear();
        self.joints.iter_mut().for_each(|j| *j = JointSlot::default());
        self.joint_count = 0;

        for rec in records {
            let mut rb = self
                .make_body(rec.body_type, rec.x, rec.y, rec.vx, rec.vy, rec.flags)
                .angvel(rec.angvel)
                .rotation(rec.angle)
                .linear_damping(rec.linear_damping)
                .angular_damping(rec.angular_damping)
                .gravity_scale(rec.gravity_scale);
            if rec.ccd {
                rb = rb.ccd_enabled(true);
            }
            let cb = self
                .make_collider(rec.shape, rec.radius, rec.half_w, rec.half_h, rec.mass,
                               rec.friction, rec.restitution)
                .sensor(rec.sensor)
                .collision_groups(InteractionGroups::new(
                    Group::from_bits_truncate(rec.layer),
                    Group::from_bits_truncate(rec.mask),
                    InteractionTestMode::And,
                ));
            let (bh, ch) = self.world.insert(rb, cb);
            self.slots[rec.index as usize] = Slot {
                live: true,
                generation: rec.generation,
                body: Some(bh),
                collider: Some(ch),
                body_type: rec.body_type,
                shape: rec.shape,
                flags: rec.flags,
                x: rec.x,
                y: rec.y,
                prev_x: rec.px,
                prev_y: rec.py,
                vx: rec.vx,
                vy: rec.vy,
                angle: rec.angle,
                prev_angle: rec.pangle,
                angvel: rec.angvel,
                radius: rec.radius,
                half_w: rec.half_w,
                half_h: rec.half_h,
                mass: rec.mass,
                restitution: rec.restitution,
                friction: rec.friction,
                linear_damping: rec.linear_damping,
                angular_damping: rec.angular_damping,
                gravity_scale: rec.gravity_scale,
                ccd: rec.ccd,
                sleeping: rec.sleeping,
                sensor: rec.sensor,
                layer: rec.layer,
                mask: rec.mask,
            };
            self.live_insert(rec.index);
        }
        self.step_count = step_count;
        self.refresh_contacts();
        MQ_PHYSICS_OK
    }
}

// ---------------------------------------------------------------------------
// v1 C ABI
// ---------------------------------------------------------------------------

#[no_mangle]
pub unsafe extern "C" fn mq_physics_create(cfg: *const MqPhysicsConfig) -> *mut MqPhysicsWorld {
    catch_unwind(AssertUnwindSafe(|| {
        let mut resolved = MqPhysicsConfig {
            struct_size: std::mem::size_of::<MqPhysicsConfig>() as u32,
            gravity_x: 0.0,
            gravity_y: DEFAULT_GRAVITY_Y,
            fixed_dt: DEFAULT_DT,
            solver_iterations: DEFAULT_ITERATIONS,
            max_bodies: DEFAULT_MAX_BODIES,
            seed: 0,
        };
        if !cfg.is_null() {
            let c = &*cfg;
            if c.struct_size != 0 {
                if (c.struct_size as usize) < std::mem::size_of::<MqPhysicsConfig>() {
                    return std::ptr::null_mut();
                }
                resolved = *c;
            }
        }
        match MqPhysicsWorld::new(&resolved) {
            Some(w) => Box::into_raw(Box::new(w)),
            None => std::ptr::null_mut(),
        }
    }))
    .unwrap_or(std::ptr::null_mut())
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics_destroy(w: *mut MqPhysicsWorld) {
    if !w.is_null() {
        let _ = catch_unwind(AssertUnwindSafe(|| drop(Box::from_raw(w))));
    }
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics_add_body(
    w: *mut MqPhysicsWorld,
    d: *const MqPhysicsBodyDesc,
    out: *mut MqPhysicsBody,
) -> i32 {
    if w.is_null() || d.is_null() || out.is_null() {
        return MQ_PHYSICS_ERR_INVALID_ARG;
    }
    catch_unwind(AssertUnwindSafe(|| {
        let world = &mut *w;
        match world.add_body_internal(&*d) {
            Ok(b) => {
                *out = b;
                MQ_PHYSICS_OK
            }
            Err(e) => e,
        }
    }))
    .unwrap_or(MQ_PHYSICS_ERR_INVALID_ARG)
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics_remove_body(
    w: *mut MqPhysicsWorld,
    b: MqPhysicsBody,
) -> i32 {
    if w.is_null() {
        return MQ_PHYSICS_ERR_INVALID_ARG;
    }
    let world = &mut *w;
    let Some(i) = world.lookup(b) else {
        return MQ_PHYSICS_ERR_INVALID_HANDLE;
    };
    if let Some(bh) = world.slots[i].body {
        world.world.remove_body_with_colliders(bh, true);
    }
    world.live_erase(b.index);
    let next = world.slots[i].generation.wrapping_add(1).max(1);
    world.slots[i] = Slot { generation: next, ..Slot::default() };
    MQ_PHYSICS_OK
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics_body_count(w: *mut MqPhysicsWorld) -> i32 {
    if w.is_null() { -1 } else { (*w).live.len() as i32 }
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics_body_valid(w: *mut MqPhysicsWorld, b: MqPhysicsBody) -> i32 {
    if w.is_null() { -1 } else { (*w).lookup(b).is_some() as i32 }
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics_get_transform(
    w: *mut MqPhysicsWorld,
    b: MqPhysicsBody,
    x: *mut f32,
    y: *mut f32,
) -> i32 {
    if w.is_null() || x.is_null() || y.is_null() {
        return MQ_PHYSICS_ERR_INVALID_ARG;
    }
    let world = &*w;
    let Some(i) = world.lookup(b) else {
        return MQ_PHYSICS_ERR_INVALID_HANDLE;
    };
    *x = world.slots[i].x;
    *y = world.slots[i].y;
    MQ_PHYSICS_OK
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics_set_transform(
    w: *mut MqPhysicsWorld,
    b: MqPhysicsBody,
    x: f32,
    y: f32,
) -> i32 {
    if w.is_null() {
        return MQ_PHYSICS_ERR_INVALID_ARG;
    }
    let world = &mut *w;
    let Some(i) = world.lookup(b) else {
        return MQ_PHYSICS_ERR_INVALID_HANDLE;
    };
    let s = &mut world.slots[i];
    s.x = x; s.y = y; s.prev_x = x; s.prev_y = y;
    if let Some(bh) = s.body {
        if let Some(body) = world.world.bodies.get_mut(bh) {
            if s.body_type == BODY_KINEMATIC {
                body.set_next_kinematic_translation(Vector::new(x, y));
            } else {
                body.set_translation(Vector::new(x, y), true);
            }
        }
    }
    MQ_PHYSICS_OK
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics_get_velocity(
    w: *mut MqPhysicsWorld,
    b: MqPhysicsBody,
    vx: *mut f32,
    vy: *mut f32,
) -> i32 {
    if w.is_null() || vx.is_null() || vy.is_null() {
        return MQ_PHYSICS_ERR_INVALID_ARG;
    }
    let world = &*w;
    let Some(i) = world.lookup(b) else {
        return MQ_PHYSICS_ERR_INVALID_HANDLE;
    };
    *vx = world.slots[i].vx;
    *vy = world.slots[i].vy;
    MQ_PHYSICS_OK
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics_set_velocity(
    w: *mut MqPhysicsWorld,
    b: MqPhysicsBody,
    vx: f32,
    vy: f32,
) -> i32 {
    if w.is_null() {
        return MQ_PHYSICS_ERR_INVALID_ARG;
    }
    let world = &mut *w;
    let Some(i) = world.lookup(b) else {
        return MQ_PHYSICS_ERR_INVALID_HANDLE;
    };
    let s = &mut world.slots[i];
    s.vx = vx; s.vy = vy;
    if let Some(bh) = s.body {
        if let Some(body) = world.world.bodies.get_mut(bh) {
            body.set_linvel(Vector::new(vx, vy), true);
        }
    }
    MQ_PHYSICS_OK
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics_interpolate(
    w: *mut MqPhysicsWorld,
    b: MqPhysicsBody,
    alpha: f32,
    x: *mut f32,
    y: *mut f32,
) -> i32 {
    if w.is_null() || x.is_null() || y.is_null() {
        return MQ_PHYSICS_ERR_INVALID_ARG;
    }
    let world = &*w;
    let Some(i) = world.lookup(b) else {
        return MQ_PHYSICS_ERR_INVALID_HANDLE;
    };
    let s = &world.slots[i];
    *x = s.prev_x + (s.x - s.prev_x) * alpha;
    *y = s.prev_y + (s.y - s.prev_y) * alpha;
    MQ_PHYSICS_OK
}

fn raycast_impl(
    world: &MqPhysicsWorld,
    r: &MqPhysicsRay,
    groups: Option<InteractionGroups>,
    out: &mut MqPhysicsRayHit,
) -> i32 {
    if !(r.max_toi > 0.0) || !r.dx.is_finite() || !r.dy.is_finite() {
        return MQ_PHYSICS_ERR_INVALID_ARG;
    }
    let len = (r.dx * r.dx + r.dy * r.dy).sqrt();
    if !(len > 1.0e-6) {
        return MQ_PHYSICS_ERR_INVALID_ARG;
    }
    let dir = Vector::new(r.dx / len, r.dy / len);
    let ray = Ray::new(Vector::new(r.ox, r.oy), dir);
    let mut best: Option<(ColliderHandle, Real, rapier2d::parry::query::RayIntersection)> = None;
    for &i in &world.live {
        let slot = &world.slots[i as usize];
        let Some(ch) = slot.collider else { continue };
        let Some(collider) = world.world.colliders.get(ch) else { continue };
        if let Some(g) = groups {
            if !g.test(collider.collision_groups()) {
                continue;
            }
        }
        if let Some(hit) = collider.shape().cast_ray_and_get_normal(
            collider.position(),
            &ray,
            r.max_toi,
            true,
        ) {
            if best.as_ref().map_or(true, |b| hit.time_of_impact < b.1) {
                best = Some((ch, hit.time_of_impact, hit));
            }
        }
    }
    let Some((collider, toi, inter)) = best else {
        *out = MqPhysicsRayHit::default();
        return MQ_PHYSICS_OK;
    };
    let Some(body_index) = world.body_index_for_collider(collider) else {
        *out = MqPhysicsRayHit::default();
        return MQ_PHYSICS_OK;
    };
    *out = MqPhysicsRayHit {
        has_hit: 1,
        body: MqPhysicsBody {
            index: body_index,
            generation: world.slots[body_index as usize].generation,
        },
        toi,
        x: r.ox + dir.x * toi,
        y: r.oy + dir.y * toi,
        nx: inter.normal.x,
        ny: inter.normal.y,
    };
    MQ_PHYSICS_OK
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics_raycast(
    w: *mut MqPhysicsWorld,
    ray: *const MqPhysicsRay,
    out: *mut MqPhysicsRayHit,
) -> i32 {
    if w.is_null() || ray.is_null() || out.is_null() {
        return MQ_PHYSICS_ERR_INVALID_ARG;
    }
    raycast_impl(&*w, &*ray, None, &mut *out)
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics_set_bounds(
    w: *mut MqPhysicsWorld,
    min_x: f32,
    min_y: f32,
    max_x: f32,
    max_y: f32,
) -> i32 {
    if w.is_null() || !(min_x <= max_x) || !(min_y <= max_y) {
        return MQ_PHYSICS_ERR_INVALID_ARG;
    }
    let world = &mut *w;
    world.bounds = Some(Bounds { min_x, min_y, max_x, max_y });
    world.rebuild_boundaries();
    MQ_PHYSICS_OK
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics_step(w: *mut MqPhysicsWorld) -> i32 {
    if w.is_null() {
        return MQ_PHYSICS_ERR_INVALID_ARG;
    }
    catch_unwind(AssertUnwindSafe(|| (*w).step()))
        .map(|_| MQ_PHYSICS_OK)
        .unwrap_or(MQ_PHYSICS_ERR_INVALID_ARG)
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics_step_count(w: *mut MqPhysicsWorld) -> u32 {
    if w.is_null() { 0 } else { (*w).step_count as u32 }
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics_checksum(w: *mut MqPhysicsWorld) -> u64 {
    if w.is_null() { 2_166_136_261 } else { (*w).checksum() }
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics_contact_count(w: *mut MqPhysicsWorld) -> u32 {
    if w.is_null() { 0 } else { (*w).contacts.len() as u32 }
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics_contact_at(
    w: *mut MqPhysicsWorld,
    i: u32,
    out: *mut MqPhysicsContact,
) -> i32 {
    if w.is_null() || out.is_null() {
        return MQ_PHYSICS_ERR_INVALID_ARG;
    }
    let world = &*w;
    let Some(c) = world.contacts.get(i as usize) else {
        return MQ_PHYSICS_ERR_INVALID_ARG;
    };
    *out = *c;
    MQ_PHYSICS_OK
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics_state_size(w: *mut MqPhysicsWorld) -> usize {
    if w.is_null() { 0 } else { STATE_HEADER + (*w).live.len() * STATE_RECORD_V2 }
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics_save_state(
    w: *mut MqPhysicsWorld,
    out: *mut std::ffi::c_void,
    cap: usize,
) -> usize {
    if w.is_null() {
        return 0;
    }
    let blob = (*w).save_state();
    if out.is_null() || cap < blob.len() {
        return blob.len();
    }
    std::ptr::copy_nonoverlapping(blob.as_ptr(), out as *mut u8, blob.len());
    blob.len()
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics_load_state(
    w: *mut MqPhysicsWorld,
    data: *const std::ffi::c_void,
    size: usize,
) -> i32 {
    if w.is_null() || data.is_null() {
        return MQ_PHYSICS_ERR_INVALID_ARG;
    }
    let slice = std::slice::from_raw_parts(data as *const u8, size);
    catch_unwind(AssertUnwindSafe(|| (*w).load_state(slice)))
        .unwrap_or(MQ_PHYSICS_ERR_INVALID_ARG)
}

// ---------------------------------------------------------------------------
// Extended 2D API
// ---------------------------------------------------------------------------

#[no_mangle]
pub extern "C" fn mq_physics_features() -> u32 {
    MQ_PHYSICS_FEATURE_ROTATION
        | MQ_PHYSICS_FEATURE_BODY_PROPERTIES
        | MQ_PHYSICS_FEATURE_IMPULSE
        | MQ_PHYSICS_FEATURE_COLLIDER_FILTER
        | MQ_PHYSICS_FEATURE_SENSOR
        | MQ_PHYSICS_FEATURE_STATS
        | MQ_PHYSICS_FEATURE_JOINTS
        | MQ_PHYSICS_FEATURE_CAPSULE
        | MQ_PHYSICS_FEATURE_RAY_FILTER
        | MQ_PHYSICS_FEATURE_COLLIDER_OFFSET
        | MQ_PHYSICS_FEATURE_COMBINE_RULE
        | MQ_PHYSICS_FEATURE_OVERLAP
        | MQ_PHYSICS_FEATURE_MASS
        | MQ_PHYSICS_FEATURE_CHARACTER
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics_get_body_rotation(
    w: *mut MqPhysicsWorld,
    b: MqPhysicsBody,
    angle: *mut f32,
) -> i32 {
    if w.is_null() || angle.is_null() {
        return MQ_PHYSICS_ERR_INVALID_ARG;
    }
    let world = &*w;
    let Some(i) = world.lookup(b) else {
        return MQ_PHYSICS_ERR_INVALID_HANDLE;
    };
    *angle = world.slots[i].angle;
    MQ_PHYSICS_OK
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics_set_body_rotation(
    w: *mut MqPhysicsWorld,
    b: MqPhysicsBody,
    angle: f32,
) -> i32 {
    if w.is_null() {
        return MQ_PHYSICS_ERR_INVALID_ARG;
    }
    let world = &mut *w;
    let Some(i) = world.lookup(b) else {
        return MQ_PHYSICS_ERR_INVALID_HANDLE;
    };
    world.slots[i].angle = angle;
    world.slots[i].prev_angle = angle;
    if let Some(bh) = world.slots[i].body {
        if let Some(body) = world.world.bodies.get_mut(bh) {
            body.set_rotation(Rotation::new(angle), true);
        }
    }
    MQ_PHYSICS_OK
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics_get_body_angular_velocity(
    w: *mut MqPhysicsWorld,
    b: MqPhysicsBody,
    angvel: *mut f32,
) -> i32 {
    if w.is_null() || angvel.is_null() {
        return MQ_PHYSICS_ERR_INVALID_ARG;
    }
    let world = &*w;
    let Some(i) = world.lookup(b) else {
        return MQ_PHYSICS_ERR_INVALID_HANDLE;
    };
    *angvel = world.slots[i].angvel;
    MQ_PHYSICS_OK
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics_set_body_angular_velocity(
    w: *mut MqPhysicsWorld,
    b: MqPhysicsBody,
    angvel: f32,
) -> i32 {
    if w.is_null() {
        return MQ_PHYSICS_ERR_INVALID_ARG;
    }
    let world = &mut *w;
    let Some(i) = world.lookup(b) else {
        return MQ_PHYSICS_ERR_INVALID_HANDLE;
    };
    world.slots[i].angvel = angvel;
    if let Some(bh) = world.slots[i].body {
        if let Some(body) = world.world.bodies.get_mut(bh) {
            body.set_angvel(angvel, true);
        }
    }
    MQ_PHYSICS_OK
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics_set_body_type(
    w: *mut MqPhysicsWorld,
    b: MqPhysicsBody,
    body_type: u32,
) -> i32 {
    if w.is_null() || body_type > MQ_PHYSICS_BODY_DYNAMIC {
        return MQ_PHYSICS_ERR_INVALID_ARG;
    }
    let world = &mut *w;
    let Some(i) = world.lookup(b) else {
        return MQ_PHYSICS_ERR_INVALID_HANDLE;
    };
    world.slots[i].body_type = body_type;
    let rb_type = match body_type {
        MQ_PHYSICS_BODY_STATIC => RigidBodyType::Fixed,
        MQ_PHYSICS_BODY_KINEMATIC => RigidBodyType::KinematicPositionBased,
        _ => RigidBodyType::Dynamic,
    };
    if let Some(bh) = world.slots[i].body {
        if let Some(body) = world.world.bodies.get_mut(bh) {
            body.set_body_type(rb_type, true);
        }
    }
    MQ_PHYSICS_OK
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics_set_body_properties(
    w: *mut MqPhysicsWorld,
    b: MqPhysicsBody,
    mass: f32,
    linear_damping: f32,
    angular_damping: f32,
    gravity_scale: f32,
) -> i32 {
    if w.is_null() {
        return MQ_PHYSICS_ERR_INVALID_ARG;
    }
    let world = &mut *w;
    let Some(i) = world.lookup(b) else {
        return MQ_PHYSICS_ERR_INVALID_HANDLE;
    };
    let slot = &mut world.slots[i];
    if mass > 0.0 {
        slot.mass = mass;
        if let Some(ch) = slot.collider {
            if let Some(c) = world.world.colliders.get_mut(ch) {
                c.set_mass(mass);
            }
        }
    }
    if linear_damping >= 0.0 { slot.linear_damping = linear_damping; }
    if angular_damping >= 0.0 { slot.angular_damping = angular_damping; }
    if gravity_scale >= 0.0 { slot.gravity_scale = gravity_scale; }
    let (ld, ad, gs) = (slot.linear_damping, slot.angular_damping, slot.gravity_scale);
    if let Some(bh) = slot.body {
        if let Some(body) = world.world.bodies.get_mut(bh) {
            body.set_linear_damping(ld);
            body.set_angular_damping(ad);
            body.set_gravity_scale(gs, true);
        }
    }
    MQ_PHYSICS_OK
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics_get_body_mass(
    w: *mut MqPhysicsWorld,
    b: MqPhysicsBody,
    mass: *mut f32,
) -> i32 {
    if w.is_null() || mass.is_null() {
        return MQ_PHYSICS_ERR_INVALID_ARG;
    }
    let world = &*w;
    let Some(i) = world.lookup(b) else {
        return MQ_PHYSICS_ERR_INVALID_HANDLE;
    };
    let Some(bh) = world.slots[i].body else {
        return MQ_PHYSICS_ERR_INVALID_HANDLE;
    };
    let Some(body) = world.world.bodies.get(bh) else {
        return MQ_PHYSICS_ERR_INVALID_HANDLE;
    };
    *mass = body.mass();
    MQ_PHYSICS_OK
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics_set_body_ccd(
    w: *mut MqPhysicsWorld,
    b: MqPhysicsBody,
    enabled: i32,
) -> i32 {
    if w.is_null() {
        return MQ_PHYSICS_ERR_INVALID_ARG;
    }
    let world = &mut *w;
    let Some(i) = world.lookup(b) else {
        return MQ_PHYSICS_ERR_INVALID_HANDLE;
    };
    world.slots[i].ccd = enabled != 0;
    if let Some(bh) = world.slots[i].body {
        if let Some(body) = world.world.bodies.get_mut(bh) {
            body.enable_ccd(enabled != 0);
        }
    }
    MQ_PHYSICS_OK
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics_set_body_sleeping(
    w: *mut MqPhysicsWorld,
    b: MqPhysicsBody,
    sleeping: i32,
) -> i32 {
    if w.is_null() {
        return MQ_PHYSICS_ERR_INVALID_ARG;
    }
    let world = &mut *w;
    let Some(i) = world.lookup(b) else {
        return MQ_PHYSICS_ERR_INVALID_HANDLE;
    };
    world.slots[i].sleeping = sleeping != 0;
    if let Some(bh) = world.slots[i].body {
        if let Some(body) = world.world.bodies.get_mut(bh) {
            if sleeping != 0 { body.sleep(); } else { body.wake_up(true); }
        }
    }
    MQ_PHYSICS_OK
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics_apply_force(
    w: *mut MqPhysicsWorld,
    b: MqPhysicsBody,
    fx: f32,
    fy: f32,
    px: f32,
    py: f32,
) -> i32 {
    if w.is_null() {
        return MQ_PHYSICS_ERR_INVALID_ARG;
    }
    let world = &mut *w;
    let Some(i) = world.lookup(b) else {
        return MQ_PHYSICS_ERR_INVALID_HANDLE;
    };
    let Some(bh) = world.slots[i].body else {
        return MQ_PHYSICS_ERR_INVALID_HANDLE;
    };
    if let Some(body) = world.world.bodies.get_mut(bh) {
        if px == 0.0 && py == 0.0 {
            body.add_force(Vector::new(fx, fy), true);
        } else {
            body.add_force_at_point(Vector::new(fx, fy), Vector::new(px, py), true);
        }
    }
    MQ_PHYSICS_OK
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics_apply_impulse(
    w: *mut MqPhysicsWorld,
    b: MqPhysicsBody,
    ix: f32,
    iy: f32,
    px: f32,
    py: f32,
) -> i32 {
    if w.is_null() {
        return MQ_PHYSICS_ERR_INVALID_ARG;
    }
    let world = &mut *w;
    let Some(i) = world.lookup(b) else {
        return MQ_PHYSICS_ERR_INVALID_HANDLE;
    };
    let Some(bh) = world.slots[i].body else {
        return MQ_PHYSICS_ERR_INVALID_HANDLE;
    };
    if let Some(body) = world.world.bodies.get_mut(bh) {
        if px == 0.0 && py == 0.0 {
            body.apply_impulse(Vector::new(ix, iy), true);
        } else {
            body.apply_impulse_at_point(Vector::new(ix, iy), Vector::new(px, py), true);
        }
    }
    MQ_PHYSICS_OK
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics_apply_torque(
    w: *mut MqPhysicsWorld,
    b: MqPhysicsBody,
    torque: f32,
) -> i32 {
    if w.is_null() {
        return MQ_PHYSICS_ERR_INVALID_ARG;
    }
    let world = &mut *w;
    let Some(i) = world.lookup(b) else {
        return MQ_PHYSICS_ERR_INVALID_HANDLE;
    };
    if let Some(bh) = world.slots[i].body {
        if let Some(body) = world.world.bodies.get_mut(bh) {
            body.add_torque(torque, true);
        }
    }
    MQ_PHYSICS_OK
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics_apply_angular_impulse(
    w: *mut MqPhysicsWorld,
    b: MqPhysicsBody,
    impulse: f32,
) -> i32 {
    if w.is_null() {
        return MQ_PHYSICS_ERR_INVALID_ARG;
    }
    let world = &mut *w;
    let Some(i) = world.lookup(b) else {
        return MQ_PHYSICS_ERR_INVALID_HANDLE;
    };
    if let Some(bh) = world.slots[i].body {
        if let Some(body) = world.world.bodies.get_mut(bh) {
            body.apply_torque_impulse(impulse, true);
        }
    }
    MQ_PHYSICS_OK
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics_set_collider_material(
    w: *mut MqPhysicsWorld,
    b: MqPhysicsBody,
    friction: f32,
    restitution: f32,
) -> i32 {
    if w.is_null() || !(0.0..=1.0).contains(&friction) || !(0.0..=1.0).contains(&restitution) {
        return MQ_PHYSICS_ERR_INVALID_ARG;
    }
    let world = &mut *w;
    let Some(i) = world.lookup(b) else {
        return MQ_PHYSICS_ERR_INVALID_HANDLE;
    };
    world.slots[i].friction = friction;
    world.slots[i].restitution = restitution;
    if let Some(ch) = world.slots[i].collider {
        if let Some(c) = world.world.colliders.get_mut(ch) {
            c.set_friction(friction);
            c.set_restitution(restitution);
        }
    }
    MQ_PHYSICS_OK
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics_set_collider_offset(
    w: *mut MqPhysicsWorld,
    b: MqPhysicsBody,
    x: f32,
    y: f32,
    angle: f32,
) -> i32 {
    if w.is_null() {
        return MQ_PHYSICS_ERR_INVALID_ARG;
    }
    let world = &mut *w;
    let Some(i) = world.lookup(b) else {
        return MQ_PHYSICS_ERR_INVALID_HANDLE;
    };
    if let Some(ch) = world.slots[i].collider {
        if let Some(c) = world.world.colliders.get_mut(ch) {
            c.set_translation_wrt_parent(Vector::new(x, y));
            c.set_rotation_wrt_parent(angle);
        }
    }
    MQ_PHYSICS_OK
}

fn combine_rule(v: u32) -> Option<CoefficientCombineRule> {
    match v {
        0 => Some(CoefficientCombineRule::Average),
        1 => Some(CoefficientCombineRule::Min),
        2 => Some(CoefficientCombineRule::Multiply),
        3 => Some(CoefficientCombineRule::Max),
        _ => None,
    }
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics_set_collider_combine(
    w: *mut MqPhysicsWorld,
    b: MqPhysicsBody,
    friction_rule: u32,
    restitution_rule: u32,
) -> i32 {
    if w.is_null() {
        return MQ_PHYSICS_ERR_INVALID_ARG;
    }
    let Some(fr) = combine_rule(friction_rule) else {
        return MQ_PHYSICS_ERR_INVALID_ARG;
    };
    let Some(rr) = combine_rule(restitution_rule) else {
        return MQ_PHYSICS_ERR_INVALID_ARG;
    };
    let world = &mut *w;
    let Some(i) = world.lookup(b) else {
        return MQ_PHYSICS_ERR_INVALID_HANDLE;
    };
    if let Some(ch) = world.slots[i].collider {
        if let Some(c) = world.world.colliders.get_mut(ch) {
            c.set_friction_combine_rule(fr);
            c.set_restitution_combine_rule(rr);
        }
    }
    MQ_PHYSICS_OK
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics_set_collider_filter(
    w: *mut MqPhysicsWorld,
    b: MqPhysicsBody,
    layer: u32,
    mask: u32,
) -> i32 {
    if w.is_null() {
        return MQ_PHYSICS_ERR_INVALID_ARG;
    }
    let world = &mut *w;
    let Some(i) = world.lookup(b) else {
        return MQ_PHYSICS_ERR_INVALID_HANDLE;
    };
    world.slots[i].layer = layer;
    world.slots[i].mask = mask;
    if let Some(ch) = world.slots[i].collider {
        if let Some(c) = world.world.colliders.get_mut(ch) {
            c.set_collision_groups(InteractionGroups::new(
                Group::from_bits_truncate(layer),
                Group::from_bits_truncate(mask),
                InteractionTestMode::And,
            ));
        }
    }
    MQ_PHYSICS_OK
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics_set_collider_sensor(
    w: *mut MqPhysicsWorld,
    b: MqPhysicsBody,
    sensor: i32,
) -> i32 {
    if w.is_null() {
        return MQ_PHYSICS_ERR_INVALID_ARG;
    }
    let world = &mut *w;
    let Some(i) = world.lookup(b) else {
        return MQ_PHYSICS_ERR_INVALID_HANDLE;
    };
    world.slots[i].sensor = sensor != 0;
    if let Some(ch) = world.slots[i].collider {
        if let Some(c) = world.world.colliders.get_mut(ch) {
            c.set_sensor(sensor != 0);
        }
    }
    MQ_PHYSICS_OK
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics_stats(
    w: *mut MqPhysicsWorld,
    out: *mut MqPhysicsWorldStats,
) -> i32 {
    if w.is_null() || out.is_null() {
        return MQ_PHYSICS_ERR_INVALID_ARG;
    }
    let world = &*w;
    let awake = world.live.iter().filter(|&&i| !world.slots[i as usize].sleeping).count();
    *out = MqPhysicsWorldStats {
        body_count: world.live.len() as u32,
        collider_count: (world.live.len() + world.boundary_colliders.len()) as u32,
        contact_count: world.contacts.len() as u32,
        awake_body_count: awake as u32,
        step_count: world.step_count,
    };
    MQ_PHYSICS_OK
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics_raycast_filter(
    w: *mut MqPhysicsWorld,
    ray: *const MqPhysicsRay,
    layer: u32,
    mask: u32,
    out: *mut MqPhysicsRayHit,
) -> i32 {
    if w.is_null() || ray.is_null() || out.is_null() {
        return MQ_PHYSICS_ERR_INVALID_ARG;
    }
    let groups = InteractionGroups::new(
        Group::from_bits_truncate(layer),
        Group::from_bits_truncate(mask),
        InteractionTestMode::And,
    );
    raycast_impl(&*w, &*ray, Some(groups), &mut *out)
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics_overlap_shape(
    w: *mut MqPhysicsWorld,
    x: f32,
    y: f32,
    shape: u32,
    radius: f32,
    half_w: f32,
    half_h: f32,
    layer: u32,
    mask: u32,
    out: *mut MqPhysicsBody,
    cap: u32,
    count: *mut u32,
) -> i32 {
    if w.is_null() || count.is_null() || (cap > 0 && out.is_null()) {
        return MQ_PHYSICS_ERR_INVALID_ARG;
    }
    if !x.is_finite() || !y.is_finite() {
        return MQ_PHYSICS_ERR_INVALID_ARG;
    }
    let query: SharedShape = match shape {
        0 if radius > 0.0 => SharedShape::ball(radius),
        1 if half_w > 0.0 && half_h > 0.0 => SharedShape::cuboid(half_w, half_h),
        2 if (half_w > 0.0 || half_h > 0.0) && radius > 0.0 => {
            let hh = if half_h > 0.0 { half_h } else { half_w };
            SharedShape::capsule_y(hh, radius)
        }
        _ => return MQ_PHYSICS_ERR_INVALID_ARG,
    };
    let pose = Pose::from_translation(Vector::new(x, y));
    let groups = InteractionGroups::new(
        Group::from_bits_truncate(layer),
        Group::from_bits_truncate(mask),
        InteractionTestMode::And,
    );
    let world = &*w;
    let mut total = 0u32;
    for &i in &world.live {
        let slot = &world.slots[i as usize];
        let Some(ch) = slot.collider else { continue };
        let Some(collider) = world.world.colliders.get(ch) else { continue };
        if !groups.test(collider.collision_groups()) {
            continue;
        }
        let intersects = rapier2d::parry::query::intersection_test(
            &pose,
            &*query,
            collider.position(),
            collider.shape(),
        )
        .map(|r| r.intersecting)
        .unwrap_or(false);
        if !intersects {
            continue;
        }
        if total < cap {
            *out.add(total as usize) = MqPhysicsBody {
                index: i,
                generation: slot.generation,
            };
        }
        total += 1;
    }
    *count = total;
    MQ_PHYSICS_OK
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics_character_move(
    w: *mut MqPhysicsWorld,
    b: MqPhysicsBody,
    dx: f32,
    dy: f32,
    up_x: f32,
    up_y: f32,
    max_slope_deg: f32,
    step_height: f32,
    snap_length: f32,
    out_dx: *mut f32,
    out_dy: *mut f32,
    flags: *mut u32,
    nx: *mut f32,
    ny: *mut f32,
) -> i32 {
    if w.is_null() || !dx.is_finite() || !dy.is_finite() {
        return MQ_PHYSICS_ERR_INVALID_ARG;
    }
    let world = &mut *w;
    let Some(i) = world.lookup(b) else {
        return MQ_PHYSICS_ERR_INVALID_HANDLE;
    };
    let (Some(bh), Some(ch)) = (world.slots[i].body, world.slots[i].collider) else {
        return MQ_PHYSICS_ERR_INVALID_HANDLE;
    };
    if world.world.bodies.get(bh).map(|x| x.body_type()) != Some(RigidBodyType::KinematicPositionBased) {
        return MQ_PHYSICS_ERR_INVALID_ARG;
    }
    let mut up = Vector::new(up_x, up_y);
    if up.length_squared() < 1.0e-8 {
        up = Vector::Y;
    } else {
        up = up.normalize();
    }
    let mut controller = KinematicCharacterController::default();
    controller.up = up;
    controller.max_slope_climb_angle = max_slope_deg.clamp(0.0, 90.0).to_radians();
    controller.min_slope_slide_angle = controller.max_slope_climb_angle;
    if step_height > 0.0 {
        controller.autostep = Some(CharacterAutostep {
            max_height: CharacterLength::Absolute(step_height),
            min_width: CharacterLength::Relative(0.05),
            include_dynamic_bodies: false,
        });
    }
    controller.snap_to_ground = if snap_length > 0.0 {
        Some(CharacterLength::Absolute(snap_length))
    } else {
        None
    };
    let dispatcher = rapier2d::parry::query::DefaultQueryDispatcher;
    let filter = QueryFilter::new().exclude_rigid_body(bh);
    let dt = if world.world.integration_parameters.dt > 0.0 {
        world.world.integration_parameters.dt
    } else {
        1.0 / 60.0
    };
    let mut normal = Vector::ZERO;
    let movement = {
        let Some(collider) = world.world.colliders.get(ch) else {
            return MQ_PHYSICS_ERR_INVALID_HANDLE;
        };
        let Some(body) = world.world.bodies.get(bh) else {
            return MQ_PHYSICS_ERR_INVALID_HANDLE;
        };
        let queries = world.world.broad_phase.as_query_pipeline(
            &dispatcher,
            &world.world.bodies,
            &world.world.colliders,
            filter,
        );
        controller.move_shape(
            dt,
            &queries,
            collider.shape(),
            body.position(),
            Vector::new(dx, dy),
            |ev| {
                if normal == Vector::ZERO {
                    normal = ev.hit.normal2;
                    if normal == Vector::ZERO {
                        normal = ev.hit.normal1;
                    }
                }
            },
        )
    };
    let Some(body) = world.world.bodies.get_mut(bh) else {
        return MQ_PHYSICS_ERR_INVALID_HANDLE;
    };
    if movement.grounded && normal.dot(up) < 0.5 {
        normal = up;
    }
    let old = body.position().translation;
    let next = old + movement.translation;
    body.set_translation(next, true);
    let slot = &mut world.slots[i];
    slot.x = next.x;
    slot.y = next.y;
    slot.prev_x = old.x;
    slot.prev_y = old.y;
    if !out_dx.is_null() { *out_dx = movement.translation.x; }
    if !out_dy.is_null() { *out_dy = movement.translation.y; }
    if !flags.is_null() {
        *flags = (movement.grounded as u32)
            | ((movement.is_sliding_down_slope as u32) << 1);
    }
    if !nx.is_null() { *nx = normal.x; }
    if !ny.is_null() { *ny = normal.y; }
    MQ_PHYSICS_OK
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics_add_joint(
    w: *mut MqPhysicsWorld,
    a: MqPhysicsBody,
    b: MqPhysicsBody,
    d: *const MqPhysicsJointDesc,
    out: *mut MqPhysicsJoint,
) -> i32 {
    if w.is_null() || d.is_null() || out.is_null() {
        return MQ_PHYSICS_ERR_INVALID_ARG;
    }
    let desc = &*d;
    if desc.struct_size != 0
        && (desc.struct_size as usize) < std::mem::size_of::<MqPhysicsJointDesc>()
    {
        return MQ_PHYSICS_ERR_INVALID_ARG;
    }
    let world = &mut *w;
    let Some(ia) = world.lookup(a) else {
        return MQ_PHYSICS_ERR_INVALID_HANDLE;
    };
    let Some(ib) = world.lookup(b) else {
        return MQ_PHYSICS_ERR_INVALID_HANDLE;
    };
    let Some(bh_a) = world.slots[ia].body else {
        return MQ_PHYSICS_ERR_INVALID_HANDLE;
    };
    let Some(bh_b) = world.slots[ib].body else {
        return MQ_PHYSICS_ERR_INVALID_HANDLE;
    };
    let anchor1 = Vector::new(desc.anchor_ax, desc.anchor_ay);
    let anchor2 = Vector::new(desc.anchor_bx, desc.anchor_by);
    let joint: GenericJoint = match desc.joint_type {
        0 => FixedJointBuilder::new()
            .local_anchor1(anchor1)
            .local_anchor2(anchor2)
            .build()
            .into(),
        1 => {
            let mut jb = RevoluteJointBuilder::new()
                .local_anchor1(anchor1)
                .local_anchor2(anchor2);
            if desc.limits_enabled != 0 {
                jb = jb.limits([desc.limit_min, desc.limit_max]);
            }
            if desc.motor_enabled != 0 {
                jb = jb
                    .motor_model(MotorModel::ForceBased)
                    .motor_velocity(desc.motor_target_vel, 0.0)
                    .motor_max_force(desc.motor_max_force);
            }
            jb.build().into()
        }
        2 => {
            let mut axis = Vector::new(desc.axis_x, desc.axis_y);
            if axis.length_squared() <= 1.0e-8 {
                axis = Vector::X;
            }
            let mut jb = PrismaticJointBuilder::new(axis)
                .local_anchor1(anchor1)
                .local_anchor2(anchor2);
            if desc.limits_enabled != 0 {
                jb = jb.limits([desc.limit_min, desc.limit_max]);
            }
            if desc.motor_enabled != 0 {
                jb = jb
                    .motor_model(MotorModel::ForceBased)
                    .motor_velocity(desc.motor_target_vel, 0.0)
                    .motor_max_force(desc.motor_max_force);
            }
            jb.build().into()
        }
        _ => return MQ_PHYSICS_ERR_NOT_SUPPORTED,
    };
    let handle = world.world.impulse_joints.insert(bh_a, bh_b, joint, true);
    let Some(slot_index) = world.joints.iter().enumerate().skip(1).find_map(
        |(i, s)| (!s.live).then_some(i as u32),
    ) else {
        world.world.remove_impulse_joint(handle);
        return MQ_PHYSICS_ERR_CAPACITY;
    };
    let slot = &mut world.joints[slot_index as usize];
    slot.live = true;
    slot.generation = slot.generation.wrapping_add(1).max(1);
    slot.handle = Some(handle);
    let generation = slot.generation;
    world.joint_count += 1;
    *out = MqPhysicsJoint { index: slot_index, generation };
    MQ_PHYSICS_OK
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics_remove_joint(
    w: *mut MqPhysicsWorld,
    j: MqPhysicsJoint,
) -> i32 {
    if w.is_null() {
        return MQ_PHYSICS_ERR_INVALID_ARG;
    }
    if j.index == 0 || j.index as usize >= (*w).joints.len() {
        return MQ_PHYSICS_ERR_INVALID_HANDLE;
    }
    let world = &mut *w;
    let slot = world.joints[j.index as usize];
    if !slot.live || slot.generation != j.generation {
        return MQ_PHYSICS_ERR_INVALID_HANDLE;
    }
    if let Some(h) = slot.handle {
        world.world.remove_impulse_joint(h);
    }
    world.joints[j.index as usize] = JointSlot {
        live: false,
        generation: j.generation.wrapping_add(1).max(1),
        handle: None,
    };
    world.joint_count = world.joint_count.saturating_sub(1);
    MQ_PHYSICS_OK
}

#[no_mangle]
pub unsafe extern "C" fn mq_physics_joint_count(w: *mut MqPhysicsWorld) -> i32 {
    if w.is_null() { -1 } else { (*w).joint_count as i32 }
}

// ---------------------------------------------------------------------------
// vtable
// ---------------------------------------------------------------------------

static VTABLE_NAME: &[u8] = b"maque.physics.rapier2d.v1\0";
static VTABLE: MqPhysicsV1 = MqPhysicsV1 {
    abi_version: 1,
    name: VTABLE_NAME.as_ptr() as *const c_char,
    create: Some(mq_physics_create),
    destroy: Some(mq_physics_destroy),
    add_body: Some(mq_physics_add_body),
    remove_body: Some(mq_physics_remove_body),
    step: Some(mq_physics_step),
    get_transform: Some(mq_physics_get_transform),
    set_transform: Some(mq_physics_set_transform),
    set_velocity: Some(mq_physics_set_velocity),
    checksum: Some(mq_physics_checksum),
};

#[no_mangle]
pub unsafe extern "C" fn mq_physics_query(abi_version: u32) -> *const MqPhysicsV1 {
    if abi_version == 1 { &VTABLE } else { std::ptr::null() }
}
