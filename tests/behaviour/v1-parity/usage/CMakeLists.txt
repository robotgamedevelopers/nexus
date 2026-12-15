# v1 parity, /usage: the acceptance test for tests/fixtures/v1-parity/usage/cases.json against v2's session commands.
# Added from app/CMakeLists.txt's NEXUS_APP_TESTS block (see the fixture card's report, "for Stella"); needs the
# nexus_app_drivers target. Expected to fail on v2 until /usage is ported (rowan/v2w-p-usage).
if(NOT TARGET nexus_app_drivers)
    message(STATUS "v1_parity_usage: nexus_app_drivers is not built here; test not registered")
    return()
endif()

set(v1_parity_usage_root ${CMAKE_CURRENT_SOURCE_DIR}/../../../..)
add_executable(v1_parity_usage_test usage_parity_test.cpp)
target_link_libraries(v1_parity_usage_test PRIVATE nexus_app_drivers)
target_compile_definitions(v1_parity_usage_test PRIVATE
    NEXUS_V1_PARITY_USAGE_CASES="${v1_parity_usage_root}/tests/fixtures/v1-parity/usage/cases.json")
if(MSVC)
    target_compile_options(v1_parity_usage_test PRIVATE /W4 /WX /permissive- /utf-8)
else()
    target_compile_options(v1_parity_usage_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

add_test(NAME behaviour_v1_parity_usage COMMAND v1_parity_usage_test)
set_tests_properties(behaviour_v1_parity_usage PROPERTIES LABELS "behaviour;v1-parity" TIMEOUT 60)
