if(MSVC)
    set(views_test_warnings /W4 /WX /permissive- /utf-8)
else()
    set(views_test_warnings -Wall -Wextra -Wpedantic -Werror)
endif()

set(NEXUS_VIEWS_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../..")

if(NEXUS_VIEWS_TESTS)
    add_executable(nexus_game_views_test views_test.cpp)
    target_link_libraries(nexus_game_views_test PRIVATE nexus_game_views)
    target_compile_options(nexus_game_views_test PRIVATE ${views_test_warnings})
    add_test(NAME game_views_unit
             COMMAND $<TARGET_FILE:nexus_game_views_test> --root "${NEXUS_VIEWS_REPO_ROOT}")
    set_tests_properties(game_views_unit PROPERTIES TIMEOUT 60)

    add_executable(nexus_game_views_bench views_bench.cpp)
    target_link_libraries(nexus_game_views_bench PRIVATE nexus_game_views)
    target_compile_options(nexus_game_views_bench PRIVATE ${views_test_warnings})
    # The 100 ms bar (docs/design/nexus-2.md), per pull request: real time, so a bench (functional), never a unit test.
    # 5 windows of 21 reloads (105 samples) per leg, pinned to one core on Linux; it passes when one window has a
    # median under 100 ms and a p95 under 200 ms (views_bench.cpp says why the best window). The budget is never
    # raised. The strict run, one window of 101 on a quiet machine, is .github/game-views-quiet-bench.sh.
    add_test(NAME game_views_reload_bench
             COMMAND $<TARGET_FILE:nexus_game_views_bench> --root "${NEXUS_VIEWS_REPO_ROOT}" --iters 21 --windows 5)
    set_tests_properties(game_views_reload_bench PROPERTIES LABELS "functional;bench" TIMEOUT 60 RUN_SERIAL TRUE)
endif()

add_executable(nexus_game_views_walk views_walk.cpp)
target_link_libraries(nexus_game_views_walk PRIVATE nexus_game_views)
target_compile_options(nexus_game_views_walk PRIVATE ${views_test_warnings})

add_executable(nexus_sprint_dash_walk sprint_dash_walk.cpp)
target_link_libraries(nexus_sprint_dash_walk PRIVATE nexus_game_views)
target_compile_options(nexus_sprint_dash_walk PRIVATE ${views_test_warnings})
