# Refusals in overrides.h (apply_step_answers). Not a recorded suite.
add_executable(v1_parity_answer_keys_test answer_keys_test.cpp)
target_link_libraries(v1_parity_answer_keys_test PRIVATE nexus_app_broker)
target_include_directories(v1_parity_answer_keys_test PRIVATE ${CMAKE_SOURCE_DIR})
if(MSVC)
    target_compile_options(v1_parity_answer_keys_test PRIVATE /W4 /WX /permissive- /utf-8)
else()
    target_compile_options(v1_parity_answer_keys_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
add_test(NAME v1_parity_answer_keys COMMAND v1_parity_answer_keys_test)
# In the v1-parity gate. The refusals pass; do not mark v1-parity-expected-fail.
set_tests_properties(v1_parity_answer_keys PROPERTIES LABELS "v1-parity;unit")
