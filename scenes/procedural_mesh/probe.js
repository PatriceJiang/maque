/* 运行时程序化网格上传示例 / 回归探针（host.mesh_upload + render.MeshRenderer.mesh_path）。
 *
 * 顶点布局 48B = 12 × f32：pos.xyz | normal.xyz | tangent.xyzw | uv.xy（与程序化图元一致）；
 * 索引 uint32 三角列表。mesh_upload 返回 4 字节小端 int32 句柄（-1 = 校验/创建失败）：
 *
 *   function uploadMesh(verts, idx) {
 *     const vbuf = new Uint8Array(new Float32Array(verts).buffer);
 *     const ibuf = new Uint8Array(new Uint32Array(idx).buffer);
 *     const raw = mesh_upload(vbuf, ibuf);                       // Uint8Array(4)
 *     return new DataView(raw.buffer, raw.byteOffset, 4).getInt32(0, true);
 *   }
 *   // 之后：node_set_string(entity, "render.MeshRenderer", "mesh_path", "runtime://" + h)
 *
 * 此后就是普通网格渲染链：PBR 材质、方向光阴影/CSM、视锥剔除、层遮罩、拾取 OBB。
 * 运行时网格**随场景释放**（clear_asset_caches）且句柄单调递增 → 切场景/重载后旧句柄失效，
 * 需要（重新）上传；本场景的重载测试（PROBE_RELOAD=1）会演示 on_start 重新上传得到新句柄。
 *
 * 探针断言（tests/procedural_mesh_e2e.sh 解析 stdout）：
 *  - 非法尺寸 / 非三角列表 / 越界索引 → -1；合法上传返回递增句柄；
 *  - 两个上传网格（金字塔 + 八面体）被渲染；
 *  - scene_raycast / scene_sphere_overlap / scene_sphere_cast / scene_obb_overlap / scene_pick
 *    都命中运行时网格（bounds = 上传时计算的本地 AABB）；
 *  - PROBE_RELOAD=1：第 4 帧重载本场景；日志出现 "asset caches cleared ... 2 uploaded"，
 *    新 VM 的 on_start 重新上传得到更大的句柄（旧 r1 不别名到新网格）。
 */
const STRIDE = 12;
const reload_enabled = env("PROBE_RELOAD") === "1";
const cull_enabled = env("PROBE_CULL") === "1";
let h1 = -1;
let h2 = -1;
let picks_done = false;
let reload_done = false;
let updates_seen = 0;

function sub3(a, b) { return [a[0] - b[0], a[1] - b[1], a[2] - b[2]]; }
function cross3(a, b) {
    return [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]];
}

/* 平面着色三角形：绕序按"法线朝外（相对原点凸体）"自动修正，法线 = 归一化面法线。 */
function addFlatTri(g, a, b, c) {
    let n = cross3(sub3(b, a), sub3(c, a));
    const cx = (a[0] + b[0] + c[0]) / 3.0;
    const cy = (a[1] + b[1] + c[1]) / 3.0;
    const cz = (a[2] + b[2] + c[2]) / 3.0;
    if (n[0] * cx + n[1] * cy + n[2] * cz < 0.0) {
        const t = b; b = c; c = t;
        n = [-n[0], -n[1], -n[2]];
    }
    const len = Math.sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]) || 1.0;
    n = [n[0] / len, n[1] / len, n[2] / len];
    const base = g.verts.length / STRIDE;
    const pts = [a, b, c];
    const uv = [[0.0, 0.0], [1.0, 0.0], [0.5, 1.0]];
    for (let k = 0; k < 3; ++k) {
        g.verts.push(pts[k][0], pts[k][1], pts[k][2],
                     n[0], n[1], n[2],        /* normal */
                     1.0, 0.0, 0.0, 1.0,      /* tangent.xyzw */
                     uv[k][0], uv[k][1]);     /* uv */
    }
    g.idx.push(base, base + 1, base + 2);
}

/* 方底金字塔：底 ±1.25 @ y=-0.9，顶点 (0, 1.55, 0)。 */
function buildPyramid() {
    const g = { verts: [], idx: [] };
    const A = [-1.25, -0.90, 1.25];
    const B = [1.25, -0.90, 1.25];
    const C = [1.25, -0.90, -1.25];
    const D = [-1.25, -0.90, -1.25];
    const E = [0.0, 1.55, 0.0];
    addFlatTri(g, A, B, E);
    addFlatTri(g, B, C, E);
    addFlatTri(g, C, D, E);
    addFlatTri(g, D, A, E);
    addFlatTri(g, A, D, C);
    addFlatTri(g, A, C, B);
    return g;
}

/* 八面体（钻石）：半径 0.85，8 个平面三角形。 */
function buildOctahedron() {
    const g = { verts: [], idx: [] };
    const r = 0.85;
    const P = [[r, 0, 0], [-r, 0, 0], [0, r, 0], [0, -r, 0], [0, 0, r], [0, 0, -r]];
    const F = [[0, 2, 4], [4, 2, 1], [1, 2, 5], [5, 2, 0], [0, 4, 3], [4, 1, 3], [1, 5, 3], [5, 0, 3]];
    for (let i = 0; i < F.length; ++i) addFlatTri(g, P[F[i][0]], P[F[i][1]], P[F[i][2]]);
    return g;
}

function decodeHandle(raw) {
    if (!(raw instanceof Uint8Array) || raw.byteLength !== 4) return -1;
    return new DataView(raw.buffer, raw.byteOffset, 4).getInt32(0, true);
}

/* 推荐用法：Float32Array/Uint32Array → 字节视图 → mesh_upload → DataView 解出 int32 句柄。 */
function uploadMesh(g) {
    const vbuf = new Uint8Array(new Float32Array(g.verts).buffer);
    const ibuf = new Uint8Array(new Uint32Array(g.idx).buffer);
    return decodeHandle(mesh_upload(vbuf, ibuf));
}

function probeInvalidUploads(g) {
    const vbuf = new Uint8Array(new Float32Array(g.verts).buffer);
    const ibuf = new Uint8Array(new Uint32Array(g.idx).buffer);
    const bad_vertices = vbuf.slice(0, vbuf.length - 4);              /* 不是 48 的倍数 */
    const bad_indices = ibuf.slice(0, 4);                             /* 只有 1 个索引，非三角列表 */
    const oob = new Uint8Array(new Uint32Array([0, 1, 1000000]).buffer); /* 索引越界 */
    return [
        decodeHandle(mesh_upload(bad_vertices, ibuf)),
        decodeHandle(mesh_upload(vbuf, bad_indices)),
        decodeHandle(mesh_upload(vbuf, oob)),
    ];
}

function on_start() {
    const bad = probeInvalidUploads(buildPyramid());
    log("[probe] invalid=" + bad.join(",") + " (expect -1,-1,-1)");
    const g1 = buildPyramid();
    const g2 = buildOctahedron();
    h1 = uploadMesh(g1);
    h2 = uploadMesh(g2);
    log("[probe] upload pyramid h1=" + h1 + " verts=" + (g1.verts.length / STRIDE) +
        " tris=" + (g1.idx.length / 3) + " octahedron h2=" + h2 +
        " verts=" + (g2.verts.length / STRIDE) + " tris=" + (g2.idx.length / 3));
    if (!(h1 >= 1 && h2 > h1)) {
        log("[probe] FAIL upload handles");
        return;
    }
    const e1 = entity_find("runtime_pyramid");
    const e2 = entity_find("runtime_octahedron");
    const s1 = node_set_string(e1, "render.MeshRenderer", "mesh_path", "runtime://" + h1);
    const s2 = node_set_string(e2, "render.MeshRenderer", "mesh_path", "runtime://" + h2);
    log("[probe] assign pyramid=" + e1 + " set=" + s1 + " octahedron=" + e2 + " set=" + s2);
    if (cull_enabled) {
        /* 视锥剔除探针：把两个运行时网格移到相机外，MAQUE_CULL_INFO=1 应报告 frustum=2。 */
        node_set_local_position(e1, 60.0, 0.0, 0.0);
        node_set_local_position(e2, 60.0, 0.0, 0.0);
        log("[probe] cull mode: runtime meshes moved off-screen");
    }
}

function update(dt) {
    const f = director_frame();
    ++updates_seen;
    /* 八面体绕 Y 旋转：验证运行时网格照常走节点世界矩阵。 */
    const e2 = entity_find("runtime_octahedron");
    if (e2 >= 0 && h2 > 0) node_set_local_rotation(e2, 0.0, 0.35 + f * 0.045, 0.0);

    /* 第 3 次 update 才拾取：等至少一帧 extract_3d 刷新相机缓存（重载后的新 VM 同理）。 */
    if (!picks_done && updates_seen >= 3) {
        picks_done = true;
        if (cull_enabled) return;    /* 剔除探针只看 gfx cull 统计，不跑拾取断言 */
        const e1 = entity_find("runtime_pyramid");
        const ray = scene_raycast(-1.0, 0.2, 6.0, 0.0, 0.0, -1.0, 0.0);
        const ray_d = Math.round(scene_cast_distance() * 100.0) / 100.0;
        const sph = scene_sphere_overlap(-1.0, 0.2, 0.0, 0.2);
        const obb = scene_obb_overlap(-1.0, 0.6, 0.0, 0.3, 0.3, 0.3, 0.0);
        const scast = scene_sphere_cast(-1.0, 0.2, 6.0, 0.0, 0.0, -1.0, 0.05, 0.0);
        const miss = scene_raycast(4.6, 3.2, 6.0, 0.0, 0.0, -1.0, 0.0);
        const pick = scene_pick(406.0, 152.0);
        const ok = (ray === e1 && sph === e1 && obb === e1 && scast === e1 &&
                    miss === -1 && pick === e1) ? 1 : 0;
        log("[probe] pick e1=" + e1 + " ray=" + ray + " d=" + ray_d + " sphere=" + sph +
            " obb=" + obb + " scast=" + scast + " miss=" + miss + " screen=" + pick + " ok=" + ok);
    }

    /* 重载探针：仅首次 VM（h1=1）在第 4 帧切回当前场景（完整 load_scene_into → 资源清空）。 */
    if (reload_enabled && !reload_done && h1 === 1 && f >= 3) {
        reload_done = true;
        const path = scene_path();
        log("[probe] reload old=" + h1 + "," + h2 + " path=" + path);
        director_load_scene(path);
    }
}
