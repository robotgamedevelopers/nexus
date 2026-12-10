set(embed_test_warnings -Wall -Wextra -Wpedantic -Wswitch-enum -Werror)

# The trace walk is built for both the tests and the model checks.
add_executable(embed_outbox_walk outbox_walk.cpp)
target_link_libraries(embed_outbox_walk PRIVATE nexus_static)
target_compile_options(embed_outbox_walk PRIVATE ${embed_test_warnings})

if(NEXUS_EMBED_TESTS)
    # Unit: no clock, no sockets, no files, no processes.
    add_executable(embed_outbox_test outbox_test.cpp)
    target_link_libraries(embed_outbox_test PRIVATE nexus_static)
    target_compile_options(embed_outbox_test PRIVATE ${embed_test_warnings})
    add_test(NAME embed_outbox_unit COMMAND embed_outbox_test)
    set_tests_properties(embed_outbox_unit PROPERTIES LABELS unit TIMEOUT 60)

    add_executable(embed_mcp_core_test mcp_core_test.cpp)
    target_link_libraries(embed_mcp_core_test PRIVATE nexus_static)
    target_compile_options(embed_mcp_core_test PRIVATE ${embed_test_warnings})
    add_test(NAME embed_mcp_core_unit COMMAND embed_mcp_core_test)
    set_tests_properties(embed_mcp_core_unit PROPERTIES LABELS unit TIMEOUT 60)

    # Functional: real sockets on 127.0.0.1, real files, real (fake) CLI processes, dlopen of libnexus.
    add_executable(embed_fake_harness fake_harness.cpp)
    target_link_libraries(embed_fake_harness PRIVATE nexus_app_drivers)
    target_compile_options(embed_fake_harness PRIVATE ${embed_test_warnings})

    add_executable(embed_functional_test embed_functional.cpp)
    target_link_libraries(embed_functional_test PRIVATE nexus_static ${CMAKE_DL_LIBS})
    target_compile_options(embed_functional_test PRIVATE ${embed_test_warnings})
    target_compile_definitions(embed_functional_test PRIVATE
        NEXUS_SHARED_PATH="$<TARGET_FILE:nexus_embed_shared>"
        FAKE_HARNESS_PATH="$<TARGET_FILE:embed_fake_harness>")
    add_dependencies(embed_functional_test nexus_embed_shared embed_fake_harness)
    add_test(NAME embed_functional COMMAND embed_functional_test)
    set_tests_properties(embed_functional PROPERTIES LABELS functional TIMEOUT 300)

    # libnexus exports exactly its two entry points.
    add_test(NAME embed_exports COMMAND ${CMAKE_COMMAND} -DLIB=$<TARGET_FILE:nexus_embed_shared> -DAPPLE=${APPLE}
                                        -P ${PROJECT_SOURCE_DIR}/cmake/check_exports.cmake)
    set_tests_properties(embed_exports PROPERTIES LABELS unit TIMEOUT 60)

    # No Prax: sources, symbols and loaded libraries (cmake/check_no_prax.cmake).
    add_test(NAME embed_no_prax COMMAND ${CMAKE_COMMAND} -DLIB=$<TARGET_FILE:nexus_embed_shared> -DAPPLE=${APPLE}
                                        "-DSOURCES=${PROJECT_SOURCE_DIR}|${PROJECT_SOURCE_DIR}/../drivers|${PROJECT_SOURCE_DIR}/../store"
                                        -P ${PROJECT_SOURCE_DIR}/cmake/check_no_prax.cmake)
    set_tests_properties(embed_no_prax PROPERTIES LABELS unit TIMEOUT 60)

    # The example host, built both ways, run in its self-test mode (no CLI).
    add_test(NAME embed_fake_launcher_static COMMAND nexus_fake_launcher_static --self-test)
    set_tests_properties(embed_fake_launcher_static PROPERTIES LABELS functional TIMEOUT 120)

    # The example launcher, run against the built library in its self-test mode (no CLI).
    add_test(NAME embed_fake_launcher COMMAND nexus_fake_launcher --lib $<TARGET_FILE:nexus_embed_shared> --self-test)
    set_tests_properties(embed_fake_launcher PROPERTIES LABELS functional TIMEOUT 120)
endif()
