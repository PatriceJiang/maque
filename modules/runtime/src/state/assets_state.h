/* 3D 资产与 glTF 运行时缓存状态：程序化图元键、外部粒子场、网格统计/包围盒、glTF GPU 模型与实体动画状态。 */
#pragma once

#include <tuple>
#include "../runtime_scene.h"

namespace maque::rt {

/* plans/27 M1-1：程序化图元（render.MeshRenderer.geometry）缓存键。 */
struct PrimitiveKey {
    int32_t kind = 0;
    float size[3] = { 1.2F, 1.2F, 1.2F };
    float seg[3] = { 32.0F, 16.0F, 8.0F };
    bool operator<(const PrimitiveKey& o) const {
        return std::tie(kind, size[0], size[1], size[2], seg[0], seg[1], seg[2]) <
               std::tie(o.kind, o.size[0], o.size[1], o.size[2], o.seg[0], o.seg[1], o.seg[2]);
    }
};

/* 外部驱动的粒子场（render.ParticleField3D）：脚本每帧 upload 的 12×f32/粒子缓冲。 */
struct ParticleField {
    std::vector<float> data;
    uint32_t count = 0;
    bool dirty = true;
};

struct MeshStats { uint32_t vertex_count = 0, index_count = 0; };

/* 3D 拾取用的网格本地包围盒（.mesh.json 的 bounds；glTF 在 GltfGpuModel::Prim 里自带）。 */
struct MeshBounds {
    float min[3] = { 0.0F, 0.0F, 0.0F };
    float max[3] = { 0.0F, 0.0F, 0.0F };
};

/* 批量上传网格（host.mesh_upload_batch，docs/41）的一个子网格范围：
 * first_index/index_count 相对本网格索引切片；material 是本 UploadedMesh::materials 下标，
 * -1 = 回退节点的 asset.PbrMaterial。 */
struct UploadedSubmesh {
    uint32_t first_index = 0;
    uint32_t index_count = 0;
    int32_t material = -1;
};

/* 运行时上传网格（host.mesh_upload / mesh_upload_batch）：JS 句柄 → GPU 网格 + 本地 AABB + 统计。
 * 句柄单调递增（next_uploaded_mesh），随 clear_asset_caches 一起销毁/清空，
 * 因此场景重载后旧 "runtime://<handle>" 不会被新上传的网格别名。
 * 批量上传的每个 mesh 各占 1 个句柄，并携带子网格表 + 本网格本地材质表（只含被引用的批次材质，
 * 已 remap 下标；材质里的纹理 id 由 tex_cache 统一持有/销毁）；旧单网格上传保持 submeshes/materials 为空。 */
struct UploadedMesh {
    int32_t mesh = -1;              /* gfx create_mesh 返回的网格句柄 */
    int32_t handle = -1;            /* JS 运行时句柄（"runtime://<handle>" 的 handle） */
    int32_t vertex_layout = 0;      /* 0..3（docs/41：48/56/72/80B 布局） */
    uint32_t vertex_stride = 48;    /* 由 vertex_layout 推导 */
    uint32_t max_joint = 0;         /* 布局 2/3：本网格 joints u16 的最大值（用于蒙皮校验/调色板） */
    MeshBounds bounds;
    MeshStats stats;
    uint64_t bytes = 0;             /* 顶点 + 索引 + morph 原始字节（每场景总量上限用） */
    std::vector<UploadedSubmesh> submeshes;              /* 空 = 旧单网格路径（整网格节点材质） */
    std::vector<mq_renderer_pbr_material> materials;     /* 本网格本地材质（submesh.material 下标指向这里） */
};

/* 运行时 glTF/GLB 直接加载产物（plans/23/24）：装配期解析一次并上传，模拟帧内只读缓存。 */
struct GltfGpuModel {
    bool failed = false;
    struct Node {
        int parent = -1;
        float t[3] = { 0.0F, 0.0F, 0.0F };
        float r[4] = { 0.0F, 0.0F, 0.0F, 1.0F };
        float s[3] = { 1.0F, 1.0F, 1.0F };
        bool has_matrix = false;
        float m[16] = { 1.0F, 0.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F,
                        0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 0.0F, 0.0F, 1.0F };
    };
    struct Skin {
        std::vector<int> joints;
        std::vector<float> inverse_bind;
    };
    struct AnimChannel {
        int node = -1;
        int path = 0;        /* 0=translation 1=rotation 2=scale 3=weights 4=pointer */
        int interp = 1;      /* 0=STEP 1=LINEAR 2=CUBICSPLINE */
        int comps = 0;
        int pointer_material = -1;
        int pointer_field = 0;
        std::vector<float> times;
        std::vector<float> values;
    };
    struct Anim {
        std::string name;
        float duration = 0.0F;
        std::vector<AnimChannel> channels;
    };
    struct Light {
        int node = -1;
        int type = 0;
        float color[3] = { 1.0F, 1.0F, 1.0F };
        float intensity = 1.0F;
        float range = 0.0F;
        float inner_cos = 1.0F;
        float outer_cos = 0.0F;
    };
    struct Camera {
        int node = -1;
        bool perspective = true;
        float yfov = 0.6F;
        float znear = 0.1F;
        float zfar = 1000.0F;
    };
    struct MorphTarget {
        std::vector<float> positions;
        std::vector<float> normals;
    };
    struct Prim {
        int32_t mesh = -1;
        int32_t material = -1;
        int32_t node = -1;
        int32_t skin = -1;
        int layout = 0;               /* 0/1 (无蒙皮) 或 2/3 (蒙皮) */
        uint32_t vertex_count = 0;
        uint32_t stride = 0;
        float bounds_min[3] = { 0.0F, 0.0F, 0.0F };   /* 网格本地包围盒（拾取/阴影/诊断） */
        float bounds_max[3] = { 0.0F, 0.0F, 0.0F };
        std::vector<uint8_t> base;    /* 打包后的基础顶点（morph 重算起点；无 morph 时为空） */
        std::vector<MorphTarget> morph_targets;
        std::vector<float> default_weights;
        std::vector<float> applied_weights;
        std::vector<int32_t> variant_materials; /* KHR_materials_variants 变体 → 材质 */
        int32_t morph_owner = -1;     /* 共享网格：首个驱动 morph 的实体 */
        bool warned_shared = false;
        bool warned_update = false;
        bool gpu_morph = false;
        bool gpu_normals = false;
    };
    std::vector<Prim> prims;
    std::vector<mq_renderer_pbr_material> mats;
    std::vector<int32_t> textures;              /* 本模型上传的纹理（clear 时销毁） */
    std::vector<Node> nodes;
    std::vector<int> order;                     /* 父先子 */
    std::vector<Skin> skins;
    std::vector<Anim> anims;
    std::vector<Light> lights;
    std::vector<Camera> cameras;
    std::vector<std::string> variants;
    float radius = 1.0F;                        /* 模型包围球半径（灯光观感归一化用） */
};

/* 每个实体的 glTF 动画状态（按实体隔离，同模型多实例各自播放）。 */
struct GltfEntityState {
    std::string path;
    int clip = 0;
    float time = 0.0F;
    float duration = 0.0F;
    bool inited = false;
    bool warned_clip = false;
    std::vector<float> node_local;                  /* 10 / 节点：t3 r4 s3 */
    std::vector<uint8_t> node_animated;             /* 该节点本帧是否被动画覆盖 */
    std::vector<float> node_world;                  /* 16 / 节点 */
    std::vector<std::vector<float>> node_weights;   /* weights 通道：每个节点的 morph 权重 */
    std::vector<std::vector<float>> palettes;       /* 每个 skin 一份 palette */
    std::vector<std::vector<float>> morph_weights;  /* 每个 primitive 的当前权重 */
    std::vector<mq_renderer_pbr_material> mats;     /* KHR_animation_pointer 实体级材质副本 */
    bool logged = false;
};

}  // namespace maque::rt
