# v1 parity, nexus_source: v2's MCP surface answered against v1's behaviour (source_parity_test.cpp).
# Wired from the top-level CMakeLists.txt's UNIFIED block, after add_subdirectory(app):
#     add_subdirectory(tests/behaviour/v1-parity/source)
# Expected to fail on v2 until nexus_source is ported (label v1-parity, so per-commit CI can leave it out with
# -LE v1-parity until then).
if(NOT TARGET nexus_app_broker)
    message(STATUS "v1-parity source: nexus_app_broker not built here; skipped")
    return()
endif()

if(MSVC)
    set(v1_parity_warnings /W4 /WX /permissive- /utf-8)
else()
    set(v1_parity_warnings -Wall -Wextra -Wpedantic -Werror -Wswitch-enum)
endif()

add_executable(v1_parity_source_test source_parity_test.cpp)
target_link_libraries(v1_parity_source_test PRIVATE nexus_app_broker)
target_compile_options(v1_parity_source_test PRIVATE ${v1_parity_warnings})
target_compile_definitions(v1_parity_source_test PRIVATE NEXUS_V1_PARITY_REPO_ROOT="${PROJECT_SOURCE_DIR}")
add_test(NAME v1_parity_source_test COMMAND v1_parity_source_test)
set_tests_properties(v1_parity_source_test PROPERTIES LABELS "v1-parity;behaviour;v1-parity-expected-fail")
