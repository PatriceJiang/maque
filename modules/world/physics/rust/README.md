# maque physics · Rapier 2D backend

`modules/world/physics/rust` 是 `maque.physics.v1` 的 Rapier 2D 实现（staticlib），
由 CMake 作为 **可选后端** 构建：

```bash
cmake -S . -B build-rapier -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DMAQUE_BUILD_TESTS=ON \
  -DMAQUE_PHYSICS_BACKEND=rapier
cmake --build build-rapier --target maque_physics_rapier_test
ctest --test-dir build-rapier -R '^physics(_rapier)?$' --output-on-failure
```

要求 Rust ≥ 1.86（`rapier2d 0.36.1` 的 MSRV，Apache-2.0）。CMake 通过
`add_custom_command` 调 `cargo build --release`，产物是
`<build>/rust-target/release/maque_physics_rapier.lib`（Unix 为 `.a`），
再以 IMPORTED STATIC 目标链接进 `maque::physics`。

- 默认 `MAQUE_PHYSICS_BACKEND=native`（自研求解器，WASM/Android/零 Rust 依赖）。
- Rapier 后端当前只支持桌面构建；WASM/Android 请保持 native。
- `Cargo.lock` 入库；`target/` 不入库。
- 扩展接口与能力位见 `docs/15-动画物理粒子.md` §3.3。