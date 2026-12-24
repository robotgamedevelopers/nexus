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

add_library(nexus_app_async_jobs STATIC
    engine/async_jobs.h
    engine/async_jobs.cpp)
target_include_directories(nexus_app_async_jobs PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/..
    ${CMAKE_CURRENT_SOURCE_DIR}/../core)
target_link_libraries(nexus_app_async_jobs PUBLIC nexus_core_platform)
target_compile_options(nexus_app_async_jobs PRIVATE ${app_warnings})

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
    broker/registry_tool.h
    broker/registry_tool.cpp
    broker/social_services.h
    broker/social_services.cpp
    broker/status_tools.h
    broker/status_tools.cpp
    broker/timer_tools.h
    broker/timer_tools.cpp
    broker/ui_tool.h
    broker/ui_tool.cpp
    broker/duty_tool.h
    broker/duty_tool.cpp
    broker/bus_duty_host.h
    broker/board_tools.h
    broker/board_tools.cpp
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
app_check_link_libraries(nexus_app_async_jobs)
app_check_link_libraries(nexus_app_broker)
app_check_link_libraries(nexus_application)
app_check_link_libraries(nexus_app_host)
app_check_link_libraries(nexus_broker_host)
app_add_inputs_check(${CMAKE_CURRENT_SOURCE_DIR} nexus_application nexus_app_host nexus_broker_host)

if(NOT NEXUS_UNIFIED_ENGINE)
    if(NOT TARGET nexus_app_vault)
        set(NEXUS_VAULT_TESTS OFF CACHE BOOL "" FORCE)
        set(NEXUS_VAULT_MODELS OFF CACHE BOOL "" FORCE)
        add_subdirectory(vault app_vault_standalone EXCLUDE_FROM_ALL)
    endif()
    if(NOT TARGET nexus_app_wall)
        set(NEXUS_WALL_TESTS OFF CACHE BOOL "" FORCE)
        set(NEXUS_WALL_MODELS OFF CACHE BOOL "" FORCE)
        add_subdirectory(wall app_wall_standalone EXCLUDE_FROM_ALL)
    endif()
else()
    if(APPLE)
        enable_language(OBJCXX)
        include(${CMAKE_CURRENT_SOURCE_DIR}/../core/cmake/macos_signing.cmake)
    endif()

    add_subdirectory(store)
    add_subdirectory(vault)
    add_subdirectory(wall)
endif()

add_library(nexus_app_walled_runner STATIC
    engine/walled_runner.h
    engine/walled_runner.cpp)
target_include_directories(nexus_app_walled_runner PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/..
    ${CMAKE_CURRENT_SOURCE_DIR}/../core
    ${CMAKE_CURRENT_SOURCE_DIR}/vault/include
    ${CMAKE_CURRENT_SOURCE_DIR}/wall)
target_link_libraries(nexus_app_walled_runner PUBLIC
    nexus_app_async_jobs
    nexus_app_vault
    nexus_app_wall
    nexus_core_platform)
target_compile_options(nexus_app_walled_runner PRIVATE ${app_warnings})
app_check_link_libraries(nexus_app_walled_runner)

if(NEXUS_UNIFIED_ENGINE)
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

    # The board's BoardHost over the A9 bus and the A2 store (app/broker/board_bus_host.h): the engine hands it to the
    # broker as BrokerConfig::board_host.
    add_library(nexus_app_board_host STATIC
        broker/board_bus_host.h
        broker/board_bus_host.cpp)
    target_include_directories(nexus_app_board_host PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/..
        ${CMAKE_CURRENT_SOURCE_DIR}/../core)
    target_link_libraries(nexus_app_board_host PUBLIC nexus_app_broker nexus_app_bus nexus_app_store nexus_core_crypto)
    target_compile_options(nexus_app_board_host PRIVATE ${app_warnings})

    # The release's scripts tree built into the server: the floor boot starts on when the tree on disk is refused and no
    # last good bundle is kept (app/engine/packaged_scripts.h). The glob reconfigures when a module is added or removed.
    file(GLOB nexus_packaged_scripts LIST_DIRECTORIES false CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/prelude/*.star"
        "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/policy/*.star"
        "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/tools/*.star"
        "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/fleet/*.star"
        "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/sprint/*.star"
        "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/views/*.star")
    # The list is in the command, so a module removed, or renamed with its old time, makes the floor again.
    string(SHA256 nexus_packaged_scripts_list "${nexus_packaged_scripts}")
    add_custom_command(
        OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/packaged_scripts_gen.cpp
        COMMAND ${CMAKE_COMMAND} -DROOT=${CMAKE_CURRENT_SOURCE_DIR}/..
            -DOUT=${CMAKE_CURRENT_BINARY_DIR}/packaged_scripts_gen.cpp -DLIST=${nexus_packaged_scripts_list}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/engine/cmake/embed_scripts.cmake
        DEPENDS ${nexus_packaged_scripts} ${CMAKE_CURRENT_SOURCE_DIR}/engine/cmake/embed_scripts.cmake
        COMMENT "Building the release's scripts into the server"
        VERBATIM)

    # The game tree's live reload with its compile off the loop (engine/script_reload.h): its own library so its
    # walk and test link no more than the async job coordinator and the Starlark host.
    add_library(nexus_app_script_reload STATIC
        engine/script_reload.h
        engine/script_reload.cpp)
    target_include_directories(nexus_app_script_reload PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/..
        ${CMAKE_CURRENT_SOURCE_DIR}/../core)
    target_link_libraries(nexus_app_script_reload PUBLIC nexus_app_async_jobs nexus_app_starlark)
    target_compile_options(nexus_app_script_reload PRIVATE ${app_warnings})

    add_library(nexus_app_engine STATIC
        engine/engine.h
        engine/engine.cpp
        engine/bus_wake_sink.h
        engine/bus_wake_sink.cpp
        engine/channel_lines.h
        engine/line_buffer.h
        engine/composer_checkpoint.h
        engine/roster_selection.h
        engine/roster_settings.h
        engine/roster_settings.cpp
        engine/session_facts.h
        engine/session_facts.cpp
        engine/ui_layer_store.h
        engine/window_facts.h
        engine/window_record_kinds.h
        engine/wall_enforcer.h
        engine/wall_enforcer.cpp
        engine/jobs_store.h
        engine/jobs_store.cpp
        engine/store_compaction.h
        engine/store_compaction.cpp
        engine/last_good_bundle.h
        engine/last_good_bundle.cpp
        engine/packaged_scripts.h
        engine/packaged_scripts.cpp
        ${CMAKE_CURRENT_BINARY_DIR}/packaged_scripts_gen.cpp
        engine/bus_set_aside_notice.h
        engine/bus_set_aside_notice.cpp)
    target_include_directories(nexus_app_engine PUBLIC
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
    target_link_libraries(nexus_app_engine PUBLIC
        nexus_app_async_jobs
        nexus_app_script_reload
        nexus_app_walled_runner
        nexus_app_bridge
        nexus_app_runtime
        nexus_app_broker
        nexus_app_board_host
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
        nexus_app_importer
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
    target_compile_options(nexus_app_engine PRIVATE ${app_warnings})
    if(NEXUS_APP_TESTS)
        target_compile_definitions(nexus_app_engine PUBLIC NEXUS_APP_ENGINE_TESTS=1)
    endif()
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_compile_definitions(nexus_app_engine PRIVATE
            NEXUS_WALL_EXEC_BIN="$<TARGET_FILE:nexus-wall-exec>")
        add_dependencies(nexus_app_engine nexus-wall-exec)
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

    if(APPLE)
        nexus_core_sign_program(application)
        nexus_core_sign_program(nexus-engine)

        add_executable(nexus_unified_client_app MACOSX_BUNDLE engine/macos_client_main.mm)
        # The icon and the scripts go in by nexus_core_bundle_resources (core/cmake/macos_signing.cmake), in the link
        # step before the signing, never as bundle sources: a parallel build copied those beside the signing.
        nexus_core_bundle_resources(nexus_unified_client_app Resources "${CMAKE_CURRENT_SOURCE_DIR}/../core/cmake/nexus.icns")

        # The Starlark loader expects scripts/<area>/<module>.star relative to its root.
        set(unified_game_root "${CMAKE_CURRENT_SOURCE_DIR}/../scripts")
        foreach(game_area IN ITEMS prelude policy tools fleet sprint views)
            file(GLOB game_modules LIST_DIRECTORIES false CONFIGURE_DEPENDS "${unified_game_root}/${game_area}/*.star")
            nexus_core_bundle_resources(nexus_unified_client_app "Resources/scripts/${game_area}" ${game_modules})
        endforeach()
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
        # A rebuilt application.dylib relinks Nexus, so the copy below and the signing after it run again over it.
        set_property(TARGET nexus_unified_client_app APPEND PROPERTY LINK_DEPENDS "$<TARGET_FILE:application>")
        add_custom_command(TARGET nexus_unified_client_app POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_FILE:application>"
                "$<TARGET_BUNDLE_CONTENT_DIR:nexus_unified_client_app>/MacOS/application.dylib"
            COMMENT "Staging application.dylib into Nexus.app/Contents/MacOS")
        nexus_core_sign_program(nexus_unified_client_app)

        if(NEXUS_APP_TESTS)
            # The bundle as this build made it, icon, scripts and application.dylib sealed by its signature.
            add_test(NAME macos_nexus_app_signature
                COMMAND /usr/bin/codesign --verify --deep --strict --verbose=2
                    "$<TARGET_BUNDLE_DIR:nexus_unified_client_app>")
            set_tests_properties(macos_nexus_app_signature PROPERTIES LABELS "functional" TIMEOUT 60)

            add_test(NAME macos_nexus_app_text_client
                COMMAND ${CMAKE_COMMAND}
                    "-DNEXUS_APP=$<TARGET_FILE:nexus_unified_client_app>"
                    -P "${CMAKE_CURRENT_SOURCE_DIR}/engine/macos_text_client_test.cmake")
            set_tests_properties(macos_nexus_app_text_client PROPERTIES LABELS "functional" TIMEOUT 30)

            add_test(NAME macos_nexus_app_client_e2e
                COMMAND $<TARGET_FILE:nexus_unified_client_app> --verify-client
                    --dylib "$<TARGET_BUNDLE_CONTENT_DIR:nexus_unified_client_app>/MacOS/application.dylib")
            set_tests_properties(macos_nexus_app_client_e2e PROPERTIES LABELS "e2e;functional" TIMEOUT 120)
            add_test(NAME macos_nexus_app_interactive_startup
                COMMAND ${CMAKE_COMMAND}
                    "-DNEXUS_APP=$<TARGET_FILE:nexus_unified_client_app>"
                    -P "${CMAKE_CURRENT_SOURCE_DIR}/engine/macos_local_pair_test.cmake")
            set_tests_properties(macos_nexus_app_interactive_startup PROPERTIES LABELS "functional" TIMEOUT 30)
        endif()
    endif()

    if(NEXUS_APP_TESTS)
        if(UNIX)
            add_executable(engine_composer_checkpoint_test engine/composer_checkpoint_test.cpp)
            target_link_libraries(engine_composer_checkpoint_test PRIVATE nexus_app_engine)
            target_compile_options(engine_composer_checkpoint_test PRIVATE ${app_warnings})
            add_test(NAME engine_composer_checkpoint_test COMMAND engine_composer_checkpoint_test "${CMAKE_CURRENT_BINARY_DIR}")
            # functional, not unit: a forked child polls the checkpoint file every 5 ms in real time (up to 5 s).
            set_tests_properties(engine_composer_checkpoint_test PROPERTIES LABELS "functional" TIMEOUT 15)
        endif()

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
            target_link_libraries(engine_state_dir_test PRIVATE nexus_app_runtime nexus_core_crypto)
            target_compile_options(engine_state_dir_test PRIVATE ${app_warnings})
            target_compile_definitions(engine_state_dir_test PRIVATE
                NEXUS_SD_CORE_BIN="$<TARGET_FILE:nexus_core>"
                NEXUS_SD_ENGINE_BIN="$<TARGET_FILE:nexus-engine>"
                NEXUS_SD_APP_LIB="$<TARGET_FILE:application>")
            add_dependencies(engine_state_dir_test nexus_core nexus-engine application)
            add_test(NAME engine_state_dir_test COMMAND engine_state_dir_test)
            set_tests_properties(engine_state_dir_test PROPERTIES LABELS "unit;functional" TIMEOUT 120)
        endif()

        add_test(NAME nexus_engine_self_check
            COMMAND $<TARGET_FILE:nexus-engine> self-check --ephemeral-state
                --state-dir "${CMAKE_CURRENT_BINARY_DIR}/engine_self_check_state"
                --repo-root "${CMAKE_CURRENT_SOURCE_DIR}/..")
        set_tests_properties(nexus_engine_self_check PROPERTIES LABELS "unit;functional" TIMEOUT 90)

        add_executable(app_engine_fault_mode_test engine/engine_fault_mode_test.cpp)
        target_link_libraries(app_engine_fault_mode_test PRIVATE nexus_app_engine)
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
        add_executable(app_engine_window_lock_default_test engine/engine_window_lock_default_test.cpp)
        target_link_libraries(app_engine_window_lock_default_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_window_lock_default_test PRIVATE ${app_warnings})
        add_test(NAME app_engine_window_lock_default_test COMMAND app_engine_window_lock_default_test)
        set_tests_properties(app_engine_window_lock_default_test PROPERTIES LABELS unit TIMEOUT 30)
        add_executable(app_engine_server_guid_test engine/engine_server_guid_test.cpp)
        target_link_libraries(app_engine_server_guid_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_server_guid_test PRIVATE ${app_warnings})
        add_test(NAME app_engine_server_guid_test COMMAND app_engine_server_guid_test)
        set_tests_properties(app_engine_server_guid_test PROPERTIES LABELS "unit;functional" TIMEOUT 60)
        # Row 5.1: the engine opens a finished import and refuses one cut off part way.
        add_executable(app_engine_import_gate_test engine/engine_import_gate_test.cpp)
        target_link_libraries(app_engine_import_gate_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_import_gate_test PRIVATE ${app_warnings})
        set(import_gate_dir "${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_import_gate_test")
        file(MAKE_DIRECTORY "${import_gate_dir}")
        add_test(NAME app_engine_import_gate_test COMMAND app_engine_import_gate_test
                 WORKING_DIRECTORY "${import_gate_dir}")
        set_tests_properties(app_engine_import_gate_test PROPERTIES LABELS "unit;functional" TIMEOUT 60)
        # Row 5.1: `nexus-engine import` end to end: a made-up v1 directory, a run, a refused second run.
        add_test(NAME nexus_engine_import_cli
                 COMMAND ${CMAKE_COMMAND} "-DENGINE=$<TARGET_FILE:nexus-engine>"
                         "-DWORK=${CMAKE_CURRENT_BINARY_DIR}/run/nexus_engine_import_cli"
                         -P "${CMAKE_CURRENT_SOURCE_DIR}/engine/engine_import_cli_test.cmake")
        set_tests_properties(nexus_engine_import_cli PROPERTIES LABELS "functional" TIMEOUT 60)
        add_executable(app_engine_surface_test engine/engine_surface_test.cpp)
        target_link_libraries(app_engine_surface_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_surface_test PRIVATE ${app_warnings})
        add_test(NAME app_engine_surface_test COMMAND app_engine_surface_test "${CMAKE_CURRENT_SOURCE_DIR}/..")
        set_tests_properties(app_engine_surface_test PROPERTIES LABELS "functional" TIMEOUT 30)

        add_executable(app_engine_bridge_test engine/engine_bridge_test.cpp)
        target_link_libraries(app_engine_bridge_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_bridge_test PRIVATE ${app_warnings})
        add_test(NAME app_engine_bridge_test COMMAND app_engine_bridge_test)
        # Functional: it forks real tools and drivers and reads the real clock.
        set_tests_properties(app_engine_bridge_test PROPERTIES LABELS "functional" TIMEOUT 30)
        add_executable(app_engine_starlark_reload_test engine/engine_starlark_reload_test.cpp)
        target_link_libraries(app_engine_starlark_reload_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_starlark_reload_test PRIVATE ${app_warnings})
        add_test(NAME app_engine_starlark_reload_test COMMAND app_engine_starlark_reload_test)
        set_tests_properties(app_engine_starlark_reload_test PROPERTIES LABELS "unit;functional" TIMEOUT 60)
        # Roadmap 3.4: the last good bundle, kept in the store. The unit test runs over MemFs and a game tree in its own
        # run directory; the boot test opens the whole server engine there.
        add_executable(app_engine_last_good_test tests/engine_last_good_test.cpp)
        target_link_libraries(app_engine_last_good_test PRIVATE nexus_app_engine)
        target_compile_definitions(app_engine_last_good_test PRIVATE NEXUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
        target_compile_options(app_engine_last_good_test PRIVATE ${app_warnings})
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_last_good_test)
        add_test(NAME app_engine_last_good_test COMMAND app_engine_last_good_test
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_last_good_test)
        set_tests_properties(app_engine_last_good_test PROPERTIES LABELS unit TIMEOUT 60)
        add_executable(app_engine_packaged_scripts_test tests/engine_packaged_scripts_test.cpp)
        target_link_libraries(app_engine_packaged_scripts_test PRIVATE nexus_app_engine)
        target_compile_definitions(app_engine_packaged_scripts_test PRIVATE
            NEXUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
        target_compile_options(app_engine_packaged_scripts_test PRIVATE ${app_warnings})
        add_test(NAME app_engine_packaged_scripts_test COMMAND app_engine_packaged_scripts_test)
        set_tests_properties(app_engine_packaged_scripts_test PROPERTIES LABELS unit TIMEOUT 60)
        add_executable(app_engine_last_good_boot_test engine/engine_last_good_boot_test.cpp)
        target_link_libraries(app_engine_last_good_boot_test PRIVATE nexus_app_engine)
        target_compile_definitions(app_engine_last_good_boot_test PRIVATE
            NEXUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
        target_compile_options(app_engine_last_good_boot_test PRIVATE ${app_warnings})
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_last_good_boot_test)
        add_test(NAME app_engine_last_good_boot_test COMMAND app_engine_last_good_boot_test
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_last_good_boot_test)
        set_tests_properties(app_engine_last_good_boot_test PROPERTIES LABELS "unit;functional" TIMEOUT 60)
        add_executable(app_engine_bus_delivery_test tests/engine_bus_delivery_test.cpp)
        target_link_libraries(app_engine_bus_delivery_test PRIVATE nexus_app_engine)
        target_compile_definitions(app_engine_bus_delivery_test PRIVATE
            NEXUS_TEST_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
        add_test(NAME app_engine_bus_delivery_test COMMAND app_engine_bus_delivery_test)
        set_tests_properties(app_engine_bus_delivery_test PROPERTIES LABELS unit TIMEOUT 60)
        add_executable(app_engine_window_sync_l3a_test tests/engine_window_sync_l3a_test.cpp)
        target_link_libraries(app_engine_window_sync_l3a_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_window_sync_l3a_test PRIVATE ${app_warnings})
        add_test(NAME app_engine_window_sync_l3a_test COMMAND app_engine_window_sync_l3a_test)
        set_tests_properties(app_engine_window_sync_l3a_test PROPERTIES LABELS "unit;functional" TIMEOUT 60)
        add_executable(app_engine_first_turn_desktop_test tests/engine_first_turn_desktop_test.cpp)
        target_link_libraries(app_engine_first_turn_desktop_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_first_turn_desktop_test PRIVATE ${app_warnings})
        add_test(NAME app_engine_first_turn_desktop_test COMMAND app_engine_first_turn_desktop_test
            "${CMAKE_CURRENT_SOURCE_DIR}/..")
        set_tests_properties(app_engine_first_turn_desktop_test PROPERTIES LABELS "e2e;functional" TIMEOUT 60)
        add_executable(app_engine_desktop_two_session_switch_test tests/engine_desktop_two_session_switch_test.cpp)
        target_link_libraries(app_engine_desktop_two_session_switch_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_desktop_two_session_switch_test PRIVATE ${app_warnings})
        add_test(NAME app_engine_desktop_two_session_switch_test COMMAND app_engine_desktop_two_session_switch_test
            "${CMAKE_CURRENT_SOURCE_DIR}/..")
        set_tests_properties(app_engine_desktop_two_session_switch_test PROPERTIES LABELS "e2e;functional" TIMEOUT 60)
        add_executable(app_engine_desktop_non_admin_first_turn_test tests/engine_desktop_non_admin_first_turn_test.cpp)
        target_link_libraries(app_engine_desktop_non_admin_first_turn_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_desktop_non_admin_first_turn_test PRIVATE ${app_warnings})
        add_test(NAME app_engine_desktop_non_admin_first_turn_test COMMAND app_engine_desktop_non_admin_first_turn_test
            "${CMAKE_CURRENT_SOURCE_DIR}/..")
        set_tests_properties(app_engine_desktop_non_admin_first_turn_test PROPERTIES LABELS "e2e;functional" TIMEOUT 60)
        add_executable(app_engine_desktop_error_recovery_test tests/engine_desktop_error_recovery_test.cpp)
        target_link_libraries(app_engine_desktop_error_recovery_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_desktop_error_recovery_test PRIVATE ${app_warnings})
        add_test(NAME app_engine_desktop_error_recovery_test COMMAND app_engine_desktop_error_recovery_test
            "${CMAKE_CURRENT_SOURCE_DIR}/..")
        set_tests_properties(app_engine_desktop_error_recovery_test PROPERTIES LABELS "e2e;functional" TIMEOUT 60)
        foreach(scenario IN ITEMS
                multi_window_sync reconnect_midstream queued_turn_burst large_transcript
                cursor_meter bus_peer_notice secret_redaction
                model_effort_switch scheduled_wake slash_commands board_roundtrip
                repeating_wake_cancel turn_interrupt
                child_agents tool_call_lifecycle starlark_reload image_sync usage_meter session_facts sync_facts
                session_name
                three_ai_concurrent window_handover resize_keyboard session_waits
                secret_dialog multiline_composer transcript_scroll client_lock
                prompt_validation reconnect_churn outbox_crash_recovery tab_focus_return
                crash_loop_recovery fault_isolation error_codes bus_fanout
                midturn_stop bus_reply_thread queued_stop_clear session_clear headless_attach
                non_admin_peer_bus headless_streaming_attach rapid_tab_cycle empty_reply_turn
                tool_call_crash two_windows_diff_tabs tool_call_stop multi_ai_config_isolation
                multi_tool_calls two_windows_failover mid_tool_reconnect tool_call_redaction
                tool_call_handover two_windows_roster wake_during_open_turn peer_during_tool_call
                steer_stop steer_crash steer_reconnect steer_redaction
                steer_handover multi_steer_turn two_windows_error_sync steer_queued_prompt
                queued_prompt_crash two_windows_stop_sync steer_ack_vs_crash queued_prompt_reopen
                sign_in_queued_prompt two_windows_model_sync credits_queued_prompt account_isolation
                shared_account_credits two_windows_slash_sync credits_auto_reset shared_account_sign_in
                credits_reset_queued two_windows_queued_burst credits_reset_reopen sign_in_reopen
                peer_while_sign_in_held two_windows_tool_call wake_while_credits_out peer_while_credits_out
                wake_while_sign_in_held repeating_wake_reopen wake_while_crashed two_windows_steer_sync
                two_windows_credits_sync two_windows_sign_in_sync repeating_wake_replace_reopen starlark_reload_during_open_turn
                board_non_admin_visibility two_windows_board_sync two_windows_image_sync two_windows_child_agents
                two_windows_secret_dialog two_windows_usage_meter two_windows_wake_sync two_windows_peer_bus
                two_windows_reconnect_churn two_windows_client_lock two_windows_interrupt_sync two_windows_starlark_reload
                two_windows_handover_sync two_windows_resize_scroll two_windows_multiline_composer two_windows_crash_recovery
                three_windows_concurrent_turns two_windows_prompt_validation two_windows_empty_reply_sync two_windows_headless_attach
                two_windows_fault_isolation two_windows_rapid_tab_cycle two_windows_session_waits two_windows_bus_fanout
                two_windows_multi_tool_calls two_windows_outbox_recovery two_windows_tool_call_crash two_windows_tool_call_stop
                two_windows_steer_crash two_windows_steer_stop two_windows_steer_redaction two_windows_multi_steer
                two_windows_steer_queued_prompt two_windows_queued_crash two_windows_queued_stop_clear two_windows_queued_reopen
                two_windows_account_isolation two_windows_shared_account_credits two_windows_shared_account_sign_in two_windows_multi_ai_config
                two_windows_tool_call_redaction two_windows_peer_during_tool_call two_windows_wake_during_open_turn two_windows_mid_tool_reconnect)
            set(target app_engine_desktop_${scenario}_test)
            add_executable(${target} tests/engine_desktop_${scenario}_test.cpp)
            target_link_libraries(${target} PRIVATE nexus_app_engine)
            target_compile_options(${target} PRIVATE ${app_warnings})
            add_test(NAME ${target} COMMAND ${target} "${CMAKE_CURRENT_SOURCE_DIR}/..")
            set_tests_properties(${target} PROPERTIES LABELS "e2e;functional" TIMEOUT 60)
        endforeach()
        unset(target)
        # Swap row 3.10 (t-sp-upgrade-keeps): an upgrade waits only for work, then stops every idle driver, which starts
        # again on its next prompt, as v1.0.80's drain (src/server/drain.h). One test a case, each in its own state
        # directory under one working directory. rig proves the harness. Every case fails on a sanitizer report.
        add_executable(app_engine_upgrade_keeps_test tests/engine_upgrade_keeps_test.cpp)
        target_link_libraries(app_engine_upgrade_keeps_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_upgrade_keeps_test PRIVATE ${app_warnings})
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_upgrade_keeps_test)
        foreach(upgrade_case IN ITEMS rig idle open-turn endless queued-mail background)
            add_test(NAME app_engine_upgrade_keeps_${upgrade_case}
                     COMMAND app_engine_upgrade_keeps_test "${CMAKE_CURRENT_SOURCE_DIR}/.." ${upgrade_case}
                     WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_upgrade_keeps_test)
            set_tests_properties(app_engine_upgrade_keeps_${upgrade_case} PROPERTIES LABELS unit TIMEOUT 60
                                 FAIL_REGULAR_EXPRESSION "Sanitizer|runtime error:")
        endforeach()
        unset(upgrade_case)
        # Expected to fail until row 3.10's product change. Each case passes only by printing its own line at its single
        # expected point (engine_upgrade_keeps_test.cpp, expect_v1); any other failure prints no such line.
        # idle: save_handover refuses while any driver process exists ("live driver still owned by server"), so a
        # drain with only an idle driver never hands over.
        set_tests_properties(app_engine_upgrade_keeps_idle PROPERTIES
                             PASS_REGULAR_EXPRESSION "upgrade-keeps idle: EXPECTED-FAIL row 3\\.10")
        # open-turn: after the turn's end both drivers are idle, and the drain still refuses because they exist.
        set_tests_properties(app_engine_upgrade_keeps_open-turn PROPERTIES
                             PASS_REGULAR_EXPRESSION "upgrade-keeps open-turn: EXPECTED-FAIL row 3\\.10")
        # endless: the engine keeps no drain deadline, so it never withdraws a drain or says nothing was cut.
        set_tests_properties(app_engine_upgrade_keeps_endless PROPERTIES
                             PASS_REGULAR_EXPRESSION "upgrade-keeps endless: EXPECTED-FAIL row 3\\.10")
        # queued-mail: at the quiet point after the queued turn and the mail turn, the idle drivers still refuse it.
        set_tests_properties(app_engine_upgrade_keeps_queued-mail PROPERTIES
                             PASS_REGULAR_EXPRESSION "upgrade-keeps queued-mail: EXPECTED-FAIL row 3\\.10")
        # background: once the background agent ends, the idle driver still refuses the drain.
        set_tests_properties(app_engine_upgrade_keeps_background PROPERTIES
                             PASS_REGULAR_EXPRESSION "upgrade-keeps background: EXPECTED-FAIL row 3\\.10")
        if(UNIX)
            find_program(NEXUS_DESKTOP_FIXTURE_PYTHON NAMES python3 REQUIRED)
            add_executable(app_engine_desktop_dual_provider_test tests/engine_desktop_dual_provider_test.cpp)
            target_link_libraries(app_engine_desktop_dual_provider_test PRIVATE nexus_app_engine)
            target_compile_options(app_engine_desktop_dual_provider_test PRIVATE ${app_warnings})
            add_test(NAME app_engine_desktop_dual_provider_test COMMAND app_engine_desktop_dual_provider_test
                "${CMAKE_CURRENT_SOURCE_DIR}/.." "${NEXUS_DESKTOP_FIXTURE_PYTHON}")
            set_tests_properties(app_engine_desktop_dual_provider_test PROPERTIES LABELS "e2e;functional" TIMEOUT 60)
        endif()
        add_executable(app_engine_driver_signin_test tests/engine_driver_signin_test.cpp)
        target_link_libraries(app_engine_driver_signin_test PRIVATE nexus_app_engine)
        add_test(NAME app_engine_driver_signin_test COMMAND app_engine_driver_signin_test)
        set_tests_properties(app_engine_driver_signin_test PROPERTIES LABELS unit TIMEOUT 60)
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

        add_executable(app_engine_host_grant_test tests/engine_host_grant_test.cpp)
        target_link_libraries(app_engine_host_grant_test PRIVATE nexus_app_engine)
        target_include_directories(app_engine_host_grant_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../core)
        target_compile_definitions(app_engine_host_grant_test PRIVATE NEXUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
        target_compile_options(app_engine_host_grant_test PRIVATE ${app_warnings})
        if(MSVC)
            target_compile_definitions(app_engine_host_grant_test PRIVATE _CRT_SECURE_NO_WARNINGS)
        endif()
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_host_grant_test)
        add_test(NAME app_engine_host_grant_test COMMAND app_engine_host_grant_test
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_host_grant_test)
        set_tests_properties(app_engine_host_grant_test PROPERTIES LABELS unit TIMEOUT 60)

        add_executable(app_engine_script_caller_test tests/engine_script_caller_test.cpp)
        target_link_libraries(app_engine_script_caller_test PRIVATE nexus_app_engine)
        target_include_directories(app_engine_script_caller_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../core)
        target_compile_definitions(app_engine_script_caller_test PRIVATE NEXUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
        target_compile_options(app_engine_script_caller_test PRIVATE ${app_warnings})
        if(MSVC)
            target_compile_definitions(app_engine_script_caller_test PRIVATE _CRT_SECURE_NO_WARNINGS)
        endif()
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_script_caller_test)
        add_test(NAME app_engine_script_caller_test COMMAND app_engine_script_caller_test
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_script_caller_test)
        set_tests_properties(app_engine_script_caller_test PROPERTIES LABELS unit TIMEOUT 60)

        add_executable(app_engine_caps_honest_test tests/engine_caps_honest_test.cpp)
        target_link_libraries(app_engine_caps_honest_test PRIVATE nexus_app_engine)
        target_include_directories(app_engine_caps_honest_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../core)
        target_compile_options(app_engine_caps_honest_test PRIVATE ${app_warnings})
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_caps_honest_test)
        add_test(NAME app_engine_caps_honest_test COMMAND app_engine_caps_honest_test
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_caps_honest_test)
        set_tests_properties(app_engine_caps_honest_test PROPERTIES LABELS unit TIMEOUT 60)

        add_executable(app_engine_grant_walk tests/engine_grant_walk.cpp)
        target_link_libraries(app_engine_grant_walk PRIVATE nexus_app_engine)
        target_include_directories(app_engine_grant_walk PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../core
                                   ${CMAKE_CURRENT_SOURCE_DIR}/../core/tests)
        target_compile_definitions(app_engine_grant_walk PRIVATE NEXUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
        target_compile_options(app_engine_grant_walk PRIVATE ${app_warnings})
        if(MSVC)
            target_compile_definitions(app_engine_grant_walk PRIVATE _CRT_SECURE_NO_WARNINGS)
        endif()

        # The link's line channels: the limit a line may reach, a longer line answered with -32600 and passed over, and
        # the channel kept open for the next. A link::Session pair joined in memory with a clock the test advances: no
        # socket, no real time.
        add_executable(app_engine_channel_lines_test tests/engine_channel_lines_test.cpp)
        target_link_libraries(app_engine_channel_lines_test PRIVATE nexus_app_engine)
        target_include_directories(app_engine_channel_lines_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../core
                                   ${CMAKE_CURRENT_SOURCE_DIR}/../core/tests)
        target_compile_options(app_engine_channel_lines_test PRIVATE ${app_warnings})
        add_test(NAME app_engine_channel_lines_test COMMAND app_engine_channel_lines_test)
        set_tests_properties(app_engine_channel_lines_test PROPERTIES LABELS unit TIMEOUT 60)

        # The line buffer itself: v1.0.80's 1 MiB line one byte under, at and over, every chunking at a limit of 3, a
        # peer with no newline, and the -32600 answer with the id v1 reads from the head.
        add_executable(engine_line_buffer_test engine/line_buffer_test.cpp)
        target_link_libraries(engine_line_buffer_test PRIVATE nexus_app_engine)
        target_compile_options(engine_line_buffer_test PRIVATE ${app_warnings})
        add_test(NAME engine_line_buffer_test COMMAND engine_line_buffer_test)
        set_tests_properties(engine_line_buffer_test PROPERTIES LABELS "unit" TIMEOUT 60)

        add_executable(app_engine_line_buffer_walk tests/engine_line_buffer_walk.cpp)
        target_link_libraries(app_engine_line_buffer_walk PRIVATE nexus_app_engine)
        target_include_directories(app_engine_line_buffer_walk PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../core
                                   ${CMAKE_CURRENT_SOURCE_DIR}/../core/tests)
        target_compile_options(app_engine_line_buffer_walk PRIVATE ${app_warnings})
        if(MSVC)
            target_compile_definitions(app_engine_line_buffer_walk PRIVATE _CRT_SECURE_NO_WARNINGS)
        endif()

        add_executable(app_engine_last_good_walk tests/engine_last_good_walk.cpp)
        target_link_libraries(app_engine_last_good_walk PRIVATE nexus_app_engine)
        target_include_directories(app_engine_last_good_walk PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../core/tests)
        target_compile_options(app_engine_last_good_walk PRIVATE ${app_warnings})

        add_executable(app_engine_async_jobs_walk tests/engine_async_jobs_walk.cpp)
        target_link_libraries(app_engine_async_jobs_walk PRIVATE nexus_app_async_jobs)
        target_include_directories(app_engine_async_jobs_walk PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../core
                                   ${CMAKE_CURRENT_SOURCE_DIR}/../core/tests)
        target_compile_options(app_engine_async_jobs_walk PRIVATE ${app_warnings})
        if(MSVC)
            target_compile_definitions(app_engine_async_jobs_walk PRIVATE _CRT_SECURE_NO_WARNINGS)
        endif()

        add_executable(app_engine_script_reload_walk tests/engine_script_reload_walk.cpp)
        target_link_libraries(app_engine_script_reload_walk PRIVATE nexus_app_script_reload)
        target_include_directories(app_engine_script_reload_walk PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../core
                                   ${CMAKE_CURRENT_SOURCE_DIR}/../core/tests)
        target_compile_options(app_engine_script_reload_walk PRIVATE ${app_warnings})
        if(MSVC)
            target_compile_definitions(app_engine_script_reload_walk PRIVATE _CRT_SECURE_NO_WARNINGS)
        endif()
        # The walk is also a unit test: its own checks fail it, whether or not TLC runs.
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_script_reload_walk)
        add_test(NAME app_engine_script_reload_walk_test
                 COMMAND app_engine_script_reload_walk 1 40
                         ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_script_reload_walk/EngineScriptReloadTraceData.tla
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_script_reload_walk)
        set_tests_properties(app_engine_script_reload_walk_test PROPERTIES LABELS unit TIMEOUT 60)

        add_executable(app_engine_script_compile_bench tests/engine_script_compile_bench.cpp)
        target_link_libraries(app_engine_script_compile_bench PRIVATE nexus_app_script_reload)
        target_compile_definitions(app_engine_script_compile_bench PRIVATE NEXUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
        target_compile_options(app_engine_script_compile_bench PRIVATE ${app_warnings})
        add_test(NAME app_engine_script_compile_bench COMMAND app_engine_script_compile_bench)
        set_tests_properties(app_engine_script_compile_bench PROPERTIES LABELS "functional;bench" TIMEOUT 120)

        add_executable(app_engine_script_reload_test tests/engine_script_reload_test.cpp)
        target_link_libraries(app_engine_script_reload_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_script_reload_test PRIVATE ${app_warnings})
        if(MSVC)
            target_compile_definitions(app_engine_script_reload_test PRIVATE _CRT_SECURE_NO_WARNINGS)
        endif()
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_script_reload_test)
        add_test(NAME app_engine_script_reload_test COMMAND app_engine_script_reload_test
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_script_reload_test)
        set_tests_properties(app_engine_script_reload_test PROPERTIES LABELS unit TIMEOUT 60)
        add_executable(app_walled_runner_walk tests/walled_runner_walk.cpp)
        target_link_libraries(app_walled_runner_walk PRIVATE nexus_app_walled_runner)
        target_include_directories(app_walled_runner_walk PRIVATE
                                   ${CMAKE_CURRENT_SOURCE_DIR}/..
                                   ${CMAKE_CURRENT_SOURCE_DIR}/../core
                                   ${CMAKE_CURRENT_SOURCE_DIR}/../core/tests)
        target_compile_options(app_walled_runner_walk PRIVATE ${app_warnings})
        if(MSVC)
            target_compile_definitions(app_walled_runner_walk PRIVATE _CRT_SECURE_NO_WARNINGS)
        endif()

        add_executable(app_engine_async_jobs_test tests/engine_async_jobs_test.cpp)
        target_link_libraries(app_engine_async_jobs_test PRIVATE nexus_app_engine)
        target_include_directories(app_engine_async_jobs_test PRIVATE
                                   ${CMAKE_CURRENT_SOURCE_DIR}/..
                                   ${CMAKE_CURRENT_SOURCE_DIR}/../core)
        target_compile_definitions(app_engine_async_jobs_test PRIVATE NEXUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
        target_compile_options(app_engine_async_jobs_test PRIVATE ${app_warnings})
        if(MSVC)
            target_compile_definitions(app_engine_async_jobs_test PRIVATE _CRT_SECURE_NO_WARNINGS)
        endif()
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_async_jobs_test)
        add_test(NAME app_engine_async_jobs_test COMMAND app_engine_async_jobs_test
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_async_jobs_test)
        set_tests_properties(app_engine_async_jobs_test PROPERTIES LABELS unit TIMEOUT 60)

        add_executable(app_engine_store_compaction_test tests/engine_store_compaction_test.cpp)
        target_link_libraries(app_engine_store_compaction_test PRIVATE nexus_app_engine)
        target_include_directories(app_engine_store_compaction_test PRIVATE
                                   ${CMAKE_CURRENT_SOURCE_DIR}/..
                                   ${CMAKE_CURRENT_SOURCE_DIR}/../core)
        target_compile_options(app_engine_store_compaction_test PRIVATE ${app_warnings})
        if(MSVC)
            target_compile_definitions(app_engine_store_compaction_test PRIVATE _CRT_SECURE_NO_WARNINGS)
        endif()
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_store_compaction_test)
        add_test(NAME app_engine_store_compaction_test COMMAND app_engine_store_compaction_test
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_store_compaction_test)
        set_tests_properties(app_engine_store_compaction_test PROPERTIES LABELS unit TIMEOUT 60)

        add_executable(app_engine_async_jobs_functional_test tests/engine_async_jobs_functional_test.cpp)
        target_link_libraries(app_engine_async_jobs_functional_test PRIVATE nexus_app_engine)
        target_include_directories(app_engine_async_jobs_functional_test PRIVATE
                                   ${CMAKE_CURRENT_SOURCE_DIR}/..
                                   ${CMAKE_CURRENT_SOURCE_DIR}/../core)
        target_compile_definitions(app_engine_async_jobs_functional_test PRIVATE NEXUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
        target_compile_options(app_engine_async_jobs_functional_test PRIVATE ${app_warnings})
        if(MSVC)
            target_compile_definitions(app_engine_async_jobs_functional_test PRIVATE _CRT_SECURE_NO_WARNINGS)
        endif()
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_async_jobs_functional_test)
        add_test(NAME app_engine_async_jobs_functional_test COMMAND app_engine_async_jobs_functional_test
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_async_jobs_functional_test)
        set_tests_properties(app_engine_async_jobs_functional_test PROPERTIES LABELS functional TIMEOUT 60)

        add_executable(app_engine_walled_runner_functional_test tests/engine_walled_runner_functional_test.cpp)
        target_link_libraries(app_engine_walled_runner_functional_test PRIVATE nexus_app_engine)
        target_include_directories(app_engine_walled_runner_functional_test PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/..
            ${CMAKE_CURRENT_SOURCE_DIR}/../core)
        target_compile_definitions(app_engine_walled_runner_functional_test PRIVATE
            NEXUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
        target_compile_options(app_engine_walled_runner_functional_test PRIVATE ${app_warnings})
        if(MSVC)
            target_compile_definitions(app_engine_walled_runner_functional_test PRIVATE _CRT_SECURE_NO_WARNINGS)
        endif()
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_walled_runner_functional_test)
        add_test(NAME app_engine_walled_runner_functional_test COMMAND app_engine_walled_runner_functional_test
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_walled_runner_functional_test)
        set_tests_properties(app_engine_walled_runner_functional_test PROPERTIES LABELS functional TIMEOUT 60)

        # Build guard: forbid new synchronous spawn/wait/poll/sleep calls above pinned exact per-file counts.
        add_test(NAME app_engine_no_loop_spawn_or_sleep
            COMMAND ${CMAKE_COMMAND} -DREPO_ROOT=${CMAKE_CURRENT_SOURCE_DIR}/..
                -P ${CMAKE_CURRENT_SOURCE_DIR}/../cmake/no_loop_spawn_or_sleep_check.cmake)
        set_tests_properties(app_engine_no_loop_spawn_or_sleep PROPERTIES LABELS unit TIMEOUT 30)

        file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/no_loop_spawn_bad_fixture.cpp
             "int bad_loop_call(int pid) { int st = 0; return ::waitpid(pid, &st, 0); }
")
        add_test(NAME app_engine_no_loop_spawn_or_sleep_detects
            COMMAND ${CMAKE_COMMAND} -DREPO_ROOT=${CMAKE_CURRENT_SOURCE_DIR}/..
                -DEXTRA_SCAN_FILE=${CMAKE_CURRENT_BINARY_DIR}/no_loop_spawn_bad_fixture.cpp
                -P ${CMAKE_CURRENT_SOURCE_DIR}/../cmake/no_loop_spawn_or_sleep_check.cmake)
        set_tests_properties(app_engine_no_loop_spawn_or_sleep_detects PROPERTIES LABELS unit TIMEOUT 30
            PASS_REGULAR_EXPRESSION "no_loop_spawn_or_sleep:FOUND")

        add_test(NAME app_engine_no_loop_spawn_or_sleep_exceeds
            COMMAND ${CMAKE_COMMAND} -DREPO_ROOT=${CMAKE_CURRENT_SOURCE_DIR}/..
                -DEXTRA_ALLOW_FILE=app/engine/async_jobs.cpp=4
                -P ${CMAKE_CURRENT_SOURCE_DIR}/../cmake/no_loop_spawn_or_sleep_check.cmake)
        set_tests_properties(app_engine_no_loop_spawn_or_sleep_exceeds PROPERTIES LABELS unit TIMEOUT 30
            PASS_REGULAR_EXPRESSION "no_loop_spawn_or_sleep:FOUND")

        add_test(NAME app_engine_no_loop_spawn_or_sleep_stale
            COMMAND ${CMAKE_COMMAND} -DREPO_ROOT=${CMAKE_CURRENT_SOURCE_DIR}/..
                -DEXTRA_ALLOW_FILE=app/broker/json.cpp=1
                -P ${CMAKE_CURRENT_SOURCE_DIR}/../cmake/no_loop_spawn_or_sleep_check.cmake)
        set_tests_properties(app_engine_no_loop_spawn_or_sleep_stale PROPERTIES LABELS unit TIMEOUT 30
            PASS_REGULAR_EXPRESSION "no_loop_spawn_or_sleep:STALE")

        option(NEXUS_ENGINE_MODELS "Run EngineGrant, EngineAsyncJobs and EngineLineBuffer TLC models, witnesses, and trace walks" OFF)
        if(NEXUS_ENGINE_MODELS)
            if("$ENV{TLA2TOOLS_JAR}" STREQUAL "" OR NOT EXISTS "$ENV{TLA2TOOLS_JAR}")
                message(FATAL_ERROR "NEXUS_ENGINE_MODELS is ON but TLA2TOOLS_JAR is not set")
            endif()
            set(engine_tlc_script "${CMAKE_CURRENT_SOURCE_DIR}/../core/cmake/tlc.cmake")
            function(engine_tlc name module cfg expect)
                cmake_parse_arguments(T "NODEADLOCK" "PROPERTY;WALK;DATA;SEED;STEPS;FAULTY" "" ${ARGN})
                set(defs -DWORK=${CMAKE_CURRENT_BINARY_DIR}/models/work/${name}
                         -DMODELS=${CMAKE_CURRENT_SOURCE_DIR}/engine/models
                         -DMODULE=${module} -DCFG=${cfg} -DEXPECT=${expect})
                if(T_PROPERTY)
                    list(APPEND defs -DPROPERTY=${T_PROPERTY})
                endif()
                if(T_NODEADLOCK)
                    list(APPEND defs -DNODEADLOCK=ON)
                endif()
                if(T_WALK)
                    list(APPEND defs -DWALK=$<TARGET_FILE:${T_WALK}> -DDATA=${T_DATA} -DSEED=${T_SEED} -DSTEPS=${T_STEPS})
                endif()
                if(T_FAULTY)
                    list(APPEND defs -DFAULTY=${T_FAULTY})
                endif()
                add_test(NAME ${name} COMMAND ${CMAKE_COMMAND} ${defs} -P ${engine_tlc_script})
                set_tests_properties(${name} PROPERTIES LABELS model TIMEOUT 120)
            endfunction()

            engine_tlc(app_engine_tlc_grant EngineGrant EngineGrant.cfg pass NODEADLOCK)
            engine_tlc(app_engine_tlc_grant_spoof EngineGrant witnesses/WEngineGrantSpoof.cfg invariant PROPERTY NoSpoof NODEADLOCK)
            engine_tlc(app_engine_tlc_grant_selfgrant EngineGrant witnesses/WEngineGrantSelfGrant.cfg invariant PROPERTY NoSelfGrant NODEADLOCK)
            engine_tlc(app_engine_tlc_grant_store_denylist EngineGrant witnesses/WEngineGrantStoreDenyList.cfg invariant PROPERTY StoreAllowListOnly NODEADLOCK)
            engine_tlc(app_engine_tlc_grant_store_nonowner EngineGrant witnesses/WEngineGrantStoreNonOwner.cfg invariant PROPERTY StoreAllowListOnly NODEADLOCK)
            engine_tlc(app_engine_tlc_grant_trace EngineGrantTrace EngineGrantTrace.cfg pass
                       WALK app_engine_grant_walk DATA EngineGrantTraceData SEED 1 STEPS 24)

            engine_tlc(app_engine_tlc_async_jobs EngineAsyncJobs EngineAsyncJobs.cfg pass NODEADLOCK)
            engine_tlc(app_engine_tlc_async_double_reply EngineAsyncJobs witnesses/WEngineAsyncDoubleReply.cfg
                       invariant PROPERTY AtMostOneReplyPerRequest NODEADLOCK)
            engine_tlc(app_engine_tlc_async_group_alive EngineAsyncJobs witnesses/WEngineAsyncGroupLeftAlive.cfg
                       invariant PROPERTY NoGroupAliveWhenTerminal NODEADLOCK)
            engine_tlc(app_engine_tlc_async_reused_conn EngineAsyncJobs witnesses/WEngineAsyncReusedConnId.cfg
                       invariant PROPERTY NoReplyToWrongGeneration NODEADLOCK)
            engine_tlc(app_engine_tlc_async_trace EngineAsyncJobsTrace EngineAsyncJobsTrace.cfg pass
                       WALK app_engine_async_jobs_walk DATA EngineAsyncJobsTraceData SEED 1 STEPS 48)
            engine_tlc(app_engine_tlc_async_trace_bad EngineAsyncJobsTrace EngineAsyncJobsTrace.cfg
                       invariant PROPERTY Matches
                       WALK app_engine_async_jobs_walk DATA EngineAsyncJobsTraceData SEED 1 STEPS 48 FAULTY double-reply)
            engine_tlc(app_engine_tlc_async_trace_deadlock EngineAsyncJobsTrace EngineAsyncJobsTrace.cfg
                       deadlock
                       WALK app_engine_async_jobs_walk DATA EngineAsyncJobsTraceData SEED 1 STEPS 48 FAULTY disabled-step)

            engine_tlc(app_engine_tlc_line_buffer EngineLineBuffer EngineLineBuffer.cfg pass NODEADLOCK)
            engine_tlc(app_engine_tlc_line_buffer_unbounded EngineLineBuffer witnesses/WEngineLineUnbounded.cfg
                       invariant PROPERTY BufferBounded NODEADLOCK)
            engine_tlc(app_engine_tlc_line_buffer_tail EngineLineBuffer witnesses/WEngineLineTail.cfg
                       invariant PROPERTY EventPerNewline NODEADLOCK)
            engine_tlc(app_engine_tlc_line_buffer_off_by_one EngineLineBuffer witnesses/WEngineLineOffByOne.cfg
                       invariant PROPERTY LongLinesRefused NODEADLOCK)
            engine_tlc(app_engine_tlc_line_buffer_close EngineLineBuffer witnesses/WEngineLineClose.cfg
                       invariant PROPERTY EventPerNewline NODEADLOCK)
            engine_tlc(app_engine_tlc_line_buffer_trace EngineLineBufferTrace EngineLineBufferTrace.cfg pass
                       WALK app_engine_line_buffer_walk DATA EngineLineBufferTraceData SEED 1 STEPS 64)
            engine_tlc(app_engine_tlc_line_buffer_trace_bad EngineLineBufferTrace EngineLineBufferTrace.cfg
                       invariant PROPERTY Matches
                       WALK app_engine_line_buffer_walk DATA EngineLineBufferTraceData SEED 1 STEPS 64 FAULTY count)
            engine_tlc(app_engine_tlc_last_good EngineLastGood EngineLastGood.cfg pass)
            engine_tlc(app_engine_tlc_last_good_no_fallback EngineLastGood witnesses/WEngineLastGoodNoFallback.cfg
                       invariant PROPERTY PrefersKept)
            engine_tlc(app_engine_tlc_last_good_no_packaged EngineLastGood witnesses/WEngineLastGoodNoPackaged.cfg
                       invariant PROPERTY StartsLive)
            engine_tlc(app_engine_tlc_last_good_keep_unchecked EngineLastGood witnesses/WEngineLastGoodKeepUnchecked.cfg
                       invariant PROPERTY KeptIsGood)
            engine_tlc(app_engine_tlc_last_good_early_keep EngineLastGood witnesses/WEngineLastGoodEarlyKeep.cfg
                       invariant PROPERTY NoKeepBeforeOpen)
            engine_tlc(app_engine_tlc_last_good_two_writes EngineLastGood witnesses/WEngineLastGoodTwoWrites.cfg
                       invariant PROPERTY KeptUsable)
            foreach(seed IN ITEMS 1 2 3)
                engine_tlc(app_engine_tlc_last_good_trace_${seed} EngineLastGoodTrace EngineLastGoodTrace.cfg pass
                           WALK app_engine_last_good_walk DATA EngineLastGoodTraceData SEED ${seed} STEPS 40)
            endforeach()
            engine_tlc(app_engine_tlc_last_good_trace_no_fallback EngineLastGoodTrace EngineLastGoodTrace.cfg
                       invariant PROPERTY Matches
                       WALK app_engine_last_good_walk DATA EngineLastGoodTraceData SEED 1 STEPS 40 FAULTY no-fallback)
            engine_tlc(app_engine_tlc_last_good_trace_no_packaged EngineLastGoodTrace EngineLastGoodTrace.cfg
                       invariant PROPERTY Matches
                       WALK app_engine_last_good_walk DATA EngineLastGoodTraceData SEED 1 STEPS 40 FAULTY no-packaged)
            engine_tlc(app_engine_tlc_last_good_trace_early_keep EngineLastGoodTrace EngineLastGoodTrace.cfg deadlock
                       WALK app_engine_last_good_walk DATA EngineLastGoodTraceData SEED 1 STEPS 40 FAULTY early-keep)

            engine_tlc(app_engine_tlc_script_reload EngineScriptReload EngineScriptReload.cfg pass NODEADLOCK)
            engine_tlc(app_engine_tlc_script_reload_join_running EngineScriptReload
                       witnesses/WEngineScriptReloadJoinRunning.cfg invariant PROPERTY AnswerSawItsTree NODEADLOCK)
            engine_tlc(app_engine_tlc_script_reload_two_compiles EngineScriptReload
                       witnesses/WEngineScriptReloadTwoCompiles.cfg invariant PROPERTY OneCompileAtATime NODEADLOCK)
            engine_tlc(app_engine_tlc_script_reload_install_failed EngineScriptReload
                       witnesses/WEngineScriptReloadInstallFailed.cfg invariant PROPERTY InForceCompiled NODEADLOCK)
            engine_tlc(app_engine_tlc_script_reload_install_stale EngineScriptReload
                       witnesses/WEngineScriptReloadInstallStale.cfg invariant PROPERTY InstallOnItsBase NODEADLOCK)
            engine_tlc(app_engine_tlc_script_reload_recompile_refused EngineScriptReload
                       witnesses/WEngineScriptReloadRecompileRefused.cfg invariant PROPERTY RefusedTreeSaidOnce NODEADLOCK)
            engine_tlc(app_engine_tlc_script_reload_trace EngineScriptReloadTrace EngineScriptReloadTrace.cfg pass
                       WALK app_engine_script_reload_walk DATA EngineScriptReloadTraceData SEED 1 STEPS 40)
            engine_tlc(app_engine_tlc_script_reload_trace_bad EngineScriptReloadTrace EngineScriptReloadTrace.cfg
                       invariant PROPERTY Matches
                       WALK app_engine_script_reload_walk DATA EngineScriptReloadTraceData SEED 1 STEPS 40
                       FAULTY wrong-generation)
            engine_tlc(app_engine_tlc_script_reload_trace_deadlock EngineScriptReloadTrace EngineScriptReloadTrace.cfg
                       deadlock
                       WALK app_engine_script_reload_walk DATA EngineScriptReloadTraceData SEED 1 STEPS 40
                       FAULTY install-while-compiling)
            engine_tlc(app_engine_tlc_walled_runner WalledRunner WalledRunner.cfg pass NODEADLOCK)
            engine_tlc(app_engine_tlc_walled_runner_reap WalledRunner witnesses/WWalledRunnerReapBeforeSweep.cfg
                       invariant PROPERTY NoReapWhileGroupAlive NODEADLOCK)
            engine_tlc(app_engine_tlc_walled_runner_stream WalledRunner witnesses/WWalledRunnerRetiredStreamLeak.cfg
                       invariant PROPERTY NoStreamAfterRetire NODEADLOCK)
            engine_tlc(app_engine_tlc_walled_runner_window WalledRunner witnesses/WWalledRunnerSpawnWindowLeak.cfg
                       invariant PROPERTY NoCompletionWithLiveGroup NODEADLOCK)
            engine_tlc(app_engine_tlc_walled_runner_trace WalledRunnerTrace WalledRunnerTrace.cfg pass
                       WALK app_walled_runner_walk DATA WalledRunnerTraceData SEED 1 STEPS 32)
            engine_tlc(app_engine_tlc_walled_runner_trace_bad WalledRunnerTrace WalledRunnerTrace.cfg
                       invariant PROPERTY Matches
                       WALK app_walled_runner_walk DATA WalledRunnerTraceData SEED 1 STEPS 32 FAULTY double-reply)
            engine_tlc(app_engine_tlc_walled_runner_trace_deadlock WalledRunnerTrace WalledRunnerTrace.cfg
                       deadlock
                       WALK app_walled_runner_walk DATA WalledRunnerTraceData SEED 1 STEPS 32 FAULTY disabled-step)
        endif()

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
        # Row 1.16 part 1: the roster's per-AI settings (app/engine/roster_settings.h), unit and through the start path.
        add_executable(app_engine_roster_settings_unit_test tests/engine_roster_settings_unit_test.cpp)
        target_link_libraries(app_engine_roster_settings_unit_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_roster_settings_unit_test PRIVATE ${app_warnings})
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_roster_settings_unit_test)
        add_test(NAME app_engine_roster_settings_unit_test COMMAND app_engine_roster_settings_unit_test
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_roster_settings_unit_test)
        set_tests_properties(app_engine_roster_settings_unit_test PROPERTIES LABELS unit TIMEOUT 60)
        add_executable(app_engine_roster_settings_test tests/engine_roster_settings_test.cpp)
        target_link_libraries(app_engine_roster_settings_test PRIVATE nexus_app_engine)
        target_compile_definitions(app_engine_roster_settings_test PRIVATE
            NEXUS_TEST_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
        target_compile_options(app_engine_roster_settings_test PRIVATE ${app_warnings})
        # Each mode in its own working directory: the scratch state, homes and old homes are made there, never in
        # the login's temporary directories (where v1 refuses an old home).
        foreach(roster_mode IN ITEMS settings acp_model keep_out_wall)
            file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_roster_${roster_mode}_test)
        endforeach()
        add_test(NAME app_engine_roster_settings_test COMMAND app_engine_roster_settings_test
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_roster_settings_test)
        set_tests_properties(app_engine_roster_settings_test PROPERTIES LABELS functional TIMEOUT 60)
        # The open part of the row, pinned exactly (Grok and Antigravity not given the session's model, after row 2.3).
        add_test(NAME app_engine_roster_acp_model_test COMMAND app_engine_roster_settings_test acp-model
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_roster_acp_model_test)
        set_tests_properties(app_engine_roster_acp_model_test PROPERTIES LABELS functional TIMEOUT 60)
        if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            add_test(NAME app_engine_roster_keep_out_wall_test COMMAND app_engine_roster_settings_test real-wall
                     WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_roster_keep_out_wall_test)
            set_tests_properties(app_engine_roster_keep_out_wall_test PROPERTIES LABELS functional TIMEOUT 60)
        endif()
        add_executable(app_engine_bus_per_record_test tests/engine_bus_per_record_test.cpp)
        target_link_libraries(app_engine_bus_per_record_test PRIVATE nexus_app_engine)
        target_compile_definitions(app_engine_bus_per_record_test PRIVATE NEXUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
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
        target_link_libraries(app_engine_redaction_test PRIVATE nexus_app_engine)
        target_include_directories(app_engine_redaction_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../core)
        target_compile_options(app_engine_redaction_test PRIVATE ${app_warnings})
        if(MSVC)
            target_compile_definitions(app_engine_redaction_test PRIVATE _CRT_SECURE_NO_WARNINGS)
        endif()
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_redaction_test)
        add_test(NAME app_engine_redaction_test COMMAND app_engine_redaction_test
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_redaction_test)
        # functional, not unit: it runs a real job process and polls it every 10 ms in real time.
        set_tests_properties(app_engine_redaction_test PROPERTIES LABELS functional TIMEOUT 60)

        # The board's MCP verbs end to end: McpServer -> handle_board -> BusBoardHost -> BusEngine over the engine's
        # A2StoreBusBackend and a real A2 store on disk, callers bound as the server binds them.
        add_executable(app_engine_board_mcp_test tests/engine_board_mcp_test.cpp)
        target_link_libraries(app_engine_board_mcp_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_board_mcp_test PRIVATE ${app_warnings})
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_board_mcp_test)
        add_test(NAME app_engine_board_mcp_test COMMAND app_engine_board_mcp_test
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_board_mcp_test)
        set_tests_properties(app_engine_board_mcp_test PROPERTIES LABELS unit TIMEOUT 60)

        # Row 3.8 (BUS-1 restart half): a refused delivery finish, then a restart; the engine's sink answers the bus's
        # probe from the driver's record, so a message is given exactly once. MemFs store, Mock driver host.
        add_executable(app_engine_bus_deliver_restart_test tests/engine_bus_deliver_restart_test.cpp)
        target_link_libraries(app_engine_bus_deliver_restart_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_bus_deliver_restart_test PRIVATE ${app_warnings})
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_bus_deliver_restart_test)
        add_test(NAME app_engine_bus_deliver_restart_test COMMAND app_engine_bus_deliver_restart_test
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_bus_deliver_restart_test)
        set_tests_properties(app_engine_bus_deliver_restart_test PROPERTIES LABELS unit TIMEOUT 60)

        add_executable(app_engine_copy_roots_test tests/engine_copy_roots_test.cpp)
        target_link_libraries(app_engine_copy_roots_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_copy_roots_test PRIVATE ${app_warnings})
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_copy_roots_test)
        add_test(NAME app_engine_copy_roots_test COMMAND app_engine_copy_roots_test
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_copy_roots_test)
        set_tests_properties(app_engine_copy_roots_test PROPERTIES LABELS unit TIMEOUT 60)

        add_executable(app_engine_roster_selection_test tests/engine_roster_selection_test.cpp)
        target_link_libraries(app_engine_roster_selection_test PRIVATE nexus_app_engine)
        target_include_directories(app_engine_roster_selection_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../core)
        target_compile_options(app_engine_roster_selection_test PRIVATE ${app_warnings})
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_roster_selection_test)
        add_test(NAME app_engine_roster_selection_test COMMAND app_engine_roster_selection_test
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_roster_selection_test)
        set_tests_properties(app_engine_roster_selection_test PROPERTIES LABELS unit TIMEOUT 60)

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
        # functional, not unit: real child processes (each sleeps 10 s in real time until it is killed).
        set_tests_properties(app_engine_jobs_persist_test PROPERTIES LABELS functional TIMEOUT 60)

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
        target_link_libraries(app_engine_starlark_live_test PRIVATE nexus_app_engine)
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
        # functional only: it sleeps 15 ms in real time so the live host clock moves between two records.
        set_tests_properties(app_engine_starlark_live_test PROPERTIES LABELS functional TIMEOUT 90)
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
    # Standalone app builds omit drivers and the top-level parity fixtures.
    if(TARGET nexus_app_drivers)
        add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../tests/behaviour/v1-parity/usage v1_parity_usage)
    endif()
endif()
if(NEXUS_APP_MODELS)
    enable_testing()
    add_subdirectory(models)
endif()
