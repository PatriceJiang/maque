/* MQM v1 模型资产的数据契约（纯 CPU，不依赖 Engine/渲染器）。
 *
 * .mqm 编译结果 = 材质表 + 分组树 + 按 (group, material) 合并的网格桶。
 * 顶点为 Y-up、米制、48B 运行时布局（pos3|normal3|tangent4|uv2），可直接交给
 * Engine::upload_runtime_mesh；桶几何已减去所属分组枢轴，渲染叶节点本地变换恒为 identity，
 * 这样脚本旋转分组节点时就是绕枢轴转动。
 *
 * 详见 docs/40-运行时模型DSL.md。 */
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace maque::rt::mdl {

inline constexpr int kMqmVersion = 1;
inline constexpr float kDefaultSmoothAngle = 35.0F;

/* PBR 材质（调色板条目）。颜色/自发光已从 DSL 的 sRGB 转成线性；
 * 贴图字段保留 DSL 中的原始引用，由运行时结合 ModelAsset::base_dir 解析成 VFS 路径。 */
struct Material {
    std::string name;
    float base_color[4] = { 1.0F, 1.0F, 1.0F, 1.0F };   /* linear RGBA */
    float metallic = 0.0F;
    float roughness = 0.5F;
    float emissive[3] = { 0.0F, 0.0F, 0.0F };          /* linear */
    float emissive_intensity = 1.0F;
    int32_t alpha_mode = 0;                             /* 0=Opaque 1=Mask 2=Blend */
    float alpha_cutoff = 0.5F;
    bool double_sided = false;
    int32_t side = 0;                                   /* 0=Front 1=Back 2=Double */
    int32_t shading_model = 0;                          /* 0=Standard 1=Physical 2=Basic ... */
    float clearcoat = 0.0F;
    float clearcoat_roughness = 0.03F;
    float transmission_factor = 0.0F;
    float ior = 1.5F;
    float env_intensity = 1.0F;
    float normal_scale = 1.0F;
    float occlusion_strength = 1.0F;
    float uv_scale[2] = { 1.0F, 1.0F };
    float uv_offset[2] = { 0.0F, 0.0F };
    std::string base_color_texture;
    std::string metallic_roughness_texture;
    std::string normal_texture;
    std::string occlusion_texture;
    std::string emissive_texture;
    std::string matcap_texture;
    bool defined = false;                               /* 调色板内部状态：是否已由 mat() 定义 */
};

/* 分组节点（模型空间枢轴，单位米）。parent 为空 = 根；local_position = pivot - 父 pivot。 */
struct Group {
    std::string path;               /* "yaw/barrel" */
    std::string parent;             /* "yaw"；顶层为空 */
    std::string name;               /* "barrel" */
    float pivot[3] = { 0.0F, 0.0F, 0.0F };
    float local_position[3] = { 0.0F, 0.0F, 0.0F };
};

/* 一个可渲染网格桶 = 一个叶实体（一个 MeshRenderer + 一个 PbrMaterial）。
 * 同一 group 下同材质的多段几何已合并，减少 draw/实体数。 */
struct Part {
    std::string group;              /* 所属分组路径；顶层为空 */
    int32_t material = 0;           /* 调色板下标 */
    std::string node_name;          /* 叶节点名（= 材质名） */
    std::string name;               /* 模型内唯一标识：group/material 或 material */
    std::vector<float> vertices;    /* 12 floats/vertex：pos3 normal3 tangent4 uv2 */
    std::vector<uint32_t> indices;  /* uint32 三角列表 */
    float bounds_min[3] = { 0.0F, 0.0F, 0.0F };
    float bounds_max[3] = { 0.0F, 0.0F, 0.0F };
};

struct ModelAsset {
    std::string name;               /* 文件名词干，或 compile 的缺省名 */
    std::string base_dir;           /* 模型所在 VFS 目录（以 / 结尾；用于贴图相对路径） */
    std::vector<Material> materials;/* 调色板（定义序，可含未使用材质） */
    std::vector<Group> groups;      /* 父先子；确定性顺序 */
    std::vector<Part> parts;        /* 网格桶；按 (group, material) 确定性排序 */
    float bounds_min[3] = { 0.0F, 0.0F, 0.0F };
    float bounds_max[3] = { 0.0F, 0.0F, 0.0F };
    uint32_t vertex_count = 0;
    uint32_t triangle_count = 0;
};

struct CompileError {
    int line = 0;
    int column = 0;
    std::string message;
};

}  // namespace maque::rt::mdl
