# v1 parity, PORTS row 32 (v1 #998, #1041): a refused live UI edit is said back to whoever made it, names the setting,
# draws nothing and leaves the frame as it was. Fixture: tests/fixtures/v1-parity/row-32 (README cites main 01058c7a).
# Expected to FAIL on v2 until the port lands (label v1parity); the README of the fixture and each test's header say
# which cases. Added from the top-level CMakeLists.txt's UNIFIED branch, after add_subdirectory(app) and (game):
#   add_subdirectory(tests/behaviour/v1-parity/row-32)
# Two programs, since nexus_game_views and nexus_app_engine each link their own Rust Starlark static library.
if(MSVC)
    set(v1parity_row32_warnings /W4 /WX /permissive- /utf-8)
else()
    set(v1parity_row32_warnings -Wall -Wextra -Wpedantic -Werror -Wswitch-enum)
endif()
set(v1parity_row32_defs
    NEXUS_V1_PARITY_ROW32_ROOT="${CMAKE_SOURCE_DIR}"
    NEXUS_V1_PARITY_ROW32_DIR="${CMAKE_SOURCE_DIR}/tests/fixtures/v1-parity/row-32")

add_executable(v1parity_row32_views_test row32_views_parity_test.cpp)
target_link_libraries(v1parity_row32_views_test PRIVATE nexus_game_views)
target_compile_definitions(v1parity_row32_views_test PRIVATE ${v1parity_row32_defs})
target_compile_options(v1parity_row32_views_test PRIVATE ${v1parity_row32_warnings})
add_test(NAME v1parity_row32_views_test COMMAND v1parity_row32_views_test)
set_tests_properties(v1parity_row32_views_test PROPERTIES LABELS "v1parity;behaviour;v1-parity-expected-fail" TIMEOUT 60)

add_executable(v1parity_row32_window_test row32_window_parity_test.cpp)
target_link_libraries(v1parity_row32_window_test PRIVATE nexus_app_engine)
target_compile_definitions(v1parity_row32_window_test PRIVATE ${v1parity_row32_defs})
target_compile_options(v1parity_row32_window_test PRIVATE ${v1parity_row32_warnings})
add_test(NAME v1parity_row32_window_test COMMAND v1parity_row32_window_test)
set_tests_properties(v1parity_row32_window_test PROPERTIES LABELS "v1parity;behaviour;v1-parity-expected-fail" TIMEOUT 120)
