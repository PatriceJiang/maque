/* 3D 渲染辅助：透视相机投影/反投影、运行时网格实体、父子骨架与材质。
 *
 * 世界单位：玩法坐标仍为旧 2D 像素（1m = 100px）；3D 坐标 X=wx/100, Z=wy/100, Y 向上。
 * 相机：透视投影（CameraProjection::Perspective），俯角 55°，fov_y=44°，距注视点 18.0m（可视地面面积约 ×2）。
 * 相机局部坐标基（rotation.x = -THETA，右手系看向 -Z）：
 *   right = (1, 0, 0)
 *   up    = (0, cosθ, -sinθ)
 *   fwd   = (0, -sinθ, -cosθ)
 */
export const THETA = 0.9599310885968813; // 55°
export const SIN = Math.sin(THETA);
export const COS = Math.cos(THETA);
export const PX_PER_M = 100;
export const FOV_Y_DEG = 44.0;
export const FOV_Y = FOV_Y_DEG * Math.PI / 180;
export const TAN_HALF_Y = Math.tan(FOV_Y * 0.5);
export const CAM_DIST = 18.0;
export const FOCAL_PX = 360 / TAN_HALF_Y; // 屏幕半高 360px 对应 tan(fov_y/2)

// 兼容导出：在注视点处的等效缩放比与可见半宽/半高（世界 px），用于镜头边界与货场裁剪。
export const ZOOM = FOCAL_PX / (CAM_DIST * PX_PER_M);
export const VIEW_HALF_W = 640 / ZOOM;
export const VIEW_HALF_H = 360 / (SIN * ZOOM);

export function cameraPose(view) {
  return {
    x: view.x / PX_PER_M,
    y: SIN * CAM_DIST,
    z: view.y / PX_PER_M + COS * CAM_DIST,
  };
}

/** 玩法坐标 (wx, wy, hM) -> 1280×720 屏幕坐标 (x, y)（精确透视投影）。 */
export function project(view, wx, wy, hM) {
  const dx = (wx - view.x) / PX_PER_M;
  const dz = (wy - view.y) / PX_PER_M;
  const y = hM || 0;
  const camY = SIN * CAM_DIST;
  const camZ = COS * CAM_DIST;
  const relY = y - camY;
  const relZ = dz - camZ;
  const up = relY * COS - relZ * SIN;
  const depth = -relY * SIN - relZ * COS;
  const d = depth > 0.25 ? depth : 0.25;
  const inv = FOCAL_PX / d;
  return {
    x: 640 + dx * inv,
    y: 360 - up * inv,
    scale: inv / PX_PER_M,
  };
}

/** 1280×720 屏幕坐标 (sx, sy) -> 地面 (y=0) 玩法坐标 (x, y)（精确透视射线求交）。 */
export function unproject(view, sx, sy) {
  const ndcX = (sx - 640) / 360;
  const ndcY = (360 - sy) / 360;
  const rx = ndcX * TAN_HALF_Y;
  const ry = ndcY * TAN_HALF_Y;
  // 世界空间射线方向：right*rx + up*ry + fwd*1
  const dirX = rx;
  const dirY = ry * COS - SIN;
  const dirZ = -ry * SIN - COS;
  const camY = SIN * CAM_DIST;
  const camZ = COS * CAM_DIST;
  const t = dirY < -1e-4 ? (-camY / dirY) : CAM_DIST;
  return {
    x: view.x + dirX * t * PX_PER_M,
    y: view.y + (camZ + dirZ * t) * PX_PER_M,
  };
}

/** 创建纯 Transform3D 枢纽节点（用于角色根或四肢关节）。 */
export function createPivotEntity() {
  const id = entity_spawn();
  node_add_component(id, 'scene.Transform3D');
  return id;
}

/* 6 种角色四肢枢纽的局部坐标（与 tools/gen_3d_assets.py RiggedChar 保持一致）。 */
export const CHAR_RIG_PIVOTS = Object.freeze({
  survivor: { legL: [-0.14, 0.72, 0], legR: [0.14, 0.72, 0], armL: [-0.40, 1.24, 0], armR: [0.40, 1.24, 0] },
  walker:   { legL: [-0.14, 0.72, 0], legR: [0.14, 0.72, 0], armL: [-0.40, 1.24, 0], armR: [0.40, 1.24, 0] },
  hunter:   { legL: [-0.14, 0.72, 0], legR: [0.14, 0.72, 0], armL: [-0.40, 1.24, 0], armR: [0.40, 1.24, 0] },
  priest:   { legL: [-0.14, 0.72, 0], legR: [0.14, 0.72, 0], armL: [-0.40, 1.24, 0], armR: [0.40, 1.24, 0] },
  brute:    { legL: [-0.20, 0.84, 0], legR: [0.20, 0.84, 0], armL: [-0.58, 1.54, 0], armR: [0.58, 1.54, 0] },
  king:     { legL: [-0.36, 1.24, 0], legR: [0.36, 1.24, 0], armL: [-0.88, 2.40, 0], armR: [0.88, 2.40, 0] },
});

/** 创建 5 件分体角色骨架（root + body/legL/legR/armL/armR），支持绕局部 X 轴迈腿/摆臂。 */
export function createCharRig(sprite, opts = {}) {
  const p = CHAR_RIG_PIVOTS[sprite] || CHAR_RIG_PIVOTS.walker;
  const root = createPivotEntity();
  // 四肢可选关闭阴影投射（opts.limbCast === 0），由主体投射主阴影，大幅减少高尸潮阴影顶点与实例数
  const limbOpts = opts.limbCast === undefined ? opts : { ...opts, cast: opts.limbCast };
  const body = createMeshEntity('assets/models/char_' + sprite + '_body.mesh.json', opts);
  const legL = createMeshEntity('assets/models/char_' + sprite + '_leg_l.mesh.json', limbOpts);
  const legR = createMeshEntity('assets/models/char_' + sprite + '_leg_r.mesh.json', limbOpts);
  const armL = createMeshEntity('assets/models/char_' + sprite + '_arm_l.mesh.json', limbOpts);
  const armR = createMeshEntity('assets/models/char_' + sprite + '_arm_r.mesh.json', limbOpts);
  node_set_parent(body, root);
  node_set_parent(legL, root); node_set_local_position(legL, p.legL[0], p.legL[1], p.legL[2]);
  node_set_parent(legR, root); node_set_local_position(legR, p.legR[0], p.legR[1], p.legR[2]);
  node_set_parent(armL, root); node_set_local_position(armL, p.armL[0], p.armL[1], p.armL[2]);
  node_set_parent(armR, root); node_set_local_position(armR, p.armR[0], p.armR[1], p.armR[2]);
  return {
    root, body, legL, legR, armL, armR, parts: [body, legL, legR, armL, armR],
    lastLeg: 99, lastArmL: 99, lastArmR: 99,
  };
}

export function setCharRigActive(rig, on) {
  if (!rig) return;
  const v = on ? 1 : 0;
  node_set_active(rig.root, v);
  for (let i = 0; i < rig.parts.length; i++) node_set_active(rig.parts[i], v);
}

export function setCharRigMaterial(rig, opts) {
  if (!rig) return;
  for (let i = 0; i < rig.parts.length; i++) setMaterial(rig.parts[i], opts);
}

/** 轻量受击/狂暴着色：只更新 base_color.rgb 与 emissive.xyz，不重复写 metallic/roughness/alpha。 */
export function setCharRigTint(rig, base, emissive) {
  if (!rig) return;
  const c = base || [1, 1, 1];
  const em = emissive || [0, 0, 0];
  for (let i = 0; i < rig.parts.length; i++) {
    const id = rig.parts[i];
    node_set_number(id, 'asset.PbrMaterial', 'base_color.r', c[0]);
    node_set_number(id, 'asset.PbrMaterial', 'base_color.g', c[1]);
    node_set_number(id, 'asset.PbrMaterial', 'base_color.b', c[2]);
    node_set_number(id, 'asset.PbrMaterial', 'emissive.x', em[0]);
    node_set_number(id, 'asset.PbrMaterial', 'emissive.y', em[1]);
    node_set_number(id, 'asset.PbrMaterial', 'emissive.z', em[2]);
  }
}

export function setCharRigLimbs(rig, legPitch, armLPitch, armRPitch) {
  if (!rig) return;
  if (Math.abs(legPitch - rig.lastLeg) > 0.025) {
    rig.lastLeg = legPitch;
    node_set_local_rotation(rig.legL, legPitch, 0, 0);
    node_set_local_rotation(rig.legR, -legPitch, 0, 0);
  }
  if (Math.abs(armLPitch - rig.lastArmL) > 0.025) {
    rig.lastArmL = armLPitch;
    node_set_local_rotation(rig.armL, armLPitch, 0, 0);
  }
  if (Math.abs(armRPitch - rig.lastArmR) > 0.025) {
    rig.lastArmR = armRPitch;
    node_set_local_rotation(rig.armR, armRPitch, 0, 0);
  }
}

export function destroyCharRig(rig) {
  if (!rig) return;
  for (let i = 0; i < rig.parts.length; i++) {
    if (rig.parts[i] >= 0) entity_destroy(rig.parts[i]);
  }
  if (rig.root >= 0) entity_destroy(rig.root);
}

/** 运行时创建 3D 网格实体（Transform3D + MeshRenderer + PbrMaterial）。 */
export function createMeshEntity(meshPath, opts = {}) {
  const id = entity_spawn();
  node_add_component(id, 'scene.Transform3D');
  node_add_component(id, 'render.MeshRenderer');
  node_set_string(id, 'render.MeshRenderer', 'mesh_path', meshPath);
  node_set_number(id, 'render.MeshRenderer', 'cast_shadow', opts.cast === undefined ? 1 : opts.cast);
  node_set_bool(id, 'render.MeshRenderer', 'receive_shadow', opts.receive === undefined ? true : opts.receive);
  node_add_component(id, 'asset.PbrMaterial');
  setMaterial(id, opts);
  return id;
}

export function setMaterial(id, opts = {}) {
  const c = opts.base || [1, 1, 1];
  node_set_number(id, 'asset.PbrMaterial', 'base_color.r', c[0]);
  node_set_number(id, 'asset.PbrMaterial', 'base_color.g', c[1]);
  node_set_number(id, 'asset.PbrMaterial', 'base_color.b', c[2]);
  node_set_number(id, 'asset.PbrMaterial', 'base_color.a', 1);
  node_set_number(id, 'asset.PbrMaterial', 'metallic', opts.metallic === undefined ? 0.06 : opts.metallic);
  node_set_number(id, 'asset.PbrMaterial', 'roughness', opts.roughness === undefined ? 0.75 : opts.roughness);
  const em = opts.emissive || [0, 0, 0];
  node_set_number(id, 'asset.PbrMaterial', 'emissive.x', em[0]);
  node_set_number(id, 'asset.PbrMaterial', 'emissive.y', em[1]);
  node_set_number(id, 'asset.PbrMaterial', 'emissive.z', em[2]);
  if (opts.texture) node_set_string(id, 'asset.PbrMaterial', 'base_color_texture', opts.texture);
  if (opts.side !== undefined) node_set_number(id, 'asset.PbrMaterial', 'side', opts.side);
}

export function setPose(id, x, y, z, yaw, scale) {
  if (id < 0) return;
  node_set_local_position(id, x, y, z);
  if (yaw !== undefined) node_set_local_rotation(id, 0, yaw, 0);
  if (scale !== undefined) node_set_local_scale(id, scale, scale, scale);
}

export function hide(id) {
  if (id >= 0) node_set_active(id, 0);
}
export function show(id) {
  if (id >= 0) node_set_active(id, 1);
}
