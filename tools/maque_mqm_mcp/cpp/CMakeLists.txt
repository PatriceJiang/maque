# maque_mqm_cli — CPU-only MQM analyzer for the maque_mqm_mcp server.
# Pure model compiler; does not link the engine, renderer, or platform libraries.
add_executable(maque_mqm_cli
    mqm_cli.cpp
    ${CMAKE_SOURCE_DIR}/modules/runtime/src/model/model_dsl.cpp
    ${CMAKE_SOURCE_DIR}/modules/runtime/src/model/model_mesh.cpp
    ${CMAKE_SOURCE_DIR}/modules/runtime/src/model/model_poly.cpp
    ${CMAKE_SOURCE_DIR}/modules/runtime/src/model/model_geometry.cpp
    ${CMAKE_SOURCE_DIR}/modules/runtime/src/model/model_sweep.cpp
    ${CMAKE_SOURCE_DIR}/modules/runtime/src/model/model_csg.cpp
    ${CMAKE_SOURCE_DIR}/modules/runtime/src/model/model_bevel.cpp
    ${CMAKE_SOURCE_DIR}/modules/runtime/src/model/model_shell.cpp)

target_include_directories(maque_mqm_cli PRIVATE
    "${CMAKE_SOURCE_DIR}/modules/runtime/src"
    "${CMAKE_SOURCE_DIR}/modules/runtime/src/model")
set_target_properties(maque_mqm_cli PROPERTIES
    CXX_STANDARD 23
    CXX_STANDARD_REQUIRED ON
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tools")
if(COMMAND maque_deploy_asan)
    maque_deploy_asan(maque_mqm_cli)
endif()
