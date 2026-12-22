# v1 parity, PORTS row 55 (entry at_ms). Not wired into the tree by this branch: add
#   add_subdirectory(tests/behaviour/v1-parity/row-55)
# after app/ is added in the top-level CMakeLists.txt. Expected to fail on v2 until row 55 is ported.
if(TARGET nexus_app_migration AND TARGET nexus_app_sync)
    add_executable(v1_parity_row55 row55_entry_time_test.cpp)
    target_link_libraries(v1_parity_row55 PRIVATE nexus_app_migration nexus_app_sync)
    add_test(NAME v1_parity_row55
             COMMAND v1_parity_row55 ${CMAKE_SOURCE_DIR}/tests/fixtures/v1-parity/row-55)
    set_tests_properties(v1_parity_row55 PROPERTIES LABELS "v1-parity;acceptance;v1-parity-expected-fail" TIMEOUT 60)
else()
    message(FATAL_ERROR "v1-parity row-55: nexus_app_migration and nexus_app_sync are required")
endif()
