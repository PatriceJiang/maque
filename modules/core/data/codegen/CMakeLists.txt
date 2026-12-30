# maque_codegen —— C++23 schema 代码生成器（替代原 parser.js）
#
# 可作为主工程子目录编译（add_subdirectory(codegen)），也可独立配置构建（standalone）。

cmake_minimum_required(VERSION 3.15)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(MaqueCodegen LANGUAGES CXX)
    set(CMAKE_CXX_STANDARD 23)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    if(MSVC)
        add_compile_options(/permissive- /Zc:__cplusplus /utf-8 /W3)
        add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
    else()
        add_compile_options(-Wall -Wextra)
    endif()
    enable_testing()
endif()

add_library(maque_codegen_lib STATIC
    src/common.cpp
    src/thread_pool.cpp
    src/writer.cpp
    src/yaml.cpp
    src/type_expr.cpp
    src/loader.cpp
    src/validator.cpp
    src/generator.cpp
    src/generators/types_gen.cpp
    src/generators/desc_gen.cpp
    src/generators/schema_json_gen.cpp
    src/generators/scn_schema_gen.cpp
    src/generators/api_bindings_gen.cpp
    src/generators/comp_bindings_gen.cpp
    src/generators/dts_gen.cpp
    src/generators/guest_sdk_gen.cpp
    src/generators/control_events_gen.cpp
    src/generators/abi_iface_gen.cpp
    src/generators/docs_gen.cpp
)
add_library(maque::codegen ALIAS maque_codegen_lib)
target_include_directories(maque_codegen_lib PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
set_target_properties(maque_codegen_lib PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON)

find_package(Threads REQUIRED)
target_link_libraries(maque_codegen_lib PUBLIC Threads::Threads)

# CLI 可执行目标（输出名 maque_codegen[.exe]；target 名 maque_codegen_tool 避免与自定义构建目标 maque_codegen 冲突）
add_executable(maque_codegen_tool src/main.cpp)
set_target_properties(maque_codegen_tool PROPERTIES
    OUTPUT_NAME maque_codegen
    CXX_STANDARD 23
    CXX_STANDARD_REQUIRED ON)
target_link_libraries(maque_codegen_tool PRIVATE maque_codegen_lib)
if(COMMAND maque_deploy_asan)
    maque_deploy_asan(maque_codegen_tool)
endif()

# C++ 单元测试套件（覆盖 core unit / schema_imports / scn_schema / dts_schema，零 Node.js 依赖）
if(NOT DEFINED MAQUE_BUILD_TESTS OR MAQUE_BUILD_TESTS)
    get_filename_component(_maque_data_dir "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
    add_executable(maque_codegen_test tests/codegen_test.cpp)
    set_target_properties(maque_codegen_test PROPERTIES
        CXX_STANDARD 23
        CXX_STANDARD_REQUIRED ON)
    target_link_libraries(maque_codegen_test PRIVATE maque_codegen_lib)
    target_compile_definitions(maque_codegen_test PRIVATE
        MAQUE_DATA_DIR_DEFAULT="${_maque_data_dir}")
    if(COMMAND maque_deploy_asan)
        maque_deploy_asan(maque_codegen_test)
    endif()

    add_test(NAME codegen
             COMMAND maque_codegen_test --suite unit --data-dir "${_maque_data_dir}")
    add_test(NAME schema_imports
             COMMAND maque_codegen_test --suite schema_imports --data-dir "${_maque_data_dir}")
    add_test(NAME scn_schema
             COMMAND maque_codegen_test --suite scn_schema --data-dir "${_maque_data_dir}")
    add_test(NAME dts_schema
             COMMAND maque_codegen_test --suite dts_schema --data-dir "${_maque_data_dir}")
    add_test(NAME codegen_drift
             COMMAND maque_codegen_test --suite drift --data-dir "${_maque_data_dir}")
endif()

# Build-time generator: clang-cl + MSVC STL + ASan registers the compiler-emitted
# local constexpr string globals of std::filesystem inline functions as external
# globals; lld then folds two different literals ('.' narrow/wide) and ASan aborts
# the build on ODR / bogus global-buffer-overflow before the generator can run.
# The whole codegen subproject runs at build time, so disable ASan for it on
# Windows/clang-cl while keeping sanitizers on the engine/runtime targets.
if(MSVC AND MAQUE_SANITIZE MATCHES "address")
    foreach(_maque_cg_target IN ITEMS maque_codegen_lib maque_codegen_tool maque_codegen_test)
        if(TARGET ${_maque_cg_target})
            target_compile_options(${_maque_cg_target} PRIVATE -fno-sanitize=address)
        endif()
    endforeach()
endif()
