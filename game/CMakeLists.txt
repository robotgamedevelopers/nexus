# nexus application/game layer S2 (policy) and S4 (small tools) in Starlark, hosted via bounded starlark-rust 0.14.3.
cmake_minimum_required(VERSION 3.20)
project(nexus_game LANGUAGES NONE)

option(NEXUS_GAME_TESTS "Register Starlark S2+S4 test_* checks" ON)
option(NEXUS_GAME_MODELS "Register Game S2+S4 TLA+ model checks" OFF)
option(NEXUS_TLC_UNCAPPED "No ctest TIMEOUT on a model check" OFF)

find_program(CARGO_BIN cargo REQUIRED HINTS /opt/nova/sdk/bin $ENV{HOME}/sdk/bin $ENV{HOME}/.cargo/bin)
get_filename_component(CARGO_BIN_DIR "${CARGO_BIN}" DIRECTORY)

set(GAME_RUNNER_DIR "${CMAKE_CURRENT_SOURCE_DIR}/runner")
set(GAME_CARGO_TARGET "${CMAKE_CURRENT_BINARY_DIR}/cargo-target")
set(GAME_RUNNER_BIN "${GAME_CARGO_TARGET}/release/nexus-game${CMAKE_EXECUTABLE_SUFFIX}")

add_custom_command(
    OUTPUT "${GAME_RUNNER_BIN}"
    COMMAND ${CMAKE_COMMAND} -E env "PATH=${CARGO_BIN_DIR}:$ENV{PATH}"
            "${CARGO_BIN}" build --offline --release
            --manifest-path "${GAME_RUNNER_DIR}/Cargo.toml"
            --target-dir "${GAME_CARGO_TARGET}"
    DEPENDS "${GAME_RUNNER_DIR}/Cargo.toml" "${GAME_RUNNER_DIR}/Cargo.lock" "${GAME_RUNNER_DIR}/src/main.rs"
    COMMENT "Building bounded Starlark S2/S4 runner (nexus-game, --offline)"
    VERBATIM)

add_custom_target(nexus_game_runner ALL DEPENDS "${GAME_RUNNER_BIN}")

if(NEXUS_GAME_TESTS)
    enable_testing()
    add_test(NAME game_starlark_tests
             COMMAND "${GAME_RUNNER_BIN}" test "${CMAKE_CURRENT_SOURCE_DIR}" 100)
    add_test(NAME game_starlark_budget
             COMMAND "${GAME_RUNNER_BIN}" size "${CMAKE_CURRENT_SOURCE_DIR}" 1200 2000)
    add_test(NAME game_starlark_eval_smoke
             COMMAND "${GAME_RUNNER_BIN}" eval "${CMAKE_CURRENT_SOURCE_DIR}" "policy/credentials.star" "resolve_credentials" [==[{"ai":"emma","owner":"patrick","workspace_org":"mas-bandwidth","op":"ssh","target":"vision"}]==])
endif()

if(NEXUS_GAME_MODELS)
    enable_testing()
    add_subdirectory(models)
endif()
