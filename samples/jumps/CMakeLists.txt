# samples/jumps —— 微信小游戏《跳一跳》3D 等距复刻（资源工程，无自己的 main）。
#
# 约束（与仓库其它 sample 一致）：
#   · 宿主只链接 maque::runtime（通用 samples/player），玩法全在 home.scn/home.js、
#     game.scn/game.js、prefabs/box.prefab.json 与 art/audio 资源里；
#   · 场景通过"引擎即浏览器、游戏即资源"的路径加载，改玩法不重新编译引擎；
#   · 玩家数据（最高分）走引擎 storage（默认 file://<场景目录>/.maque，可用 MAQUE_STORAGE 覆盖）。
#
# 四个 CTest 分别守：
#   jumps_smoke  首页→游戏真实点击/键盘开始（跨场景不残留按下）、prefab 实例数、
#                首页→游戏→完美→Esc 回首页且最高分存档联动
#   jumps_play   直接运行 game.scn，autoplay 1500 帧：完美连击 / 特殊盒（井盖/便利店/音乐盒）
#                奖励 + 两次回放确定性
#   jumps_input  直接运行 game.scn，真实指针/键盘：按住 29 帧完美落点、短按失败→结算→重开、
#                Esc 返回首页 → 再次点击进入游戏
#   jumps_audio  直接运行 game.scn 离线抓音：蓄力/起跳/落地音效非静音

if(MAQUE_BUILD_TESTS)
    add_test(NAME jumps_smoke COMMAND "${MAQUE_BASH}" "${CMAKE_SOURCE_DIR}/tests/jumps_e2e.sh"
             smoke $<TARGET_FILE:maque_player> "${CMAKE_CURRENT_SOURCE_DIR}/home.scn"
             "${CMAKE_CURRENT_SOURCE_DIR}/game.scn")
    add_test(NAME jumps_play COMMAND "${MAQUE_BASH}" "${CMAKE_SOURCE_DIR}/tests/jumps_e2e.sh"
             play $<TARGET_FILE:maque_player> "${CMAKE_CURRENT_SOURCE_DIR}/home.scn"
             "${CMAKE_CURRENT_SOURCE_DIR}/game.scn")
    add_test(NAME jumps_input COMMAND "${MAQUE_BASH}" "${CMAKE_SOURCE_DIR}/tests/jumps_e2e.sh"
             input $<TARGET_FILE:maque_player> "${CMAKE_CURRENT_SOURCE_DIR}/home.scn"
             "${CMAKE_CURRENT_SOURCE_DIR}/game.scn")
    add_test(NAME jumps_audio COMMAND "${MAQUE_BASH}" "${CMAKE_SOURCE_DIR}/tests/jumps_e2e.sh"
             audio $<TARGET_FILE:maque_player> "${CMAKE_CURRENT_SOURCE_DIR}/home.scn"
             "${CMAKE_CURRENT_SOURCE_DIR}/game.scn")
    set_tests_properties(jumps_smoke jumps_play jumps_input jumps_audio PROPERTIES
                         SKIP_RETURN_CODE 77 SKIP_REGULAR_EXPRESSION "SKIP")
endif()
