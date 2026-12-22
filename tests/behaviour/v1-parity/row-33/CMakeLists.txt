# v1 parity, PORTS row 33 (sessions in a tab): the data-driven acceptance test over
# tests/fixtures/v1-parity/row-33. Expected to fail on v2 until the row is ported (README in the fixture directory).
# Wired by `add_subdirectory(tests/behaviour/v1-parity/row-33)` after scripts/ (nexus_game_views) is added.
if(TARGET nexus_game_views)
    if(MSVC)
        set(row33_warnings /W4 /WX /permissive- /utf-8)
    else()
        set(row33_warnings -Wall -Wextra -Wpedantic -Werror)
    endif()
    set(row33_root "${CMAKE_CURRENT_SOURCE_DIR}/../../../..")
    add_executable(v1_parity_row33_test row33_sessions_in_a_tab_test.cpp)
    target_link_libraries(v1_parity_row33_test PRIVATE nexus_game_views)
    target_compile_features(v1_parity_row33_test PRIVATE cxx_std_17)
    target_compile_options(v1_parity_row33_test PRIVATE ${row33_warnings})
    add_test(NAME v1_parity_row33_sessions_in_a_tab
             COMMAND $<TARGET_FILE:v1_parity_row33_test> --root "${row33_root}")
    set_tests_properties(v1_parity_row33_sessions_in_a_tab PROPERTIES TIMEOUT 60 LABELS "v1-parity;v1-parity-expected-fail")
else()
    message(FATAL_ERROR "v1-parity row-33: nexus_game_views is required")
endif()
