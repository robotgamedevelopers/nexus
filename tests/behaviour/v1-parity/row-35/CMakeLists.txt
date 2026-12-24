# v1 parity acceptance, PORTS row 35 (slash commands: /account only, per-session /model and /effort, /help without a
# hotkey, commands in Up/Down history, Command-Enter wakes a busy AI). Fixtures: tests/fixtures/v1-parity/row-35.
# Not yet added by any parent CMakeLists (one writer per path): add_subdirectory(tests/behaviour/v1-parity/row-35)
# after scripts/views and app/drivers. The views test passes (scripts/views/commands.star); the sessions test is
# expected to fail (expected-fail.tsv).

set(V1_PARITY_ROW35_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../..")
if(MSVC)
    set(v1_parity_row35_warnings /W4 /WX /permissive- /utf-8)
else()
    set(v1_parity_row35_warnings -Wall -Wextra -Wpedantic -Werror)
endif()

if(TARGET nexus_game_views)
    add_executable(v1_parity_row35_views row35_views_test.cpp)
    target_link_libraries(v1_parity_row35_views PRIVATE nexus_game_views)
    target_compile_options(v1_parity_row35_views PRIVATE ${v1_parity_row35_warnings})
    add_test(NAME v1_parity_row35_views COMMAND v1_parity_row35_views --root "${V1_PARITY_ROW35_ROOT}")
    set_tests_properties(v1_parity_row35_views PROPERTIES LABELS "v1-parity;acceptance" TIMEOUT 60)
else()
    message(FATAL_ERROR "v1-parity row-35: nexus_game_views is required for the views test")
endif()

if(TARGET nexus_app_drivers)
    add_executable(v1_parity_row35_sessions row35_sessions_test.cpp)
    target_link_libraries(v1_parity_row35_sessions PRIVATE nexus_app_drivers)
    target_compile_options(v1_parity_row35_sessions PRIVATE ${v1_parity_row35_warnings})
    add_test(NAME v1_parity_row35_sessions COMMAND v1_parity_row35_sessions --root "${V1_PARITY_ROW35_ROOT}")
    set_tests_properties(v1_parity_row35_sessions PROPERTIES LABELS "v1-parity;acceptance;v1-parity-expected-fail" TIMEOUT 60)
else()
    message(FATAL_ERROR "v1-parity row-35: nexus_app_drivers is required for the sessions test")
endif()
