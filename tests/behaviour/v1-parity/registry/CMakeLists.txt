# v1-parity behaviour test, card registry (nexus_registry, nexus_config): v2's MCP surface against v1's behaviour as
# data (tests/fixtures/v1-parity/registry). Expected to fail until the port lands, so it carries the v1-parity label
# and is added only where the build opts in (see README in the fixture directory for the wiring line).
get_filename_component(v1_parity_root "${CMAKE_CURRENT_SOURCE_DIR}/../../../.." ABSOLUTE)
add_executable(v1_parity_registry_test registry_parity_test.cpp)
target_link_libraries(v1_parity_registry_test PRIVATE nexus_app_broker)
target_include_directories(v1_parity_registry_test PRIVATE ${v1_parity_root} ${v1_parity_root}/core)
target_compile_definitions(v1_parity_registry_test PRIVATE
    NEXUS_V1_PARITY_REGISTRY_DIR="${v1_parity_root}/tests/fixtures/v1-parity/registry")
add_test(NAME v1_parity_registry COMMAND v1_parity_registry_test)
set_tests_properties(v1_parity_registry PROPERTIES LABELS "v1-parity")
