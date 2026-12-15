# v1-parity acceptance test, card v2w-fix-health: nexus_health and nexus_version through v2's MCP broker, compared with
# v1's answers (tests/fixtures/v1-parity/health). Expected to fail until the port lands (see the test's header).
#
# Two ways in:
#   - from the v2 build, once the top level adds this directory (add_subdirectory(tests/behaviour/v1-parity/health)
#     inside the UNIFIED block, after add_subdirectory(app)): it reuses the nexus_app_broker target;
#   - alone: cmake -S tests/behaviour/v1-parity/health -B build-v1-parity-health && cmake --build ... &&
#     ctest --test-dir build-v1-parity-health: it builds app/ (engine off, its own tests off) for nexus_app_broker.
cmake_minimum_required(VERSION 3.20)
if(NOT DEFINED PROJECT_NAME)
    project(nexus_v1_parity_health LANGUAGES CXX)
    set(CMAKE_CXX_STANDARD 17)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    enable_testing()
endif()

get_filename_component(_v1p_repo "${CMAKE_CURRENT_LIST_DIR}/../../../.." ABSOLUTE)
if(NOT TARGET nexus_app_broker)
    set(NEXUS_APP_TESTS OFF CACHE BOOL "" FORCE)
    set(NEXUS_UNIFIED_ENGINE OFF CACHE BOOL "" FORCE)
    add_subdirectory("${_v1p_repo}/app" app_build EXCLUDE_FROM_ALL)
endif()

add_executable(v1_parity_health_test v1_parity_health_test.cpp)
target_link_libraries(v1_parity_health_test PRIVATE nexus_app_broker)
target_compile_definitions(v1_parity_health_test PRIVATE
    NEXUS_V1_PARITY_FIXTURES="${_v1p_repo}/tests/fixtures/v1-parity/health")
if(MSVC)
    target_compile_options(v1_parity_health_test PRIVATE /W4 /WX /permissive- /utf-8)
else()
    target_compile_options(v1_parity_health_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
add_test(NAME v1_parity_health_test COMMAND v1_parity_health_test)
# v1-parity: a port's acceptance test; red until its port lands, so per-commit CI can leave the label out (-LE v1-parity).
set_tests_properties(v1_parity_health_test PROPERTIES LABELS "v1-parity;behaviour")
