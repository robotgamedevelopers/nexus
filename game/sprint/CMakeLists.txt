# nexus scripting layer S7+S8+S9 (non-UI): Sprint Card Machine, Run Loop, Policy, Playbooks, and Non-UI Verbs.
cmake_minimum_required(VERSION 3.20)
project(nexus_game_sprint LANGUAGES NONE)

option(NEXUS_SPRINT_TESTS "Build and register game/sprint Starlark self-tests and reload benchmark" ON)
option(NEXUS_SPRINT_MODELS "Register game/sprint TLA+ model checks and Starlark trace validation" OFF)

find_program(NEXUS_CARGO cargo HINTS "$ENV{HOME}/sdk/bin" "/opt/nova/sdk/bin" "$ENV{HOME}/.cargo/bin" REQUIRED)

set(sprint_runner_manifest "${CMAKE_CURRENT_SOURCE_DIR}/runner/Cargo.toml")
set(sprint_cargo_target "${CMAKE_CURRENT_BINARY_DIR}/cargo-target")
set(sprint_runner_bin "${sprint_cargo_target}/release/nexus-game-sprint${CMAKE_EXECUTABLE_SUFFIX}")
set(sprint_repo_root "${CMAKE_CURRENT_SOURCE_DIR}/../..")

add_custom_command(
    OUTPUT "${sprint_runner_bin}"
    COMMAND "${CMAKE_COMMAND}" -E env --unset=CC --unset=CXX --unset=CFLAGS --unset=CXXFLAGS CARGO_PROFILE_RELEASE_STRIP=false
        "${NEXUS_CARGO}" build --release --offline --locked
        --manifest-path "${sprint_runner_manifest}"
        --target-dir "${sprint_cargo_target}"
    DEPENDS
        "${sprint_runner_manifest}"
        "${CMAKE_CURRENT_SOURCE_DIR}/runner/Cargo.lock"
        "${CMAKE_CURRENT_SOURCE_DIR}/runner/src/main.rs"
    COMMENT "Building nexus-game-sprint Starlark runner (release, offline, locked)"
)
add_custom_target(game_sprint_runner ALL DEPENDS "${sprint_runner_bin}")

if(NEXUS_SPRINT_TESTS OR NEXUS_SPRINT_MODELS)
    enable_testing()
endif()

if(NEXUS_SPRINT_TESTS)
    add_test(NAME game_sprint_starlark_tests
             COMMAND "${sprint_runner_bin}" --root "${sprint_repo_root}" test)
    set_tests_properties(game_sprint_starlark_tests PROPERTIES TIMEOUT 60)

    add_test(NAME game_sprint_reload_bench
             COMMAND "${sprint_runner_bin}" --root "${sprint_repo_root}" bench 25)
    set_tests_properties(game_sprint_reload_bench PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE)
endif()

if(NEXUS_SPRINT_MODELS)
    add_subdirectory(models)
endif()
