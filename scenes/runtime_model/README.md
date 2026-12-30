# runtime_model — MQM v1 运行时模型示例

![preview](preview.png)

运行时加载两个 Sculta 风格的 `.mqm` 文本模型并实例化；所有几何都由运行时代码按 DSL 构建
（无 `.glb`/`.mesh.json` 资产）：

| 文件 | 内容 |
|------|------|
| `models/turret.mqm` | 炮塔：`box/cyl/sphere` 图元、`radial` 螺栓、`inst` 铆钉、`array` 导轨、材质调色板、`yaw`/`yaw/barrel` 枢轴分组；`param barrel_len/accent/segments` |
| `models/crate.mqm` | 板条箱：`param` 尺寸/颜色、材质 `base_color_texture="textures/crate_panel.png"`、`lid` 铰链枢轴、`inst` 锁扣 |
| `model_probe.js` | `model.load/compile/instantiate/release`、节点/材质查询、枢轴动画、拾取归属、参数覆盖、错误路径、场景重载探针 |
| `runtime_model.scn` | 相机 / 太阳光（CSM 阴影）/ 地面 / PBR 环境；脚本 `model_probe.js` |

## 运行

```bash
./build/samples/player/maque_player scenes/runtime_model/runtime_model.scn
ctest --test-dir build -R '^(model_dsl|runtime_model_e2e)$' --output-on-failure
```

`runtime_model_e2e` 还覆盖：

- `PROBE_RELOAD=1`：第 4 帧 `director_load_scene` 重载场景 → 模型句柄 1/2 失效、新句柄 4/5，
  旧上传网格释放（15 uploaded / 2 models / 1 texture），重载参数 `accent=#22ccff`、`body_w=1.3` 生效；
- 确定性：同一帧两次截图逐字节一致；
- 像素结构：炮塔橙色炮口/镜片/面板、贴图板条箱、亮地面与暗天空。

## 模型要点

```text
version 1
mat("armor", color="#5b6673", metallic=0.85, roughness=0.38)
housing = cyl(0.44, 0.26, y0=0.60) | mat("armor") | group("yaw", pivot="base")
barrel  = cyl(0.105, 1.4, segs=24) | rot(90, 0, 0) | move(0, 1.06, 0.98)
          | mat("gunmetal") | group("yaw/barrel", pivot=(0, 1.06, 0.28))
```

- 同 `(group, material)` 的几何合并成一个网格桶/叶节点；节点名 = 材质名，分组名 = 路径段。
- `group(..., pivot=...)` 让脚本可以绕炮塔底座/炮管铰链旋转；DSL 烘焙的几何相对 pivot 存放。
- 材质是命名调色板（sRGB 转线性）；脚本可用 `node_set_number(..., "asset.PbrMaterial", ...)` 逐实例改材质。
- 设计/语法/API 全表见 [`docs/40-运行时模型DSL.md`](../../docs/40-运行时模型DSL.md)。
