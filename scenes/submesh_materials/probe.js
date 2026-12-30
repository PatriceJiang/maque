/* 多材质 submesh + 批量网格上传 e2e 探针（host.mesh_upload_batch）。
 *
 * 顶点布局 48B = 12 × f32：pos.xyz | normal.xyz | tangent.xyzw | uv.xy；索引 uint32 三角列表。
 * 一次 mesh_upload_batch(vertices, indices, spec) 上传 3 个 mesh + 5 个材质（共 6 个 submesh）：
 *   mesh A "panels"   ：上排横向 3 个四边形面片 = 同一网格 3 个 submesh → 红 / 绿 / 蓝（basic，unlit）；
 *   mesh B "badges"   ：下排左/中 2 个四边形面片 → 黄 / 紫（同批第二个 mesh，2 个 submesh）；
 *   mesh C "fallback" ：下排右 1 个四边形面片 → submesh material=-1，回退节点 asset.PbrMaterial（青，basic）。
 * 返回 4*mesh_count 字节小端 int32 句柄数组；失败返回单个 4 字节 int32 -1。
 *
 * 相机固定：位于 (0, 0, 8)，无旋转，fov_y=42°，960x540，看向 -Z；所有面片在 z=0 平面：
 *   每世界单位 = 540 / (2 * 8 * tan(21°)) ≈ 87.92 px（x/y 同比例，960/540=16/9）。
 *   上排面片中心 world (-3.3,1.35)/(0,1.35)/(3.3,1.35) → 像素 (190,151)/(480,151)/(770,151)；
 *   下排面片中心 world (-3.55,-1.2)/(-1.15,-1.2)/(3.3,-1.2) → 像素 (168,376)/(379,376)/(770,376)。
 *   颜色用纯三原色/间色，sRGB 编码后仍为 255/0 → 像素断言稳定（不依赖灯光/tonemap/白平衡）。
 *
 * 探针步骤（tests/submesh_materials_e2e.sh 解析 stdout）：
 *  ① on_start 先跑 3 个非法批次：submesh 未覆盖全部索引 / material 下标越界 / 顶点切片越界；
 *     每个都必须返回单 4B -1（日志 3 条 "runtime: mesh_upload_batch 校验失败："），
 *     随后合法批次的句柄从 1 开始（证明失败不占句柄、不推进计数器）；
 *  ② 合法批次：日志 "runtime: mesh_upload_batch handles=[1,2,3] meshes=3 materials=5 submeshes=6
 *     verts=24 tris=12 bytes=1296"；JS 侧用 DataView 解码 handles 并核对批次明细；
 *  ③ node_set_string(..., "render.MeshRenderer", "mesh_path", "runtime://<handle>") 绑定三个节点；
 *  ④ update 第 3 帧起拾取（等相机缓存）：scene_raycast / scene_pick 三块区域分别命中三个实体，
 *     两排之间的空隙 miss=-1；
 *  ⑤ PROBE_RELOAD=1：第一 VM 在第 4 帧 director_load_scene 重载 →
 *     旧句柄 1,2,3 失效（场景里 stale_handle_probe 预置的 "runtime://1" 应告警 missing）、
 *     新 VM 重新跑非法探针后合法批次句柄递增为 [4,5,6]、画面/拾取仍正确。
 * 几何固定不旋转 → 同一帧重复渲染逐字节一致（e2e 用 cmp 验证）。
 */
const STRIDE = 12;
const reload_enabled = env("PROBE_RELOAD") === "1";
let handles = [];
let panels_entity = -1;
let badges_entity = -1;
let fallback_entity = -1;
let picks_done = false;
let reload_done = false;
let updates_seen = 0;

function vbytes(g) { return new Uint8Array(new Float32Array(g.verts).buffer); }
function ibytes(g) { return new Uint8Array(new Uint32Array(g.idx).buffer); }

/* 平面四边形（z=0，法线 +Z，CCW 正面）：4 顶点 / 6 索引，写到 g 的末尾。
 * 顶点：pos3 | normal3 | tangent4 | uv2。basic 材质不读法线/切线，但布局必须合法（有限值）。
 * vbase = 本网格的 vertex_first：索引必须是**相对本网格顶点切片的局部下标**（0..vertex_count-1），
 * 不能是拼接缓冲的绝对下标（docs/41 §3.1：每个 mesh 切片独立做原 mesh_upload 校验）。 */
function makeQuad(g, vbase, cx, cy, w, h) {
    const x0 = cx - w * 0.5, x1 = cx + w * 0.5;
    const y0 = cy - h * 0.5, y1 = cy + h * 0.5;
    const base = g.verts.length / STRIDE - vbase;   /* 本网格内的局部顶点下标 */
    const pts = [[x0, y0], [x1, y0], [x1, y1], [x0, y1]];
    const uvs = [[0.0, 0.0], [1.0, 0.0], [1.0, 1.0], [0.0, 1.0]];
    for (let i = 0; i < 4; ++i) {
        g.verts.push(pts[i][0], pts[i][1], 0.0,      /* pos.xyz */
                     0.0, 0.0, 1.0,                 /* normal.xyz (+Z 朝向相机) */
                     1.0, 0.0, 0.0, 1.0,            /* tangent.xyzw */
                     uvs[i][0], uvs[i][1]);         /* uv.xy */
    }
    g.idx.push(base, base + 1, base + 2, base, base + 2, base + 3);
}

/* 三个非法批次（每个只违反一条规则，其余字段与合法批次同构）：
 *  1) submesh 只覆盖 [0,6)，mesh index_count=12 → 未连续覆盖整个索引切片；
 *  2) 第二个 submesh 的 material=7，但本批只有 1 个材质 → 材质下标越界；
 *  3) mesh vertex_count=5，但 vertices 里只有 4 个顶点 → 几何切片越界。 */
function buildInvalidBatches() {
    const mat = { name: "bad_mat", base_color: [1.0, 1.0, 1.0, 1.0], shading_model: "basic", double_sided: true };

    const g1 = { verts: [], idx: [] };
    makeQuad(g1, 0, -1.0, 0.0, 1.0, 1.0);
    makeQuad(g1, 0, 1.0, 0.0, 1.0, 1.0);
    const spec1 = {
        materials: [mat],
        meshes: [{ name: "bad_coverage", vertex_first: 0, vertex_count: 8, index_first: 0, index_count: 12,
                   submeshes: [{ first_index: 0, index_count: 6, material: 0 }] }],
    };

    const g2 = { verts: [], idx: [] };
    makeQuad(g2, 0, -1.0, 0.0, 1.0, 1.0);
    makeQuad(g2, 0, 1.0, 0.0, 1.0, 1.0);
    const spec2 = {
        materials: [mat],
        meshes: [{ name: "bad_material", vertex_first: 0, vertex_count: 8, index_first: 0, index_count: 12,
                   submeshes: [{ first_index: 0, index_count: 6, material: 0 },
                               { first_index: 6, index_count: 6, material: 7 }] }],
    };

    const g3 = { verts: [], idx: [] };
    makeQuad(g3, 0, 0.0, 0.0, 1.0, 1.0);
    const spec3 = {
        materials: [mat],
        meshes: [{ name: "bad_geometry", vertex_first: 0, vertex_count: 5, index_first: 0, index_count: 6,
                   submeshes: [{ first_index: 0, index_count: 6, material: 0 }] }],
    };
    return [{ g: g1, spec: spec1 }, { g: g2, spec: spec2 }, { g: g3, spec: spec3 }];
}

/* 合法批次：3 个 mesh、5 个 basic 材质、6 个 submesh。
 * 布局（世界坐标，z=0）：
 *   panels ：上排 红[-4.5,-2.1]x[0.55,2.15] / 绿[-1.2,1.2]x[0.55,2.15] / 蓝[2.1,4.5]x[0.55,2.15]
 *   badges ：下排 黄[-4.5,-2.6]x[-1.8,-0.6] / 紫[-2.1,-0.2]x[-1.8,-0.6]
 *   fallback：下排 青[2.1,4.5]x[-1.8,-0.6]（material=-1 → 节点 asset.PbrMaterial 青色 basic） */
function buildValidBatch() {
    const g = { verts: [], idx: [] };
    const basic = true;
    const materials = [
        { name: "red_basic",     base_color: [1.0, 0.0, 0.0, 1.0], metallic: 0.0, roughness: 0.5,
          shading_model: "basic", alpha_mode: "opaque", double_sided: basic },
        { name: "green_basic",   base_color: [0.0, 1.0, 0.0, 1.0], metallic: 0.0, roughness: 0.5,
          shading_model: "basic", alpha_mode: "opaque", double_sided: basic },
        { name: "blue_basic",    base_color: [0.0, 0.0, 1.0, 1.0], metallic: 0.0, roughness: 0.5,
          shading_model: "basic", alpha_mode: "opaque", double_sided: basic },
        { name: "yellow_basic",  base_color: [1.0, 1.0, 0.0, 1.0], metallic: 0.0, roughness: 0.5,
          shading_model: "basic", alpha_mode: "opaque", double_sided: basic },
        { name: "magenta_basic", base_color: [1.0, 0.0, 1.0, 1.0], metallic: 0.0, roughness: 0.5,
          shading_model: "basic", alpha_mode: "opaque", double_sided: basic },
    ];
    const meshes = [];

    /* mesh 0 "panels"：同一网格内 3 个四边形面片，3 个 submesh 分别红/绿/蓝。 */
    let vf = g.verts.length / STRIDE;
    let idxf = g.idx.length;
    makeQuad(g, vf, -3.3, 1.35, 2.4, 1.6);
    makeQuad(g, vf, 0.0, 1.35, 2.4, 1.6);
    makeQuad(g, vf, 3.3, 1.35, 2.4, 1.6);
    meshes.push({
        name: "panels", vertex_first: vf, vertex_count: g.verts.length / STRIDE - vf,
        index_first: idxf, index_count: g.idx.length - idxf,
        submeshes: [
            { first_index: 0, index_count: 6, material: 0 },
            { first_index: 6, index_count: 6, material: 1 },
            { first_index: 12, index_count: 6, material: 2 },
        ],
    });

    /* mesh 1 "badges"：同批第二个 mesh，2 个四边形面片分别黄/紫。 */
    vf = g.verts.length / STRIDE;
    idxf = g.idx.length;
    makeQuad(g, vf, -3.55, -1.2, 1.9, 1.2);
    makeQuad(g, vf, -1.15, -1.2, 1.9, 1.2);
    meshes.push({
        name: "badges", vertex_first: vf, vertex_count: g.verts.length / STRIDE - vf,
        index_first: idxf, index_count: g.idx.length - idxf,
        submeshes: [
            { first_index: 0, index_count: 6, material: 3 },
            { first_index: 6, index_count: 6, material: 4 },
        ],
    });

    /* mesh 2 "fallback"：单 submesh material=-1 → 回退节点 asset.PbrMaterial（青色）。 */
    vf = g.verts.length / STRIDE;
    idxf = g.idx.length;
    makeQuad(g, vf, 3.3, -1.2, 2.4, 1.2);
    meshes.push({
        name: "fallback", vertex_first: vf, vertex_count: g.verts.length / STRIDE - vf,
        index_first: idxf, index_count: g.idx.length - idxf,
        submeshes: [{ first_index: 0, index_count: 6, material: -1 }],
    });

    return { g: g, spec: { materials: materials, meshes: meshes } };
}

/* 返回字节必须是 4*mesh_count；解码失败返回 null（区分"返回单 -1"与"返回长度不对"）。 */
function decodeBatch(raw, count) {
    if (!(raw instanceof Uint8Array) || raw.byteLength !== count * 4) return null;
    const dv = new DataView(raw.buffer, raw.byteOffset, raw.byteLength);
    const out = [];
    for (let i = 0; i < count; ++i) out.push(dv.getInt32(i * 4, true));
    return out;
}

/* 失败批次必须恰好是单个 4 字节 int32 -1；其他形态返回 null 以便日志断言失败。 */
function decodeSingleMinusOne(raw) {
    if (!(raw instanceof Uint8Array) || raw.byteLength !== 4) return null;
    const v = new DataView(raw.buffer, raw.byteOffset, 4).getInt32(0, true);
    return v === -1 ? -1 : null;
}

function batchDigest(g, spec) {
    let submeshes = 0;
    for (let i = 0; i < spec.meshes.length; ++i) {
        const m = spec.meshes[i];
        if (m.submeshes) submeshes += m.submeshes.length;
        else if (typeof m.material === "number" && m.material >= 0) submeshes += 1;
    }
    return {
        meshes: spec.meshes.length,
        materials: spec.materials.length,
        submeshes: submeshes,
        verts: g.verts.length / STRIDE,
        tris: g.idx.length / 3,
        bytes: g.verts.length * 4 + g.idx.length * 4,
    };
}

function probeInvalidBatches() {
    const cases = buildInvalidBatches();
    const values = [];
    const sizes = [];
    for (let i = 0; i < cases.length; ++i) {
        const raw = mesh_upload_batch(vbytes(cases[i].g), ibytes(cases[i].g), JSON.stringify(cases[i].spec));
        const v = decodeSingleMinusOne(raw);
        values.push(v === -1 ? -1 : 999);
        sizes.push(raw instanceof Uint8Array ? raw.byteLength : -1);
    }
    log("[probe] invalid=" + values.join(",") + " bytes=" + sizes.join(",") +
        " (expect -1,-1,-1 bytes=4,4,4)");
}

function on_start() {
    /* ① 非法批次先行：失败不得占句柄/推进计数器（否则后面合法批次不是从 1 开始）。 */
    probeInvalidBatches();

    /* ② 合法批次：一次上传 3 个 mesh + 5 个材质。 */
    const data = buildValidBatch();
    const raw = mesh_upload_batch(vbytes(data.g), ibytes(data.g), JSON.stringify(data.spec));
    handles = decodeBatch(raw, data.spec.meshes.length);
    const d = batchDigest(data.g, data.spec);
    if (!handles) {
        log("[probe] handles=[] ok=0 raw_bytes=" + (raw instanceof Uint8Array ? raw.byteLength : -1));
        return;
    }
    const increasing = handles.length === 3 && handles[0] >= 1 &&
                       handles[1] > handles[0] && handles[2] > handles[1];
    log("[probe] handles=[" + handles.join(",") + "] ok=" + (increasing ? 1 : 0));
    log("[probe] batch meshes=" + d.meshes + " materials=" + d.materials + " submeshes=" + d.submeshes +
        " verts=" + d.verts + " tris=" + d.tris + " bytes=" + d.bytes);
    if (!increasing) return;

    /* ③ 句柄 → runtime:// 路径 → 三个节点（PbrMaterial 已在 .scn 中固定）。 */
    panels_entity = entity_find("mesh_panels");
    badges_entity = entity_find("mesh_badges");
    fallback_entity = entity_find("mesh_fallback");
    const s1 = node_set_string(panels_entity, "render.MeshRenderer", "mesh_path", "runtime://" + handles[0]);
    const s2 = node_set_string(badges_entity, "render.MeshRenderer", "mesh_path", "runtime://" + handles[1]);
    const s3 = node_set_string(fallback_entity, "render.MeshRenderer", "mesh_path", "runtime://" + handles[2]);
    log("[probe] assign panels=" + panels_entity + " set=" + s1 +
        " badges=" + badges_entity + " set=" + s2 +
        " fallback=" + fallback_entity + " set=" + s3);
}

function update(dt) {
    const f = director_frame();
    ++updates_seen;

    /* ④ 拾取：等至少一帧 extract_3d 刷新相机缓存后（第 3 次 update）再查。
     * scene_raycast 用世界坐标；scene_pick 用设计坐标（y 向上：y = 540 - 截图像素 y）。 */
    if (!picks_done && updates_seen >= 3 && handles.length === 3 && panels_entity >= 0) {
        picks_done = true;
        const ray_p = scene_raycast(0.0, 1.35, 6.0, 0.0, 0.0, -1.0, 0.0);
        const ray_b = scene_raycast(-3.55, -1.2, 6.0, 0.0, 0.0, -1.0, 0.0);
        const ray_f = scene_raycast(3.3, -1.2, 6.0, 0.0, 0.0, -1.0, 0.0);
        const screen_p = scene_pick(480.0, 388.7);   /* 绿面片中心：世界 (0,1.35) → 图像 (480,151) */
        const screen_b = scene_pick(167.9, 164.5);   /* 黄面片中心：世界 (-3.55,-1.2) → 图像 (168,376) */
        const screen_f = scene_pick(770.1, 164.5);   /* 青回退面片：世界 (3.3,-1.2) → 图像 (770,376) */
        const miss = scene_raycast(0.0, -0.1, 6.0, 0.0, 0.0, -1.0, 0.0);  /* 两排之间的空隙 */
        const ok = (ray_p === panels_entity && ray_b === badges_entity && ray_f === fallback_entity &&
                    screen_p === panels_entity && screen_b === badges_entity &&
                    screen_f === fallback_entity && miss === -1) ? 1 : 0;
        log("[probe] pick panels=" + panels_entity + " ray=" + ray_p +
            " badge=" + badges_entity + " bray=" + ray_b +
            " fallback=" + fallback_entity + " fray=" + ray_f +
            " screen=" + screen_p + " spick=" + screen_b + " fpick=" + screen_f +
            " miss=" + miss + " ok=" + ok);
    }

    /* ⑤ 重载探针：仅首次 VM（handles[0]==1）在第 4 帧切回当前场景（完整 load_scene_into → 清资源）。
     * 重载后旧句柄 1,2,3 失效（stale_handle_probe 的 "runtime://1" 告警），新 VM 重新上传得 4,5,6。 */
    if (reload_enabled && !reload_done && handles.length === 3 && handles[0] === 1 && f >= 3) {
        reload_done = true;
        const path = scene_path();
        log("[probe] reload old=" + handles.join(",") + " path=" + path);
        director_load_scene(path);
    }
}
