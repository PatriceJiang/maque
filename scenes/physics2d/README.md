# 2D 物理 demo（`maque.physics`，docs/15 §3）

两个场景都带 JS 自检：headless 运行时打印 `physics2d: PASS` / `physics2d_rapier: PASS`，
失败打印 `FAIL <原因>`；CI 的 e2e 脚本就靠这两个字符串判定。交互（点击）不影响自检。

| 场景 | 覆盖 | 后端 |
|------|------|------|
| `stack.scn` | 四层方块堆、3 个弹跳球、脚本驱动的 Kinematic 平台、接触查询、2D 射线 | **native（默认）与 Rapier 2D** |
| `rapier_features.scn` | Revolute 关节摆、电机轮、`CharacterBody` 走平台、`Area` + sensor 触发区、物理旋转写回 | 仅 **Rapier 2D**（native 打开会打印 SKIP） |

## 运行

```bash
# 默认 native 后端（零 Rust 依赖）
./build/samples/player/maque_player scenes/physics2d/stack.scn

# Rapier 2D 构建（关节/电机/角色/Area 只在这个后端生效）
cmake -S . -B build-rapier -G Ninja -DMAQUE_BUILD_TESTS=ON -DMAQUE_PHYSICS_BACKEND=rapier
cmake --build build-rapier --target maque_player
./build-rapier/samples/player/maque_player scenes/physics2d/rapier_features.scn
```

无窗口自检 + 确定性（同一份脚本跑两次）：

```bash
MAQUE_HEADLESS=1 MAQUE_WINDOW=0x0 ./build/samples/player/maque_player --frames 240 scenes/physics2d/stack.scn
ctest --test-dir build -R 'physics2d_e2e' --output-on-failure
ctest --test-dir build-rapier -R 'physics2d_rapier_e2e' --output-on-failure
```

## 约定 / 坑

- **世界 y 向上**：`scn.Transform2D.y` 越大越靠屏幕上方；`gravity_y` 默认 `-900`（负 = 向下）。
  地面放在 y 小的一侧（例如 `ground` 中心 y=16、半高 16 → 上表面 y=32）。
- 组件体（`physics.RigidBody` + `physics.Collider`）由 runtime 每帧自动 step；脚本里**不要**再调
  `physics_step()`（同一帧有互斥标志，但没必要）。
- `spawn_ball` 生成的脚本球不在组件表里；如果场景只有脚本球（没有任何组件体），需要脚本自己
  `physics_step()`。本 demo 有组件体，点击生成的球会随组件步进一起推进。
- **`physics.Joint.body_b` 是实体 id**（不是名字）：`.scn` 里写数字，按实体加载顺序分配。
  `rapier_features.scn` 固定 `bob=1`、`wheel=5`，脚本 `on_start` 会自检这两个 id 并明确报错。
- native 后端没有 `physics_set_sensor` / 关节 / 角色控制器（返回 -1）；`rapier_features.js` 用它
  探测能力并打印 SKIP，所以 native 构建打开该场景不会报 FAIL。
