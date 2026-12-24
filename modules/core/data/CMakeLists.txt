# maque::data —— schema 驱动的反射类型生成 (docs/06, SCHEMA.md)
#
# 用 parser.js 从 schema/（目录，入口 schema/schema.yaml；一个文件一个模块 + import）生成：
#   generated/maque_types.h   C++ 类型
#   generated/maque_desc.h/.cpp C ABI 描述符
#   generated/maque_schema.json
#   generated/scn.schema.json  .scn 场景文档标准 JSON Schema (Draft-07)
#   generated/maque.d.ts       JS/TS 脚本全局类型声明（组件 getter/setter、枚举、值构造器、API）
# 生成的 C++ 类型与描述符编译为静态库 maque::schema，供各模块使用。

find_program(NODE_EXECUTABLE node)

# 生成到**源码树**（入库）：生成物是公开接口的交付物，不是临时构建产物（docs/21）
set(MAQUE_GEN_DIR    "${CMAKE_CURRENT_SOURCE_DIR}/generated")
set(MAQUE_SCHEMA_DIR "${CMAKE_CURRENT_SOURCE_DIR}/schema")
# --schema 接受目录（入口 = <目录>/schema.yaml）或单个文件（旧式单文件）
set(MAQUE_SCHEMA     "${MAQUE_SCHEMA_DIR}")
set(MAQUE_PARSER     "${CMAKE_CURRENT_SOURCE_DIR}/parser.js")

# schema 目录内**全部**文件（内容变更 → 重新配置；目录本身也列入 → 新增/删除文件同样触发）
file(GLOB_RECURSE MAQUE_SCHEMA_FILES "${MAQUE_SCHEMA_DIR}/*.yaml" "${MAQUE_SCHEMA_DIR}/*.yml")

if(NODE_EXECUTABLE)
    # 生成物**入库**（源码树）→ 在**配置期**生成：任何编译单元都能直接包含生成头，
    # 不需要逐目标建立构建依赖（schema/parser 变更会触发重新配置，见 CMAKE_CONFIGURE_DEPENDS）。
    execute_process(
        COMMAND "${NODE_EXECUTABLE}" "${MAQUE_PARSER}" --schema "${MAQUE_SCHEMA}" --out "${MAQUE_GEN_DIR}"
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        RESULT_VARIABLE MAQUE_CODEGEN_RC
        OUTPUT_VARIABLE MAQUE_CODEGEN_OUT
        ERROR_VARIABLE MAQUE_CODEGEN_ERR)
    if(NOT MAQUE_CODEGEN_RC EQUAL 0)
        # parser.js 的诊断（import 成环 / 结构依赖未 import / 尺寸不符…）原样转出，便于定位
        message(FATAL_ERROR "maque: codegen 失败（node parser.js 返回 ${MAQUE_CODEGEN_RC}）\n${MAQUE_CODEGEN_ERR}${MAQUE_CODEGEN_OUT}")
    endif()

    # schema 目录 / parser 变化 → 自动重新配置（从而重新生成）
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
                 ${MAQUE_SCHEMA_FILES} "${MAQUE_SCHEMA_DIR}" "${MAQUE_PARSER}")
    #
    # ⚠️ 必须是**有输出的** custom command（stamp 文件），不能是裸 `add_custom_target`：
    # 裸 custom target 是 phony（永不过期），而 `maque_genbind/gencontrol/genevents` 都
    # `add_dependencies(... maque_codegen)` 保证"生成物先于编译" → 于是**每次构建**都会
    # 重跑一遍 node 生成（实测：`[1/2] maque: 从 schema/ 生成…` 每次构建都出现，白花 1s 并刷屏）。
    # 配置期其实已经生成过了（见上面的 execute_process），构建期只需"schema 变了才补一次"。
    set(_codegen_stamp "${CMAKE_CURRENT_BINARY_DIR}/maque_codegen.stamp")
    add_custom_command(
        OUTPUT "${_codegen_stamp}"
        COMMAND "${NODE_EXECUTABLE}" "${MAQUE_PARSER}" --schema "${MAQUE_SCHEMA}" --out "${MAQUE_GEN_DIR}"
        COMMAND "${CMAKE_COMMAND}" -E touch "${_codegen_stamp}"
        DEPENDS ${MAQUE_SCHEMA_FILES} "${MAQUE_SCHEMA}" "${MAQUE_PARSER}"
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        COMMENT "maque: 从 schema/ 生成（类型/描述符/API/绑定/控制面/事件/ABI/文档）"
        VERBATIM)
    add_custom_target(maque_codegen DEPENDS "${_codegen_stamp}")

    # 脚本绑定探针（bindings_e2e 用）：从生成物 maque_schema.json（单一真相）生成 JS/Lua 两份探针。
    # 该文件之前因「ANSI 重写」损坏被回退，这里按原意恢复。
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

    # schema 目录 / import 机制单测（loadSchema / parseSchemaTree / checkSchemaImports）
    add_test(NAME schema_imports
             COMMAND "${NODE_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/schema_import_test.js")

    # .scn JSON Schema 结构与语义单测
    add_test(NAME scn_schema
             COMMAND "${NODE_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/scn_schema_test.js")

    # TypeScript 全局类型声明（generated/maque.d.ts）结构与 tsc 校验单测
    add_test(NAME dts_schema
             COMMAND "${NODE_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/dts_test.js")

    # 漂移校验：重新生成到临时目录并与入库版本逐字节比对
    add_test(NAME codegen_drift
             COMMAND "${CMAKE_COMMAND}" -E env
                     "MAQUE_SCHEMA=${MAQUE_SCHEMA}" "MAQUE_PARSER=${MAQUE_PARSER}"
                     "MAQUE_TRACKED=${MAQUE_GEN_DIR}"
                     "${MAQUE_BASH}" "${CMAKE_SOURCE_DIR}/tests/codegen_drift.sh")
else()
    message(WARNING "maque: 未找到 node，跳过配置期反射代码生成，直接使用入库生成物 ${MAQUE_GEN_DIR}")
    add_custom_target(maque_codegen)
endif()

add_library(maque_schema STATIC "${MAQUE_GEN_DIR}/maque_desc.cpp")
add_library(maque::schema ALIAS maque_schema)
target_include_directories(maque_schema PUBLIC "${MAQUE_GEN_DIR}")
set_target_properties(maque_schema PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON)

set_property(GLOBAL PROPERTY MAQUE_GEN_DIR "${MAQUE_GEN_DIR}")

add_library(maque_data INTERFACE)
add_library(maque::data ALIAS maque_data)
target_include_directories(maque_data INTERFACE "${MAQUE_GEN_DIR}")
target_link_libraries(maque_data INTERFACE maque::schema)
