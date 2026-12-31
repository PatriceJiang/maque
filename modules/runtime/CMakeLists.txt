# maque::runtime -- scene runtime and embeddable host API.
# runtime.cpp 拆分的内部头（不对外）：类型 + Engine/Scene 声明。
# 只有 modules/runtime 的 .cpp 包含；公开面仍是 include/runtime/*.h（schema 生成的 shim）。
add_library(maque_runtime STATIC
    src/gltf_model.cpp
    # 入口与引擎装配（原 runtime.cpp 的编排层；按关注点分文件，见 plans/25）
    src/entry.cpp src/engine/globals.cpp src/engine/frame.cpp src/engine/setup.cpp
    src/engine/config.cpp
    src/engine/window.cpp src/engine/run.cpp src/engine/crash.cpp src/engine/tracy.cpp
    src/engine/profile.cpp
    src/engine/ui.cpp src/engine/sim.cpp src/engine/canvas.cpp src/engine/storage.cpp
    src/engine/reflect_ops.cpp
    # 输入分发
    src/input/dispatch.cpp
    src/runtime_common.h src/runtime_scene.h src/runtime_engine.h src/runtime_math3d.h
    src/engine/config.h
    src/state/anim_state.h src/state/systems_state.h src/state/physics_state.h
    src/state/script_state.h src/state/assets_state.h src/state/render_state.h
    src/state/model_state.h
    # 宿主 API（schema api_list 的 310 个实现）按前缀分域
    src/api/system.cpp src/api/node.cpp src/api/ui.cpp src/api/scene.cpp
    src/api/spine.cpp src/api/dragonbones.cpp src/api/imgui.cpp src/api/physics.cpp src/api/physics3d.cpp src/api/nav.cpp
    src/api/audio.cpp src/api/storage.cpp src/api/message.cpp src/api/particles.cpp src/api/nature.cpp
    src/api/mesh.cpp src/api/model.cpp
    # 运行时模型（MQM v1，docs/40）：编译/几何构建（纯 CPU）+ 引擎侧装配
    src/model/model_runtime.cpp src/model/model_mesh.cpp src/model/model_dsl.cpp
    src/model/model_poly.cpp src/model/model_geometry.cpp src/model/model_sweep.cpp
    src/model/model_csg.cpp src/model/model_bevel.cpp src/model/model_shell.cpp
    src/model/model_types.h src/model/model_dsl.h src/model/model_mesh.h
    src/model/model_poly.h src/model/model_geometry.h src/model/model_csg.h src/model/model_topology.h
    # 控制面（schema control_list 的 57 个方法）按域
    src/control/system.cpp src/control/scene.cpp src/control/world.cpp
    src/control/render.cpp src/control/storage.cpp src/control/audio.cpp
    src/control/input.cpp
    # 资源（纹理/环境/glTF 装配与动画采样）
    src/assets/texture.cpp src/assets/env.cpp src/assets/gltf.cpp src/assets/gltf_anim.cpp
    # 特性层（Spine / DragonBones / 引擎侧 ImGui 面板 / F4 选项）
    src/anim/spine.cpp src/anim/dragonbones.cpp
    src/ui/debug_panel.cpp src/ui/engine_options.cpp
    # 渲染（3D 数学 / 渲染目标与相机 / 场景 shader / 3D 提取）
    src/render/math3d.cpp src/render/targets.cpp src/render/shader_passes.cpp
    src/render/extract3d.cpp src/render/primitives.cpp src/render/mesh_upload.cpp src/render/mesh_batch.cpp src/render/lod.cpp src/render/text.cpp
    src/render/mesh_upload.h src/render/mesh_batch.h
    src/render/font_page.cpp
    # 系统（动画/音频/粒子/导航/物理）
    src/systems/anim.cpp src/systems/audio.cpp src/systems/particles.cpp src/systems/nav.cpp
    src/systems/physics.cpp
    src/systems/physics3d.cpp
    src/systems/weather.cpp
    # 脚本宿主（模块 VM / 热重载 / 覆盖层 / 全局脚本 / native guest）与运行时控制
    src/script/module.cpp src/script/reload.cpp src/script/overlay.cpp src/script/global.cpp
    src/script/native.cpp
    # 场景（树 / 加载 / 实例 / 世界变换 / 快照编解码 / 2D 提取 / 3D 拾取）
    src/scene/tree.cpp src/scene/loader.cpp src/scene/prefab.cpp src/scene/instance.cpp
    src/scene/world.cpp src/scene/codec.cpp src/scene/world_state.cpp src/scene/pick.cpp
    src/render/items2d.cpp)
add_library(maque::runtime ALIAS maque_runtime)
target_include_directories(maque_runtime PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")

set(MAQUE_RUNTIME_DEPS
    maque::canvas maque::sim maque::text maque::persist maque::script
    maque::handle maque::vfs maque::storage maque::image maque::genbind maque::api
    maque::gencontrol maque::genevents maque::observability maque::control
    maque::platform maque::input maque::watcher maque::physics maque::physics3d maque::nav
    maque::math
    maque::spine2d maque::dragonbones maque::imgui maque::tracy maque::profile maque::audio)
if(MAQUE_WASM OR EMSCRIPTEN)
    list(APPEND MAQUE_RUNTIME_DEPS maque::gfx maque::renderer_null)
    target_compile_definitions(maque_runtime PRIVATE MQ_RENDERER_STATIC_WEBGPU=1)
elseif(MAQUE_HEADLESS_STUBS)
    list(APPEND MAQUE_RUNTIME_DEPS maque::renderer_null)
    target_compile_definitions(maque_runtime PRIVATE MQ_RENDERER_STATIC_NULL=1)
elseif(MAQUE_ANDROID)
    list(APPEND MAQUE_RUNTIME_DEPS maque::gfx maque::module)
    target_compile_definitions(maque_runtime PRIVATE MQ_RENDERER_STATIC_GFX=1)
else()
    list(APPEND MAQUE_RUNTIME_DEPS maque::module)
    if(TARGET maque_gfx)
        target_compile_definitions(maque_runtime PRIVATE MQ_RENDERER_DEFAULT="$<TARGET_FILE:maque_gfx>")
    endif()
endif()
target_link_libraries(maque_runtime PUBLIC ${MAQUE_RUNTIME_DEPS})

# 静态库循环：生成绑定/控制面注册表要调用本库实现的 host::/storage::/mq_control_*，
# 而本库又链接它们完成注册。必须把反向依赖显式声明出来，CMake 才会把这个强连通分量
# 在链接行重复扫描两次；否则 GNU ld 单趟扫描时只按当时未决符号取 runtime 的归档成员，
# 轮不到后面的生成库 → undefined reference。单 TU 时代 runtime.cpp.o 一次带出全部实现，
# 拆成 65 个 TU 后才暴露（见 plans/25）。
if(TARGET maque_genbind)
    target_link_libraries(maque_genbind PUBLIC maque::runtime)
endif()
if(TARGET maque_gencontrol)
    target_link_libraries(maque_gencontrol PUBLIC maque::runtime)
endif()

# 预编译头：拆分后每个 TU 都要解析同一套模块头 + 生成类型（实测占单 TU 的 ~70%，
# 每个 TU 14–22 s）。PCH 后单文件增量约 3–5 s —— 否则拆分只换来"并行度变高"，
# 增量编译并没有变快。
target_precompile_headers(maque_runtime PRIVATE src/runtime_engine.h)

if(MAQUE_ANDROID)
    target_link_libraries(maque_runtime PUBLIC z)
endif()
set_target_properties(maque_runtime PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON)
target_include_directories(maque_runtime PUBLIC "${MAQUE_GEN_DIR}")

# 9-patch 纯几何单测（不依赖 wgpu/窗口/Engine）。
if(MAQUE_BUILD_TESTS)
    add_executable(maque_nine_patch_test tests/nine_patch_test.cpp)
    target_include_directories(maque_nine_patch_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    set_target_properties(maque_nine_patch_test PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON)
    add_test(NAME nine_patch COMMAND maque_nine_patch_test)
    maque_deploy_asan(maque_nine_patch_test)

    # 程序化图元几何单测（plans/27 M1-1）：布局/索引/法线/包围盒/绕序/分段夹紧；不建窗口。
    add_executable(maque_primitives_test tests/primitives_test.cpp)
    target_include_directories(maque_primitives_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(maque_primitives_test PRIVATE maque::runtime)
    set_target_properties(maque_primitives_test PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON)
    add_test(NAME primitives COMMAND maque_primitives_test)
    maque_deploy_asan(maque_primitives_test)

    # 运行时程序化网格上传校验单测（host.mesh_upload / mesh_upload_batch）：
    # 单网格尺寸/索引范围/有限值/上限/句柄解析 + 批量 spec JSON 解析/子网格覆盖/材质/限额；纯 CPU。
    add_executable(maque_mesh_upload_test tests/mesh_upload_test.cpp src/render/mesh_batch.cpp)
    target_include_directories(maque_mesh_upload_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(maque_mesh_upload_test PRIVATE maque::persist)
    set_target_properties(maque_mesh_upload_test PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON)
    add_test(NAME mesh_upload COMMAND maque_mesh_upload_test)
    maque_deploy_asan(maque_mesh_upload_test)

    # MQM v1 运行时模型 DSL 单测（docs/40）：解析/参数/材质/枢轴/阵列/平滑/错误路径；纯 CPU。
    add_executable(maque_model_dsl_test
        tests/model_dsl_test.cpp
        src/model/model_dsl.cpp
        src/model/model_mesh.cpp
        src/model/model_poly.cpp
        src/model/model_geometry.cpp
        src/model/model_sweep.cpp
        src/model/model_csg.cpp
        src/model/model_bevel.cpp
        src/model/model_shell.cpp)
    target_include_directories(maque_model_dsl_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    set_target_properties(maque_model_dsl_test PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON)
    add_test(NAME model_dsl COMMAND maque_model_dsl_test)
    maque_deploy_asan(maque_model_dsl_test)

    # MQM 几何算子单测：mirror/align/on、extrude2d/revolve/gear、loft/sweep、CSG、bevel/shell/extrude(faces)。
    add_executable(maque_model_geometry_test
        tests/model_geometry_test.cpp
        src/model/model_dsl.cpp
        src/model/model_mesh.cpp
        src/model/model_poly.cpp
        src/model/model_geometry.cpp
        src/model/model_sweep.cpp
        src/model/model_csg.cpp
        src/model/model_bevel.cpp
        src/model/model_shell.cpp)
    target_include_directories(maque_model_geometry_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    set_target_properties(maque_model_geometry_test PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON)
    add_test(NAME model_geometry COMMAND maque_model_geometry_test)
    maque_deploy_asan(maque_model_geometry_test)

    # GPU morph 增量打包单测（plans/28 §3.9）：32B/目标/顶点、target 主序、normal 缺失补 0、上限 8。
    add_executable(maque_morph_layout_test tests/morph_layout_test.cpp)
    target_include_directories(maque_morph_layout_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(maque_morph_layout_test PRIVATE maque::runtime)
    set_target_properties(maque_morph_layout_test PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON)
    add_test(NAME morph_layout COMMAND maque_morph_layout_test)
    maque_deploy_asan(maque_morph_layout_test)

    # LOD / 动态天气 / 确定性地形高度函数纯逻辑单测（plans/39）
    add_executable(maque_lod_weather_test tests/lod_weather_test.cpp)
    target_include_directories(maque_lod_weather_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    set_target_properties(maque_lod_weather_test PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON)
    add_test(NAME lod_weather COMMAND maque_lod_weather_test)
    maque_deploy_asan(maque_lod_weather_test)

    # Schema 驱动的 JS/Lua 组件属性 getter/setter 绑定单测 + 微基准
    add_executable(maque_component_binding_test tests/component_binding_test.cpp)
    target_include_directories(maque_component_binding_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(maque_component_binding_test PRIVATE maque::runtime)
    set_target_properties(maque_component_binding_test PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON)
    add_test(NAME component_bindings COMMAND maque_component_binding_test)
    maque_deploy_asan(maque_component_binding_test)
endif()
