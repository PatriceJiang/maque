/* MQM v1 DSL 编译入口（纯 CPU）。详见 docs/40-运行时模型DSL.md。
 *
 * 语法借鉴 Sculta-Pipe（声明式图元/变换/材质/分组），但采用 maque 原生约定：
 * Y-up、米、rot 为度且按 Rz·Ry·Rx、颜色为显示 sRGB（写入 PbrMaterial 前转线性）。
 * 首版不实现 CSG/bevel/shell 等 CAD 内核算子，遇到时返回明确的不支持诊断。
 * 不支持 include/import；一个 .mqm 文件自包含。 */
#pragma once

#include "model_types.h"

namespace maque::rt::mdl {

struct CompileOptions {
    std::string name;          /* 模型名（文件名词干；compile 时缺省 "model"） */
    std::string base_dir;      /* 模型所在 VFS 目录（以 / 结尾；贴图相对路径基准） */
    std::string params_json;   /* JSON 对象文本，覆盖 param 默认值；空串 = 全部默认 */
};

/* 编译 .mqm 源码。成功返回 true 并填充 out；失败返回 false 并填 error（line/column 从 1 起）。
 * 失败时不产生部分产物；错误信息不依赖 Engine。 */
bool compile_model(const std::string& source, const CompileOptions& options,
                   ModelAsset& out, CompileError& error);

/* 引擎侧共享的限额（编译期检查；运行时再按 mesh_upload 的句柄/字节预算预检）。 */
inline constexpr size_t kMqmMaxSourceBytes = 512 * 1024;
inline constexpr int kMqmMaxParams = 64;
inline constexpr int kMqmMaxMaterials = 64;
inline constexpr int kMqmMaxGroups = 128;
inline constexpr int kMqmMaxPlacements = 256;
inline constexpr int kMqmMaxBuckets = 256;
inline constexpr uint32_t kMqmMaxVertices = 500000;
inline constexpr uint32_t kMqmMaxTriangles = 1000000;

}  // namespace maque::rt::mdl
