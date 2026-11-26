# maque_physics3d_rapier

`maque.physics3d.v1` 的 Rapier 3D 后端（Rust staticlib，`#[repr(C)]` + `catch_unwind`）。
单一真相 = `modules/core/data/schema/world/physics3d.yaml`（生成 `abi/physics3d.h`）。

- 版本：`rapier3d = 0.36.1`（`enhanced-determinism`，f32，no default features）。
- 构建：由 CMake 在 `MAQUE_PHYSICS3D_BACKEND=rapier` 时调
  `cargo build --release --target-dir <build>/rust-target3d`，产物
  `libmaque_physics3d_rapier.a` / `maque_physics3d_rapier.lib` 作为 IMPORTED STATIC 链接。
- 状态：全部状态在 `MqPhysics3dWorld`（无全局/静态可变），世代句柄防悬垂；
  `step()` 后 `refresh_contacts()` 输出按 `(a_index,b_index)` 升序（确定性）。
- 单位：米/秒/千克；y 向上（与 3D 渲染一致）。
- 布局守护：`lib.rs` 末尾的 `const` 断言 + C++ `physics3d_test.cpp` 的 `static_assert`。
- 测试：`ctest -R physics3d`（C++ 单测 + `physics3d_e2e`）。
- 未做：3D 关节、角色控制器、凸包/三角网格、`save_state`/`restore`、跨平台 L1 确定性 gate。