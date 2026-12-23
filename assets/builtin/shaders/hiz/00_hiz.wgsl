// GPU Hi-Z 深度金字塔构建（plans/39）：WebGPU NDC z ∈ [0,1]（near=0, far=1）→ 保守 MAX 降采样。
// 三个入口使用互不冲突的 binding 号（1 / 3 / 4），满足严格 WGSL module-scope 校验。

struct HizParams {
  src_size: vec2u,
  dst_size: vec2u,
};

@group(0) @binding(0) var<uniform> hp: HizParams;
@group(0) @binding(1) var src_depth: texture_depth_2d;
@group(0) @binding(2) var dst_mip: texture_storage_2d<r32float, write>;
@group(0) @binding(3) var src_depth_ms: texture_depth_multisampled_2d;
@group(0) @binding(4) var src_mip: texture_2d<f32>;

@compute @workgroup_size(8, 8, 1)
fn cs_hiz_from_depth(@builtin(global_invocation_id) gid: vec3u) {
  if (gid.x >= hp.dst_size.x || gid.y >= hp.dst_size.y) { return; }
  let sx0 = min((gid.x * hp.src_size.x) / max(hp.dst_size.x, 1u), hp.src_size.x - 1u);
  let sy0 = min((gid.y * hp.src_size.y) / max(hp.dst_size.y, 1u), hp.src_size.y - 1u);
  let sx1 = min(((gid.x + 1u) * hp.src_size.x - 1u) / max(hp.dst_size.x, 1u), hp.src_size.x - 1u);
  let sy1 = min(((gid.y + 1u) * hp.src_size.y - 1u) / max(hp.dst_size.y, 1u), hp.src_size.y - 1u);
  var d = 0.0;
  d = max(d, textureLoad(src_depth, vec2i(i32(sx0), i32(sy0)), 0));
  d = max(d, textureLoad(src_depth, vec2i(i32(sx1), i32(sy0)), 0));
  d = max(d, textureLoad(src_depth, vec2i(i32(sx0), i32(sy1)), 0));
  d = max(d, textureLoad(src_depth, vec2i(i32(sx1), i32(sy1)), 0));
  textureStore(dst_mip, vec2i(i32(gid.x), i32(gid.y)), vec4f(d, 0.0, 0.0, 1.0));
}

@compute @workgroup_size(8, 8, 1)
fn cs_hiz_from_depth_msaa(@builtin(global_invocation_id) gid: vec3u) {
  if (gid.x >= hp.dst_size.x || gid.y >= hp.dst_size.y) { return; }
  let sx0 = min((gid.x * hp.src_size.x) / max(hp.dst_size.x, 1u), hp.src_size.x - 1u);
  let sy0 = min((gid.y * hp.src_size.y) / max(hp.dst_size.y, 1u), hp.src_size.y - 1u);
  let sx1 = min(((gid.x + 1u) * hp.src_size.x - 1u) / max(hp.dst_size.x, 1u), hp.src_size.x - 1u);
  let sy1 = min(((gid.y + 1u) * hp.src_size.y - 1u) / max(hp.dst_size.y, 1u), hp.src_size.y - 1u);
  var d = 0.0;
  for (var s = 0; s < 4; s += 1) {
    d = max(d, textureLoad(src_depth_ms, vec2i(i32(sx0), i32(sy0)), s));
    d = max(d, textureLoad(src_depth_ms, vec2i(i32(sx1), i32(sy0)), s));
    d = max(d, textureLoad(src_depth_ms, vec2i(i32(sx0), i32(sy1)), s));
    d = max(d, textureLoad(src_depth_ms, vec2i(i32(sx1), i32(sy1)), s));
  }
  textureStore(dst_mip, vec2i(i32(gid.x), i32(gid.y)), vec4f(d, 0.0, 0.0, 1.0));
}

@compute @workgroup_size(8, 8, 1)
fn cs_hiz_downsample(@builtin(global_invocation_id) gid: vec3u) {
  if (gid.x >= hp.dst_size.x || gid.y >= hp.dst_size.y) { return; }
  let bx = gid.x * 2u;
  let by = gid.y * 2u;
  let x0 = min(bx, hp.src_size.x - 1u);
  let x1 = min(bx + 1u, hp.src_size.x - 1u);
  let y0 = min(by, hp.src_size.y - 1u);
  let y1 = min(by + 1u, hp.src_size.y - 1u);
  var d = textureLoad(src_mip, vec2i(i32(x0), i32(y0)), 0).r;
  d = max(d, textureLoad(src_mip, vec2i(i32(x1), i32(y0)), 0).r);
  d = max(d, textureLoad(src_mip, vec2i(i32(x0), i32(y1)), 0).r);
  d = max(d, textureLoad(src_mip, vec2i(i32(x1), i32(y1)), 0).r);
  textureStore(dst_mip, vec2i(i32(gid.x), i32(gid.y)), vec4f(d, 0.0, 0.0, 1.0));
}
