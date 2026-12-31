/* maque::gfx 3D 视锥剔除、材质/相机 uniform、阴影/主 pass、粒子批与 frame3d 编排 */
#include "gfx_internal.h"
#include "gfx_profile.h"

namespace maque::gfx {

/* 矩阵与剔除函数已下沉到 csm_culling.{h,cpp}（无 WGPU 依赖、独立单测）。 */
static void mat4_mul(const float* a, const float* b, float* o) { mat4_mul_f(a, b, o); }
static void mat4_invert(const float* m, float* out) { mat4_invert_f(m, out); }
static void mat4_look_at(const float eye[3], const float ctr[3], const float up[3], float* m) { mat4_look_at_f(eye, ctr, up, m); }
static void mat4_ortho(float zn, float zf, float half, float* m) { mat4_ortho_f(zn, zf, half, m); }
static void mat4_ortho_box(float l, float r, float b, float t, float zn, float zf, float* m) { mat4_ortho_box_f(l, r, b, t, zn, zf, m); }
/* model 矩阵左上 3×3 的行列式（列主序）：<0 = 镜像缩放 → 三角形绕序翻转，材质管线需 frontFace=CW。 */
static float mat3_det(const float m[16]) {
    return m[0] * (m[5] * m[10] - m[6] * m[9]) -
           m[4] * (m[1] * m[10] - m[2] * m[9]) +
           m[8] * (m[1] * m[6] - m[2] * m[5]);
}
/* ---- submesh 分段绘制范围（renderer.yaml mq_renderer_submesh / draw3d.submesh_*）----
 * 旧调用方零初始化 draw3d.submesh_first/submesh_count → submesh_count==0 → 整网格单范围
 * [0, index_count)，与旧代码的一次 DrawIndexed 完全等价（submesh_first 忽略）。
 * submesh_count>0 → 只画 mesh_gpu.submeshes[submesh_first .. +submesh_count) 的每个范围。
 * 一个 draw 仍只带一个材质；不同 submesh 不同材质由调用方拆成多条 draw（通常每条 count=1）。
 * 任何不可用选择（负 first / 越界 / 网格无 submesh 表 / 非完整三角形）→ 返回 false，调用方跳过，
 * 绝不生成越界 DrawIndexed。 */
struct IndexRange {
    uint32_t first;
    uint32_t count;
};
struct IndexRangeList {
    IndexRange items[kMaxSubmeshes];
    uint32_t count = 0;
};
static bool resolve_draw_index_ranges(const MeshGpu* m, int32_t submesh_first, int32_t submesh_count,
                                      IndexRangeList* out) {
    out->count = 0;
    if (!m || !m->ibo || m->index_count == 0) return false;
    if (submesh_count <= 0) {
        /* 旧语义：整网格（submesh_first 忽略）。 */
        out->items[0] = IndexRange{ 0u, m->index_count };
        out->count = 1;
        return true;
    }
    if (submesh_first < 0) return false;
    const uint64_t begin = (uint64_t)(uint32_t)submesh_first;
    const uint64_t n = (uint64_t)(uint32_t)submesh_count;
    if (n > kMaxSubmeshes || begin + n > (uint64_t)m->submeshes.size()) return false;
    for (uint64_t i = begin; i < begin + n; ++i) {
        const mq_renderer_submesh& s = m->submeshes[(size_t)i];
        /* create_mesh 已校验；这里再守一次，保证传给 DrawIndexed 的 first/count 永不越界。 */
        if (s.index_count == 0 || (s.first_index % 3u) != 0 || (s.index_count % 3u) != 0) return false;
        if ((uint64_t)s.first_index + s.index_count > m->index_count) return false;
        out->items[out->count++] = IndexRange{ s.first_index, s.index_count };
    }
    return out->count > 0;
}
/* 材质 uniform 打包（plans/19/24/28）：96 floats / 384B，与 pbr shader 的 Draw 结构逐项对应
 * （第 22 轮追加 trans vec4 = diffuse transmission factor/color；plans/28 追加 morph0/1/2 三个 vec4）。
 * 阴影 pass 与主 pass 共用同一函数，避免两处字段漂移。 */
static constexpr int kMatUniformFloats = 96;
static void pack_draw_uniform(float* du, const float model[16], const mq_renderer_pbr_material* mat,
                              const float* morph_weights, uint32_t morph_count,
                              uint32_t morph_vertices, bool morph_normals,
                              float lod_fade = 0.0F) {
    std::memset(du, 0, sizeof(float) * (size_t)kMatUniformFloats);
    std::memcpy(du, model, sizeof(float) * 16);                    /* 0..15：模型矩阵 */
    /* morph（plans/28 §3.4；Draw 尾部 3 个 vec4，与材质无关 = 每 draw 的实例数据）：
     *   morph0 = (target_count, w0, w1, w2)
     *   morph1 = (w3, w4, w5, w6)
     *   morph2 = (w7, vertex_count, has_normals, lod_fade)
     * 非 morph draw：count=0 → 顶点着色器一次比较后走基础网格（与旧画面逐字节一致）。 */
    du[84] = (float)morph_count;
    for (int i = 0; i < 7; ++i)
        du[85 + i] = (morph_weights && (uint32_t)i < morph_count) ? morph_weights[i] : 0.0F;
    du[92] = (morph_weights && morph_count > 7) ? morph_weights[7] : 0.0F;
    du[93] = (float)morph_vertices;
    du[94] = morph_normals ? 1.0F : 0.0F;
    du[95] = lod_fade;
    if (!mat) {
        /* 无材质：沿用历史默认灰（基色白/粗糙度 0.6/无 clearcoat） */
        du[16] = du[17] = du[18] = du[19] = 1.0F;
        du[23] = 1.0F;                                             /* emissive_intensity */
        du[25] = 0.6F;                                             /* roughness */
        du[26] = 1.0F;                                             /* normal_scale */
        du[27] = 1.0F;                                             /* occlusion */
        du[28] = 0.5F;                                             /* alpha_cutoff */
        du[32] = 0.0F; du[33] = 0.03F;                             /* clearcoat */
        du[36] = 0.0F; du[37] = 2.0F; du[38] = 0.0F; du[39] = 1.0F;/* model/side/flags2/opacity */
        du[40] = 1.0F; du[41] = 1.5F; du[42] = 30.0F; du[43] = 1.0F;
        du[44] = 0.0F; du[45] = 0.5F; du[46] = 0.0F; du[47] = 1.3F;
        du[48] = 100.0F; du[49] = 400.0F; du[50] = 0.0F; du[51] = 0.0F;
        du[52] = 0.0F; du[53] = 1.0F; du[54] = 1.0F; du[55] = 3.0F;
        du[56] = du[57] = du[58] = 1.0F;                           /* specular */
        du[59] = 0.0F; du[63] = 0.0F;                              /* uv_rotation / normal_uv_rotation */
        du[64] = du[65] = 1.0F; du[66] = du[67] = 0.0F;             /* uv scale/offset */
        du[68] = du[69] = 1.0F; du[70] = du[71] = 0.0F;             /* normal uv scale/offset */
        return;
    }
    du[16] = mat->base_color[0]; du[17] = mat->base_color[1];
    du[18] = mat->base_color[2]; du[19] = mat->base_color[3];
    du[20] = mat->emissive[0]; du[21] = mat->emissive[1]; du[22] = mat->emissive[2];
    du[23] = mat->emissive_intensity;
    du[24] = mat->metallic; du[25] = mat->roughness;
    du[26] = mat->normal_scale; du[27] = mat->occlusion_strength;
    du[28] = mat->alpha_cutoff; du[29] = (float)mat->alpha_mode; du[30] = (float)mat->flags;
    du[32] = mat->clearcoat; du[33] = mat->clearcoat_roughness;
    du[36] = (float)mat->shading_model; du[37] = (float)mat->side;
    /* flags2 为 28-bit 位掩码，按原样 u32 比特拷贝写入（对应 WGSL Draw.flags2: u32），杜绝 float32 截断。 */
    {
        const uint32_t f2 = (uint32_t)mat->flags2;
        std::memcpy(&du[38], &f2, sizeof(uint32_t));
    }
    du[39] = mat->opacity;
    du[40] = mat->specular_intensity; du[41] = mat->ior;
    du[42] = mat->shininess; du[43] = mat->env_intensity;
    du[44] = mat->sheen; du[45] = mat->sheen_roughness;
    du[46] = mat->iridescence; du[47] = mat->iridescence_ior;
    du[48] = mat->iridescence_thickness_min; du[49] = mat->iridescence_thickness_max;
    du[50] = mat->anisotropy; du[51] = mat->anisotropy_rotation;
    /* transmission：dispersion → Draw.alpha.w（alpha vec4 的 w 旧未用）；volume_thickness → Draw.clearcoat.z。 */
    du[31] = mat->dispersion;
    du[34] = mat->volume_thickness;
    /* diffuse transmission（第 22 轮）：Draw.trans = (factor, color.rgb)，材质 uniform 尾部追加一个 vec4。 */
    du[72] = mat->diffuse_transmission_factor;
    du[73] = mat->diffuse_transmission_color[0];
    du[74] = mat->diffuse_transmission_color[1];
    du[75] = mat->diffuse_transmission_color[2];
    /* KHR_materials_volume（第 24 轮）：Draw.vol = (attenuation_color.rgb, attenuation_distance)、
     * Draw.scatter = (multiscatter_color.rgb, 0)。 */
    du[76] = mat->attenuation_color[0]; du[77] = mat->attenuation_color[1];
    du[78] = mat->attenuation_color[2]; du[79] = mat->attenuation_distance;
    du[80] = mat->multiscatter_color[0]; du[81] = mat->multiscatter_color[1];
    du[82] = mat->multiscatter_color[2];
    du[52] = (float)mat->depth_packing; du[53] = mat->normal_scale_y;
    du[54] = mat->clearcoat_normal_scale; du[55] = (float)mat->toon_steps;
    du[56] = mat->specular[0]; du[57] = mat->specular[1]; du[58] = mat->specular[2];
    du[59] = mat->uv_rotation;                                   /* specular.w = 基础贴图 UV 旋转 */
    du[60] = mat->sheen_color[0]; du[61] = mat->sheen_color[1]; du[62] = mat->sheen_color[2];
    du[63] = mat->normal_uv_rotation;                            /* sheen_color.w = 法线贴图 UV 旋转 */
    du[64] = mat->uv_scale[0]; du[65] = mat->uv_scale[1];
    du[66] = mat->uv_offset[0]; du[67] = mat->uv_offset[1];
    du[68] = mat->normal_uv_scale[0]; du[69] = mat->normal_uv_scale[1];
    du[70] = mat->normal_uv_offset[0]; du[71] = mat->normal_uv_offset[1];
}

/* 材质贴图句柄 → 纹理 view（非法/未给 → fallback 缺省纹理） */
static WGPUTextureView material_tex_view(Device* dv, int32_t handle, WGPUTextureView fallback) {
    if (dv && handle >= 0 && (size_t)handle < dv->textures.size()) {
        Texture* t = dv->textures[(size_t)handle];
        if (t && t->view) return t->view;
    }
    return fallback;
}

/* 材质贴图采样器：RenderTexture sampler 优先，否则用**第一张有效静态贴图**的 sampler。
 * create_texture2 / create_render_texture 都按描述符创建独立 sampler；PBR 当前 bind layout 只有一个
 * sampler，无法逐槽绑定。优先 RT 可保证动态画面的 nearest/linear 与声明一致；没有 RT 时继续采用
 * 第一张静态贴图的 wrap/filter，避免旧的全局 ClampToEdge+linear 让 UV>1 拉伸或 NEAREST 变糊。 */
static WGPUSampler material_sampler(Device* dv, const mq_renderer_pbr_material* mat) {
    if (dv && mat) {
        /* 当前 PBR bind layout 只有一个 sampler；若材质含 RenderTexture，优先采用它的过滤设置，
         * 不让槽位顺序决定 RT 的 nearest/linear。其余静态贴图沿用同一材质 sampler 约定。 */
        auto render_target_sampler = [&](int32_t h) -> WGPUSampler {
            if (h < 0 || (size_t)h >= dv->textures.size()) return nullptr;
            Texture* t = dv->textures[(size_t)h];
            return t && t->render_target ? t->sampler : nullptr;
        };
        auto scan_rt = [&](const int32_t* slots, int count) -> WGPUSampler {
            for (int i = 0; i < count; ++i)
                if (WGPUSampler s = render_target_sampler(slots[i])) return s;
            return nullptr;
        };
        if (WGPUSampler s = scan_rt(mat->textures, 5)) return s;
        if (WGPUSampler s = scan_rt(mat->textures2, 3)) return s;
        if (WGPUSampler s = scan_rt(mat->textures3, 7)) return s;
        if (WGPUSampler s = scan_rt(mat->textures4, 2)) return s;
        if (WGPUSampler s = scan_rt(mat->textures5, 1)) return s;
        if (WGPUSampler s = scan_rt(mat->textures6, 2)) return s;
        if (WGPUSampler s = scan_rt(mat->textures7, 1)) return s;
        for (int i = 0; i < 5; ++i) {                       /* albedo→mr→ao→normal→emissive */
            const int32_t h = mat->textures[i];
            if (h < 0 || (size_t)h >= dv->textures.size()) continue;
            Texture* t = dv->textures[(size_t)h];
            if (t && t->sampler) return t->sampler;
        }
        for (int i = 0; i < 3; ++i) {                       /* matcap / gradient / clearcoat-normal */
            const int32_t h = mat->textures2[i];
            if (h < 0 || (size_t)h >= dv->textures.size()) continue;
            Texture* t = dv->textures[(size_t)h];
            if (t && t->sampler) return t->sampler;
        }
        for (int i = 0; i < 7; ++i) {                       /* KHR 扩展 7 槽（textures3） */
            const int32_t h = mat->textures3[i];
            if (h < 0 || (size_t)h >= dv->textures.size()) continue;
            Texture* t = dv->textures[(size_t)h];
            if (t && t->sampler) return t->sampler;
        }
        for (int i = 0; i < 2; ++i) {                       /* KHR_materials_specular 2 槽（textures4） */
            const int32_t h = mat->textures4[i];
            if (h < 0 || (size_t)h >= dv->textures.size()) continue;
            Texture* t = dv->textures[(size_t)h];
            if (t && t->sampler) return t->sampler;
        }
        {                                                   /* transmission 贴图槽（textures5） */
            const int32_t h = mat->textures5[0];
            if (h >= 0 && (size_t)h < dv->textures.size()) {
                Texture* t = dv->textures[(size_t)h];
                if (t && t->sampler) return t->sampler;
            }
        }
        for (int i = 0; i < 2; ++i) {                       /* diffuse transmission 两槽（textures6） */
            const int32_t h = mat->textures6[i];
            if (h < 0 || (size_t)h >= dv->textures.size()) continue;
            Texture* t = dv->textures[(size_t)h];
            if (t && t->sampler) return t->sampler;
        }
        {                                                   /* volume thickness 槽（textures7） */
            const int32_t h = mat->textures7[0];
            if (h >= 0 && (size_t)h < dv->textures.size()) {
                Texture* t = dv->textures[(size_t)h];
                if (t && t->sampler) return t->sampler;
            }
        }
    }
    return dv ? dv->sampler : nullptr;
}

static void fill_material_bind_entries(Device* dv, WGPUBindGroupEntry (&e)[26], WGPUBuffer buf, size_t buf_size,
                                       const mq_renderer_pbr_material* mat, WGPUBuffer skin_buf,
                                       WGPUBuffer morph_buf, WGPUBuffer inst_buf) {
    const WGPUTextureView white = dv->whiteTexView;
    const WGPUTextureView neutral = dv->neutralNormalView ? dv->neutralNormalView : dv->whiteTexView;
    std::memset(e, 0, sizeof(e));
    e[0].binding = 0; e[0].buffer = buf; e[0].size = buf_size;
    e[1].binding = 1; e[1].textureView = material_tex_view(dv, mat ? mat->textures[0] : -1, white);
    e[2].binding = 2; e[2].sampler = material_sampler(dv, mat);   /* R1：per-texture wrap/filter 恢复 */
    e[3].binding = 3; e[3].textureView = material_tex_view(dv, mat ? mat->textures[1] : -1, white);
    e[4].binding = 4; e[4].textureView = material_tex_view(dv, mat ? mat->textures[2] : -1, white);
    e[5].binding = 5; e[5].textureView = material_tex_view(dv, mat ? mat->textures[3] : -1, neutral);
    e[6].binding = 6; e[6].textureView = material_tex_view(dv, mat ? mat->textures[4] : -1, white);
    e[7].binding = 7; e[7].textureView = material_tex_view(dv, mat ? mat->textures2[0] : -1, white);
    e[8].binding = 8; e[8].textureView = material_tex_view(dv, mat ? mat->textures2[1] : -1, white);
    e[9].binding = 9; e[9].textureView = material_tex_view(dv, mat ? mat->textures2[2] : -1, neutral);
    /* KHR 扩展 7 槽（plans/20）：绑定 10..16 对应 textures3[0..6]。
     * 缺失槽绑 1×1 白 —— shader 侧用 flags2 presence bit12..18 决定是否采样/参与计算，
     * 所以白色不会污染旧材质（presence=0 时根本不读数）。
     * 注：iridescence_thickness 缺失绑 white → 采样 G=1，shader 按 bit17 决定是否 mix。 */
    for (int i = 0; i < 7; ++i) {
        WGPUBindGroupEntry& en = e[10 + i];
        en.binding = (uint32_t)(10 + i);
        en.textureView = material_tex_view(dv, mat ? mat->textures3[i] : -1, white);
    }
    /* KHR_materials_specular 两槽（binding 17/18；缺失绑 white，presence=0 不采样）。 */
    for (int i = 0; i < 2; ++i) {
        WGPUBindGroupEntry& en = e[17 + i];
        en.binding = (uint32_t)(17 + i);
        en.textureView = material_tex_view(dv, mat ? mat->textures4[i] : -1, white);
    }
    /* transmissionTexture（binding 19；缺失绑 white，flags2 bit23 presence=0 时不采样）。
     * R 通道 = 透射率掩码（0=不透、1=全透，线性数据）。 */
    e[19].binding = 19;
    e[19].textureView = material_tex_view(dv, mat ? mat->textures5[0] : -1, white);
    /* diffuse transmission 两槽（binding 20/21；缺失绑 white，presence=flags2 bit25/26）。
     * 20 = diffuseTransmissionTexture（A 乘子，线性）、21 = diffuseTransmissionColorTexture（RGB，sRGB）。 */
    e[20].binding = 20;
    e[20].textureView = material_tex_view(dv, mat ? mat->textures6[0] : -1, white);
    e[21].binding = 21;
    e[21].textureView = material_tex_view(dv, mat ? mat->textures6[1] : -1, white);
    /* volume thicknessTexture.G（binding 22；presence = flags2 bit27） */
    e[22].binding = 22;
    e[22].textureView = material_tex_view(dv, mat ? mat->textures7[0] : -1, white);
    /* 蒙皮调色板（binding 23，只读 storage）：蒙皮 draw 传本帧调色板 buffer，
     * 非蒙皮 / 调色板非法 → 绑设备级 64B 单位 mat4 占位（shader 的旧入口不读它）。
     * size 用 WGPU_WHOLE_SIZE（= 绑定到 buffer 末尾；本头文件里 INIT 默认值，0 是非法绑定大小）。 */
    e[23].binding = 23;
    e[23].buffer = skin_buf ? skin_buf : dv->dummySkinBuf;
    e[23].size = WGPU_WHOLE_SIZE;
    /* morph target 增量（binding 24，只读 storage，Vertex 阶段）：morph draw 传本网格的增量
     * buffer（装配期一次性上传）；非 morph draw 绑设备级 32B 全 0 占位（shader 由
     * dr.morph0.x == 0 提前返回，不读占位内容）。 */
    e[24].binding = 24;
    e[24].buffer = morph_buf ? morph_buf : dv->dummyMorphBuf;
    e[24].size = WGPU_WHOLE_SIZE;
    /* 通用 3D GPU Instancing 实例数组（binding 25，只读 storage，Vertex 阶段） */
    e[25].binding = 25;
    e[25].buffer = inst_buf ? inst_buf : dv->dummyInstBuf;
    e[25].size = WGPU_WHOLE_SIZE;
}

/* 蒙皮调色板（group1 binding23）：joint_count 个列主序 mat4 的只读 storage buffer。
 * 逐 draw 槽位复用（见 DrawSlot）；非法 skin 返回 nullptr，调用方绑单位 mat4 占位。 */
static constexpr uint32_t kSkinMaxJoints = 256;
static const mq_renderer_skin* frame_skin(const mq_renderer_frame3d* f, int32_t skin_idx) {
    const mq_renderer_skin* sk = nullptr;
    const char* why = nullptr;
    if (!f->skins || skin_idx < 0 || (uint32_t)skin_idx >= f->skin_count) {
        why = "draw.skin 越界或 frame3d.skins 为空";
    } else {
        sk = &f->skins[skin_idx];
        if (!sk->palette) why = "skin.palette 为空";
        else if (sk->joint_count == 0) why = "joint_count=0";
        else if (sk->joint_count > kSkinMaxJoints) why = "joint_count > 256";
    }
    if (why) {
        static bool warned = false;
        if (!warned) {
            warned = true;
            std::print(stderr, "gfx: 蒙皮调色板不可用（{}）→ 该 draw 绑单位 mat4 占位（退回非蒙皮）\n", why);
        }
        return nullptr;
    }
    return sk;
}

/* GPU morph 权重（plans/28 §3.2）：frame3d.morph_weights 按 **draw 下标** 连续 8 float。
 * 只有 morph_weight_count == draw_count 且该网格真有增量 buffer 时才生效；否则视为无 morph
 * （旧调用方零初始化 → 基础网格，与历史像素一致）。 */
static bool frame_morph(const mq_renderer_frame3d* f, size_t di, const MeshGpu* m,
                        const float** out_weights, uint32_t* out_count,
                        uint32_t* out_vertices, bool* out_normals) {
    *out_weights = nullptr; *out_count = 0; *out_vertices = 0; *out_normals = false;
    if (!f || !m || !m->morph || m->morph_targets == 0) return false;
    if (!f->morph_weights || f->morph_weight_count != f->draw_count) return false;
    if (di >= (size_t)f->draw_count) return false;
    *out_weights = f->morph_weights + di * 8u;
    *out_count = m->morph_targets;
    *out_vertices = m->morph_vertices;
    *out_normals = m->morph_normals;
    return true;
}

/* draw 槽位 key：只包含 bind group 依赖的材质贴图句柄 + 蒙皮关节数 + morph buffer
 *（模型矩阵/颜色/权重等只写 uniform）。morph buffer 必须混入：否则跨帧/换场景后会绑到
 * 上一个 draw 的网格增量（同材质不同网格的 morph 会串）。 */
static uint64_t draw_slot_key(const Device* dv, const mq_renderer_pbr_material* mat, uint32_t joints,
                              WGPUBuffer morph, WGPUBuffer inst_buf, uint64_t inst_ver = 0) {
    uint64_t h = 1469598103934665603ull;
    auto mix = [&](uint64_t v) { h ^= v; h *= 1099511628211ull; };
    auto mix_tex = [&](int32_t id) {
        mix((uint32_t)id);
        uint32_t ver = 0;
        if (dv && id >= 0 && (size_t)id < dv->textures.size() && dv->textures[(size_t)id])
            ver = dv->textures[(size_t)id]->version;
        mix(ver);
    };
    mix(mat ? 1u : 0u);
    if (mat) {
        for (int32_t v : mat->textures) mix_tex(v);
        for (int32_t v : mat->textures2) mix_tex(v);
        for (int32_t v : mat->textures3) mix_tex(v);
        for (int32_t v : mat->textures4) mix_tex(v);
        for (int32_t v : mat->textures5) mix_tex(v);
        for (int32_t v : mat->textures6) mix_tex(v);
        for (int32_t v : mat->textures7) mix_tex(v);
    }
    mix(joints);
    mix((uint64_t)(uintptr_t)morph);
    mix((uint64_t)(uintptr_t)inst_buf);
    mix(inst_ver);
    return h;
}

static void trim_draw_slots(std::vector<Device::DrawSlot>& slots, size_t n) {
    for (size_t i = n; i < slots.size(); ++i) Device::releaseSlot(slots[i]);
    if (slots.size() > n) slots.resize(n);
}

/* 取（必要时创建）一个逐 draw 槽位：复用 ub/bind group/skin buffer，只写本帧数据。 */
static Device::DrawSlot& ensure_draw_slot(Device* dv, std::vector<Device::DrawSlot>& slots, size_t idx,
                                          const mq_renderer_pbr_material* mat, const void* uniform,
                                          size_t uniform_size, const mq_renderer_skin* skin,
                                          WGPUBuffer morph_buf, WGPUBuffer inst_buf = nullptr,
                                          uint64_t inst_ver = 0) {
    if (slots.size() <= idx) slots.resize(idx + 1);
    Device::DrawSlot& s = slots[idx];
    const uint32_t joints = skin ? skin->joint_count : 0;
    const uint64_t key = draw_slot_key(dv, mat, joints, morph_buf, inst_buf, inst_ver);
    const bool reuse = s.bg && s.ub && s.key == key &&
                       (!skin || (s.skin && s.skinBytes >= (uint64_t)joints * 64u));
    if (!reuse) {
        Device::releaseSlot(s);
        WGPUBufferDescriptor ubd = WGPU_BUFFER_DESCRIPTOR_INIT;
        ubd.usage = WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst;
        ubd.size = uniform_size;
        s.ub = wgpuDeviceCreateBuffer(dv->device, &ubd);
        if (skin) {
            WGPUBufferDescriptor sbd = WGPU_BUFFER_DESCRIPTOR_INIT;
            sbd.usage = WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst;
            sbd.size = (uint64_t)joints * 64u;
            s.skin = wgpuDeviceCreateBuffer(dv->device, &sbd);
            s.skinBytes = (uint32_t)((uint64_t)joints * 64u);
        }
        WGPUBindGroupEntry e[26] = {};
        fill_material_bind_entries(dv, e, s.ub, uniform_size, mat, s.skin, morph_buf, inst_buf);
        WGPUBindGroupDescriptor bgd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
        bgd.layout = dv->p3dDrawBgl; bgd.entryCount = 26; bgd.entries = e;
        s.bg = wgpuDeviceCreateBindGroup(dv->device, &bgd);
        s.key = key;
    }
    if (s.ub && uniform) wgpuQueueWriteBuffer(dv->queue, s.ub, 0, uniform, uniform_size);
    if (s.skin && skin) wgpuQueueWriteBuffer(dv->queue, s.skin, 0, skin->palette, (size_t)joints * 64u);
    return s;
}

/* 确保 3D GPU Instancing 存储缓冲容量足够（2 倍增长，跨帧复用）。 */
static WGPUBuffer ensure_inst_buffer_3d(Device* dv, WGPUBuffer& buf, uint64_t& cap, uint64_t& ver, size_t count) {
    if (count == 0) return nullptr;
    const uint64_t need = (uint64_t)count * sizeof(Device::InstanceData3D);
    if (!buf || cap < need) {
        if (buf) { wgpuBufferRelease(buf); buf = nullptr; }
        uint64_t next = std::max<uint64_t>(cap ? cap * 2u : 16384u, need);
        next = (next + 255u) & ~255ull;
        WGPUBufferDescriptor bd = WGPU_BUFFER_DESCRIPTOR_INIT;
        bd.usage = WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst;
        bd.size = next;
        buf = wgpuDeviceCreateBuffer(dv->device, &bd);
        cap = buf ? next : 0;
        ++ver;   /* 单调版本号：防止分配器复用刚释放的 WGPUBuffer 地址导致 BindGroup 缓存误命中 */
    }
    return buf;
}

/* 判断一条材质除 base_color / emissive 外的所有共享状态哈希（相同则可合进同一 GPU Instancing 批次）。
 * 逐实例变化量：model(mat4)、base_color(vec4)、emissive(rgb + intensity)。 */
static uint64_t material_batch_key(const Device* dv, const mq_renderer_pbr_material* mat,
                                   int render_mode, bool mirrored, int layout, bool use_wire) {
    uint64_t h = 1469598103934665603ull;
    auto mix = [&](uint64_t v) { h ^= v; h *= 1099511628211ull; };
    auto mix_f = [&](float v) {
        uint32_t u = 0;
        std::memcpy(&u, &v, 4);
        if (u == 0x80000000u) u = 0;
        mix(u);
    };
    mix((uint64_t)(render_mode & 0xF));
    mix(mirrored ? 1u : 0u);
    mix((uint64_t)(layout & 0xF));
    mix(use_wire ? 1u : 0u);
    mix(draw_slot_key(dv, mat, 0, nullptr, nullptr));
    if (!mat) return h;
    mix((uint32_t)mat->shading_model);
    mix((uint32_t)mat->side);
    mix((uint32_t)mat->alpha_mode);
    mix((uint32_t)mat->flags);
    mix((uint32_t)mat->flags2);
    mix((uint32_t)mat->depth_packing);
    mix((uint32_t)mat->toon_steps);
    mix_f(mat->metallic);
    mix_f(mat->roughness);
    mix_f(mat->normal_scale);
    mix_f(mat->normal_scale_y);
    mix_f(mat->occlusion_strength);
    mix_f(mat->alpha_cutoff);
    mix_f(mat->opacity);
    mix_f(mat->clearcoat);
    mix_f(mat->clearcoat_roughness);
    mix_f(mat->clearcoat_normal_scale);
    mix_f(mat->dispersion);
    mix_f(mat->volume_thickness);
    mix_f(mat->specular_intensity);
    mix_f(mat->ior);
    mix_f(mat->shininess);
    mix_f(mat->env_intensity);
    mix_f(mat->sheen);
    mix_f(mat->sheen_roughness);
    mix_f(mat->iridescence);
    mix_f(mat->iridescence_ior);
    mix_f(mat->iridescence_thickness_min);
    mix_f(mat->iridescence_thickness_max);
    mix_f(mat->anisotropy);
    mix_f(mat->anisotropy_rotation);
    mix_f(mat->uv_rotation);
    mix_f(mat->normal_uv_rotation);
    mix_f(mat->diffuse_transmission_factor);
    mix_f(mat->attenuation_distance);
    for (float v : mat->specular) mix_f(v);
    for (float v : mat->sheen_color) mix_f(v);
    for (float v : mat->uv_scale) mix_f(v);
    for (float v : mat->uv_offset) mix_f(v);
    for (float v : mat->normal_uv_scale) mix_f(v);
    for (float v : mat->normal_uv_offset) mix_f(v);
    for (float v : mat->diffuse_transmission_color) mix_f(v);
    for (float v : mat->attenuation_color) mix_f(v);
    for (float v : mat->multiscatter_color) mix_f(v);
    return h;
}

static Device::InstanceData3D make_instance_data(const float model[16], const mq_renderer_pbr_material* mat,
                                                 int render_mode) {
    Device::InstanceData3D inst{};
    std::memcpy(inst.model, model, sizeof inst.model);
    if (mat) {
        inst.base_color[0] = mat->base_color[0];
        inst.base_color[1] = mat->base_color[1];
        inst.base_color[2] = mat->base_color[2];
        inst.base_color[3] = (render_mode == 1 || render_mode == 2) ? 1.0F : mat->base_color[3];
        inst.emissive[0] = mat->emissive[0];
        inst.emissive[1] = mat->emissive[1];
        inst.emissive[2] = mat->emissive[2];
        inst.emissive[3] = mat->emissive_intensity;
    } else {
        inst.base_color[0] = inst.base_color[1] = inst.base_color[2] = inst.base_color[3] = 1.0F;
        inst.emissive[3] = 1.0F;
    }
    return inst;
}

/* 粒子纹理 bind group（group1）：按 (纹理句柄, view, sampler) 缓存。
 * 句柄在 gfx 里只追加不复用；RenderTexture 原位配置会换 view → 旧条目替换而非累积。 */
static WGPUBindGroup part_texture_bg(Device* dv, int32_t tex) {
    if (!dv || !dv->partTexBgl) return nullptr;
    WGPUTextureView view = dv->whiteTexView;
    WGPUSampler sampler = dv->sampler;
    if (tex >= 0 && (size_t)tex < dv->textures.size() && dv->textures[(size_t)tex]) {
        const Texture* t = dv->textures[(size_t)tex];
        if (t->view) view = t->view;
        if (t->sampler) sampler = t->sampler;
    }
    if (!view || !sampler) return nullptr;
    Device::PartBg* slot = nullptr;
    for (auto& e : dv->partBgs) {
        if (e.tex != tex) continue;
        if (e.view == view && e.sampler == sampler) return e.bg;
        if (e.bg) wgpuBindGroupRelease(e.bg);
        e.view = view; e.sampler = sampler; e.bg = nullptr;
        slot = &e;
        break;
    }
    WGPUBindGroupEntry be[2] = {};
    be[0].binding = 0; be[0].textureView = view;
    be[1].binding = 1; be[1].sampler = sampler;
    WGPUBindGroupDescriptor bgd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    bgd.layout = dv->partTexBgl; bgd.entryCount = 2; bgd.entries = be;
    WGPUBindGroup bg = wgpuDeviceCreateBindGroup(dv->device, &bgd);
    if (slot) slot->bg = bg;
    else if (bg) dv->partBgs.push_back(Device::PartBg{ tex, view, sampler, bg });
    return bg;
}

/* M2：3D pass（depth + unlit3d）渲染进 target；2D 覆盖层由调用方随后
 * 用 render_impl(target, clear_first=false) 叠加（保持 2D 像素路径完全不变）。 */
int32_t render_3d_only(Device* dv, WGPUTexture target, WGPUTextureFormat target_format,
                              const mq_renderer_frame3d* f, bool allow_scene_copy) {
    if (!dv || !target || !f) return 1;
    const bool shadow_on = dv->cfg.shadow;
    if (f->view_count == 0 || !f->views) return 0;
    if (f->draw_count > 0 && !f->draws) return 1;     /* 防御：非法帧描述（不做静默降级） */
    trim_draw_slots(dv->shadowDrawSlots, f->draw_count);
    trim_draw_slots(dv->mainDrawSlots, f->draw_count);
    const int render_mode =
        (f->render_mode == 1 || f->render_mode == 2 || f->render_mode == 3) ? f->render_mode : 0;
    if (dv->lastRenderMode != render_mode) {
        dv->lastRenderMode = render_mode;
        if (dv->cfg.render3d_info_one) {
            static const char* const names[4] = { "rendered", "solid", "wireframe", "textured" };
            std::print("gfx: 3D render mode {}\n", names[render_mode]);
        }
    }
    /* MSAA：仅接受 1/4（WebGPU 规范允许的 sampleCount）；创建失败自动回退 1x。
     * 管线按 sampleCount 分两份缓存（rp.multisample.count），所以先定样本数再建管线。 */
    int32_t msaa = (f->msaa_samples == 4) ? 4 : 1;
    for (uint32_t i = 0; i < f->view_count; ++i)
        if (f->views[i].clear_mode >= 2) { msaa = 1; break; }
    ensure_3d_pipelines(dv, target_format, msaa > 1);
    if (!dv->p3dShader || !dv->p3dPl) return 0;      /* shader 剔除：3D 跳过（原因已打印） */
    if (!ensure_depth(dv, f->width, f->height)) return 2;
    if (msaa > 1) {
        static bool logged_msaa = false;
        if (!logged_msaa) {
            logged_msaa = true;
            if (dv->cfg.render3d_info_one)
                std::print(stderr, "gfx: 3D MSAA 4x（{}x{}，pass resolve 到目标）\n", f->width, f->height);
        }
    }
    if (msaa > 1 && !ensure_msaa(dv, f->width, f->height, target_format, msaa)) {
        static bool warned_msaa = false;
        if (!warned_msaa) {
            warned_msaa = true;
            std::print(stderr, "gfx: 4x MSAA 附件创建失败 → 本帧回退 1x（{}x{} fmt={}）\n",
                       f->width, f->height, (int)target_format);
        }
        msaa = 1;
    }
    /* group0 的 binding1/2 分别是 depth 纹理与 comparison sampler：主 pass 无论如何都要能绑一组合法资源
     * （未启用阴影时绑 1×1 dummy depth + comparison sampler，z=0 让 shader 提前返回）。
     * 任一缺失只可能来自 GPU 资源创建失败 → 明确跳过 3D 并打印一次（R19：绝不把 filtering sampler 绑到
     * comparison 槽，那会让整个 bind group 校验失败）。 */
    if (!dv->dummyDepthView || !dv->shadowSampler) {
        static bool warned_shadow_res = false;
        if (!warned_shadow_res) {
            warned_shadow_res = true;
            std::print(stderr, "gfx: 阴影占位深度纹理/比较采样器不可用 → 3D 跳过本帧\n");
        }
        return 3;
    }
    WGPUTextureView view = wgpuTextureCreateView(target, nullptr);
    /* 单帧统一 CommandEncoder：阴影 pass + 所有多视图主 pass + 折射拷贝全部录进同一命令缓冲、
     * 末尾一次 wgpuQueueSubmit；每视图用独立 ViewCamSlot（camBuf + clearBuf）保证互不覆写。 */
    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(dv->device, nullptr);
    std::vector<WGPUTexture> tmp_scene_texs;
    std::vector<WGPUTextureView> tmp_scene_views;
    std::vector<WGPUBindGroup> tmp_bgs;
    if (dv->camViews.size() < f->view_count) dv->camViews.resize(f->view_count);
    /* ---- 光源顺序（R4）：方向光在前、其余在后，各自保持原相对序 ----
     * shader 的阴影固定乘在 lights[0]（30_lighting.wgsl: `if (li == 0)`），而 runtime 的灯序 = 实体 id 序，
     * 不保证方向光最先（例如先创建点光）。这里做一次确定性重排，保证 0 号就是方向光；超过 8 盏按
     * "方向光优先"截断并打印一次告警（shader 的数组上限是 8）。 */
    uint32_t light_order[8] = {};
    uint32_t light_count = 0;
    {
        auto push_lights = [&](bool want_dir) {
            if (!f->lights) return;                        /* 防御：light_count>0 但指针为空 */
            for (uint32_t i = 0; i < f->light_count && light_count < 8; ++i)
                if ((f->lights[i].type == 0) == want_dir) light_order[light_count++] = i;
        };
        push_lights(true);
        push_lights(false);
        if (f->light_count > 8) {
            static bool warned_many_lights = false;
            if (!warned_many_lights) {
                warned_many_lights = true;
                std::print(stderr, "gfx: 光源 {} 盏 > shader 上限 8 → 按「方向光优先」截断（其余忽略）\n",
                           f->light_count);
            }
        }
    }
    /* 光源 0 = 方向光（若无方向光则 has_shadow_light=false → 关闭阴影：light_vp 与 li==0 的约定不成立）。 */
    float ldir[3] = { 0.0F, -1.0F, 0.0F };
    float lcol[3] = { 1.0F, 1.0F, 1.0F };
    bool has_shadow_light = false;
    if (light_count > 0) {
        const mq_renderer_light& L0 = f->lights[light_order[0]];
        if (L0.type == 0) {
            /* render.Light.shadow_mode=Off → 不建 shadow map（光照仍生效）。 */
            has_shadow_light = (L0.flags & 1) != 0;
            ldir[0] = L0.dir[0]; ldir[1] = L0.dir[1]; ldir[2] = L0.dir[2];
            lcol[0] = L0.color[0] * L0.intensity;
            lcol[1] = L0.color[1] * L0.intensity;
            lcol[2] = L0.color[2] * L0.intensity;
        }
    }
    float ll = std::sqrt(ldir[0] * ldir[0] + ldir[1] * ldir[1] + ldir[2] * ldir[2]);
    if (ll < 1e-6F) { ldir[0] = 0.0F; ldir[1] = -1.0F; ldir[2] = 0.0F; ll = 1.0F; }
    ldir[0] /= ll; ldir[1] /= ll; ldir[2] /= ll;

    /* ---- 方向光阴影 / 4 级 CSM 计划（plans/39 + 兼容既有单级阴影拟合）---- */
    const int32_t req_cascades = std::clamp(
        dv->cfg.shadow_cascades > 0 ? dv->cfg.shadow_cascades
                                    : (f->csm.cascade_count > 0 ? f->csm.cascade_count : 1),
        1, 4);
    const int32_t req_res = std::clamp(
        dv->cfg.shadow_res > 0 ? dv->cfg.shadow_res
                               : (f->csm.resolution > 0 ? f->csm.resolution : 1024),
        256, 2048);
    if (render_mode == 0 && shadow_on && has_shadow_light) {
        (void)ensure_shadow_resources(dv, req_res);
    }
    const bool shadow_ready = render_mode == 0 && shadow_on && has_shadow_light && dv->shadowView &&
                              dv->shadowLayerView[0] &&
                              (dv->shadowPipeline[0] || dv->shadowPipeline[1] ||
                               dv->shadowPipeline[2] || dv->shadowPipeline[3]);
    float shadow_vp[16] = {};
    shadow_vp[0] = shadow_vp[5] = shadow_vp[10] = shadow_vp[15] = 1.0F;   /* 未启用：单位矩阵（shader 不会用） */
    float shadow_bias = 0.0012F;
    CsmPlan csm_plan{};
    const bool csm_debug = dv->cfg.csm_debug || (f->csm.debug_vis != 0);
    if (shadow_ready && req_cascades > 1) {
        const float lambda = (f->csm.split_lambda > 0.0F || f->csm.cascade_count > 1)
                                 ? f->csm.split_lambda : 0.65F;
        const float max_d = f->csm.max_distance > 0.0F ? f->csm.max_distance
                                                       : (dv->cfg.shadow_range > 0.0F ? dv->cfg.shadow_range : 80.0F);
        const float blend = f->csm.cascade_blend > 0.0F ? f->csm.cascade_blend : 0.15F;
        const float nbias = f->csm.normal_bias > 0.0F ? f->csm.normal_bias : 0.02F;
        const float fade = f->csm.fade_ratio > 0.0F ? f->csm.fade_ratio : 0.15F;
        csm_plan = compute_csm_plan(f->views[0].view, f->views[0].proj, ldir, req_cascades,
                                    dv->shadowRes, lambda, max_d, blend, nbias, fade, f->csm.bias);
        std::memcpy(shadow_vp, csm_plan.cascades[0].vp, sizeof shadow_vp);
        shadow_bias = csm_plan.cascades[0].bias;
    } else if (shadow_ready) {
        csm_plan.count = 1;
        csm_plan.resolution = dv->shadowRes > 0 ? dv->shadowRes : 1024;
        std::vector<float> corners;                    /* 每个有效 draw 8 个世界点（xyz 紧排） */
        corners.reserve((size_t)f->draw_count * 24u);
        /* plans/36：阴影只拟合**相机附近**的可投影物（长赛道上避免全场景包围盒把车影摊成几像素）。
         * 默认 120 世界单位；MAQUE_SHADOW_RANGE=0 关闭（旧行为 = 全场景）。跳过的是
         * 距离相机 > range 且包围球完全不进入 range 的 draw；蒙皮网格（model=identity）不参与距离过滤。 */
        const float shadow_range = dv->cfg.shadow_range;
        const float* cam_eye = f->views[0].eye;
        for (uint32_t di = 0; di < f->draw_count; ++di) {
            const mq_renderer_draw3d& d = f->draws[di];
            const mq_renderer_draw3d_ext* ext =
                (f->draw_exts && di < f->draw_ext_count) ? &f->draw_exts[di] : nullptr;
            if (ext && (ext->cull_flags & 4)) continue;   /* cast_shadow=Off 不参与拟合 */
            if (d.mesh < 0 || d.mesh >= (int)dv->meshes.size()) continue;
            MeshGpu* m = dv->meshes[(size_t)d.mesh];
            if (!m || !m->vbo || !m->ibo || m->index_count == 0) continue;
            if (shadow_range > 0.0F && d.skin < 0) {
                const float hx = 0.5F * (m->bounds_max[0] - m->bounds_min[0]);
                const float hy = 0.5F * (m->bounds_max[1] - m->bounds_min[1]);
                const float hz = 0.5F * (m->bounds_max[2] - m->bounds_min[2]);
                const float sx = std::sqrt(d.model[0] * d.model[0] + d.model[1] * d.model[1] + d.model[2] * d.model[2]);
                const float sy = std::sqrt(d.model[4] * d.model[4] + d.model[5] * d.model[5] + d.model[6] * d.model[6]);
                const float sz = std::sqrt(d.model[8] * d.model[8] + d.model[9] * d.model[9] + d.model[10] * d.model[10]);
                const float radius = std::sqrt(hx * hx * sx * sx + hy * hy * sy * sy + hz * hz * sz * sz);
                const float dx = d.model[12] - cam_eye[0];
                const float dy = d.model[13] - cam_eye[1];
                const float dz = d.model[14] - cam_eye[2];
                const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
                if (dist - radius > shadow_range) continue;
            }
            for (int ci = 0; ci < 8; ++ci) {
                const float p[3] = { (ci & 1) ? m->bounds_max[0] : m->bounds_min[0],
                                     (ci & 2) ? m->bounds_max[1] : m->bounds_min[1],
                                     (ci & 4) ? m->bounds_max[2] : m->bounds_min[2] };
                corners.push_back(d.model[0] * p[0] + d.model[4] * p[1] + d.model[8] * p[2] + d.model[12]);
                corners.push_back(d.model[1] * p[0] + d.model[5] * p[1] + d.model[9] * p[2] + d.model[13]);
                corners.push_back(d.model[2] * p[0] + d.model[6] * p[1] + d.model[10] * p[2] + d.model[14]);
            }
        }
        /* look_at 的 up：光方向接近 ±Y 时换 X 轴，避免退化 */
        const float up[3] = { (std::fabs(ldir[1]) > 0.99F) ? 1.0F : 0.0F,
                              (std::fabs(ldir[1]) > 0.99F) ? 0.0F : 1.0F, 0.0F };
        float lview[16];
        if (!corners.empty()) {
            float max_r2 = 0.0F;
            for (size_t i = 0; i + 2 < corners.size(); i += 3) {
                const float x = corners[i], y = corners[i + 1], z = corners[i + 2];
                max_r2 = std::max(max_r2, x * x + y * y + z * z);
            }
            /* 视点放在包围球外侧（方向光无位置，只需要一个不产生除零的 look_at 参考点） */
            const float dist = std::max(1.0F, std::sqrt(max_r2) + 1.0F);
            const float eye[3] = { -ldir[0] * dist, -ldir[1] * dist, -ldir[2] * dist };
            const float ctr[3] = { 0.0F, 0.0F, 0.0F };
            mat4_look_at(eye, ctr, up, lview);
            float xmin = 1e30F, xmax = -1e30F, ymin = 1e30F, ymax = -1e30F;
            float znear = -1e30F, zfar = 1e30F;        /* 视空间 z：相机前方为负 → 近 = 较大值，远 = 较小值 */
            for (size_t i = 0; i + 2 < corners.size(); i += 3) {
                const float x = corners[i], y = corners[i + 1], z = corners[i + 2];
                const float vx = lview[0] * x + lview[4] * y + lview[8] * z + lview[12];
                const float vy = lview[1] * x + lview[5] * y + lview[9] * z + lview[13];
                const float vz = lview[2] * x + lview[6] * y + lview[10] * z + lview[14];
                xmin = std::min(xmin, vx); xmax = std::max(xmax, vx);
                ymin = std::min(ymin, vy); ymax = std::max(ymax, vy);
                znear = std::max(znear, vz); zfar = std::min(zfar, vz);
            }
            /* padding：xy 取 2% 尺寸（保证平面/边界片元不会被裁）、z 取范围 2% */
            const float extent = std::max(xmax - xmin, ymax - ymin);
            const float pad_xy = std::max(extent * 0.02F, 1e-4F);
            const float pad_z = std::max((znear - zfar) * 0.02F, 1e-4F);
            const float l = xmin - pad_xy, r = xmax + pad_xy;
            const float b = ymin - pad_xy, t = ymax + pad_xy;
            float zn = znear + pad_z, zf = zfar - pad_z;
            if (zn - zf < 1e-3F) zf = zn - 1e-3F;      /* 退化保护：极扁平场景仍给出稳定的深度范围 */
            float lproj[16];
            mat4_ortho_box(l, r, b, t, zn, zf, lproj);
            mat4_mul(lproj, lview, shadow_vp);
            /* NDC z 常数偏置按"纹素在世界空间的大小 / 深度范围"派生：
             * 1024² 贴图覆盖 max(宽,高) → texel_world = max(r-l, t-b)/1024；乘 1.5 texel 安全边际。
             * 旧值 0.0012 是固定 NDC（= 世界 0.0012*(zf-zn)，随场景尺度失真）→ R2/R15。 */
            const float depth_range = zn - zf;
            const float texel_world = std::max(r - l, t - b) / (float)csm_plan.resolution;
            shadow_bias = std::clamp(texel_world * 1.5F / depth_range, 1e-6F, 0.01F);
            csm_plan.cascades[0].texel_world = texel_world;
            csm_plan.cascades[0].depth_range = depth_range;
        } else {
            /* fallback：旧半径启发式（无 mesh bounds 可用时保持历史行为） */
            float radius = 4.0F;
            for (uint32_t di = 0; di < f->draw_count; ++di) {
                const float* mm = f->draws[di].model;
                const float reach = std::fabs(mm[12]) + std::fabs(mm[13]) + std::fabs(mm[14]) + 2.5F;
                if (reach > radius) radius = reach;
            }
            if (radius > 12.0F) radius = 12.0F;
            const float dist = radius * 2.0F;
            const float ctr[3] = { 0.0F, 0.0F, 0.0F };
            const float eye[3] = { -ldir[0] * dist, -ldir[1] * dist, -ldir[2] * dist };
            float lview2[16], lproj2[16];
            mat4_look_at(eye, ctr, up, lview2);
            mat4_ortho(-dist + radius * 1.5F, -dist - radius * 1.5F, radius * 1.2F, lproj2);
            mat4_mul(lproj2, lview2, shadow_vp);
            shadow_bias = 0.0012F;
        }
        std::memcpy(csm_plan.cascades[0].vp, shadow_vp, sizeof shadow_vp);
        csm_plan.cascades[0].bias = shadow_bias;
        csm_plan.cascades[0].split_far = 1e6F;
        csm_plan.max_distance = 1e6F;
        cull_planes_from_vp(csm_plan.cascades[0].vp, csm_plan.cascades[0].planes);
    }

    /* ---- 3D 粒子实例缓冲（plans/28 §4.5）----
     * 一次性上传本帧全部实例（48B × particle_count）；排序由 runtime 决定（gfx 不改顺序，
     * 保证同一帧多视图看到同一批实例）。每视图 globals（vp/view）各一份 buffer →
     * 多视图下不会互相覆盖（wgpuQueueWriteBuffer 立即生效，命令缓冲里引用同一 buffer）。 */
    const bool particles_ready = render_mode == 0 && f->particles && f->particle_systems &&
                                 f->particle_count > 0 && f->particle_system_count > 0 &&
                                 dv->partShader && dv->partPl;
    if (particles_ready) {
        const uint64_t need = (uint64_t)f->particle_count * sizeof(mq_renderer_particle);
        if (need > dv->partInstCap) {
            if (dv->partInstBuf) { wgpuBufferRelease(dv->partInstBuf); dv->partInstBuf = nullptr; }
            uint64_t cap = 4096;
            while (cap < need) cap <<= 1;
            WGPUBufferDescriptor pbd = WGPU_BUFFER_DESCRIPTOR_INIT;
            pbd.usage = WGPUBufferUsage_Vertex | WGPUBufferUsage_CopyDst;
            pbd.size = cap;
            dv->partInstBuf = wgpuDeviceCreateBuffer(dv->device, &pbd);
            dv->partInstCap = dv->partInstBuf ? cap : 0;
            if (!dv->partInstBuf) {
                static bool warned_part_buf = false;
                if (!warned_part_buf) {
                    warned_part_buf = true;
                    std::print(stderr, "gfx: 粒子实例缓冲创建失败 → 本帧跳过粒子批次\n");
                }
            }
        }
        if (dv->partInstBuf)
            wgpuQueueWriteBuffer(dv->queue, dv->partInstBuf, 0, f->particles, (size_t)need);
        while (dv->partViewBufs.size() < f->view_count) {
            Device::PartGlobals g;
            WGPUBufferDescriptor pbd = WGPU_BUFFER_DESCRIPTOR_INIT;
            pbd.usage = WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst;
            pbd.size = 176;
            g.buf = wgpuDeviceCreateBuffer(dv->device, &pbd);
            if (g.buf) {
                WGPUBindGroupEntry be = WGPU_BIND_GROUP_ENTRY_INIT;
                be.binding = 0; be.buffer = g.buf; be.size = 176;
                WGPUBindGroupDescriptor bgd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
                bgd.layout = dv->partGlobalsBgl; bgd.entryCount = 1; bgd.entries = &be;
                g.bg = wgpuDeviceCreateBindGroup(dv->device, &bgd);
            }
            dv->partViewBufs.push_back(g);
        }
    }

    for (uint32_t vi = 0; vi < f->view_count; ++vi) {
        Device::ViewCamSlot& vcs = dv->camViews[vi];
        const mq_renderer_view3d& v = f->views[vi];
        float viewport[4] = { v.viewport[0], v.viewport[1], v.viewport[2], v.viewport[3] };
        if (viewport[2] <= 0.0F || viewport[3] <= 0.0F) {
            viewport[0] = viewport[1] = 0.0F;
            viewport[2] = (float)f->width; viewport[3] = (float)f->height;
        }
        viewport[0] = std::clamp(viewport[0], 0.0F, (float)f->width);
        viewport[1] = std::clamp(viewport[1], 0.0F, (float)f->height);
        viewport[2] = std::clamp(viewport[2], 0.0F, (float)f->width - viewport[0]);
        viewport[3] = std::clamp(viewport[3], 0.0F, (float)f->height - viewport[1]);
        if (viewport[2] <= 0.0F || viewport[3] <= 0.0F) continue;
        const uint32_t sx = (uint32_t)std::floor(viewport[0]);
        const uint32_t sy = (uint32_t)std::floor(viewport[1]);
        const uint32_t ex = (uint32_t)std::ceil(viewport[0] + viewport[2]);
        const uint32_t ey = (uint32_t)std::ceil(viewport[1] + viewport[3]);
        auto apply_viewport = [&](WGPURenderPassEncoder pass) {
            wgpuRenderPassEncoderSetViewport(pass, viewport[0], viewport[1], viewport[2], viewport[3], 0.0F, 1.0F);
            wgpuRenderPassEncoderSetScissorRect(pass, sx, sy, ex - sx, ey - sy);
        };
        float vp[16];
        mat4_mul(v.proj, v.view, vp);                /* vp = proj * view */
        CullPlane cull_planes[6];
        cull_planes_from_vp(vp, cull_planes);
        /* ---- 多维 CPU Culling（plans/39：Layer → Distance → Sphere+AABB Frustum → Small Feature → Coarse Occluder）---- */
        mq_renderer_cull_stats vstats{};
        vstats.struct_size = (uint32_t)sizeof(vstats);
        vstats.total_draws = f->draw_count;
        vstats.csm_cascades = shadow_ready ? (uint32_t)csm_plan.count : 0u;
        const bool cull_on = dv->cfg.cull;
        const bool do_frustum = cull_on && dv->cfg.cull_frustum;
        const bool do_distance = cull_on && dv->cfg.cull_distance;
        const float small_px = dv->cfg.small_cull_px > 0.0F ? dv->cfg.small_cull_px : f->small_feature_cull_px;
        const bool do_small = cull_on && dv->cfg.cull_small && small_px > 0.0F;
        const bool do_occ = cull_on && dv->cfg.cull_occlusion && (f->occlusion_culling >= 0);
        const bool has_exts = f->draw_exts != nullptr && f->draw_ext_count == f->draw_count;

        /* 预计算非蒙皮 draw 的世界包围体，先光栅化标记为 occluder 的大遮挡体（由近到远） */
        std::vector<WorldBounds> draw_bounds(f->draw_count);
        std::vector<uint8_t> draw_has_bounds(f->draw_count, 0);
        CoarseOccluderZBuffer occ_zbuf;
        occ_zbuf.clear();
        if (do_occ && has_exts) {
            std::vector<std::pair<float, uint32_t>> occ_list;
            for (uint32_t di = 0; di < f->draw_count; ++di) {
                if ((f->draw_exts[di].cull_flags & 1) == 0) continue;
                const mq_renderer_draw3d& d = f->draws[di];
                if (d.skin >= 0 || d.mesh < 0 || (size_t)d.mesh >= dv->meshes.size()) continue;
                MeshGpu* m = dv->meshes[(size_t)d.mesh];
                if (!m || m->morph_targets > 0) continue;
                const WorldBounds wb = compute_world_bounds(m->bounds_min, m->bounds_max, d.model);
                draw_bounds[di] = wb;
                draw_has_bounds[di] = 1;
                if (do_frustum && bounds_outside_frustum(wb, cull_planes)) continue;
                const float dx = wb.center[0] - v.eye[0], dy = wb.center[1] - v.eye[1], dz = wb.center[2] - v.eye[2];
                occ_list.push_back({ dx * dx + dy * dy + dz * dz, di });
            }
            std::sort(occ_list.begin(), occ_list.end(),
                      [](const auto& a, const auto& b) { return a.first < b.first; });
            const size_t max_occ = std::min<size_t>(occ_list.size(), 32u);
            for (size_t oi = 0; oi < max_occ; ++oi)
                occ_zbuf.rasterize_occluder_box(draw_bounds[occ_list[oi].second], vp);
            vstats.occluder_count = occ_zbuf.occluder_count();
        }
        /* ---- 透明/折射拆分准备（plans/19 P1 transmission）----
         * 不透明先画；transmission 近似材质需要采样"位于其背后的不透明场景"做折射近似 →
         * opaque 画完把颜色 copy 成 scene color 纹理，再开第二个 pass 画 blend 列表（screen-space 折射）。
         * 普通离屏目标始终允许；直呈 surface 仅在 capabilities 声明 CopySrc 时允许，否则回退旧 alpha。 */
        std::vector<const mq_renderer_draw3d*> opaque_list, blend_list;
        opaque_list.reserve(f->draw_count);
        blend_list.reserve(f->draw_count);
        for (uint32_t di = 0; di < f->draw_count; ++di) {
            const mq_renderer_draw3d& d = f->draws[di];
            const uint32_t draw_mask = (d.flags & 0x40000000) ? (uint32_t)d.layer : 0xFFFFFFFFu;
            if ((draw_mask & (uint32_t)v.layer_mask) == 0) {
                ++vstats.layer_culled;
                continue;
            }
            const mq_renderer_draw3d_ext* ext = has_exts ? &f->draw_exts[di] : nullptr;
            if (cull_on && d.skin < 0 && d.mesh >= 0 &&
                (size_t)d.mesh < dv->meshes.size() && dv->meshes[(size_t)d.mesh] &&
                dv->meshes[(size_t)d.mesh]->morph_targets == 0) {
                if (!draw_has_bounds[di]) {
                    const MeshGpu* gm = dv->meshes[(size_t)d.mesh];
                    draw_bounds[di] = compute_world_bounds(gm->bounds_min, gm->bounds_max, d.model);
                    draw_has_bounds[di] = 1;
                }
                const WorldBounds& wb = draw_bounds[di];
                /* ① 距离剔除 */
                if (do_distance && ext && ext->max_distance > 0.0F &&
                    bounds_beyond_distance(wb, v.eye, ext->max_distance)) {
                    ++vstats.distance_culled;
                    continue;
                }
                /* ② 两阶段球+AABB 视锥剔除 */
                if (do_frustum && (d.flags & 0x20000000) && bounds_outside_frustum(wb, cull_planes)) {
                    ++vstats.frustum_culled;
                    continue;
                }
                /* ③ 屏幕投影小物体剔除 */
                if (do_small && (d.flags & 0x20000000) &&
                    projected_sphere_diameter_px(wb, v.view, v.proj, viewport[3]) < small_px) {
                    ++vstats.small_culled;
                    continue;
                }
                /* ④ 保守 CPU 遮挡剔除（遮挡体自身不被剔除） */
                const bool is_occ = ext && (ext->cull_flags & 1);
                const bool allow_occ_cull = !ext || (ext->cull_flags & 2);
                if (do_occ && !is_occ && allow_occ_cull && occ_zbuf.occluder_count() > 0 &&
                    occ_zbuf.is_occluded(wb, vp)) {
                    ++vstats.occlusion_culled;
                    continue;
                }
            }
            const mq_renderer_pbr_material* mm =
                (f->materials && d.material >= 0 && (uint32_t)d.material < f->material_count)
                    ? &f->materials[d.material] : nullptr;
            if (mm && mm->alpha_mode == 2) blend_list.push_back(&d);
            else opaque_list.push_back(&d);
            ++vstats.rendered_draws;
        }
        {
            const float ex = v.eye[0], ey = v.eye[1], ez = v.eye[2];
            auto dist2 = [&](const mq_renderer_draw3d* d) {
                const float dx = d->model[12] - ex, dy = d->model[13] - ey, dz = d->model[14] - ez;
                return dx * dx + dy * dy + dz * dz;
            };
            std::stable_sort(blend_list.begin(), blend_list.end(),
                             [&](const mq_renderer_draw3d* a, const mq_renderer_draw3d* b) {
                                 return dist2(a) > dist2(b);
                             });
        }
        bool has_transmission = false;
        for (const mq_renderer_draw3d* d : blend_list) {
            const mq_renderer_pbr_material* mm =
                (f->materials && d->material >= 0 && (uint32_t)d->material < f->material_count)
                    ? &f->materials[d->material] : nullptr;
            if (mm && (mm->flags2 & 0x100000)) { has_transmission = true; break; }
        }
        /* 折射只在「单视图 + 离屏目标 + 至少一个 transmission 材质」时启用（多视图下整目标 copy 语义不成立）。 */
        bool refraction = render_mode == 0 && allow_scene_copy && has_transmission &&
                          f->view_count == 1 && dv->whiteTexView;
        WGPUTexture scene_tex = nullptr;
        WGPUTextureView scene_view = nullptr;
        bool refraction_cached = false;
        if (refraction) {
            if (!dv->cfg.refraction_cache) {
                WGPUTextureDescriptor sctd = WGPU_TEXTURE_DESCRIPTOR_INIT;
                sctd.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
                sctd.dimension = WGPUTextureDimension_2D;
                sctd.size = WGPUExtent3D{ (uint32_t)f->width, (uint32_t)f->height, 1 };
                sctd.format = target_format;
                sctd.mipLevelCount = 1; sctd.sampleCount = 1;
                scene_tex = wgpuDeviceCreateTexture(dv->device, &sctd);
                if (scene_tex) scene_view = wgpuTextureCreateView(scene_tex, nullptr);
                if (!scene_view) {
                    if (scene_tex) { wgpuTextureRelease(scene_tex); scene_tex = nullptr; }
                    refraction = false;
                }
            } else if (!dv->refractionTex || dv->refractionW != f->width ||
                dv->refractionH != f->height || dv->refractionFormat != target_format) {
                /* Rebuild the cached scene-color copy target. Drop camera bind
                 * groups that reference the old view first. */
                for (auto& vc : dv->camViews) {
                    if (vc.camBgAux) {
                        wgpuBindGroupRelease(vc.camBgAux);
                        vc.camBgAux = nullptr;
                    }
                    vc.camBgAuxScene = nullptr;
                    vc.camBgAuxEnv0 = vc.camBgAuxEnv1 = vc.camBgAuxEnv2 = vc.camBgAuxEnv3 = -1;
                    vc.camBgAuxShadow = false;
                }
                if (dv->refractionView) {
                    wgpuTextureViewRelease(dv->refractionView);
                    dv->refractionView = nullptr;
                }
                if (dv->refractionTex) {
                    wgpuTextureRelease(dv->refractionTex);
                    dv->refractionTex = nullptr;
                }
                WGPUTextureDescriptor sctd = WGPU_TEXTURE_DESCRIPTOR_INIT;
                sctd.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
                sctd.dimension = WGPUTextureDimension_2D;
                sctd.size = WGPUExtent3D{ (uint32_t)f->width, (uint32_t)f->height, 1 };
                sctd.format = target_format;
                sctd.mipLevelCount = 1; sctd.sampleCount = 1;
                dv->refractionTex = wgpuDeviceCreateTexture(dv->device, &sctd);
                if (dv->refractionTex)
                    dv->refractionView = wgpuTextureCreateView(dv->refractionTex, nullptr);
                if (!dv->refractionView) {
                    if (dv->refractionTex) {
                        wgpuTextureRelease(dv->refractionTex);
                        dv->refractionTex = nullptr;
                    }
                    dv->refractionW = dv->refractionH = 0;
                    dv->refractionFormat = WGPUTextureFormat_Undefined;
                    refraction = false;
                } else {
                    dv->refractionW = f->width;
                    dv->refractionH = f->height;
                    dv->refractionFormat = target_format;
                }
            }
            if (refraction && dv->cfg.refraction_cache) {
                scene_tex = dv->refractionTex;
                scene_view = dv->refractionView;
                refraction_cached = true;
            }
        }
        static constexpr size_t kCamUniformFloats = 332;
        float cam[kCamUniformFloats] = {};
        std::memcpy(cam, vp, sizeof vp);
        cam[16] = v.eye[0]; cam[17] = v.eye[1]; cam[18] = v.eye[2]; cam[19] = v.exposure;
        cam[20] = ldir[0]; cam[21] = ldir[1]; cam[22] = ldir[2]; cam[23] = 0.0F;
        cam[24] = lcol[0]; cam[25] = lcol[1]; cam[26] = lcol[2]; cam[27] = 0.0F;
        cam[28] = f->env.env_color[0] * f->env.intensity;
        cam[29] = f->env.env_color[1] * f->env.intensity;
        cam[30] = f->env.env_color[2] * f->env.intensity;
        /* ambient.w = 1/像素宽（折射 pass 里 fragCoord→uv 用；旧未用）。 */
        cam[31] = (f->width > 0) ? 1.0F / (float)f->width : 1.0F;
        /* 阴影：light_vp 是按场景 mesh bounds 在光源视空间拟合的正交盒（R2，见循环外），
         * 对每个视图相同（方向光与相机无关）；未启用时为单位阵 + z=0（shader 直接返回 1）。 */
        std::memcpy(cam + 160, shadow_vp, sizeof shadow_vp);
        cam[176] = shadow_bias;
        const float inv_shadow_res = 1.0F / (float)std::max(dv->shadowRes > 0 ? dv->shadowRes : 1024, 256);
        cam[177] = inv_shadow_res;          /* 斜率项用的纹素尺寸（UV 单位） */
        cam[178] = shadow_ready ? 1.0F : 0.0F;
        /* shadow_params.w = 1/像素高（折射 uv 用；旧未用）。 */
        cam[179] = (f->height > 0) ? 1.0F / (float)f->height : 1.0F;
        /* 视矩阵（matcap 用 view-space 法线；plans/19）：camera uniform 尾部 16 floats */
        std::memcpy(cam + 180, v.view, sizeof(float) * 16);
        /* analytic studio IBL（plans/19）：天空/地面色（已乘环境强度）+ 软光箱强度 + 旋转（弧度） */
        cam[196] = f->env.env_sky_color[0] * f->env.intensity;
        cam[197] = f->env.env_sky_color[1] * f->env.intensity;
        cam[198] = f->env.env_sky_color[2] * f->env.intensity;
        cam[199] = f->env.env_highlight;
        cam[200] = f->env.env_ground_color[0] * f->env.intensity;
        cam[201] = f->env.env_ground_color[1] * f->env.intensity;
        cam[202] = f->env.env_ground_color[2] * f->env.intensity;
        cam[203] = f->env.env_rotation;
        /* env_info：x=env_intensity y=has_env_texture z=has_env_irradiance w=预留 */
        cam[204] = f->env.intensity;
        cam[205] = (f->env.env_texture >= 0) ? 1.0F : 0.0F;
        cam[206] = (f->env.env_irradiance_texture >= 0) ? 1.0F : 0.0F;
        /* env_info.w = 1 → transmission 材质走屏幕空间折射（scene color 已绑定）；0 → 旧 alpha 回退。 */
        cam[207] = refraction ? 1.0F : 0.0F;
        /* env4.x = 1 → cubemap env 生效（第 26 轮；shader 走 cube 采样路径） */
        cam[224] = (f->env.env_cubemap >= 0) ? 1.0F : 0.0F;
        /* plans/27 M1-2/M1-3：场景大气（雾 + 色调映射）→ shader Camera.atmos0/atmos1。
         * atmos0 = (fog_mode, fog_near, fog_far, fog_density)；
         * atmos1 = (fog_color.rgb, tone_mapping)。旧调用方零初始化 = 雾关 / tone None。 */
        cam[228] = (float)f->atmosphere.fog_mode;
        cam[229] = f->atmosphere.fog_near;
        cam[230] = f->atmosphere.fog_far;
        cam[231] = f->atmosphere.fog_density;
        cam[232] = f->atmosphere.fog_color[0];
        cam[233] = f->atmosphere.fog_color[1];
        cam[234] = f->atmosphere.fog_color[2];
        cam[235] = (float)f->atmosphere.tone_mapping;
        /* ---- plans/39：4 级 CSM 参数（float 236..303） ---- */
        if (shadow_ready && csm_plan.count > 1) {
            std::memcpy(cam + 236, csm_plan.cascades[1].vp, sizeof(float) * 16);
            if (csm_plan.count > 2) std::memcpy(cam + 252, csm_plan.cascades[2].vp, sizeof(float) * 16);
            if (csm_plan.count > 3) std::memcpy(cam + 268, csm_plan.cascades[3].vp, sizeof(float) * 16);
            for (int ci = 0; ci < 4; ++ci) {
                const int idx = std::min(ci, csm_plan.count - 1);
                cam[284 + ci] = csm_plan.cascades[idx].split_far;
                cam[288 + ci] = csm_plan.cascades[idx].bias;
                cam[292 + ci] = csm_plan.cascades[idx].texel_world;
            }
            cam[296] = (float)csm_plan.count;
            cam[297] = csm_plan.blend_ratio;
            cam[298] = csm_plan.normal_bias;
            cam[299] = csm_debug ? 1.0F : 0.0F;
            cam[300] = csm_plan.max_distance;
            cam[301] = csm_plan.fade_ratio;
            cam[302] = inv_shadow_res;
        } else {
            cam[284] = cam[285] = cam[286] = cam[287] = 1e6F;
            cam[296] = 1.0F;
            cam[299] = csm_debug ? 1.0F : 0.0F;
            cam[300] = 1e6F;
            cam[302] = inv_shadow_res;
        }
        /* ---- plans/39：动态天气参数（float 304..331） ---- */
        if (f->weather.enabled) {
            cam[304] = 1.0F;
            cam[305] = f->weather.time;
            cam[306] = f->weather.time_of_day;
            cam[307] = f->weather.sun_elevation;
            cam[308] = f->weather.sun_dir[0];
            cam[309] = f->weather.sun_dir[1];
            cam[310] = f->weather.sun_dir[2];
            cam[311] = f->weather.procedural_sky ? 1.0F : 0.0F;
            cam[312] = f->weather.cloud_coverage;
            cam[313] = f->weather.cloud_density;
            cam[314] = f->weather.cloud_speed;
            cam[315] = f->weather.cloud_altitude;
            cam[316] = f->weather.wind_dir[0];
            cam[317] = f->weather.wind_dir[1];
            cam[318] = f->weather.wind_speed;
            cam[319] = f->weather.wind_gust;
            cam[320] = f->weather.wetness;
            cam[321] = f->weather.snow_coverage;
            cam[322] = f->weather.lightning_flash;
            cam[323] = f->weather.fog_inscatter;
            cam[324] = f->weather.fog_height;
            cam[325] = f->weather.fog_height_falloff;
            cam[328] = f->weather.sky_tint[0];
            cam[329] = f->weather.sky_tint[1];
            cam[330] = f->weather.sky_tint[2];
        }
        /* inv_vp（208..223）：天空背景全屏 pass 由 NDC 反推世界射线 */
        float inv_vp[16];
        mat4_invert(vp, inv_vp);
        std::memcpy(cam + 208, inv_vp, sizeof inv_vp);
        /* 光照数组（8 盏）：按 light_order 重排后的顺序（方向光在前，保证 0 号是方向光/阴影灯）。
         * 每盏 16 float = pos(4, w=类型) + dir(4) + color(4) + params(4)。 */
        for (uint32_t li = 0; li < 8; ++li) {
            float* dst = cam + 32 + li * 16;
            if (li < light_count) {
                const mq_renderer_light& L = f->lights[light_order[li]];
                dst[0] = L.pos[0]; dst[1] = L.pos[1]; dst[2] = L.pos[2];
                dst[3] = (L.type == 0) ? 1.0F : ((L.type == 1) ? 2.0F : 3.0F);
                dst[4] = L.dir[0]; dst[5] = L.dir[1]; dst[6] = L.dir[2]; dst[7] = 1.0F;
                dst[8] = L.color[0] * L.intensity;
                dst[9] = L.color[1] * L.intensity;
                dst[10] = L.color[2] * L.intensity;
                dst[11] = 1.0F;
                dst[12] = L.range; dst[13] = L.inner_cos; dst[14] = L.outer_cos; dst[15] = 0.0F;
            } else {
                dst[3] = 0.0F;                                   /* w=0 → 未启用 */
            }
        }
        WGPUBufferDescriptor ubd = WGPU_BUFFER_DESCRIPTOR_INIT;
        ubd.usage = WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst;
        ubd.size = sizeof cam;
        if (!vcs.camBuf) vcs.camBuf = wgpuDeviceCreateBuffer(dv->device, &ubd);
        WGPUBuffer cbuf = vcs.camBuf;
        if (cbuf) wgpuQueueWriteBuffer(dv->queue, cbuf, 0, cam, sizeof cam);
        /* 相机 bind group：binding6 = opacity pass 颜色拷贝（scene color）。不透明 pass 与直呈回退绑 1×1 白。 */
        auto make_cam_bg = [&](WGPUTextureView scene_col) {
            const int32_t env0 = f->env.env_texture;
            const int32_t env1 = f->env.env_cubemap;
            const int32_t env2 = f->env.env_irradiance_texture;
            const int32_t env3 = f->env.env_cubemap_irradiance;
            /* Cache both the opaque-pass camera bind group and the refraction
             * pass-B variant. The latter is only cacheable while the scene-color
             * target is the persistent Device::refractionView. */
            const bool is_scene = (scene_col != nullptr && scene_col != dv->whiteTexView);
            const bool cacheable = !is_scene ||
                (dv->refractionView && scene_col == dv->refractionView);
            WGPUBindGroup* cbg = is_scene ? &vcs.camBgAux : &vcs.camBg;
            WGPUTextureView* cbgScene = is_scene ? &vcs.camBgAuxScene : &vcs.camBgScene;
            int32_t* cbgEnv[4] = { is_scene ? &vcs.camBgAuxEnv0 : &vcs.camBgEnv0,
                                   is_scene ? &vcs.camBgAuxEnv1 : &vcs.camBgEnv1,
                                   is_scene ? &vcs.camBgAuxEnv2 : &vcs.camBgEnv2,
                                   is_scene ? &vcs.camBgAuxEnv3 : &vcs.camBgEnv3 };
            bool* cbgShadow = is_scene ? &vcs.camBgAuxShadow : &vcs.camBgShadow;
            if (cacheable && *cbg && *cbgScene == scene_col && *cbgEnv[0] == env0 &&
                *cbgEnv[1] == env1 && *cbgEnv[2] == env2 && *cbgEnv[3] == env3 &&
                *cbgShadow == shadow_ready)
                return *cbg;
            if (cacheable && *cbg) { wgpuBindGroupRelease(*cbg); *cbg = nullptr; }
            WGPUBindGroupEntry cbe[9] = {};
            cbe[0].binding = 0; cbe[0].buffer = cbuf; cbe[0].size = sizeof cam;
            /* 主 pass 采样阴影图；阴影未启用时绑 1×1 dummy depth（z=0 → shader 不采样）。
             * binding2 必须是 Comparison sampler（BGL 如此声明），绝不拿 filtering sampler 兜底（R19）。 */
            cbe[1].binding = 1; cbe[1].textureView = shadow_ready ? dv->shadowView : dv->dummyDepthView;
            cbe[2].binding = 2; cbe[2].sampler = dv->shadowSampler;
            auto tex_entry = [&](uint32_t binding, int32_t id, bool want_sampler) {
                WGPUBindGroupEntry& e = cbe[binding];
                e.binding = binding;
                const bool valid = id >= 0 && (size_t)id < dv->textures.size() && dv->textures[(size_t)id];
                if (want_sampler)
                    e.sampler = (valid && dv->textures[(size_t)id]->sampler)
                                    ? dv->textures[(size_t)id]->sampler : dv->sampler;
                else
                    e.textureView = (valid && dv->textures[(size_t)id]->view)
                                        ? dv->textures[(size_t)id]->view : dv->whiteTexView;
            };
            tex_entry(3, f->env.env_texture, /*want_sampler=*/false);
            /* env sampler：equirect 优先，其次 cube 的 clamp sampler（两者都无 → dv->sampler） */
            tex_entry(4, f->env.env_texture >= 0 ? f->env.env_texture : f->env.env_cubemap, /*want_sampler=*/true);
            tex_entry(5, f->env.env_irradiance_texture, /*want_sampler=*/false);
            auto cube_entry = [&](uint32_t binding, int32_t id) {
                WGPUBindGroupEntry& e = cbe[binding];
                e.binding = binding;
                const bool valid = id >= 0 && (size_t)id < dv->textures.size() && dv->textures[(size_t)id];
                e.textureView = (valid && dv->textures[(size_t)id]->view)
                                    ? dv->textures[(size_t)id]->view : dv->dummyCubeView;
            };
            cube_entry(7, f->env.env_cubemap);
            cube_entry(8, f->env.env_cubemap_irradiance);
            cbe[6].binding = 6;
            cbe[6].textureView = (scene_col != nullptr) ? scene_col : dv->whiteTexView;
            WGPUBindGroupDescriptor cbgd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
            cbgd.layout = dv->p3dCamBgl; cbgd.entryCount = 9; cbgd.entries = cbe;
            WGPUBindGroup bg = wgpuDeviceCreateBindGroup(dv->device, &cbgd);
            if (!cacheable) return bg;
            *cbg = bg;
            *cbgScene = scene_col;
            *cbgEnv[0] = env0; *cbgEnv[1] = env1; *cbgEnv[2] = env2; *cbgEnv[3] = env3;
            *cbgShadow = shadow_ready;
            return bg;
        };
        WGPUBindGroup camBg = make_cam_bg(dv->whiteTexView);
        /* ---- GPU-Driven 3D 草地 Compute Culling（先于阴影和主 pass，两者共用本帧 Indirect Args）---- */
        const float eye_jump2 =
            (v.eye[0] - dv->prevMainEye[0]) * (v.eye[0] - dv->prevMainEye[0]) +
            (v.eye[1] - dv->prevMainEye[1]) * (v.eye[1] - dv->prevMainEye[1]) +
            (v.eye[2] - dv->prevMainEye[2]) * (v.eye[2] - dv->prevMainEye[2]);
        const bool allow_hiz_this_frame = (vi == 0) && allow_scene_copy && dv->hizValid && (eye_jump2 < 225.0F);
        if (render_mode == 0 && f->grass_field_count > 0 && f->grass_fields) {
            prepare_grass_for_view(dv, enc, f, v, vp, cull_planes, allow_hiz_this_frame,
                                   &vstats.grass_chunks_total, &vstats.grass_chunks_visible,
                                   &vstats.grass_blades_total);
        }
        vstats.hiz_active = allow_hiz_this_frame ? 1u : 0u;

        /* ---- 阴影深度 pass（1..4 级 CSM；仅首视图，单 CommandEncoder 统一录制）----
         * 每级联使用独立 shadowCascadeCamBuf[ci]（把本级联 vp 写入 light_vp 槽），
         * group0 绑 dummyDepthView 避免同纹理读写，每 draw 的 shadowDrawSlots 跨级联只上传一次！ */
        if (shadow_ready && vi == 0) {
            GfxProfScope prof_shadow(PROF_3D_SHADOW);
            /* 换了 shadow mesh 且低模没有兼容 submesh 表时，整张低模每级联只投一次（避免同一节点的
             * 多个材质重复画）。去重键 = (shadow mesh, model, skin)：不同节点/变换/蒙皮姿态共用同一
             * 低模时不能互相吞阴影（蒙皮 draw 的 model 恒为 identity，必须靠 skin 调色板区分）。 */
            struct ShadowWholeDrawn {
                int32_t smesh = -1;
                int32_t skin = -1;      /* 蒙皮实体 dr.model=identity，靠 skin 调色板区分不同实体 */
                float model[16] = {};
            };
            std::vector<ShadowWholeDrawn> shadow_whole_drawn;
            const bool shadow_cull = dv->cfg.cull && dv->cfg.cull_shadow && csm_plan.count > 1;
            /* 阴影 Pass 自动 GPU Instancing：同级联内不透明非蒙皮非 morph 的同网格投射体合为单次 DrawIndexed。 */
            struct ShadowInstBatch {
                int32_t smesh = -1;
                WGPURenderPipeline spipe = nullptr;
                IndexRangeList ranges{};
                std::vector<uint32_t> draws;
            };
            std::vector<Device::InstanceData3D> shadow_inst_all;
            std::vector<std::vector<ShadowInstBatch>> shadow_batches_per_c(csm_plan.count);
            std::vector<std::vector<uint32_t>> shadow_single_per_c(csm_plan.count);
            std::vector<std::vector<IndexRangeList>> shadow_single_ranges(csm_plan.count);
            std::vector<std::vector<int32_t>> shadow_single_mesh(csm_plan.count);
            std::vector<std::vector<WGPURenderPipeline>> shadow_single_pipe(csm_plan.count);
            const bool use_shadow_inst = dv->cfg.instancing_3d;
            for (int ci = 0; ci < csm_plan.count; ++ci) {
                if (!dv->shadowLayerView[ci]) continue;
                shadow_whole_drawn.clear();
                std::unordered_map<uint64_t, size_t> sbatch_map;
                for (uint32_t di = 0; di < f->draw_count; ++di) {
                    const mq_renderer_draw3d& d = f->draws[di];
                    const uint32_t draw_mask = (d.flags & 0x40000000) ? (uint32_t)d.layer : 0xFFFFFFFFu;
                    if ((draw_mask & (uint32_t)v.layer_mask) == 0) continue;
                    const mq_renderer_draw3d_ext* ext = has_exts ? &f->draw_exts[di] : nullptr;
                    if (ext && (ext->cull_flags & 4)) continue;
                    const mq_renderer_pbr_material* smat =
                        (f->materials && d.material >= 0 && (uint32_t)d.material < f->material_count)
                            ? &f->materials[d.material] : nullptr;
                    if (smat && smat->shading_model == 9) continue;
                    if (smat && smat->alpha_mode == 2) continue;
                    const int32_t smesh_id = (ext && ext->shadow_mesh >= 0) ? ext->shadow_mesh : d.mesh;
                    if (smesh_id < 0 || smesh_id >= (int)dv->meshes.size()) continue;
                    MeshGpu* m = dv->meshes[(size_t)smesh_id];
                    if (!m || !m->vbo || !m->ibo || m->index_count == 0) continue;
                    IndexRangeList shadow_ranges;
                    bool whole_shadow = false;
                    if (smesh_id == d.mesh || d.submesh_count <= 0) {
                        if (!resolve_draw_index_ranges(m, d.submesh_first, d.submesh_count, &shadow_ranges)) continue;
                    } else {
                        if (d.mesh < 0 || d.mesh >= (int)dv->meshes.size() || !dv->meshes[(size_t)d.mesh])
                            continue;
                        const MeshGpu* main_m = dv->meshes[(size_t)d.mesh];
                        IndexRangeList main_ranges;
                        if (!resolve_draw_index_ranges(main_m, d.submesh_first, d.submesh_count, &main_ranges))
                            continue;
                        const bool submesh_table_matches = main_m->submeshes.size() == m->submeshes.size();
                        if (submesh_table_matches &&
                            resolve_draw_index_ranges(m, d.submesh_first, d.submesh_count, &shadow_ranges)) {
                        } else {
                            whole_shadow = true;
                            shadow_ranges.items[0] = IndexRange{ 0u, m->index_count };
                            shadow_ranges.count = 1;
                        }
                    }
                    if (shadow_cull && d.skin < 0 && m->morph_targets == 0) {
                        if (!draw_has_bounds[di]) {
                            draw_bounds[di] = compute_world_bounds(m->bounds_min, m->bounds_max, d.model);
                            draw_has_bounds[di] = 1;
                        }
                        const WorldBounds& wb = draw_bounds[di];
                        if (bounds_outside_frustum(wb, csm_plan.cascades[ci].planes) ||
                            wb.radius * 2.0F < csm_plan.cascades[ci].texel_world * 1.1F) {
                            ++vstats.shadow_culled;
                            continue;
                        }
                    }
                    const int lay = (m->vertex_layout >= 0 && m->vertex_layout <= 3) ? m->vertex_layout : 0;
                    const bool need_alpha_mask = (smat && smat->alpha_mode == 1);
                    WGPURenderPipeline spipe = (!need_alpha_mask && dv->shadowOpaquePipeline[lay])
                                                   ? dv->shadowOpaquePipeline[lay]
                                                   : dv->shadowPipeline[lay];
                    if (!spipe) continue;
                    if (whole_shadow) {
                        bool seen = false;
                        for (const ShadowWholeDrawn& k : shadow_whole_drawn) {
                            if (k.smesh == smesh_id &&
                                k.skin == d.skin &&
                                std::memcmp(k.model, d.model, sizeof k.model) == 0) {
                                seen = true;
                                break;
                            }
                        }
                        if (seen) continue;
                        ShadowWholeDrawn k;
                        k.smesh = smesh_id;
                        k.skin = d.skin;
                        std::memcpy(k.model, d.model, sizeof k.model);
                        shadow_whole_drawn.push_back(k);
                    }
                    const bool can_inst = use_shadow_inst && !need_alpha_mask && lay < 2 && m->morph_targets == 0;
                    if (can_inst) {
                        uint64_t bk = 1469598103934665603ull;
                        auto mix = [&](uint64_t x) { bk ^= x; bk *= 1099511628211ull; };
                        mix((uint32_t)smesh_id);
                        mix(whole_shadow ? 0xFFFFFFFFu : (uint32_t)d.submesh_first);
                        mix(whole_shadow ? 0u : (uint32_t)d.submesh_count);
                        mix((uint64_t)(uintptr_t)spipe);
                        auto it = sbatch_map.find(bk);
                        if (it == sbatch_map.end()) {
                            size_t bi = shadow_batches_per_c[ci].size();
                            sbatch_map.emplace(bk, bi);
                            ShadowInstBatch b{};
                            b.smesh = smesh_id;
                            b.spipe = spipe;
                            b.ranges = shadow_ranges;
                            b.draws.push_back(di);
                            shadow_batches_per_c[ci].push_back(std::move(b));
                        } else {
                            shadow_batches_per_c[ci][it->second].draws.push_back(di);
                        }
                    } else {
                        shadow_single_per_c[ci].push_back(di);
                        shadow_single_ranges[ci].push_back(shadow_ranges);
                        shadow_single_mesh[ci].push_back(smesh_id);
                        shadow_single_pipe[ci].push_back(spipe);
                    }
                }
            }
            std::vector<std::vector<uint32_t>> shadow_batch_first(csm_plan.count);
            for (int ci = 0; ci < csm_plan.count; ++ci) {
                shadow_batch_first[ci].resize(shadow_batches_per_c[ci].size(), 0);
                for (size_t bi = 0; bi < shadow_batches_per_c[ci].size(); ++bi) {
                    const ShadowInstBatch& b = shadow_batches_per_c[ci][bi];
                    shadow_batch_first[ci][bi] = (uint32_t)shadow_inst_all.size();
                    for (uint32_t di : b.draws) {
                        shadow_inst_all.push_back(make_instance_data(f->draws[di].model, nullptr, 0));
                    }
                }
            }
            WGPUBuffer shadow_ibuf = nullptr;
            if (!shadow_inst_all.empty()) {
                shadow_ibuf = ensure_inst_buffer_3d(dv, dv->shadowInstBuf3d, dv->shadowInstBuf3dCap, dv->shadowInstBuf3dVer, shadow_inst_all.size());
                if (shadow_ibuf) {
                    wgpuQueueWriteBuffer(dv->queue, shadow_ibuf, 0, shadow_inst_all.data(),
                                         shadow_inst_all.size() * sizeof(Device::InstanceData3D));
                }
            }
            size_t shadow_slot_cursor = 0;
            for (int ci = 0; ci < csm_plan.count; ++ci) {
                if (!dv->shadowLayerView[ci]) continue;
                if (!dv->shadowCascadeCamBuf[ci]) {
                    WGPUBufferDescriptor sbd = WGPU_BUFFER_DESCRIPTOR_INIT;
                    sbd.usage = WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst;
                    sbd.size = sizeof cam;
                    dv->shadowCascadeCamBuf[ci] = wgpuDeviceCreateBuffer(dv->device, &sbd);
                }
                if (!dv->shadowCascadeCamBuf[ci]) continue;
                float scam[kCamUniformFloats];
                std::memcpy(scam, cam, sizeof cam);
                std::memcpy(scam + 160, csm_plan.cascades[ci].vp, sizeof(float) * 16);
                wgpuQueueWriteBuffer(dv->queue, dv->shadowCascadeCamBuf[ci], 0, scam, sizeof scam);
                if (!dv->shadowCascadeCamBg[ci]) {
                    WGPUBindGroupEntry sbe[9] = {};
                    sbe[0].binding = 0; sbe[0].buffer = dv->shadowCascadeCamBuf[ci]; sbe[0].size = sizeof scam;
                    sbe[1].binding = 1; sbe[1].textureView = dv->dummyDepthView;
                    sbe[2].binding = 2; sbe[2].sampler = dv->shadowSampler;
                    sbe[3].binding = 3; sbe[3].textureView = dv->whiteTexView;
                    sbe[4].binding = 4; sbe[4].sampler = dv->sampler;
                    sbe[5].binding = 5; sbe[5].textureView = dv->whiteTexView;
                    sbe[6].binding = 6; sbe[6].textureView = dv->whiteTexView;
                    sbe[7].binding = 7; sbe[7].textureView = dv->dummyCubeView;
                    sbe[8].binding = 8; sbe[8].textureView = dv->dummyCubeView;
                    WGPUBindGroupDescriptor sbgd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
                    sbgd.layout = dv->p3dCamBgl; sbgd.entryCount = 9; sbgd.entries = sbe;
                    dv->shadowCascadeCamBg[ci] = wgpuDeviceCreateBindGroup(dv->device, &sbgd);
                }
                WGPUBindGroup sbg = dv->shadowCascadeCamBg[ci];
                if (!sbg) continue;
                WGPURenderPassDepthStencilAttachment sda = WGPU_RENDER_PASS_DEPTH_STENCIL_ATTACHMENT_INIT;
                sda.view = dv->shadowLayerView[ci];
                sda.depthLoadOp = WGPULoadOp_Clear;
                sda.depthStoreOp = WGPUStoreOp_Store;
                sda.depthClearValue = 1.0F;
                WGPURenderPassDescriptor srpd = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
                srpd.depthStencilAttachment = &sda;
                WGPURenderPassEncoder spass = wgpuCommandEncoderBeginRenderPass(enc, &srpd);
                wgpuRenderPassEncoderSetBindGroup(spass, 0, sbg, 0, nullptr);
                if (shadow_ibuf && !shadow_batches_per_c[ci].empty()) {
                    static const float kIdMat[16] = {
                        1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1
                    };
                    float du[kMatUniformFloats] = {};
                    pack_draw_uniform(du, kIdMat, nullptr, nullptr, 0, 0, false);
                    du[83] = 1.0F;   /* scatter.w = 1 -> GPU Instancing */
                    Device::DrawSlot& islot = ensure_draw_slot(
                        dv, dv->shadowDrawSlots, shadow_slot_cursor++, nullptr, du, sizeof du, nullptr, nullptr, shadow_ibuf, dv->shadowInstBuf3dVer);
                    if (islot.bg) {
                        wgpuRenderPassEncoderSetBindGroup(spass, 1, islot.bg, 0, nullptr);
                        WGPURenderPipeline last_pipe = nullptr;
                        for (size_t bi = 0; bi < shadow_batches_per_c[ci].size(); ++bi) {
                            const ShadowInstBatch& b = shadow_batches_per_c[ci][bi];
                            MeshGpu* m = dv->meshes[(size_t)b.smesh];
                            if (b.spipe != last_pipe) {
                                wgpuRenderPassEncoderSetPipeline(spass, b.spipe);
                                last_pipe = b.spipe;
                            }
                            wgpuRenderPassEncoderSetVertexBuffer(spass, 0, m->vbo, 0, WGPU_WHOLE_SIZE);
                            wgpuRenderPassEncoderSetIndexBuffer(spass, m->ibo, WGPUIndexFormat_Uint32, 0, WGPU_WHOLE_SIZE);
                            const uint32_t first_inst = shadow_batch_first[ci][bi];
                            const uint32_t inst_cnt = (uint32_t)b.draws.size();
                            for (uint32_t ri = 0; ri < b.ranges.count; ++ri) {
                                const IndexRange& r = b.ranges.items[ri];
                                wgpuRenderPassEncoderDrawIndexed(spass, r.count, inst_cnt, r.first, 0, first_inst);
                                vstats.shadow_draws += inst_cnt;
                            }
                        }
                    }
                }
                for (size_t si = 0; si < shadow_single_per_c[ci].size(); ++si) {
                    const uint32_t di = shadow_single_per_c[ci][si];
                    const mq_renderer_draw3d& d = f->draws[di];
                    const mq_renderer_pbr_material* smat =
                        (f->materials && d.material >= 0 && (uint32_t)d.material < f->material_count)
                            ? &f->materials[d.material] : nullptr;
                    MeshGpu* m = dv->meshes[(size_t)shadow_single_mesh[ci][si]];
                    const int lay = (m->vertex_layout >= 0 && m->vertex_layout <= 3) ? m->vertex_layout : 0;
                    float du[kMatUniformFloats] = {};
                    const float* mw = nullptr;
                    uint32_t mc = 0, mv = 0;
                    bool mn = false;
                    (void)frame_morph(f, di, m, &mw, &mc, &mv, &mn);
                    pack_draw_uniform(du, d.model, smat, mw, mc, mv, mn);
                    const mq_renderer_skin* sk = (lay >= 2) ? frame_skin(f, d.skin) : nullptr;
                    Device::DrawSlot& slot = ensure_draw_slot(
                        dv, dv->shadowDrawSlots, shadow_slot_cursor++, smat, du, sizeof du, sk, m->morph, nullptr);
                    if (slot.bg) {
                        wgpuRenderPassEncoderSetPipeline(spass, shadow_single_pipe[ci][si]);
                        wgpuRenderPassEncoderSetBindGroup(spass, 1, slot.bg, 0, nullptr);
                        wgpuRenderPassEncoderSetVertexBuffer(spass, 0, m->vbo, 0, WGPU_WHOLE_SIZE);
                        const IndexRangeList& shadow_ranges = shadow_single_ranges[ci][si];
                        for (uint32_t ri = 0; ri < shadow_ranges.count; ++ri) {
                            const IndexRange& r = shadow_ranges.items[ri];
                            wgpuRenderPassEncoderSetIndexBuffer(spass, m->ibo, WGPUIndexFormat_Uint32, 0, WGPU_WHOLE_SIZE);
                            wgpuRenderPassEncoderDrawIndexed(spass, r.count, 1, r.first, 0, 0);
                            ++vstats.shadow_draws;
                        }
                    }
                }
                /* 级联 0：近景 LOD0 草叶向 CSM 投射真实草叶阴影 */
                if (ci == 0 && f->grass_field_count > 0) {
                    draw_grass_shadow(dv, spass, f, v);
                }
                wgpuRenderPassEncoderEnd(spass);
                wgpuRenderPassEncoderRelease(spass);
            }
            if (dv->shadowDrawSlots.size() > shadow_slot_cursor + 64u)
                trim_draw_slots(dv->shadowDrawSlots, shadow_slot_cursor + 32u);
        }
        /* 诊断输出（与 tests/cull_e2e.sh 的 `gfx: culled draws N/M` 正则保持 100% 兼容） */
        const uint32_t main_culled = vstats.distance_culled + vstats.frustum_culled +
                                     vstats.small_culled + vstats.occlusion_culled;
        if ((main_culled > 0 || vstats.shadow_culled > 0) && dv->cfg.cull_info) {
            static uint64_t cull_frame = 0;
            if ((cull_frame++ % 60) == 0)
                std::print("gfx: culled draws {}/{} view={} (frustum={} dist={} small={} occ={} shadow={} csm={} grass_chunks={}/{})\n",
                           main_culled, f->draw_count, vi,
                           vstats.frustum_culled, vstats.distance_culled, vstats.small_culled,
                           vstats.occlusion_culled, vstats.shadow_culled, vstats.csm_cascades,
                           vstats.grass_chunks_visible, vstats.grass_chunks_total);
        }

        WGPURenderPassColorAttachment ca = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
        ca.view = (msaa > 1) ? dv->msaaView : view;
        ca.resolveTarget = (msaa > 1) ? view : nullptr;
        /* 多视图 4x MSAA：仅首视图清空 msaaView，后续视图保留前视图内容，避免整张 resolve 抹黑前视图。 */
        ca.loadOp = (msaa > 1 && vi == 0) ? WGPULoadOp_Clear : WGPULoadOp_Load;
        ca.storeOp = WGPUStoreOp_Store;
        ca.clearValue = WGPUColor{ 0.0, 0.0, 0.0, 1.0 };
        WGPURenderPassDepthStencilAttachment da = WGPU_RENDER_PASS_DEPTH_STENCIL_ATTACHMENT_INIT;
        da.view = (msaa > 1) ? dv->msaaDepthView : dv->depthView;
        da.depthLoadOp = v.clear_mode == 3 ? WGPULoadOp_Load : WGPULoadOp_Clear;
        da.depthStoreOp = WGPUStoreOp_Store;
        da.depthClearValue = 1.0F;
        WGPURenderPassDescriptor rpd = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
        rpd.colorAttachmentCount = 1; rpd.colorAttachments = &ca;
        rpd.depthStencilAttachment = &da;
        /* 一条 draw：材质 uniform/bind group + 按需管线。
         * allow_two_pass = 旧的"玻璃背面→正面"两遍（仅无折射回退路径用；有折射时 transmission 单遍绘制，
         * 由 shader 采样 scene color 得到透过内容）。 */
        /* ---- 主 Pass 不透明物体自动 GPU Instancing 合批 ----
         * 按 (mesh, submesh_first, submesh_count, material_batch_key) 分组；
         * 组内共享管线/贴图/材质参数，逐实例变化量 (model, base_color, emissive) 打入 storage buffer，
         * 1 次 DrawIndexed(index_count, instance_count, ..., first_instance) 渲染整组。 */
        struct MainInstBatch {
            int32_t mesh_id = -1;
            int32_t submesh_first = 0;
            int32_t submesh_count = 0;
            IndexRangeList ranges{};
            const mq_renderer_pbr_material* mat = nullptr;
            WGPURenderPipeline pipe = nullptr;
            uint32_t first_inst = 0;
            std::vector<const mq_renderer_draw3d*> draws;
        };
        std::vector<MainInstBatch> main_batches;
        std::vector<const mq_renderer_draw3d*> opaque_singles;
        std::vector<Device::InstanceData3D> main_inst_data;
        const bool use_main_inst = dv->cfg.instancing_3d;
        if (use_main_inst && !opaque_list.empty()) {
            std::unordered_map<uint64_t, size_t> mbatch_map;
            mbatch_map.reserve(opaque_list.size());
            const bool use_wire = render_mode == 2;
            for (const mq_renderer_draw3d* dpp : opaque_list) {
                const mq_renderer_draw3d& d = *dpp;
                if (d.mesh < 0 || d.mesh >= (int)dv->meshes.size()) continue;
                MeshGpu* m = dv->meshes[(size_t)d.mesh];
                if (!m || !m->vbo || !m->ibo || m->index_count == 0) continue;
                if (use_wire && (!m->wire_ibo || m->wire_index_count == 0)) continue;
                IndexRangeList ranges;
                if (!resolve_draw_index_ranges(m, d.submesh_first, d.submesh_count, &ranges)) continue;
                const int layout = (m->vertex_layout >= 0 && m->vertex_layout <= 3) ? m->vertex_layout : 0;
                const size_t di_idx = (size_t)(dpp - f->draws);
                const float lod_fade = (has_exts && di_idx < f->draw_ext_count) ? f->draw_exts[di_idx].lod_fade : 0.0F;
                if (layout >= 2 || m->morph_targets > 0 || lod_fade != 0.0F) {
                    opaque_singles.push_back(dpp);
                    continue;
                }
                const mq_renderer_pbr_material* mat =
                    (f->materials && d.material >= 0 && (uint32_t)d.material < f->material_count)
                        ? &f->materials[d.material] : nullptr;
                const bool mirrored = mat3_det(d.model) < 0.0F;
                const int model = render_mode == 1 ? 10
                                : render_mode == 2 ? 11
                                : render_mode == 3 ? 2
                                : (mat ? mat->shading_model : 0);
                const int side = render_mode != 0 ? 2 : (mat ? mat->side : 2);
                WGPURenderPipeline pipe =
                    get_material_pipeline(dv, model, /*blend=*/false, side, mirrored, layout, msaa > 1, use_wire);
                if (!pipe) continue;
                uint64_t bk = material_batch_key(dv, mat, render_mode, mirrored, layout, use_wire);
                auto mix = [&](uint64_t x) { bk ^= x; bk *= 1099511628211ull; };
                mix((uint32_t)d.mesh);
                mix((uint32_t)d.submesh_first);
                mix((uint32_t)d.submesh_count);
                auto it = mbatch_map.find(bk);
                if (it == mbatch_map.end()) {
                    size_t bi = main_batches.size();
                    mbatch_map.emplace(bk, bi);
                    MainInstBatch b{};
                    b.mesh_id = d.mesh;
                    b.submesh_first = d.submesh_first;
                    b.submesh_count = d.submesh_count;
                    b.ranges = ranges;
                    b.mat = mat;
                    b.pipe = pipe;
                    b.draws.push_back(dpp);
                    main_batches.push_back(std::move(b));
                } else {
                    main_batches[it->second].draws.push_back(dpp);
                }
            }
            main_inst_data.reserve(opaque_list.size());
            for (MainInstBatch& b : main_batches) {
                if (b.draws.size() <= 1) {
                    opaque_singles.push_back(b.draws[0]);
                    b.draws.clear();
                    continue;
                }
                b.first_inst = (uint32_t)main_inst_data.size();
                for (const mq_renderer_draw3d* dpp : b.draws) {
                    const mq_renderer_pbr_material* dm =
                        (f->materials && dpp->material >= 0 && (uint32_t)dpp->material < f->material_count)
                            ? &f->materials[dpp->material] : nullptr;
                    main_inst_data.push_back(make_instance_data(dpp->model, dm, render_mode));
                }
            }
        } else {
            opaque_singles = opaque_list;
        }
        WGPUBuffer main_ibuf = nullptr;
        if (!main_inst_data.empty()) {
            main_ibuf = ensure_inst_buffer_3d(dv, dv->instBuf3d, dv->instBuf3dCap, dv->instBuf3dVer, main_inst_data.size());
            if (main_ibuf) {
                wgpuQueueWriteBuffer(dv->queue, main_ibuf, 0, main_inst_data.data(),
                                     main_inst_data.size() * sizeof(Device::InstanceData3D));
            }
        }
        uint32_t main_actual_draws = 0;
        size_t main_slot_cursor = 0;
        auto draw_opaque_batched = [&](WGPURenderPassEncoder p) {
            const bool use_wire = render_mode == 2;
            static const float kIdMat[16] = {
                1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1
            };
            WGPURenderPipeline last_pipe = nullptr;
            for (const MainInstBatch& b : main_batches) {
                if (b.draws.empty() || !main_ibuf) continue;
                MeshGpu* m = dv->meshes[(size_t)b.mesh_id];
                float du[kMatUniformFloats] = {};
                pack_draw_uniform(du, kIdMat, b.mat, nullptr, 0, 0, false, 0.0F);
                if (render_mode == 1 || render_mode == 2) du[19] = 1.0F;
                du[83] = 1.0F;   /* scatter.w = 1 -> GPU Instancing 路径 */
                Device::DrawSlot& slot = ensure_draw_slot(
                    dv, dv->mainDrawSlots, main_slot_cursor++, b.mat, du, sizeof du, nullptr, nullptr, main_ibuf, dv->instBuf3dVer);
                if (!slot.bg) continue;
                if (b.pipe != last_pipe) {
                    wgpuRenderPassEncoderSetPipeline(p, b.pipe);
                    last_pipe = b.pipe;
                }
                wgpuRenderPassEncoderSetBindGroup(p, 1, slot.bg, 0, nullptr);
                wgpuRenderPassEncoderSetVertexBuffer(p, 0, m->vbo, 0, WGPU_WHOLE_SIZE);
                wgpuRenderPassEncoderSetIndexBuffer(p, use_wire ? m->wire_ibo : m->ibo,
                                                    WGPUIndexFormat_Uint32, 0, WGPU_WHOLE_SIZE);
                const uint32_t inst_cnt = (uint32_t)b.draws.size();
                for (uint32_t ri = 0; ri < b.ranges.count; ++ri) {
                    const IndexRange& r = b.ranges.items[ri];
                    uint32_t first = r.first;
                    uint32_t count = r.count;
                    if (use_wire) {
                        if (b.submesh_count <= 0) { first = 0; count = m->wire_index_count; }
                        else {
                            first *= 2u; count *= 2u;
                            if ((uint64_t)first + count > m->wire_index_count) continue;
                        }
                    }
                    wgpuRenderPassEncoderDrawIndexed(p, count, inst_cnt, first, 0, b.first_inst);
                    ++main_actual_draws;
                }
            }
        };
        auto draw_one = [&](WGPURenderPassEncoder p, const mq_renderer_draw3d* dpp, bool allow_two_pass) {
            const mq_renderer_draw3d& d = *dpp;
            if (d.mesh < 0 || d.mesh >= (int)dv->meshes.size()) return;
            MeshGpu* m = dv->meshes[(size_t)d.mesh];
            if (!m || !m->vbo || !m->ibo || m->index_count == 0) return;
            IndexRangeList ranges;
            if (!resolve_draw_index_ranges(m, d.submesh_first, d.submesh_count, &ranges)) return;
            const bool use_wire = render_mode == 2;
            if (use_wire && (!m->wire_ibo || m->wire_index_count == 0)) return;
            const mq_renderer_pbr_material* mat =
                (f->materials && d.material >= 0 && (uint32_t)d.material < f->material_count)
                    ? &f->materials[d.material] : nullptr;
            float du[kMatUniformFloats] = {};
            const float* mw = nullptr;
            uint32_t mc = 0, mv = 0;
            bool mn = false;
            const size_t di_idx = (size_t)(dpp - f->draws);
            const float lod_fade = (has_exts && di_idx < f->draw_ext_count) ? f->draw_exts[di_idx].lod_fade : 0.0F;
            (void)frame_morph(f, di_idx, m, &mw, &mc, &mv, &mn);
            pack_draw_uniform(du, d.model, mat, mw, mc, mv, mn, lod_fade);
            if (render_mode == 1 || render_mode == 2)
                du[19] = 1.0F;                 /* solid/wireframe 统一按不透明基色显示；textured 保留贴图 alpha */
            /* 顶点布局由网格决定（0=48B / 1=56B / 2=72B 蒙皮 / 3=80B 蒙皮+布局1），stride 烘焙在管线里。 */
            const int layout = (m->vertex_layout >= 0 && m->vertex_layout <= 3) ? m->vertex_layout : 0;
            /* 蒙皮 draw（布局 2/3）用逐 draw 槽位的调色板 buffer；非蒙皮绑设备级 dummy。 */
            const mq_renderer_skin* sk = (layout >= 2) ? frame_skin(f, d.skin) : nullptr;
            Device::DrawSlot& slot = ensure_draw_slot(
                dv, dv->mainDrawSlots, main_slot_cursor++, mat, du, sizeof du, sk, m->morph, nullptr);
            WGPUBindGroup drawBg = slot.bg;
            if (!drawBg) return;
            const bool keep_material_alpha = render_mode == 0 || render_mode == 3;
            const bool is_blend = keep_material_alpha && mat && mat->alpha_mode == 2;
            const int model = render_mode == 1 ? 10
                            : render_mode == 2 ? 11
                            : render_mode == 3 ? 2
                            : (mat ? mat->shading_model : 0);
            const int side = render_mode != 0 ? 2 : (mat ? mat->side : 2);
            /* 负行列式（镜像缩放）：NDC 绕序翻转，管线用 frontFace=CW 补偿（R9）。 */
            const bool mirrored = mat3_det(d.model) < 0.0F;
            WGPURenderPipeline pipe =
                get_material_pipeline(dv, model, is_blend, side, mirrored, layout, msaa > 1, use_wire);
            /* 玻璃/transmission 近似（无折射回退）：同一网格画两遍（先背面 cull front，再正面 cull back），
             * 让单层玻璃也看到背面层，混合后更接近"有厚度的透明体"。 */
            if (render_mode == 0 && allow_two_pass && is_blend && mat && (mat->flags2 & 0x100000)) {
                WGPURenderPipeline back_pipe =
                    get_material_pipeline(dv, model, is_blend, 1, mirrored, layout, msaa > 1);
                if (back_pipe) {
                    wgpuRenderPassEncoderSetPipeline(p, back_pipe);
                    wgpuRenderPassEncoderSetBindGroup(p, 1, drawBg, 0, nullptr);
                    wgpuRenderPassEncoderSetVertexBuffer(p, 0, m->vbo, 0, WGPU_WHOLE_SIZE);
                    for (uint32_t ri = 0; ri < ranges.count; ++ri) {
                        const IndexRange& r = ranges.items[ri];
                        wgpuRenderPassEncoderSetIndexBuffer(p, m->ibo, WGPUIndexFormat_Uint32, 0, WGPU_WHOLE_SIZE);
                        wgpuRenderPassEncoderDrawIndexed(p, r.count, 1, r.first, 0, 0);
                    }
                }
                WGPURenderPipeline front_pipe =
                    get_material_pipeline(dv, model, is_blend, 0, mirrored, layout, msaa > 1);
                if (front_pipe) pipe = front_pipe;
            }
            if (!pipe) return;
            wgpuRenderPassEncoderSetPipeline(p, pipe);
            wgpuRenderPassEncoderSetBindGroup(p, 1, drawBg, 0, nullptr);
            wgpuRenderPassEncoderSetVertexBuffer(p, 0, m->vbo, 0, WGPU_WHOLE_SIZE);
            for (uint32_t ri = 0; ri < ranges.count; ++ri) {
                const IndexRange& r = ranges.items[ri];
                uint32_t first = r.first;
                uint32_t count = r.count;
                if (use_wire) {
                    if (d.submesh_count <= 0) {
                        /* 旧调用逐字节等价：整网格直接用 wire_index_count（容忍历史非 3 倍 index_count）。 */
                        first = 0;
                        count = m->wire_index_count;
                    } else {
                        /* wire_ibo 按原三角形序每 3 索引展开成 6 条边 → first*2 / count*2（子网格范围均为 3 的倍数）。 */
                        first *= 2u;
                        count *= 2u;
                        if ((uint64_t)first + count > m->wire_index_count) continue;   /* 防御：绝不越界 */
                    }
                }
                wgpuRenderPassEncoderSetIndexBuffer(p, use_wire ? m->wire_ibo : m->ibo,
                                                    WGPUIndexFormat_Uint32, 0, WGPU_WHOLE_SIZE);
                wgpuRenderPassEncoderDrawIndexed(p, count, 1, first, 0, 0);
                ++main_actual_draws;
            }
        };
        auto draw_view_clear = [&](WGPURenderPassEncoder p) {
            if (v.clear_mode > 1) return;
            WGPURenderPipeline pipe = view_clear_pipeline(dv, target_format, true, msaa > 1);
            if (!pipe) return;
            WGPUBufferDescriptor bd = WGPU_BUFFER_DESCRIPTOR_INIT;
            bd.usage = WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst;
            bd.size = 16;
            if (!vcs.clearBuf) vcs.clearBuf = wgpuDeviceCreateBuffer(dv->device, &bd);
            WGPUBuffer ub = vcs.clearBuf;
            if (ub) wgpuQueueWriteBuffer(dv->queue, ub, 0, v.clear_color, 16);
            if (!vcs.clearBg) {
                WGPUBindGroupEntry be = WGPU_BIND_GROUP_ENTRY_INIT;
                be.binding = 0; be.buffer = ub; be.size = 16;
                WGPUBindGroupDescriptor bgd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
                bgd.layout = dv->viewClearBgl; bgd.entryCount = 1; bgd.entries = &be;
                vcs.clearBg = wgpuDeviceCreateBindGroup(dv->device, &bgd);
            }
            if (vcs.clearBg) {
                wgpuRenderPassEncoderSetPipeline(p, pipe);
                wgpuRenderPassEncoderSetBindGroup(p, 0, vcs.clearBg, 0, nullptr);
                wgpuRenderPassEncoderDraw(p, 3, 1, 0, 0);
            }
        };
        /* envmap / 动态天气程序化天空背景：在 opaque 之前画全屏三角形（不写深度；opaque 会覆盖它）。 */
        auto draw_sky = [&](WGPURenderPassEncoder p) {
            const int sky_fi = (dv->p3dFormatIndex >= 0 && dv->p3dFormatIndex < 2) ? dv->p3dFormatIndex : 0;
            const bool proc_sky = f->weather.enabled && f->weather.procedural_sky;
            if (v.clear_mode == 0 && dv->skyPipeline[sky_fi][msaa > 1 ? 1 : 0] &&
                (proc_sky ||
                 (f->env.sky_mode == 3 && f->env.env_texture >= 0) ||
                 (f->env.sky_mode == 2 && f->env.env_cubemap >= 0))) {
                wgpuRenderPassEncoderSetPipeline(p, dv->skyPipeline[sky_fi][msaa > 1 ? 1 : 0]);
                wgpuRenderPassEncoderDraw(p, 3, 1, 0, 0);
            }
        };
        /* 粒子批（plans/28 §4.5）：3D pass 的 blend 列表之后（同一 render pass，深度沿用）。
         * 透明粒子永远叠在透明物体之上、被不透明物体正确遮挡；与透明物体的前后关系固定为
         * "粒子后画"（已知限制，写进 docs/13）。 */
        auto draw_particles = [&](WGPURenderPassEncoder p) {
            if (!particles_ready || vi >= dv->partViewBufs.size()) return;
            Device::PartGlobals& pg = dv->partViewBufs[vi];
            if (!pg.buf || !pg.bg || !dv->partInstBuf) return;
            /* 176B：vp（64B）+ view（64B）+ eye（16B）+ atmos0（16B）+ atmos1（16B）。
             * 每视图一份 buffer（见上）。粒子只做雾 + sRGB（与 Basic unlit 同口径）。 */
            float globals[44] = {};
            std::memcpy(globals, vp, sizeof vp);
            std::memcpy(globals + 16, v.view, sizeof v.view);
            globals[32] = v.eye[0]; globals[33] = v.eye[1]; globals[34] = v.eye[2];
            globals[36] = (float)f->atmosphere.fog_mode;
            globals[37] = f->atmosphere.fog_near;
            globals[38] = f->atmosphere.fog_far;
            globals[39] = f->atmosphere.fog_density;
            globals[40] = f->atmosphere.fog_color[0];
            globals[41] = f->atmosphere.fog_color[1];
            globals[42] = f->atmosphere.fog_color[2];
            globals[43] = (float)f->atmosphere.tone_mapping;
            wgpuQueueWriteBuffer(dv->queue, pg.buf, 0, globals, sizeof globals);
            const int fi2 = (dv->p3dFormatIndex >= 0 && dv->p3dFormatIndex < 2) ? dv->p3dFormatIndex : 0;
            const int mi2 = msaa > 1 ? 1 : 0;
            wgpuRenderPassEncoderSetVertexBuffer(p, 0, dv->partInstBuf, 0, WGPU_WHOLE_SIZE);
            wgpuRenderPassEncoderSetBindGroup(p, 0, pg.bg, 0, nullptr);
            /* 合并相邻且状态相同（texture/blend/facing/layer）且实例区间连续的 systems 为一次 draw；
             * 提取期按实体序生成系统，同材质批次通常相邻（plans/28 §4.5 draw 预算）。 */
            auto system_valid = [&](const mq_renderer_particle_system& s) {
                return s.count > 0 && s.first < f->particle_count &&
                       (uint64_t)s.first + s.count <= f->particle_count &&
                       ((uint32_t)s.layer & (uint32_t)v.layer_mask) != 0;
            };
            uint32_t si = 0;
            while (si < f->particle_system_count) {
                const mq_renderer_particle_system& ps = f->particle_systems[si];
                if (!system_valid(ps)) { ++si; continue; }
                const int blend = (ps.blend == 1) ? 1 : 0;     /* multiply 暂按 alpha */
                const int facing = (ps.facing == 1) ? 1 : 0;
                WGPURenderPipeline pipe = dv->partPipeline[fi2][mi2][blend][facing];
                WGPUBindGroup tbg = pipe ? part_texture_bg(dv, ps.texture) : nullptr;
                if (!pipe || !tbg) { ++si; continue; }
                uint32_t first = ps.first;
                uint32_t count = ps.count;
                uint32_t sj = si + 1;
                while (sj < f->particle_system_count) {
                    const mq_renderer_particle_system& nx = f->particle_systems[sj];
                    if (nx.texture != ps.texture || nx.blend != ps.blend ||
                        nx.facing != ps.facing || nx.layer != ps.layer ||
                        nx.count == 0 || nx.first != first + count)
                        break;
                    if (!system_valid(nx)) break;
                    count += nx.count;
                    ++sj;
                }
                wgpuRenderPassEncoderSetPipeline(p, pipe);
                wgpuRenderPassEncoderSetBindGroup(p, 1, tbg, 0, nullptr);
                wgpuRenderPassEncoderDraw(p, 4, count, 0, first);
                si = sj;
            }
        };
        GfxProfScope prof_main(PROF_3D_MAIN);
        if (!refraction) {
            /* 旧路径：单 pass，opaque → blend（不透明先画；透明按"相机→物体"远→近，不写深度、混合管线）。 */
            WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(enc, &rpd);
            apply_viewport(pass);
            draw_view_clear(pass);
            wgpuRenderPassEncoderSetBindGroup(pass, 0, camBg, 0, nullptr);
            if (!dv->cfg.sky_early_z) draw_sky(pass);
            draw_opaque_batched(pass);
            for (const mq_renderer_draw3d* dpp : opaque_singles) draw_one(pass, dpp, /*allow_two_pass=*/true);
            if (render_mode == 0 && f->grass_field_count > 0) {
                const int gfi = (dv->p3dFormatIndex >= 0 && dv->p3dFormatIndex < 2) ? dv->p3dFormatIndex : 0;
                draw_grass_main(dv, pass, f, v, gfi, msaa > 1);
            }
            /* Fullscreen sky after opaque+grass: early-Z rejects covered pixels,
             * so procedural clouds are only shaded where actually visible. */
            if (dv->cfg.sky_early_z) draw_sky(pass);
            for (const mq_renderer_draw3d* dpp : blend_list) draw_one(pass, dpp, /*allow_two_pass=*/true);
            draw_particles(pass);
            wgpuRenderPassEncoderEnd(pass);
            wgpuRenderPassEncoderRelease(pass);
        } else {
            /* pass A：不透明（clear）→ 拷成 scene color → pass B（load）画 blend/transmission。 */
            WGPURenderPassEncoder passA = wgpuCommandEncoderBeginRenderPass(enc, &rpd);
            apply_viewport(passA);
            draw_view_clear(passA);
            wgpuRenderPassEncoderSetBindGroup(passA, 0, camBg, 0, nullptr);
            if (!dv->cfg.sky_early_z) draw_sky(passA);
            draw_opaque_batched(passA);
            for (const mq_renderer_draw3d* dpp : opaque_singles) draw_one(passA, dpp, /*allow_two_pass=*/true);
            if (render_mode == 0 && f->grass_field_count > 0) {
                const int gfi = (dv->p3dFormatIndex >= 0 && dv->p3dFormatIndex < 2) ? dv->p3dFormatIndex : 0;
                draw_grass_main(dv, passA, f, v, gfi, msaa > 1);
            }
            if (dv->cfg.sky_early_z) draw_sky(passA);   /* still before the scene-color copy */
            wgpuRenderPassEncoderEnd(passA);
            wgpuRenderPassEncoderRelease(passA);
            WGPUTexelCopyTextureInfo csrc = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
            csrc.texture = target; csrc.mipLevel = 0;
            csrc.origin = WGPUOrigin3D{ 0, 0, 0 };
            csrc.aspect = WGPUTextureAspect_All;
            WGPUTexelCopyTextureInfo cdst = csrc;
            cdst.texture = scene_tex;
            WGPUExtent3D csz{ (uint32_t)f->width, (uint32_t)f->height, 1 };
            wgpuCommandEncoderCopyTextureToTexture(enc, &csrc, &cdst, &csz);
            ca.loadOp = WGPULoadOp_Load;
            da.depthLoadOp = WGPULoadOp_Load;
            WGPUBindGroup camBgB = make_cam_bg(scene_view);
            WGPURenderPassEncoder passB = wgpuCommandEncoderBeginRenderPass(enc, &rpd);
            apply_viewport(passB);
            wgpuRenderPassEncoderSetBindGroup(passB, 0, camBgB, 0, nullptr);
            for (const mq_renderer_draw3d* dpp : blend_list) draw_one(passB, dpp, /*allow_two_pass=*/false);
            draw_particles(passB);
            wgpuRenderPassEncoderEnd(passB);
            wgpuRenderPassEncoderRelease(passB);
            if (camBgB && (!refraction_cached || scene_view != dv->refractionView))
                tmp_bgs.push_back(camBgB);
        }
        if (dv->mainDrawSlots.size() > main_slot_cursor + 64u)
            trim_draw_slots(dv->mainDrawSlots, main_slot_cursor + 32u);
        if (vi == 0) {
            vstats.rendered_draws = main_actual_draws;
            dv->last3dStats = vstats;
            prof().shadow_draws += vstats.shadow_draws;
            prof().shadow_culled += vstats.shadow_culled;
            prof().main_draws += vstats.rendered_draws;
        }

        if (scene_view && !refraction_cached) tmp_scene_views.push_back(scene_view);
        if (scene_tex && !refraction_cached) tmp_scene_texs.push_back(scene_tex);

        /* ---- GPU Hi-Z 深度金字塔构建（主视图结束后，供下一帧 Temporal Hi-Z 遮挡剔除）---- */
        if (vi == 0 && allow_scene_copy && f->grass_field_count > 0 && render_mode == 0) {
            WGPUTextureView dview = (msaa > 1) ? dv->msaaDepthView : dv->depthView;
            if (build_hiz_pyramid(dv, enc, f->width, f->height, dview, msaa > 1)) {
                std::memcpy(dv->prevMainVp, vp, sizeof vp);
                std::memcpy(dv->prevMainEye, v.eye, sizeof(float) * 3);
                dv->hizValid = true;
            }
        }
    }
    GfxProfScope prof_submit(PROF_3D_SUBMIT);
    WGPUCommandBuffer cb = wgpuCommandEncoderFinish(enc, nullptr);
    wgpuQueueSubmit(dv->queue, 1, &cb);
    wgpuCommandBufferRelease(cb);
    wgpuCommandEncoderRelease(enc);
    for (auto bg : tmp_bgs) wgpuBindGroupRelease(bg);
    for (auto sv : tmp_scene_views) wgpuTextureViewRelease(sv);
    for (auto st : tmp_scene_texs) wgpuTextureRelease(st);
    wgpuTextureViewRelease(view);
    return 0;
}

/* 3D 层（场景 shader pass → 3D）画进 target；不含 2D 覆盖层。
 * 返回 0 表示成功（没有 3D/passes 时也是 0，只是没画东西）。 */
static int32_t render_3d_layer(Device* dv, WGPUTexture target, WGPUTextureFormat format,
                               const mq_renderer_frame3d* f, bool allow_scene_copy) {
    const bool has3d = f->view_count > 0 && f->views != nullptr;
    const bool has_passes = f->pass_count > 0 && f->passes != nullptr;
    const bool has_graph = f->graph_pass_count > 0 && f->graph_passes != nullptr;
    bool target_initialized = false;
    /* 多通道 shader 图先跑（其中 target<0 的阶段就是背景层），单 pass 全屏 shader 叠加在其上。 */
    if (has_graph) {
        const int32_t grc = render_shader_graphs(dv, target, format, f);
        target_initialized = grc == 0;
        if (grc != 0) {
            static bool warned_graph = false;
            if (!warned_graph) {
                warned_graph = true;
                std::print(stderr, "gfx: 场景 shader 图绘制失败 rc={}（本帧继续渲染其余图层）\n", grc);
            }
        }
    }
    if (has_passes) {
        const int32_t prc = render_shader_passes(dv, target, format, f->width, f->height, f);
        target_initialized = prc == 0;
        if (prc != 0) {
            static bool warned = false;
            if (!warned) {
                warned = true;
                std::print(stderr, "gfx: 场景 shader pass 绘制失败 rc={}（本帧继续渲染其余图层）\n", prc);
            }
        }
    }
    if (has3d) {
        /* A single full-target view with clear_mode<=1 overwrites every pixel
         * inside the 3D pass itself (uniform clear quad, or MSAA clear+resolve).
         * The pre-pass clear_texture would be a second encoder + submit + full
         * screen clear, so skip it for that common case. Partial views, depth/
         * none clear modes and shader-pass backgrounds keep the explicit clear. */
        bool full_target_clear = false;
        if (!target_initialized && dv->cfg.skip_3d_clear &&
            f->view_count == 1 && dv->p3dShader && dv->p3dPl) {
            const mq_renderer_view3d& v0 = f->views[0];
            full_target_clear =
                v0.clear_mode <= 1 &&
                v0.viewport[0] <= 0.5F && v0.viewport[1] <= 0.5F &&
                v0.viewport[2] >= (float)f->width - 0.5F &&
                v0.viewport[3] >= (float)f->height - 0.5F &&
                view_clear_pipeline(dv, format, true, false) != nullptr;
        }
        if (!target_initialized && !full_target_clear) {
            const float black[4] = { 0.0F, 0.0F, 0.0F, 1.0F };
            GfxProfScope prof_clear(PROF_3D_CLEAR);
            if (clear_texture(dv, target, black) != 0) return -2;
        }
        const int32_t rc = render_3d_only(dv, target, format, f, allow_scene_copy);
        if (rc != 0) return rc;
    }
    return 0;
}

/* 场景本体（shader pass → 3D → 2D 覆盖层）画进给定目标；不含后处理。 */
static int32_t render_scene_to_target(Device* dv, WGPUTexture target, WGPUTextureFormat format,
                                      const mq_renderer_frame3d* f, bool allow_scene_copy) {
    const bool has3d = f->view_count > 0 && f->views != nullptr;
    const bool has_passes = (f->pass_count > 0 && f->passes != nullptr) ||
                            (f->graph_pass_count > 0 && f->graph_passes != nullptr);
    int32_t rc;
    {
        GfxProfScope prof_3d(PROF_LAYER_3D);
        rc = render_3d_layer(dv, target, format, f, allow_scene_copy);
    }
    if (rc != 0) return rc;
    GfxProfScope prof_2d(PROF_LAYER_2D);
    return render_2d_layer(dv, target, format, f, !(has3d || has_passes));
}

/* 把统一 frame3d（也可只有 2D）画进调用方给定的颜色目标；不回读、不 present。
 * queue submit 的先后顺序就是 RenderTexture 生产者→消费者的可见性顺序。
 * allow_post=false：RenderTexture（场景相机离屏纹理）不参与整帧后处理 —— 后处理是**主输出**阶段
 * 的效果，把它叠到每张相机纹理上会让同帧采样链出现"效果被采样两次"。
 *
 * 后处理的作用范围（frame3d.post.include_2d）：
 *   · 0（默认）= **只作用于 3D 层**（shader pass + 3D + 天空）：3D 先画进中间目标 → post → 目标，
 *     再把 2D/UI 原样叠在 post 结果之上（UI 颜色/清晰度不受后处理影响）；纯 2D 场景不跑 post。
 *   · 1 = 整帧（3D + 2D/UI 一起）后处理。 */
static int32_t render_frame_to_target(Device* dv, WGPUTexture target, WGPUTextureFormat format,
                                      const mq_renderer_frame3d* f, bool allow_scene_copy = true,
                                      bool allow_post = true) {
    if (!dv || !target || !f || f->width <= 0 || f->height <= 0) return -1;
    if (!allow_post || f->post.enabled == 0)
        return render_scene_to_target(dv, target, format, f, allow_scene_copy);
    const bool has3d = f->view_count > 0 && f->views != nullptr;
    const bool has_passes = (f->pass_count > 0 && f->passes != nullptr) ||
                            (f->graph_pass_count > 0 && f->graph_passes != nullptr);
    const bool include_2d = f->post.include_2d != 0;
    /* 默认只处理 3D 层：没有 3D 层（纯 2D 场景）→ 后处理无作用对象，直接走原路径（零成本）。 */
    if (!has3d && !has_passes && !include_2d)
        return render_scene_to_target(dv, target, format, f, allow_scene_copy);
    if (!ensure_post_resources(dv) || !ensure_post_source(dv, f->width, f->height)) {
        /* 后处理不可用（shader 被剔除/OOM）→ 明确回退到无后处理画面，而不是黑屏。 */
        if (!dv->postWarned) {
            dv->postWarned = 1;
            std::print(stderr, "gfx: PostEffect 资源创建失败 → 本帧回退无后处理\n");
        }
        return render_scene_to_target(dv, target, format, f, allow_scene_copy);
    }
    /* 中间目标一定支持 CopySrc → transmission 的 scene-color 拷贝总能开启。 */
    int32_t rc;
    if (include_2d) {
        rc = render_scene_to_target(dv, dv->postSrcTex, WGPUTextureFormat_RGBA8Unorm, f, true);
    } else {
        rc = render_3d_layer(dv, dv->postSrcTex, WGPUTextureFormat_RGBA8Unorm, f, true);
    }
    if (rc != 0) return rc;
    rc = apply_post(dv, target, format, f->post, f->width, f->height);
    if (rc != 0) return rc;
    if (include_2d) return 0;
    /* 2D/UI 叠在 post 结果之上：不清屏（保留后处理后的 3D 层）。 */
    return render_2d_layer(dv, target, format, f, false);
}

/* 一帧：out 非空 → 离屏回读（--shot/CI）；空 → 直接呈现。 */
int32_t r_render_frame3d(void* self, const mq_renderer_frame3d* f) {
    GfxProfFrame prof_frame;
    GfxProfScope prof_frame_scope(PROF_FRAME3D);
    auto* dv = (Device*)self;
    if (!dv || !f) return -1;
    if (f->width <= 0 || f->height <= 0) return -2;
    if (f->out) {
        WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
        td.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_CopySrc |
                   WGPUTextureUsage_TextureBinding;
        td.dimension = WGPUTextureDimension_2D;
        td.size = WGPUExtent3D{ (uint32_t)f->width, (uint32_t)f->height, 1 };
        td.format = WGPUTextureFormat_RGBA8Unorm;
        td.mipLevelCount = 1; td.sampleCount = 1;
        WGPUTexture ctex = wgpuDeviceCreateTexture(dv->device, &td);
        if (!ctex) return -5;
        const int32_t rc = render_frame_to_target(dv, ctex, WGPUTextureFormat_RGBA8Unorm, f);
        int32_t out_rc = rc == 0
            ? readback_rgba8(dv, ctex, f->width, f->height, f->out, f->out_size) : -6;
        if (out_rc == 0 && f->present_after_readback && dv->surface) {
            WGPUTextureView source_view = wgpuTextureCreateView(ctex, nullptr);
            out_rc = source_view ? blit_to_surface(dv, f, source_view) : -5;
            if (source_view) wgpuTextureViewRelease(source_view);
        }
        wgpuTextureRelease(ctex);
        return out_rc;
    }
    if (!dv->surface) return -3;
    const bool full_surface =
        f->width == dv->surfaceWidth && f->height == dv->surfaceHeight &&
        (f->present_w <= 0 ||
         (f->present_x == 0 && f->present_y == 0 &&
          f->present_w == dv->surfaceWidth && f->present_h == dv->surfaceHeight));
    if (full_surface) {
        const int32_t acquire_rc = acquire_surface(dv);
        if (acquire_rc != 0) return acquire_rc;
        /* surface 只有声明 CopySrc 时才能作为 transmission 的 scene-color copy 源。 */
        const int32_t rc = render_frame_to_target(dv, dv->surfaceTex, dv->surfaceFormat, f,
                                                  dv->surfaceCopySrc);
        if (rc != 0) {
            wgpuTextureRelease(dv->surfaceTex);
            dv->surfaceTex = nullptr;
            return rc;
        }
        capture_surface(dv, dv->surfaceWidth, dv->surfaceHeight);
        if (dv->cfg.render3d_info_one) {
            static bool logged_direct = false;
            if (!logged_direct) {
                logged_direct = true;
                std::print("gfx: present path direct-to-surface {}x{} (blit=0)\n",
                           f->width, f->height);
            }
        }
        return 0;
    }

    /* 输出倍率 != 1（或调用方显式给子矩形）时才被动引入中间目标与缩放 blit。 */
    if (!ensure_blit_target(dv, f->width, f->height)) return -3;
    ensure_2d_pipelines(dv, WGPUTextureFormat_RGBA8Unorm);
    const int32_t rc = render_frame_to_target(dv, dv->blitTex, WGPUTextureFormat_RGBA8Unorm, f);
    if (rc != 0) {
#if defined(__ANDROID__)
        __android_log_print(ANDROID_LOG_ERROR, "maque-gfx", "offscreen render failed rc=%d", rc);
#endif
        return rc;
    }
    if (dv->cfg.render3d_info_one) {
        static bool logged_blit = false;
        if (!logged_blit) {
            logged_blit = true;
            std::print("gfx: present path scaled {}x{} -> {}x{} (blit=1)\n",
                       f->width, f->height, dv->surfaceWidth, dv->surfaceHeight);
        }
    }
    return blit_to_surface(dv, f, dv->blitView);
}

/* 持久 RenderTexture 成帧。直接反馈（目标同时出现在 sampled 槽）在后端再做一层防护：
 * 2D/mesh 自引用批次剔除；PBR/env 自引用槽替换为缺省纹理。跨目标依赖顺序由 runtime 校验。 */
int32_t r_render_to_texture(void* self, int32_t id, const mq_renderer_frame3d* f) {
    auto* dv = (Device*)self;
    if (!dv || !f || id < 0 || id >= (int32_t)dv->textures.size()) return -1;
    Texture* target = dv->textures[(size_t)id];
    if (!target || !target->render_target || !target->tex) return -2;
    if (f->width != target->width || f->height != target->height || f->out) return -3;

    mq_renderer_frame3d safe = *f;
    std::vector<mq_renderer_item> items;
    if (f->items && f->item_count) {
        items.reserve(f->item_count);
        for (uint32_t i = 0; i < f->item_count; ++i)
            if (f->items[i].texture != id) items.push_back(f->items[i]);
        safe.items = items.data();
        safe.item_count = (uint32_t)items.size();
    }
    std::vector<mq_renderer_mesh> meshes;
    if (f->meshes && f->mesh_count) {
        meshes.reserve(f->mesh_count);
        for (uint32_t i = 0; i < f->mesh_count; ++i)
            if (f->meshes[i].texture != id) meshes.push_back(f->meshes[i]);
        safe.meshes = meshes.data();
        safe.mesh_count = (uint32_t)meshes.size();
    }
    std::vector<mq_renderer_pbr_material> materials;
    if (f->materials && f->material_count) {
        materials.assign(f->materials, f->materials + f->material_count);
        for (auto& m : materials) {
            auto clear_slots = [&](int32_t* slots, int n) {
                for (int i = 0; i < n; ++i) if (slots[i] == id) slots[i] = -1;
            };
            clear_slots(m.textures, 5);
            clear_slots(m.textures2, 3);
            clear_slots(m.textures3, 7);
            clear_slots(m.textures4, 2);
            clear_slots(m.textures5, 1);
            clear_slots(m.textures6, 2);
            clear_slots(m.textures7, 1);
        }
        safe.materials = materials.data();
    }
    if (safe.env.sky_texture == id) safe.env.sky_texture = -1;
    if (safe.env.env_texture == id) safe.env.env_texture = -1;
    if (safe.env.env_irradiance_texture == id) safe.env.env_irradiance_texture = -1;
    if (safe.env.env_cubemap == id) safe.env.env_cubemap = -1;
    if (safe.env.env_cubemap_irradiance == id) safe.env.env_cubemap_irradiance = -1;
    /* RenderTexture = 场景相机离屏纹理：不叠整帧后处理（见 render_frame_to_target 说明）。 */
    return render_frame_to_target(dv, target->tex, target->format, &safe, true, false);
}

int32_t r_read_texture(void* self, int32_t id, uint8_t* out, uint32_t out_size) {
    auto* dv = (Device*)self;
    if (!dv || !out || id < 0 || id >= (int32_t)dv->textures.size()) return -1;
    Texture* t = dv->textures[(size_t)id];
    if (!t || !t->render_target || t->format != WGPUTextureFormat_RGBA8Unorm) return -2;
    const uint64_t needed = (uint64_t)t->width * (uint64_t)t->height * 4u;
    if (needed > out_size) return -3;
    return readback_rgba8(dv, t->tex, t->width, t->height, out, out_size);
}

int32_t r_last_3d_stats(void* self, mq_renderer_cull_stats* out) {
    auto* dv = (Device*)self;
    if (!dv || !out) return -1;
    const uint32_t req = out->struct_size ? out->struct_size : (uint32_t)sizeof(*out);
    const size_t n = std::min<size_t>(req, sizeof(dv->last3dStats));
    std::memcpy(out, &dv->last3dStats, n);
    out->struct_size = (uint32_t)sizeof(dv->last3dStats);
    return 0;
}

}  // namespace maque::gfx
