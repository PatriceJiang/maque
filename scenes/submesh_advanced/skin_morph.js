/* 高级批量上传端到端探针 A/B（蒙皮 layout2 + morph + mesh_morph_set）。
 *
 * 场景 skin_morph.scn：固定相机 (0,0,8)、fov_y=42、960x540 → z=0 平面 1 世界单位 = 87.92 px；
 * 屏幕像素 = (480 + wx*87.92, 270 - wy*87.92)。
 *
 * ① 失败路径（先跑，证明失败不占句柄/不推进计数器；每个都必须是单个 4B int32 -1）：
 *    - 布局 2 顶点 weights 全 0（和必须 > 0）；
 *    - morph target_count=9（> 8）；
 *    - morph 数据不足（target_count=2 但 morphs 只给 1 个 target）；
 *    - morph byte_first 越界（byte_first=256，morphs 仅 256B，还需 128B）。
 * ② 合法批次（3 参旧调用，无 morphs 数据）：1 个 mesh、2 个 submesh、2 个 basic 材质，
 *    vertex_layout=2（72B/顶点：48B base + joints u16x4 + weights f32x4）→ 期望句柄 [1]：
 *    - submesh 0 红：左面板 bind x∈[-4.4,-2.6] y∈[-1.8,0]，关节 0（weight 1）；
 *    - submesh 1 绿：右面板 bind x∈[-2.4,-0.6] y∈[-1.8,0]，关节 1（weight 1）。
 *    节点 adv_skin_mesh 的 local=(3.0,-2.5,0) 必须被**忽略**（蒙皮网格 model=identity）。
 *    skel：joint_root 世界 (-1.0,0.5,0) × IBM_root(1.0,-0.5,0) = I → 红面板不动（bind 位置）；
 *          joint_b    世界 ( 1.2,2.0,0) × IBM_b(-1.2,-0.6,0) = T(0,+1.4,0) → 绿面板上移 1.4。
 *    默认（蒙皮生效）：红在像素 (172,349)；绿在 (348,226)，bind 位置 (348,349) 为背景。
 *    MAQUE_SKIN=0（identity palette）：绿在 (348,349)，(348,226) 为背景。两次截图必须不同。
 * ③ 合法批次（4 参带 morphs）：1 个 mesh、1 个 submesh、1 个 basic 黄色材质，vertex_layout=0；
 *    四边形 base x∈[0.8,3.2] y∈[-2.0,0.0]；2 个 target（target 主序，4 顶点 × 8 f32 = 128B/target）：
 *      target 0：上边两顶点 y += 1.8（向上拉伸）；
 *      target 1：全部顶点 x += 2.0（整体右移）；
 *    default_weights=[0.3, 0.0]（非零默认权重 → 上边 y=0.54，像素 y≈222.5）→ 期望句柄 [2]。
 *    采样：A=(656,248) world(2.0,0.25)；B=(656,164) world(2.0,1.2)；C=(656,358) world(2.0,-1.0)；
 *          D=(849,358) world(4.2,-1.0)；E=(603,358) world(1.4,-1.0)。
 *      default : A 黄、B 背景、C 黄、D 背景、E 黄；
 *      set0 [1,0]：A 黄、B 黄、C 黄、D 背景、E 黄；
 *      set1 [0,1]：A 背景、B 背景、C 背景、D 黄、E 背景；
 *      clear（先 set0 再空 bytes）：回到 default（与 default 截图逐字节一致）；
 *      MAQUE_MORPH=0 基础网格：A 背景、B 背景、C 黄、D 背景、E 黄。
 * ④ mesh_morph_set 失败路径（每项返回 0，且不得改状态）：9 个 f32 / 5 字节 / 实体 -1 /
 *    无 morph 的蒙皮实体；空 bytes 清除覆盖成功返回 1。
 *
 * 环境变量（tests/submesh_advanced_e2e.sh 切换对照）：
 *   ADV_MORPH_MODE=set0|set1|clear → 在第 1 帧设置覆盖权重 / 第 2 帧清空覆盖；未设 = 默认权重。
 *   MAQUE_MORPH=0 → 基础网格对照；MAQUE_SKIN=0 → identity palette 对照。
 */
const STRIDE = 12;
const SKIN_STRIDE = 72;
let skin_entity = -1;
let morph_entity = -1;
let morph_mode = env("ADV_MORPH_MODE") || "default";
let morph_ops_done = false;
let clear_set_done = false;
let clear_frame = -1;
let clear_rc1 = -1;

function f32bytes(arr) {
    return new Uint8Array(new Float32Array(arr).buffer);
}
function u32bytes(arr) {
    return new Uint8Array(new Uint32Array(arr).buffer);
}
function arrText(a) {
    return a === null || a === undefined ? "null" : "[" + a.join(",") + "]";
}
/* bytes → 小端 int32；长度不是 4 返回 999（便于日志区分）。 */
function i32le(raw) {
    if (!(raw instanceof Uint8Array) || raw.byteLength !== 4) return 999;
    return new DataView(raw.buffer, raw.byteOffset, 4).getInt32(0, true);
}
/* 句柄数组必须是 4*count 字节；否则返回 null（区分"单 -1"与长度不对）。 */
function decodeHandles(raw, count) {
    if (!(raw instanceof Uint8Array) || raw.byteLength !== count * 4) return null;
    const dv = new DataView(raw.buffer, raw.byteOffset, raw.byteLength);
    const out = [];
    for (let i = 0; i < count; ++i) out.push(dv.getInt32(i * 4, true));
    return out;
}
/* 失败批次必须恰好是单个 4B int32 -1。 */
function singleMinusOne(raw) {
    if (!(raw instanceof Uint8Array) || raw.byteLength !== 4) return false;
    return new DataView(raw.buffer, raw.byteOffset, 4).getInt32(0, true) === -1;
}

/* 写 48B 基础顶点（pos3 | normal3 | tangent4 | uv2，法线 +Z 朝相机）。 */
function writeBase12(dv, off, x, y, u, v) {
    const f = [x, y, 0.0, 0.0, 0.0, 1.0, 1.0, 0.0, 0.0, 1.0, u, v];
    for (let k = 0; k < 12; ++k) dv.setFloat32(off + k * 4, f[k], true);
}

/* 布局 2（72B/顶点）：若干四边形面板；每个面板 4 顶点/6 索引，单独绑一个关节。
 * 索引相对本网格顶点切片（0..vertex_count-1）。 */
function buildSkinned(panels) {
    const nv = panels.length * 4;
    const vb = new ArrayBuffer(nv * SKIN_STRIDE);
    const dv = new DataView(vb);
    const idx = [];
    for (let p = 0; p < panels.length; ++p) {
        const s = panels[p];
        const pts = [[s.x0, s.y0], [s.x1, s.y0], [s.x1, s.y1], [s.x0, s.y1]];
        const uvs = [[0.0, 0.0], [1.0, 0.0], [1.0, 1.0], [0.0, 1.0]];
        for (let i = 0; i < 4; ++i) {
            const off = (p * 4 + i) * SKIN_STRIDE;
            writeBase12(dv, off, pts[i][0], pts[i][1], uvs[i][0], uvs[i][1]);
            dv.setUint16(off + 48, s.joint & 0xFFFF, true);
            dv.setUint16(off + 50, 0, true);
            dv.setUint16(off + 52, 0, true);
            dv.setUint16(off + 54, 0, true);
            dv.setFloat32(off + 56, s.weight, true);
            dv.setFloat32(off + 60, 0.0, true);
            dv.setFloat32(off + 64, 0.0, true);
            dv.setFloat32(off + 68, 0.0, true);
        }
        const b = p * 4;
        idx.push(b, b + 1, b + 2, b, b + 2, b + 3);
    }
    const ib = new ArrayBuffer(idx.length * 4);
    const idv = new DataView(ib);
    for (let i = 0; i < idx.length; ++i) idv.setUint32(i * 4, idx[i], true);
    return { vbytes: new Uint8Array(vb), ibytes: new Uint8Array(ib) };
}

/* 布局 0（48B/顶点）四边形：4 顶点 / 6 索引。 */
function buildMorphQuad() {
    const verts = [];
    const pts = [[0.8, -2.0], [3.2, -2.0], [3.2, 0.0], [0.8, 0.0]];
    const uvs = [[0.0, 0.0], [1.0, 0.0], [1.0, 1.0], [0.0, 1.0]];
    for (let i = 0; i < 4; ++i) {
        verts.push(pts[i][0], pts[i][1], 0.0, 0.0, 0.0, 1.0, 1.0, 0.0, 0.0, 1.0,
                   uvs[i][0], uvs[i][1]);
    }
    return { vbytes: f32bytes(verts), ibytes: u32bytes([0, 1, 2, 0, 2, 3]) };
}

/* morph 数据：每 target 4 顶点 × 8 f32 = 128B：[pos3, pad, nrm3, pad]（target 主序）。
 * targets[t][v] = [dx, dy, dz]；法线增量全 0（basic 材质不需要法线）。 */
function buildMorphBytes(targets) {
    const out = new Float32Array(targets.length * 4 * 8);
    let o = 0;
    for (let t = 0; t < targets.length; ++t) {
        for (let v = 0; v < 4; ++v) {
            const d = targets[t][v];
            out[o++] = d[0]; out[o++] = d[1]; out[o++] = d[2]; out[o++] = 0.0;
            out[o++] = 0.0; out[o++] = 0.0; out[o++] = 0.0; out[o++] = 0.0;
        }
    }
    return new Uint8Array(out.buffer);
}

function basicMat(name, r, g, b) {
    return { name: name, base_color: [r, g, b, 1.0], metallic: 0.0, roughness: 0.5,
             shading_model: "basic", alpha_mode: "opaque", double_sided: true };
}

function zeroTargets(count) {
    const out = [];
    for (let t = 0; t < count; ++t) out.push([[0, 0, 0], [0, 0, 0], [0, 0, 0], [0, 0, 0]]);
    return out;
}

/* 只含一个四边形的合法静态 spec；morph 字段可选（用于隔离单一失败原因）。 */
function singleQuadSpec(morph) {
    const mesh = { name: "bad", vertex_first: 0, vertex_count: 4, index_first: 0, index_count: 6,
                   submeshes: [{ first_index: 0, index_count: 6, material: 0 }] };
    if (morph) mesh.morph = morph;
    return { vertex_layout: 0, materials: [basicMat("bad", 1.0, 1.0, 1.0)], meshes: [mesh] };
}

/* ① 失败路径批次（每个只违反一条规则；全部必须是单个 4B -1 且不占句柄）。 */
function probeInvalidBatches() {
    const q = buildMorphQuad();
    const mat = basicMat("bad", 1.0, 1.0, 1.0);
    const oneMesh = [{ name: "bad", vertex_first: 0, vertex_count: 4, index_first: 0, index_count: 6,
                       submeshes: [{ first_index: 0, index_count: 6, material: 0 }] }];
    const results = [];
    const sizes = [];
    function run(raw) {
        results.push(singleMinusOne(raw) ? 1 : 0);
        sizes.push(raw instanceof Uint8Array ? raw.byteLength : -1);
    }

    /* 1) 布局 2 顶点权重和 = 0。 */
    const zeroW = buildSkinned([{ x0: -0.5, y0: -0.5, x1: 0.5, y1: 0.5, joint: 0, weight: 0.0 }]);
    run(mesh_upload_batch(zeroW.vbytes, zeroW.ibytes,
        JSON.stringify({ vertex_layout: 2, materials: [mat], meshes: oneMesh }), new Uint8Array(0)));

    /* 2) morph target_count = 9（>8）；数据给满 9 个 target（仅 target_count 非法）。 */
    run(mesh_upload_batch(q.vbytes, q.ibytes,
        JSON.stringify(singleQuadSpec({ byte_first: 0, target_count: 9,
                                        default_weights: [0, 0, 0, 0, 0, 0, 0, 0, 0] })),
        buildMorphBytes(zeroTargets(9))));

    /* 3) morph 数据不足：target_count=2 但只给 1 个 target 的字节。 */
    run(mesh_upload_batch(q.vbytes, q.ibytes,
        JSON.stringify(singleQuadSpec({ byte_first: 0, target_count: 2, default_weights: [0, 0] })),
        buildMorphBytes(zeroTargets(1))));

    /* 4) morph byte_first 越界：从 256B 开始还要 1 个 target（128B），morphs 仅 256B。 */
    run(mesh_upload_batch(q.vbytes, q.ibytes,
        JSON.stringify(singleQuadSpec({ byte_first: 256, target_count: 1, default_weights: [0] })),
        buildMorphBytes(zeroTargets(2))));

    log("[adv] invalid=" + results.join(",") + " bytes=" + sizes.join(","));
}

/* ④ mesh_morph_set 失败路径（0）：9 个 f32 / 5 字节 / 实体 -1 / 无 morph 的蒙皮实体。 */
function probeMorphSetInvalid() {
    const rc = [];
    rc.push(i32le(mesh_morph_set(morph_entity, f32bytes([1.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0]))));
    rc.push(i32le(mesh_morph_set(morph_entity, new Uint8Array([1, 0, 0, 0, 0]))));
    rc.push(i32le(mesh_morph_set(-1, f32bytes([1.0, 0.0]))));
    rc.push(i32le(mesh_morph_set(skin_entity, f32bytes([1.0, 0.0]))));
    log("[adv] morph_invalid=" + rc.join(","));
}

function on_start() {
    /* ① 失败批次先行：若失败占用了句柄，后面的合法句柄就不是 [1] / [2]。 */
    probeInvalidBatches();

    /* ② 蒙皮：布局 2、2 个 submesh（红 / 绿）、2 个 basic 材质。3 参调用（无 morphs）。 */
    const skin = buildSkinned([
        { x0: -4.4, y0: -1.8, x1: -2.6, y1: 0.0, joint: 0, weight: 1.0 },
        { x0: -2.4, y0: -1.8, x1: -0.6, y1: 0.0, joint: 1, weight: 1.0 },
    ]);
    const skinSpec = {
        vertex_layout: 2,
        materials: [basicMat("skin_red", 1.0, 0.0, 0.0), basicMat("skin_green", 0.0, 1.0, 0.0)],
        meshes: [{
            name: "skin_panels", vertex_first: 0, vertex_count: 8, index_first: 0, index_count: 12,
            submeshes: [
                { first_index: 0, index_count: 6, material: 0 },
                { first_index: 6, index_count: 6, material: 1 },
            ],
        }],
    };
    const rawSkin = mesh_upload_batch(skin.vbytes, skin.ibytes, JSON.stringify(skinSpec));

    /* ③ morph：布局 0、1 个 submesh、黄色 basic；2 targets + 非零 default_weights。 */
    const mq = buildMorphQuad();
    const target0 = [[0, 0, 0], [0, 0, 0], [0, 1.8, 0], [0, 1.8, 0]];   /* 上边 +1.8 */
    const target1 = [[2.0, 0, 0], [2.0, 0, 0], [2.0, 0, 0], [2.0, 0, 0]]; /* 整体右移 2.0 */
    const morphBytes = buildMorphBytes([target0, target1]);
    const morphSpec = {
        vertex_layout: 0,
        materials: [basicMat("morph_yellow", 1.0, 1.0, 0.0)],
        meshes: [{
            name: "morph_quad", vertex_first: 0, vertex_count: 4, index_first: 0, index_count: 6,
            submeshes: [{ first_index: 0, index_count: 6, material: 0 }],
            morph: { byte_first: 0, target_count: 2, default_weights: [0.3, 0.0] },
        }],
    };
    const rawMorph = mesh_upload_batch(mq.vbytes, mq.ibytes, JSON.stringify(morphSpec), morphBytes);

    const sh = decodeHandles(rawSkin, 1);
    const mh = decodeHandles(rawMorph, 1);
    const ok = (sh !== null && sh.length === 1 && sh[0] >= 1 &&
                mh !== null && mh.length === 1 && mh[0] > sh[0]) ? 1 : 0;
    log("[adv] upload skin=" + arrText(sh) + " morph=" + arrText(mh) + " ok=" + ok);
    if (!ok) return;

    skin_entity = entity_find("adv_skin_mesh");
    morph_entity = entity_find("adv_morph_mesh");
    const set1 = node_set_string(skin_entity, "render.MeshRenderer", "mesh_path", "runtime://" + sh[0]);
    const set2 = node_set_string(morph_entity, "render.MeshRenderer", "mesh_path", "runtime://" + mh[0]);
    log("[adv] assign skin=" + skin_entity + " morph=" + morph_entity + " set=" + set1 + "," + set2);

    /* ④ 无效权重必须在 mesh_path 生效之后测（否则失败原因可能是"无 morph"而非参数非法）。 */
    probeMorphSetInvalid();
}

function update(dt) {
    if (morph_entity < 0 || morph_ops_done) return;
    const f = director_frame();
    if (morph_mode === "set0" || morph_mode === "set1" || morph_mode === "zero") {
        if (f < 1) return;
        const w = morph_mode === "set1" ? [0.0, 1.0]
                : (morph_mode === "zero" ? [0.0, 0.0] : [1.0, 0.0]);
        const rc = i32le(mesh_morph_set(morph_entity, f32bytes(w)));
        log("[adv] morph_set mode=" + morph_mode + " rc1=" + rc);
        morph_ops_done = true;
        return;
    }
    if (morph_mode === "clear") {
        /* 第 1 帧设 [1,0]（让覆盖真实生效至少一帧），下一帧清空覆盖 → 应回到默认权重。 */
        if (f >= 1 && !clear_set_done) {
            clear_rc1 = i32le(mesh_morph_set(morph_entity, f32bytes([1.0, 0.0])));
            clear_set_done = true;
            clear_frame = f;
        }
        if (clear_set_done && f >= clear_frame + 1) {
            const rc2 = i32le(mesh_morph_set(morph_entity, new Uint8Array(0)));
            log("[adv] morph_set mode=clear rc1=" + clear_rc1 + " rc2=" + rc2);
            morph_ops_done = true;
        }
        return;
    }
    if (f >= 1) {
        log("[adv] morph_mode=default");
        morph_ops_done = true;
    }
}
