# app layers A1+A7 tests: unit, real dlopen, MCP broker security/PQ/audit tests, model walks, and planted checks.
set(test_warnings ${app_warnings})
if(MSVC)
    set(test_definitions _CRT_SECURE_NO_WARNINGS)
endif()

function(app_add_mock_module name kind_macro)
    add_library(${name} SHARED mock_modules.cpp)
    target_compile_definitions(${name} PRIVATE ${test_definitions} NEXUS_APP_MODULE_EXPORTS ${kind_macro}=1)
    target_link_libraries(${name} PRIVATE nexus_core_interface)
    target_include_directories(${name} PRIVATE ${PROJECT_SOURCE_DIR}/..)
    target_compile_options(${name} PRIVATE ${test_warnings})
    set_target_properties(${name} PROPERTIES
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
endfunction()

app_add_mock_module(app_test_bad_major MOCK_KIND_BAD_MAJOR)
app_add_mock_module(app_test_newer_minor MOCK_KIND_NEWER_MINOR)
app_add_mock_module(app_test_bad_abi MOCK_KIND_BAD_ABI)
app_add_mock_module(app_test_bad_schema MOCK_KIND_BAD_SCHEMA)
app_add_mock_module(app_test_missing_sym MOCK_KIND_MISSING_SYM)
app_add_mock_module(app_test_v2_additive MOCK_KIND_V2_ADDITIVE)
app_add_mock_module(app_test_v3_breaking MOCK_KIND_V3_BREAKING)

add_executable(app_runtime_test runtime_test.cpp)
target_link_libraries(app_runtime_test PRIVATE nexus_app_runtime)
target_include_directories(app_runtime_test PRIVATE ${PROJECT_SOURCE_DIR}/../core)
target_compile_options(app_runtime_test PRIVATE ${test_warnings})
target_compile_definitions(app_runtime_test PRIVATE
    ${test_definitions}
    NEXUS_TEST_REAL_MODULE="$<TARGET_FILE:nexus_application>"
    NEXUS_TEST_BAD_MAJOR_MODULE="$<TARGET_FILE:app_test_bad_major>"
    NEXUS_TEST_NEWER_MINOR_MODULE="$<TARGET_FILE:app_test_newer_minor>"
    NEXUS_TEST_BAD_ABI_MODULE="$<TARGET_FILE:app_test_bad_abi>"
    NEXUS_TEST_BAD_SCHEMA_MODULE="$<TARGET_FILE:app_test_bad_schema>"
    NEXUS_TEST_MISSING_SYM_MODULE="$<TARGET_FILE:app_test_missing_sym>"
    NEXUS_TEST_V2_ADDITIVE_MODULE="$<TARGET_FILE:app_test_v2_additive>"
    NEXUS_TEST_V3_BREAKING_MODULE="$<TARGET_FILE:app_test_v3_breaking>")
add_dependencies(app_runtime_test
    nexus_application
    app_test_bad_major
    app_test_newer_minor
    app_test_bad_abi
    app_test_bad_schema
    app_test_missing_sym
    app_test_v2_additive
    app_test_v3_breaking)

add_test(NAME app_runtime_test COMMAND app_runtime_test)

add_executable(app_broker_test broker_test.cpp)
target_compile_definitions(app_broker_test PRIVATE ${test_definitions})
target_link_libraries(app_broker_test PRIVATE nexus_app_broker)
target_include_directories(app_broker_test PRIVATE ${PROJECT_SOURCE_DIR}/../core)
target_compile_options(app_broker_test PRIVATE ${test_warnings})
add_test(NAME app_broker_test COMMAND app_broker_test)

add_test(NAME app_host_check_only
    COMMAND $<TARGET_FILE:nexus_app_host> server --check-only --module $<TARGET_FILE:nexus_application>)
add_test(NAME app_host_check_bad_major
    COMMAND $<TARGET_FILE:nexus_app_host> window --check-only --module $<TARGET_FILE:app_test_bad_major>)
set_tests_properties(app_host_check_bad_major PROPERTIES WILL_FAIL TRUE)

add_test(NAME app_broker_host_check
    COMMAND $<TARGET_FILE:nexus_broker_host> --ai emma --owner glenn --org mas-bandwidth --session check-1)

add_executable(app_runtime_walk runtime_walk.cpp)
target_compile_definitions(app_runtime_walk PRIVATE ${test_definitions})
target_link_libraries(app_runtime_walk PRIVATE nexus_app_runtime)
target_include_directories(app_runtime_walk PRIVATE ${PROJECT_SOURCE_DIR}/../core)
target_compile_options(app_runtime_walk PRIVATE ${test_warnings})

add_executable(app_broker_walk broker_walk.cpp)
target_compile_definitions(app_broker_walk PRIVATE ${test_definitions})
target_link_libraries(app_broker_walk PRIVATE nexus_app_broker)
target_include_directories(app_broker_walk PRIVATE ${PROJECT_SOURCE_DIR}/../core)
target_compile_options(app_broker_walk PRIVATE ${test_warnings})

add_custom_target(app_test_suite
    DEPENDS app_runtime_test app_broker_test app_runtime_walk app_broker_walk
            nexus_application nexus_app_host nexus_broker_host)

if(NEXUS_APP_FUZZ)
    add_executable(app_broker_fuzz fuzz_broker_jsonrpc.cpp)
    target_compile_definitions(app_broker_fuzz PRIVATE ${test_definitions})
    target_link_libraries(app_broker_fuzz PRIVATE nexus_app_broker)
    target_include_directories(app_broker_fuzz PRIVATE ${PROJECT_SOURCE_DIR}/../core)
    target_compile_options(app_broker_fuzz PRIVATE ${test_warnings} -fsanitize=fuzzer,address,undefined)
    target_link_options(app_broker_fuzz PRIVATE -fsanitize=fuzzer,address,undefined)
endif()

# ---- Planted runtime hygiene (no Node/TS/Python/Prax/OpenSSL) and line-budget check tests ----

set(expect_script ${PROJECT_SOURCE_DIR}/../core/tests/expect_refusal.cmake)
function(app_check_test name expect_text)
    string(REPLACE ";" "|" command "${ARGN}")
    add_test(NAME ${name} COMMAND ${CMAKE_COMMAND} "-DCOMMAND=${command}" "-DEXPECT=${expect_text}" -P ${expect_script})
    set_tests_properties(${name} PROPERTIES LABELS check)
endfunction()

set(size_script ${PROJECT_SOURCE_DIR}/cmake/app_size.cmake)
set(inputs_script ${PROJECT_SOURCE_DIR}/cmake/app_inputs_check.cmake)

app_check_test(app_size_planted "past its budget of 10"
    ${CMAKE_COMMAND} -DROOT=${PROJECT_SOURCE_DIR} -DBUDGET=10 -P ${size_script})
app_check_test(app_size_planted_row "past its row of 10"
    ${CMAKE_COMMAND} -DROOT=${PROJECT_SOURCE_DIR} -DROWS=runtime=10 -P ${size_script})
app_check_test(app_size_planted_broker_row "past its row of 10"
    ${CMAKE_COMMAND} -DROOT=${PROJECT_SOURCE_DIR} -DROWS=broker=10 -P ${size_script})
app_check_test(app_inputs_planted_py "forbidden runtime script"
    ${CMAKE_COMMAND} -DCHECK_FILES=broker/mcp_server.cpp,broker/helper.py -P ${inputs_script})
app_check_test(app_inputs_planted_js "forbidden runtime script"
    ${CMAKE_COMMAND} -DCHECK_FILES=broker/mcp_server.cpp,broker/ui.js -P ${inputs_script})
app_check_test(app_inputs_planted_ts "forbidden runtime script"
    ${CMAKE_COMMAND} -DCHECK_FILES=broker/mcp_server.cpp,broker/app.ts -P ${inputs_script})
app_check_test(app_inputs_planted_node_cmd "forbidden runtime invocation"
    ${CMAKE_COMMAND} "-DCHECK_COMMAND=node worker.js" -P ${inputs_script})
app_check_test(app_inputs_planted_python_cmd "forbidden runtime invocation"
    ${CMAKE_COMMAND} "-DCHECK_COMMAND=python3 worker.py" -P ${inputs_script})
app_check_test(app_inputs_planted_prax "links no Prax"
    ${CMAKE_COMMAND} -DPLATFORM=${app_platform} -DLIBRARIES=libc.so.6,libprax.so -P ${inputs_script})
app_check_test(app_inputs_planted_ssl "forbidden in app runtime A1"
    ${CMAKE_COMMAND} -DPLATFORM=linux -DLIBRARIES=libc.so.6,libssl.so.3 -P ${inputs_script})
app_check_test(app_inputs_planted_other "not on app A1 list"
    ${CMAKE_COMMAND} -DPLATFORM=linux -DLIBRARIES=libc.so.6,libgtk-4.so.1 -P ${inputs_script})

app_check_test(app_inputs_planted_prax_san "links no Prax"
    ${CMAKE_COMMAND} -DPLATFORM=linux -DSANITIZED=ON -DLIBRARIES=libc.so.6,libasan.so.8,libprax.so -P ${inputs_script})
app_check_test(app_inputs_planted_san_unflagged "not on app A1 list"
    ${CMAKE_COMMAND} -DPLATFORM=linux -DLIBRARIES=libc.so.6,libasan.so.8 -P ${inputs_script})

add_test(NAME app_inputs_allowed
    COMMAND ${CMAKE_COMMAND} -DPLATFORM=linux -DLIBRARIES=libc.so.6,libstdc++.so.6,libdl.so.2,libm.so.6 -P ${inputs_script})
add_test(NAME app_inputs_allowed_san_linux
    COMMAND ${CMAKE_COMMAND} -DPLATFORM=linux -DSANITIZED=ON
    -DLIBRARIES=libc.so.6,libstdc++.so.6,libdl.so.2,libm.so.6,libasan.so.8,libubsan.so.1 -P ${inputs_script})
add_test(NAME app_inputs_allowed_san_macos
    COMMAND ${CMAKE_COMMAND} -DPLATFORM=apple -DSANITIZED=ON
    -DLIBRARIES=/usr/lib/libsystem.b.dylib,/usr/lib/libc++.1.dylib,@rpath/libclang_rt.asan_osx_dynamic.dylib
    -P ${inputs_script})
add_test(NAME app_inputs_command_allowed
    COMMAND ${CMAKE_COMMAND} "-DCHECK_COMMAND=nexus_app_host server" -P ${inputs_script})
add_test(NAME app_inputs_broker_command_allowed
    COMMAND ${CMAKE_COMMAND} "-DCHECK_COMMAND=nexus_broker_host --ai emma" -P ${inputs_script})
set_tests_properties(app_inputs_allowed app_inputs_allowed_san_linux app_inputs_allowed_san_macos
    app_inputs_command_allowed app_inputs_broker_command_allowed PROPERTIES LABELS check)

app_check_test(app_broker_host_refuse_unauth_admin "AUTH REFUSED"
    $<TARGET_FILE:nexus_broker_host> --ai emma --owner glenn --session check-unauth --admin)
app_check_test(app_broker_host_refuse_unauth_stdio "AUTH REFUSED"
    $<TARGET_FILE:nexus_broker_host> --ai emma --owner glenn --session check-unauth --stdio)
