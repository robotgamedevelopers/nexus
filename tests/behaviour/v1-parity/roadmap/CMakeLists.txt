# v1-parity behaviour test for nexus_roadmap (tests/fixtures/v1-parity/roadmap). Included from app/tests/CMakeLists.txt
# (where nexus_app_broker is a target), e.g.:
#   add_subdirectory(${PROJECT_SOURCE_DIR}/../tests/behaviour/v1-parity/roadmap v1_parity_roadmap)
# Expected to fail until v2's nexus_roadmap keeps v1's behaviour; label v1-parity so CI can run it apart.
set(nexus_v1parity_root ${CMAKE_CURRENT_LIST_DIR}/../../../..)
add_executable(roadmap_v1_parity_test roadmap_v1_parity_test.cpp)
target_link_libraries(roadmap_v1_parity_test PRIVATE nexus_app_broker)
target_include_directories(roadmap_v1_parity_test PRIVATE ${nexus_v1parity_root} ${nexus_v1parity_root}/core)
target_compile_definitions(roadmap_v1_parity_test PRIVATE
    NEXUS_V1PARITY_ROADMAP_FIXTURE="${nexus_v1parity_root}/tests/fixtures/v1-parity/roadmap")
if(DEFINED NEXUS_V1PARITY_NOVA_BIN_DIR)
    target_compile_definitions(roadmap_v1_parity_test PRIVATE NEXUS_V1PARITY_NOVA_BIN_DIR="${NEXUS_V1PARITY_NOVA_BIN_DIR}")
endif()
add_test(NAME roadmap_v1_parity_test COMMAND roadmap_v1_parity_test)
set_tests_properties(roadmap_v1_parity_test PROPERTIES LABELS "v1-parity;v1-parity-expected-fail")
