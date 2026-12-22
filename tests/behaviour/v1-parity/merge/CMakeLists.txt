# v1-parity acceptance test of /merge (card merge): tests/fixtures/v1-parity/merge/cases.json against v2.
# Added from the v2 top level after app/ (add_subdirectory(tests/behaviour/v1-parity/merge)), where the target
# nexus_app_broker exists. It is expected to fail until the port provides nexus_merge_parity_adapter
# (merge_parity_adapter.h): ctest label v1-parity, so a run can select or leave out these tests.
get_filename_component(v1_parity_merge_root "${CMAKE_CURRENT_SOURCE_DIR}/../../../.." ABSOLUTE)
add_executable(v1_parity_merge_test merge_parity_test.cpp)
target_link_libraries(v1_parity_merge_test PRIVATE nexus_app_broker)
target_include_directories(v1_parity_merge_test PRIVATE ${v1_parity_merge_root})
target_compile_definitions(v1_parity_merge_test PRIVATE
    NEXUS_MERGE_FIXTURE="${v1_parity_merge_root}/tests/fixtures/v1-parity/merge/cases.json")
if(TARGET nexus_merge_parity_adapter)
    target_link_libraries(v1_parity_merge_test PRIVATE nexus_merge_parity_adapter)
    target_compile_definitions(v1_parity_merge_test PRIVATE NEXUS_V2_MERGE_PARITY_ADAPTER=1)
endif()
add_test(NAME v1_parity_merge COMMAND v1_parity_merge_test)
set_tests_properties(v1_parity_merge PROPERTIES LABELS "v1-parity;v1-parity-expected-fail")
