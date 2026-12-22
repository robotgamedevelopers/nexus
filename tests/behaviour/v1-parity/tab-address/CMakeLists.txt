# v1 parity, card tab-address: nexus_bus_send addressing, reply_to and receipt lines through v2's MCP surface.
# Included from the root CMakeLists.txt where v2's app/ is built (one line, proposed to Stella in the card's report):
#   add_subdirectory(tests/behaviour/v1-parity/tab-address)
# Labelled v1-parity and v1-parity-expected-fail until the port lands: it fails on v2 today by design.
add_executable(v1_parity_tab_address_test tab_address_parity_test.cpp)
target_link_libraries(v1_parity_tab_address_test PRIVATE nexus_app_engine)
if(MSVC)
    target_compile_options(v1_parity_tab_address_test PRIVATE /W4 /WX /permissive- /utf-8)
else()
    target_compile_options(v1_parity_tab_address_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
add_test(NAME v1_parity_tab_address_test
         COMMAND v1_parity_tab_address_test
                 ${CMAKE_CURRENT_SOURCE_DIR}/../../../fixtures/v1-parity/tab-address/cases.json)
set_tests_properties(v1_parity_tab_address_test PROPERTIES LABELS "v1-parity;v1-parity-expected-fail" TIMEOUT 60)
