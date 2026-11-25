# maque::physics —— 确定性 2D 刚体/碰撞（C ABI vtable + 世代句柄，docs/15 §3）
#
# 后端选择：
#   native（默认）—— 自研确定性 2D 求解器，零外部依赖
#   rapier         —— Rapier 2D（Rust），经 C ABI 实现同一个 maque.physics.v1 + 扩展接口
#
# Rapier 后端需要 cargo/rustc。构建期由 CMake 调 `cargo build --release` 产出
# staticlib，再作为 IMPORTED STATIC 目标参与链接；不引入 Cargo 主导的构建树。
set(MAQUE_PHYSICS_BACKEND "native" CACHE STRING "physics backend: native | rapier")
set_property(CACHE MAQUE_PHYSICS_BACKEND PROPERTY STRINGS native rapier)
set(MAQUE_PHYSICS_CARGO_HOME "$ENV{CARGO_HOME}" CACHE PATH "cargo home for the Rapier backend")
set(MAQUE_PHYSICS_RUSTUP_HOME "$ENV{RUSTUP_HOME}" CACHE PATH "rustup home for the Rapier backend")
set(MAQUE_PHYSICS_RUST_OFFLINE OFF CACHE BOOL "cargo build --offline for the Rapier backend")

if(MAQUE_PHYSICS_BACKEND STREQUAL "rapier")
    if(MAQUE_WASM OR ANDROID)
        message(FATAL_ERROR "MAQUE_PHYSICS_BACKEND=rapier 目前只支持桌面构建；WASM/Android 请使用 native")
    endif()
    find_program(MAQUE_CARGO_EXECUTABLE cargo)
    if(NOT MAQUE_CARGO_EXECUTABLE)
        message(FATAL_ERROR "MAQUE_PHYSICS_BACKEND=rapier 但找不到 cargo（安装 Rust 工具链或改回 native）")
    endif()

    set(MAQUE_PHYSICS_RUST_DIR "${CMAKE_CURRENT_SOURCE_DIR}/rust")
    set(MAQUE_PHYSICS_RUST_TARGET_DIR "${CMAKE_BINARY_DIR}/rust-target")
    set(MAQUE_PHYSICS_RUST_LIB
        "${MAQUE_PHYSICS_RUST_TARGET_DIR}/release/${CMAKE_STATIC_LIBRARY_PREFIX}maque_physics_rapier${CMAKE_STATIC_LIBRARY_SUFFIX}")

    file(GLOB_RECURSE MAQUE_PHYSICS_RUST_SOURCES
         "${MAQUE_PHYSICS_RUST_DIR}/src/*.rs")
    set(MAQUE_PHYSICS_RUST_MANIFEST "${MAQUE_PHYSICS_RUST_DIR}/Cargo.toml")
    set(MAQUE_PHYSICS_RUST_LOCK "${MAQUE_PHYSICS_RUST_DIR}/Cargo.lock")

    set(MAQUE_PHYSICS_CARGO_ENV "")
    if(MAQUE_PHYSICS_CARGO_HOME)
        list(APPEND MAQUE_PHYSICS_CARGO_ENV "CARGO_HOME=${MAQUE_PHYSICS_CARGO_HOME}")
    endif()
    if(MAQUE_PHYSICS_RUSTUP_HOME)
        list(APPEND MAQUE_PHYSICS_CARGO_ENV "RUSTUP_HOME=${MAQUE_PHYSICS_RUSTUP_HOME}")
    endif()

    set(MAQUE_PHYSICS_CARGO_ARGS
        build --release
        --manifest-path "${MAQUE_PHYSICS_RUST_MANIFEST}"
        --target-dir "${MAQUE_PHYSICS_RUST_TARGET_DIR}")
    if(MAQUE_PHYSICS_RUST_OFFLINE)
        list(APPEND MAQUE_PHYSICS_CARGO_ARGS --offline)
    endif()

    add_custom_command(
        OUTPUT "${MAQUE_PHYSICS_RUST_LIB}"
        COMMAND ${CMAKE_COMMAND} -E env ${MAQUE_PHYSICS_CARGO_ENV}
                "${MAQUE_CARGO_EXECUTABLE}" ${MAQUE_PHYSICS_CARGO_ARGS}
        DEPENDS ${MAQUE_PHYSICS_RUST_SOURCES} "${MAQUE_PHYSICS_RUST_MANIFEST}" "${MAQUE_PHYSICS_RUST_LOCK}"
        WORKING_DIRECTORY "${MAQUE_PHYSICS_RUST_DIR}"
        COMMENT "cargo build maque_physics_rapier (release)"
        VERBATIM)
    add_custom_target(maque_physics_rust_build DEPENDS "${MAQUE_PHYSICS_RUST_LIB}")

    add_library(maque_physics STATIC IMPORTED GLOBAL)
    set_target_properties(maque_physics PROPERTIES
        IMPORTED_LOCATION "${MAQUE_PHYSICS_RUST_LIB}"
        INTERFACE_INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/include")
    add_dependencies(maque_physics maque_physics_rust_build)
    if(WIN32)
        # Rust std 的 Windows 依赖（静态库不会自动带过来）。
        set_property(TARGET maque_physics APPEND PROPERTY
                     INTERFACE_LINK_LIBRARIES "ntdll;userenv;ws2_32;bcrypt;advapi32")
    elseif(APPLE)
        set_property(TARGET maque_physics APPEND PROPERTY
                     INTERFACE_LINK_LIBRARIES "-framework Security;-framework CoreFoundation")
    elseif(UNIX)
        set_property(TARGET maque_physics APPEND PROPERTY
                     INTERFACE_LINK_LIBRARIES "dl;pthread;m")
    endif()
elseif(MAQUE_PHYSICS_BACKEND STREQUAL "native")
    add_library(maque_physics STATIC src/physics.cpp)
    target_include_directories(maque_physics PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
    set_target_properties(maque_physics PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON)
    target_link_libraries(maque_physics PUBLIC maque::tracy)   # Tracy 埋点（docs/29；MAQUE_TRACY=OFF 时是空接口）
    target_compile_options(maque_physics PRIVATE $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-ffp-contract=off>)
else()
    message(FATAL_ERROR "未知 MAQUE_PHYSICS_BACKEND='${MAQUE_PHYSICS_BACKEND}'（native | rapier）")
endif()

add_library(maque::physics ALIAS maque_physics)

if(MAQUE_BUILD_TESTS)
    if(MAQUE_PHYSICS_BACKEND STREQUAL "rapier")
        add_executable(maque_physics_rapier_test tests/physics_rapier_test.cpp)
        maque_deploy_asan(maque_physics_rapier_test)
        target_link_libraries(maque_physics_rapier_test PRIVATE maque::physics)
        add_test(NAME physics_rapier COMMAND maque_physics_rapier_test)
    else()
        add_executable(maque_physics_test tests/physics_test.cpp)
        maque_deploy_asan(maque_physics_test)   # Windows：ASan 运行时 DLL 放到 exe 旁
        target_link_libraries(maque_physics_test PRIVATE maque::physics)
        add_test(NAME physics COMMAND maque_physics_test)
    endif()
endif()