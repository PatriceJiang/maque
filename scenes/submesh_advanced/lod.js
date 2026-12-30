/* 高级批量上传端到端探针 C（LOD 低模 + 主/次 LOD 的 batch submesh 材质 + 低模阴影）。
 *
 * 场景 lod.scn：960x540，相机 (0,1.8,9.5)、fov_y=42、看向 -Z；太阳 rotation=(-1.2,-0.2,0)、
 * 阴影 CSM 4 级；地面 cube 顶面 y=-0.95（base 0.52/0.54/0.58，standard 受光）；LOD 节点 lod_node 在原点。
 *
 * 一次 mesh_upload_batch（3 参，无 morph）上传 3 个 LOD 网格 + 4 个 basic 材质，期望句柄 [1,2,3]：
 *   LOD0（句柄 1，"lod0_small"，2 submesh）：小面板 x∈[-0.7,0.7] y∈[0.4,1.4]：
 *        左 submesh 红、右 submesh 绿（各 0.7 宽，y 0.4..1.4）。
 *   LOD1（句柄 2，"lod1_big"，2 submesh）：大面板 x∈[-3,3] y∈[-0.5,1.9]：
 *        左 submesh 蓝、右 submesh 青（各 3.0 宽）。
 *   LOD2（句柄 3，"lod2_plain"，**无 submesh 表**）：超大面板 x∈[-4.5,4.5] y∈[-0.5,1.9]；
 *        无内嵌材质 → 整网格单 draw 用节点 asset.PbrMaterial（basic 品红）。
 *   lod_node 的 render.LodGroup：levels[].mesh_path 静态写 runtime://1 / runtime://2 / runtime://3
 *   （上传顺序确定），shadow_lod_bias=1，crossfade_width=0；脚本按 ADV_LOD_LEVEL 调 lod_set_force：
 *     强制 LOD0 → 主画面小面板（红/绿）；阴影用 LOD1（2 submesh，与主表**数量相同** → 逐子网格范围投射）。
 *     强制 LOD1 → 主画面大面板（蓝/青，batch submesh 材质）；阴影用 LOD2（与主表数量不同/无表 → 整张低模投一次）。
 *     强制 LOD2 → 主画面品红大面板（节点材质）；阴影就是自身（shadow_mesh=-1）。
 *
 * 像素坐标（推导见 tests/submesh_advanced_e2e.sh / README 注释；相机深度 d=9.5-z，比例 703.38/d）：
 *   小面板采样：左 (454,337) 红、右 (506,337) 绿；小面板外 (332,351)/(628,351) 背景。
 *   大面板采样：(332,351)/(454,337) 蓝、(628,351)/(506,337) 青；LOD1 外 (199,351) 背景。
 *   超大面板采样：(199,351)/(332,351)/(628,351) 品红；(100,337) 背景。
 *   地面阴影（LOD1 低模，force LOD0 时应只有它）：内点 (319,459)/(490,459)/(641,459)；
 *       仅 LOD2 覆盖的外点 (230,459)/(730,459) 在 force LOD0 时**不应**变暗；
 *       地面无阴影控制点 (490,500) 在三种 force 下都不应变暗。
 *   因此：
 *     - 蒙皮/低模阴影缺失或误用 LOD0 当阴影源 → force0 的内点不变暗或 diff 面积过小 → FAIL；
 *     - 误用 LOD2 当 force0 的阴影源 → (230,459)/(730,459) 变暗 → FAIL；
 *     - force1 未用 LOD2 低模 → 外点不变暗、force1/force2 mask 不一致 → FAIL；
 *     - 主/次 LOD 的 batch submesh 材质失效 → 颜色采样点错色 → FAIL。
 *
 * 环境变量：ADV_LOD_LEVEL=0|1|2（默认 0）→ lod_set_force(lod_node, level)；
 *           MAQUE_SHADOW=0 → 关阴影对照（地面变亮）。
 */
const STRIDE = 12;
let lod_entity = -1;
let lod_ready = false;
let force_applied = false;
let active_logged = false;
let force_level = 0;
let force_rc = -1;

function f32bytes(arr) {
    return new Uint8Array(new Float32Array(arr).buffer);
}
function decodeHandles(raw, count) {
    if (!(raw instanceof Uint8Array) || raw.byteLength !== count * 4) return null;
    const dv = new DataView(raw.buffer, raw.byteOffset, raw.byteLength);
    const out = [];
    for (let i = 0; i < count; ++i) out.push(dv.getInt32(i * 4, true));
    return out;
}
function arrText(a) {
    return a === null || a === undefined ? "null" : "[" + a.join(",") + "]";
}

/* 平面四边形（z=0，法线 +Z，CCW 正面）：4 顶点 / 6 索引，写到 g 末尾。
 * 索引相对本 mesh 顶点切片（局部下标 = g.verts 的当前顶点数 - vbase）。 */
function makeQuad(g, vbase, x0, y0, x1, y1) {
    const base = g.verts.length / STRIDE - vbase;
    const pts = [[x0, y0], [x1, y0], [x1, y1], [x0, y1]];
    const uvs = [[0.0, 0.0], [1.0, 0.0], [1.0, 1.0], [0.0, 1.0]];
    for (let i = 0; i < 4; ++i) {
        g.verts.push(pts[i][0], pts[i][1], 0.0,
                     0.0, 0.0, 1.0,
                     1.0, 0.0, 0.0, 1.0,
                     uvs[i][0], uvs[i][1]);
    }
    g.idx.push(base, base + 1, base + 2, base, base + 2, base + 3);
}

function basicMat(name, r, g, b) {
    return { name: name, base_color: [r, g, b, 1.0], metallic: 0.0, roughness: 0.5,
             shading_model: "basic", alpha_mode: "opaque", double_sided: true };
}

/* 3 个 LOD 网格 + 4 个材质，一次批量上传。
 * 顶点总 20（8+8+4）/ 索引总 30（12+12+6）；LOD2 无 submesh 表 → 用节点材质。 */
function buildLodBatch() {
    const g = { verts: [], idx: [] };
    const materials = [
        basicMat("lod0_red", 1.0, 0.0, 0.0),
        basicMat("lod0_green", 0.0, 1.0, 0.0),
        basicMat("lod1_blue", 0.0, 0.0, 1.0),
        basicMat("lod1_cyan", 0.0, 1.0, 1.0),
    ];
    const meshes = [];

    /* LOD0：小面板，左右两 submesh（红/绿）。 */
    let vf = g.verts.length / STRIDE;
    let idxf = g.idx.length;
    makeQuad(g, vf, -0.7, 0.4, 0.0, 1.4);
    makeQuad(g, vf, 0.0, 0.4, 0.7, 1.4);
    meshes.push({
        name: "lod0_small", vertex_first: vf, vertex_count: g.verts.length / STRIDE - vf,
        index_first: idxf, index_count: g.idx.length - idxf,
        submeshes: [
            { first_index: 0, index_count: 6, material: 0 },
            { first_index: 6, index_count: 6, material: 1 },
        ],
    });

    /* LOD1：大面板，左右两 submesh（蓝/青）。 */
    vf = g.verts.length / STRIDE;
    idxf = g.idx.length;
    makeQuad(g, vf, -3.0, -0.5, 0.0, 1.9);
    makeQuad(g, vf, 0.0, -0.5, 3.0, 1.9);
    meshes.push({
        name: "lod1_big", vertex_first: vf, vertex_count: g.verts.length / STRIDE - vf,
        index_first: idxf, index_count: g.idx.length - idxf,
        submeshes: [
            { first_index: 0, index_count: 6, material: 2 },
            { first_index: 6, index_count: 6, material: 3 },
        ],
    });

    /* LOD2：超大面板，无 submesh 表、无内嵌材质 → 单 draw + 节点 PbrMaterial（品红）。 */
    vf = g.verts.length / STRIDE;
    idxf = g.idx.length;
    makeQuad(g, vf, -4.5, -0.5, 4.5, 1.9);
    meshes.push({
        name: "lod2_plain", vertex_first: vf, vertex_count: g.verts.length / STRIDE - vf,
        index_first: idxf, index_count: g.idx.length - idxf,
    });

    return { g: g, spec: { vertex_layout: 0, materials: materials, meshes: meshes } };
}

function on_start() {
    const batch = buildLodBatch();
    const raw = mesh_upload_batch(f32bytes(batch.g.verts), new Uint8Array(new Uint32Array(batch.g.idx).buffer),
                                  JSON.stringify(batch.spec));
    const handles = decodeHandles(raw, 3);
    const ok = (handles !== null && handles.length === 3 && handles[0] >= 1 &&
                handles[1] > handles[0] && handles[2] > handles[1] &&
                handles[0] === 1 && handles[1] === 2 && handles[2] === 3) ? 1 : 0;
    log("[adv] lod_upload handles=" + arrText(handles) + " ok=" + ok);
    if (!ok) return;

    /* 动态绑定 LOD 级别到本次上传句柄（重载/其它上传使句柄递增时也正确）；同时验证 lod_set_mesh_path。 */
    lod_entity = entity_find("lod_node");
    const p0 = lod_set_mesh_path(lod_entity, 0, "runtime://" + handles[0]);
    const p1 = lod_set_mesh_path(lod_entity, 1, "runtime://" + handles[1]);
    const p2 = lod_set_mesh_path(lod_entity, 2, "runtime://" + handles[2]);
    log("[adv] lod_paths rc=" + p0 + "," + p1 + "," + p2 +
        " ok=" + (p0 === 1 && p1 === 1 && p2 === 1 ? 1 : 0));
    const envLevel = env("ADV_LOD_LEVEL");
    force_level = envLevel === "1" ? 1 : (envLevel === "2" ? 2 : 0);
    lod_ready = true;
}

function update(dt) {
    if (!lod_ready) return;
    const f = director_frame();
    if (!force_applied) {
        force_rc = lod_set_force(lod_entity, force_level);
        force_applied = true;
        log("[adv] lod_force entity=" + lod_entity + " level=" + force_level + " rc=" + force_rc);
    }
    /* active_lod 由 extract 写入：等至少一帧 extract 后再读（f>=2 已稳定）。 */
    if (!active_logged && f >= 2) {
        const act = lod_get_active(lod_entity);
        log("[adv] lod_active=" + act + " expect=" + force_level + " ok=" + (act === force_level ? 1 : 0));
        active_logged = true;
    }
}
