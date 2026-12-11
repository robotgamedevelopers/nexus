if(MSVC)
    set(views_test_warnings /W4 /WX /permissive- /utf-8)
else()
    set(views_test_warnings -Wall -Wextra -Wpedantic -Werror)
endif()

set(NEXUS_VIEWS_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../..")

if(NEXUS_VIEWS_TESTS)
    add_executable(nexus_game_views_test views_test.cpp)
    target_link_libraries(nexus_game_views_test PRIVATE nexus_game_views)
    target_include_directories(nexus_game_views_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../../core/tests")
    target_compile_options(nexus_game_views_test PRIVATE ${views_test_warnings})
    add_test(NAME game_views_unit
             COMMAND $<TARGET_FILE:nexus_game_views_test> --root "${NEXUS_VIEWS_REPO_ROOT}")
    set_tests_properties(game_views_unit PROPERTIES TIMEOUT 60)

    add_executable(nexus_game_views_bench views_bench.cpp)
    target_link_libraries(nexus_game_views_bench PRIVATE nexus_game_views)
    target_compile_options(nexus_game_views_bench PRIVATE ${views_test_warnings})
    add_test(NAME game_views_reload_bench
             COMMAND $<TARGET_FILE:nexus_game_views_bench> --root "${NEXUS_VIEWS_REPO_ROOT}" --iters 25)
    set_tests_properties(game_views_reload_bench PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE)
endif()

add_executable(nexus_game_views_walk views_walk.cpp)
target_link_libraries(nexus_game_views_walk PRIVATE nexus_game_views)
target_include_directories(nexus_game_views_walk PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../../core/tests")
target_compile_options(nexus_game_views_walk PRIVATE ${views_test_warnings})

add_executable(nexus_sprint_dash_walk sprint_dash_walk.cpp)
target_link_libraries(nexus_sprint_dash_walk PRIVATE nexus_game_views)
target_include_directories(nexus_sprint_dash_walk PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../../core/tests")
target_compile_options(nexus_sprint_dash_walk PRIVATE ${views_test_warnings})
