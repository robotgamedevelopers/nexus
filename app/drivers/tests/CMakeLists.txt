if(MSVC)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        set(app_drivers_test_warnings /W4 /WX /permissive- /utf-8 -Wswitch-enum)
    else()
        set(app_drivers_test_warnings /W4 /WX /permissive- /utf-8 /w44061 /w44062)
    endif()
else()
    set(app_drivers_test_warnings -Wall -Wextra -Wpedantic -Wswitch-enum -Werror)
endif()

add_executable(app_drivers_walk drivers_walk.cpp)
target_link_libraries(app_drivers_walk PRIVATE nexus_app_drivers_mock_on)
target_compile_options(app_drivers_walk PRIVATE ${app_drivers_test_warnings})

# The Grok child batch's trace walk (models/GrokChildBatchTrace.tla).
add_executable(app_drivers_grok_batch_walk grok_batch_walk.cpp)
target_link_libraries(app_drivers_grok_batch_walk PRIVATE nexus_app_drivers)
target_compile_options(app_drivers_grok_batch_walk PRIVATE ${app_drivers_test_warnings})

if(APP_DRIVERS_TESTS)
    add_executable(fake_vendor_cli fake_vendor_cli.cpp)
    target_link_libraries(fake_vendor_cli PRIVATE nexus_app_drivers)
    target_compile_options(fake_vendor_cli PRIVATE ${app_drivers_test_warnings})

    add_executable(app_drivers_test drivers_test.cpp)
    target_link_libraries(app_drivers_test PRIVATE nexus_app_drivers_mock_on)
    target_compile_options(app_drivers_test PRIVATE ${app_drivers_test_warnings})
    target_compile_definitions(app_drivers_test PRIVATE
        FAKE_VENDOR_CLI_PATH="$<TARGET_FILE:fake_vendor_cli>"
    )

    add_test(NAME app_drivers_unit COMMAND app_drivers_test --unit)
    set_tests_properties(app_drivers_unit PROPERTIES LABELS unit TIMEOUT 60)

    add_test(NAME app_drivers_functional COMMAND app_drivers_test --functional)
    set_tests_properties(app_drivers_functional PROPERTIES LABELS functional TIMEOUT 60)

    # The same source against the library as shipped (no NEXUS_DRIVERS_MOCK_HARNESS): a non-admin Mock session is
    # refused at start and nothing is spawned; the admin seat's still starts.
    add_executable(app_drivers_mock_refused_test drivers_test.cpp)
    target_link_libraries(app_drivers_mock_refused_test PRIVATE nexus_app_drivers)
    target_compile_options(app_drivers_mock_refused_test PRIVATE ${app_drivers_test_warnings})
    target_compile_definitions(app_drivers_mock_refused_test PRIVATE
        FAKE_VENDOR_CLI_PATH="$<TARGET_FILE:fake_vendor_cli>"
    )
    # The Grok child batch (nexus_child_batch): state, ledger, restart, end reasons, worker session/new.
    add_executable(app_drivers_grok_batch_test grok_batch_test.cpp)
    target_link_libraries(app_drivers_grok_batch_test PRIVATE nexus_app_drivers)
    target_compile_options(app_drivers_grok_batch_test PRIVATE ${app_drivers_test_warnings})
    add_test(NAME app_drivers_grok_batch COMMAND app_drivers_grok_batch_test)
    set_tests_properties(app_drivers_grok_batch PROPERTIES LABELS unit TIMEOUT 60)

    add_test(NAME app_drivers_mock_refused COMMAND app_drivers_mock_refused_test --mock-refused)
    set_tests_properties(app_drivers_mock_refused PROPERTIES LABELS unit TIMEOUT 60)
endif()
