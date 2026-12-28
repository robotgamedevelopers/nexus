# v1-parity acceptance test, card "notices" (see notices_parity_test.cpp). Added with
#   add_subdirectory(${PROJECT_SOURCE_DIR}/tests/behaviour/v1-parity/notices ...)
# from the tree that defines nexus_app_broker; it is expected to fail on v2 until notify and friend notices are ported.
add_executable(v1_parity_notices_test notices_parity_test.cpp)
target_link_libraries(v1_parity_notices_test PRIVATE nexus_app_broker)
target_compile_definitions(v1_parity_notices_test PRIVATE
    NEXUS_V1_PARITY_NOTICES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../../../fixtures/v1-parity/notices")
# The replay seam: notes.jsonl and prompt.jsonl through v2's own FriendNotes and session manager.
add_executable(v1_parity_notices_replay notices_replay.cpp)
target_link_libraries(v1_parity_notices_replay PRIVATE nexus_app_engine nexus_app_broker)
add_dependencies(v1_parity_notices_test v1_parity_notices_replay)
add_test(NAME v1_parity_notices COMMAND v1_parity_notices_test)
set_tests_properties(v1_parity_notices PROPERTIES LABELS "v1-parity;v1-parity-expected-fail")
set_property(TEST v1_parity_notices APPEND PROPERTY
    ENVIRONMENT "NEXUS_V2_NOTICES_REPLAY=$<TARGET_FILE:v1_parity_notices_replay>")
