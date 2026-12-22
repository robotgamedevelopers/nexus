# v1 parity behaviour test for nexus_rough_edge (card rough-edge). Added from app/tests/CMakeLists.txt, where
# nexus_app_broker is a target:
#   add_subdirectory(${PROJECT_SOURCE_DIR}/../tests/behaviour/v1-parity/rough-edge
#                    ${CMAKE_CURRENT_BINARY_DIR}/v1-parity-rough-edge)
# Expected to fail on v2 until nexus_rough_edge is ported (see the test's header).
set(_fixture "${CMAKE_CURRENT_SOURCE_DIR}/../../../fixtures/v1-parity/rough-edge")
cmake_path(NORMAL_PATH _fixture)
add_executable(v1_parity_rough_edge_test rough_edge_parity_test.cpp)
target_compile_definitions(v1_parity_rough_edge_test PRIVATE NEXUS_V1_PARITY_ROUGH_EDGE_DIR="${_fixture}")
target_link_libraries(v1_parity_rough_edge_test PRIVATE nexus_app_broker)
add_test(NAME v1_parity_rough_edge_test COMMAND v1_parity_rough_edge_test)
set_tests_properties(v1_parity_rough_edge_test PROPERTIES LABELS "v1-parity;v1-parity-expected-fail")
