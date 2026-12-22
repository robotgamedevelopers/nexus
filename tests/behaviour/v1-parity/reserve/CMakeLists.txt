# v1-parity behaviour test for nexus_reserve (tests/fixtures/v1-parity/reserve). Added by the app's test tree:
#   add_subdirectory(${PROJECT_SOURCE_DIR}/../tests/behaviour/v1-parity/reserve ${CMAKE_CURRENT_BINARY_DIR}/v1-parity-reserve)
# Expected to fail on v2 until nexus_reserve is ported (label v1-parity).
add_executable(v1_parity_reserve_test reserve_parity_test.cpp)
target_link_libraries(v1_parity_reserve_test PRIVATE nexus_app_broker)
target_compile_definitions(v1_parity_reserve_test PRIVATE
    NEXUS_RESERVE_PARITY_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/../../../fixtures/v1-parity/reserve/cases.json"
    NEXUS_V1_PARITY_RESERVE_BIN="${CMAKE_CURRENT_SOURCE_DIR}")
if(DEFINED test_warnings)
    target_compile_options(v1_parity_reserve_test PRIVATE ${test_warnings})
endif()
add_test(NAME v1_parity_reserve COMMAND v1_parity_reserve_test)
set_tests_properties(v1_parity_reserve PROPERTIES LABELS "v1-parity;v1-parity-expected-fail")
