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

# The inverse step's self-test: planted outcomes of a card built on v1_check.h (common/v1_check_planted.cpp) and of
# ctest's records, each judged by inverse_step.py. In the v1-parity gate; never marked.
add_executable(v1_parity_planted_card v1_check_planted.cpp)
if(MSVC)
    target_compile_options(v1_parity_planted_card PRIVATE /W4 /WX /permissive- /utf-8)
else()
    target_compile_options(v1_parity_planted_card PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
find_package(Python3 COMPONENTS Interpreter REQUIRED)
add_test(NAME v1_parity_inverse_selftest
         COMMAND ${Python3_EXECUTABLE} -I "${CMAKE_CURRENT_SOURCE_DIR}/../inverse_step_selftest.py"
                 --planted $<TARGET_FILE:v1_parity_planted_card>)
set_tests_properties(v1_parity_inverse_selftest PROPERTIES LABELS "v1-parity;unit" TIMEOUT 120)
