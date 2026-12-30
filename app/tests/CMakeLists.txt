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
target_compile_definitions(app_broker_test PRIVATE ${test_definitions}
    NEXUS_DRIVER_CASES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../../tests/driver")
target_link_libraries(app_broker_test PRIVATE nexus_app_broker)
target_include_directories(app_broker_test PRIVATE ${PROJECT_SOURCE_DIR}/../core)
target_compile_options(app_broker_test PRIVATE ${test_warnings})
add_test(NAME app_broker_test COMMAND app_broker_test)

# Which repositories an AI's git reaches (app/broker/git_routes.h), against v1's shared cases.
add_executable(app_broker_git_routes_test git_routes_test.cpp)
target_compile_definitions(app_broker_git_routes_test PRIVATE ${test_definitions}
    NEXUS_GIT_HOST_CASES="${CMAKE_CURRENT_SOURCE_DIR}/../../tests/policy/git_host_cases.json")
target_link_libraries(app_broker_git_routes_test PRIVATE nexus_app_broker)
target_include_directories(app_broker_git_routes_test PRIVATE ${PROJECT_SOURCE_DIR}/.. ${PROJECT_SOURCE_DIR}/../core)
target_compile_options(app_broker_git_routes_test PRIVATE ${test_warnings})
add_test(NAME app_broker_git_routes_test COMMAND app_broker_git_routes_test)
set_tests_properties(app_broker_git_routes_test PROPERTIES LABELS unit TIMEOUT 60)

# project_shell's words and its place in the MCP server (app/broker/project_shell.h).
add_executable(app_broker_project_shell_test project_shell_unit_test.cpp)
target_compile_definitions(app_broker_project_shell_test PRIVATE ${test_definitions})
target_link_libraries(app_broker_project_shell_test PRIVATE nexus_app_broker)
target_include_directories(app_broker_project_shell_test PRIVATE ${PROJECT_SOURCE_DIR}/.. ${PROJECT_SOURCE_DIR}/../core)
target_compile_options(app_broker_project_shell_test PRIVATE ${test_warnings})
add_test(NAME app_broker_project_shell_test COMMAND app_broker_project_shell_test)
set_tests_properties(app_broker_project_shell_test PROPERTIES LABELS unit TIMEOUT 60)

add_executable(app_tools_real_test tools_real_test.cpp)
target_compile_definitions(app_tools_real_test PRIVATE ${test_definitions}
    NEXUS_TOOLS_REAL_ASSETS="${CMAKE_CURRENT_SOURCE_DIR}/../../tools/toolkit/assets"
    NEXUS_TOOLS_REAL_WS="${CMAKE_CURRENT_SOURCE_DIR}/../../tests/fixtures/v1-parity/ws-tools")
target_link_libraries(app_tools_real_test PRIVATE nexus_app_broker)
target_include_directories(app_tools_real_test PRIVATE ${PROJECT_SOURCE_DIR}/../core)
target_compile_options(app_tools_real_test PRIVATE ${test_warnings})
add_test(NAME app_tools_real_test COMMAND app_tools_real_test)
set_tests_properties(app_tools_real_test PROPERTIES LABELS unit TIMEOUT 60)

# The house's tools (nexus_asked, nexus_rough_edge, nexus_source) and nexus_source grep's own regular expressions.
add_executable(app_house_tools_test house_tools_test.cpp)
target_compile_definitions(app_house_tools_test PRIVATE ${test_definitions})
target_link_libraries(app_house_tools_test PRIVATE nexus_app_broker)
target_include_directories(app_house_tools_test PRIVATE ${PROJECT_SOURCE_DIR}/../core)
target_compile_options(app_house_tools_test PRIVATE ${test_warnings})
add_test(NAME app_house_tools_test COMMAND app_house_tools_test)
set_tests_properties(app_house_tools_test PROPERTIES LABELS unit TIMEOUT 60)

# A tool's answer too large for one turn (app/broker/long_answer.h). Files under its own working directory.
add_executable(app_long_answer_test long_answer_test.cpp)
target_compile_definitions(app_long_answer_test PRIVATE ${test_definitions})
target_link_libraries(app_long_answer_test PRIVATE nexus_app_broker)
target_include_directories(app_long_answer_test PRIVATE ${PROJECT_SOURCE_DIR}/../core)
target_compile_options(app_long_answer_test PRIVATE ${test_warnings})
add_test(NAME app_long_answer_test COMMAND app_long_answer_test)
set_tests_properties(app_long_answer_test PROPERTIES LABELS unit TIMEOUT 60)

# nexus_ssh action login (app/broker/ssh_login.h): v1.0.80's test_ssh_login.py, ported. Files under its own working
# directory, ssh a recording runner: no clock, socket or network.
add_executable(app_broker_ssh_login_test broker_ssh_login_test.cpp)
target_compile_definitions(app_broker_ssh_login_test PRIVATE ${test_definitions})
target_link_libraries(app_broker_ssh_login_test PRIVATE nexus_app_broker)
target_include_directories(app_broker_ssh_login_test PRIVATE ${PROJECT_SOURCE_DIR}/../core)
target_compile_options(app_broker_ssh_login_test PRIVATE ${test_warnings})
add_test(NAME app_broker_ssh_login_test COMMAND app_broker_ssh_login_test)
set_tests_properties(app_broker_ssh_login_test PROPERTIES LABELS unit TIMEOUT 60)

add_executable(app_ui_tool_test ui_tool_test.cpp)
target_compile_definitions(app_ui_tool_test PRIVATE ${test_definitions})
target_link_libraries(app_ui_tool_test PRIVATE nexus_app_broker)
target_compile_options(app_ui_tool_test PRIVATE ${test_warnings})
if(TARGET nexus_app_starlark)
    target_link_libraries(app_ui_tool_test PRIVATE nexus_app_starlark)
    target_compile_definitions(app_ui_tool_test PRIVATE NEXUS_UI_TOOL_STARLARK=1
        NEXUS_UI_VIEWS="${PROJECT_SOURCE_DIR}/../scripts/views")
endif()
add_test(NAME app_ui_tool_test COMMAND app_ui_tool_test)
set_tests_properties(app_ui_tool_test PROPERTIES LABELS "unit" TIMEOUT 60)
# Row 1.19: nexus_ssh's remote job script, its cap and its reading (app/broker/ssh_job.h). The unit test runs nothing;
# the functional test runs the real script under /bin/sh in its own directory; the walk binds it to
# app/models/SshJob.tla (app/models/CMakeLists.txt). The script is POSIX sh, run on the fleet's machines: the two
# that run it are not built for Windows.
add_executable(app_broker_ssh_job_test ssh_job_test.cpp)
target_compile_definitions(app_broker_ssh_job_test PRIVATE ${test_definitions})
target_link_libraries(app_broker_ssh_job_test PRIVATE nexus_app_broker)
target_include_directories(app_broker_ssh_job_test PRIVATE ${PROJECT_SOURCE_DIR}/../core)
target_compile_options(app_broker_ssh_job_test PRIVATE ${test_warnings})
add_test(NAME app_broker_ssh_job_test COMMAND app_broker_ssh_job_test)
set_tests_properties(app_broker_ssh_job_test PROPERTIES LABELS unit TIMEOUT 30)
if(NOT WIN32)
    add_executable(app_broker_ssh_job_functional_test ssh_job_functional_test.cpp)
    target_compile_definitions(app_broker_ssh_job_functional_test PRIVATE ${test_definitions})
    target_link_libraries(app_broker_ssh_job_functional_test PRIVATE nexus_app_broker)
    target_include_directories(app_broker_ssh_job_functional_test PRIVATE ${PROJECT_SOURCE_DIR}/../core)
    target_compile_options(app_broker_ssh_job_functional_test PRIVATE ${test_warnings})
    add_test(NAME app_broker_ssh_job_functional_test COMMAND app_broker_ssh_job_functional_test)
    # Its own directory: the script's homes are made under the working directory.
    set(ssh_job_functional_dir "${CMAKE_CURRENT_BINARY_DIR}/run/app_broker_ssh_job_functional_test")
    file(MAKE_DIRECTORY "${ssh_job_functional_dir}")
    set_tests_properties(app_broker_ssh_job_functional_test PROPERTIES LABELS functional TIMEOUT 120
        WORKING_DIRECTORY "${ssh_job_functional_dir}")

    add_executable(app_broker_ssh_job_walk ssh_job_walk.cpp)
    target_compile_definitions(app_broker_ssh_job_walk PRIVATE ${test_definitions})
    target_link_libraries(app_broker_ssh_job_walk PRIVATE nexus_app_broker)
    target_include_directories(app_broker_ssh_job_walk PRIVATE ${PROJECT_SOURCE_DIR}/../core)
    target_compile_options(app_broker_ssh_job_walk PRIVATE ${test_warnings})
endif()
# Row 1.19, jobs part 2: the sweep of the AI's nexus_ssh declarations (app/broker/ssh_job_sweep.h). The unit test runs
# nothing (the ledger in memory, the machines' answers its own, time an argument); the walk binds it to
# app/models/JobSweep.tla (app/models/CMakeLists.txt). Its asks through nexus_ssh's own runs: app_job_sweeps_test and
# app_engine_job_sweeps_functional_test (app/CMakeLists.txt).
if(TARGET nexus_app_ssh_job_sweep)
    add_executable(app_broker_ssh_job_sweep_test ssh_job_sweep_test.cpp)
    target_compile_definitions(app_broker_ssh_job_sweep_test PRIVATE ${test_definitions})
    target_link_libraries(app_broker_ssh_job_sweep_test PRIVATE nexus_app_ssh_job_sweep)
    target_compile_options(app_broker_ssh_job_sweep_test PRIVATE ${test_warnings})
    add_test(NAME app_broker_ssh_job_sweep_test COMMAND app_broker_ssh_job_sweep_test)
    set_tests_properties(app_broker_ssh_job_sweep_test PROPERTIES LABELS unit TIMEOUT 30)

    add_executable(app_broker_ssh_job_sweep_walk ssh_job_sweep_walk.cpp)
    target_compile_definitions(app_broker_ssh_job_sweep_walk PRIVATE ${test_definitions})
    target_link_libraries(app_broker_ssh_job_sweep_walk PRIVATE nexus_app_ssh_job_sweep)
    target_compile_options(app_broker_ssh_job_sweep_walk PRIVATE ${test_warnings})
endif()

# The window's keys: the translator from a platform's key to a chord, and the game's rules against v1.0.80's answers
# (tests/fixtures/v1-parity/window-rules).
add_executable(app_window_keys_test window_keys_test.cpp ../engine/window_keys.cpp)
target_include_directories(app_window_keys_test PRIVATE ${PROJECT_SOURCE_DIR}/.. ${PROJECT_SOURCE_DIR}/../core)
target_compile_options(app_window_keys_test PRIVATE ${test_warnings})
add_test(NAME app_window_keys_test COMMAND app_window_keys_test)
set_tests_properties(app_window_keys_test PROPERTIES LABELS unit TIMEOUT 30)
if(TARGET nexus_app_starlark)
    add_executable(app_window_rules_test window_rules_test.cpp)
    target_include_directories(app_window_rules_test PRIVATE ${PROJECT_SOURCE_DIR}/..)
    target_link_libraries(app_window_rules_test PRIVATE nexus_app_starlark)
    target_compile_options(app_window_rules_test PRIVATE ${test_warnings})
    add_test(NAME app_window_rules_test COMMAND app_window_rules_test ${PROJECT_SOURCE_DIR}/..)
    set_tests_properties(app_window_rules_test PROPERTIES LABELS unit TIMEOUT 60)
    # Some five thousand changes, each checked by itself, in four parts side by side.
    add_executable(app_window_settings_test window_settings_test.cpp)
    target_include_directories(app_window_settings_test PRIVATE ${PROJECT_SOURCE_DIR}/..)
    target_link_libraries(app_window_settings_test PRIVATE nexus_app_starlark)
    target_compile_options(app_window_settings_test PRIVATE ${test_warnings})
    foreach(part RANGE 0 3)
        add_test(NAME app_window_settings_test_${part} COMMAND app_window_settings_test ${PROJECT_SOURCE_DIR}/.. ${part} 4)
        set_tests_properties(app_window_settings_test_${part} PROPERTIES LABELS unit TIMEOUT 60)
    endforeach()
    # And some six hundred settings, each asked of all the engine asks for: a third of a second of work a setting, so in twelve.
    foreach(part RANGE 0 11)
        add_test(NAME app_window_settings_apply_test_${part}
            COMMAND app_window_settings_test ${PROJECT_SOURCE_DIR}/.. ${part} 12 applies)
        set_tests_properties(app_window_settings_apply_test_${part} PROPERTIES LABELS unit TIMEOUT 60)
    endforeach()
endif()

# Which repositories a nexus_github call can reach: the table, and nightly the real gh against a stand-in for GitHub.
add_executable(app_github_reach_test github_reach_test.cpp)
target_compile_definitions(app_github_reach_test PRIVATE ${test_definitions})
target_link_libraries(app_github_reach_test PRIVATE nexus_app_broker)
target_include_directories(app_github_reach_test PRIVATE ${PROJECT_SOURCE_DIR}/../core)
target_compile_options(app_github_reach_test PRIVATE ${test_warnings})
add_test(NAME app_github_reach_test COMMAND app_github_reach_test)
set_tests_properties(app_github_reach_test PROPERTIES LABELS unit TIMEOUT 30)
# Real time: a call as long as a line may be is not read in a time that grows with its square.
add_test(NAME app_github_reach_long_calls_test COMMAND app_github_reach_test long)
set_tests_properties(app_github_reach_long_calls_test PROPERTIES LABELS functional TIMEOUT 60)
if(NOT WIN32)
    add_test(NAME app_github_reach_nightly_test COMMAND app_github_reach_test stub)
    set_tests_properties(app_github_reach_nightly_test PROPERTIES LABELS "functional;nightly" TIMEOUT 300)
endif()

add_executable(app_registry_tool_test registry_tool_test.cpp)
target_compile_definitions(app_registry_tool_test PRIVATE ${test_definitions})
target_link_libraries(app_registry_tool_test PRIVATE nexus_app_broker)
target_include_directories(app_registry_tool_test PRIVATE ${PROJECT_SOURCE_DIR}/../core)
target_compile_options(app_registry_tool_test PRIVATE ${test_warnings})
add_test(NAME app_registry_tool_test COMMAND app_registry_tool_test)
set_tests_properties(app_registry_tool_test PROPERTIES LABELS unit TIMEOUT 30)

# nexus_fleet secrets (v1 076cbed36): unit on a recording runner; functional runs a stand-in nova-fleet script.
add_executable(app_broker_fleet_secrets_test broker_fleet_secrets_test.cpp)
target_compile_definitions(app_broker_fleet_secrets_test PRIVATE ${test_definitions})
target_link_libraries(app_broker_fleet_secrets_test PRIVATE nexus_app_broker)
target_include_directories(app_broker_fleet_secrets_test PRIVATE ${PROJECT_SOURCE_DIR}/../core ${PROJECT_SOURCE_DIR}/..)
target_compile_options(app_broker_fleet_secrets_test PRIVATE ${test_warnings})
add_test(NAME app_broker_fleet_secrets_test COMMAND app_broker_fleet_secrets_test)
set_tests_properties(app_broker_fleet_secrets_test PROPERTIES LABELS unit TIMEOUT 30)
file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/fleet_secrets_functional)
add_test(NAME app_broker_fleet_secrets_functional_test COMMAND app_broker_fleet_secrets_test functional
    WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/fleet_secrets_functional)
set_tests_properties(app_broker_fleet_secrets_functional_test PROPERTIES LABELS functional TIMEOUT 60)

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

add_executable(app_async_jobs_unit_test async_jobs_unit_test.cpp)
target_compile_definitions(app_async_jobs_unit_test PRIVATE ${test_definitions})
target_link_libraries(app_async_jobs_unit_test PRIVATE nexus_app_async_jobs)
target_include_directories(app_async_jobs_unit_test PRIVATE ${PROJECT_SOURCE_DIR}/.. ${PROJECT_SOURCE_DIR}/../core)
target_compile_options(app_async_jobs_unit_test PRIVATE ${test_warnings})
add_test(NAME app_async_jobs_unit_test COMMAND app_async_jobs_unit_test)
set_tests_properties(app_async_jobs_unit_test PROPERTIES LABELS unit TIMEOUT 60)

add_executable(app_async_jobs_functional_test async_jobs_functional_test.cpp)
target_compile_definitions(app_async_jobs_functional_test PRIVATE ${test_definitions})
target_link_libraries(app_async_jobs_functional_test PRIVATE nexus_app_async_jobs)
target_include_directories(app_async_jobs_functional_test PRIVATE ${PROJECT_SOURCE_DIR}/.. ${PROJECT_SOURCE_DIR}/../core)
target_compile_options(app_async_jobs_functional_test PRIVATE ${test_warnings})
add_test(NAME app_async_jobs_functional_test COMMAND app_async_jobs_functional_test)
set_tests_properties(app_async_jobs_functional_test PROPERTIES LABELS functional TIMEOUT 60)

add_executable(app_walled_runner_unit_test walled_runner_unit_test.cpp)
target_compile_definitions(app_walled_runner_unit_test PRIVATE ${test_definitions})
target_link_libraries(app_walled_runner_unit_test PRIVATE nexus_app_walled_runner)
target_include_directories(app_walled_runner_unit_test PRIVATE ${PROJECT_SOURCE_DIR}/.. ${PROJECT_SOURCE_DIR}/../core)
target_compile_options(app_walled_runner_unit_test PRIVATE ${test_warnings})
add_test(NAME app_walled_runner_unit_test COMMAND app_walled_runner_unit_test)
set_tests_properties(app_walled_runner_unit_test PROPERTIES LABELS unit TIMEOUT 60)

add_executable(app_helper_bridge_unit_test helper_bridge_unit_test.cpp)
target_compile_definitions(app_helper_bridge_unit_test PRIVATE ${test_definitions}
                           NEXUS_REPO_ROOT="${PROJECT_SOURCE_DIR}/..")
target_link_libraries(app_helper_bridge_unit_test PRIVATE nexus_app_broker nexus_app_walled_runner)
if(TARGET nexus_app_engine)
    target_link_libraries(app_helper_bridge_unit_test PRIVATE nexus_app_engine)
    target_compile_definitions(app_helper_bridge_unit_test PRIVATE NEXUS_HAS_UNIFIED_ENGINE=1)
endif()
target_include_directories(app_helper_bridge_unit_test PRIVATE ${PROJECT_SOURCE_DIR}/.. ${PROJECT_SOURCE_DIR}/../core)
target_compile_options(app_helper_bridge_unit_test PRIVATE ${test_warnings})
add_test(NAME app_helper_bridge_unit_test COMMAND app_helper_bridge_unit_test)
set_tests_properties(app_helper_bridge_unit_test PROPERTIES LABELS unit TIMEOUT 60)
add_executable(app_walled_runner_broker_test walled_runner_broker_test.cpp)
target_compile_definitions(app_walled_runner_broker_test PRIVATE ${test_definitions})
target_link_libraries(app_walled_runner_broker_test PRIVATE nexus_app_walled_runner)
target_include_directories(app_walled_runner_broker_test PRIVATE ${PROJECT_SOURCE_DIR}/.. ${PROJECT_SOURCE_DIR}/../core)
target_compile_options(app_walled_runner_broker_test PRIVATE ${test_warnings})
add_test(NAME app_walled_runner_broker_test COMMAND app_walled_runner_broker_test)
set_tests_properties(app_walled_runner_broker_test PROPERTIES LABELS unit TIMEOUT 60)

add_custom_target(app_test_suite
    DEPENDS app_runtime_test app_broker_test app_tools_real_test app_house_tools_test app_long_answer_test app_ui_tool_test app_registry_tool_test
            app_broker_fleet_secrets_test
            app_async_jobs_unit_test app_async_jobs_functional_test
            app_walled_runner_unit_test app_helper_bridge_unit_test app_walled_runner_broker_test
            app_runtime_walk app_broker_walk
            nexus_application nexus_app_host nexus_broker_host)

if(TARGET nexus_app_drivers_base)
    add_executable(app_broker_batch_test broker_batch_test.cpp)
    target_compile_definitions(app_broker_batch_test PRIVATE ${test_definitions})
    target_compile_options(app_broker_batch_test PRIVATE ${test_warnings})
    target_include_directories(app_broker_batch_test PRIVATE ${PROJECT_SOURCE_DIR}/../core)
    target_link_libraries(app_broker_batch_test PRIVATE nexus_app_broker nexus_app_drivers_base)
    add_test(NAME app_broker_batch_test COMMAND app_broker_batch_test)
    set_tests_properties(app_broker_batch_test PROPERTIES LABELS unit TIMEOUT 30)
    add_dependencies(app_test_suite app_broker_batch_test)
endif()

if(NEXUS_APP_FUZZ)
    add_executable(app_broker_fuzz fuzz_broker_jsonrpc.cpp)
    target_compile_definitions(app_broker_fuzz PRIVATE ${test_definitions})
    target_link_libraries(app_broker_fuzz PRIVATE nexus_app_broker)
    target_include_directories(app_broker_fuzz PRIVATE ${PROJECT_SOURCE_DIR}/../core)
    target_compile_options(app_broker_fuzz PRIVATE ${test_warnings} -fsanitize=fuzzer,address,undefined)
    target_link_options(app_broker_fuzz PRIVATE -fsanitize=fuzzer,address,undefined)
endif()

# ---- Planted runtime hygiene (no Node/TS/Python/Prax/OpenSSL) check tests ----

set(expect_script ${PROJECT_SOURCE_DIR}/../core/tests/expect_refusal.cmake)
function(app_check_test name expect_text)
    string(REPLACE ";" "|" command "${ARGN}")
    add_test(NAME ${name} COMMAND ${CMAKE_COMMAND} "-DCOMMAND=${command}" "-DEXPECT=${expect_text}" -P ${expect_script})
    set_tests_properties(${name} PROPERTIES LABELS check)
endfunction()

set(inputs_script ${PROJECT_SOURCE_DIR}/cmake/app_inputs_check.cmake)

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

# ALSO_ALLOWED lets exactly the names it gives through: with the application module's TLS library allowed, a window
# library, Prax, and another version of the same library are still refused.
app_check_test(app_inputs_planted_also_window "not on app A1 list"
    ${CMAKE_COMMAND} -DPLATFORM=linux -DALSO_ALLOWED=libssl.so.3,libcrypto.so.3
    -DLIBRARIES=libc.so.6,libssl.so.3,libcrypto.so.3,libfontconfig.so.1 -P ${inputs_script})
app_check_test(app_inputs_planted_also_prax "links no Prax"
    ${CMAKE_COMMAND} -DPLATFORM=linux -DALSO_ALLOWED=libssl.so.3,libcrypto.so.3
    -DLIBRARIES=libc.so.6,libssl.so.3,libprax.so -P ${inputs_script})
app_check_test(app_inputs_planted_also_other_ssl "forbidden in app runtime A1"
    ${CMAKE_COMMAND} -DPLATFORM=linux -DALSO_ALLOWED=libssl.so.3,libcrypto.so.3
    -DLIBRARIES=libc.so.6,libssl.so.1.1 -P ${inputs_script})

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

# Compile-time smart-C++ safety gates: verify ignoring [[nodiscard]] or omitting enum arm fails to build.
add_library(app_nodiscard_planted_obj OBJECT EXCLUDE_FROM_ALL planted_nodiscard.cpp)
target_include_directories(app_nodiscard_planted_obj PRIVATE ${PROJECT_SOURCE_DIR}/.. ${PROJECT_SOURCE_DIR}/../core)
target_compile_options(app_nodiscard_planted_obj PRIVATE ${app_warnings})
target_compile_features(app_nodiscard_planted_obj PRIVATE cxx_std_17)

add_library(app_switch_enum_planted_obj OBJECT EXCLUDE_FROM_ALL planted_switch_enum.cpp)
target_include_directories(app_switch_enum_planted_obj PRIVATE ${PROJECT_SOURCE_DIR}/.. ${PROJECT_SOURCE_DIR}/../core)
target_compile_options(app_switch_enum_planted_obj PRIVATE ${app_warnings})
target_compile_features(app_switch_enum_planted_obj PRIVATE cxx_std_17)

set(app_planted_config_arg)
if(CMAKE_CONFIGURATION_TYPES)
    set(app_planted_config_arg --config $<CONFIG>)
endif()
set(app_expect_switch_msg "switch-enum")
if(MSVC AND NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    set(app_expect_switch_msg "C4061")
endif()
app_check_test(app_nodiscard_planted "nodiscard"
    ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target app_nodiscard_planted_obj ${app_planted_config_arg})
app_check_test(app_switch_enum_planted "${app_expect_switch_msg}"
    ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target app_switch_enum_planted_obj ${app_planted_config_arg})
# One lock for every test that builds inside the build directory: core/tests/CMakeLists.txt says why.
set_tests_properties(app_nodiscard_planted app_switch_enum_planted PROPERTIES RESOURCE_LOCK nexus_build_dir)

if(EXISTS "${PROJECT_SOURCE_DIR}/store/CMakeLists.txt" AND
   EXISTS "${PROJECT_SOURCE_DIR}/vault/CMakeLists.txt" AND
   EXISTS "${PROJECT_SOURCE_DIR}/bus/CMakeLists.txt")
    if(NOT TARGET nexus_app_store)
        set(APP_STORE_TESTS OFF)
        set(APP_STORE_MODELS OFF)
        add_subdirectory(${PROJECT_SOURCE_DIR}/store app_store_bench_deps EXCLUDE_FROM_ALL)
    endif()
    if(NOT TARGET nexus_app_vault)
        set(NEXUS_VAULT_TESTS OFF)
        set(NEXUS_VAULT_MODELS OFF)
        add_subdirectory(${PROJECT_SOURCE_DIR}/vault app_vault_bench_deps EXCLUDE_FROM_ALL)
    endif()
    if(NOT TARGET nexus_app_bus)
        set(NEXUS_APP_BUS_TESTS OFF)
        set(NEXUS_APP_BUS_MODELS OFF)
        add_subdirectory(${PROJECT_SOURCE_DIR}/bus app_bus_bench_deps EXCLUDE_FROM_ALL)
    endif()

    add_executable(engine_foundation_bench engine_foundation_bench.cpp)
    target_link_libraries(engine_foundation_bench PRIVATE
        nexus_app_runtime nexus_app_store nexus_app_vault nexus_app_bus)
    target_include_directories(engine_foundation_bench PRIVATE
        ${PROJECT_SOURCE_DIR}/..
        ${PROJECT_SOURCE_DIR}/../core
        ${PROJECT_SOURCE_DIR}/store
        ${PROJECT_SOURCE_DIR}/vault/include
        ${PROJECT_SOURCE_DIR}/bus)
    target_compile_definitions(engine_foundation_bench PRIVATE ${test_definitions})
    target_compile_options(engine_foundation_bench PRIVATE ${test_warnings})
    add_test(NAME engine_foundation_bench_quick COMMAND engine_foundation_bench --quick)
    set_tests_properties(engine_foundation_bench_quick PROPERTIES LABELS unit TIMEOUT 60)

    # Timed messages over MCP (app/broker/timer_tools.h) into the server's own bus with a mock driver.
    add_executable(app_broker_timer_test broker_timer_test.cpp)
    target_compile_definitions(app_broker_timer_test PRIVATE ${test_definitions})
    target_link_libraries(app_broker_timer_test PRIVATE nexus_app_broker nexus_app_bus)
    target_include_directories(app_broker_timer_test PRIVATE ${PROJECT_SOURCE_DIR}/../core)
    target_compile_options(app_broker_timer_test PRIVATE ${test_warnings})
    add_test(NAME app_broker_timer_test COMMAND app_broker_timer_test)
    set_tests_properties(app_broker_timer_test PROPERTIES LABELS unit TIMEOUT 30)

    # nexus_duty through the broker into the bus (app/broker/bus_duty_host.h; docs/coming-back.md).
    add_executable(app_duty_bus_test duty_bus_test.cpp)
    target_link_libraries(app_duty_bus_test PRIVATE nexus_app_broker nexus_app_bus)
    target_include_directories(app_duty_bus_test PRIVATE ${PROJECT_SOURCE_DIR}/.. ${PROJECT_SOURCE_DIR}/../core)
    target_compile_definitions(app_duty_bus_test PRIVATE ${test_definitions})
    target_compile_options(app_duty_bus_test PRIVATE ${test_warnings})
    add_test(NAME app_duty_bus_test COMMAND app_duty_bus_test)
    set_tests_properties(app_duty_bus_test PROPERTIES LABELS unit TIMEOUT 60)
    add_executable(app_broker_bus_tools_test broker_bus_tools_test.cpp)
    target_compile_definitions(app_broker_bus_tools_test PRIVATE ${test_definitions})
    target_link_libraries(app_broker_bus_tools_test PRIVATE nexus_app_broker nexus_app_bus)
    target_include_directories(app_broker_bus_tools_test PRIVATE ${PROJECT_SOURCE_DIR}/.. ${PROJECT_SOURCE_DIR}/../core)
    target_compile_options(app_broker_bus_tools_test PRIVATE ${test_warnings})
    add_test(NAME app_broker_bus_tools_test COMMAND app_broker_bus_tools_test)
    set_tests_properties(app_broker_bus_tools_test PROPERTIES LABELS unit TIMEOUT 60)
    add_dependencies(app_test_suite app_broker_timer_test app_duty_bus_test app_broker_bus_tools_test)

endif()

app_check_test(app_broker_host_refuse_unauth_admin "AUTH REFUSED"
    $<TARGET_FILE:nexus_broker_host> --ai emma --owner glenn --session check-unauth --admin)
app_check_test(app_broker_host_refuse_unauth_stdio "AUTH REFUSED"
    $<TARGET_FILE:nexus_broker_host> --ai emma --owner glenn --session check-unauth --stdio)

add_executable(app_helper_fields_test helper_fields_test.cpp)
target_compile_definitions(app_helper_fields_test PRIVATE ${test_definitions})
target_link_libraries(app_helper_fields_test PRIVATE nexus_app_broker)
target_include_directories(app_helper_fields_test PRIVATE ${PROJECT_SOURCE_DIR}/../core)
target_compile_options(app_helper_fields_test PRIVATE ${test_warnings})
add_dependencies(app_test_suite app_helper_fields_test)

# nexus_cairn over the packaged helper, built here from tools/cairn, with the notes nexus kept for a session beside its
# AI's own store: v1's answers (tests/fixtures/v1-parity/cairn, the scenarios of mode "own"). Without Go there is no helper.
find_program(NEXUS_GO go HINTS "$ENV{HOME}/sdk/bin" /opt/homebrew/bin)
find_package(Python3 COMPONENTS Interpreter)
if(NEXUS_GO AND Python3_FOUND AND NOT WIN32 AND EXISTS "${PROJECT_SOURCE_DIR}/../tools/cairn/go.mod")
    set(cairn_helper_src "${PROJECT_SOURCE_DIR}/../tools/cairn")
    set(cairn_helper_dir "${CMAKE_CURRENT_BINARY_DIR}/cairn-helper")
    file(GLOB cairn_helper_inputs CONFIGURE_DEPENDS "${cairn_helper_src}/*.go" "${cairn_helper_src}/go.mod")
    add_custom_command(OUTPUT "${cairn_helper_dir}/nexus-cairn"
        COMMAND ${CMAKE_COMMAND} -E env CGO_ENABLED=0 GOTOOLCHAIN=local
            "${NEXUS_GO}" build -mod=readonly -trimpath -buildvcs=false -o "${cairn_helper_dir}/nexus-cairn" .
        WORKING_DIRECTORY "${cairn_helper_src}" DEPENDS ${cairn_helper_inputs} VERBATIM)
    add_custom_target(app_broker_cairn_helper ALL DEPENDS "${cairn_helper_dir}/nexus-cairn")
    add_test(NAME app_broker_cairn_kept_notes_test
        COMMAND ${Python3_EXECUTABLE} -I "${PROJECT_SOURCE_DIR}/../tests/behaviour/v1-parity/cairn/test_cairn_v1_parity.py"
            --broker $<TARGET_FILE:nexus_broker_host> --nova-bin-dir "${cairn_helper_dir}" --own-only --require-own)
    set_tests_properties(app_broker_cairn_kept_notes_test PROPERTIES LABELS functional TIMEOUT 120)
endif()

function(check_helper_field tool field type)
    set(case_name app_helper_fields_${tool}_${field})
    add_test(NAME ${case_name} COMMAND app_helper_fields_test nexus_${tool} ${field} ${type})
    set_tests_properties(${case_name} PROPERTIES LABELS unit TIMEOUT 30)
endfunction()

check_helper_field(reserve action string)
check_helper_field(reserve slots integer)
check_helper_field(reserve minutes integer)
check_helper_field(cairn action string)
check_helper_field(cairn entry string)
check_helper_field(cairn text string)
check_helper_field(cairn limit integer)
check_helper_field(sprint action string)
check_helper_field(sprint full boolean)
