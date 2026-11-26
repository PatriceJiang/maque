# maque::physics3d —— 确定性 3D 刚体/碰撞（Rapier3D，maque.physics3d.v1）
#
# 后端选择：
#   none（默认）—— stub：create 返回 NULL / features=0（链接面齐全，runtime 不建世界）
#   rapier       —— Rapier 3D（Rust staticlib），桌面可选构建
#
# 2D 与 3D 是**两个独立模块/ABI**：2D 的 maque.physics.v1 已冻结，3D 用
# maque.physics3d.v1（abi/physics3d.h 由 schema 生成）。
set(MAQUE_PHYSICS3D_BACKEND "none" CACHE STRING "3D physics backend: none | rapier")
set_property(CACHE MAQUE_PHYSICS3D_BACKEND PROPERTY STRINGS none rapier)
set(MAQUE_PHYSICS3D_CARGO_HOME "$ENV{CARGO_HOME}" CACHE PATH "cargo home for the Rapier3D backend")
set(MAQUE_PHYSICS3D_RUSTUP_HOME "$ENV{RUSTUP_HOME}" CACHE PATH "rustup home for the Rapier3D backend")
set(MAQUE_PHYSICS3D_RUST_OFFLINE OFF CACHE BOOL "cargo build --offline for the Rapier3D backend")

if(MAQUE_PHYSICS3D_BACKEND STREQUAL "rapier")
    if(MAQUE_WASM OR ANDROID)
        message(FATAL_ERROR "MAQUE_PHYSICS3D_BACKEND=rapier 目前只支持桌面构建；WASM/Android 请用 none")
    endif()
    find_program(MAQUE3D_CARGO_EXECUTABLE cargo)
    if(NOT MAQUE3D_CARGO_EXECUTABLE AND MAQUE_PHYSICS3D_CARGO_HOME)
        # 仓库自带 Rust 工具链（.deps/cargo）通常不在 PATH：优先用 CARGO_HOME/bin。
        set(_maque3d_cargo "${MAQUE_PHYSICS3D_CARGO_HOME}/bin/cargo${CMAKE_EXECUTABLE_SUFFIX}")
        if(EXISTS "${_maque3d_cargo}")
            set(MAQUE3D_CARGO_EXECUTABLE "${_maque3d_cargo}")
        endif()
    endif()
    if(NOT MAQUE3D_CARGO_EXECUTABLE)
        message(FATAL_ERROR "MAQUE_PHYSICS3D_BACKEND=rapier 但找不到 cargo（安装 Rust 工具链或改回 none）")
    endif()

    set(MAQUE_PHYSICS3D_RUST_DIR "${CMAKE_CURRENT_SOURCE_DIR}/rust")
    set(MAQUE_PHYSICS3D_RUST_TARGET_DIR "${CMAKE_BINARY_DIR}/rust-target3d")
    set(MAQUE_PHYSICS3D_RUST_LIB
        "${MAQUE_PHYSICS3D_RUST_TARGET_DIR}/release/${CMAKE_STATIC_LIBRARY_PREFIX}maque_physics3d_rapier${CMAKE_STATIC_LIBRARY_SUFFIX}")

    file(GLOB_RECURSE MAQUE_PHYSICS3D_RUST_SOURCES "${MAQUE_PHYSICS3D_RUST_DIR}/src/*.rs")
    set(MAQUE_PHYSICS3D_RUST_MANIFEST "${MAQUE_PHYSICS3D_RUST_DIR}/Cargo.toml")
    set(MAQUE_PHYSICS3D_RUST_LOCK "${MAQUE_PHYSICS3D_RUST_DIR}/Cargo.lock")

    set(MAQUE3D_CARGO_ENV "")
    if(MAQUE_PHYSICS3D_CARGO_HOME)
        list(APPEND MAQUE3D_CARGO_ENV "CARGO_HOME=${MAQUE_PHYSICS3D_CARGO_HOME}")
    endif()
    if(MAQUE_PHYSICS3D_RUSTUP_HOME)
        list(APPEND MAQUE3D_CARGO_ENV "RUSTUP_HOME=${MAQUE_PHYSICS3D_RUSTUP_HOME}")
    endif()

    set(MAQUE3D_CARGO_ARGS
        build --release
        --manifest-path "${MAQUE_PHYSICS3D_RUST_MANIFEST}"
        --target-dir "${MAQUE_PHYSICS3D_RUST_TARGET_DIR}")
    if(MAQUE_PHYSICS3D_RUST_OFFLINE)
        list(APPEND MAQUE3D_CARGO_ARGS --offline)
    endif()

    add_custom_command(
        OUTPUT "${MAQUE_PHYSICS3D_RUST_LIB}"
        COMMAND ${CMAKE_COMMAND} -E env ${MAQUE3D_CARGO_ENV}
                "${MAQUE3D_CARGO_EXECUTABLE}" ${MAQUE3D_CARGO_ARGS}
        DEPENDS ${MAQUE_PHYSICS3D_RUST_SOURCES} "${MAQUE_PHYSICS3D_RUST_MANIFEST}"
                "${MAQUE_PHYSICS3D_RUST_LOCK}"
        WORKING_DIRECTORY "${MAQUE_PHYSICS3D_RUST_DIR}"
        COMMENT "cargo build maque_physics3d_rapier (release)"
        VERBATIM)
    add_custom_target(maque_physics3d_rust_build DEPENDS "${MAQUE_PHYSICS3D_RUST_LIB}")

    add_library(maque_physics3d STATIC IMPORTED GLOBAL)
    set_target_properties(maque_physics3d PROPERTIES
        IMPORTED_LOCATION "${MAQUE_PHYSICS3D_RUST_LIB}"
        INTERFACE_INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/include")
    add_dependencies(maque_physics3d maque_physics3d_rust_build)
    if(WIN32)
        set_property(TARGET maque_physics3d APPEND PROPERTY
                     INTERFACE_LINK_LIBRARIES "ntdll;userenv;ws2_32;bcrypt;advapi32")
    elseif(APPLE)
        set_property(TARGET maque_physics3d APPEND PROPERTY
                     INTERFACE_LINK_LIBRARIES "-framework Security;-framework CoreFoundation")
    elseif(UNIX)
        set_property(TARGET maque_physics3d APPEND PROPERTY
                     INTERFACE_LINK_LIBRARIES "dl;pthread;m")
    endif()
elseif(MAQUE_PHYSICS3D_BACKEND STREQUAL "none")
    add_library(maque_physics3d STATIC src/stub.cpp)
    target_include_directories(maque_physics3d PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
    set_target_properties(maque_physics3d PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON)
    target_link_libraries(maque_physics3d PUBLIC maque::tracy)
else()
    message(FATAL_ERROR "未知 MAQUE_PHYSICS3D_BACKEND='${MAQUE_PHYSICS3D_BACKEND}'（none | rapier）")
endif()

add_library(maque::physics3d ALIAS maque_physics3d)

if(MAQUE_BUILD_TESTS AND MAQUE_PHYSICS3D_BACKEND STREQUAL "rapier")
    add_executable(maque_physics3d_test tests/physics3d_test.cpp)
    maque_deploy_asan(maque_physics3d_test)
    target_link_libraries(maque_physics3d_test PRIVATE maque::physics3d)
    add_test(NAME physics3d COMMAND maque_physics3d_test)
endif()