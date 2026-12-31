# maque_web -- ES module + WASM + WebGPU direct present + preloaded playable games.
add_executable(maque_web main.cpp)
target_link_libraries(maque_web PRIVATE maque::runtime)
set_target_properties(maque_web PROPERTIES
    CXX_STANDARD 23
    CXX_STANDARD_REQUIRED ON
    SUFFIX ".mjs")

set(MAQUE_WEB_EXPORTS "['_mq_host_scene_create','_mq_host_scene_destroy','_mq_host_step','_mq_host_tick','_mq_host_attach_canvas','_mq_host_resize','_mq_host_render','_mq_host_size','_mq_host_push_pointer','_mq_host_push_pointer_delta','_mq_host_pointer_locked','_mq_host_set_pointer_lock','_mq_host_push_key','_mq_host_frame','_mq_host_checksum','_mq_host_should_quit','_mq_host_control','_malloc','_free']")
set(MAQUE_WEB_RUNTIME_METHODS "['FS','UTF8ToString','stringToUTF8','HEAPU8','HEAP32']")

target_link_options(maque_web PRIVATE
    "--use-port=emdawnwebgpu"
    "-sMODULARIZE=1"
    "-sEXPORT_ES6=1"
    "-sEXPORT_NAME=createMaque"
    "-sENVIRONMENT=web,node"
    "-sNO_EXIT_RUNTIME=1"
    "-sALLOW_MEMORY_GROWTH=1"
    "-sWASM_BIGINT=1"
    "-sFORCE_FILESYSTEM=1"
    "-sSTACK_SIZE=2097152"
    "-sEXPORTED_FUNCTIONS=${MAQUE_WEB_EXPORTS}"
    "-sEXPORTED_RUNTIME_METHODS=${MAQUE_WEB_RUNTIME_METHODS}"
    "SHELL:--preload-file ${CMAKE_SOURCE_DIR}/scenes/anim@/scenes/anim"
    "SHELL:--preload-file ${CMAKE_SOURCE_DIR}/samples/flappy@/samples/flappy"
    "SHELL:--preload-file ${CMAKE_SOURCE_DIR}/scenes/sokoban@/scenes/sokoban"
    "SHELL:--preload-file ${CMAKE_SOURCE_DIR}/scenes/td@/scenes/td"
    "SHELL:--preload-file ${CMAKE_SOURCE_DIR}/scenes/ball.scn@/scenes/ball.scn")

if(EXISTS "${CMAKE_SOURCE_DIR}/scenes/fonts/AlibabaPuHuiTi-3-55-Regular.ttf")
    target_link_options(maque_web PRIVATE
        "SHELL:--preload-file ${CMAKE_SOURCE_DIR}/scenes/fonts/AlibabaPuHuiTi-3-55-Regular.ttf@/fonts/AlibabaPuHuiTi-3-55-Regular.ttf")
endif()

file(GLOB_RECURSE MAQUE_WEB_ASSETS CONFIGURE_DEPENDS
    "${CMAKE_SOURCE_DIR}/scenes/anim/*"
    "${CMAKE_SOURCE_DIR}/samples/flappy/*"
    "${CMAKE_SOURCE_DIR}/scenes/sokoban/*"
    "${CMAKE_SOURCE_DIR}/scenes/td/*")
list(APPEND MAQUE_WEB_ASSETS "${CMAKE_SOURCE_DIR}/scenes/ball.scn")
set_property(TARGET maque_web APPEND PROPERTY LINK_DEPENDS ${MAQUE_WEB_ASSETS})

add_custom_command(TARGET maque_web POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/index.html"
            "$<TARGET_FILE_DIR:maque_web>/index.html"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/bootstrap.mjs"
            "$<TARGET_FILE_DIR:maque_web>/bootstrap.mjs"
    VERBATIM)
