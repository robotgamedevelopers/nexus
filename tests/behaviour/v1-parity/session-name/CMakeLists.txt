# v1 parity, card session-name: v1's `name` and `show sessions` (nexus_bus_status) driven through v2's MCP surface,
# from tests/fixtures/v1-parity/session-name. Expected to fail on v2 until the port provides the session seam
# (v2_session_seam.h): a target `nexus_v1_parity_session_seam`, defined before this directory is added.
add_executable(v1_parity_session_name_test session_name_parity_test.cpp)
target_link_libraries(v1_parity_session_name_test PRIVATE nexus_app_broker)
target_include_directories(v1_parity_session_name_test PRIVATE ${CMAKE_CURRENT_LIST_DIR}/../../../..)
target_compile_definitions(v1_parity_session_name_test PRIVATE
    NEXUS_V1_PARITY_FIXTURE="${CMAKE_CURRENT_LIST_DIR}/../../../fixtures/v1-parity/session-name/cases.json")
if(TARGET nexus_v1_parity_session_seam)
    target_link_libraries(v1_parity_session_name_test PRIVATE nexus_v1_parity_session_seam)
    target_compile_definitions(v1_parity_session_name_test PRIVATE NEXUS_V1_PARITY_SESSION_SEAM=1)
endif()
if(MSVC)
    target_compile_options(v1_parity_session_name_test PRIVATE /W4 /WX /permissive- /utf-8)
else()
    target_compile_options(v1_parity_session_name_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
add_test(NAME v1_parity_session_name COMMAND v1_parity_session_name_test)
set_tests_properties(v1_parity_session_name PROPERTIES LABELS "v1-parity;v1-parity-expected-fail")
