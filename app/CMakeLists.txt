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

# Row 1.3: a seat endpoint's connections as buffers and steps (no sockets, no engine), so the trace walk of
# engine/models/EngineSeatStreams.tla builds alone.
add_library(nexus_app_seat_streams STATIC
    engine/seat_streams.h
    engine/seat_streams.cpp)
target_include_directories(nexus_app_seat_streams PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_compile_options(nexus_app_seat_streams PRIVATE ${app_warnings})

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
    broker/ssh_fleet.h
    broker/github_api_rule.h
    broker/github_api_rule.cpp
    broker/ssh_fleet.cpp
    broker/ssh_job.h
    broker/ssh_job.cpp
    broker/ssh_login.h
    broker/ssh_login.cpp
    broker/registry_tool.h
    broker/registry_tool.cpp
    broker/social_services.h
    broker/social_services.cpp
    broker/status_tools.h
    broker/status_tools.cpp
    broker/house.h
    broker/house.cpp
    broker/house_tools.h
    broker/house_tools.cpp
    broker/long_answer.h
    broker/long_answer.cpp
    broker/line_regex.h
    broker/line_regex.cpp
    broker/source_tool.cpp
    broker/toolkit.h
    broker/toolkit.cpp
    broker/timer_tools.h
    broker/timer_tools.cpp
    broker/ui_tool.h
    broker/ui_tool.cpp
    broker/ask_secret_tool.h
    broker/ask_secret_tool.cpp
    broker/duty_tool.h
    broker/duty_tool.cpp
    broker/bus_mcp.cpp
    broker/bus_duty_host.h
    broker/ledger_view.h
    broker/board_tools.h
    broker/board_tools.cpp
    broker/git_routes.h
    broker/git_routes.cpp
    broker/project_shell.h
    broker/project_shell.cpp
    broker/mcp_server.h
    broker/mcp_server.cpp)
target_include_directories(nexus_app_broker PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(nexus_app_broker PUBLIC nexus_app_runtime nexus_core_platform nexus_core_crypto)
target_compile_options(nexus_app_broker PRIVATE ${app_warnings})
set(nexus_toolkit_assets_dir "${CMAKE_CURRENT_SOURCE_DIR}/../tools/toolkit/assets")
if(NOT EXISTS "${nexus_toolkit_assets_dir}/ports.json"
   OR NOT EXISTS "${nexus_toolkit_assets_dir}/help.json"
   OR NOT EXISTS "${nexus_toolkit_assets_dir}/plays.txt"
   OR NOT EXISTS "${nexus_toolkit_assets_dir}/schema.sql"
   OR NOT IS_DIRECTORY "${nexus_toolkit_assets_dir}/fleet")
    message(FATAL_ERROR "toolkit assets missing under ${nexus_toolkit_assets_dir}")
endif()
file(GLOB_RECURSE nexus_toolkit_asset_files CONFIGURE_DEPENDS "${nexus_toolkit_assets_dir}/*")
set(nexus_toolkit_embedded_cpp "${CMAKE_CURRENT_BINARY_DIR}/toolkit_assets_gen.cpp")
add_custom_command(
    OUTPUT "${nexus_toolkit_embedded_cpp}"
    COMMAND ${CMAKE_COMMAND} -DASSETS=${nexus_toolkit_assets_dir} -DOUT=${nexus_toolkit_embedded_cpp}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/broker/embed_toolkit.cmake
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/broker/embed_toolkit.cmake ${nexus_toolkit_asset_files}
    VERBATIM)
target_sources(nexus_app_broker PRIVATE "${nexus_toolkit_embedded_cpp}")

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
include(${CMAKE_CURRENT_LIST_DIR}/../core/cmake/test_parts.cmake)
app_check_link_libraries(nexus_app_runtime)
app_check_link_libraries(nexus_app_async_jobs)
app_check_link_libraries(nexus_app_seat_streams)
app_check_link_libraries(nexus_app_broker)
# No source under app/ carries a hash, cipher or signature of its own: core/crypto is the one copy. Allowed for now,
# each still to move with its row: the vault's AEAD and ML-KEM (the rest of its crypto is core's since #2285),
# the Starlark host's builtins, and edges' SHA-1 for git object names (core/crypto has no SHA-1 yet). Allowed to stay:
# outbound's MD5, for SMTP's CRAM-MD5 alone, which core/crypto is not to offer to anything else. Also allowed:
# the users DST test, whose RNG seed is SHA-512's first initial value (a constant, not a hash), and the planted
# fixtures below.
set(no_own_crypto_allow
    "app/vault/src/crypto_aead.cpp|app/vault/src/crypto_mlkem768.cpp|app/starlark/rust/src/game_builtins.rs|app/edges/commit_identity.cpp|app/outbound/cram_md5.cpp|app/users/tests/users_dst_test.cpp|app/cmake/no_own_crypto_planted/")
add_test(NAME app_no_own_crypto
         COMMAND ${CMAKE_COMMAND} -DSOURCE_DIRS=${CMAKE_CURRENT_SOURCE_DIR} "-DALLOW=${no_own_crypto_allow}"
                 -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/check_no_own_crypto.cmake)
# Planted runs: each must report the marker named, so a run that fails for another reason (a path that is not a
# directory, a broken script) does not pass.
set(no_own_crypto_planted
    "core_crypto|../core/crypto|holds 0x428a2f98"
    "ed25519_d|../core/vendor/monocypher/src|holds -10913610,13857413"
    "x25519_ladder|../core/vendor/monocypher/src|holds 121666"
    "keccak|../core/vendor/pqclean/common|holds 0x800000000000808a"
    "mldsa_q|../core/vendor/pqclean/crypto_sign/ml-dsa-65/clean|holds 8380417"
    "aes|cmake/no_own_crypto_planted|aes_sbox.inc holds 0x63,0x7c,0x77,0x7b"
    "chacha20|cmake/no_own_crypto_planted|chacha.cc holds expand32-bytek"
    "sha1|cmake/no_own_crypto_planted|sha1.hpp holds 0xc3d2e1f0"
    "md5|cmake/no_own_crypto_planted|md5.cpp holds 0xd76aa478"
    "mlkem_separator|cmake/no_own_crypto_planted|mlkem.mm holds 62209"
    "rust_decimal|cmake/no_own_crypto_planted|separators.rs holds 8380417"
    "rust_hex|cmake/no_own_crypto_planted|separators.rs holds 0x428a2f98"
    "mlkem_q|cmake/no_own_crypto_planted|mlkem_q.c holds 3329")
set(no_own_crypto_tests app_no_own_crypto)
foreach(planted IN LISTS no_own_crypto_planted)
    string(REPLACE "|" ";" fields "${planted}")
    list(GET fields 0 what)
    list(GET fields 1 dir)
    list(GET fields 2 marker)
    add_test(NAME app_no_own_crypto_planted_${what}
             COMMAND ${CMAKE_COMMAND} -DSOURCE_DIRS=${CMAKE_CURRENT_SOURCE_DIR}/${dir}
                     -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/check_no_own_crypto.cmake)
    set_tests_properties(app_no_own_crypto_planted_${what} PROPERTIES PASS_REGULAR_EXPRESSION "${marker}")
    list(APPEND no_own_crypto_tests app_no_own_crypto_planted_${what})
endforeach()
# A number that only contains a decimal marker (183804171, 1216653) is not one: the guard passes on it.
add_test(NAME app_no_own_crypto_boundaries
         COMMAND ${CMAKE_COMMAND} -DSOURCE_DIRS=${CMAKE_CURRENT_SOURCE_DIR}/cmake/no_own_crypto_planted/clean
                 -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/check_no_own_crypto.cmake)
list(APPEND no_own_crypto_tests app_no_own_crypto_boundaries)
# A stale allow entry fails the guard: one that names no source, and one whose files hold no marker.
add_test(NAME app_no_own_crypto_stale_missing
         COMMAND ${CMAKE_COMMAND} -DSOURCE_DIRS=${CMAKE_CURRENT_SOURCE_DIR}/cmake/no_own_crypto_planted/clean
                 -DALLOW=no_own_crypto_planted/clean/gone.cpp
                 -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/check_no_own_crypto.cmake)
set_tests_properties(app_no_own_crypto_stale_missing PROPERTIES
                     PASS_REGULAR_EXPRESSION "allowed 'no_own_crypto_planted/clean/gone.cpp' names no source")
add_test(NAME app_no_own_crypto_stale_clean
         COMMAND ${CMAKE_COMMAND} -DSOURCE_DIRS=${CMAKE_CURRENT_SOURCE_DIR}/cmake/no_own_crypto_planted/clean
                 -DALLOW=no_own_crypto_planted/clean/boundary.cpp
                 -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/check_no_own_crypto.cmake)
set_tests_properties(app_no_own_crypto_stale_clean PROPERTIES
                     PASS_REGULAR_EXPRESSION "allowed 'no_own_crypto_planted/clean/boundary.cpp' holds no marker")
list(APPEND no_own_crypto_tests app_no_own_crypto_stale_missing app_no_own_crypto_stale_clean)
set_tests_properties(${no_own_crypto_tests} PROPERTIES LABELS check
                     FAIL_REGULAR_EXPRESSION "AddressSanitizer;LeakSanitizer;UndefinedBehaviorSanitizer;runtime error:")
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
    engine/process_tree.h
    engine/process_tree.cpp
    engine/helper_pins.h
    engine/helper_pins.cpp
    engine/walled_runner.h
    engine/server_pace.cpp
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

    # Row 1.16 part 2b: each AI's committed definition, read with git through the walled runner (its own library, so
    # its trace walk builds without the engine).
    add_library(nexus_app_committed_definition STATIC
        engine/committed_definition.h
        engine/committed_definition.cpp)
    target_link_libraries(nexus_app_committed_definition PUBLIC nexus_app_walled_runner nexus_app_drivers_base)
    target_compile_options(nexus_app_committed_definition PRIVATE ${app_warnings})
    app_check_link_libraries(nexus_app_committed_definition)

    add_subdirectory(bus)
    add_subdirectory(sync)
    add_subdirectory(signin)
    add_subdirectory(window)
    add_subdirectory(window_audio)
    add_subdirectory(starlark)
    # The Prax window (row 4.3): v1's window carried into v2, over Prax at v1's pin (app/window_prax/CMakeLists.txt).
    # Prax builds with Clang only (its headers use Clang's builtins, such as __is_trivially_destructible, which GCC 15
    # does not have), as v1's window always did. On by default with Clang and AppleClang, off by default with GCC; asked
    # for with GCC, the configure stops. CI says which on every leg (-DNEXUS_PRAX_WINDOW=ON or OFF, v2-unified.yml).
    set(prax_window_default OFF)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND NOT WIN32)   # the window module has no loader on Windows yet
        set(prax_window_default ON)
    endif()
    option(NEXUS_PRAX_WINDOW "Build the Prax window layer (app/window_prax), which fetches Prax" ${prax_window_default})
    if(NEXUS_PRAX_WINDOW AND NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        message(FATAL_ERROR "NEXUS_PRAX_WINDOW is ON with ${CMAKE_CXX_COMPILER_ID}: Prax builds with Clang only "
            "(configure with -DNEXUS_PRAX_WINDOW=OFF, or with clang)")
    endif()
    if(NEXUS_PRAX_WINDOW)
        add_subdirectory(window_prax)
    else()
        message(STATUS "nexus: the Prax window layer (app/window_prax) is off (NEXUS_PRAX_WINDOW=OFF)")
    endif()
    # Loads nexus's own modules from checked bytes (engine/private_module.h): the window's and the terminals' emulator.
    add_library(nexus_app_private_module STATIC engine/private_module.h engine/private_module.cpp)
    target_include_directories(nexus_app_private_module PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
    target_link_libraries(nexus_app_private_module PUBLIC ${CMAKE_DL_LIBS})
    target_compile_options(nexus_app_private_module PRIVATE ${app_warnings})
    add_subdirectory(terminals)
    # What one script call commits, and its outbox (its own library, so its trace walk builds without the engine).
    add_library(nexus_app_script_commit STATIC
        engine/script_commit.h
        engine/script_commit.cpp)
    target_include_directories(nexus_app_script_commit PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
    target_link_libraries(nexus_app_script_commit PUBLIC nexus_app_store nexus_app_starlark)
    target_compile_options(nexus_app_script_commit PRIVATE ${app_warnings})

    add_subdirectory(ui_kit)
    add_subdirectory(migration)
    add_subdirectory(application)
    # The outbound HTTPS client of nexus_mail, nexus_bsky and nexus_discord (row 1.11).
    add_subdirectory(outbound)
    # The admin AI's two shell guards: its words are scripts/policy/admin_guards.star (swap row t-sp-admin-guards).
    add_subdirectory(guards)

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

    # Row 1.19, jobs part 2: the sweep of an AI's nexus_ssh declarations on the owned-work ledger
    # (app/broker/ssh_job_sweep.h; model app/models/JobSweep.tla).
    add_library(nexus_app_ssh_job_sweep STATIC
        broker/ssh_job_sweep.h
        broker/ssh_job_sweep.cpp)
    target_include_directories(nexus_app_ssh_job_sweep PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/..
        ${CMAKE_CURRENT_SOURCE_DIR}/../core)
    target_link_libraries(nexus_app_ssh_job_sweep PUBLIC nexus_app_broker nexus_app_jobs)
    target_compile_options(nexus_app_ssh_job_sweep PRIVATE ${app_warnings})

    add_library(nexus_app_engine STATIC
        engine/engine.h
        engine/engine.cpp
        engine/bus_wake_sink.h
        engine/bus_wake_sink.cpp
        engine/channel_lines.h
        engine/ssp_sync_bridge.h
        engine/line_buffer.h
        engine/claude_token.h
        engine/claude_token.cpp
        engine/claude_grant.h
        engine/claude_grant.cpp
        engine/claude_renewer.h
        engine/claude_renewer.cpp
        engine/claude_renewals.h
        engine/claude_renewals.cpp
        engine/claude_renewals_engine.cpp
        engine/claude_usage.h
        engine/claude_desk.h
        engine/claude_usage.cpp
        engine/vendor_usage.h
        engine/vendor_usage.cpp
        engine/vendor_usage_engine.cpp
        engine/login_reach.cpp
        engine/engine_grants.cpp
        engine/engine_friends.cpp
        engine/broker_walled_run.h
        engine/broker_walled_run.cpp
        engine/job_sweeps.h
        engine/job_sweeps.cpp
        engine/project_shell.h
        engine/project_shell.cpp
        engine/git_gateway.h
        engine/git_gateway.cpp
        engine/git_grant.h
        engine/git_grant.cpp
        engine/protected_paths.h
        engine/protected_paths.cpp
        engine/shell_setup.h
        engine/shell_setup.cpp
        engine/login_item.h
        engine/login_item.cpp
        engine/composer_checkpoint.h
        engine/roster_selection.h
        engine/tab_layout.h
        engine/tab_order.h
        engine/dashboard_tabs.h
        engine/dashboard_tabs.cpp
        engine/text_scale.h
        engine/url_opener.h
        engine/url_opener.cpp
        engine/roster_settings.h
        engine/imported_memory.cpp
        engine/roster_settings.cpp
        engine/tab_start.cpp
        engine/roster_aside.h
        engine/roster_aside.cpp
        engine/session_facts.h
        engine/session_facts.cpp
        engine/engine_status.cpp
        engine/house_pass.h
        engine/ai_checks.h
        engine/ai_checks.cpp
        engine/ai_file_look.cpp
        engine/ai_facts.h
        engine/ai_facts.cpp
        engine/friend_facts.h
        engine/friend_facts.cpp
        engine/friend_turns.h
        engine/turn_stall.h
        engine/attention_facts.h
        engine/attention_facts.cpp
        engine/picker_facts.h
        engine/picker_facts.cpp
        engine/session_actions.cpp
        engine/prompt_keys.cpp
        engine/prompt_file.cpp
        engine/prompt_shot.cpp
        engine/secret_service.h
        engine/secret_service.cpp
        engine/session_life.cpp
        engine/limit_moves.cpp
        engine/admin_mend.cpp
        engine/session_goal_person.cpp
        engine/script_fault.cpp
        engine/server_commands.cpp
        engine/sign_in_runner.h
        engine/sign_in_runner.cpp
        engine/sign_in_engine.cpp
        engine/server_dashboards.h
        engine/ui_layer_store.h
        engine/seat_closer.h
        engine/seat_endpoints.h
        engine/seat_endpoints.cpp
        engine/window_facts.h
        engine/window_actions.h
        engine/window_actions.cpp
        engine/window_transcript_actions.cpp
        engine/window_picker_actions.h
        engine/window_picker_actions.cpp
        engine/window_element_facts.h
        engine/window_facts_reader.h
        engine/window_facts_reader.cpp
        engine/terminals_file.h
        engine/window_terminals.h
        engine/window_terminals.cpp
        engine/window_host.h
        engine/window_host.cpp
        engine/window_edit_keys.h
        engine/window_key_rules.h
        engine/window_key_rules.cpp
        engine/window_layer.h
        engine/window_layer.cpp
        engine/window_keys.h
        engine/window_keys.cpp
        engine/window_comfort.h
        engine/remote_link.h
        engine/remote_link.cpp
        engine/window_door.h
        engine/window_door.cpp
        engine/window_state.h
        engine/window_state.cpp
        engine/window_sections/cursor.cpp
        engine/window_sections/find.cpp
        engine/window_sections/transcript.cpp
        engine/window_sections/link.cpp
        engine/window_sections/lock.cpp
        engine/window_sections/menu.cpp
        engine/window_sections/modal.cpp
        engine/window_sections/secrets.cpp
        engine/window_sections/prompt.cpp
        engine/window_sections/session.cpp
        engine/window_sections/clock.cpp
        engine/window_sections/dashboard.cpp
        engine/window_sections/tabs.cpp
        engine/window_sections/text.cpp
        engine/window_sections/terminal.cpp
        engine/window_sections/picker.cpp
        engine/window_sections/window.cpp
        engine/window_module.h
        engine/window_module.cpp
        engine/window_painter.h
        engine/kept_key.h
        engine/press_owner.h
        engine/window_record_kinds.h
        engine/window_sounds.h
        engine/window_sounds.cpp
        engine/window_secret_card.cpp
        engine/window_secrets.h
        engine/window_secrets.cpp
        engine/overlay_channel.h
        engine/window_overlay.h
        engine/window_overlay.cpp
        engine/window_notices.cpp
        engine/terminals_engine.cpp
        engine/awake_clock.h
        engine/app_keeper.h
        engine/client_channel.h
        engine/window_link.h
        engine/wall_enforcer.h
        engine/wall_enforcer.cpp
        engine/admin_guard_jobs.h
        engine/admin_guard_jobs.cpp
        engine/image_fitter.h
        engine/image_fitter.cpp
        engine/bus_set_aside_notice.h
        engine/bus_set_aside_notice.cpp
        engine/muse_stuck_line.h
        engine/muse_stuck_line.cpp
        engine/reply_image.h
        engine/reply_image.cpp
        engine/reply_image_engine.cpp
        engine/long_answers_engine.cpp
        engine/attachment_receive.h
        engine/attachment_receive.cpp
        engine/attachment_engine.cpp
        engine/attachment_send.cpp
        engine/outbound_tools.h
        engine/outbound_tools.cpp)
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
        nexus_app_guards
        nexus_app_async_jobs
        nexus_app_seat_streams
        nexus_app_walled_runner
        nexus_app_committed_definition
        nexus_app_script_commit
        nexus_app_outbound
        nexus_app_signin
        nexus_app_bridge
        nexus_app_runtime
        nexus_app_broker
        nexus_app_board_host
        nexus_app_ssh_job_sweep
        nexus_app_store
        nexus_app_vault
        nexus_app_vault_platform
        nexus_app_wall
        nexus_app_users
        nexus_app_jobs
        nexus_app_edges
        nexus_app_drivers
        nexus_app_bus
        nexus_app_sync
        nexus_app_terminals
        nexus_app_private_module
        nexus_app_window
        nexus_app_window_audio
        nexus_app_starlark
        nexus_ui_kit
        nexus_app_migration
        nexus_app_importer
        nexus_app_jobs_store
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
    if(UNIX)
        target_sources(nexus_app_engine PRIVATE engine/application_pair.h engine/application_pair.cpp)
    endif()
    target_compile_options(nexus_app_engine PRIVATE ${app_warnings})
    if(APPLE)
        # ai_file_look.cpp asks macOS privacy's preflight with a CFString.
        target_link_libraries(nexus_app_engine PRIVATE "-framework CoreFoundation")
        target_link_libraries(nexus_app_engine PUBLIC "-framework CoreServices")   # url_opener.cpp
    endif()
    if(APPLE)
        target_sources(nexus_app_engine PRIVATE engine/window_comfort_mac.mm engine/system_notices_mac.mm engine/login_item_mac.mm)
        target_link_libraries(nexus_app_engine PUBLIC "-framework UserNotifications")
        set_source_files_properties(engine/window_comfort_mac.mm engine/system_notices_mac.mm engine/login_item_mac.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
        target_link_libraries(nexus_app_engine PUBLIC "-framework AppKit" "-framework IOKit")
    else()
        target_sources(nexus_app_engine PRIVATE engine/window_comfort.cpp)
    endif()
    if(NEXUS_APP_TESTS)
        target_compile_definitions(nexus_app_engine PUBLIC NEXUS_APP_ENGINE_TESTS=1)
    endif()
    # What nexus_version says of the server: the project's version and the commit it was configured at. The commit is
    # read again when HEAD moves, and only engine_status.cpp is compiled again for it. Neither known: left out.
    set(nexus_engine_version "")
    if(CMAKE_PROJECT_NAME STREQUAL "nexus_v2")
        set(nexus_engine_version "${CMAKE_PROJECT_VERSION}")
    endif()
    set(nexus_engine_commit "")
    find_package(Git QUIET)
    if(GIT_EXECUTABLE)
        execute_process(
            COMMAND "${GIT_EXECUTABLE}" -C "${CMAKE_CURRENT_SOURCE_DIR}" rev-parse HEAD --path-format=absolute
                    --git-path logs/HEAD
            OUTPUT_VARIABLE nexus_engine_git OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
        if(nexus_engine_git MATCHES "^([0-9a-f]+)[\r\n]+(.+)$")
            set(nexus_engine_commit "${CMAKE_MATCH_1}")
            if(EXISTS "${CMAKE_MATCH_2}")
                set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_MATCH_2}")
            endif()
        endif()
    endif()
    set_source_files_properties(engine/engine_status.cpp PROPERTIES COMPILE_DEFINITIONS
        "NEXUS_ENGINE_VERSION_STR=\"${nexus_engine_version}\";NEXUS_ENGINE_COMMIT_STR=\"${nexus_engine_commit}\"")
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_compile_definitions(nexus_app_engine PRIVATE
            NEXUS_WALL_EXEC_BIN="$<TARGET_FILE:nexus-wall-exec>")
        add_dependencies(nexus_app_engine nexus-wall-exec)
    endif()

    # The application's version: its manifest's, and what the window says it is (/help's title, a dashboard).
    set(nexus_v2_app_version 2.0.0)
    set_property(SOURCE engine/engine.cpp APPEND PROPERTY COMPILE_DEFINITIONS
        NEXUS_WINDOW_VERSION="${nexus_v2_app_version}")
    add_library(application SHARED engine/engine_entry.cpp)
    if(APPLE)
        target_sources(application PRIVATE engine/no_native_window.cpp)
    endif()
    target_compile_definitions(application PRIVATE
        NEXUS_APP_MODULE_EXPORTS
        NEXUS_APP_VERSION_STR="${nexus_v2_app_version}")
    target_link_libraries(application PRIVATE nexus_app_engine)
    target_compile_options(application PRIVATE ${app_warnings})
    if(TARGET nexus_app_terminal_screens)
        # The server role's terminals' emulator, inside this module (terminals/vterm/vterm_module.h).
        target_link_libraries(application PRIVATE nexus_app_terminal_screens)
        target_compile_definitions(application PRIVATE NEXUS_TERMINAL_MODULE=1)
    endif()
    # The window role draws with the Prax window (row 4.3) from a module of its own, application_window, which only the
    # window role's entry loads (engine/engine_entry.cpp, app/engine/window_module.h): the application module itself,
    # which the server role loads too, holds no Prax and needs none of Prax's libraries. The window module's SHA-256 is
    # compiled into the application module, which refuses any other.
    # The module itself is defined with the layer (app/window_prax/CMakeLists.txt), built for macOS 26 as Prax is.
    if(TARGET application_window)
        set(window_module_sha_dir "${CMAKE_CURRENT_BINARY_DIR}/generated")
        set(window_module_sha_header "${window_module_sha_dir}/window_module_sha256.h")
        add_custom_command(OUTPUT "${window_module_sha_header}"
            COMMAND ${CMAKE_COMMAND} -DMODULE=$<TARGET_FILE:application_window> "-DOUT=${window_module_sha_header}"
                    -P "${CMAKE_CURRENT_SOURCE_DIR}/window_prax/cmake/window_module_sha256.cmake"
            DEPENDS application_window "${CMAKE_CURRENT_SOURCE_DIR}/window_prax/cmake/window_module_sha256.cmake"
            COMMENT "Recording the window module's SHA-256 for the application module"
            VERBATIM)
        target_sources(application PRIVATE "${window_module_sha_header}")
        target_include_directories(application PRIVATE "${window_module_sha_dir}")
        target_compile_definitions(application PRIVATE NEXUS_WINDOW_MODULE=1)

        # app_window_prax_module_checks: on the binaries, the application module and nexus-engine hold no Prax symbol
        # and the window module does (the reversed witness); on Linux the application module loads only the libraries
        # the app's list allows (no fontconfig: a headless server has none); and the window role's loader takes the
        # module this build made and refuses any other.
        foreach(binary application nexus-engine)
            add_test(NAME app_${binary}_holds_no_prax
                COMMAND ${CMAKE_COMMAND} -DNM=${CMAKE_NM} -DBINARY=$<TARGET_FILE:${binary}>
                        -P ${CMAKE_CURRENT_SOURCE_DIR}/window_prax/cmake/no_prax_check.cmake)
            set_tests_properties(app_${binary}_holds_no_prax PROPERTIES LABELS "unit;check" TIMEOUT 30)
        endforeach()
        add_test(NAME app_window_module_holds_prax
            COMMAND ${CMAKE_COMMAND} -DNM=${CMAKE_NM} -DBINARY=$<TARGET_FILE:application_window>
                    -P ${CMAKE_CURRENT_SOURCE_DIR}/window_prax/cmake/no_prax_check.cmake)
        set_tests_properties(app_window_module_holds_prax PROPERTIES LABELS "unit;check" TIMEOUT 30
            PASS_REGULAR_EXPRESSION "holds Prax: [1-9]")
        if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            # The outbound client's TLS library (row 1.11, app/outbound), where this build links it; nothing else more.
            set(application_also_loads)
            if(NEXUS_OUTBOUND_HAS_OPENSSL)
                set(application_also_loads libssl.so.3,libcrypto.so.3)
            endif()
            add_test(NAME app_application_loads_no_window_library
                COMMAND ${CMAKE_COMMAND} -DCHECK_FILES= -DPLATFORM=linux -DFORMAT=${app_inputs_format}
                        -DTOOL=${app_inputs_tool} -DBINARY=$<TARGET_FILE:application> -DSANITIZED=OFF
                        "-DALSO_ALLOWED=${application_also_loads}"
                        -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/app_inputs_check.cmake)
            set_tests_properties(app_application_loads_no_window_library PROPERTIES LABELS "unit;check" TIMEOUT 30)
        endif()
        if(NEXUS_APP_TESTS)
            add_executable(app_window_module_load_test tests/window_module_load_test.cpp engine/window_module.cpp)
            add_dependencies(app_window_module_load_test application_window)
            target_sources(app_window_module_load_test PRIVATE "${window_module_sha_header}")
            target_include_directories(app_window_module_load_test PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/.. ${CMAKE_CURRENT_SOURCE_DIR}/../core "${window_module_sha_dir}")
            target_link_libraries(app_window_module_load_test PRIVATE nexus_app_private_module nexus_core_crypto nexus_core_platform ${CMAKE_DL_LIBS})
            target_compile_options(app_window_module_load_test PRIVATE ${app_warnings})
            target_compile_definitions(app_window_module_load_test PRIVATE
                NEXUS_WINDOW_MODULE_PATH="$<TARGET_FILE:application_window>")
            file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_window_module_load_test)
            add_test(NAME app_window_module_load_test COMMAND app_window_module_load_test
                     WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_window_module_load_test)
            set_tests_properties(app_window_module_load_test PROPERTIES LABELS "unit" TIMEOUT 30)

            # The window role by its own entry (engine/engine_entry.cpp, compiled into the test), with the real window module
            # beside it: what the entry gives the engine is what a run of the role shows, and a line lost there fails here.
            if(NOT WIN32)
                add_executable(app_window_entry_test tests/window_entry_test.cpp engine/engine_entry.cpp
                    "${window_module_sha_header}")
                target_include_directories(app_window_entry_test PRIVATE "${window_module_sha_dir}")
                target_compile_definitions(app_window_entry_test PRIVATE NEXUS_WINDOW_MODULE=1 NEXUS_APP_MODULE_EXPORTS
                    NEXUS_APP_VERSION_STR="${nexus_v2_app_version}")
                target_link_libraries(app_window_entry_test PRIVATE nexus_app_engine ${CMAKE_DL_LIBS})
                target_compile_options(app_window_entry_test PRIVATE ${app_warnings})
                add_dependencies(app_window_entry_test application_window)
                set(window_entry_dir ${CMAKE_CURRENT_BINARY_DIR}/run/app_window_entry_test)
                file(MAKE_DIRECTORY ${window_entry_dir}/state)
                set_target_properties(app_window_entry_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${window_entry_dir})
                add_custom_command(TARGET app_window_entry_test POST_BUILD
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:application_window> ${window_entry_dir})
                add_test(NAME app_window_entry_test COMMAND app_window_entry_test "${CMAKE_CURRENT_SOURCE_DIR}/.."
                         WORKING_DIRECTORY ${window_entry_dir})
                set_tests_properties(app_window_entry_test PROPERTIES LABELS "functional" TIMEOUT 30)
            endif()

            # The module in a real install: core's signed package carries it (core place-app --window-module), core
            # places it in apps/<build id>/ beside the application, and the window role core starts there loads it.
            # POSIX only, as engine_state_dir_test: it hands core's child its connection on descriptor 0.
            if(NOT WIN32)
                add_executable(app_window_module_install_test tests/window_module_install_test.cpp)
                add_dependencies(app_window_module_install_test nexus_core application application_window)
                target_sources(app_window_module_install_test PRIVATE "${window_module_sha_header}")
                target_include_directories(app_window_module_install_test PRIVATE
                    ${CMAKE_CURRENT_SOURCE_DIR}/.. ${CMAKE_CURRENT_SOURCE_DIR}/../core "${window_module_sha_dir}")
                target_link_libraries(app_window_module_install_test PRIVATE
                    nexus_core_supervisor nexus_core_boot nexus_core_record nexus_core_link nexus_core_crypto nexus_core_platform)
                target_compile_options(app_window_module_install_test PRIVATE ${app_warnings})
                target_compile_definitions(app_window_module_install_test PRIVATE
                    NEXUS_WI_CORE_BIN="$<TARGET_FILE:nexus_core>"
                    NEXUS_WI_APP_LIB="$<TARGET_FILE:application>"
                    NEXUS_WI_WINDOW_MODULE="$<TARGET_FILE:application_window>")
                file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_window_module_install_test)
                add_test(NAME app_window_module_install_test COMMAND app_window_module_install_test
                         WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_window_module_install_test)
                set_tests_properties(app_window_module_install_test PROPERTIES LABELS "unit;functional" TIMEOUT 120)
            endif()
        endif()
    endif()

    add_executable(nexus-engine engine/engine_main.cpp)
    target_link_libraries(nexus-engine PRIVATE nexus_app_engine)
    target_compile_options(nexus-engine PRIVATE ${app_warnings})
    set_target_properties(nexus-engine PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
    # Prax is the window module's alone (row 4.3), checked on the binaries (app_window_prax_module_checks below): the
    # application module and nexus-engine hold no Prax symbol, and the window module does.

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

        # The Go helpers the broker runs (app/broker/ssh_github.cpp names them), in Contents/Resources/bin with their
        # licences: built here from this commit's tools/, as v1 builds them for its server's bin/ (CMakeLists.txt,
        # docs/builds.md), their modules held to each go.sum. A nova-* program is the machine's own.
        find_program(NEXUS_GO go HINTS "$ENV{HOME}/sdk/bin" /opt/homebrew/bin REQUIRED)
        set(app_helper_dir "${CMAKE_CURRENT_BINARY_DIR}/helpers")
        file(MAKE_DIRECTORY "${app_helper_dir}")
        set(app_helpers cairn config roadmap sandbox tools)
        set(app_helper_files)
        foreach(helper IN LISTS app_helpers)
            set(helper_src "${CMAKE_CURRENT_SOURCE_DIR}/../tools/${helper}")
            if(helper STREQUAL "tools")
                set(helper_src "${CMAKE_CURRENT_SOURCE_DIR}/../tools/toolkit")
            endif()
            set(helper_bin "${app_helper_dir}/nexus-${helper}")
            file(GLOB_RECURSE helper_inputs CONFIGURE_DEPENDS "${helper_src}/*.go" "${helper_src}/go.mod"
                "${helper_src}/go.sum" "${helper_src}/*.sql" "${helper_src}/*.tmpl" "${helper_src}/assets/*"
                "${CMAKE_CURRENT_SOURCE_DIR}/../tools/capabilities/*")
            nexus_core_sign_file_command(helper_sign "${helper_bin}")
            add_custom_command(OUTPUT "${helper_bin}"
                COMMAND ${CMAKE_COMMAND} -E env CGO_ENABLED=0 GOTOOLCHAIN=local
                    "${NEXUS_GO}" build -mod=readonly -trimpath -buildvcs=false -o "${helper_bin}" .
                COMMAND ${helper_sign}
                WORKING_DIRECTORY "${helper_src}"
                DEPENDS ${helper_inputs}
                COMMENT "Building and signing nexus-${helper}"
                VERBATIM)
            configure_file("${helper_src}/LICENSE" "${helper_bin}.LICENSE" COPYONLY)
            list(APPEND app_helper_files "${helper_bin}" "${helper_bin}.LICENSE")
        endforeach()
        add_custom_target(nexus_app_helpers DEPENDS ${app_helper_files})
        add_dependencies(nexus_unified_client_app nexus_app_helpers)
        nexus_core_bundle_resources(nexus_unified_client_app Resources/bin ${app_helper_files})

        target_link_libraries(nexus_unified_client_app PRIVATE
            nexus_app_engine
            "-framework AppKit"
            "-framework Cocoa"
            "-framework IOSurface"
            "-framework QuartzCore"
            "-framework CoreGraphics"
            "-framework Foundation"
            "-framework Security")
        target_compile_options(nexus_unified_client_app PRIVATE ${app_warnings})
        set_target_properties(nexus_unified_client_app PROPERTIES
            OUTPUT_NAME "Nexus"
            MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/engine/Info.plist.in"
            # The signature's own identifier, and v1's: macOS keeps the person's privacy grants by it.
            MACOSX_BUNDLE_GUI_IDENTIFIER "${NEXUS_SIGN_ID}"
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
        if(TARGET application_window)
            # The window role's own module, beside the application module, which loads it (row 4.3).
            add_dependencies(nexus_unified_client_app application_window)
            add_custom_command(TARGET nexus_unified_client_app POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "$<TARGET_FILE:application_window>"
                    "$<TARGET_BUNDLE_CONTENT_DIR:nexus_unified_client_app>/MacOS/$<TARGET_FILE_NAME:application_window>"
                COMMENT "Staging the window module into Nexus.app/Contents/MacOS")
        endif()
        # The source it is made from, sealed with the rest. A new commit relinks the application module (its commit is in
        # engine_status.cpp), and so the app.
        add_custom_command(TARGET nexus_unified_client_app POST_BUILD
            COMMAND ${CMAKE_COMMAND} "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/.."
                "-DDEST=$<TARGET_BUNDLE_CONTENT_DIR:nexus_unified_client_app>/Resources/drivers/source"
                "-DVERSION=${nexus_engine_version}" -P "${CMAKE_CURRENT_SOURCE_DIR}/engine/stage_source.cmake"
            COMMENT "Staging the source into Nexus.app/Contents/Resources"
            VERBATIM)
        nexus_core_sign_program(nexus_unified_client_app)

        if(NEXUS_APP_TESTS)
            # The bundle as this build made it, icon, scripts and application.dylib sealed by its signature.
            add_test(NAME macos_nexus_app_signature
                COMMAND /usr/bin/codesign --verify --deep --strict --verbose=2
                    "$<TARGET_BUNDLE_DIR:nexus_unified_client_app>")
            set_tests_properties(macos_nexus_app_signature PROPERTIES LABELS "functional" TIMEOUT 60)

            find_program(NEXUS_DESKTOP_FIXTURE_PYTHON NAMES python3 REQUIRED)
            add_test(NAME macos_nexus_app_identity
                COMMAND ${CMAKE_COMMAND}
                    "-DAPP=$<TARGET_BUNDLE_DIR:nexus_unified_client_app>" "-DID=${NEXUS_SIGN_ID}"
                    "-DHELPERS=${app_helpers}"
                    -P "${CMAKE_CURRENT_SOURCE_DIR}/engine/macos_app_identity_check.cmake")
            set_tests_properties(macos_nexus_app_identity PROPERTIES LABELS "functional" TIMEOUT 60)

            # A headless nexus is started, opened again and ended; its state and home are the test's own, in a directory
            # short enough for a socket's path.
            add_test(NAME macos_nexus_app_launch
                COMMAND "${NEXUS_DESKTOP_FIXTURE_PYTHON}" -I "${CMAKE_CURRENT_SOURCE_DIR}/../tests/build/nexus_app_launch_test.py"
                    "$<TARGET_FILE:nexus_unified_client_app>" /tmp)
            set_tests_properties(macos_nexus_app_launch PROPERTIES LABELS "functional" TIMEOUT 400)

            # tools/nexus-update: one update of an installed nexus and the ways back, with states and copies of its own.
            add_test(NAME macos_nexus_update
                COMMAND "${NEXUS_DESKTOP_FIXTURE_PYTHON}" -I "${CMAKE_CURRENT_SOURCE_DIR}/../tests/build/nexus_update_test.py"
                    "$<TARGET_BUNDLE_DIR:nexus_unified_client_app>" "${CMAKE_CURRENT_SOURCE_DIR}/.." /tmp)
            set_tests_properties(macos_nexus_update PROPERTIES LABELS "functional" TIMEOUT 600)

            # tools/nexus-update-client, on made-up apps and signers of its own (none in the person's keychains).
            add_test(NAME macos_update_client_test
                COMMAND "${NEXUS_DESKTOP_FIXTURE_PYTHON}" -I
                    "${CMAKE_CURRENT_SOURCE_DIR}/../tests/build/update_client_test.py" "${CMAKE_CURRENT_SOURCE_DIR}/..")
            set_tests_properties(macos_update_client_test PROPERTIES LABELS "functional" TIMEOUT 180)

            add_test(NAME macos_nexus_app_window_classes_once
                COMMAND ${CMAKE_COMMAND}
                    "-DPROGRAM=$<TARGET_FILE:nexus_unified_client_app>" "-DMODULE=$<TARGET_FILE:application>"
                    -P "${CMAKE_CURRENT_SOURCE_DIR}/engine/macos_window_classes_once.cmake")
            set_tests_properties(macos_nexus_app_window_classes_once PROPERTIES LABELS "check" TIMEOUT 30)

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
            add_test(NAME macos_nexus_app_restart
                COMMAND ${CMAKE_COMMAND}
                    "-DNEXUS_APP=$<TARGET_FILE:nexus_unified_client_app>" -DFAULT=ON
                    -P "${CMAKE_CURRENT_SOURCE_DIR}/engine/macos_local_pair_test.cmake")
            set_tests_properties(macos_nexus_app_restart PROPERTIES LABELS "functional" TIMEOUT 60)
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

        # The admin AI's shell guards judged off the loop (engine/admin_guard_jobs.h), on the coordinator's manual
        # executor, with their words from the repository's own Starlark tree. POSIX only (it makes a directory).
        if(NOT WIN32)
            add_executable(app_engine_admin_guard_jobs_test engine/admin_guard_jobs_test.cpp)
            target_link_libraries(app_engine_admin_guard_jobs_test PRIVATE nexus_app_engine)
            target_compile_options(app_engine_admin_guard_jobs_test PRIVATE ${app_warnings})
            target_compile_definitions(app_engine_admin_guard_jobs_test PRIVATE
                NEXUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
            file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_admin_guard_jobs_test)
            add_test(NAME app_engine_admin_guard_jobs_test COMMAND app_engine_admin_guard_jobs_test
                     WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_admin_guard_jobs_test)
            set_tests_properties(app_engine_admin_guard_jobs_test PROPERTIES LABELS "unit" TIMEOUT 60)
        endif()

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
        # t-sp-later-vault: the server's entry points give the engine the vault's wrapping-key store; core files off.
        add_executable(app_engine_server_wrap_store_test engine/engine_server_wrap_store_test.cpp)
        target_link_libraries(app_engine_server_wrap_store_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_server_wrap_store_test PRIVATE ${app_warnings})
        set(server_wrap_dir "${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_server_wrap_store_test")
        file(MAKE_DIRECTORY "${server_wrap_dir}")
        add_test(NAME app_engine_server_wrap_store_test COMMAND app_engine_server_wrap_store_test
                 WORKING_DIRECTORY "${server_wrap_dir}")
        set_tests_properties(app_engine_server_wrap_store_test PROPERTIES LABELS "unit;functional" TIMEOUT 60)
        # Row 5.1: the engine opens a finished import and refuses one cut off part way.
        add_executable(app_engine_import_gate_test engine/engine_import_gate_test.cpp)
        target_link_libraries(app_engine_import_gate_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_import_gate_test PRIVATE ${app_warnings})
        set(import_gate_dir "${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_import_gate_test")
        file(MAKE_DIRECTORY "${import_gate_dir}")
        add_test(NAME app_engine_import_gate_test COMMAND app_engine_import_gate_test
                 WORKING_DIRECTORY "${import_gate_dir}")
        set_tests_properties(app_engine_import_gate_test PROPERTIES LABELS "unit;functional" TIMEOUT 60)
        # Row 5.3: the engine opens imported v1 sessions as its own, with their transcripts' times and v1's server id.
        add_executable(app_engine_import_native_test engine/engine_import_native_test.cpp)
        target_link_libraries(app_engine_import_native_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_import_native_test PRIVATE ${app_warnings})
        set(import_native_dir "${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_import_native_test")
        file(MAKE_DIRECTORY "${import_native_dir}")
        add_test(NAME app_engine_import_native_test COMMAND app_engine_import_native_test
                 WORKING_DIRECTORY "${import_native_dir}")
        set_tests_properties(app_engine_import_native_test PROPERTIES LABELS "unit;functional" TIMEOUT 60)
        # Row 5.3: the gate's release, opened by the engine: held mail given with one transcript entry, a timer fires.
        add_executable(app_engine_import_release_test engine/engine_import_release_test.cpp)
        target_link_libraries(app_engine_import_release_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_import_release_test PRIVATE ${app_warnings})
        set(import_release_dir "${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_import_release_test")
        file(MAKE_DIRECTORY "${import_release_dir}")
        add_test(NAME app_engine_import_release_test COMMAND app_engine_import_release_test
                 WORKING_DIRECTORY "${import_release_dir}")
        set_tests_properties(app_engine_import_release_test PROPERTIES LABELS "functional" TIMEOUT 60)
        # An install of a real one's shape, imported and opened: every tab of every AI is here and starts.
        add_executable(app_engine_import_tabs_test engine/engine_import_tabs_test.cpp)
        target_link_libraries(app_engine_import_tabs_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_import_tabs_test PRIVATE ${app_warnings})
        set(import_tabs_dir "${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_import_tabs_test")
        file(MAKE_DIRECTORY "${import_tabs_dir}")
        add_test(NAME app_engine_import_tabs_test COMMAND app_engine_import_tabs_test
                 WORKING_DIRECTORY "${import_tabs_dir}")
        set_tests_properties(app_engine_import_tabs_test PROPERTIES LABELS "functional" TIMEOUT 60)
        # Row 5.3: an AI off duty in v1 is off duty in the engine, and is given what v1 held for it only once it is back.
        add_executable(app_engine_import_duty_test engine/engine_import_duty_test.cpp)
        target_link_libraries(app_engine_import_duty_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_import_duty_test PRIVATE ${app_warnings})
        set(import_duty_dir "${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_import_duty_test")
        file(MAKE_DIRECTORY "${import_duty_dir}")
        add_test(NAME app_engine_import_duty_test COMMAND app_engine_import_duty_test
                 WORKING_DIRECTORY "${import_duty_dir}")
        set_tests_properties(app_engine_import_duty_test PROPERTIES LABELS "functional" TIMEOUT 60)
        # Row 5.3: what an import takes of v1's window, read with the v2 window's own readers.
        add_executable(app_engine_import_window_test tests/engine_import_window_test.cpp)
        target_link_libraries(app_engine_import_window_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_import_window_test PRIVATE ${app_warnings})
        set(import_window_dir "${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_import_window_test")
        file(MAKE_DIRECTORY "${import_window_dir}")
        add_test(NAME app_engine_import_window_test COMMAND app_engine_import_window_test
                         ${CMAKE_CURRENT_SOURCE_DIR}/migration/tests/v1_recorded/hub_stopped/v1
                 WORKING_DIRECTORY "${import_window_dir}")
        set_tests_properties(app_engine_import_window_test PROPERTIES LABELS unit TIMEOUT 60)
        # An imported server starts nothing, gives nothing and fires nothing before the person's word (engine/import_hold.h).
        add_executable(app_engine_import_hold_test engine/engine_import_hold_test.cpp)
        target_link_libraries(app_engine_import_hold_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_import_hold_test PRIVATE ${app_warnings})
        set(import_hold_dir "${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_import_hold_test")
        file(MAKE_DIRECTORY "${import_hold_dir}")
        add_test(NAME app_engine_import_hold_test COMMAND app_engine_import_hold_test
                 WORKING_DIRECTORY "${import_hold_dir}")
        set_tests_properties(app_engine_import_hold_test PROPERTIES LABELS "functional" TIMEOUT 60)
        # Row 5.3: an imported server works where v1's did: a nexus_github call on a mas-bandwidth repository goes through.
        add_executable(app_engine_import_domain_test engine/engine_import_domain_test.cpp)
        target_link_libraries(app_engine_import_domain_test PRIVATE nexus_app_engine)
        target_compile_definitions(app_engine_import_domain_test PRIVATE NEXUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
        target_compile_options(app_engine_import_domain_test PRIVATE ${app_warnings})
        set(import_domain_dir "${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_import_domain_test")
        file(MAKE_DIRECTORY "${import_domain_dir}")
        add_test(NAME app_engine_import_domain_test COMMAND app_engine_import_domain_test
                 WORKING_DIRECTORY "${import_domain_dir}")
        set_tests_properties(app_engine_import_domain_test PROPERTIES LABELS "functional" TIMEOUT 60)
        # Row 5.4: a Claude sign-in as v1's own helper leaves it, imported, is the one v2's start takes its token from.
        add_executable(app_engine_import_sign_in_test engine/engine_import_sign_in_test.cpp)
        target_link_libraries(app_engine_import_sign_in_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_import_sign_in_test PRIVATE ${app_warnings})
        set(import_sign_in_dir "${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_import_sign_in_test")
        file(MAKE_DIRECTORY "${import_sign_in_dir}")
        add_test(NAME app_engine_import_sign_in_test COMMAND app_engine_import_sign_in_test
                 WORKING_DIRECTORY "${import_sign_in_dir}")
        set_tests_properties(app_engine_import_sign_in_test PROPERTIES LABELS "functional" TIMEOUT 60)
        # Row 5.1: `nexus-engine import` end to end: a made-up v1 directory, a run, a refused second run.
        add_test(NAME nexus_engine_import_cli
                 COMMAND ${CMAKE_COMMAND} "-DENGINE=$<TARGET_FILE:nexus-engine>"
                         "-DWORK=${CMAKE_CURRENT_BINARY_DIR}/run/nexus_engine_import_cli"
                         -P "${CMAKE_CURRENT_SOURCE_DIR}/engine/engine_import_cli_test.cmake")
        set_tests_properties(nexus_engine_import_cli PROPERTIES LABELS "functional" TIMEOUT 60)
        # Row 5.8: the acceptance run's own tools, on the made-up v1: the import holds what a reader of v1's files that
        # shares no code with the importer counts, a wrong import does not, and a reply and the timers resolve.
        add_executable(app_engine_import_accept tests/engine_import_accept.cpp)
        target_link_libraries(app_engine_import_accept PRIVATE nexus_app_engine)
        target_compile_options(app_engine_import_accept PRIVATE ${app_warnings})
        add_test(NAME app_engine_import_accept_test
                 COMMAND ${CMAKE_COMMAND} "-DENGINE=$<TARGET_FILE:nexus-engine>"
                         "-DACCEPT=$<TARGET_FILE:app_engine_import_accept>"
                         "-DCOUNT=${CMAKE_CURRENT_SOURCE_DIR}/tests/engine_import_accept.py"
                         "-DWORK=${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_import_accept_test"
                         -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/engine_import_accept_test.cmake")
        set_tests_properties(app_engine_import_accept_test PROPERTIES LABELS "functional" TIMEOUT 60)
        # The counter's own reading of v1's log against its snapshot.
        find_program(NEXUS_DESKTOP_FIXTURE_PYTHON NAMES python3 REQUIRED)
        add_test(NAME app_engine_import_accept_log_test
                 COMMAND "${NEXUS_DESKTOP_FIXTURE_PYTHON}" -I "${CMAKE_CURRENT_SOURCE_DIR}/tests/engine_import_accept_log_test.py"
                         "${CMAKE_CURRENT_SOURCE_DIR}/tests/engine_import_accept.py" "${CMAKE_CURRENT_BINARY_DIR}")
        set_tests_properties(app_engine_import_accept_log_test PROPERTIES LABELS "functional;switch" TIMEOUT 60)
        # What v1's window may have that is older, odd or damaged: import and counter agree on each.
        add_test(NAME app_engine_import_accept_window_test
                 COMMAND "${NEXUS_DESKTOP_FIXTURE_PYTHON}" -I "${CMAKE_CURRENT_SOURCE_DIR}/tests/engine_import_accept_window_test.py"
                         $<TARGET_FILE:nexus-engine> $<TARGET_FILE:app_engine_import_accept>
                         "${CMAKE_CURRENT_SOURCE_DIR}/tests/engine_import_accept.py" "${CMAKE_CURRENT_BINARY_DIR}")
        set_tests_properties(app_engine_import_accept_window_test PROPERTIES LABELS "functional;switch" TIMEOUT 300)
        # The proof of that comparison: an engine whose import is made of copies of its sources, in which each line that writes something
        # can be switched off by itself (tests/engine_import_lines.py). Made by the nightly test that runs it, and by nothing else; the
        # shipped importer's sources have no such thing in them.
        if(NOT WIN32)
            set(import_lines_dir "${CMAKE_CURRENT_BINARY_DIR}/import_lines")
            file(GLOB import_lines_of RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}/migration" CONFIGURE_DEPENDS
                 "${CMAKE_CURRENT_SOURCE_DIR}/migration/importer_*.cpp")
            list(APPEND import_lines_of v1_json.cpp v1_parsers.cpp)
            set(import_lines_from ${import_lines_of})
            list(TRANSFORM import_lines_from PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/migration/")
            list(TRANSFORM import_lines_of PREPEND "${import_lines_dir}/")
            add_custom_command(OUTPUT ${import_lines_of} "${import_lines_dir}/engine_import_lines.h" "${import_lines_dir}/lines.tsv"
                               COMMAND "${NEXUS_DESKTOP_FIXTURE_PYTHON}" -I "${CMAKE_CURRENT_SOURCE_DIR}/tests/engine_import_lines.py"
                                       "${CMAKE_CURRENT_SOURCE_DIR}/.." "${import_lines_dir}"
                               DEPENDS tests/engine_import_lines.py ${import_lines_from} VERBATIM)
            add_executable(app_engine_import_lines EXCLUDE_FROM_ALL engine/engine_main.cpp ${import_lines_of})
            target_include_directories(app_engine_import_lines PRIVATE "${import_lines_dir}")
            target_link_libraries(app_engine_import_lines PRIVATE nexus_app_engine)
            target_compile_features(app_engine_import_lines PRIVATE cxx_std_20)
            add_test(NAME app_engine_import_lines_build
                     COMMAND ${CMAKE_COMMAND} --build "${CMAKE_BINARY_DIR}" --target app_engine_import_lines)
            set_tests_properties(app_engine_import_lines_build PROPERTIES LABELS "functional;switch;nightly" TIMEOUT 1800
                                 FIXTURES_SETUP app_engine_import_lines)
            add_test(NAME app_engine_import_lines_test
                     COMMAND "${NEXUS_DESKTOP_FIXTURE_PYTHON}" -I "${CMAKE_CURRENT_SOURCE_DIR}/tests/engine_import_lines_test.py"
                             $<TARGET_FILE:app_engine_import_lines> "${import_lines_dir}/lines.tsv" $<TARGET_FILE:app_engine_import_accept>
                             "${CMAKE_CURRENT_SOURCE_DIR}/tests/engine_import_accept.py" "${CMAKE_CURRENT_SOURCE_DIR}/../tools/nexus-switch"
                             "${CMAKE_CURRENT_BINARY_DIR}" --known "${CMAKE_CURRENT_SOURCE_DIR}/tests/engine_import_lines_known.txt")
            set_tests_properties(app_engine_import_lines_test PROPERTIES LABELS "functional;switch;nightly" TIMEOUT 3600
                                 FIXTURES_REQUIRED app_engine_import_lines)
        endif()
        # Each look of the import, the release and the counters fails once.
        if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            add_library(app_engine_look_fault MODULE tests/look_fault.cpp)
            target_link_libraries(app_engine_look_fault PRIVATE ${CMAKE_DL_LIBS})
            add_test(NAME app_engine_import_looks_test
                     COMMAND "${NEXUS_DESKTOP_FIXTURE_PYTHON}" -I "${CMAKE_CURRENT_SOURCE_DIR}/tests/engine_import_looks_test.py"
                             $<TARGET_FILE:nexus-engine> $<TARGET_FILE:app_engine_import_accept>
                             "${CMAKE_CURRENT_SOURCE_DIR}/tests/engine_import_accept.py" $<TARGET_FILE:app_engine_look_fault>
                             "${CMAKE_CURRENT_BINARY_DIR}")
            set_tests_properties(app_engine_import_looks_test PROPERTIES LABELS "functional;switch;nightly" TIMEOUT 1800)
        endif()
        # The switch from v1 and the way back, tools/nexus-switch, over a made-up v1 with this build's import and server: with a
        # process left over, a v2 that hangs or comes late, and a full disk.
        if(NOT WIN32)
            find_program(NEXUS_DESKTOP_FIXTURE_PYTHON NAMES python3 REQUIRED)
            foreach(case there_and_back left_over hangs lingers no_app lifted late full opened one_at_a_time old_copy again known broken stuck
                    drive_away stop_fails rehearsal updated restore_cut rename_refused log_damaged memories restore_homes secret_names two_readers)
                add_test(NAME app_engine_nexus_switch_${case}_test
                         COMMAND "${NEXUS_DESKTOP_FIXTURE_PYTHON}" -I "${CMAKE_CURRENT_SOURCE_DIR}/../tests/build/nexus_switch_test.py"
                                 $<TARGET_FILE:nexus-engine> $<TARGET_FILE:app_engine_import_accept> "${CMAKE_CURRENT_SOURCE_DIR}/.."
                                 /tmp ${case})
                # The label switch is the whole set, for the day before: ctest -L '^switch$'. The slowest of it are the nightly's.
                set(switch_labels functional switch)
                if(case MATCHES "^(late|full|stuck|restore_cut)$")
                    list(APPEND switch_labels nightly)
                endif()
                set_tests_properties(app_engine_nexus_switch_${case}_test PROPERTIES LABELS "${switch_labels}" TIMEOUT 300)
            endforeach()
            # v1's deploy does nothing in v2's tree. Were it to go on, it would end at a checkout that is not there.
            add_test(NAME app_v1_deploy_refused
                     COMMAND ${CMAKE_COMMAND} -E env HOME=/nonexistent NEXUS_DEPLOY_WORK=/nonexistent NEXUS_DEPLOY_SRC=/nonexistent
                             bash "${CMAKE_CURRENT_SOURCE_DIR}/../tools/nexus-deploy-main")
            set_tests_properties(app_v1_deploy_refused PROPERTIES LABELS "unit;switch" TIMEOUT 30
                                 PASS_REGULAR_EXPRESSION "nothing was done: this is v2's tree" FAIL_REGULAR_EXPRESSION "deploy: ")
            # What these tests and the app's own start ends with them, however they end.
            add_test(NAME app_test_programs_end_test
                     COMMAND "${NEXUS_DESKTOP_FIXTURE_PYTHON}" -I "${CMAKE_CURRENT_SOURCE_DIR}/../tests/build/ends_with_test.py" --check /tmp)
            set_tests_properties(app_test_programs_end_test PROPERTIES LABELS "functional" TIMEOUT 120)
            # The order of tools/nexus-update once nexus has ended, with stand-ins for all it calls. The real app: macos_nexus_update.
            add_test(NAME app_nexus_update_faults_test
                     COMMAND "${NEXUS_DESKTOP_FIXTURE_PYTHON}" -I "${CMAKE_CURRENT_SOURCE_DIR}/../tests/build/nexus_update_faults_test.py"
                             "${CMAKE_CURRENT_SOURCE_DIR}/..")
            set_tests_properties(app_nexus_update_faults_test PROPERTIES LABELS "unit;switch" TIMEOUT 60)
            # The login item by which launchd opens v2's app again after a crash, over a made-up launchd.
            add_test(NAME app_nexus_login_item_test
                     COMMAND "${NEXUS_DESKTOP_FIXTURE_PYTHON}" -I "${CMAKE_CURRENT_SOURCE_DIR}/../tests/build/nexus_login_item_test.py"
                             "${CMAKE_CURRENT_SOURCE_DIR}/.." /tmp)
            set_tests_properties(app_nexus_login_item_test PROPERTIES LABELS "unit;switch" TIMEOUT 60)
            # Each look of what the switch keeps and puts back fails once.
            add_test(NAME app_nexus_switch_looks_test
                     COMMAND "${NEXUS_DESKTOP_FIXTURE_PYTHON}" -I "${CMAKE_CURRENT_SOURCE_DIR}/../tests/build/nexus_switch_looks_test.py"
                             "${CMAKE_CURRENT_SOURCE_DIR}/.." /tmp)
            set_tests_properties(app_nexus_switch_looks_test PROPERTIES LABELS "unit;switch" TIMEOUT 300)
            add_test(NAME app_nexus_login_item_by_others_test
                     COMMAND "${NEXUS_DESKTOP_FIXTURE_PYTHON}" -I "${CMAKE_CURRENT_SOURCE_DIR}/../tests/build/nexus_login_item_test.py"
                             "${CMAKE_CURRENT_SOURCE_DIR}/.." /tmp by_others)
            set_tests_properties(app_nexus_login_item_by_others_test PROPERTIES LABELS "functional;switch;nightly" TIMEOUT 600)
            # The app's part of it: opened by hand beside a launchctl of the test's, and behind another nexus's lock.
            add_executable(app_engine_login_item_test engine/login_item_test.cpp)
            target_link_libraries(app_engine_login_item_test PRIVATE nexus_app_engine)
            target_compile_options(app_engine_login_item_test PRIVATE ${app_warnings})
            add_test(NAME app_engine_login_item_test COMMAND app_engine_login_item_test /tmp)
            set_tests_properties(app_engine_login_item_test PROPERTIES LABELS "functional;switch" TIMEOUT 60)
        endif()
        # A window may lose its own link and nothing else: hostile and broken windows, through the children's real loops.
        add_executable(app_engine_own_link_test tests/engine_own_link_test.cpp)
        target_link_libraries(app_engine_own_link_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_own_link_test PRIVATE ${app_warnings})
        # Three tests, for together they took 43 to 60 s of the 60: broken windows, much work, and how links end.
        foreach(part "test:hostile" "work_test:work" "ends_test:ends")
            string(REPLACE ":" ";" part "${part}")
            list(GET part 0 name)
            list(GET part 1 which)
            add_test(NAME app_engine_own_link_${name} COMMAND app_engine_own_link_test "${CMAKE_CURRENT_SOURCE_DIR}/.." ${which})
            set_tests_properties(app_engine_own_link_${name} PROPERTIES LABELS "e2e;functional" TIMEOUT 150)
        endforeach()
        # 3000 commands, each written down: 8 s, and as many times longer as others share the machine (56 s were seen).
        set_tests_properties(app_engine_own_link_work_test PROPERTIES TIMEOUT 300)
        # The same rule over a link of the network's: the server lets go of the window's sync, and is linked to again.
        add_executable(app_engine_ssp_link_test tests/engine_ssp_link_test.cpp)
        target_link_libraries(app_engine_ssp_link_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_ssp_link_test PRIVATE ${app_warnings})
        add_test(NAME app_engine_ssp_link_test COMMAND app_engine_ssp_link_test "${CMAKE_CURRENT_SOURCE_DIR}/..")
        set_tests_properties(app_engine_ssp_link_test PROPERTIES LABELS "e2e;functional" TIMEOUT 60)
        add_executable(app_engine_surface_test engine/engine_surface_test.cpp)
        target_link_libraries(app_engine_surface_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_surface_test PRIVATE ${app_warnings})
        add_test(NAME app_engine_surface_test COMMAND app_engine_surface_test "${CMAKE_CURRENT_SOURCE_DIR}/..")
        set_tests_properties(app_engine_surface_test PROPERTIES LABELS "functional" TIMEOUT 30)

        if(UNIX)
            # Reply images read on real files, symlinks, a FIFO and a device, in the test's own directory.
            add_executable(app_engine_reply_image_test tests/engine_reply_image_test.cpp)
            target_link_libraries(app_engine_reply_image_test PRIVATE nexus_app_engine)
            target_compile_options(app_engine_reply_image_test PRIVATE ${app_warnings})
            file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_reply_image_test)
            add_test(NAME app_engine_reply_image_test COMMAND app_engine_reply_image_test
                     WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_reply_image_test)
            set_tests_properties(app_engine_reply_image_test PROPERTIES LABELS "unit;functional" TIMEOUT 60)
            # Attachments placed in a working directory of the test's own: names, sizes, symlinks on the way,
            # what is synced, and what is cleaned up after a failure.
            add_executable(app_engine_attachment_test tests/engine_attachment_test.cpp)
            target_link_libraries(app_engine_attachment_test PRIVATE nexus_app_engine)
            target_compile_options(app_engine_attachment_test PRIVATE ${app_warnings})
            file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_attachment_test)
            add_test(NAME app_engine_attachment_test COMMAND app_engine_attachment_test
                     WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_attachment_test)
            set_tests_properties(app_engine_attachment_test PROPERTIES LABELS "unit;functional" TIMEOUT 60)
        endif()
        add_executable(app_engine_bridge_test engine/engine_bridge_test.cpp)
        target_link_libraries(app_engine_bridge_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_bridge_test PRIVATE ${app_warnings})
        add_test(NAME app_engine_bridge_test COMMAND app_engine_bridge_test)
        # Functional: it forks real tools and drivers and reads the real clock.
        set_tests_properties(app_engine_bridge_test PROPERTIES LABELS "functional" TIMEOUT 30)

        # A bad roster entry is set aside; the other accounts and AIs still load.
        add_executable(app_engine_roster_aside_test engine/roster_aside_test.cpp)
        target_link_libraries(app_engine_roster_aside_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_roster_aside_test PRIVATE ${app_warnings})
        add_test(NAME app_engine_roster_aside_test COMMAND app_engine_roster_aside_test)
        set_tests_properties(app_engine_roster_aside_test PROPERTIES LABELS "unit;functional" TIMEOUT 60)
        # The window's host: when the game is called, and what comes of its answer (app/engine/window_host.h).
        add_executable(app_engine_url_opener_test engine/url_opener_test.cpp)
        target_link_libraries(app_engine_url_opener_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_url_opener_test PRIVATE ${app_warnings})
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_url_opener_test)
        add_test(NAME app_engine_url_opener_test COMMAND app_engine_url_opener_test rules
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_url_opener_test)
        set_tests_properties(app_engine_url_opener_test PROPERTIES LABELS "unit" TIMEOUT 60)
        # Its thread is a real one, and so are its waits.
        add_test(NAME app_engine_url_opener_functional_test COMMAND app_engine_url_opener_test thread
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_url_opener_test)
        set_tests_properties(app_engine_url_opener_functional_test PROPERTIES LABELS "functional" TIMEOUT 60)

        add_executable(app_engine_window_host_test engine/window_host_test.cpp)
        target_link_libraries(app_engine_window_host_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_window_host_test PRIVATE ${app_warnings})
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_window_host_test)
        add_test(NAME app_engine_window_host_test COMMAND app_engine_window_host_test
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_window_host_test)
        set_tests_properties(app_engine_window_host_test PROPERTIES LABELS "unit" TIMEOUT 60)
        add_executable(app_engine_window_terminals_test engine/window_terminals_test.cpp)
        target_link_libraries(app_engine_window_terminals_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_window_terminals_test PRIVATE ${app_warnings})
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_window_terminals_test)
        add_test(NAME app_engine_window_terminals_test COMMAND app_engine_window_terminals_test
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_window_terminals_test)
        set_tests_properties(app_engine_window_terminals_test PROPERTIES LABELS "unit" TIMEOUT 30)

        # The actions of the transcript's moving part: its requests, the find bar, a copy, a quote into the draft.
        add_executable(app_engine_window_transcript_actions_test engine/window_transcript_actions_test.cpp)
        target_link_libraries(app_engine_window_transcript_actions_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_window_transcript_actions_test PRIVATE ${app_warnings})
        add_test(NAME app_engine_window_transcript_actions_test COMMAND app_engine_window_transcript_actions_test)
        set_tests_properties(app_engine_window_transcript_actions_test PROPERTIES LABELS "unit" TIMEOUT 30)

        # A paste or a drop, in v1's order: files, then an image, then text (prompt_file.h).
        add_executable(app_engine_prompt_file_test engine/prompt_file_test.cpp)
        target_link_libraries(app_engine_prompt_file_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_prompt_file_test PRIVATE ${app_warnings})
        add_test(NAME app_engine_prompt_file_test COMMAND app_engine_prompt_file_test "${CMAKE_CURRENT_SOURCE_DIR}/..")
        set_tests_properties(app_engine_prompt_file_test PROPERTIES LABELS "unit" TIMEOUT 60)

        add_executable(app_engine_window_kept_key_walk engine/window_kept_key_walk.cpp)
        target_include_directories(app_engine_window_kept_key_walk PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..)
        target_compile_options(app_engine_window_kept_key_walk PRIVATE ${app_warnings})
        add_executable(app_engine_window_layout_parity_test engine/window_layout_parity_test.cpp)
        target_link_libraries(app_engine_window_layout_parity_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_window_layout_parity_test PRIVATE ${app_warnings})
        add_test(NAME app_engine_window_layout_drop COMMAND app_engine_window_layout_parity_test drop
                 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/..")   # the scripts are read there, as they are now
        add_test(NAME app_engine_window_layout_close COMMAND app_engine_window_layout_parity_test close)
        set_tests_properties(app_engine_window_layout_drop app_engine_window_layout_close PROPERTIES LABELS "unit" TIMEOUT 30)


        add_executable(app_engine_app_keeper_walk engine/app_keeper_walk.cpp)
        target_include_directories(app_engine_app_keeper_walk PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..)
        target_compile_options(app_engine_app_keeper_walk PRIVATE ${app_warnings})
        add_executable(app_engine_window_link_walk engine/window_link_walk.cpp)
        target_include_directories(app_engine_window_link_walk PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..)
        target_compile_options(app_engine_window_link_walk PRIVATE ${app_warnings})
        add_executable(app_engine_app_keeper_test engine/app_keeper_test.cpp)
        target_include_directories(app_engine_app_keeper_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..)
        target_compile_options(app_engine_app_keeper_test PRIVATE ${app_warnings})
        add_test(NAME app_engine_app_keeper_test COMMAND app_engine_app_keeper_test)
        set_tests_properties(app_engine_app_keeper_test PROPERTIES LABELS "unit" TIMEOUT 30)
        if(UNIX)
            # The server and the window as real processes, this test's own program again: restarted, killed, quit.
            add_executable(app_engine_application_pair_test engine/application_pair_test.cpp)
            target_link_libraries(app_engine_application_pair_test PRIVATE nexus_app_engine)
            target_compile_options(app_engine_application_pair_test PRIVATE ${app_warnings})
            file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_application_pair_test)
            add_test(NAME app_engine_application_pair_test
                     COMMAND app_engine_application_pair_test "${CMAKE_CURRENT_SOURCE_DIR}/.."
                     WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_application_pair_test)
            set_tests_properties(app_engine_application_pair_test PROPERTIES LABELS "functional" TIMEOUT 120)
        endif()

        add_executable(app_engine_window_press_walk engine/window_press_walk.cpp)
        target_include_directories(app_engine_window_press_walk PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..)
        target_compile_options(app_engine_window_press_walk PRIVATE ${app_warnings})
        # The kept order of the AI tabs, walked (app/engine/models/EngineTabOrderTrace.tla).
        add_executable(app_engine_tab_order_walk engine/tab_order_walk.cpp)
        target_link_libraries(app_engine_tab_order_walk PRIVATE nexus_app_engine)
        target_compile_options(app_engine_tab_order_walk PRIVATE ${app_warnings})
        # And the places of all of them (app/engine/models/EngineTabLayoutTrace.tla).
        add_executable(app_engine_tab_layout_walk engine/tab_layout_walk.cpp)
        target_link_libraries(app_engine_tab_layout_walk PRIVATE nexus_app_engine)
        target_compile_options(app_engine_tab_layout_walk PRIVATE ${app_warnings})
        add_executable(app_engine_kept_dashboard_walk engine/kept_dashboard_walk.cpp)
        target_link_libraries(app_engine_kept_dashboard_walk PRIVATE nexus_app_engine)
        target_compile_options(app_engine_kept_dashboard_walk PRIVATE ${app_warnings})
        # nexus_ask_secret's walk (app/engine/models/ToolAskTrace.tla).
        add_executable(app_engine_tool_asks_walk engine/tool_asks_walk.cpp)
        target_link_libraries(app_engine_tool_asks_walk PRIVATE nexus_app_engine)
        target_compile_options(app_engine_tool_asks_walk PRIVATE ${app_warnings})
        # Its walk (app/engine/models/EngineWindowHostTrace.tla).
        # Who gets a key (app/engine/models/EngineWindowKeysTrace.tla).
        add_executable(app_engine_window_keys_walk engine/window_keys_walk.cpp)
        target_link_libraries(app_engine_window_keys_walk PRIVATE nexus_app_engine)
        target_compile_options(app_engine_window_keys_walk PRIVATE ${app_warnings})
        # The vault's pages' walk (app/engine/models/VaultCardTrace.tla).
        add_executable(app_engine_vault_card_walk tests/engine_vault_card_walk.cpp)
        target_link_libraries(app_engine_vault_card_walk PRIVATE nexus_app_engine)
        target_compile_options(app_engine_vault_card_walk PRIVATE ${app_warnings})
        target_compile_definitions(app_engine_vault_card_walk PRIVATE NEXUS_TEST_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
        add_executable(app_engine_window_host_walk engine/window_host_walk.cpp)
        target_link_libraries(app_engine_window_host_walk PRIVATE nexus_app_engine)
        target_compile_options(app_engine_window_host_walk PRIVATE ${app_warnings})
        # A still window's frames (app/engine/models/EngineWindowStillTrace.tla).
        add_executable(app_engine_window_still_walk engine/window_still_walk.cpp)
        target_link_libraries(app_engine_window_still_walk PRIVATE nexus_app_engine)
        target_compile_options(app_engine_window_still_walk PRIVATE ${app_warnings})

        if(NOT WIN32)
            # Functional: the server child's loop pushes a driver's words with no message from its parent (piece D1).
            add_executable(app_engine_server_pace_test tests/engine_server_pace_test.cpp)
            target_link_libraries(app_engine_server_pace_test PRIVATE nexus_app_engine)
            target_compile_options(app_engine_server_pace_test PRIVATE ${app_warnings})
            add_test(NAME app_engine_server_pace_test COMMAND app_engine_server_pace_test "${CMAKE_CURRENT_SOURCE_DIR}/..")
            set_tests_properties(app_engine_server_pace_test PROPERTIES LABELS functional TIMEOUT 60)
        endif()
        add_executable(app_engine_starlark_reload_test engine/engine_starlark_reload_test.cpp)
        target_link_libraries(app_engine_starlark_reload_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_starlark_reload_test PRIVATE ${app_warnings})
        add_test(NAME app_engine_starlark_reload_test COMMAND app_engine_starlark_reload_test)
        set_tests_properties(app_engine_starlark_reload_test PROPERTIES LABELS "unit;functional" TIMEOUT 60)

        # Muse's stuck line said into the open turn, its words from scripts/tools/driver_lines.star (row 2.13, part 2).
        add_executable(app_engine_muse_stuck_line_test engine/muse_stuck_line_test.cpp)
        target_link_libraries(app_engine_muse_stuck_line_test PRIVATE nexus_app_engine)
        target_compile_definitions(app_engine_muse_stuck_line_test PRIVATE
                                   NEXUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
        target_compile_options(app_engine_muse_stuck_line_test PRIVATE ${app_warnings})
        add_test(NAME app_engine_muse_stuck_line COMMAND app_engine_muse_stuck_line_test)
        set_tests_properties(app_engine_muse_stuck_line PROPERTIES LABELS unit TIMEOUT 60)
        add_executable(app_engine_slash_scope_test tests/engine_slash_scope_test.cpp)
        target_link_libraries(app_engine_slash_scope_test PRIVATE nexus_app_engine)
        target_compile_definitions(app_engine_slash_scope_test PRIVATE
            NEXUS_TEST_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
        foreach(scenario stop stop-all clear-peer clear-steer)
            set(case_name app_engine_slash_scope_${scenario})
            file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/${case_name})
            add_test(NAME ${case_name} COMMAND app_engine_slash_scope_test ${scenario}
                     WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/${case_name})
            set_tests_properties(${case_name} PROPERTIES LABELS unit TIMEOUT 60)
        endforeach()
        add_executable(app_engine_bus_delivery_test tests/engine_bus_delivery_test.cpp)
        target_link_libraries(app_engine_bus_delivery_test PRIVATE nexus_app_engine)
        target_compile_definitions(app_engine_bus_delivery_test PRIVATE
            NEXUS_TEST_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
        add_test(NAME app_engine_bus_delivery_test COMMAND app_engine_bus_delivery_test)
        set_tests_properties(app_engine_bus_delivery_test PROPERTIES LABELS unit TIMEOUT 60)
        # The AIs of a running server hear of each other (engine/engine_friends.cpp).
        add_executable(app_engine_friends_test tests/engine_friends_test.cpp)
        target_link_libraries(app_engine_friends_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_friends_test PRIVATE ${app_warnings})
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_friends_test)
        add_test(NAME app_engine_friends_test COMMAND app_engine_friends_test
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_friends_test)
        set_tests_properties(app_engine_friends_test PROPERTIES LABELS unit TIMEOUT 60)
        # The same parts walked for v1's model of the notes, models/FriendPush.tla.
        add_executable(app_friend_push_walk tests/friend_push_walk.cpp)
        target_link_libraries(app_friend_push_walk PRIVATE nexus_app_engine)
        target_include_directories(app_friend_push_walk PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/bus/tests)
        target_compile_options(app_friend_push_walk PRIVATE ${app_warnings})
        if(MSVC)
            target_compile_definitions(app_friend_push_walk PRIVATE _CRT_SECURE_NO_WARNINGS)
        endif()
        if(NEXUS_ENGINE_MODELS)
            function(friend_push_tlc name expect seed)
                set(defs -DWORK=${CMAKE_CURRENT_BINARY_DIR}/models/work/${name}
                         -DMODELS=${CMAKE_CURRENT_SOURCE_DIR}/../models
                         -DMODULE=FriendPushTrace -DCFG=FriendPushTrace.cfg -DEXPECT=${expect}
                         -DWALK=$<TARGET_FILE:app_friend_push_walk> -DDATA=FriendPushTraceData
                         -DSEED=${seed} -DSTEPS=300)
                if(ARGC GREATER 3)
                    list(APPEND defs -DFAULTY=${ARGV3})
                endif()
                add_test(NAME ${name} COMMAND ${CMAKE_COMMAND} ${defs} -P ${CMAKE_CURRENT_SOURCE_DIR}/bus/cmake/tlc.cmake)
                set_tests_properties(${name} PROPERTIES LABELS model TIMEOUT 120)
            endfunction()
            foreach(seed 1 2 3 4)
                friend_push_tlc(app_engine_tlc_friend_push_trace_${seed} pass ${seed})
            endforeach()
            foreach(fault midturn pips early unfiltered stopunheld)
                friend_push_tlc(app_engine_tlc_friend_push_trace_faulty_${fault} deadlock 1 ${fault})
            endforeach()
        endif()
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
                cursor_meter waiting_cursor bus_peer_notice secret_redaction
                model_effort_switch scheduled_wake slash_commands board_roundtrip
                repeating_wake_cancel turn_interrupt
                child_agents tool_call_lifecycle starlark_reload image_sync usage_meter session_facts sync_facts ai_facts attention picker_facts dashboards window_keys window_kept terminals
                session_name reply_image attachment transcript unsent_file
                three_ai_concurrent window_handover resize_keyboard session_waits
                secret_dialog secrets multiline_composer transcript_scroll client_lock
                prompt_validation reconnect_churn outbox_crash_recovery tab_focus_return
                crash_loop_recovery fault_isolation error_codes bus_fanout
                midturn_stop session_actions session_life composer server_commands bus_reply_thread queued_stop_clear session_clear headless_attach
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
                two_windows_tool_call_redaction two_windows_peer_during_tool_call two_windows_wake_during_open_turn two_windows_mid_tool_reconnect
                pressed_look sounds overlay import_held_prompt script_author)
            set(target app_engine_desktop_${scenario}_test)
            add_executable(${target} tests/engine_desktop_${scenario}_test.cpp)
            target_link_libraries(${target} PRIVATE nexus_app_engine)
            target_compile_options(${target} PRIVATE ${app_warnings})
            add_test(NAME ${target} COMMAND ${target} "${CMAKE_CURRENT_SOURCE_DIR}/..")
            set_tests_properties(${target} PROPERTIES LABELS "e2e;functional" TIMEOUT 60)
        endforeach()
        unset(target)
        # Its other half: what is entered on the page of a session on its way.
        add_test(NAME app_engine_desktop_session_life_page_test
            COMMAND app_engine_desktop_session_life_test "${CMAKE_CURRENT_SOURCE_DIR}/.." page)
        set_tests_properties(app_engine_desktop_session_life_page_test PROPERTIES LABELS "e2e;functional" TIMEOUT 60)
        if(NOT WIN32)
            # The window's link comes back after its server restarted, with answers lost: real link sessions in memory.
            # Not on Windows, whose server reads no reply image from its disk yet.
            # A window on another machine: the real `core link` run by a stand-in ssh, the door, the link's thread and UDP
            # on loopback. Real time: the link's own thread keeps it.
            add_executable(app_engine_desktop_remote_window_test tests/engine_desktop_remote_window_test.cpp)
            target_link_libraries(app_engine_desktop_remote_window_test PRIVATE nexus_app_engine)
            target_compile_options(app_engine_desktop_remote_window_test PRIVATE ${app_warnings})
            target_compile_definitions(app_engine_desktop_remote_window_test PRIVATE NEXUS_CORE_BIN="$<TARGET_FILE:nexus_core>")
            add_dependencies(app_engine_desktop_remote_window_test nexus_core)
            add_test(NAME app_engine_desktop_remote_window_test COMMAND app_engine_desktop_remote_window_test
                "${CMAKE_CURRENT_SOURCE_DIR}/..")
            set_tests_properties(app_engine_desktop_remote_window_test PROPERTIES LABELS "e2e;functional" TIMEOUT 60)
            add_executable(app_engine_desktop_link_reconnect_test tests/engine_desktop_link_reconnect_test.cpp)
            target_link_libraries(app_engine_desktop_link_reconnect_test PRIVATE nexus_app_engine)
            target_compile_options(app_engine_desktop_link_reconnect_test PRIVATE ${app_warnings})
            add_test(NAME app_engine_desktop_link_reconnect_test COMMAND app_engine_desktop_link_reconnect_test
                     "${CMAKE_CURRENT_SOURCE_DIR}/..")
            set_tests_properties(app_engine_desktop_link_reconnect_test PROPERTIES LABELS "e2e;functional" TIMEOUT 60)
        endif()
        # The window child's header drawn by the Prax window, and a click on it (row 4.3, part 2).
        if(TARGET nexus_app_window_prax)
            # The prompt's test again, every key through the drawn prompt.
            add_executable(app_engine_desktop_composer_prax_test tests/engine_desktop_composer_test.cpp)
            target_link_libraries(app_engine_desktop_composer_prax_test PRIVATE nexus_app_engine nexus_app_window_prax)
            target_compile_options(app_engine_desktop_composer_prax_test PRIVATE ${app_warnings})
            target_compile_definitions(app_engine_desktop_composer_prax_test PRIVATE NEXUS_TEST_PRAX_WINDOW=1)
            add_test(NAME app_engine_desktop_composer_prax_test COMMAND app_engine_desktop_composer_prax_test
                     "${CMAKE_CURRENT_SOURCE_DIR}/..")
            set_tests_properties(app_engine_desktop_composer_prax_test PROPERTIES LABELS "e2e;functional" TIMEOUT 60)
            foreach(scenario prax_window prax_transcript prax_find usage_card session_menu cards page_card pickers key_order prompt_files)
                set(target app_engine_desktop_${scenario}_test)
                add_executable(${target} tests/engine_desktop_${scenario}_test.cpp)
                target_link_libraries(${target} PRIVATE nexus_app_engine nexus_app_window_prax)
                target_compile_options(${target} PRIVATE ${app_warnings})
                if(scenario STREQUAL "key_order")
                    foreach(share page prompt find two)
                        add_test(NAME ${target}_${share} COMMAND ${target} "${CMAKE_CURRENT_SOURCE_DIR}/.." ${share})
                        set_tests_properties(${target}_${share} PROPERTIES LABELS "e2e;functional" TIMEOUT 60)
                    endforeach()
                    continue()
                endif()
                add_test(NAME ${target} COMMAND ${target} "${CMAKE_CURRENT_SOURCE_DIR}/..")
                set_tests_properties(${target} PROPERTIES LABELS "e2e;functional" TIMEOUT 60)
            endforeach()
            unset(target)
            target_link_libraries(app_engine_desktop_page_card_test PRIVATE nexus_app_window_prax_page_fixture)
            target_link_libraries(app_engine_desktop_key_order_test PRIVATE nexus_app_window_prax_page_fixture)
            # The referee: every driven scene against v1.0.80's own picture of it (tools/window-reference/README.md).
            if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
                add_executable(app_window_referee tests/window_referee.cpp)
                add_library(app_window_referee_png STATIC tests/window_referee_png.cpp)
                set_target_properties(app_window_referee_png PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
                target_compile_options(app_window_referee_png PRIVATE ${app_warnings})
                target_link_libraries(app_window_referee_png PRIVATE prax::image prax::image_select prax::compress
                    prax::compress_select)
                target_link_libraries(app_window_referee PRIVATE nexus_app_engine nexus_app_window_prax app_window_referee_png)
                target_compile_options(app_window_referee PRIVATE ${app_warnings})
                # The window that ships is drawn with the fork's pin of Prax: that one is judged.
                if(NEXUS_PRAX_PIN STREQUAL "fork")
                    set(window_reference "${CMAKE_CURRENT_SOURCE_DIR}/../tools/window-reference")
                    set(window_scenes "${CMAKE_CURRENT_SOURCE_DIR}/../tests/fixtures/window-scenes")
                    set(window_runs "${CMAKE_CURRENT_BINARY_DIR}/run/window_referee")
                    add_test(NAME app_window_referee_record
                        COMMAND ${CMAKE_COMMAND} -DSCENES=${window_scenes}
                                -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/window_scenes_record_check.cmake)
                    set_tests_properties(app_window_referee_record PROPERTIES LABELS "unit;check" TIMEOUT 30
                        FIXTURES_SETUP window_scenes_record)
                    # Each test in a directory of its own; its arguments after the name.
                    function(window_referee_test name)
                        file(MAKE_DIRECTORY "${window_runs}/${name}/cache")
                        add_test(NAME app_window_referee_${name}
                            COMMAND app_window_referee "${CMAKE_CURRENT_SOURCE_DIR}/.." "${window_scenes}/states"
                                    "${window_scenes}" "${window_runs}/${name}" ${ARGN}
                            WORKING_DIRECTORY "${window_runs}/${name}")
                        set_tests_properties(app_window_referee_${name} PROPERTIES LABELS "unit;functional" TIMEOUT 60
                            FIXTURES_REQUIRED "window_reference_fonts;window_scenes_record" ENVIRONMENT
                            "FONTCONFIG_FILE=${CMAKE_CURRENT_SOURCE_DIR}/../tests/fixtures/window-reference/fonts.conf;XDG_CACHE_HOME=${window_runs}/${name}/cache;TZ=UTC")
                    endfunction()
                    # One test a scene, at 1x; every scene at 2x, where nearly all the time goes, each night.
                    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${window_reference}/scenes.txt")
                    file(STRINGS "${window_reference}/scenes.txt" window_scene_lines REGEX "^[a-z0-9-]+ *\\|")
                    foreach(window_scene IN LISTS window_scene_lines)
                        string(REGEX REPLACE " .*" "" window_scene "${window_scene}")
                        window_referee_test(${window_scene} ${window_scene} --1x)
                    endforeach()
                    unset(window_scene)
                    unset(window_scene_lines)
                    window_referee_test(at_2x --2x)
                    set_tests_properties(app_window_referee_at_2x PROPERTIES LABELS "functional;nightly" TIMEOUT 1200)
                    # The reversed runs: a header with another tab selected, and a place named that is v1.0.80's.
                    # The first names the places of the two tabs in v1.0.80's header: they change with the scene alone.
                    window_referee_test(refuses bar-idle --1x --witness)
                    window_referee_test(refuses_stale bar-idle --1x --witness-stale)
                    set_tests_properties(app_window_referee_refuses PROPERTIES
                        PASS_REGULAR_EXPRESSION "FAIL: bar-idle at 1x is not v1.0.80's: [0-9]+ pixels .* 244,6,339,48\\([0-9]+\\) 22,6,109,48\\("
                        FAIL_REGULAR_EXPRESSION "Sanitizer|runtime error:|not drawn by Prax")
                    set_tests_properties(app_window_referee_refuses_stale PROPERTIES
                        PASS_REGULAR_EXPRESSION "FAIL: bar-idle: 0,0,1000,55 is v1.0.80's by now"
                        FAIL_REGULAR_EXPRESSION "Sanitizer|runtime error:|not drawn by Prax|is not v1.0.80's")
                else()
                    message(STATUS "window referee: its tests are left out, as Prax's pin is ${NEXUS_PRAX_PIN} and not fork")
                endif()
            endif()
            # The window role's own loop with the Prax window in it: a server of another wire leaves it running, its card up.
            add_executable(app_engine_surface_prax_test engine/engine_surface_test.cpp)
            target_link_libraries(app_engine_surface_prax_test PRIVATE nexus_app_engine nexus_app_window_prax)
            target_compile_options(app_engine_surface_prax_test PRIVATE ${app_warnings})
            target_compile_definitions(app_engine_surface_prax_test PRIVATE NEXUS_TEST_PRAX_WINDOW=1)
            add_test(NAME app_engine_surface_prax_test COMMAND app_engine_surface_prax_test "${CMAKE_CURRENT_SOURCE_DIR}/..")
            set_tests_properties(app_engine_surface_prax_test PROPERTIES LABELS "functional" TIMEOUT 60)
            add_executable(app_engine_desktop_prax_terminal_test tests/engine_desktop_prax_terminal_test.cpp)
            target_link_libraries(app_engine_desktop_prax_terminal_test PRIVATE nexus_app_engine nexus_app_window_prax
                                  nexus_app_terminal_screens)
            target_compile_options(app_engine_desktop_prax_terminal_test PRIVATE ${app_warnings})
            add_test(NAME app_engine_desktop_prax_terminal_test COMMAND app_engine_desktop_prax_terminal_test
                     "${CMAKE_CURRENT_SOURCE_DIR}/..")
            set_tests_properties(app_engine_desktop_prax_terminal_test PROPERTIES LABELS "e2e;functional" TIMEOUT 90)
            # 30 MB of one conversation in the real window: its figures, by night or by hand (they are worth nothing on a busy machine).
            add_executable(app_engine_desktop_long_session_bench tests/engine_desktop_long_session_bench.cpp)
            target_link_libraries(app_engine_desktop_long_session_bench PRIVATE nexus_app_engine nexus_app_window_prax)
            target_compile_options(app_engine_desktop_long_session_bench PRIVATE ${app_warnings})
            add_test(NAME app_engine_desktop_long_session_bench COMMAND app_engine_desktop_long_session_bench
                     "${CMAKE_CURRENT_SOURCE_DIR}/..")
            set_tests_properties(app_engine_desktop_long_session_bench PROPERTIES LABELS "bench;nightly" TIMEOUT 600)
        endif()
        # Swap row 3.10 (t-sp-upgrade-keeps): an upgrade waits only for work, then stops every idle driver, which starts
        # again on its next prompt, as v1.0.80's drain (src/server/drain.h). One test a case, each in its own state
        # directory under one working directory. rig proves the harness. Every case fails on a sanitizer report.
        add_executable(app_engine_upgrade_keeps_test tests/engine_upgrade_keeps_test.cpp)
        target_link_libraries(app_engine_upgrade_keeps_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_upgrade_keeps_test PRIVATE ${app_warnings})
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_upgrade_keeps_test)
        foreach(upgrade_case IN ITEMS rig idle open-turn endless queued-mail background title)
            add_test(NAME app_engine_upgrade_keeps_${upgrade_case}
                     COMMAND app_engine_upgrade_keeps_test "${CMAKE_CURRENT_SOURCE_DIR}/.." ${upgrade_case}
                     WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_upgrade_keeps_test)
            set_tests_properties(app_engine_upgrade_keeps_${upgrade_case} PROPERTIES LABELS unit TIMEOUT 60
                                 FAIL_REGULAR_EXPRESSION "Sanitizer|runtime error:")
        endforeach()
        unset(upgrade_case)
        add_executable(app_engine_picker_session_name_test tests/picker_session_name_test.cpp)
        target_link_libraries(app_engine_picker_session_name_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_picker_session_name_test PRIVATE ${app_warnings})
        add_test(NAME app_engine_picker_session_name_test COMMAND app_engine_picker_session_name_test)
        set_tests_properties(app_engine_picker_session_name_test PROPERTIES LABELS unit TIMEOUT 30
                             FAIL_REGULAR_EXPRESSION "Sanitizer|runtime error:")
        # Mail for an AI with no running driver starts it; mail for one that is down waits (EngineBusWakeSink).
        add_executable(app_engine_bus_mail_starts_driver_test tests/engine_bus_mail_starts_driver_test.cpp)
        target_link_libraries(app_engine_bus_mail_starts_driver_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_bus_mail_starts_driver_test PRIVATE ${app_warnings})
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_bus_mail_starts_driver_test)
        add_test(NAME app_engine_bus_mail_starts_driver_test
                 COMMAND app_engine_bus_mail_starts_driver_test "${CMAKE_CURRENT_SOURCE_DIR}/.."
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_bus_mail_starts_driver_test)
        set_tests_properties(app_engine_bus_mail_starts_driver_test PROPERTIES LABELS unit TIMEOUT 60
                             FAIL_REGULAR_EXPRESSION "Sanitizer|runtime error:")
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

        add_executable(app_engine_child_transport_test tests/engine_child_transport_test.cpp)
        target_link_libraries(app_engine_child_transport_test PRIVATE nexus_app_engine)
        target_include_directories(app_engine_child_transport_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../core)
        target_compile_definitions(app_engine_child_transport_test PRIVATE NEXUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
        target_compile_options(app_engine_child_transport_test PRIVATE ${app_warnings})
        if(MSVC)
            target_compile_definitions(app_engine_child_transport_test PRIVATE _CRT_SECURE_NO_WARNINGS)
        endif()
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_child_transport_test)
        add_test(NAME app_engine_child_transport_test COMMAND app_engine_child_transport_test
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_child_transport_test)
        set_tests_properties(app_engine_child_transport_test PROPERTIES LABELS unit TIMEOUT 60)

        add_executable(app_engine_store_damage_notice_test tests/engine_store_damage_notice_test.cpp)
        target_link_libraries(app_engine_store_damage_notice_test PRIVATE nexus_app_engine)
        target_include_directories(app_engine_store_damage_notice_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../core)
        target_compile_definitions(app_engine_store_damage_notice_test PRIVATE NEXUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
        target_compile_options(app_engine_store_damage_notice_test PRIVATE ${app_warnings})
        if(MSVC)
            target_compile_definitions(app_engine_store_damage_notice_test PRIVATE _CRT_SECURE_NO_WARNINGS)
        endif()
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_store_damage_notice_test)
        add_test(NAME app_engine_store_damage_notice_test COMMAND app_engine_store_damage_notice_test
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_store_damage_notice_test)
        set_tests_properties(app_engine_store_damage_notice_test PROPERTIES LABELS unit TIMEOUT 60)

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

        # A script call stopped at every point it can be, and its messages stopped at every step (script_commit.h).
        add_executable(app_engine_script_commit_test tests/engine_script_commit_test.cpp)
        target_link_libraries(app_engine_script_commit_test PRIVATE nexus_app_engine)
        target_include_directories(app_engine_script_commit_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../core)
        target_compile_options(app_engine_script_commit_test PRIVATE ${app_warnings})
        target_compile_definitions(app_engine_script_commit_test PRIVATE NEXUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_script_commit_test)
        add_test(NAME app_engine_script_commit_test COMMAND app_engine_script_commit_test
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_script_commit_test)
        # A second alone, 40 s in a whole run on a busy disk: it opens some twenty engines on real files.
        set_tests_properties(app_engine_script_commit_test PROPERTIES LABELS unit TIMEOUT 240)

        add_executable(app_engine_caps_honest_test tests/engine_caps_honest_test.cpp)
        target_link_libraries(app_engine_caps_honest_test PRIVATE nexus_app_engine)
        target_include_directories(app_engine_caps_honest_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../core)
        target_compile_definitions(app_engine_caps_honest_test PRIVATE NEXUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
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

        if(NOT WIN32)  # the login copy is POSIX only
            # The homes and logins of an AI's accounts (engine/models/AccountHomes.tla).
            add_executable(app_engine_account_homes_walk tests/account_homes_walk.cpp)
            target_link_libraries(app_engine_account_homes_walk PRIVATE nexus_app_engine)
            target_include_directories(app_engine_account_homes_walk PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../core/tests)
            target_compile_definitions(app_engine_account_homes_walk PRIVATE NEXUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
            target_compile_options(app_engine_account_homes_walk PRIVATE ${app_warnings})
            add_executable(app_engine_login_seed_walk tests/engine_login_seed_walk.cpp)
            target_link_libraries(app_engine_login_seed_walk PRIVATE nexus_app_engine)
            target_include_directories(app_engine_login_seed_walk PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../core
                                       ${CMAKE_CURRENT_SOURCE_DIR}/../core/tests)
            target_compile_definitions(app_engine_login_seed_walk PRIVATE NEXUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
            target_compile_options(app_engine_login_seed_walk PRIVATE ${app_warnings})
            add_executable(app_engine_imported_memory_walk tests/engine_imported_memory_walk.cpp)
            target_link_libraries(app_engine_imported_memory_walk PRIVATE nexus_app_engine)
            target_include_directories(app_engine_imported_memory_walk PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../core
                                       ${CMAKE_CURRENT_SOURCE_DIR}/../core/tests)
            target_compile_options(app_engine_imported_memory_walk PRIVATE ${app_warnings})
            add_executable(app_engine_import_hold_walk tests/engine_import_hold_walk.cpp)
            target_link_libraries(app_engine_import_hold_walk PRIVATE nexus_app_engine)
            target_include_directories(app_engine_import_hold_walk PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../core
                                       ${CMAKE_CURRENT_SOURCE_DIR}/../core/tests)
            target_compile_options(app_engine_import_hold_walk PRIVATE ${app_warnings})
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

        add_executable(app_engine_pair_link_walk tests/pair_link_walk.cpp)
        target_include_directories(app_engine_pair_link_walk PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..)
        target_compile_options(app_engine_pair_link_walk PRIVATE ${app_warnings})
        add_executable(app_engine_line_buffer_walk tests/engine_line_buffer_walk.cpp)
        target_link_libraries(app_engine_line_buffer_walk PRIVATE nexus_app_engine)
        target_include_directories(app_engine_line_buffer_walk PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../core
                                   ${CMAKE_CURRENT_SOURCE_DIR}/../core/tests)
        target_compile_options(app_engine_line_buffer_walk PRIVATE ${app_warnings})
        if(MSVC)
            target_compile_definitions(app_engine_line_buffer_walk PRIVATE _CRT_SECURE_NO_WARNINGS)
        endif()

        add_executable(app_engine_grant_path_test tests/engine_grant_path_test.cpp)
        target_link_libraries(app_engine_grant_path_test PRIVATE nexus_app_engine)
        target_include_directories(app_engine_grant_path_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../core)
        target_compile_definitions(app_engine_grant_path_test PRIVATE NEXUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
        target_compile_options(app_engine_grant_path_test PRIVATE ${app_warnings})
        if(MSVC)
            target_compile_definitions(app_engine_grant_path_test PRIVATE _CRT_SECURE_NO_WARNINGS)
        endif()
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_grant_path_test)
        add_test(NAME app_engine_grant_path_test COMMAND app_engine_grant_path_test
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_grant_path_test)
        set_tests_properties(app_engine_grant_path_test PROPERTIES LABELS unit TIMEOUT 60)

        add_executable(app_engine_grant_path_walk tests/engine_grant_path_walk.cpp)
        target_link_libraries(app_engine_grant_path_walk PRIVATE nexus_app_engine)
        target_include_directories(app_engine_grant_path_walk PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../core
                                   ${CMAKE_CURRENT_SOURCE_DIR}/../core/tests)
        target_compile_definitions(app_engine_grant_path_walk PRIVATE NEXUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
        target_compile_options(app_engine_grant_path_walk PRIVATE ${app_warnings})
        if(MSVC)
            target_compile_definitions(app_engine_grant_path_walk PRIVATE _CRT_SECURE_NO_WARNINGS)
        endif()

        # The trace walk of engine/models/EngineSessionLife.tla over the real engine: sessions closed and loaded.
        add_executable(app_engine_session_life_walk tests/engine_session_life_walk.cpp)
        target_link_libraries(app_engine_session_life_walk PRIVATE nexus_app_engine)
        target_include_directories(app_engine_session_life_walk PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..)
        target_compile_definitions(app_engine_session_life_walk PRIVATE NEXUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
        target_compile_options(app_engine_session_life_walk PRIVATE ${app_warnings})
        if(MSVC)
            target_compile_definitions(app_engine_session_life_walk PRIVATE _CRT_SECURE_NO_WARNINGS)
        endif()

        # Row 1.3: the trace walk of engine/models/EngineSeatStreams.tla over the real SeatStreams (its own small
        # library, so the models job builds it alone); run here as a test too, so every pull request walks it.
        add_executable(app_engine_seat_streams_walk tests/engine_seat_streams_walk.cpp)
        target_link_libraries(app_engine_seat_streams_walk PRIVATE nexus_app_seat_streams)
        target_include_directories(app_engine_seat_streams_walk PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../core/tests)
        target_compile_options(app_engine_seat_streams_walk PRIVATE ${app_warnings})
        if(MSVC)
            target_compile_definitions(app_engine_seat_streams_walk PRIVATE _CRT_SECURE_NO_WARNINGS)
        endif()
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_seat_streams_walk)
        add_test(NAME app_engine_seat_streams_walk_test
                 COMMAND app_engine_seat_streams_walk 10889 180 EngineSeatStreamsTraceData.tla
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_seat_streams_walk)
        set_tests_properties(app_engine_seat_streams_walk_test PROPERTIES LABELS unit TIMEOUT 30)

        # The house's rough edges, from the report to the one tell (engine/models/EngineHouse.tla); run here as a test
        # too, so every pull request walks it.
        add_executable(app_engine_house_walk tests/engine_house_walk.cpp)
        target_link_libraries(app_engine_house_walk PRIVATE nexus_app_broker nexus_app_bus)
        target_include_directories(app_engine_house_walk PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..)
        target_compile_options(app_engine_house_walk PRIVATE ${app_warnings})
        if(MSVC)
            target_compile_definitions(app_engine_house_walk PRIVATE _CRT_SECURE_NO_WARNINGS)
        endif()
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_house_walk)
        add_test(NAME app_engine_house_walk_test COMMAND app_engine_house_walk 1 40 EngineHouseTraceData.tla
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_house_walk)
        set_tests_properties(app_engine_house_walk_test PROPERTIES LABELS unit TIMEOUT 60)

        # nexus_source, and the tell that a rough edge is fixed, read the source in the build: Nexus.app has it from
        # engine/stage_source.cmake, run here on this checkout. (Core's own `place` stages none.)
        add_test(NAME app_package_source_test COMMAND ${CMAKE_COMMAND}
                 -DREPO=${CMAKE_CURRENT_SOURCE_DIR}/.. -DWORK=${CMAKE_CURRENT_BINARY_DIR}/run/app_package_source_test
                 -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/package_source_check.cmake)
        set_tests_properties(app_package_source_test PROPERTIES LABELS unit TIMEOUT 120)

        # Row 1.3: the closing lane's trace walk (engine/models/EngineSeatCloser.tla), over the real SeatCloser.
        find_package(Threads REQUIRED)
        add_executable(app_engine_seat_closer_walk tests/engine_seat_closer_walk.cpp)
        target_link_libraries(app_engine_seat_closer_walk PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
        target_include_directories(app_engine_seat_closer_walk PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..
                                   ${CMAKE_CURRENT_SOURCE_DIR}/../core/tests)
        target_compile_options(app_engine_seat_closer_walk PRIVATE ${app_warnings})
        if(NOT WIN32)
            file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_seat_closer_walk)
            add_test(NAME app_engine_seat_closer_walk_test
                     COMMAND app_engine_seat_closer_walk 1 120 EngineSeatCloserTraceData.tla
                     WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_seat_closer_walk)
            set_tests_properties(app_engine_seat_closer_walk_test PROPERTIES LABELS unit TIMEOUT 60)
        endif()

        add_executable(app_engine_async_jobs_walk tests/engine_async_jobs_walk.cpp)
        target_link_libraries(app_engine_async_jobs_walk PRIVATE nexus_app_async_jobs)
        target_include_directories(app_engine_async_jobs_walk PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../core
                                   ${CMAKE_CURRENT_SOURCE_DIR}/../core/tests)
        target_compile_options(app_engine_async_jobs_walk PRIVATE ${app_warnings})
        if(MSVC)
            target_compile_definitions(app_engine_async_jobs_walk PRIVATE _CRT_SECURE_NO_WARNINGS)
        endif()

        # Row 1.19: the sweeps of the AIs' nexus_ssh jobs and what each is told of them (app/engine/job_sweeps.h).
        add_executable(app_job_sweeps_test tests/job_sweeps_test.cpp)
        target_link_libraries(app_job_sweeps_test PRIVATE nexus_app_engine)
        target_compile_options(app_job_sweeps_test PRIVATE ${app_warnings})
        add_test(NAME app_job_sweeps_test COMMAND app_job_sweeps_test)
        set_tests_properties(app_job_sweeps_test PROPERTIES LABELS unit TIMEOUT 30)
        if(NOT WIN32)
            add_executable(app_engine_job_sweeps_functional_test tests/engine_job_sweeps_functional_test.cpp)
            target_link_libraries(app_engine_job_sweeps_functional_test PRIVATE nexus_app_engine)
            target_compile_options(app_engine_job_sweeps_functional_test PRIVATE ${app_warnings})
            add_test(NAME app_engine_job_sweeps_functional_test COMMAND app_engine_job_sweeps_functional_test
                     "${CMAKE_CURRENT_SOURCE_DIR}/..")
            set_tests_properties(app_engine_job_sweeps_functional_test PROPERTIES LABELS functional TIMEOUT 60)
        endif()

        # Row 1.11 with 3.8: the trace walk of engine/models/DescriptorSlots.tla over the real coordinator; run here too.
        add_executable(app_engine_descriptor_slots_walk tests/descriptor_slots_walk.cpp)
        target_link_libraries(app_engine_descriptor_slots_walk PRIVATE nexus_app_async_jobs)
        target_include_directories(app_engine_descriptor_slots_walk PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../core
                                   ${CMAKE_CURRENT_SOURCE_DIR}/../core/tests)
        target_compile_options(app_engine_descriptor_slots_walk PRIVATE ${app_warnings})
        if(MSVC)
            target_compile_definitions(app_engine_descriptor_slots_walk PRIVATE _CRT_SECURE_NO_WARNINGS)
        endif()
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_descriptor_slots_walk)
        add_test(NAME app_engine_descriptor_slots_walk_test
                 COMMAND app_engine_descriptor_slots_walk 1 100 DescriptorSlotsTraceData.tla
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_descriptor_slots_walk)
        set_tests_properties(app_engine_descriptor_slots_walk_test PROPERTIES LABELS unit TIMEOUT 30)

        # One AI's many mail calls under a low limit of open files: the store still commits, and others get their turn.
        # Real threads and descriptors; its own process, whose limit it lowers.
        if(NOT WIN32)
            add_executable(app_engine_descriptor_limit_test tests/engine_descriptor_limit_test.cpp)
            target_link_libraries(app_engine_descriptor_limit_test PRIVATE nexus_app_engine)
            target_compile_definitions(app_engine_descriptor_limit_test PRIVATE NEXUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
            target_compile_options(app_engine_descriptor_limit_test PRIVATE ${app_warnings})
            file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_descriptor_limit_test)
            add_test(NAME app_engine_descriptor_limit_test COMMAND app_engine_descriptor_limit_test
                     WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_descriptor_limit_test)
            set_tests_properties(app_engine_descriptor_limit_test PROPERTIES LABELS functional TIMEOUT 60)
        endif()
        set(app_engine_plain_walks ai_facts attention_facts friend_facts project_shell protected_paths)
        if(NOT WIN32)
            list(APPEND app_engine_plain_walks git_gateway)
        endif()
        foreach(walk IN LISTS app_engine_plain_walks)
            add_executable(app_engine_${walk}_walk tests/engine_${walk}_walk.cpp)
            target_link_libraries(app_engine_${walk}_walk PRIVATE nexus_app_engine)
            target_compile_options(app_engine_${walk}_walk PRIVATE ${app_warnings})
            if(MSVC)
                target_compile_definitions(app_engine_${walk}_walk PRIVATE _CRT_SECURE_NO_WARNINGS)
            endif()
        endforeach()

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

        add_executable(app_committed_definition_walk tests/committed_definition_walk.cpp)
        target_link_libraries(app_committed_definition_walk PRIVATE nexus_app_committed_definition)
        target_include_directories(app_committed_definition_walk PRIVATE
                                   ${CMAKE_CURRENT_SOURCE_DIR}/..
                                   ${CMAKE_CURRENT_SOURCE_DIR}/../core
                                   ${CMAKE_CURRENT_SOURCE_DIR}/../core/tests)
        target_compile_options(app_committed_definition_walk PRIVATE ${app_warnings})
        # Row 1.5: the trace walk of engine/models/EngineHelperCall.tla over the real WalledProcessRunner and HelperPins;
        # run here as a test too, so every pull request walks it.
        add_executable(app_engine_helper_call_walk tests/engine_helper_call_walk.cpp)
        target_link_libraries(app_engine_helper_call_walk PRIVATE nexus_app_walled_runner)
        target_include_directories(app_engine_helper_call_walk PRIVATE
                                   ${CMAKE_CURRENT_SOURCE_DIR}/..
                                   ${CMAKE_CURRENT_SOURCE_DIR}/../core
                                   ${CMAKE_CURRENT_SOURCE_DIR}/../core/tests)
        target_compile_options(app_engine_helper_call_walk PRIVATE ${app_warnings})
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_helper_call_walk)
        add_test(NAME app_engine_helper_call_walk_test
                 COMMAND app_engine_helper_call_walk 1 60 EngineHelperCallTraceData.tla
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_helper_call_walk)
        set_tests_properties(app_engine_helper_call_walk_test PROPERTIES LABELS unit TIMEOUT 30)

        add_executable(app_start_definition_walk tests/start_definition_walk.cpp)
        target_link_libraries(app_start_definition_walk PRIVATE nexus_app_committed_definition nexus_app_drivers)
        target_include_directories(app_start_definition_walk PRIVATE
                                   ${CMAKE_CURRENT_SOURCE_DIR}/..
                                   ${CMAKE_CURRENT_SOURCE_DIR}/../core
                                   ${CMAKE_CURRENT_SOURCE_DIR}/../core/tests)
        target_compile_options(app_start_definition_walk PRIVATE ${app_warnings})

        add_executable(app_script_commit_walk tests/script_commit_walk.cpp)
        target_link_libraries(app_script_commit_walk PRIVATE nexus_app_script_commit nexus_app_bus)
        target_include_directories(app_script_commit_walk PRIVATE
                                   ${CMAKE_CURRENT_SOURCE_DIR}/..
                                   ${CMAKE_CURRENT_SOURCE_DIR}/../core
                                   ${CMAKE_CURRENT_SOURCE_DIR}/../core/tests)
        target_compile_options(app_script_commit_walk PRIVATE ${app_warnings})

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

        # Pictures made to fit off the loop; and once with this machine's own tool, behind the wall.
        add_executable(app_engine_image_fitter_test tests/engine_image_fitter_test.cpp)
        target_link_libraries(app_engine_image_fitter_test PRIVATE nexus_app_engine)
        target_include_directories(app_engine_image_fitter_test PRIVATE
                                   ${CMAKE_CURRENT_SOURCE_DIR}/..
                                   ${CMAKE_CURRENT_SOURCE_DIR}/../core)
        target_compile_options(app_engine_image_fitter_test PRIVATE ${app_warnings})
        if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            add_dependencies(app_engine_image_fitter_test nexus-wall-exec)
            target_compile_definitions(app_engine_image_fitter_test PRIVATE
                                       NEXUS_WALL_EXEC_BIN="$<TARGET_FILE:nexus-wall-exec>")
        else()
            target_compile_definitions(app_engine_image_fitter_test PRIVATE NEXUS_WALL_EXEC_BIN="")
        endif()
        foreach(kind unit functional)
            set(case_name app_engine_image_fitter_${kind})
            file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/${case_name})
            set(case_args)
            if(kind STREQUAL "functional")
                set(case_args tool)
            endif()
            add_test(NAME ${case_name} COMMAND app_engine_image_fitter_test ${case_args}
                     WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/${case_name})
            set_tests_properties(${case_name} PROPERTIES LABELS ${kind} TIMEOUT 60)
        endforeach()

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

        add_executable(app_engine_seat_endpoint_test tests/engine_seat_endpoint_test.cpp)
        target_link_libraries(app_engine_seat_endpoint_test PRIVATE nexus_app_engine)
        target_include_directories(app_engine_seat_endpoint_test PRIVATE
                                   ${CMAKE_CURRENT_SOURCE_DIR}/..
                                   ${CMAKE_CURRENT_SOURCE_DIR}/../core)
        target_compile_definitions(app_engine_seat_endpoint_test PRIVATE NEXUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
        target_compile_options(app_engine_seat_endpoint_test PRIVATE ${app_warnings})
        if(MSVC)
            target_compile_definitions(app_engine_seat_endpoint_test PRIVATE _CRT_SECURE_NO_WARNINGS)
        endif()
        if(TARGET nexus-wall-exec)
            add_dependencies(app_engine_seat_endpoint_test nexus-wall-exec)
        endif()
        test_in_parts(app_engine_seat_endpoint_test LABEL unit TIMEOUT 60 PARTS
            drivers=a_harness_that_asks_is_allowed_what_its_endpoint_serves,the_ai_is_told_its_tools_came_back,all_five_harnesses_receive_per_seat_endpoints
            calls=transport_caller_context_child_refusals_and_spoof_resistance,slash_stop_cancels_only_target_seat_async_jobs,deferred_async_reply_never_leaks_other_seat_starlark_error,removed_and_demoted_ais_json_seats_across_reopen,clear_session_context_releases_parent_and_child_endpoints)

        # engine_tools: nexus_health, nexus_version, nexus_tools, the bus tools and the house's tools from a caller's own
        # session through the engine. swap_tools: a driver held across a live swap keeps its nexus tools
        # (docs/design/swap-held-driver-tools.md), expected to fail until that fix.
        foreach(name engine_tools engine_swap_tools)
            add_executable(app_${name}_test tests/${name}_test.cpp)
            target_link_libraries(app_${name}_test PRIVATE nexus_app_engine)
            target_include_directories(app_${name}_test PRIVATE
                                       ${CMAKE_CURRENT_SOURCE_DIR}/..
                                       ${CMAKE_CURRENT_SOURCE_DIR}/../core)
            target_compile_definitions(app_${name}_test PRIVATE NEXUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
            target_compile_options(app_${name}_test PRIVATE ${app_warnings})
            if(MSVC)
                target_compile_definitions(app_${name}_test PRIVATE _CRT_SECURE_NO_WARNINGS)
            endif()
            if(TARGET nexus-wall-exec)
                add_dependencies(app_${name}_test nexus-wall-exec)
            endif()
            if(name STREQUAL "engine_tools")
                test_in_parts(app_engine_tools_test LABEL unit TIMEOUT 60 PARTS
                    offered=each_harness_is_offered_v1s_tools
                    called=every_field_v1_had_reaches_its_handler,tools_from_a_session,an_ai_is_told_the_names_of_its_own_secrets,a_fixed_rough_edge_is_told_once,a_build_that_stops_an_ai_is_asked_about
                    steers=a_message_the_harness_has_not_taken,antigravity_steer_taken_when_p0_ends,rpc_steers_delivered_at_ack_on_codex_muse_and_grok,muse_stuck_line_and_held_end_ack,given_back_mail_in_ledger_and_admin_restart
                    kept=a_long_answer_is_kept_in_the_ais_project,a_closed_tab_is_no_choice,the_boards_files_are_the_ais_own,what_an_ai_declared_is_there_after_a_restart,the_ledger_names_the_ais_other_conversations,a_sessions_name_is_kept,a_declaration_past_its_time_is_asked_about)
            else()
                file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_${name}_test)
                add_test(NAME app_${name}_test COMMAND app_${name}_test
                         WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_${name}_test)
                set_tests_properties(app_${name}_test PROPERTIES LABELS unit TIMEOUT 60)
            endif()
        endforeach()
        set_tests_properties(app_engine_swap_tools_test PROPERTIES
            LABELS "unit;expected-fail"
            PASS_REGULAR_EXPRESSION "SWAP-TOOLS held-driver V1-NOT-MET"
            FAIL_REGULAR_EXPRESSION "Sanitizer|runtime error:")

        # The return summary, as v1.0.80 gives it.
        add_executable(app_parity_item05_return_summary_first_prompt_test tests/parity_item05_return_summary_first_prompt_test.cpp)
        target_link_libraries(app_parity_item05_return_summary_first_prompt_test PRIVATE nexus_app_engine)
        target_include_directories(app_parity_item05_return_summary_first_prompt_test PRIVATE
                                   ${CMAKE_CURRENT_SOURCE_DIR}/.. ${CMAKE_CURRENT_SOURCE_DIR}/../core)
        target_compile_definitions(app_parity_item05_return_summary_first_prompt_test PRIVATE NEXUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
        target_compile_options(app_parity_item05_return_summary_first_prompt_test PRIVATE ${app_warnings})
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_parity_item05_return_summary_first_prompt_test)
        add_test(NAME app_parity_item05_return_summary_first_prompt_test COMMAND app_parity_item05_return_summary_first_prompt_test
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_parity_item05_return_summary_first_prompt_test)
        set_tests_properties(app_parity_item05_return_summary_first_prompt_test PROPERTIES LABELS functional TIMEOUT 120)

        # The person's switch of account by the sign-in's card, against v1.0.80.
        add_executable(app_parity_item05b_sign_in_card_test tests/parity_item05b_sign_in_card_test.cpp)
        target_link_libraries(app_parity_item05b_sign_in_card_test PRIVATE nexus_app_engine)
        target_include_directories(app_parity_item05b_sign_in_card_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/.. ${CMAKE_CURRENT_SOURCE_DIR}/../core)
        target_compile_definitions(app_parity_item05b_sign_in_card_test PRIVATE NEXUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
        target_compile_options(app_parity_item05b_sign_in_card_test PRIVATE ${app_warnings})
        if(MSVC)
            target_compile_definitions(app_parity_item05b_sign_in_card_test PRIVATE _CRT_SECURE_NO_WARNINGS)
        endif()
        if(TARGET nexus-wall-exec)
            add_dependencies(app_parity_item05b_sign_in_card_test nexus-wall-exec)
        endif()
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_parity_item05b_sign_in_card_test)
        add_test(NAME app_parity_item05b_sign_in_card_test COMMAND app_parity_item05b_sign_in_card_test WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_parity_item05b_sign_in_card_test)
        set_tests_properties(app_parity_item05b_sign_in_card_test PROPERTIES LABELS functional TIMEOUT 120)

        add_executable(app_engine_seat_endpoint_functional_test tests/engine_seat_endpoint_functional_test.cpp)
        target_link_libraries(app_engine_seat_endpoint_functional_test PRIVATE nexus_app_engine)
        target_include_directories(app_engine_seat_endpoint_functional_test PRIVATE
                                   ${CMAKE_CURRENT_SOURCE_DIR}/..
                                   ${CMAKE_CURRENT_SOURCE_DIR}/../core)
        target_compile_definitions(app_engine_seat_endpoint_functional_test PRIVATE NEXUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
        target_compile_options(app_engine_seat_endpoint_functional_test PRIVATE ${app_warnings})
        if(MSVC)
            target_compile_definitions(app_engine_seat_endpoint_functional_test PRIVATE _CRT_SECURE_NO_WARNINGS)
        endif()
        if(TARGET nexus-wall-exec)
            add_dependencies(app_engine_seat_endpoint_functional_test nexus-wall-exec)
        endif()
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_seat_endpoint_functional_test)
        add_test(NAME app_engine_seat_endpoint_functional_test COMMAND app_engine_seat_endpoint_functional_test
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_seat_endpoint_functional_test)
        set_tests_properties(app_engine_seat_endpoint_functional_test PROPERTIES LABELS functional TIMEOUT 60)

        # The nexus tools as a session of v1.0.80 had them, through the whole engine.
        foreach(name
                parity_item12_cairn_roadmap_helpers
                parity_item21_secret_names)
            add_executable(app_${name}_test tests/${name}_test.cpp)
            target_link_libraries(app_${name}_test PRIVATE nexus_app_engine)
            target_include_directories(app_${name}_test PRIVATE
                                       ${CMAKE_CURRENT_SOURCE_DIR}/..
                                       ${CMAKE_CURRENT_SOURCE_DIR}/../core)
            target_compile_definitions(app_${name}_test PRIVATE NEXUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
            target_compile_options(app_${name}_test PRIVATE ${app_warnings})
            if(MSVC)
                target_compile_definitions(app_${name}_test PRIVATE _CRT_SECURE_NO_WARNINGS)
            endif()
            if(TARGET nexus-wall-exec)
                add_dependencies(app_${name}_test nexus-wall-exec)
            endif()
            file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_${name}_test)
            add_test(NAME app_${name}_test COMMAND app_${name}_test
                     WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_${name}_test)
            set_tests_properties(app_${name}_test PROPERTIES LABELS functional TIMEOUT 120)
        endforeach()

        # What a project_shell run does to files and processes, apart from any engine.
        add_executable(app_engine_shell_files_test tests/engine_shell_files_test.cpp)
        target_link_libraries(app_engine_shell_files_test PRIVATE nexus_app_engine)
        target_include_directories(app_engine_shell_files_test PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/..
            ${CMAKE_CURRENT_SOURCE_DIR}/../core)
        target_compile_options(app_engine_shell_files_test PRIVATE ${app_warnings})
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_shell_files_test)
        add_test(NAME app_engine_shell_files_test COMMAND app_engine_shell_files_test
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_shell_files_test)
        set_tests_properties(app_engine_shell_files_test PROPERTIES LABELS functional TIMEOUT 120)
        add_executable(app_engine_shell_large_test tests/engine_shell_large_test.cpp)
        target_link_libraries(app_engine_shell_large_test PRIVATE nexus_app_engine)
        target_include_directories(app_engine_shell_large_test PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/..
            ${CMAKE_CURRENT_SOURCE_DIR}/../core)
        target_compile_options(app_engine_shell_large_test PRIVATE ${app_warnings})
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_shell_large_test)
        add_test(NAME app_engine_shell_large_test COMMAND app_engine_shell_large_test
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_shell_large_test)
        set_tests_properties(app_engine_shell_large_test PROPERTIES LABELS functional TIMEOUT 120)
        # nexus tools as a session of v1.0.80 had them, through the whole engine.
        foreach(name
                parity_item07_tmpdir_copy
                parity_item08a_github_exit_code
                parity_item14b_bus_start_restart)
            add_executable(app_${name}_test tests/${name}_test.cpp)
            target_link_libraries(app_${name}_test PRIVATE nexus_app_engine)
            target_include_directories(app_${name}_test PRIVATE
                                       ${CMAKE_CURRENT_SOURCE_DIR}/..
                                       ${CMAKE_CURRENT_SOURCE_DIR}/../core)
            target_compile_definitions(app_${name}_test PRIVATE NEXUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
            target_compile_options(app_${name}_test PRIVATE ${app_warnings})
            if(MSVC)
                target_compile_definitions(app_${name}_test PRIVATE _CRT_SECURE_NO_WARNINGS)
            endif()
            if(TARGET nexus-wall-exec)
                add_dependencies(app_${name}_test nexus-wall-exec)
            endif()
            file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_${name}_test)
            add_test(NAME app_${name}_test COMMAND app_${name}_test
                     WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_${name}_test)
            set_tests_properties(app_${name}_test PROPERTIES LABELS functional TIMEOUT 120)
        endforeach()

        add_executable(app_engine_shell_wide_test tests/engine_shell_wide_test.cpp)
        target_link_libraries(app_engine_shell_wide_test PRIVATE nexus_app_engine)
        target_include_directories(app_engine_shell_wide_test PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/..
            ${CMAKE_CURRENT_SOURCE_DIR}/../core)
        target_compile_options(app_engine_shell_wide_test PRIVATE ${app_warnings})
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_shell_wide_test)
        add_test(NAME app_engine_shell_wide_test COMMAND app_engine_shell_wide_test
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_shell_wide_test)
        set_tests_properties(app_engine_shell_wide_test PROPERTIES LABELS functional TIMEOUT 120)

        # The PATH of a server no shell started.
        add_executable(app_engine_login_shell_test tests/engine_login_shell_test.cpp)
        target_link_libraries(app_engine_login_shell_test PRIVATE nexus_app_engine)
        target_include_directories(app_engine_login_shell_test PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/..
            ${CMAKE_CURRENT_SOURCE_DIR}/../core)
        target_compile_options(app_engine_login_shell_test PRIVATE ${app_warnings})
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_login_shell_test)
        add_test(NAME app_engine_login_shell_test COMMAND app_engine_login_shell_test
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_login_shell_test)
        set_tests_properties(app_engine_login_shell_test PROPERTIES LABELS functional TIMEOUT 60)

        # project_shell for Muse, Grok and Antigravity: a stand-in harness in the real wall, over its own endpoint.
        add_executable(app_engine_project_shell_functional_test tests/engine_project_shell_functional_test.cpp)
        target_link_libraries(app_engine_project_shell_functional_test PRIVATE nexus_app_engine)
        target_include_directories(app_engine_project_shell_functional_test PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/..
            ${CMAKE_CURRENT_SOURCE_DIR}/../core)
        target_compile_definitions(app_engine_project_shell_functional_test PRIVATE
            NEXUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
        target_compile_options(app_engine_project_shell_functional_test PRIVATE ${app_warnings})
        if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            add_dependencies(app_engine_project_shell_functional_test nexus-wall-exec)
        endif()
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_project_shell_functional_test)
        add_test(NAME app_engine_project_shell_functional_test COMMAND app_engine_project_shell_functional_test
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_project_shell_functional_test)
        set_tests_properties(app_engine_project_shell_functional_test PROPERTIES LABELS functional TIMEOUT 900)

        # git from inside Claude's and Codex's walls: a stand-in harness, a real sshd, the engine's gateway.
        add_executable(app_engine_git_grant_functional_test tests/engine_git_grant_functional_test.cpp)
        if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            # git_host_fixture.h: its sshd for a login that has no shell.
            add_library(app_sshd_shell_shim MODULE tests/sshd_shell_shim.cpp)
            target_link_libraries(app_sshd_shell_shim PRIVATE ${CMAKE_DL_LIBS})
            foreach(user IN ITEMS app_engine_git_grant_functional_test app_engine_project_shell_functional_test)
                add_dependencies(${user} app_sshd_shell_shim)
                target_compile_definitions(${user} PRIVATE NEXUS_SSHD_SHELL_SHIM="$<TARGET_FILE:app_sshd_shell_shim>")
            endforeach()
        endif()
        target_link_libraries(app_engine_git_grant_functional_test PRIVATE nexus_app_engine)
        target_include_directories(app_engine_git_grant_functional_test PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/..
            ${CMAKE_CURRENT_SOURCE_DIR}/../core)
        target_compile_definitions(app_engine_git_grant_functional_test PRIVATE
            NEXUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
        target_compile_options(app_engine_git_grant_functional_test PRIVATE ${app_warnings})
        if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            add_dependencies(app_engine_git_grant_functional_test nexus-wall-exec)
        endif()
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_git_grant_functional_test)
        add_test(NAME app_engine_git_grant_functional_test COMMAND app_engine_git_grant_functional_test
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_git_grant_functional_test)
        set_tests_properties(app_engine_git_grant_functional_test PROPERTIES LABELS functional TIMEOUT 300)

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
        if(NOT WIN32)
            # Row 1.12: the broker's own run (WalledRunMode::BrokerOwned) under the real OS wall.
            add_executable(app_engine_broker_run_functional_test tests/engine_broker_run_functional_test.cpp)
            target_link_libraries(app_engine_broker_run_functional_test PRIVATE nexus_app_engine)
            target_include_directories(app_engine_broker_run_functional_test PRIVATE
                                       ${CMAKE_CURRENT_SOURCE_DIR}/..
                                       ${CMAKE_CURRENT_SOURCE_DIR}/../core)
            target_compile_definitions(app_engine_broker_run_functional_test PRIVATE
                                       NEXUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
            target_compile_options(app_engine_broker_run_functional_test PRIVATE ${app_warnings})
            file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_broker_run_functional_test)
            add_test(NAME app_engine_broker_run_functional_test COMMAND app_engine_broker_run_functional_test
                     WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_broker_run_functional_test)
            set_tests_properties(app_engine_broker_run_functional_test PROPERTIES LABELS functional TIMEOUT 60)
            # Row 1.12: nexus_ssh through the engine's own wiring: the registry's address, and whose connection a run is on.
            add_executable(app_engine_fleet_read_functional_test tests/engine_fleet_read_functional_test.cpp)
            target_link_libraries(app_engine_fleet_read_functional_test PRIVATE nexus_app_engine)
            target_include_directories(app_engine_fleet_read_functional_test PRIVATE
                                       ${CMAKE_CURRENT_SOURCE_DIR}/..
                                       ${CMAKE_CURRENT_SOURCE_DIR}
                                       ${CMAKE_CURRENT_SOURCE_DIR}/../core)
            target_compile_definitions(app_engine_fleet_read_functional_test PRIVATE
                                       NEXUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
            target_compile_options(app_engine_fleet_read_functional_test PRIVATE ${app_warnings})
            file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_fleet_read_functional_test)
            add_test(NAME app_engine_fleet_read_functional_test COMMAND app_engine_fleet_read_functional_test
                     WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_fleet_read_functional_test)
            set_tests_properties(app_engine_fleet_read_functional_test PROPERTIES LABELS functional TIMEOUT 60)
            # Row 1.12 part 5: a broker nexus_ssh run's key, a file only its own processes read (real ssh, no network).
            add_executable(app_engine_ssh_key_functional_test tests/engine_ssh_key_functional_test.cpp)
            target_link_libraries(app_engine_ssh_key_functional_test PRIVATE nexus_app_engine)
            target_include_directories(app_engine_ssh_key_functional_test PRIVATE
                                       ${CMAKE_CURRENT_SOURCE_DIR}/..
                                       ${CMAKE_CURRENT_SOURCE_DIR}/../core)
            target_compile_definitions(app_engine_ssh_key_functional_test PRIVATE
                                       NEXUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
            target_compile_options(app_engine_ssh_key_functional_test PRIVATE ${app_warnings})
            file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_ssh_key_functional_test)
            add_test(NAME app_engine_ssh_key_functional_test COMMAND app_engine_ssh_key_functional_test
                     WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_ssh_key_functional_test)
            set_tests_properties(app_engine_ssh_key_functional_test PROPERTIES LABELS functional TIMEOUT 60)
        endif()

        # Row 1.12: nexus_ssh and nexus_github planned by the broker and run through the walled runner (fake backend).
        add_executable(app_broker_walled_run_test tests/broker_walled_run_test.cpp)
        target_link_libraries(app_broker_walled_run_test PRIVATE nexus_app_engine)
        target_include_directories(app_broker_walled_run_test PRIVATE
                                   ${CMAKE_CURRENT_SOURCE_DIR}/..
                                   ${CMAKE_CURRENT_SOURCE_DIR}/../core)
        target_compile_definitions(app_broker_walled_run_test PRIVATE NEXUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
        target_compile_options(app_broker_walled_run_test PRIVATE ${app_warnings})
        if(MSVC)
            target_compile_definitions(app_broker_walled_run_test PRIVATE _CRT_SECURE_NO_WARNINGS)
        endif()
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_broker_walled_run_test)
        add_test(NAME app_broker_walled_run_test COMMAND app_broker_walled_run_test
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_broker_walled_run_test)
        set_tests_properties(app_broker_walled_run_test PROPERTIES LABELS unit TIMEOUT 60)
        if(NOT WIN32)
            add_executable(app_broker_walled_run_functional_test tests/broker_walled_run_functional_test.cpp)
            target_link_libraries(app_broker_walled_run_functional_test PRIVATE nexus_app_engine)
            target_include_directories(app_broker_walled_run_functional_test PRIVATE
                                       ${CMAKE_CURRENT_SOURCE_DIR}/..
                                       ${CMAKE_CURRENT_SOURCE_DIR}/../core)
            target_compile_options(app_broker_walled_run_functional_test PRIVATE ${app_warnings})
            file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_broker_walled_run_functional_test)
            add_test(NAME app_broker_walled_run_functional_test COMMAND app_broker_walled_run_functional_test
                     WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_broker_walled_run_functional_test)
            set_tests_properties(app_broker_walled_run_functional_test PROPERTIES LABELS functional TIMEOUT 60)
        endif()

        add_executable(app_helper_bridge_probe tests/helper_bridge_probe.cpp)
        target_compile_options(app_helper_bridge_probe PRIVATE ${app_warnings})
        if(MSVC)
            target_compile_definitions(app_helper_bridge_probe PRIVATE _CRT_SECURE_NO_WARNINGS)
        endif()

        add_executable(app_engine_helper_bridge_functional_test tests/helper_bridge_functional_test.cpp)
        add_dependencies(app_engine_helper_bridge_functional_test app_helper_bridge_probe)
        target_link_libraries(app_engine_helper_bridge_functional_test PRIVATE nexus_app_engine)
        target_include_directories(app_engine_helper_bridge_functional_test PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/..
            ${CMAKE_CURRENT_SOURCE_DIR}/../core)
        target_compile_definitions(app_engine_helper_bridge_functional_test PRIVATE
            NEXUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/.."
            NEXUS_HELPER_PROBE_BIN="$<TARGET_FILE:app_helper_bridge_probe>")
        target_compile_options(app_engine_helper_bridge_functional_test PRIVATE ${app_warnings})
        if(MSVC)
            target_compile_definitions(app_engine_helper_bridge_functional_test PRIVATE _CRT_SECURE_NO_WARNINGS)
        endif()
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_helper_bridge_functional_test)
        add_test(NAME app_engine_helper_bridge_functional_test COMMAND app_engine_helper_bridge_functional_test
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_helper_bridge_functional_test)
        set_tests_properties(app_engine_helper_bridge_functional_test PROPERTIES LABELS functional TIMEOUT 60)
        # The sign-in runs' trace walk (engine/models/SignInRunTrace.tla).
        add_executable(app_engine_sign_in_run_walk tests/sign_in_run_walk.cpp)
        target_link_libraries(app_engine_sign_in_run_walk PRIVATE nexus_app_engine)
        target_compile_options(app_engine_sign_in_run_walk PRIVATE ${app_warnings})

        # Signing an AI in from inside nexus: the real engines and the real wall, made-up vendor programs.
        if(NOT WIN32)
            add_executable(app_engine_sign_in_test tests/engine_sign_in_test.cpp)
            target_link_libraries(app_engine_sign_in_test PRIVATE nexus_app_engine)
            target_compile_options(app_engine_sign_in_test PRIVATE ${app_warnings})
            file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_sign_in_test)
            add_test(NAME app_engine_sign_in_test COMMAND app_engine_sign_in_test ${CMAKE_CURRENT_SOURCE_DIR}/..
                     WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_sign_in_test)
            set_tests_properties(app_engine_sign_in_test PROPERTIES LABELS functional TIMEOUT 240)
        endif()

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

        option(NEXUS_ENGINE_MODELS "Run the engine's TLC models, witnesses, and trace walks" OFF)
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

            # A bad roster entry is set aside. The reversed witness copies that entry's admin onto another AI.
            engine_tlc(app_engine_tlc_roster_aside RosterAside RosterAside.cfg pass NODEADLOCK)
            engine_tlc(app_engine_tlc_roster_aside_promote RosterAside witnesses/WRosterAsidePromote.cfg
                       invariant PROPERTY NoBorrowedAdmin NODEADLOCK)

            # The providers' sign-in runs (app/engine/sign_in_runner.h).
            engine_tlc(app_engine_tlc_sign_in_run SignInRun SignInRun.cfg pass NODEADLOCK)
            engine_tlc(app_engine_tlc_sign_in_run_eager SignInRun witnesses/WSignInRunEager.cfg invariant PROPERTY OneProgram NODEADLOCK)
            engine_tlc(app_engine_tlc_sign_in_run_forget SignInRun witnesses/WSignInRunForget.cfg invariant PROPERTY NeverStuck NODEADLOCK)
            engine_tlc(app_engine_tlc_sign_in_run_deaf SignInRun witnesses/WSignInRunDeaf.cfg invariant PROPERTY LoginTold NODEADLOCK)
            foreach(seed 1 2 3)
                engine_tlc(app_engine_tlc_sign_in_run_trace_${seed} SignInRunTrace SignInRunTrace.cfg pass
                           WALK app_engine_sign_in_run_walk DATA SignInRunTraceData SEED ${seed} STEPS 600)
            endforeach()
            engine_tlc(app_engine_tlc_sign_in_run_trace_faulty SignInRunTrace SignInRunTrace.cfg deadlock
                       WALK app_engine_sign_in_run_walk DATA SignInRunTraceData SEED 1 STEPS 300 FAULTY deaf)
            # Row 1.3: a seat endpoint's connections (SeatStreams). On every pull request: the model at a budget of 2
            # with its deadlock check, nine reversed witnesses, and the trace walk with its reversed (faulty) walk.
            # Nightly (each takes minutes): the model at a budget of 4, its carriage-return and eight-byte sizes, its
            # liveness, and the fault-free run at the at-budget witness's size.
            engine_tlc(app_engine_tlc_seat_streams EngineSeatStreams EngineSeatStreams.cfg pass)
            engine_tlc(app_engine_tlc_seat_streams_wide EngineSeatStreams EngineSeatStreamsWide.cfg pass)
            engine_tlc(app_engine_tlc_seat_streams_long EngineSeatStreams EngineSeatStreamsLong.cfg pass)
            engine_tlc(app_engine_tlc_seat_live EngineSeatStreams EngineSeatStreamsLive.cfg pass)
            engine_tlc(app_engine_tlc_seat_at_budget_clean EngineSeatStreams EngineSeatStreamsAtBudget.cfg pass NODEADLOCK)
            set_tests_properties(app_engine_tlc_seat_streams app_engine_tlc_seat_streams_wide app_engine_tlc_seat_streams_long
                                 app_engine_tlc_seat_live
                                 app_engine_tlc_seat_at_budget_clean PROPERTIES LABELS "model;nightly")
            engine_tlc(app_engine_tlc_seat_no_skip EngineSeatStreams witnesses/WEngineSeatNoSkip.cfg
                       invariant PROPERTY ConnStaysUp NODEADLOCK)
            engine_tlc(app_engine_tlc_seat_budget_deadlock EngineSeatStreams witnesses/WEngineSeatBudgetDeadlock.cfg
                       deadlock)
            engine_tlc(app_engine_tlc_seat_stall EngineSeatStreams witnesses/WEngineSeatStall.cfg
                       invariant PROPERTY StallBounded NODEADLOCK)
            engine_tlc(app_engine_tlc_seat_off_by_one EngineSeatStreams witnesses/WEngineSeatOffByOne.cfg
                       invariant PROPERTY NoWrongRefusal NODEADLOCK)
            engine_tlc(app_engine_tlc_seat_eof_cancels EngineSeatStreams witnesses/WEngineSeatEofCancels.cfg
                       invariant PROPERTY EofAnswersFirst NODEADLOCK)
            engine_tlc(app_engine_tlc_seat_budget2 EngineSeatStreams EngineSeatStreamsBudget2.cfg pass)
            engine_tlc(app_engine_tlc_seat_eof_ceiling EngineSeatStreams witnesses/WEngineSeatEofCeiling.cfg
                       temporal PROPERTY AllGoneCloses NODEADLOCK)
            engine_tlc(app_engine_tlc_seat_at_budget EngineSeatStreams witnesses/WEngineSeatAtBudget.cfg
                       invariant PROPERTY HeldBounded NODEADLOCK)
            engine_tlc(app_engine_tlc_seat_closer EngineSeatCloser EngineSeatCloser.cfg pass NODEADLOCK)
            engine_tlc(app_engine_tlc_seat_closer_taken_uncounted EngineSeatCloser
                       witnesses/WEngineSeatCloserTakenUncounted.cfg invariant PROPERTY Bounded NODEADLOCK)
            engine_tlc(app_engine_tlc_seat_closer_no_retry EngineSeatCloser witnesses/WEngineSeatCloserNoRetry.cfg
                       temporal PROPERTY AllClosed NODEADLOCK)
            engine_tlc(app_engine_tlc_seat_closer_end_unlocked EngineSeatCloser
                       witnesses/WEngineSeatCloserEndUnlocked.cfg invariant PROPERTY NothingLost NODEADLOCK)
            engine_tlc(app_engine_tlc_seat_closer_trace EngineSeatCloserTrace EngineSeatCloserTrace.cfg pass
                       WALK app_engine_seat_closer_walk DATA EngineSeatCloserTraceData SEED 1 STEPS 120)
            engine_tlc(app_engine_tlc_seat_closer_trace_bad EngineSeatCloserTrace EngineSeatCloserTrace.cfg
                       invariant PROPERTY Matches
                       WALK app_engine_seat_closer_walk DATA EngineSeatCloserTraceData SEED 1 STEPS 120 FAULTY count)
            engine_tlc(app_engine_tlc_seat_call_counted EngineSeatStreams EngineSeatStreamsCallCounted.cfg pass NODEADLOCK)
            engine_tlc(app_engine_tlc_seat_call_uncounted EngineSeatStreams witnesses/WEngineSeatCallUncounted.cfg
                       invariant PROPERTY HeldBounded NODEADLOCK)
            engine_tlc(app_engine_tlc_seat_large_cut EngineSeatStreams witnesses/WEngineSeatLargeCut.cfg
                       invariant PROPERTY AnswersWhole NODEADLOCK)
            engine_tlc(app_engine_tlc_seat_half_closed_cut EngineSeatStreams witnesses/WEngineSeatHalfClosedCut.cfg
                       invariant PROPERTY HalfClosedWaits NODEADLOCK)
            engine_tlc(app_engine_tlc_seat_trace EngineSeatStreamsTrace EngineSeatStreamsTrace.cfg pass
                       WALK app_engine_seat_streams_walk DATA EngineSeatStreamsTraceData SEED 10889 STEPS 180)
            engine_tlc(app_engine_tlc_seat_trace_bad EngineSeatStreamsTrace EngineSeatStreamsTrace.cfg
                       invariant PROPERTY Matches
                       WALK app_engine_seat_streams_walk DATA EngineSeatStreamsTraceData SEED 10889 STEPS 180
                       FAULTY partial-shift)

            # Each of an AI's accounts has a home of its own: no login is lost, none is in two homes or used by two.
            engine_tlc(app_engine_tlc_account_homes AccountHomes AccountHomes.cfg pass NODEADLOCK)
            engine_tlc(app_engine_tlc_account_homes_shared AccountHomes witnesses/WAccountHomesShared.cfg invariant PROPERTY OwnLogin NODEADLOCK)
            engine_tlc(app_engine_tlc_account_homes_kill AccountHomes witnesses/WAccountHomesKill.cfg invariant PROPERTY NeverLost NODEADLOCK)
            engine_tlc(app_engine_tlc_account_homes_copy AccountHomes witnesses/WAccountHomesCopy.cfg invariant PROPERTY OneHome NODEADLOCK)
            engine_tlc(app_engine_tlc_account_homes_at_once AccountHomes witnesses/WAccountHomesAtOnce.cfg invariant PROPERTY NotUsedTwice NODEADLOCK)
            if(NOT WIN32)
                foreach(seed 1 2 3 4)
                    engine_tlc(app_engine_tlc_account_homes_trace_${seed} AccountHomesTrace AccountHomesTrace.cfg pass
                               WALK app_engine_account_homes_walk DATA AccountHomesTraceData SEED ${seed} STEPS 150)
                endforeach()
                engine_tlc(app_engine_tlc_account_homes_trace_bad AccountHomesTrace AccountHomesTrace.cfg invariant PROPERTY Matches
                           WALK app_engine_account_homes_walk DATA AccountHomesTraceData SEED 1 STEPS 150 FAULTY stay)
            endif()
            # nexus_ask_secret's wait (engine/tool_asks.h).
            engine_tlc(app_engine_tlc_tool_ask ToolAsk ToolAsk.cfg pass NODEADLOCK)
            engine_tlc(app_engine_tlc_tool_ask_kept ToolAsk witnesses/WToolAskKeptAtEnd.cfg
                       invariant PROPERTY OpenInTurn NODEADLOCK)
            engine_tlc(app_engine_tlc_tool_ask_any ToolAsk witnesses/WToolAskAnyAnswer.cfg
                       invariant PROPERTY AnswerOwnAsk NODEADLOCK)
            foreach(seed 1 2 3)
                engine_tlc(app_engine_tlc_tool_ask_trace_${seed} ToolAskTrace ToolAskTrace.cfg pass
                           WALK app_engine_tool_asks_walk DATA ToolAskTraceData SEED ${seed} STEPS 200)
            endforeach()
            engine_tlc(app_engine_tlc_tool_ask_trace_bad ToolAskTrace ToolAskTrace.cfg
                       invariant PROPERTY Matches
                       WALK app_engine_tool_asks_walk DATA ToolAskTraceData SEED 1 STEPS 200 FAULTY kept)

            engine_tlc(app_engine_tlc_login_seed LoginSeed LoginSeed.cfg pass NODEADLOCK)
            engine_tlc(app_engine_tlc_login_seed_stuck LoginSeed witnesses/WLoginSeedStuck.cfg
                       invariant PROPERTY NeverStuck NODEADLOCK)
            engine_tlc(app_engine_tlc_login_seed_anyclaim LoginSeed witnesses/WLoginSeedAnyClaim.cfg
                       invariant PROPERTY OneRecipient NODEADLOCK)
            engine_tlc(app_engine_tlc_login_seed_tellall LoginSeed witnesses/WLoginSeedTellAll.cfg
                       invariant PROPERTY OnlyItsOwn NODEADLOCK)
            if(NOT WIN32)
                foreach(seed 1 2 3)
                    engine_tlc(app_engine_tlc_login_seed_trace_${seed} LoginSeedTrace LoginSeedTrace.cfg pass
                               WALK app_engine_login_seed_walk DATA LoginSeedTraceData SEED ${seed} STEPS 40)
                endforeach()
                engine_tlc(app_engine_tlc_login_seed_trace_bad LoginSeedTrace LoginSeedTrace.cfg
                           invariant PROPERTY Matches
                           WALK app_engine_login_seed_walk DATA LoginSeedTraceData SEED 2 STEPS 40 FAULTY heard)
            endif()

            # Where an imported memory is, across a stop, a changed home and a removal (ImportedMemory.tla).
            engine_tlc(app_engine_tlc_imported_memory ImportedMemory ImportedMemory.cfg pass NODEADLOCK)
            engine_tlc(app_engine_tlc_imported_memory_follow ImportedMemory witnesses/WImportedMemoryFollow.cfg
                       invariant PROPERTY NotesFound NODEADLOCK)
            engine_tlc(app_engine_tlc_imported_memory_exists ImportedMemory witnesses/WImportedMemoryExists.cfg
                       invariant PROPERTY NotesFound NODEADLOCK)
            engine_tlc(app_engine_tlc_imported_memory_stay ImportedMemory witnesses/WImportedMemoryStay.cfg
                       invariant PROPERTY NotesFound NODEADLOCK)
            engine_tlc(app_engine_tlc_imported_memory_forget ImportedMemory witnesses/WImportedMemoryForget.cfg
                       invariant PROPERTY NotesFound NODEADLOCK)
            engine_tlc(app_engine_tlc_imported_memory_share ImportedMemory witnesses/WImportedMemoryShare.cfg
                       invariant PROPERTY NotTheirs NODEADLOCK)
            engine_tlc(app_engine_tlc_imported_memory_silent ImportedMemory witnesses/WImportedMemorySilent.cfg
                       invariant PROPERTY NotesFound NODEADLOCK)
            engine_tlc(app_engine_tlc_imported_memory_over ImportedMemory witnesses/WImportedMemoryOver.cfg
                       action PROPERTY OthersKept NODEADLOCK)
            engine_tlc(app_engine_tlc_imported_memory_jump ImportedMemory witnesses/WImportedMemoryJump.cfg
                       action PROPERTY Stays NODEADLOCK)
            if(NOT WIN32)
                foreach(seed 1 2 3 4 5 6 7 8 9 10 11 12 13 14)
                    engine_tlc(app_engine_tlc_imported_memory_trace_${seed} ImportedMemoryTrace ImportedMemoryTrace.cfg pass
                               WALK app_engine_imported_memory_walk DATA ImportedMemoryTraceData SEED ${seed} STEPS 40)
                endforeach()
                engine_tlc(app_engine_tlc_imported_memory_trace_bad ImportedMemoryTrace ImportedMemoryTrace.cfg
                           invariant PROPERTY Matches
                           WALK app_engine_imported_memory_walk DATA ImportedMemoryTraceData SEED 3 STEPS 40 FAULTY lost)
            endif()

            # What an import holds back until the person's word, and the way back, each step cut once (ImportHold.tla).
            engine_tlc(app_engine_tlc_import_hold ImportHold ImportHold.cfg pass NODEADLOCK)
            engine_tlc(app_engine_tlc_import_hold_no_hold ImportHold witnesses/WImportHoldNoHold.cfg invariant PROPERTY Asked NODEADLOCK)
            engine_tlc(app_engine_tlc_import_hold_eager ImportHold witnesses/WImportHoldEager.cfg invariant PROPERTY Asked NODEADLOCK)
            engine_tlc(app_engine_tlc_import_hold_early ImportHold witnesses/WImportHoldEarly.cfg invariant PROPERTY NothingOwed NODEADLOCK)
            engine_tlc(app_engine_tlc_import_hold_unmark ImportHold witnesses/WImportHoldUnmark.cfg invariant PROPERTY WordKept NODEADLOCK)
            engine_tlc(app_engine_tlc_import_hold_twice ImportHold witnesses/WImportHoldTwice.cfg invariant PROPERTY Once NODEADLOCK)
            engine_tlc(app_engine_tlc_import_hold_unseen ImportHold witnesses/WImportHoldUnseen.cfg invariant PROPERTY Whole NODEADLOCK)
            engine_tlc(app_engine_tlc_import_hold_unsaved ImportHold witnesses/WImportHoldUnsaved.cfg invariant PROPERTY Kept NODEADLOCK)
            engine_tlc(app_engine_tlc_import_hold_live ImportHold witnesses/WImportHoldLive.cfg invariant PROPERTY OneRuns NODEADLOCK)
            if(NOT WIN32)
                foreach(seed 1 2 3 4 5 6 7 8 9 10)
                    engine_tlc(app_engine_tlc_import_hold_trace_${seed} ImportHoldTrace ImportHoldTrace.cfg pass
                               WALK app_engine_import_hold_walk DATA ImportHoldTraceData SEED ${seed} STEPS 24)
                endforeach()
                engine_tlc(app_engine_tlc_import_hold_trace_bad ImportHoldTrace ImportHoldTrace.cfg invariant PROPERTY Matches
                           WALK app_engine_import_hold_walk DATA ImportHoldTraceData SEED 5 STEPS 24 FAULTY eager)
            endif()

            # Row 5.9: the grant and revoke path (EngineGrantPath.tla), its reversed witnesses, and its trace walk.
            engine_tlc(app_engine_tlc_grant_path EngineGrantPath EngineGrantPath.cfg pass NODEADLOCK)
            engine_tlc(app_engine_tlc_grant_path_aiself EngineGrantPath witnesses/WEngineGrantPathAISelf.cfg
                       invariant PROPERTY NoUnrightfulHold NODEADLOCK)
            engine_tlc(app_engine_tlc_grant_path_member EngineGrantPath witnesses/WEngineGrantPathMember.cfg
                       invariant PROPERTY NoUnrightfulHold NODEADLOCK)
            engine_tlc(app_engine_tlc_grant_path_adminpair EngineGrantPath witnesses/WEngineGrantPathAdminPair.cfg
                       invariant PROPERTY NoUnrightfulHold NODEADLOCK)
            engine_tlc(app_engine_tlc_grant_path_reseed EngineGrantPath witnesses/WEngineGrantPathReseed.cfg
                       invariant PROPERTY NoRevokeUndone NODEADLOCK)
            engine_tlc(app_engine_tlc_grant_path_cached EngineGrantPath witnesses/WEngineGrantPathCached.cfg
                       invariant PROPERTY NoUseAfterRevoke NODEADLOCK)
            engine_tlc(app_engine_tlc_grant_path_erase EngineGrantPath witnesses/WEngineGrantPathErase.cfg
                       invariant PROPERTY AtMostOnce NODEADLOCK)
            engine_tlc(app_engine_tlc_grant_path_toctou EngineGrantPath witnesses/WEngineGrantPathToctou.cfg
                       invariant PROPERTY NoStaleApply NODEADLOCK)
            engine_tlc(app_engine_tlc_grant_path_trace EngineGrantPathTrace EngineGrantPathTrace.cfg pass
                       WALK app_engine_grant_path_walk DATA EngineGrantPathTraceData SEED 1 STEPS 48)
            engine_tlc(app_engine_tlc_grant_path_trace_bad EngineGrantPathTrace EngineGrantPathTrace.cfg
                       invariant PROPERTY Matches
                       WALK app_engine_grant_path_walk DATA EngineGrantPathTraceData SEED 1 STEPS 48 FAULTY skip-revoke)
            # The house: its walk over the real House, pass and bus (three seeds), and what the spec must refuse.
            engine_tlc(app_engine_tlc_house EngineHouse EngineHouse.cfg pass NODEADLOCK)
            engine_tlc(app_engine_tlc_house_early EngineHouse witnesses/WEngineHouseEarly.cfg
                       invariant PROPERTY NeverLost NODEADLOCK)
            engine_tlc(app_engine_tlc_house_any_build EngineHouse witnesses/WEngineHouseAnyBuild.cfg
                       invariant PROPERTY ToldOnlyIfFixed NODEADLOCK)
            engine_tlc(app_engine_tlc_house_twice EngineHouse witnesses/WEngineHouseTwice.cfg
                       invariant PROPERTY TellOnce NODEADLOCK)
            engine_tlc(app_engine_tlc_house_quiet EngineHouse witnesses/WEngineHouseQuiet.cfg
                       temporal PROPERTY Told NODEADLOCK)
            foreach(seed 1 2 3)
                engine_tlc(app_engine_tlc_house_trace_${seed} EngineHouseTrace EngineHouseTrace.cfg pass
                           WALK app_engine_house_walk DATA EngineHouseTraceData SEED ${seed} STEPS 40)
            endforeach()
            foreach(fault early wrongbuild twice)
                engine_tlc(app_engine_tlc_house_trace_${fault} EngineHouseTrace EngineHouseTrace.cfg deadlock
                           WALK app_engine_house_walk DATA EngineHouseTraceData SEED 1 STEPS 40 FAULTY ${fault})
            endforeach()

            # Sessions closed and loaded (engine/session_life.cpp): an act cut short at any step and done again.
            engine_tlc(app_engine_tlc_session_life EngineSessionLife EngineSessionLife.cfg pass NODEADLOCK)
            engine_tlc(app_engine_tlc_session_life_bare EngineSessionLife witnesses/WEngineSessionLifeBare.cfg
                       invariant PROPERTY AlwaysOne NODEADLOCK)
            engine_tlc(app_engine_tlc_session_life_again EngineSessionLife witnesses/WEngineSessionLifeAgain.cfg
                       invariant PROPERTY OneFreshEach NODEADLOCK)
            engine_tlc(app_engine_tlc_session_life_silent EngineSessionLife witnesses/WEngineSessionLifeSilent.cfg
                       invariant PROPERTY NothingLost NODEADLOCK)
            engine_tlc(app_engine_tlc_session_life_drop EngineSessionLife witnesses/WEngineSessionLifeDrop.cfg
                       invariant PROPERTY NothingLost NODEADLOCK)
            engine_tlc(app_engine_tlc_session_life_twice EngineSessionLife witnesses/WEngineSessionLifeTwice.cfg
                       invariant PROPERTY OpenedOnce NODEADLOCK)
            engine_tlc(app_engine_tlc_session_life_once EngineSessionLife witnesses/WEngineSessionLifeOnce.cfg
                       invariant PROPERTY NothingStuck NODEADLOCK)
            engine_tlc(app_engine_tlc_session_life_early EngineSessionLife witnesses/WEngineSessionLifeEarly.cfg
                       invariant PROPERTY ShownIsOpen NODEADLOCK)
            engine_tlc(app_engine_tlc_session_life_asis EngineSessionLife witnesses/WEngineSessionLifeAsIs.cfg
                       invariant PROPERTY ArchivedIsStill NODEADLOCK)
            foreach(seed 1 2 3)
                engine_tlc(app_engine_tlc_session_life_trace_${seed} EngineSessionLifeTrace EngineSessionLifeTrace.cfg pass
                           WALK app_engine_session_life_walk DATA EngineSessionLifeTraceData SEED ${seed} STEPS 60)
            endforeach()
            engine_tlc(app_engine_tlc_session_life_trace_faulty EngineSessionLifeTrace EngineSessionLifeTrace.cfg deadlock
                       WALK app_engine_session_life_walk DATA EngineSessionLifeTraceData SEED 1 STEPS 60 FAULTY revive)

            engine_tlc(app_engine_tlc_async_jobs EngineAsyncJobs EngineAsyncJobs.cfg pass NODEADLOCK)
            engine_tlc(app_engine_tlc_async_double_reply EngineAsyncJobs witnesses/WEngineAsyncDoubleReply.cfg
                       invariant PROPERTY AtMostOneReplyPerRequest NODEADLOCK)
            engine_tlc(app_engine_tlc_async_group_alive EngineAsyncJobs witnesses/WEngineAsyncGroupLeftAlive.cfg
                       invariant PROPERTY NoGroupAliveWhenTerminal NODEADLOCK)
            engine_tlc(app_engine_tlc_async_reused_conn EngineAsyncJobs witnesses/WEngineAsyncReusedConnId.cfg
                       invariant PROPERTY NoReplyToWrongGeneration NODEADLOCK)
            # Queueing (row 3.9): 2 workers and 3 jobs, safety and the liveness of a queued job, and four reversed
            # witnesses: refusing at capacity, starting out of order, starting a cancelled queued job, never starting.
            engine_tlc(app_engine_tlc_async_queue EngineAsyncJobs EngineAsyncJobsQueue.cfg pass NODEADLOCK)
            engine_tlc(app_engine_tlc_async_refuse_at_capacity EngineAsyncJobs witnesses/WEngineAsyncRefuseAtCapacity.cfg
                       invariant PROPERTY NoCapacityRefusal NODEADLOCK)
            engine_tlc(app_engine_tlc_async_out_of_order EngineAsyncJobs witnesses/WEngineAsyncStartOutOfOrder.cfg
                       invariant PROPERTY StartsInSubmissionOrder NODEADLOCK)
            engine_tlc(app_engine_tlc_async_cancelled_queued_starts EngineAsyncJobs
                       witnesses/WEngineAsyncStartCancelledQueued.cfg invariant PROPERTY NoGroupAliveWhenTerminal NODEADLOCK)
            engine_tlc(app_engine_tlc_async_no_start_on_free EngineAsyncJobs witnesses/WEngineAsyncNoStartOnFree.cfg
                       temporal PROPERTY QueuedEventuallyLeaves NODEADLOCK)
            # The liveness of a queued job at 2 workers and 3 jobs (about 45 s of TLC): its name is outside the per-PR
            # async-jobs job's ^app_engine_tlc_async_ (a 2-minute limit), so the nightly v2-models job runs it.
            engine_tlc(app_engine_tlc_queue_live_async_jobs EngineAsyncJobs EngineAsyncJobsQueueLive.cfg pass NODEADLOCK)
            engine_tlc(app_engine_tlc_async_trace EngineAsyncJobsTrace EngineAsyncJobsTrace.cfg pass
                       WALK app_engine_async_jobs_walk DATA EngineAsyncJobsTraceData SEED 1 STEPS 48)
            engine_tlc(app_engine_tlc_async_trace_bad EngineAsyncJobsTrace EngineAsyncJobsTrace.cfg
                       invariant PROPERTY Matches
                       WALK app_engine_async_jobs_walk DATA EngineAsyncJobsTraceData SEED 1 STEPS 48 FAULTY double-reply)
            engine_tlc(app_engine_tlc_async_trace_deadlock EngineAsyncJobsTrace EngineAsyncJobsTrace.cfg
                       deadlock
                       WALK app_engine_async_jobs_walk DATA EngineAsyncJobsTraceData SEED 1 STEPS 48 FAULTY disabled-step)
            engine_tlc(app_engine_tlc_async_trace_queue_bad EngineAsyncJobsTrace EngineAsyncJobsTrace.cfg
                       invariant PROPERTY Matches
                       WALK app_engine_async_jobs_walk DATA EngineAsyncJobsTraceData SEED 1 STEPS 48 FAULTY queue-order)

            # The link between core's two children, ended and made again with neither exiting (pair_link.h).
            engine_tlc(app_engine_tlc_pair_link PairLink PairLink.cfg pass NODEADLOCK)
            engine_tlc(app_engine_tlc_pair_link_no_open PairLink witnesses/WPairLinkNoOpen.cfg invariant PROPERTY Took NODEADLOCK)
            engine_tlc(app_engine_tlc_pair_link_exits PairLink witnesses/WPairLinkExits.cfg temporal PROPERTY ComesBack NODEADLOCK)
            foreach(seed 1 2 3)
                engine_tlc(app_engine_tlc_pair_link_trace_${seed} PairLinkTrace PairLinkTrace.cfg pass
                           WALK app_engine_pair_link_walk DATA PairLinkTraceData SEED ${seed} STEPS 300)
            endforeach()
            engine_tlc(app_engine_tlc_pair_link_trace_bad PairLinkTrace PairLinkTrace.cfg deadlock
                       WALK app_engine_pair_link_walk DATA PairLinkTraceData SEED 1 STEPS 300 FAULTY keeps)
            # Renewing a Claude account's verified sign-in (claude_renewer.h), and its trace walk.
            engine_tlc(app_engine_tlc_claude_renewal ClaudeRenewal ClaudeRenewal.cfg pass NODEADLOCK)
            engine_tlc(app_engine_tlc_claude_renewal_send_first ClaudeRenewal witnesses/WClaudeRenewalSendFirst.cfg
                       invariant PROPERTY OneSendAfterUnknown NODEADLOCK)
            engine_tlc(app_engine_tlc_claude_renewal_third_send ClaudeRenewal witnesses/WClaudeRenewalThirdSend.cfg
                       invariant PROPERTY OneSendAfterUnknown NODEADLOCK)
            engine_tlc(app_engine_tlc_claude_renewal_retry_lost ClaudeRenewal witnesses/WClaudeRenewalRetryLost.cfg
                       invariant PROPERTY OneSendAfterUnknown NODEADLOCK)
            engine_tlc(app_engine_tlc_claude_renewal_refused_again ClaudeRenewal witnesses/WClaudeRenewalRefusedAgain.cfg
                       invariant PROPERTY OneSendAfterUnknown NODEADLOCK)
            engine_tlc(app_engine_tlc_claude_renewal_under_turn ClaudeRenewal witnesses/WClaudeRenewalUnderTurn.cfg
                       invariant PROPERTY NoWorkBroken NODEADLOCK)
            engine_tlc(app_engine_tlc_claude_renewal_use_before_save ClaudeRenewal witnesses/WClaudeRenewalUseBeforeSave.cfg
                       invariant PROPERTY StoredBeforeUse NODEADLOCK)
            engine_tlc(app_engine_tlc_claude_renewal_no_lock ClaudeRenewal witnesses/WClaudeRenewalNoLock.cfg
                       invariant PROPERTY RestIsLive NODEADLOCK)
            engine_tlc(app_engine_tlc_claude_renewal_journal_first ClaudeRenewal witnesses/WClaudeRenewalJournalFirst.cfg
                       invariant PROPERTY RestIsLive NODEADLOCK)
            foreach(seed 1 2 3)
                engine_tlc(app_engine_tlc_claude_renewal_trace_${seed} ClaudeRenewalTrace ClaudeRenewalTrace.cfg pass
                           WALK app_engine_claude_renewal_walk DATA ClaudeRenewalTraceData SEED ${seed} STEPS 400)
            endforeach()
            engine_tlc(app_engine_tlc_claude_renewal_trace_bad ClaudeRenewalTrace ClaudeRenewalTrace.cfg deadlock
                       WALK app_engine_claude_renewal_walk DATA ClaudeRenewalTraceData SEED 1 STEPS 400
                       FAULTY forget-journal)

            # When they are renewed and who waits (claude_renewals.h), and its trace walk.
            engine_tlc(app_engine_tlc_claude_renewals ClaudeRenewals ClaudeRenewals.cfg pass NODEADLOCK)
            engine_tlc(app_engine_tlc_claude_renewals_answer ClaudeRenewals ClaudeRenewalsAnswer.cfg pass NODEADLOCK)
            engine_tlc(app_engine_tlc_claude_renewals_hold_all ClaudeRenewals witnesses/WClaudeRenewalsHoldAll.cfg
                       temporal NODEADLOCK)
            engine_tlc(app_engine_tlc_claude_renewals_lost_catch ClaudeRenewals witnesses/WClaudeRenewalsLostCatch.cfg
                       invariant PROPERTY OwedIsKept NODEADLOCK)
            engine_tlc(app_engine_tlc_claude_renewals_drop_owed ClaudeRenewals witnesses/WClaudeRenewalsDropOwed.cfg
                       invariant PROPERTY OwedIsKept NODEADLOCK)
            engine_tlc(app_engine_tlc_claude_renewals_ask_early ClaudeRenewals witnesses/WClaudeRenewalsAskEarly.cfg
                       invariant PROPERTY NeverAskedEarly NODEADLOCK)
            engine_tlc(app_engine_tlc_claude_renewals_stale ClaudeRenewals witnesses/WClaudeRenewalsStale.cfg
                       invariant PROPERTY NeverAskedEarly NODEADLOCK)
            engine_tlc(app_engine_tlc_claude_renewals_look_out ClaudeRenewals witnesses/WClaudeRenewalsLookOut.cfg
                       invariant PROPERTY NeverByALook NODEADLOCK)
            engine_tlc(app_engine_tlc_claude_renewals_no_wait ClaudeRenewals witnesses/WClaudeRenewalsNoWait.cfg
                       invariant PROPERTY NeverOnAnEndingToken NODEADLOCK)
            foreach(seed 1 2 3)
                engine_tlc(app_engine_tlc_claude_renewals_trace_${seed} ClaudeRenewalsTrace ClaudeRenewalsTrace.cfg pass
                           WALK app_engine_claude_renewals_walk DATA ClaudeRenewalsTraceData SEED ${seed} STEPS 600)
            endforeach()
            engine_tlc(app_engine_tlc_claude_renewals_trace_bad ClaudeRenewalsTrace ClaudeRenewalsTrace.cfg
                       invariant PROPERTY Matches
                       WALK app_engine_claude_renewals_walk DATA ClaudeRenewalsTraceData SEED 1 STEPS 600
                       FAULTY forget-refusal)

            # Who asks what an account has used and who is answered (claude_usage.h), and its trace walk.
            engine_tlc(app_engine_tlc_usage_asks UsageAsks UsageAsks.cfg pass NODEADLOCK)
            engine_tlc(app_engine_tlc_usage_asks_waits UsageAsks witnesses/WUsageAsksWaits.cfg
                       invariant PROPERTY ShownAtOnce NODEADLOCK)
            engine_tlc(app_engine_tlc_usage_asks_second UsageAsks witnesses/WUsageAsksSecond.cfg
                       invariant PROPERTY OneCard NODEADLOCK)
            engine_tlc(app_engine_tlc_usage_asks_moved UsageAsks witnesses/WUsageAsksMoved.cfg
                       invariant PROPERTY RightCard NODEADLOCK)
            engine_tlc(app_engine_tlc_usage_asks_loses UsageAsks witnesses/WUsageAsksLoses.cfg
                       invariant PROPERTY NobodyLost NODEADLOCK)
            engine_tlc(app_engine_tlc_usage_asks_forgets UsageAsks witnesses/WUsageAsksForgets.cfg
                       invariant PROPERTY NobodyForgotten NODEADLOCK)
            engine_tlc(app_engine_tlc_usage_asks_often UsageAsks witnesses/WUsageAsksOften.cfg
                       invariant PROPERTY OneInFiveMinutes NODEADLOCK)
            engine_tlc(app_engine_tlc_usage_asks_timer UsageAsks witnesses/WUsageAsksTimer.cfg
                       invariant PROPERTY OnlyWhenAsked NODEADLOCK)
            foreach(seed 1 2 3)
                engine_tlc(app_engine_tlc_usage_asks_trace_${seed} UsageAsksTrace UsageAsksTrace.cfg pass
                           WALK app_engine_usage_asks_walk DATA UsageAsksTraceData SEED ${seed} STEPS 600)
            endforeach()
            engine_tlc(app_engine_tlc_usage_asks_trace_bad UsageAsksTrace UsageAsksTrace.cfg deadlock
                       WALK app_engine_usage_asks_walk DATA UsageAsksTraceData SEED 1 STEPS 600 FAULTY waits)
            engine_tlc(app_engine_tlc_usage_asks_trace_moved UsageAsksTrace UsageAsksTrace.cfg deadlock
                       WALK app_engine_usage_asks_walk DATA UsageAsksTraceData SEED 1 STEPS 600 FAULTY moved)

            # What an account's sessions do meanwhile (app/drivers/sign_in.cpp under the book), and its trace walk.
            engine_tlc(app_engine_tlc_claude_login_wait ClaudeLoginWait ClaudeLoginWait.cfg pass NODEADLOCK)
            engine_tlc(app_engine_tlc_claude_login_wait_open ClaudeLoginWait witnesses/WClaudeLoginWaitOpenWhileOut.cfg
                       invariant PROPERTY NeverWhileOut NODEADLOCK)
            engine_tlc(app_engine_tlc_claude_login_wait_hold_all ClaudeLoginWait witnesses/WClaudeLoginWaitHoldAll.cfg
                       invariant PROPERTY OthersGoOn NODEADLOCK)
            engine_tlc(app_engine_tlc_claude_login_wait_no_answer ClaudeLoginWait witnesses/WClaudeLoginWaitNoAnswer.cfg
                       invariant PROPERTY NothingLeft NODEADLOCK)
            engine_tlc(app_engine_tlc_claude_login_wait_in_order ClaudeLoginWait witnesses/WClaudeLoginWaitInOrder.cfg
                       invariant PROPERTY PersonGoes NODEADLOCK)
            engine_tlc(app_engine_tlc_claude_login_wait_newest ClaudeLoginWait witnesses/WClaudeLoginWaitNewestFirst.cfg
                       invariant PROPERTY TheirOrder NODEADLOCK)
            engine_tlc(app_engine_tlc_claude_login_wait_forget ClaudeLoginWait witnesses/WClaudeLoginWaitForgetStart.cfg
                       invariant PROPERTY NothingLeft NODEADLOCK)
            foreach(seed 1 2 3)
                engine_tlc(app_engine_tlc_claude_login_wait_trace_${seed} ClaudeLoginWaitTrace ClaudeLoginWaitTrace.cfg pass
                           WALK app_engine_claude_login_wait_walk DATA ClaudeLoginWaitTraceData SEED ${seed} STEPS 600)
            endforeach()
            engine_tlc(app_engine_tlc_claude_login_wait_trace_bad ClaudeLoginWaitTrace ClaudeLoginWaitTrace.cfg
                       invariant PROPERTY Matches
                       WALK app_engine_claude_login_wait_walk DATA ClaudeLoginWaitTraceData SEED 1 STEPS 600
                       FAULTY forget-queue)

            # Which jobs that hold a descriptor run and which wait (descriptor_slots.h), and its trace walk.
            engine_tlc(app_engine_tlc_descriptor_slots DescriptorSlots DescriptorSlots.cfg pass NODEADLOCK)
            engine_tlc(app_engine_tlc_descriptor_slots_over DescriptorSlots witnesses/WDescriptorSlotsOverSlots.cfg
                       invariant PROPERTY WithinSlots NODEADLOCK)
            engine_tlc(app_engine_tlc_descriptor_slots_lost DescriptorSlots witnesses/WDescriptorSlotsLostSlot.cfg
                       invariant PROPERTY WaitsOnlyWhenFull NODEADLOCK)
            engine_tlc(app_engine_tlc_descriptor_slots_in_order DescriptorSlots witnesses/WDescriptorSlotsInOrderOnly.cfg
                       action PROPERTY TakesTurns NODEADLOCK)
            foreach(seed 1 2 3)
                engine_tlc(app_engine_tlc_descriptor_slots_trace_${seed} DescriptorSlotsTrace DescriptorSlotsTrace.cfg pass
                           WALK app_engine_descriptor_slots_walk DATA DescriptorSlotsTraceData SEED ${seed} STEPS 100)
            endforeach()
            engine_tlc(app_engine_tlc_descriptor_slots_trace_bad DescriptorSlotsTrace DescriptorSlotsTrace.cfg
                       invariant PROPERTY Matches
                       WALK app_engine_descriptor_slots_walk DATA DescriptorSlotsTraceData SEED 1 STEPS 100 FAULTY stuck)

            # What the server holds of each AI's account and proof, and the attention marks it owes the store.
            engine_tlc(app_engine_tlc_ai_facts EngineAiFacts EngineAiFacts.cfg pass NODEADLOCK)
            engine_tlc(app_engine_tlc_ai_facts_keep_proof EngineAiFacts witnesses/WEngineAiFactsKeepProof.cfg
                       invariant PROPERTY ReadyIsProven NODEADLOCK)
            engine_tlc(app_engine_tlc_ai_facts_hold_counts EngineAiFacts witnesses/WEngineAiFactsHoldCounts.cfg
                       invariant PROPERTY WorksIsSignedIn NODEADLOCK)
            engine_tlc(app_engine_tlc_ai_facts_lift_clears EngineAiFacts witnesses/WEngineAiFactsLiftClears.cfg
                       invariant PROPERTY WorksIsSignedIn NODEADLOCK)
            engine_tlc(app_engine_tlc_ai_facts_start_proves EngineAiFacts witnesses/WEngineAiFactsStartProves.cfg
                       invariant PROPERTY ReadyIsProven NODEADLOCK)
            engine_tlc(app_engine_tlc_attention_facts EngineAttentionFacts EngineAttentionFacts.cfg pass NODEADLOCK)
            engine_tlc(app_engine_tlc_attention_facts_forget EngineAttentionFacts witnesses/WEngineAttentionForget.cfg
                       invariant PROPERTY NothingForgotten NODEADLOCK)
            engine_tlc(app_engine_tlc_attention_facts_down EngineAttentionFacts witnesses/WEngineAttentionDown.cfg
                       invariant PROPERTY DownIsNoFinish NODEADLOCK)
            # What friends read of a session's driver: a turn that stopped answering, and the drivers started to recover one.
            engine_tlc(app_engine_tlc_friend_facts EngineFriendFacts EngineFriendFacts.cfg pass NODEADLOCK)
            engine_tlc(app_engine_tlc_friend_facts_deaf EngineFriendFacts witnesses/WEngineFriendFactsDeaf.cfg
                       invariant PROPERTY StallTruthful NODEADLOCK)
            engine_tlc(app_engine_tlc_friend_facts_any_start EngineFriendFacts witnesses/WEngineFriendFactsAnyStart.cfg
                       invariant PROPERTY RestartsAreRecoveries NODEADLOCK)
            engine_tlc(app_engine_tlc_friend_facts_trace_bad EngineFriendFactsTrace EngineFriendFactsTrace.cfg
                       invariant PROPERTY Matches
                       WALK app_engine_friend_facts_walk DATA EngineFriendFactsTraceData SEED 1 STEPS 200 FAULTY deaf)
            foreach(seed 1 2 3)
                engine_tlc(app_engine_tlc_friend_facts_trace_${seed} EngineFriendFactsTrace EngineFriendFactsTrace.cfg pass
                           WALK app_engine_friend_facts_walk DATA EngineFriendFactsTraceData SEED ${seed} STEPS 200)
                engine_tlc(app_engine_tlc_ai_facts_trace_${seed} EngineAiFactsTrace EngineAiFactsTrace.cfg pass
                           WALK app_engine_ai_facts_walk DATA EngineAiFactsTraceData SEED ${seed} STEPS 200)
                engine_tlc(app_engine_tlc_attention_facts_trace_${seed} EngineAttentionFactsTrace
                           EngineAttentionFactsTrace.cfg pass
                           WALK app_engine_attention_facts_walk DATA EngineAttentionFactsTraceData SEED ${seed} STEPS 300)
            endforeach()
            engine_tlc(app_engine_tlc_ai_facts_trace_bad EngineAiFactsTrace EngineAiFactsTrace.cfg
                       invariant PROPERTY Matches
                       WALK app_engine_ai_facts_walk DATA EngineAiFactsTraceData SEED 1 STEPS 200 FAULTY proof)
            engine_tlc(app_engine_tlc_attention_facts_trace_bad EngineAttentionFactsTrace EngineAttentionFactsTrace.cfg
                       invariant PROPERTY Matches
                       WALK app_engine_attention_facts_walk DATA EngineAttentionFactsTraceData SEED 1 STEPS 300 FAULTY forget)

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
            engine_tlc(app_engine_tlc_window_keys EngineWindowKeys EngineWindowKeys.cfg pass NODEADLOCK)
            engine_tlc(app_engine_tlc_window_keys_order EngineWindowKeys witnesses/WEngineWindowKeysOrder.cfg
                       invariant PROPERTY NothingUnder NODEADLOCK)
            engine_tlc(app_engine_tlc_window_keys_release EngineWindowKeys witnesses/WEngineWindowKeysRelease.cfg
                       invariant PROPERTY OneOwner NODEADLOCK)
            engine_tlc(app_engine_tlc_window_keys_text EngineWindowKeys witnesses/WEngineWindowKeysText.cfg
                       invariant PROPERTY SecretIsItsField NODEADLOCK)
            engine_tlc(app_engine_tlc_window_keys_compose EngineWindowKeys witnesses/WEngineWindowKeysCompose.cfg
                       invariant PROPERTY OneOwner NODEADLOCK)
            engine_tlc(app_engine_tlc_window_keys_trace_bad EngineWindowKeysTrace EngineWindowKeysTrace.cfg
                       invariant PROPERTY Matches
                       WALK app_engine_window_keys_walk DATA EngineWindowKeysTraceData SEED 1 STEPS 20 FAULTY holder)
            # The vault's pages on the window's card (engine/window_secret_card.cpp).
            engine_tlc(app_engine_tlc_vault_card VaultCard VaultCard.cfg pass NODEADLOCK)
            engine_tlc(app_engine_tlc_vault_card_unseen VaultCard witnesses/WVaultCardUnseen.cfg
                       invariant PROPERTY NeverUnseen NODEADLOCK)
            engine_tlc(app_engine_tlc_vault_card_over VaultCard witnesses/WVaultCardOver.cfg
                       invariant PROPERTY OneCard NODEADLOCK)
            engine_tlc(app_engine_tlc_vault_card_not_held VaultCard witnesses/WVaultCardNotHeld.cfg
                       invariant PROPERTY SavingIsHeld NODEADLOCK)
            foreach(seed 1 2 3)
                engine_tlc(app_engine_tlc_vault_card_trace_${seed} VaultCardTrace VaultCardTrace.cfg pass
                           WALK app_engine_vault_card_walk DATA VaultCardTraceData SEED ${seed} STEPS 600)
            endforeach()
            engine_tlc(app_engine_tlc_vault_card_trace_bad VaultCardTrace VaultCardTrace.cfg
                       invariant PROPERTY Matches
                       WALK app_engine_vault_card_walk DATA VaultCardTraceData SEED 1 STEPS 20 FAULTY value)
            engine_tlc(app_engine_tlc_window_host EngineWindowHost EngineWindowHost.cfg pass NODEADLOCK)
            engine_tlc(app_engine_tlc_window_host_calls EngineWindowHost witnesses/WEngineWindowHostAlwaysCalls.cfg
                       invariant PROPERTY StillIsFree NODEADLOCK)
            engine_tlc(app_engine_tlc_window_host_locked EngineWindowHost witnesses/WEngineWindowHostLockedFallback.cfg
                       invariant PROPERTY LockedNamesNothing NODEADLOCK)
            engine_tlc(app_engine_tlc_window_host_silent EngineWindowHost witnesses/WEngineWindowHostSilent.cfg
                       invariant PROPERTY SaysWhenItIsOld NODEADLOCK)
            engine_tlc(app_engine_tlc_window_still EngineWindowStill EngineWindowStill.cfg pass NODEADLOCK)
            engine_tlc(app_engine_tlc_window_still_input EngineWindowStill witnesses/WEngineWindowStillInput.cfg
                       invariant PROPERTY NeverStale NODEADLOCK)
            engine_tlc(app_engine_tlc_window_still_legacy EngineWindowStill witnesses/WEngineWindowStillLegacy.cfg
                       invariant PROPERTY NeverStale NODEADLOCK)
            engine_tlc(app_engine_tlc_window_still_animation EngineWindowStill witnesses/WEngineWindowStillAnimation.cfg
                       invariant PROPERTY NeverStale NODEADLOCK)
            engine_tlc(app_engine_tlc_window_still_last_step EngineWindowStill witnesses/WEngineWindowStillLastStep.cfg
                       invariant PROPERTY NeverStale NODEADLOCK)
            engine_tlc(app_engine_tlc_window_still_always EngineWindowStill witnesses/WEngineWindowStillAlways.cfg
                       invariant PROPERTY StillDrawsNothing NODEADLOCK)
            engine_tlc(app_engine_tlc_window_still_trace_bad EngineWindowStillTrace EngineWindowStillTrace.cfg
                       invariant PROPERTY Matches
                       WALK app_engine_window_still_walk DATA EngineWindowStillTraceData SEED 1 STEPS 20 FAULTY drawn)
            engine_tlc(app_engine_tlc_tab_order EngineTabOrder EngineTabOrder.cfg pass NODEADLOCK)
            engine_tlc(app_engine_tlc_tab_order_ignored EngineTabOrder witnesses/WEngineTabOrderIgnored.cfg
                       invariant PROPERTY FirstRoster NODEADLOCK)
            engine_tlc(app_engine_tlc_tab_order_roster EngineTabOrder witnesses/WEngineTabOrderRosterSaves.cfg
                       invariant PROPERTY KeepsTheMove NODEADLOCK)
            foreach(seed 1 2 3)
                engine_tlc(app_engine_tlc_tab_order_trace_${seed} EngineTabOrderTrace EngineTabOrderTrace.cfg pass NODEADLOCK
                           WALK app_engine_tab_order_walk DATA EngineTabOrderTraceData SEED ${seed} STEPS 200)
            endforeach()
            engine_tlc(app_engine_tlc_tab_order_trace_bad EngineTabOrderTrace EngineTabOrderTrace.cfg
                       invariant PROPERTY Matches NODEADLOCK
                       WALK app_engine_tab_order_walk DATA EngineTabOrderTraceData SEED 1 STEPS 20 FAULTY unread)
            engine_tlc(app_engine_tlc_window_host_unseen_card EngineWindowHost witnesses/WEngineWindowHostUnseenCard.cfg
                       invariant PROPERTY NoUnseenCard NODEADLOCK)
            engine_tlc(app_engine_tlc_window_kept_key EngineWindowKeptKey EngineWindowKeptKey.cfg pass NODEADLOCK)
            engine_tlc(app_engine_tlc_window_kept_key_any_text EngineWindowKeptKey witnesses/WEngineWindowKeptKeyAnyText.cfg
                       invariant PROPERTY NothingElseIsLost NODEADLOCK)
            engine_tlc(app_engine_tlc_window_kept_key_repeats EngineWindowKeptKey witnesses/WEngineWindowKeptKeyRepeats.cfg
                       invariant PROPERTY ButtonTypesNothing NODEADLOCK)
            engine_tlc(app_engine_tlc_window_kept_key_trace_bad EngineWindowKeptKeyTrace EngineWindowKeptKeyTrace.cfg
                       invariant PROPERTY Matches
                       WALK app_engine_window_kept_key_walk DATA EngineWindowKeptKeyTraceData SEED 1 STEPS 20 FAULTY held)
            engine_tlc(app_engine_tlc_kept_dashboard EngineKeptDashboard EngineKeptDashboard.cfg pass NODEADLOCK)
            foreach(bug Early Overwrite Update)
                engine_tlc(app_engine_tlc_kept_dashboard_${bug} EngineKeptDashboard witnesses/WEngineKeptDashboard${bug}.cfg
                           invariant PROPERTY Waited NODEADLOCK)
            endforeach()
            foreach(seed 1 2 3)
                engine_tlc(app_engine_tlc_kept_dashboard_trace_${seed} EngineKeptDashboardTrace EngineKeptDashboardTrace.cfg pass
                           NODEADLOCK WALK app_engine_kept_dashboard_walk DATA EngineKeptDashboardTraceData SEED ${seed} STEPS 300)
            endforeach()
            engine_tlc(app_engine_tlc_kept_dashboard_trace_bad EngineKeptDashboardTrace EngineKeptDashboardTrace.cfg
                       invariant PROPERTY Matches NODEADLOCK
                       WALK app_engine_kept_dashboard_walk DATA EngineKeptDashboardTraceData SEED 1 STEPS 100 FAULTY unread)
            engine_tlc(app_engine_tlc_tab_layout EngineTabLayout EngineTabLayout.cfg pass NODEADLOCK)
            engine_tlc(app_engine_tlc_tab_layout_close_forgets EngineTabLayout witnesses/WEngineTabLayoutCloseForgets.cfg
                       invariant PROPERTY PlacesStand NODEADLOCK)
            engine_tlc(app_engine_tlc_tab_layout_passing EngineTabLayout witnesses/WEngineTabLayoutPassing.cfg
                       invariant PROPERTY OfThisLaunch NODEADLOCK)
            foreach(seed 1 2 3)
                engine_tlc(app_engine_tlc_tab_layout_trace_${seed} EngineTabLayoutTrace EngineTabLayoutTrace.cfg pass NODEADLOCK
                           WALK app_engine_tab_layout_walk DATA EngineTabLayoutTraceData SEED ${seed} STEPS 200)
            endforeach()
            engine_tlc(app_engine_tlc_tab_layout_trace_bad EngineTabLayoutTrace EngineTabLayoutTrace.cfg
                       invariant PROPERTY Matches NODEADLOCK
                       WALK app_engine_tab_layout_walk DATA EngineTabLayoutTraceData SEED 1 STEPS 60 FAULTY unread)
            # One window after another on the server's connection (app/engine/window_link.h).
            engine_tlc(app_engine_tlc_window_link EngineWindowLink EngineWindowLink.cfg pass NODEADLOCK)
            engine_tlc(app_engine_tlc_window_link_flag EngineWindowLink witnesses/WEngineWindowLinkFlag.cfg
                       invariant PROPERTY OnlyItsOwn NODEADLOCK)
            foreach(seed 1 2 3)
                engine_tlc(app_engine_tlc_window_link_trace_${seed} EngineWindowLinkTrace EngineWindowLinkTrace.cfg pass
                           WALK app_engine_window_link_walk DATA EngineWindowLinkTraceData SEED ${seed} STEPS 1000)
            endforeach()
            engine_tlc(app_engine_tlc_window_link_trace_bad EngineWindowLinkTrace EngineWindowLinkTrace.cfg
                       invariant PROPERTY Matches
                       WALK app_engine_window_link_walk DATA EngineWindowLinkTraceData SEED 1 STEPS 1000 FAULTY flag)
            # Which of the application's processes run (app/engine/app_keeper.h).
            engine_tlc(app_engine_tlc_app_keeper EngineAppKeeper EngineAppKeeper.cfg pass NODEADLOCK)
            engine_tlc(app_engine_tlc_app_keeper_server_first EngineAppKeeper witnesses/WEngineAppKeeperServerFirst.cfg
                       invariant PROPERTY ServerGoesLast NODEADLOCK)
            engine_tlc(app_engine_tlc_app_keeper_link_kept EngineAppKeeper witnesses/WEngineAppKeeperLinkKept.cfg
                       invariant PROPERTY OneLink NODEADLOCK)
            engine_tlc(app_engine_tlc_app_keeper_refusal EngineAppKeeper witnesses/WEngineAppKeeperRefusal.cfg
                       action PROPERTY RefusalKeepsWindow NODEADLOCK)
            foreach(seed 1 2 3 4)
                engine_tlc(app_engine_tlc_app_keeper_trace_${seed} EngineAppKeeperTrace EngineAppKeeperTrace.cfg pass
                           WALK app_engine_app_keeper_walk DATA EngineAppKeeperTraceData SEED ${seed} STEPS 5000)
            endforeach()
            engine_tlc(app_engine_tlc_app_keeper_trace_bad EngineAppKeeperTrace EngineAppKeeperTrace.cfg
                       invariant PROPERTY Matches
                       WALK app_engine_app_keeper_walk DATA EngineAppKeeperTraceData SEED 1 STEPS 1500 FAULTY serverfirst)
            engine_tlc(app_engine_tlc_window_press EngineWindowPress EngineWindowPress.cfg pass NODEADLOCK)
            engine_tlc(app_engine_tlc_window_press_cancel EngineWindowPress witnesses/WEngineWindowPressCancelForgets.cfg
                       invariant PROPERTY HeldWhereItBegan NODEADLOCK)
            engine_tlc(app_engine_tlc_window_press_drag EngineWindowPress witnesses/WEngineWindowPressPageDragToKit.cfg
                       invariant PROPERTY NoHoverUnderAPageDrag NODEADLOCK)
            engine_tlc(app_engine_tlc_window_press_give EngineWindowPress witnesses/WEngineWindowPressGiveTakesPage.cfg
                       invariant PROPERTY HeldWhereItBegan NODEADLOCK)
            engine_tlc(app_engine_tlc_window_press_trace_bad EngineWindowPressTrace EngineWindowPressTrace.cfg
                       invariant PROPERTY Matches
                       WALK app_engine_window_press_walk DATA EngineWindowPressTraceData SEED 1 STEPS 20 FAULTY hover)
            foreach(seed 1 2 3 4)
                engine_tlc(app_engine_tlc_window_kept_key_trace_${seed} EngineWindowKeptKeyTrace EngineWindowKeptKeyTrace.cfg pass
                           WALK app_engine_window_kept_key_walk DATA EngineWindowKeptKeyTraceData SEED ${seed} STEPS 300)
                engine_tlc(app_engine_tlc_window_press_trace_${seed} EngineWindowPressTrace EngineWindowPressTrace.cfg pass
                           WALK app_engine_window_press_walk DATA EngineWindowPressTraceData SEED ${seed} STEPS 300)
                engine_tlc(app_engine_tlc_window_keys_trace_${seed} EngineWindowKeysTrace EngineWindowKeysTrace.cfg pass
                           WALK app_engine_window_keys_walk DATA EngineWindowKeysTraceData SEED ${seed} STEPS 300)
                engine_tlc(app_engine_tlc_window_still_trace_${seed} EngineWindowStillTrace EngineWindowStillTrace.cfg pass
                           WALK app_engine_window_still_walk DATA EngineWindowStillTraceData SEED ${seed} STEPS 300)
                engine_tlc(app_engine_tlc_window_host_trace_${seed} EngineWindowHostTrace EngineWindowHostTrace.cfg pass
                           WALK app_engine_window_host_walk DATA EngineWindowHostTraceData SEED ${seed} STEPS 200)
            endforeach()
            engine_tlc(app_engine_tlc_window_host_trace_bad EngineWindowHostTrace EngineWindowHostTrace.cfg
                       invariant PROPERTY Matches
                       WALK app_engine_window_host_walk DATA EngineWindowHostTraceData SEED 1 STEPS 20 FAULTY calls)
            engine_tlc(app_engine_tlc_walled_runner WalledRunner WalledRunner.cfg pass NODEADLOCK)
            engine_tlc(app_engine_tlc_walled_runner_reap WalledRunner witnesses/WWalledRunnerReapBeforeSweep.cfg
                       invariant PROPERTY NoReapWhileGroupAlive NODEADLOCK)
            engine_tlc(app_engine_tlc_walled_runner_stream WalledRunner witnesses/WWalledRunnerRetiredStreamLeak.cfg
                       invariant PROPERTY NoStreamAfterRetire NODEADLOCK)
            engine_tlc(app_engine_tlc_walled_runner_window WalledRunner witnesses/WWalledRunnerSpawnWindowLeak.cfg
                       invariant PROPERTY NoCompletionWithLiveGroup NODEADLOCK)
            engine_tlc(app_engine_tlc_walled_runner_broker_early WalledRunner witnesses/WWalledRunnerBrokerScratchEarly.cfg
                       invariant PROPERTY ScratchOutlivesProgram NODEADLOCK)
            engine_tlc(app_engine_tlc_walled_runner_broker_leak WalledRunner witnesses/WWalledRunnerBrokerScratchLeak.cfg
                       invariant PROPERTY NoScratchLeak NODEADLOCK)
            engine_tlc(app_engine_tlc_walled_runner_broker_roots WalledRunner witnesses/WWalledRunnerBrokerSeatRoots.cfg
                       invariant PROPERTY BrokerRunsGetNoSeatRoots NODEADLOCK)
            engine_tlc(app_engine_tlc_walled_runner_trace WalledRunnerTrace WalledRunnerTrace.cfg pass
                       WALK app_walled_runner_walk DATA WalledRunnerTraceData SEED 1 STEPS 32)
            engine_tlc(app_engine_tlc_walled_runner_trace_bad WalledRunnerTrace WalledRunnerTrace.cfg
                       invariant PROPERTY Matches
                       WALK app_walled_runner_walk DATA WalledRunnerTraceData SEED 1 STEPS 32 FAULTY double-reply)
            engine_tlc(app_engine_tlc_walled_runner_trace_deadlock WalledRunnerTrace WalledRunnerTrace.cfg
                       deadlock
                       WALK app_walled_runner_walk DATA WalledRunnerTraceData SEED 1 STEPS 32 FAULTY disabled-step)

            # What one script call leaves behind when it is cut (app/engine/script_commit.h).
            engine_tlc(app_engine_tlc_script_commit ScriptCommit ScriptCommit.cfg pass NODEADLOCK)
            engine_tlc(app_engine_tlc_script_commit_deal ScriptCommit witnesses/WScriptCommitDealDirect.cfg
                       invariant PROPERTY NothingLost NODEADLOCK)
            engine_tlc(app_engine_tlc_script_commit_done ScriptCommit witnesses/WScriptCommitDoneDirect.cfg
                       invariant PROPERTY NothingLost NODEADLOCK)
            engine_tlc(app_engine_tlc_script_commit_send ScriptCommit witnesses/WScriptCommitSendEarly.cfg
                       invariant PROPERTY OnlyAfterCommit NODEADLOCK)
            engine_tlc(app_engine_tlc_script_commit_erase ScriptCommit witnesses/WScriptCommitEraseEarly.cfg
                       invariant PROPERTY NothingLost NODEADLOCK)
            engine_tlc(app_engine_tlc_script_commit_noid ScriptCommit witnesses/WScriptCommitNoId.cfg
                       invariant PROPERTY NothingTwice NODEADLOCK)
            engine_tlc(app_engine_tlc_script_commit_forget ScriptCommit witnesses/WScriptCommitForgetEarly.cfg
                       invariant PROPERTY NothingTwice NODEADLOCK)
            engine_tlc(app_engine_tlc_script_commit_trace ScriptCommitTrace ScriptCommitTrace.cfg pass
                       WALK app_script_commit_walk DATA ScriptCommitTraceData SEED 1 STEPS 200)
            engine_tlc(app_engine_tlc_script_commit_trace_bad ScriptCommitTrace ScriptCommitTrace.cfg
                       invariant PROPERTY Matches
                       WALK app_script_commit_walk DATA ScriptCommitTraceData SEED 1 STEPS 200 FAULTY no-id)
            engine_tlc(app_engine_tlc_script_commit_trace_deadlock ScriptCommitTrace ScriptCommitTrace.cfg
                       deadlock
                       WALK app_script_commit_walk DATA ScriptCommitTraceData SEED 1 STEPS 200 FAULTY disabled-step)
            # project_shell's calls (ProjectShell): the model with its liveness, four reversed witnesses, the walk over
            # the real objects at three seeds, and its two reversed walks.
            engine_tlc(app_engine_tlc_project_shell EngineProjectShell EngineProjectShell.cfg pass NODEADLOCK)
            foreach(w IN ITEMS "GroupOnly NothingLeft" "AnswerAfterClose NoAnswerAfterClose"
                               "StartWhileStopped NoneRunsStopped" "NeverUnlisted ListedIsOwed")
                string(REPLACE " " ";" w "${w}")
                list(GET w 0 fault)
                list(GET w 1 broken)
                engine_tlc(app_engine_tlc_project_shell_${fault} EngineProjectShell
                           witnesses/WEngineProjectShell${fault}.cfg invariant PROPERTY ${broken} NODEADLOCK)
            endforeach()
            foreach(seed IN ITEMS 1 2 3)
                engine_tlc(app_engine_tlc_project_shell_trace_${seed} EngineProjectShellTrace EngineProjectShellTrace.cfg
                           pass WALK app_engine_project_shell_walk DATA EngineProjectShellTraceData SEED ${seed} STEPS 150)
            endforeach()
            # The connections of walled AIs' git (GitGateway, GitGrant): the model with its liveness, four reversed
            # witnesses, the walk over real connections at three seeds, and its two reversed walks.
            engine_tlc(app_engine_tlc_git_gateway EngineGitGateway EngineGitGateway.cfg pass NODEADLOCK)
            foreach(w IN ITEMS "Stranger OnlyTheNamedRun" "NoWidth AtMostItsWidth" "LateWord OneVoice" "StopLeaves NoneRunsStopped")
                string(REPLACE " " ";" w "${w}")
                list(GET w 0 fault)
                list(GET w 1 broken)
                engine_tlc(app_engine_tlc_git_gateway_${fault} EngineGitGateway
                           witnesses/WEngineGitGateway${fault}.cfg invariant PROPERTY ${broken} NODEADLOCK)
            endforeach()
            foreach(seed IN ITEMS 1 2 3)
                engine_tlc(app_engine_tlc_git_gateway_trace_${seed} EngineGitGatewayTrace EngineGitGatewayTrace.cfg pass
                           WALK app_engine_git_gateway_walk DATA EngineGitGatewayTraceData SEED ${seed} STEPS 120)
            endforeach()
            engine_tlc(app_engine_tlc_git_gateway_trace_said EngineGitGatewayTrace EngineGitGatewayTrace.cfg
                       invariant PROPERTY Matches
                       WALK app_engine_git_gateway_walk DATA EngineGitGatewayTraceData SEED 1 STEPS 120 FAULTY said)
            engine_tlc(app_engine_tlc_git_gateway_trace_step EngineGitGatewayTrace EngineGitGatewayTrace.cfg deadlock
                       WALK app_engine_git_gateway_walk DATA EngineGitGatewayTraceData SEED 1 STEPS 60 FAULTY step)
            # The protected paths of a project several commands run in (ProtectedProject).
            engine_tlc(app_engine_tlc_protected_paths EngineProtectedPaths EngineProtectedPaths.cfg pass NODEADLOCK)
            engine_tlc(app_engine_tlc_protected_paths_own_before EngineProtectedPaths
                       witnesses/WEngineProtectedPathsOwnBefore.cfg invariant PROPERTY PutBack NODEADLOCK)
            engine_tlc(app_engine_tlc_protected_paths_trace EngineProtectedPathsTrace EngineProtectedPathsTrace.cfg pass
                       WALK app_engine_protected_paths_walk DATA EngineProtectedPathsTraceData SEED 1 STEPS 200)
            engine_tlc(app_engine_tlc_protected_paths_trace_left EngineProtectedPathsTrace EngineProtectedPathsTrace.cfg
                       invariant PROPERTY Matches
                       WALK app_engine_protected_paths_walk DATA EngineProtectedPathsTraceData SEED 1 STEPS 60 FAULTY left)
            engine_tlc(app_engine_tlc_project_shell_trace_answer EngineProjectShellTrace EngineProjectShellTrace.cfg
                       invariant PROPERTY Matches
                       WALK app_engine_project_shell_walk DATA EngineProjectShellTraceData SEED 1 STEPS 60 FAULTY answer)
            engine_tlc(app_engine_tlc_project_shell_trace_step EngineProjectShellTrace EngineProjectShellTrace.cfg
                       deadlock
                       WALK app_engine_project_shell_walk DATA EngineProjectShellTraceData SEED 1 STEPS 60 FAULTY step)

            # Row 1.16 part 2b: CommittedDefinitionLoader (app/engine/committed_definition.h).
            engine_tlc(app_engine_tlc_committed_start StartDefinition StartDefinition.cfg pass NODEADLOCK)
            engine_tlc(app_engine_tlc_committed_start_late StartDefinition witnesses/WStartDefinitionLateLands.cfg
                       invariant PROPERTY OneReadPerStart NODEADLOCK)
            engine_tlc(app_engine_tlc_committed_start_refused StartDefinition witnesses/WStartDefinitionRefusedStarts.cfg
                       invariant PROPERTY OneReadPerStart NODEADLOCK)
            engine_tlc(app_engine_tlc_committed_start_stopped StartDefinition witnesses/WStartDefinitionStopEndsRead.cfg
                       invariant PROPERTY StopEndsNoRead NODEADLOCK)
            engine_tlc(app_engine_tlc_committed_start_handover StartDefinition
                       witnesses/WStartDefinitionHandoverForgets.cfg invariant PROPERTY ToldFirst NODEADLOCK)
            engine_tlc(app_engine_tlc_committed_start_reopen StartDefinition witnesses/WStartDefinitionReopenForgets.cfg
                       invariant PROPERTY NoneStranded NODEADLOCK)
            foreach(start_seed 1 2 3)
                engine_tlc(app_engine_tlc_committed_start_trace_${start_seed} StartDefinitionTrace StartDefinitionTrace.cfg pass
                           WALK app_start_definition_walk DATA StartDefinitionTraceData SEED ${start_seed} STEPS 300)
            endforeach()
            engine_tlc(app_engine_tlc_committed_start_trace_cancelled_reopen StartDefinitionTrace StartDefinitionTrace.cfg pass
                       WALK app_start_definition_walk DATA StartDefinitionTraceData SEED 0 STEPS 8)
            engine_tlc(app_engine_tlc_committed_start_trace_cancelled_reopen_wake StartDefinitionTrace StartDefinitionTrace.cfg
                       invariant PROPERTY Matches
                       WALK app_start_definition_walk DATA StartDefinitionTraceData SEED 0 STEPS 8 FAULTY cancelled-reopen-wake)
            engine_tlc(app_engine_tlc_committed_start_trace_bad StartDefinitionTrace StartDefinitionTrace.cfg
                       invariant PROPERTY Matches
                       WALK app_start_definition_walk DATA StartDefinitionTraceData SEED 1 STEPS 120 FAULTY extra-spawn)
            engine_tlc(app_engine_tlc_committed_start_trace_ends_stays_down StartDefinitionTrace StartDefinitionTrace.cfg
                       invariant PROPERTY Matches
                       WALK app_start_definition_walk DATA StartDefinitionTraceData SEED 2 STEPS 300 FAULTY ends-stays-down)
            engine_tlc(app_engine_tlc_committed_start_trace_deadlock StartDefinitionTrace StartDefinitionTrace.cfg
                       deadlock
                       WALK app_start_definition_walk DATA StartDefinitionTraceData SEED 1 STEPS 120 FAULTY disabled-step)
            engine_tlc(app_engine_tlc_committed_load CommittedLoad CommittedLoad.cfg pass NODEADLOCK)
            engine_tlc(app_engine_tlc_committed_stale_finish CommittedLoad witnesses/WCommittedLoadStaleFinish.cfg
                       invariant PROPERTY NoStaleFinish NODEADLOCK)
            engine_tlc(app_engine_tlc_committed_double_finish CommittedLoad witnesses/WCommittedLoadDoubleFinish.cfg
                       invariant PROPERTY AtMostOneFinishPerLoad NODEADLOCK)
            # Seed 3: its 32 steps load, land, supersede and forget; the workflow checks that a forget is in the trace.
            engine_tlc(app_engine_tlc_committed_trace CommittedLoadTrace CommittedLoadTrace.cfg pass
                       WALK app_committed_definition_walk DATA CommittedLoadTraceData SEED 3 STEPS 32)
            engine_tlc(app_engine_tlc_committed_trace_bad CommittedLoadTrace CommittedLoadTrace.cfg
                       invariant PROPERTY Matches
                       WALK app_committed_definition_walk DATA CommittedLoadTraceData SEED 1 STEPS 32 FAULTY extra-finish)
            engine_tlc(app_engine_tlc_committed_trace_deadlock CommittedLoadTrace CommittedLoadTrace.cfg
                       deadlock
                       WALK app_committed_definition_walk DATA CommittedLoadTraceData SEED 1 STEPS 32 FAULTY disabled-step)
            engine_tlc(app_engine_tlc_helper_call EngineHelperCall EngineHelperCall.cfg pass NODEADLOCK)
            engine_tlc(app_engine_tlc_helper_call_submit EngineHelperCall witnesses/WEngineHelperCheckAtSubmit.cfg
                       invariant PROPERTY OnlyPinnedRuns NODEADLOCK)
            engine_tlc(app_engine_tlc_helper_call_once EngineHelperCall witnesses/WEngineHelperCheckOnce.cfg
                       invariant PROPERTY OnlyPinnedRuns NODEADLOCK)
            engine_tlc(app_engine_tlc_helper_call_twice EngineHelperCall witnesses/WEngineHelperAnswerTwice.cfg
                       invariant PROPERTY AnsweredOnce NODEADLOCK)
            engine_tlc(app_engine_tlc_helper_call_trace EngineHelperCallTrace EngineHelperCallTrace.cfg pass
                       WALK app_engine_helper_call_walk DATA EngineHelperCallTraceData SEED 1 STEPS 60)
            engine_tlc(app_engine_tlc_helper_call_trace_bad EngineHelperCallTrace EngineHelperCallTrace.cfg
                       invariant PROPERTY Matches
                       WALK app_engine_helper_call_walk DATA EngineHelperCallTraceData SEED 1 STEPS 60
                       FAULTY planted-run)
        endif()

        add_executable(app_engine_wall_test tests/engine_wall_test.cpp)
        target_link_libraries(app_engine_wall_test PRIVATE nexus_app_engine)
        target_include_directories(app_engine_wall_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../core)
        target_compile_definitions(app_engine_wall_test PRIVATE NEXUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
        target_compile_options(app_engine_wall_test PRIVATE ${app_warnings})
        if(MSVC)
            target_compile_definitions(app_engine_wall_test PRIVATE _CRT_SECURE_NO_WARNINGS)
        endif()
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_wall_test)
        add_test(NAME app_engine_wall_test COMMAND app_engine_wall_test
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_wall_test)
        set_tests_properties(app_engine_wall_test PROPERTIES LABELS functional TIMEOUT 60)
        # Whose directories refuse an AI's start, through the engine's wall: POSIX, as the wall is.
        if(NOT WIN32)
            add_executable(app_engine_account_homes_test tests/engine_account_homes_test.cpp)
            target_link_libraries(app_engine_account_homes_test PRIVATE nexus_app_engine)
            target_compile_options(app_engine_account_homes_test PRIVATE ${app_warnings})
            file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_account_homes_test)
            add_test(NAME app_engine_account_homes_test COMMAND app_engine_account_homes_test
                     WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_account_homes_test)
            set_tests_properties(app_engine_account_homes_test PROPERTIES LABELS unit TIMEOUT 60)
        endif()
        # Row 1.16 part 1: the roster's per-AI settings (app/engine/roster_settings.h), unit and through the start path.
        # Row 1.16 part 2b: the committed definition loader, unit (no git, process or clock).
        add_executable(app_engine_committed_definition_unit_test tests/committed_definition_unit_test.cpp)
        target_link_libraries(app_engine_committed_definition_unit_test PRIVATE nexus_app_committed_definition)
        target_compile_options(app_engine_committed_definition_unit_test PRIVATE ${app_warnings})
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_committed_definition_unit_test)
        add_test(NAME app_engine_committed_definition_unit_test COMMAND app_engine_committed_definition_unit_test
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_committed_definition_unit_test)
        set_tests_properties(app_engine_committed_definition_unit_test PROPERTIES LABELS unit TIMEOUT 60)
        add_executable(app_engine_attention_unit_test tests/engine_attention_unit_test.cpp)
        target_link_libraries(app_engine_attention_unit_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_attention_unit_test PRIVATE ${app_warnings})
        add_test(NAME app_engine_attention_unit_test COMMAND app_engine_attention_unit_test)
        set_tests_properties(app_engine_attention_unit_test PROPERTIES LABELS unit TIMEOUT 60)
        add_executable(app_engine_ai_checks_unit_test tests/engine_ai_checks_unit_test.cpp)
        target_link_libraries(app_engine_ai_checks_unit_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_ai_checks_unit_test PRIVATE ${app_warnings})
        add_test(NAME app_engine_ai_checks_unit_test COMMAND app_engine_ai_checks_unit_test)
        set_tests_properties(app_engine_ai_checks_unit_test PROPERTIES LABELS unit TIMEOUT 60)
        add_executable(app_engine_roster_settings_unit_test tests/engine_roster_settings_unit_test.cpp)
        target_link_libraries(app_engine_roster_settings_unit_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_roster_settings_unit_test PRIVATE ${app_warnings})
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_roster_settings_unit_test)
        add_test(NAME app_engine_roster_settings_unit_test COMMAND app_engine_roster_settings_unit_test
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_roster_settings_unit_test)
        set_tests_properties(app_engine_roster_settings_unit_test PROPERTIES LABELS unit TIMEOUT 60)
        add_executable(app_engine_tab_start_unit_test tests/tab_start_unit_test.cpp)
        target_link_libraries(app_engine_tab_start_unit_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_tab_start_unit_test PRIVATE ${app_warnings})
        add_test(NAME app_engine_tab_start_unit_test COMMAND app_engine_tab_start_unit_test)
        set_tests_properties(app_engine_tab_start_unit_test PROPERTIES LABELS unit TIMEOUT 60)
        add_executable(app_engine_roster_settings_test tests/engine_roster_settings_test.cpp)
        target_link_libraries(app_engine_roster_settings_test PRIVATE nexus_app_engine)
        target_compile_definitions(app_engine_roster_settings_test PRIVATE
            NEXUS_TEST_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
        target_compile_options(app_engine_roster_settings_test PRIVATE ${app_warnings})
        # Each mode in its own working directory: the scratch state, homes and old homes are made there, never in
        # the login's temporary directories (where v1 refuses an old home).
        foreach(roster_mode IN ITEMS settings every_tab api_billed acp_model keep_out_wall startup_text committed_definition
                                   committed_first_start committed_restart committed_refused committed_swap committed_registry)
            file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_roster_${roster_mode}_test)
        endforeach()
        add_test(NAME app_engine_roster_settings_test COMMAND app_engine_roster_settings_test
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_roster_settings_test)
        set_tests_properties(app_engine_roster_settings_test PROPERTIES LABELS functional TIMEOUT 60)
        add_test(NAME app_engine_roster_every_tab_test COMMAND app_engine_roster_settings_test every-tab
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_roster_every_tab_test)
        set_tests_properties(app_engine_roster_every_tab_test PROPERTIES LABELS functional TIMEOUT 60)
        add_test(NAME app_engine_roster_api_billed_test COMMAND app_engine_roster_settings_test api-billed
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_roster_api_billed_test)
        set_tests_properties(app_engine_roster_api_billed_test PROPERTIES LABELS functional TIMEOUT 60)
        # The open part of the row, pinned exactly (Grok and Antigravity not given the session's model, after row 2.3).
        add_test(NAME app_engine_roster_acp_model_test COMMAND app_engine_roster_settings_test acp-model
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_roster_acp_model_test)
        set_tests_properties(app_engine_roster_acp_model_test PROPERTIES LABELS functional TIMEOUT 60)
        # An imported memory, the same one for every session of its AI (engine/imported_memory.h).
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_roster_one_memory_test)
        add_test(NAME app_engine_roster_one_memory_test COMMAND app_engine_roster_settings_test one-memory
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_roster_one_memory_test)
        set_tests_properties(app_engine_roster_one_memory_test PROPERTIES LABELS functional TIMEOUT 60)
        # Row 1.16 part 2: the standing instructions and memory index handed to each harness as v1 does.
        add_test(NAME app_engine_roster_startup_text_test COMMAND app_engine_roster_settings_test startup-text
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_roster_startup_text_test)
        set_tests_properties(app_engine_roster_startup_text_test PROPERTIES LABELS functional TIMEOUT 60)
        # Row 1.16 part 2b: the committed definition read through the walled runner at open, and handed over.
        add_test(NAME app_engine_roster_committed_definition_test
                 COMMAND app_engine_roster_settings_test committed-definition
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_roster_committed_definition_test)
        set_tests_properties(app_engine_roster_committed_definition_test PROPERTIES LABELS functional TIMEOUT 60)
        # Each start's own definition: the first start has it, one that cannot be read refuses the start, and the
        # registry's row asked as v1 asks it.
        foreach(committed_case IN ITEMS first-start refused registry restart)
            string(REPLACE "-" "_" committed_name ${committed_case})
            add_test(NAME app_engine_roster_committed_${committed_name}_test
                     COMMAND app_engine_roster_settings_test committed-${committed_case}
                     WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_roster_committed_${committed_name}_test)
            set_tests_properties(app_engine_roster_committed_${committed_name}_test PROPERTIES LABELS functional TIMEOUT 60)
        endforeach()
        if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            add_test(NAME app_engine_roster_keep_out_wall_test COMMAND app_engine_roster_settings_test real-wall
                     WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_roster_keep_out_wall_test)
            set_tests_properties(app_engine_roster_keep_out_wall_test PROPERTIES LABELS functional TIMEOUT 60)
        endif()
        if(NOT WIN32)
            # Mail of a turn v1 had open: given once in v2, by the release alone.
            add_executable(app_engine_import_cut_mail_test tests/engine_import_cut_mail_test.cpp)
            target_link_libraries(app_engine_import_cut_mail_test PRIVATE nexus_app_engine nexus_app_importer)
            target_compile_definitions(app_engine_import_cut_mail_test PRIVATE
                NEXUS_TEST_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
            target_compile_options(app_engine_import_cut_mail_test PRIVATE ${app_warnings})
            file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_import_cut_mail_test)
            add_test(NAME app_engine_import_cut_mail_test COMMAND app_engine_import_cut_mail_test
                     WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_import_cut_mail_test)
            set_tests_properties(app_engine_import_cut_mail_test PROPERTIES LABELS functional TIMEOUT 60)
        endif()
        if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            # Kinds 5 and 6, whole: imported, released and opened, each harness's first turn goes on in v1's conversation.
            add_executable(app_engine_import_homes_test tests/engine_import_homes_test.cpp)
            target_link_libraries(app_engine_import_homes_test PRIVATE nexus_app_engine nexus_app_importer)
            target_compile_definitions(app_engine_import_homes_test PRIVATE
                NEXUS_TEST_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
            target_compile_options(app_engine_import_homes_test PRIVATE ${app_warnings})
            file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_import_homes_test)
            add_test(NAME app_engine_import_homes_test COMMAND app_engine_import_homes_test
                     WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_import_homes_test)
            set_tests_properties(app_engine_import_homes_test PROPERTIES LABELS functional TIMEOUT 120)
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

        # Claude's sign-in on a descriptor from the vault (app/engine/claude_token.h), through the engine's real start
        # path with a stand-in spawn, and a freed-memory scan for the token. POSIX: the descriptor is a pipe.
        if(NOT WIN32)
            add_executable(app_engine_claude_token_test tests/engine_claude_token_test.cpp)
            target_link_libraries(app_engine_claude_token_test PRIVATE nexus_app_engine)
            target_compile_options(app_engine_claude_token_test PRIVATE ${app_warnings})
            file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_claude_token_test)
            add_test(NAME app_engine_claude_token_test COMMAND app_engine_claude_token_test
                     WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_claude_token_test)
            set_tests_properties(app_engine_claude_token_test PROPERTIES LABELS unit TIMEOUT 60)
            # A Claude account with an email: from the imported record to a started turn, and its renewals between.
            add_executable(app_engine_claude_renewal_engine_test tests/engine_claude_renewal_test.cpp)
            target_link_libraries(app_engine_claude_renewal_engine_test PRIVATE nexus_app_engine)
            target_compile_options(app_engine_claude_renewal_engine_test PRIVATE ${app_warnings})
            target_compile_definitions(app_engine_claude_renewal_engine_test PRIVATE
                NEXUS_TEST_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
            file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_claude_renewal_engine_test)
            add_test(NAME app_engine_claude_renewal_engine_test COMMAND app_engine_claude_renewal_engine_test
                     WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_claude_renewal_engine_test)
            set_tests_properties(app_engine_claude_renewal_engine_test PROPERTIES LABELS unit TIMEOUT 60)
            # A person's look at a Codex and an Antigravity account's usage (app/engine/vendor_usage.h).
            add_executable(app_engine_vendor_usage_test tests/engine_vendor_usage_test.cpp)
            target_link_libraries(app_engine_vendor_usage_test PRIVATE nexus_app_engine)
            target_compile_options(app_engine_vendor_usage_test PRIVATE ${app_warnings})
            target_compile_definitions(app_engine_vendor_usage_test PRIVATE
                NEXUS_TEST_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
            file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_vendor_usage_test)
            add_test(NAME app_engine_vendor_usage_test COMMAND app_engine_vendor_usage_test
                     WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_vendor_usage_test)
            set_tests_properties(app_engine_vendor_usage_test PROPERTIES LABELS unit TIMEOUT 60)
            add_test(NAME app_engine_vendor_usage_program_test COMMAND app_engine_vendor_usage_test --real-program
                     WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_vendor_usage_test)
            set_tests_properties(app_engine_vendor_usage_program_test PROPERTIES LABELS functional TIMEOUT 60)
            # A renewal and a usage lookup over the TLS library linked here, against a local server.
            add_executable(app_engine_claude_login_tls_test tests/claude_login_tls_test.cpp)
            target_link_libraries(app_engine_claude_login_tls_test PRIVATE nexus_app_engine)
            target_compile_options(app_engine_claude_login_tls_test PRIVATE ${app_warnings})
            file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_claude_login_tls_test)
            add_test(NAME app_engine_claude_login_tls_test COMMAND app_engine_claude_login_tls_test
                     WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_claude_login_tls_test)
            set_tests_properties(app_engine_claude_login_tls_test PROPERTIES LABELS functional TIMEOUT 60)
            if(NOT NEXUS_OUTBOUND_HAS_OPENSSL)
                set_tests_properties(app_engine_claude_login_tls_test PROPERTIES
                    PASS_REGULAR_EXPRESSION "claude_login_tls: EXPECTED TO FAIL: no TLS backend")
            endif()
        endif()

        # An AI's stored sessions when its accounts change between two starts of the server.
        add_executable(app_engine_account_settle_test tests/engine_account_settle_test.cpp)
        target_link_libraries(app_engine_account_settle_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_account_settle_test PRIVATE ${app_warnings})
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_account_settle_test)
        add_test(NAME app_engine_account_settle_test COMMAND app_engine_account_settle_test
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_account_settle_test)
        set_tests_properties(app_engine_account_settle_test PROPERTIES LABELS unit TIMEOUT 60)

        # A session at a usage limit or a model's limit goes on on what the server chooses (engine/limit_moves.cpp).
        add_executable(app_engine_limit_moves_test tests/engine_limit_moves_test.cpp)
        target_link_libraries(app_engine_limit_moves_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_limit_moves_test PRIVATE ${app_warnings})
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_limit_moves_test)
        add_test(NAME app_engine_limit_moves_test COMMAND app_engine_limit_moves_test ${CMAKE_CURRENT_SOURCE_DIR}/..
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_limit_moves_test)
        set_tests_properties(app_engine_limit_moves_test PROPERTIES LABELS unit TIMEOUT 60)
        # With another provider, or on a second account of the same one.
        add_executable(app_engine_limit_moves_provider_test tests/engine_limit_moves_provider_test.cpp)
        target_link_libraries(app_engine_limit_moves_provider_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_limit_moves_provider_test PRIVATE ${app_warnings})
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_limit_moves_provider_test)
        add_test(NAME app_engine_limit_moves_provider_test COMMAND app_engine_limit_moves_provider_test ${CMAKE_CURRENT_SOURCE_DIR}/..
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_limit_moves_provider_test)
        set_tests_properties(app_engine_limit_moves_provider_test PROPERTIES LABELS unit TIMEOUT 60)

        # A session goes to another of its AI's accounts, each in a home of its own.
        add_executable(app_engine_account_switch_test tests/engine_account_switch_test.cpp)
        target_link_libraries(app_engine_account_switch_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_account_switch_test PRIVATE ${app_warnings})
        target_compile_definitions(app_engine_account_switch_test PRIVATE NEXUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_account_switch_test)
        add_test(NAME app_engine_account_switch_test COMMAND app_engine_account_switch_test
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_account_switch_test)
        set_tests_properties(app_engine_account_switch_test PROPERTIES LABELS unit TIMEOUT 60)

        # Renewing a Claude account's verified sign-in (app/engine/claude_renewer.h): v1's cases over a fake provider
        # and a real vault on disk, and the trace walk of engine/models/ClaudeRenewal.tla, run here too.
        add_executable(app_engine_claude_renewal_test tests/claude_renewal_test.cpp)
        add_executable(app_engine_claude_renewal_walk tests/claude_renewal_walk.cpp)
        add_executable(app_engine_claude_renewals_walk tests/claude_renewals_walk.cpp)
        add_executable(app_engine_usage_asks_walk tests/usage_asks_walk.cpp)
        add_executable(app_engine_claude_renewal_scan_test tests/claude_renewal_scan_test.cpp)
        add_executable(app_engine_claude_login_wait_walk tests/claude_login_wait_walk.cpp)
        foreach(t app_engine_claude_login_wait_walk app_engine_claude_renewal_scan_test app_engine_claude_renewal_test app_engine_claude_renewal_walk app_engine_claude_renewals_walk app_engine_usage_asks_walk)
            target_link_libraries(${t} PRIVATE nexus_app_engine)
            target_compile_options(${t} PRIVATE ${app_warnings})
            if(MSVC)
                target_compile_definitions(${t} PRIVATE _CRT_SECURE_NO_WARNINGS)
            endif()
            file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/${t})
        endforeach()
        add_test(NAME app_engine_claude_renewal_test COMMAND app_engine_claude_renewal_test
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_claude_renewal_test)
        add_test(NAME app_engine_claude_renewal_walk_test
                 COMMAND app_engine_claude_renewal_walk 1 300 ClaudeRenewalTraceData.tla
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_claude_renewal_walk)
        add_test(NAME app_engine_claude_login_wait_walk_test
                 COMMAND app_engine_claude_login_wait_walk 1 600 ClaudeLoginWaitTraceData.tla
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_claude_login_wait_walk)
        set_tests_properties(app_engine_claude_login_wait_walk_test PROPERTIES LABELS unit TIMEOUT 60)
        # Under a sanitizer the scan cannot run: 77, skipped, never passed.
        add_test(NAME app_engine_claude_renewal_scan_test COMMAND app_engine_claude_renewal_scan_test
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_claude_renewal_scan_test)
        set_tests_properties(app_engine_claude_renewal_scan_test PROPERTIES LABELS unit TIMEOUT 60 SKIP_RETURN_CODE 77)
        add_test(NAME app_engine_claude_renewals_walk_test
                 COMMAND app_engine_claude_renewals_walk 1 600 ClaudeRenewalsTraceData.tla
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_claude_renewals_walk)
        add_test(NAME app_engine_usage_asks_walk_test
                 COMMAND app_engine_usage_asks_walk 1 600 UsageAsksTraceData.tla
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_usage_asks_walk)
        set_tests_properties(app_engine_claude_renewal_test app_engine_claude_renewal_walk_test
                             app_engine_claude_renewals_walk_test app_engine_usage_asks_walk_test
                             PROPERTIES LABELS unit TIMEOUT 60)

        # A login refused while its provider cannot be reached, through the engine.
        add_executable(app_engine_login_reach_test tests/engine_login_reach_test.cpp)
        target_link_libraries(app_engine_login_reach_test PRIVATE nexus_app_engine)
        target_compile_options(app_engine_login_reach_test PRIVATE ${app_warnings})
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_login_reach_test)
        add_test(NAME app_engine_login_reach_test COMMAND app_engine_login_reach_test
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_login_reach_test)
        set_tests_properties(app_engine_login_reach_test PROPERTIES LABELS unit TIMEOUT 60)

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

        # nexus_mail's wiring: v1's argument checks, the credentials file, the account from the real Starlark policy,
        # and the plan over app/outbound's in-process fake backend (row 1.11, part 2b).
        add_executable(app_engine_outbound_tools_test tests/engine_outbound_tools_test.cpp)
        target_link_libraries(app_engine_outbound_tools_test PRIVATE nexus_app_engine)
        target_include_directories(app_engine_outbound_tools_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/outbound/tests)
        target_compile_definitions(app_engine_outbound_tools_test PRIVATE NEXUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
        target_compile_options(app_engine_outbound_tools_test PRIVATE ${app_warnings})
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_outbound_tools_test)
        add_test(NAME app_engine_outbound_tools_test COMMAND app_engine_outbound_tools_test
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_engine_outbound_tools_test)
        set_tests_properties(app_engine_outbound_tools_test PROPERTIES LABELS unit TIMEOUT 60)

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

        # The walk of the person's /stop and /restart (tests/restart_walk.cpp): a seeded trace of the engine's own
        # drivers, bus and cursor for bus/models/AppRestart.tla, checked by AppRestartTrace.
        add_executable(app_engine_restart_walk tests/restart_walk.cpp)
        target_link_libraries(app_engine_restart_walk PRIVATE nexus_app_engine)
        target_compile_definitions(app_engine_restart_walk PRIVATE
            NEXUS_TEST_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
        target_compile_options(app_engine_restart_walk PRIVATE ${app_warnings})
        if(MSVC)
            target_compile_definitions(app_engine_restart_walk PRIVATE _CRT_SECURE_NO_WARNINGS)
        endif()

        # The walk's traces, checked by TLC through bus/models/AppRestartTrace.tla (with NEXUS_ENGINE_MODELS, as the
        # EngineGrant checks above): every recorded step must be the AppRestart action its operation names. A
        # seed fails when the code does anything the rules do not allow (Defects = {}), and each faulty walk must be
        # rejected.
        if(NEXUS_ENGINE_MODELS)
            function(restart_trace_tlc name expect seed steps)
                set(defs -DWORK=${CMAKE_CURRENT_BINARY_DIR}/models/work/${name}
                         -DMODELS=${CMAKE_CURRENT_SOURCE_DIR}/bus/models
                         -DMODULE=AppRestartTrace -DCFG=AppRestartTrace.cfg -DEXPECT=${expect}
                         -DWALK=$<TARGET_FILE:app_engine_restart_walk> -DDATA=AppRestartTraceData
                         -DSEED=${seed} -DSTEPS=${steps})
                if(ARGC GREATER 4)
                    list(APPEND defs -DPROPERTY=Matches -DFAULTY=${ARGV4})
                endif()
                add_test(NAME ${name} COMMAND ${CMAKE_COMMAND} ${defs} -P ${CMAKE_CURRENT_SOURCE_DIR}/bus/cmake/tlc.cmake)
                set_tests_properties(${name} PROPERTIES LABELS model TIMEOUT 120)
            endfunction()
            # An odd seed gives the AI with two tabs the Codex harness, an even one the AI with one tab; seeds 2, 3,
            # 6 and 7 give the other AI Claude, the rest Mock. 300 steps a seed: the walk keeps the engine's state in
            # the temporary directory (a tmpfs on CI), so a check takes seconds, not minutes (on a build directory's
            # disk the store's syncs made 100 steps pass the cap).
            foreach(seed 1 2 3 4 5 6 7 8)
                restart_trace_tlc(app_engine_tlc_restart_trace_${seed} pass ${seed} 300)
            endforeach()
            # Seeds 11, 18, 26, 27, 30 and 31: starts that wait for a definition and a login (AI a, AI b, both).
            foreach(seed 11 18 26 27 30 31)
                restart_trace_tlc(app_engine_tlc_restart_trace_${seed} pass ${seed} 300)
            endforeach()
            restart_trace_tlc(app_engine_tlc_restart_trace_faulty_nologin invariant 26 100 nologin)
            restart_trace_tlc(app_engine_tlc_restart_trace_faulty_earlymail invariant 2 100 earlymail)
            restart_trace_tlc(app_engine_tlc_restart_trace_faulty_deadready invariant 2 100 deadready)
            restart_trace_tlc(app_engine_tlc_restart_trace_faulty_oldalive invariant 1 100 oldalive)
            restart_trace_tlc(app_engine_tlc_restart_trace_faulty_forget_cut_recovery invariant 1 2 forget-cut-recovery)
        endif()

        # Mail of a turn that a server's end cut (tests/cut_mail_walk.cpp): the bus, the wake sink and the session manager
        # over one store, checked against bus/models/AppCutMail.tla.
        add_executable(app_engine_cut_mail_walk tests/cut_mail_walk.cpp)
        target_link_libraries(app_engine_cut_mail_walk PRIVATE nexus_app_engine)
        target_compile_options(app_engine_cut_mail_walk PRIVATE ${app_warnings})
        add_test(NAME app_engine_cut_mail_large_ordinary COMMAND app_engine_cut_mail_walk --large-ordinary-mail)
        set_tests_properties(app_engine_cut_mail_large_ordinary PROPERTIES LABELS functional TIMEOUT 60)
        add_test(NAME app_engine_cut_mail_large_replay COMMAND app_engine_cut_mail_walk --large-replay)
        set_tests_properties(app_engine_cut_mail_large_replay PROPERTIES LABELS functional TIMEOUT 60)
        add_test(NAME app_engine_cut_mail_held_replay COMMAND app_engine_cut_mail_walk --held-replay)
        set_tests_properties(app_engine_cut_mail_held_replay PROPERTIES LABELS functional TIMEOUT 60)
        add_test(NAME app_engine_cut_mail_bus_owned_held_replay COMMAND app_engine_cut_mail_walk --bus-owned-held-replay)
        set_tests_properties(app_engine_cut_mail_bus_owned_held_replay PROPERTIES LABELS functional TIMEOUT 60)
        add_test(NAME app_engine_cut_mail_refused_large_replay COMMAND app_engine_cut_mail_walk --refused-large-replay)
        set_tests_properties(app_engine_cut_mail_refused_large_replay PROPERTIES LABELS functional TIMEOUT 60)
        add_test(NAME app_engine_cut_mail_timer_stage_failure COMMAND app_engine_cut_mail_walk --timer-stage-failure)
        set_tests_properties(app_engine_cut_mail_timer_stage_failure PROPERTIES LABELS functional TIMEOUT 60)
        add_test(NAME app_engine_cut_mail_order COMMAND app_engine_cut_mail_walk --order)
        set_tests_properties(app_engine_cut_mail_order PROPERTIES LABELS functional TIMEOUT 60)
        if(NEXUS_ENGINE_MODELS)
            function(cut_mail_tlc name)
                add_test(NAME ${name} COMMAND ${CMAKE_COMMAND} -DWORK=${CMAKE_CURRENT_BINARY_DIR}/models/work/${name}
                         -DMODELS=${CMAKE_CURRENT_SOURCE_DIR}/bus/models ${ARGN}
                         -P ${CMAKE_CURRENT_SOURCE_DIR}/bus/cmake/tlc.cmake)
                set_tests_properties(${name} PROPERTIES LABELS model TIMEOUT 120)
            endfunction()
            set(cut_mail_walk -DMODULE=AppCutMailTrace -DCFG=AppCutMailTrace.cfg
                -DWALK=$<TARGET_FILE:app_engine_cut_mail_walk> -DDATA=AppCutMailTraceData -DSTEPS=80)
            foreach(seed 1 2 3 4 5 6 7 8)
                cut_mail_tlc(app_engine_tlc_cut_mail_trace_${seed} ${cut_mail_walk} -DSEED=${seed} -DEXPECT=pass)
            endforeach()
            # An odd seed walks Antigravity, which holds a steer unwritten; an even one the Mock harness.
            foreach(fault dropped:1 forgetssteers:2 twoplaces:11 order:2 stale:1 heldorder:3323)
                string(REPLACE ":" ";" parts "${fault}")
                list(GET parts 0 fault)
                list(GET parts 1 seed)
                cut_mail_tlc(app_engine_tlc_cut_mail_trace_faulty_${fault} ${cut_mail_walk} -DSEED=${seed} -DFAULTY=${fault}
                             -DEXPECT=invariant -DPROPERTY=TraceMatches -DNODEADLOCK=ON)
            endforeach()
            set(cut_mail_mixed_walk -DMODULE=AppCutMailMixedTrace -DCFG=AppCutMailMixedTrace.cfg
                -DWALK=$<TARGET_FILE:app_engine_cut_mail_walk> -DDATA=AppCutMailMixedData -DSTEPS=1)
            foreach(seed RANGE 8101 8107)
                cut_mail_tlc(app_engine_tlc_cut_mail_mixed_trace_${seed} ${cut_mail_mixed_walk} -DSEED=${seed} -DEXPECT=pass)
            endforeach()
            foreach(pair mixedorder:8101 mixedsize:8103 mixedretry:8105 mixedowner:8102
                         mixedwire:8104 mixedturn:8104 mixedactive:8107 mixedinput:8101)
                string(REPLACE ":" ";" parts "${pair}")
                list(GET parts 0 fault)
                list(GET parts 1 seed)
                cut_mail_tlc(app_engine_tlc_cut_mail_mixed_trace_faulty_${fault} ${cut_mail_mixed_walk}
                             -DSEED=${seed} -DFAULTY=${fault} -DEXPECT=invariant -DPROPERTY=MixedMatches -DNODEADLOCK=ON)
            endforeach()
        endif()

        add_executable(app_engine_restart_stop_test tests/engine_restart_stop_test.cpp)
        target_link_libraries(app_engine_restart_stop_test PRIVATE nexus_app_engine)
        target_compile_definitions(app_engine_restart_stop_test PRIVATE
            NEXUS_TEST_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
        target_compile_options(app_engine_restart_stop_test PRIVATE ${app_warnings})
        test_in_parts(app_engine_restart_stop_test LABEL unit TIMEOUT 60 PARTS
            admin=an_admin_restarts_a_friend,a_message_given_again_by_a_restart_survives_a_cut,an_admins_restart_keeps_the_persons_stop,an_admin_starts_a_friend
            cut=resolved_notice_cut_survives_cold_reopen,a_cut_turns_mail_is_given_again,cut_mail_precedes_the_person_prompt_queued_behind_it,cut_mail_waits_in_the_queue_during_a_credit_hold_kept,cut_mail_waits_in_the_queue_during_a_credit_hold_then_cleared,cut_mail_distinguishes_a_held_steer,unknown_notice_survives_a_cut_before_its_first_write,mail_steered_behind_an_unwritten_person_prompt_survives_two_cuts,a_cut_turns_wake_is_not_given_again_alone,a_cut_turns_wake_is_not_given_again_behind_a_person_prompt,a_stopped_ais_cut_mail_waits,what_was_caught_and_the_cut_mail,resume_prompt_precedes_cut_mail_while_antigravity_loads
            muse=muse_model_failure_keeps_accepted_mail,muse_deferred_peer_write_recovers_only_when_unwritten,idle_muse_exit_before_model_answer_keeps_the_peer_opener,muse_timer_waiting_for_model_person_stop,muse_timer_waiting_for_model_driver_exit,muse_timer_waiting_for_model_server_power_cuts,unwritten_external_wake_survives_stop_while_waiting,unwritten_external_wake_survives_exit_before_stop,unwritten_external_wake_survives_server_power_cut,unwritten_external_wake_survives_mixed_immediate,unwritten_external_wake_survives_mixed_parked
            stopped=compaction_checkpoint_refusal_then_cold_reopen,sealed_projection_survives_cold_reopen,own_wake_during_a_boot_goes_with_the_stop,partial_start_keeps_the_bus_stopped,restart_delivers_held_mail_once,stop_all_stops_every_tab,reopening_after_stop_does_not_resume_the_cancelled_turn,codex_boot_queue_is_accepted_once,mail_put_back_after_the_tools_failed_survives_a_cut)

        if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND TARGET nexus_app_window_prax)
            include(tests/days/tests.cmake)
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
