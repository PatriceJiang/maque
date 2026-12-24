# maque::data —— schema 驱动的反射类型生成 (docs/06, docs/37, SCHEMA.md)
#
# 用原生 C++23 代码生成器 maque_codegen（codegen/）从 schema/（目录，入口 schema/schema.yaml）生成：
#   generated/maque_types.h              C++ 类型
#   generated/maque_desc.h/.cpp          C ABI 描述符
#   generated/maque_schema.json          机器可读规范化 Schema JSON
#   generated/scn.schema.json            .scn 场景文档标准 JSON Schema (Draft-07)
#   generated/maque.d.ts                 JS/TS 脚本全局类型声明
#   generated/maque_api.h / bind / bindings / component_bindings / control / events / guest_api / ifaces / abi/*.h / API.md / TYPES.md
# 生成的 C++ 类型与描述符编译为静态库 maque::schema，供各模块使用。

find_program(NODE_EXECUTABLE node)
set(MAQUE_CODEGEN_TOOL "" CACHE FILEPATH "预构建的宿主 maque_codegen 可执行文件路径（交叉编译可选）")

# 生成到**源码树**（入库）：生成物是公开接口的交付物，不是临时构建产物（docs/21）
set(MAQUE_GEN_DIR    "${CMAKE_CURRENT_SOURCE_DIR}/generated")
set(MAQUE_SCHEMA_DIR "${CMAKE_CURRENT_SOURCE_DIR}/schema")
# --schema 接受目录（入口 = <目录>/schema.yaml）或单个文件（旧式单文件）
set(MAQUE_SCHEMA     "${MAQUE_SCHEMA_DIR}")

# schema 目录内**全部**文件（内容变更 → 重新配置；目录本身也列入 → 新增/删除文件同样触发）
file(GLOB_RECURSE MAQUE_SCHEMA_FILES "${MAQUE_SCHEMA_DIR}/*.yaml" "${MAQUE_SCHEMA_DIR}/*.yml")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
             ${MAQUE_SCHEMA_FILES} "${MAQUE_SCHEMA_DIR}")

set(_codegen_stamp "${CMAKE_CURRENT_BINARY_DIR}/maque_codegen.stamp")

if(NOT MAQUE_WASM AND NOT MAQUE_ANDROID AND NOT CMAKE_CROSSCOMPILING)
    # 原生构建：编译零外部依赖的 C++23 代码生成器（maque::codegen + maque_codegen 可执行文件 + 4 套 C++ 单测）
    add_subdirectory(codegen)

    # 若本构建目录已有编译好的 maque_codegen（或用户显式传入 MAQUE_CODEGEN_TOOL），在配置期即可快速刷新（~18ms）。
    # 首次全新构建直接使用已入库的 generated/，并在构建期编译 maque_codegen 后由 maque_codegen 目标自动刷新。
    set(_maque_cfg_tool "")
    if(MAQUE_CODEGEN_TOOL AND EXISTS "${MAQUE_CODEGEN_TOOL}")
        set(_maque_cfg_tool "${MAQUE_CODEGEN_TOOL}")
    elseif(EXISTS "${CMAKE_CURRENT_BINARY_DIR}/codegen/maque_codegen${CMAKE_EXECUTABLE_SUFFIX}")
        set(_maque_cfg_tool "${CMAKE_CURRENT_BINARY_DIR}/codegen/maque_codegen${CMAKE_EXECUTABLE_SUFFIX}")
    endif()

    if(_maque_cfg_tool)
        execute_process(
            COMMAND "${_maque_cfg_tool}" --schema "${MAQUE_SCHEMA}" --out "${MAQUE_GEN_DIR}" --quiet
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            RESULT_VARIABLE MAQUE_CODEGEN_RC
            OUTPUT_VARIABLE MAQUE_CODEGEN_OUT
            ERROR_VARIABLE MAQUE_CODEGEN_ERR)
        if(NOT MAQUE_CODEGEN_RC EQUAL 0)
            message(FATAL_ERROR "maque: codegen 失败（maque_codegen 返回 ${MAQUE_CODEGEN_RC}）\n${MAQUE_CODEGEN_ERR}${MAQUE_CODEGEN_OUT}")
        endif()
    endif()

    # ⚠️ 必须是带 stamp 输出的 custom command（不能是 phony custom target），
    # 否则每次构建都会重复触发 maque_codegen。
    add_custom_command(
        OUTPUT "${_codegen_stamp}"
        COMMAND $<TARGET_FILE:maque_codegen_tool> --schema "${MAQUE_SCHEMA}" --out "${MAQUE_GEN_DIR}" --quiet
        COMMAND "${CMAKE_COMMAND}" -E touch "${_codegen_stamp}"
        DEPENDS ${MAQUE_SCHEMA_FILES} "${MAQUE_SCHEMA}" maque_codegen_tool
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        COMMENT "maque: 从 schema/ 生成（C++ maque_codegen：类型/描述符/API/绑定/控制面/事件/ABI/文档）"
        VERBATIM)
    add_custom_target(maque_codegen DEPENDS "${_codegen_stamp}")
elseif(MAQUE_CODEGEN_TOOL AND EXISTS "${MAQUE_CODEGEN_TOOL}")
    # 交叉编译（WASM/Android）但显式提供了宿主 maque_codegen 二进制
    execute_process(
        COMMAND "${MAQUE_CODEGEN_TOOL}" --schema "${MAQUE_SCHEMA}" --out "${MAQUE_GEN_DIR}" --quiet
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        RESULT_VARIABLE MAQUE_CODEGEN_RC
        OUTPUT_VARIABLE MAQUE_CODEGEN_OUT
        ERROR_VARIABLE MAQUE_CODEGEN_ERR)
    if(NOT MAQUE_CODEGEN_RC EQUAL 0)
        message(FATAL_ERROR "maque: codegen 失败（${MAQUE_CODEGEN_TOOL} 返回 ${MAQUE_CODEGEN_RC}）\n${MAQUE_CODEGEN_ERR}${MAQUE_CODEGEN_OUT}")
    endif()
    add_custom_command(
        OUTPUT "${_codegen_stamp}"
        COMMAND "${MAQUE_CODEGEN_TOOL}" --schema "${MAQUE_SCHEMA}" --out "${MAQUE_GEN_DIR}" --quiet
        COMMAND "${CMAKE_COMMAND}" -E touch "${_codegen_stamp}"
        DEPENDS ${MAQUE_SCHEMA_FILES} "${MAQUE_SCHEMA}"
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        COMMENT "maque: 从 schema/ 生成（宿主 maque_codegen）"
        VERBATIM)
    add_custom_target(maque_codegen DEPENDS "${_codegen_stamp}")
else()
    message(STATUS "maque: 交叉编译模式（未指定 MAQUE_CODEGEN_TOOL），直接使用入库生成物 ${MAQUE_GEN_DIR}")
    add_custom_target(maque_codegen)
endif()

# 脚本绑定探针（bindings_e2e 用）：从生成物 maque_schema.json（单一真相）生成 JS/Lua 两份探针。
if(NODE_EXECUTABLE)
    if(NOT MAQUE_BINDING_PROBE_DIR)
        set(MAQUE_BINDING_PROBE_DIR "${CMAKE_BINARY_DIR}/generated/binding_probe")
    endif()
    file(MAKE_DIRECTORY "${MAQUE_BINDING_PROBE_DIR}")
    execute_process(
        COMMAND "${NODE_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tools/gen_binding_probe.js"
                --schema-json "${MAQUE_GEN_DIR}/maque_schema.json" --out "${MAQUE_BINDING_PROBE_DIR}"
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        RESULT_VARIABLE MAQUE_PROBE_RC
        OUTPUT_VARIABLE MAQUE_PROBE_OUT
        ERROR_VARIABLE MAQUE_PROBE_ERR)
    if(NOT MAQUE_PROBE_RC EQUAL 0)
        message(FATAL_ERROR "maque: 绑定探针生成失败\n${MAQUE_PROBE_ERR}${MAQUE_PROBE_OUT}")
    endif()
endif()

add_library(maque_schema STATIC "${MAQUE_GEN_DIR}/maque_desc.cpp")
add_library(maque::schema ALIAS maque_schema)
add_dependencies(maque_schema maque_codegen)
target_include_directories(maque_schema PUBLIC "${MAQUE_GEN_DIR}")
set_target_properties(maque_schema PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON)

set_property(GLOBAL PROPERTY MAQUE_GEN_DIR "${MAQUE_GEN_DIR}")

add_library(maque_data INTERFACE)
add_library(maque::data ALIAS maque_data)
target_include_directories(maque_data INTERFACE "${MAQUE_GEN_DIR}")
target_link_libraries(maque_data INTERFACE maque::schema)
