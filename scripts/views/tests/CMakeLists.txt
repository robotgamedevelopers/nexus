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
    # The reload's work, counted with no clock (Starlark steps, compiles, generations): every pull request.
    add_test(NAME game_views_reload_work
             COMMAND $<TARGET_FILE:nexus_game_views_bench> --root "${NEXUS_VIEWS_REPO_ROOT}" --iters 5 --work)
    set_tests_properties(game_views_reload_work PROPERTIES TIMEOUT 60)
    # The S3 row's wall-clock budget (save to built surface: median under 100 ms, p95 under 200 ms) is a performance
    # measurement, not a per-commit gate: on a loaded pull-request runner it failed for changes that never touched
    # views. Label nightly, so per-commit CI (-LE '^nightly$') leaves it to the nightly's v2-nightly-tier, which runs it
    # with no other job on the machine; game_views_reload_work above holds the pull request by count.
    add_test(NAME game_views_reload_bench
             COMMAND $<TARGET_FILE:nexus_game_views_bench> --root "${NEXUS_VIEWS_REPO_ROOT}" --iters 25)
    set_tests_properties(game_views_reload_bench PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE LABELS "perf;nightly")
endif()

add_executable(nexus_game_views_walk views_walk.cpp)
target_link_libraries(nexus_game_views_walk PRIVATE nexus_game_views)
target_compile_options(nexus_game_views_walk PRIVATE ${views_test_warnings})

add_executable(nexus_sprint_dash_walk sprint_dash_walk.cpp)
target_link_libraries(nexus_sprint_dash_walk PRIVATE nexus_game_views)
target_compile_options(nexus_sprint_dash_walk PRIVATE ${views_test_warnings})
