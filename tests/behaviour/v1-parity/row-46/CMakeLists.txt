# v1-parity acceptance, PORTS row 46 (main PR #1029): a session's output window state goes with the session.
# Needs the A11 window library (app/window, target nexus_app_window). Not wired into the top-level build by this
# branch (one writer per path): add `add_subdirectory(tests/behaviour/v1-parity/row-46)` after app/ is added.
# Expected to FAIL on v2 today (see tests/fixtures/v1-parity/row-46/README.md); labelled v1-parity so a tier can
# select or exclude it.
if(TARGET nexus_app_window)
    add_executable(v1parity_row46 row46_session_output_test.cpp)
    target_link_libraries(v1parity_row46 PRIVATE nexus_app_window)
    target_compile_definitions(v1parity_row46 PRIVATE
        NEXUS_ROW46_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/../../../fixtures/v1-parity/row-46/cases.txt")
    add_test(NAME v1parity_row46 COMMAND v1parity_row46)
    set_tests_properties(v1parity_row46 PROPERTIES LABELS "v1-parity;behaviour" TIMEOUT 60)
endif()

if(TARGET nexus_app_window)
    add_executable(v1parity_row46_lifecycle session_output_lifecycle_test.cpp)
    target_link_libraries(v1parity_row46_lifecycle PRIVATE nexus_app_window)
    add_test(NAME v1parity_row46_lifecycle COMMAND v1parity_row46_lifecycle)
    set_tests_properties(v1parity_row46_lifecycle PROPERTIES LABELS "v1-parity;behaviour" TIMEOUT 60)
endif()
