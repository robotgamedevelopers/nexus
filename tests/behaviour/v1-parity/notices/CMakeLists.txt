# v1-parity acceptance test, card "notices" (see notices_parity_test.cpp). Added with
#   add_subdirectory(${PROJECT_SOURCE_DIR}/tests/behaviour/v1-parity/notices ...)
# from the tree that defines nexus_app_broker; it is expected to fail on v2 until notify and friend notices are ported.
add_executable(v1_parity_notices_test notices_parity_test.cpp)
target_link_libraries(v1_parity_notices_test PRIVATE nexus_app_broker)
target_compile_definitions(v1_parity_notices_test PRIVATE
    NEXUS_V1_PARITY_NOTICES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../../../fixtures/v1-parity/notices")
add_test(NAME v1_parity_notices COMMAND v1_parity_notices_test)
set_tests_properties(v1_parity_notices PROPERTIES LABELS "v1-parity;v1-parity-expected-fail")
