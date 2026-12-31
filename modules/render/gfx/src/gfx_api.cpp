/* maque::gfx 导出入口：组装 mq_renderer_v4 vtable 并导出 mq_module_query。 */
#include "gfx_internal.h"

namespace maque::gfx {

/* 多材质 submesh 能力探测（vtable 表尾追加）：支持 mesh_gpu.submeshes + draw3d.submesh_first/count。 */
int32_t r_supports_submesh_materials(void* self) {
    (void)self;
    return 1;
}

namespace {

const mq_renderer_v4 g_api = {
    { (uint32_t)sizeof(mq_renderer_v4), MQ_RENDERER_API_VERSION },
    r_create, r_destroy, r_destroy_texture, r_create_texture, r_has_texture,
    r_render_views, r_render_mesh_views, r_render_ui_views,
    /* ---- 3D / 直接呈现（plans/18-pbr-3d.md）---- */
    r_attach_window, r_resize_surface, r_caps, r_create_texture2, r_create_mesh, r_destroy_mesh,
    r_render_frame3d, r_present,
    /* ---- 场景资源全屏 shader pass（docs/13）---- */
    r_create_shader_pass, r_destroy_shader_pass,
    /* ---- CPU morph 顶点更新（plans/22 §5.4）---- */
    r_update_mesh,
    /* ---- GPU 资源占用估算 ---- */
    r_resource_bytes,
    /* ---- RenderTexture ---- */
    r_create_render_texture, r_configure_render_texture, r_render_to_texture, r_read_texture,
    /* ---- GPU 资源按类拆分（docs/29）---- */
    r_resource_bytes2,
    /* ---- 场景资源多通道 shader 图（docs/13）---- */
    r_create_shader_graph_pass, r_destroy_shader_graph_pass, r_create_shader_graph_target,
    /* ---- 2D drawcall 统计 ---- */
    r_last_2d_batches,
    /* ---- 3D 多维剔除/CSM/Hi-Z/草地统计（plans/39）---- */
    r_last_3d_stats,
    /* ---- 多材质 submesh 分段绘制能力探测（表尾追加）---- */
    r_supports_submesh_materials
};

}  // namespace
}  // namespace maque::gfx

extern "C" const mq_renderer_v4* mq_renderer_gfx_api(void) {
    return &maque::gfx::g_api;
}

#if !defined(__EMSCRIPTEN__)
extern "C" MQ_MODULE_EXPORT void* mq_module_query(const char* name, uint32_t min_version) {
    if (min_version > MQ_RENDERER_API_VERSION) return nullptr;
    if (name && std::strcmp(name, MQ_RENDERER_API_NAME) == 0) return (void*)&maque::gfx::g_api;
    return nullptr;
}
#endif
