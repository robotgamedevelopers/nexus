# v1-parity behaviour test, card child-batch: v2's nexus_child_batch for Grok against v1's recorded behaviour
# (tests/fixtures/v1-parity/child-batch). Added from the top level in the v2 UNIFIED build, after app/:
#   add_subdirectory(tests/behaviour/v1-parity/child-batch)
if(NOT TARGET nexus_app_broker OR NOT TARGET nexus_app_drivers_base)
    message(STATUS "v1-parity child-batch: no nexus_app_broker or nexus_app_drivers_base target; test not built")
    return()
endif()

add_executable(v1_parity_child_batch_test
    binding.h
    v2_binding.cpp
    child_batch_parity_test.cpp)
target_include_directories(v1_parity_child_batch_test PRIVATE ${PROJECT_SOURCE_DIR})
target_compile_definitions(v1_parity_child_batch_test PRIVATE
    NEXUS_V1_PARITY_CHILD_BATCH_CASES="${PROJECT_SOURCE_DIR}/tests/fixtures/v1-parity/child-batch/cases.json"
    NEXUS_CURRENT_CHILD_BATCH_CASES="${PROJECT_SOURCE_DIR}/tests/fixtures/v1-parity/child-batch/current.json")
target_link_libraries(v1_parity_child_batch_test PRIVATE nexus_app_broker nexus_app_drivers_base)
if(MSVC)
    target_compile_options(v1_parity_child_batch_test PRIVATE /W4 /WX /permissive- /utf-8)
else()
    target_compile_options(v1_parity_child_batch_test PRIVATE -Wall -Wextra -Wpedantic -Wswitch-enum -Werror)
endif()
add_test(NAME v1_parity_child_batch COMMAND v1_parity_child_batch_test)
set_tests_properties(v1_parity_child_batch PROPERTIES LABELS "v1-parity")
add_test(NAME child_batch_current_v1 COMMAND v1_parity_child_batch_test --current-v1)
set_tests_properties(child_batch_current_v1 PROPERTIES LABELS "behaviour")
