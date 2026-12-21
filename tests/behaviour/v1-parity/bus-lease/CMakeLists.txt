# v1 parity, bus-lease: at-most-once bus delivery across the delivery lease (state.md H3).
# Fixture: tests/fixtures/v1-parity/bus-lease. Registered by the v1-parity suite under NEXUS_V1_PARITY_TESTS.
add_executable(v1parity_bus_lease_test bus_lease_parity_test.cpp)
target_link_libraries(v1parity_bus_lease_test PRIVATE nexus_app_engine)
target_compile_definitions(v1parity_bus_lease_test PRIVATE
    NEXUS_V1_PARITY_BUS_LEASE_DIR="${CMAKE_SOURCE_DIR}/tests/fixtures/v1-parity/bus-lease")
if(MSVC)
    target_compile_options(v1parity_bus_lease_test PRIVATE /W4 /WX /permissive- /utf-8)
else()
    target_compile_options(v1parity_bus_lease_test PRIVATE -Wall -Wextra -Wpedantic -Werror -Wswitch-enum)
endif()
add_test(NAME v1parity_bus_lease_test COMMAND v1parity_bus_lease_test)
set_tests_properties(v1parity_bus_lease_test PROPERTIES LABELS "v1parity;behaviour" TIMEOUT 60)
