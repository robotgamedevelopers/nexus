# nexus application, layers A1+A7: runtime host + security-hardened PQ MCP broker, built cleanly atop core/ without
# Prax, OpenSSL, Node, TypeScript, or Python.
cmake_minimum_required(VERSION 3.20)
project(nexus_app VERSION 1.0.17 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

if(CMAKE_CROSSCOMPILING)
    set(tests_default OFF)
else()
    set(tests_default ON)
endif()
option(NEXUS_APP_TESTS "Build and register app unit and functional tests" ${tests_default})
option(NEXUS_APP_MODELS "Register app TLA+ model checks (needs java and TLA2TOOLS_JAR)" OFF)
option(NEXUS_TLC_UNCAPPED "No ctest TIMEOUT on a model check" OFF)

# Reuse core's kernel libraries standalone without registering core's test/model suite inside app's ctest run.
if(NOT TARGET nexus_core_platform)
    set(NEXUS_CORE_TESTS OFF CACHE BOOL "" FORCE)
    set(NEXUS_CORE_MODELS OFF CACHE BOOL "" FORCE)
    add_subdirectory(../core core_build EXCLUDE_FROM_ALL)
endif()

set(unified_engine_default OFF)
if(CMAKE_PROJECT_NAME STREQUAL "nexus_v2" AND NOT CMAKE_CROSSCOMPILING AND
   (APPLE OR CMAKE_SYSTEM_NAME STREQUAL "Linux"))
    set(unified_engine_default ON)
endif()
option(NEXUS_UNIFIED_ENGINE "Build all 13 Engine layers, nexus-engine, application.{dylib,so}, and macOS Nexus.app" ${unified_engine_default})

if(MSVC)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        set(app_warnings /W4 /WX /permissive- /utf-8 -Wswitch-enum)
    else()
        set(app_warnings /W4 /WX /permissive- /utf-8 /external:anglebrackets /external:W0 /w44061 /w44062)
    endif()
else()
    set(app_warnings -Wall -Wextra -Wpedantic -Werror -Wswitch-enum)
endif()
option(NEXUS_APP_FUZZ "Build libFuzzer JSON-RPC/redaction fuzz target (Clang only)" OFF)

add_library(nexus_app_runtime STATIC
    runtime/abi.h
    runtime/loader.h
    runtime/loader.cpp
    runtime/runtime.h
    runtime/runtime.cpp)
target_include_directories(nexus_app_runtime PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(nexus_app_runtime PUBLIC nexus_core_interface nexus_core_platform ${CMAKE_DL_LIBS})
target_compile_options(nexus_app_runtime PRIVATE ${app_warnings})

add_library(nexus_app_broker STATIC
    broker/json.h
    broker/json.cpp
    broker/traits.h
    broker/policy.h
    broker/policy.cpp
    broker/confined_io.h
    broker/confined_io.cpp
    broker/ssh_github.h
    broker/ssh_github.cpp
    broker/social_services.h
    broker/social_services.cpp
    broker/status_tools.h
    broker/status_tools.cpp
    broker/mcp_server.h
    broker/mcp_server.cpp)
target_include_directories(nexus_app_broker PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(nexus_app_broker PUBLIC nexus_app_runtime nexus_core_platform)
target_compile_options(nexus_app_broker PRIVATE ${app_warnings})

add_library(nexus_application SHARED runtime/application_entry.cpp)
target_compile_definitions(nexus_application PRIVATE
    NEXUS_APP_MODULE_EXPORTS
    NEXUS_APP_VERSION_STR="${PROJECT_VERSION}")
target_link_libraries(nexus_application PRIVATE nexus_app_runtime)
target_compile_options(nexus_application PRIVATE ${app_warnings})
set_target_properties(nexus_application PROPERTIES
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")

add_executable(nexus_app_host runtime/main.cpp)
target_compile_definitions(nexus_app_host PRIVATE
    NEXUS_DEFAULT_APP_MODULE="$<TARGET_FILE_NAME:nexus_application>")
target_link_libraries(nexus_app_host PRIVATE nexus_app_runtime)
target_compile_options(nexus_app_host PRIVATE ${app_warnings})
set_target_properties(nexus_app_host PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")

add_executable(nexus_broker_host broker/broker_main.cpp)
target_link_libraries(nexus_broker_host PRIVATE nexus_app_broker)
target_compile_options(nexus_broker_host PRIVATE ${app_warnings})
set_target_properties(nexus_broker_host PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")

# ---- Standing app runtime hygiene checks ----

include(cmake/app_inputs.cmake)
app_check_link_libraries(nexus_app_runtime)
app_check_link_libraries(nexus_app_broker)
app_check_link_libraries(nexus_application)
app_check_link_libraries(nexus_app_host)
app_check_link_libraries(nexus_broker_host)
app_add_inputs_check(${CMAKE_CURRENT_SOURCE_DIR} nexus_application nexus_app_host nexus_broker_host)

if(NEXUS_UNIFIED_ENGINE)
    if(APPLE)
        enable_language(OBJCXX)
        include(${CMAKE_CURRENT_SOURCE_DIR}/../core/cmake/macos_signing.cmake)
    endif()

    add_subdirectory(store)
    add_subdirectory(vault)
    add_subdirectory(wall)
    add_subdirectory(users)
    add_subdirectory(jobs)
    add_subdirectory(edges)
    add_subdirectory(drivers)
    add_subdirectory(bus)
    add_subdirectory(sync)
    add_subdirectory(window)
    add_subdirectory(starlark)
    add_subdirectory(ui_kit)
    add_subdirectory(migration)
    add_subdirectory(application)

    add_library(nexus_app_engine STATIC
        engine/engine.h
        engine/engine.cpp
        engine/wall_enforcer.h
        engine/wall_enforcer.cpp
        engine/jobs_store.h
        engine/jobs_store.cpp)
    set(nexus_app_engine_includes
        ${CMAKE_CURRENT_SOURCE_DIR}/..
        ${CMAKE_CURRENT_SOURCE_DIR}/../core
        ${CMAKE_CURRENT_SOURCE_DIR}/store
        ${CMAKE_CURRENT_SOURCE_DIR}/vault/include
        ${CMAKE_CURRENT_SOURCE_DIR}/users
        ${CMAKE_CURRENT_SOURCE_DIR}/wall
        ${CMAKE_CURRENT_SOURCE_DIR}/jobs
        ${CMAKE_CURRENT_SOURCE_DIR}/edges
        ${CMAKE_CURRENT_SOURCE_DIR}/drivers
        ${CMAKE_CURRENT_SOURCE_DIR}/bus
        ${CMAKE_CURRENT_SOURCE_DIR}/sync
        ${CMAKE_CURRENT_SOURCE_DIR}/window
        ${CMAKE_CURRENT_SOURCE_DIR}/starlark
        ${CMAKE_CURRENT_SOURCE_DIR}/ui_kit
        ${CMAKE_CURRENT_SOURCE_DIR}/migration)
    target_include_directories(nexus_app_engine PUBLIC ${nexus_app_engine_includes})
    set(nexus_app_engine_links
        nexus_app_runtime
        nexus_app_broker
        nexus_app_store
        nexus_app_vault
        nexus_app_wall
        nexus_app_users
        nexus_app_jobs
        nexus_app_edges
        nexus_app_drivers
        nexus_app_bus
        nexus_app_sync
        nexus_app_window
        nexus_app_starlark
        nexus_ui_kit
        nexus_app_migration
        nexus_core_held
        nexus_core_link
        nexus_core_window
        nexus_core_rescue
        nexus_core_rescue_font
        nexus_core_supervisor
        nexus_core_interface
        nexus_core_record
        nexus_core_boot
        nexus_core_crypto
        nexus_core_platform
        ${CMAKE_DL_LIBS})
    target_link_libraries(nexus_app_engine PUBLIC ${nexus_app_engine_links})
    target_compile_options(nexus_app_engine PRIVATE ${app_warnings})
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_compile_definitions(nexus_app_engine PRIVATE
            NEXUS_WALL_EXEC_BIN="$<TARGET_FILE:nexus-wall-exec>")
        add_dependencies(nexus_app_engine nexus-wall-exec)
    endif()

    # Security audit X1: store.put, store.get, cursor.set_working, starlark.call and the nexus_game_call tool carry no
    # per-caller authorization, so only this test variant of the engine answers them (NEXUS_ENGINE_TEST_RPC=1). The
    # production targets (nexus-engine, application, Nexus.app) link nexus_app_engine, which refuses them; only test
    # targets link the variant, and nothing at run time (config, environment, a request) turns them on.
    add_library(nexus_app_engine_test_rpc STATIC EXCLUDE_FROM_ALL
        engine/engine.h
        engine/engine.cpp
        engine/wall_enforcer.h
        engine/wall_enforcer.cpp
        engine/jobs_store.h
        engine/jobs_store.cpp)
    target_include_directories(nexus_app_engine_test_rpc PUBLIC ${nexus_app_engine_includes})
    target_link_libraries(nexus_app_engine_test_rpc PUBLIC ${nexus_app_engine_links})
    target_compile_options(nexus_app_engine_test_rpc PRIVATE ${app_warnings})
    target_compile_definitions(nexus_app_engine_test_rpc PRIVATE NEXUS_ENGINE_TEST_RPC=1)
    # A guard, not a convention: once the tree is configured, any target outside this list whose link closure reaches
    # the test variant, or any target reaching both variants, fails the configure, so a shipped program never answers
    # the X1 test ops. (Same walk as the drivers' nexus_app_drivers_mock_on guard.)
    function(nexus_app_engine_check_test_rpc_links)
        set(consumers nexus-engine-test-rpc application_test_rpc app_engine_fault_mode_test app_engine_redaction_test
            app_engine_starlark_live_test v2_full_stack_e2e_test)
        app_drivers_collect_targets("${CMAKE_SOURCE_DIR}" all_targets)
        foreach(t IN LISTS all_targets)
            if(t STREQUAL "nexus_app_engine_test_rpc")
                continue()
            endif()
            app_drivers_link_closure("${t}" closure)
            list(REMOVE_ITEM closure "${t}")
            if("nexus_app_engine_test_rpc" IN_LIST closure)
                if(NOT t IN_LIST consumers)
                    message(FATAL_ERROR "${t} links nexus_app_engine_test_rpc, the engine that answers store.put, "
                                        "store.get, cursor.set_working and starlark.call with no caller check "
                                        "(security audit X1); only ${consumers} may (link nexus_app_engine instead)")
                endif()
                if("nexus_app_engine" IN_LIST closure)
                    message(FATAL_ERROR "${t} links both nexus_app_engine and nexus_app_engine_test_rpc; link one")
                endif()
            endif()
        endforeach()
    endfunction()
    cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL nexus_app_engine_check_test_rpc_links)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_compile_definitions(nexus_app_engine_test_rpc PRIVATE
            NEXUS_WALL_EXEC_BIN="$<TARGET_FILE:nexus-wall-exec>")
        add_dependencies(nexus_app_engine_test_rpc nexus-wall-exec)
    endif()

    add_library(application SHARED engine/engine_entry.cpp)
    target_compile_definitions(application PRIVATE
        NEXUS_APP_MODULE_EXPORTS
        NEXUS_APP_VERSION_STR="2.0.0")
    target_link_libraries(application PRIVATE nexus_app_engine)
    target_compile_options(application PRIVATE ${app_warnings})
    set_target_properties(application PROPERTIES
        PREFIX ""
        OUTPUT_NAME "application"
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")

    add_executable(nexus-engine engine/engine_main.cpp)
    target_link_libraries(nexus-engine PRIVATE nexus_app_engine)
    target_compile_options(nexus-engine PRIVATE ${app_warnings})
    set_target_properties(nexus-engine PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")

    # Test-only twins of nexus-engine and application that answer the X1 test ops (above); never installed.
    add_executable(nexus-engine-test-rpc EXCLUDE_FROM_ALL engine/engine_main.cpp)
    target_link_libraries(nexus-engine-test-rpc PRIVATE nexus_app_engine_test_rpc)
    target_compile_options(nexus-engine-test-rpc PRIVATE ${app_warnings})
    set_target_properties(nexus-engine-test-rpc PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/test-rpc")
    add_library(application_test_rpc SHARED EXCLUDE_FROM_ALL engine/engine_entry.cpp)
    target_compile_definitions(application_test_rpc PRIVATE
        NEXUS_APP_MODULE_EXPORTS
        NEXUS_APP_VERSION_STR="2.0.0")
    target_link_libraries(application_test_rpc PRIVATE nexus_app_engine_test_rpc)
    target_compile_options(application_test_rpc PRIVATE ${app_warnings})
    set_target_properties(application_test_rpc PROPERTIES
        PREFIX ""
        OUTPUT_NAME "application"
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/test-rpc"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/test-rpc")
    if(APPLE)
        nexus_core_sign_program(application_test_rpc)
        nexus_core_sign_program(nexus-engine-test-rpc)
    endif()

    if(APPLE)
        nexus_core_sign_program(application)
        nexus_core_sign_program(nexus-engine)

        add_executable(nexus_unified_client_app MACOSX_BUNDLE engine/macos_client_main.mm)
        target_link_libraries(nexus_unified_client_app PRIVATE
            nexus_app_engine
            "-framework AppKit"
            "-framework Cocoa"
            "-framework IOSurface"
            "-framework QuartzCore"
            "-framework CoreGraphics"
            "-framework Foundation")
        target_compile_options(nexus_unified_client_app PRIVATE ${app_warnings})
        set_target_properties(nexus_unified_client_app PROPERTIES
            OUTPUT_NAME "Nexus"
            MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/engine/Info.plist.in"
            RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
            BUNDLE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
        add_dependencies(nexus_unified_client_app application)
        add_custom_command(TARGET nexus_unified_client_app POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_FILE:application>"
                "$<TARGET_BUNDLE_CONTENT_DIR:nexus_unified_client_app>/MacOS/application.dylib"
            COMMENT "Staging application.dylib into Nexus.app/Contents/MacOS")
        nexus_core_sign_program(nexus_unified_client_app)

        if(NEXUS_APP_TESTS)
            add_test(NAME macos_nexus_app_client_e2e
                COMMAND $<TARGET_FILE:nexus_unified_client_app> --verify-client
                    --dylib "$<TARGET_BUNDLE_CONTENT_DIR:nexus_unified_client_app>/MacOS/application.dylib"
                    --repo-root "${CMAKE_CURRENT_SOURCE_DIR}/..")
            set_tests_properties(macos_nexus_app_client_e2e PROPERTIES LABELS "e2e;functional" TIMEOUT 120)
        endif()
    endif()

    if(NEXUS_APP_TESTS)
        # resolve_state_dir on strings, POSIX- and Windows-shaped: portable.
        add_executable(engine_state_dir_unit engine/state_dir_unit.cpp)
        target_link_libraries(engine_state_dir_unit PRIVATE nexus_app_engine)
        target_compile_options(engine_state_dir_unit PRIVATE ${app_warnings})
        add_test(NAME engine_state_dir_unit COMMAND engine_state_dir_unit)
        set_tests_properties(engine_state_dir_unit PROPERTIES LABELS "unit" TIMEOUT 30)

        # Two starts under core's own `core app server` share one durable store; the override and refusals end to end.
        # POSIX only: it hands the children descriptors past 2 (--connection-fd 3), a POSIX PATH and ::getpid, none of
        # which a native Windows build has (and app/ is built only on macOS and Linux today).
        if(NOT WIN32)
            add_executable(engine_state_dir_test engine/state_dir_test.cpp)
            target_link_libraries(engine_state_dir_test PRIVATE nexus_app_runtime)
            target_compile_options(engine_state_dir_test PRIVATE ${app_warnings})
            target_compile_definitions(engine_state_dir_test PRIVATE
                NEXUS_SD_CORE_BIN="$<TARGET_FILE:nexus_core>"
                NEXUS_SD_ENGINE_BIN="$<TARGET_FILE:nexus-engine>"
                NEXUS_SD_APP_LIB="$<TARGET_FILE:application_test_rpc>"
                NEXUS_SD_PROD_APP_LIB="$<TARGET_FILE:application>")
            add_dependencies(engine_state_dir_test nexus_core nexus-engine application application_test_rpc)
            add_test(NAME engine_state_dir_test COMMAND engine_state_dir_test)
            set_tests_properties(engine_state_dir_test PROPERTIES LABELS "unit;functional" TIMEOUT 120)
        endif()

        add_test(NAME nexus_engine_self_check
            COMMAND $<TARGET_FILE:nexus-engine> self-check --ephemeral-state
                --state-dir "${CMAKE_CURRENT_BINARY_DIR}/engine_self_check_state"
                --repo-root "${CMAKE_CURRENT_SOURCE_DIR}/..")
        set_tests_properties(nexus_engine_self_check PROPERTIES LABELS "unit;functional" TIMEOUT 90)

        add_executable(app_engine_fault_mode_test engine/engine_fault_mode_test.cpp)
        target_link_libraries(app_engine_fault_mode_test PRIVATE nexus_app_engine_test_rpc)
        target_compile_definitions(app_engine_fault_mode_test PRIVATE
            NEXUS_TEST_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
        target_compile_options(app_engine_fault_mode_test PRIVATE ${app_warnings})
        add_test(NAME app_engine_fault_mode_test COMMAND app_engine_fault_mode_test)
        set_tests_properties(app_engine_fault_mode_test PROPERTIES LABELS "unit;functional" TIMEOUT 60)

        add_executable(app_engine_retention_status_test engine/engine_retention_status_test.cpp)
        target_link_libraries(app_engine_retention_status_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_retention_status_test PRIVATE ${app_warnings})
        add_test(NAME app_engine_retention_status_test COMMAND app_engine_retention_status_test)
        set_tests_properties(app_engine_retention_status_test PROPERTIES LABELS "unit;functional" TIMEOUT 60)
        add_executable(app_engine_corrupt_session_test engine/engine_corrupt_session_test.cpp)
        target_link_libraries(app_engine_corrupt_session_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_corrupt_session_test PRIVATE ${app_warnings})
        add_test(NAME app_engine_corrupt_session_test COMMAND app_engine_corrupt_session_test)
        set_tests_properties(app_engine_corrupt_session_test PROPERTIES LABELS "unit;functional" TIMEOUT 60)
        add_executable(app_engine_bridge_test engine/engine_bridge_test.cpp)
        target_link_libraries(app_engine_bridge_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_bridge_test PRIVATE ${app_warnings})
        add_test(NAME app_engine_bridge_test COMMAND app_engine_bridge_test)
        set_tests_properties(app_engine_bridge_test PROPERTIES LABELS "unit;functional" TIMEOUT 30)
        add_executable(app_engine_bus_delivery_test tests/engine_bus_delivery_test.cpp)
        target_link_libraries(app_engine_bus_delivery_test PRIVATE nexus_app_engine)
        add_test(NAME app_engine_bus_delivery_test COMMAND app_engine_bus_delivery_test)
        set_tests_properties(app_engine_bus_delivery_test PROPERTIES LABELS unit TIMEOUT 60)
        add_executable(app_engine_driver_signin_test tests/engine_driver_signin_test.cpp)
        target_link_libraries(app_engine_driver_signin_test PRIVATE nexus_app_engine)
        add_test(NAME app_engine_driver_signin_test COMMAND app_engine_driver_signin_test)
        set_tests_properties(app_engine_driver_signin_test PROPERTIES LABELS unit TIMEOUT 60)
        # Security audit X1: tab 143's store.get / store.put / restart / start_driver sequence, against the production
        # engine (nexus_app_engine): every step refused, the planted binary never launched (mock host, nothing run).
        add_executable(app_engine_rpc_store_authority_test tests/engine_rpc_store_authority_test.cpp)
        target_link_libraries(app_engine_rpc_store_authority_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_rpc_store_authority_test PRIVATE ${app_warnings})
        add_test(NAME app_engine_rpc_store_authority_test COMMAND app_engine_rpc_store_authority_test)
        set_tests_properties(app_engine_rpc_store_authority_test PROPERTIES LABELS unit TIMEOUT 60)
        # The link key: random, made once, kept 0600, never on a command line; no wildcard bind (security C1, M2).
        add_executable(app_engine_link_key_test tests/engine_link_key_test.cpp)
        target_link_libraries(app_engine_link_key_test PRIVATE nexus_app_engine)
        target_include_directories(app_engine_link_key_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../core)
        target_compile_options(app_engine_link_key_test PRIVATE ${app_warnings})
        if(MSVC)
            target_compile_definitions(app_engine_link_key_test PRIVATE _CRT_SECURE_NO_WARNINGS)
        endif()
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_link_key_test)
        add_test(NAME app_engine_link_key_test COMMAND app_engine_link_key_test
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_link_key_test)
        set_tests_properties(app_engine_link_key_test PROPERTIES LABELS unit TIMEOUT 60)
        add_executable(app_engine_wall_test tests/engine_wall_test.cpp)
        target_link_libraries(app_engine_wall_test PRIVATE nexus_app_engine)
        target_include_directories(app_engine_wall_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../core)
        target_compile_options(app_engine_wall_test PRIVATE ${app_warnings})
        if(MSVC)
            target_compile_definitions(app_engine_wall_test PRIVATE _CRT_SECURE_NO_WARNINGS)
        endif()
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_wall_test)
        add_test(NAME app_engine_wall_test COMMAND app_engine_wall_test
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_wall_test)
        set_tests_properties(app_engine_wall_test PROPERTIES LABELS functional TIMEOUT 60)
        add_executable(app_engine_bus_per_record_test tests/engine_bus_per_record_test.cpp)
        target_link_libraries(app_engine_bus_per_record_test PRIVATE nexus_app_engine)
        target_include_directories(app_engine_bus_per_record_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../core)
        target_compile_options(app_engine_bus_per_record_test PRIVATE ${app_warnings})
        if(MSVC)
            target_compile_definitions(app_engine_bus_per_record_test PRIVATE _CRT_SECURE_NO_WARNINGS)
        endif()
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_bus_per_record_test)
        add_test(NAME app_engine_bus_per_record_test COMMAND app_engine_bus_per_record_test
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_bus_per_record_test)
        set_tests_properties(app_engine_bus_per_record_test PROPERTIES LABELS unit TIMEOUT 60)
        add_executable(app_engine_redaction_test tests/engine_redaction_test.cpp)
        target_link_libraries(app_engine_redaction_test PRIVATE nexus_app_engine_test_rpc)
        target_include_directories(app_engine_redaction_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../core)
        target_compile_options(app_engine_redaction_test PRIVATE ${app_warnings})
        if(MSVC)
            target_compile_definitions(app_engine_redaction_test PRIVATE _CRT_SECURE_NO_WARNINGS)
        endif()
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_redaction_test)
        add_test(NAME app_engine_redaction_test COMMAND app_engine_redaction_test
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_redaction_test)
        set_tests_properties(app_engine_redaction_test PROPERTIES LABELS unit TIMEOUT 60)

        add_executable(app_engine_copy_roots_test tests/engine_copy_roots_test.cpp)
        target_link_libraries(app_engine_copy_roots_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_copy_roots_test PRIVATE ${app_warnings})
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_copy_roots_test)
        add_test(NAME app_engine_copy_roots_test COMMAND app_engine_copy_roots_test
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_copy_roots_test)
        set_tests_properties(app_engine_copy_roots_test PROPERTIES LABELS unit TIMEOUT 60)

        add_executable(app_engine_jobs_persist_test tests/engine_jobs_persist_test.cpp)
        target_link_libraries(app_engine_jobs_persist_test PRIVATE nexus_app_engine)
        target_include_directories(app_engine_jobs_persist_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../core)
        target_compile_options(app_engine_jobs_persist_test PRIVATE ${app_warnings})
        if(MSVC)
            target_compile_definitions(app_engine_jobs_persist_test PRIVATE _CRT_SECURE_NO_WARNINGS)
        endif()
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_jobs_persist_test)
        add_test(NAME app_engine_jobs_persist_test COMMAND app_engine_jobs_persist_test
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_jobs_persist_test)
        set_tests_properties(app_engine_jobs_persist_test PROPERTIES LABELS unit TIMEOUT 60)

        add_executable(app_engine_jobs_walk tests/engine_jobs_walk.cpp)
        target_link_libraries(app_engine_jobs_walk PRIVATE nexus_app_engine)
        target_include_directories(app_engine_jobs_walk PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/../core
            ${CMAKE_CURRENT_SOURCE_DIR}/../core/tests)
        target_compile_options(app_engine_jobs_walk PRIVATE ${app_warnings})
        if(MSVC)
            target_compile_definitions(app_engine_jobs_walk PRIVATE _CRT_SECURE_NO_WARNINGS)
        endif()
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_jobs_walk)
        add_test(NAME app_engine_jobs_walk_test
                 COMMAND app_engine_jobs_walk 1 250 ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_jobs_walk/AppJobsTraceData.tla
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_jobs_walk)
        set_tests_properties(app_engine_jobs_walk_test PROPERTIES LABELS unit TIMEOUT 60)
        add_executable(app_engine_starlark_live_test tests/engine_starlark_live_test.cpp)
        target_link_libraries(app_engine_starlark_live_test PRIVATE nexus_app_engine_test_rpc)
        target_include_directories(app_engine_starlark_live_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../core)
        target_compile_definitions(app_engine_starlark_live_test PRIVATE
            NEXUS_LIVE_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
        target_compile_options(app_engine_starlark_live_test PRIVATE ${app_warnings})
        if(MSVC)
            target_compile_definitions(app_engine_starlark_live_test PRIVATE _CRT_SECURE_NO_WARNINGS)
        endif()
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_starlark_live_test)
        add_test(NAME app_engine_starlark_live_test COMMAND app_engine_starlark_live_test
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_starlark_live_test)
        set_tests_properties(app_engine_starlark_live_test PROPERTIES LABELS "unit;functional" TIMEOUT 90)
        if(NOT WIN32)
            add_executable(app_engine_no_debug_crash_test tests/engine_no_debug_crash_test.cpp)
            target_link_libraries(app_engine_no_debug_crash_test PRIVATE nexus_core_interface nexus_core_platform)
            target_include_directories(app_engine_no_debug_crash_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../core)
            target_compile_definitions(app_engine_no_debug_crash_test PRIVATE
                NEXUS_NDC_ENGINE_BIN="$<TARGET_FILE:nexus-engine>")
            target_compile_options(app_engine_no_debug_crash_test PRIVATE ${app_warnings})
            add_dependencies(app_engine_no_debug_crash_test nexus-engine)
            add_test(NAME app_engine_no_debug_crash_test COMMAND app_engine_no_debug_crash_test)
            set_tests_properties(app_engine_no_debug_crash_test PROPERTIES LABELS "unit;functional" TIMEOUT 60)
        endif()

        # app_engine_tests: every engine test executable defined above, found by name (engine_* or app_engine_*),
        # so v2-unified.yml builds them all with one target and a new one cannot go unbuilt in CI.
        get_property(app_dir_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
        set(app_engine_test_targets)
        foreach(t IN LISTS app_dir_targets)
            get_target_property(t_type ${t} TYPE)
            if(t_type STREQUAL "EXECUTABLE" AND t MATCHES "^(app_)?engine_")
                list(APPEND app_engine_test_targets ${t})
            endif()
        endforeach()
        add_custom_target(app_engine_tests DEPENDS ${app_engine_test_targets})
    endif()
endif()

if(NEXUS_APP_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
if(NEXUS_APP_MODELS)
    enable_testing()
    add_subdirectory(models)
endif()
