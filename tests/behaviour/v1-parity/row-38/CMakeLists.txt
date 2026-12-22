# v1 parity, PORTS row 38: session menu dots in the cursor colours (tests/fixtures/v1-parity/row-38).
# Needs the nexus_game_views target (scripts/views). Not wired into the build by this branch: add
# `add_subdirectory(${CMAKE_SOURCE_DIR}/tests/behaviour/v1-parity/row-38 v1-parity-row-38)` where scripts/views is added.
add_executable(nexus_v1_parity_row_38 session_menu_dots_test.cpp)
target_link_libraries(nexus_v1_parity_row_38 PRIVATE nexus_game_views)
target_compile_features(nexus_v1_parity_row_38 PRIVATE cxx_std_20)
add_test(NAME v1_parity_row_38_session_menu_dots
         COMMAND $<TARGET_FILE:nexus_v1_parity_row_38> --root "${CMAKE_SOURCE_DIR}")
set_tests_properties(v1_parity_row_38_session_menu_dots PROPERTIES LABELS "v1-parity;v1-parity-expected-fail")
set_tests_properties(v1_parity_row_38_session_menu_dots PROPERTIES TIMEOUT 60)
