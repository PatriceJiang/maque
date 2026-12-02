# 3D 物理 demo（`maque.physics3d` / Rapier3D，docs/15 §3.4）

| 场景 | 覆盖 |
|------|------|
| `balls.scn` | 球/盒/圆柱落到静态地面 + 圆柱障碍；冲量、射线、接触自检（`physics3d: PASS`） |
| `shapes.scn` | Sphere / Cuboid / Capsule / Cylinder 四种形状 + 三层方块塔；落定/速度/射线/接触自检（`physics3d_shapes: PASS`） |

脚本自检在 headless 下打印 `physics3d: PASS` / `physics3d_shapes: PASS`；失败打印
`FAIL <原因>`。stub 构建（`MAQUE_PHYSICS3D_BACKEND=none`）打开场景会打印 SKIP，不做断言。

## 运行

```bash
# Rapier3D 构建（桌面 only；需要 cargo）
cmake -S . -B build-3d -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DMAQUE_PHYSICS3D_BACKEND=rapier -DMAQUE_PHYSICS3D_CARGO_HOME="$PWD/.deps/cargo"
cmake --build build-3d --target maque_player
./build-3d/samples/player/maque_player scenes/physics3d/shapes.scn

ctest --test-dir build-3d -R 'physics3d' --output-on-failure
```

单位是 **米/秒/千克**，世界 y 向上；重力走 `scn.Scene.gravity_3d`（默认 `(0,-9.81,0)`），
与 2D 的像素重力 `gravity_y` 互不影响。

## 约定 / 坑

- **地面视觉与物理分开**：3D 建体用节点的**世界矩阵**，所以物理根节点不要加旋转/缩放；
  地面视觉改为子实体 `ground_visual`。
  `render.MeshRenderer.geometry=2`（Plane）是 **XY 平面**（法线 +Z，three.js 语义），
  要水平必须 `rotation.x = -π/2`，并把 `scale` 改成 `(宽, 深, 1)`——直接转物理节点会把
  `Collider3D` 一起转成竖墙（`shapes.scn`/`balls.scn` 已按此组织）。
- 动态体的位姿每帧写回 `scene.Transform3D.local`（父链参与）；Static 不动、Kinematic 由实体驱动。
- 脚本 API：`physics3d_body_count / apply_impulse / apply_force / set_velocity / get_velocity /
  raycast / hit_point / hit_normal / contact_*`；stub 构建返回 -1 / 0。
