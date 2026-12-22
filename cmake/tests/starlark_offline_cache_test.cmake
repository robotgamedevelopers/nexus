# A fresh CARGO_HOME has no crates.io index. The default offline starlark
# configure must stop and name the one-time fetch. This test uses no network.
if(NOT DEFINED REPO_ROOT OR REPO_ROOT STREQUAL "")
    message(FATAL_ERROR "starlark_offline_cache_test: REPO_ROOT is required")
endif()
find_program(STARLARK_OFFLINE_CARGO NAMES cargo)
if(NOT STARLARK_OFFLINE_CARGO)
    message(FATAL_ERROR "starlark_offline_cache_test: cargo not found")
endif()

set(empty_home "${CMAKE_CURRENT_BINARY_DIR}/starlark-offline-empty-cargo")
set(probe_build "${CMAKE_CURRENT_BINARY_DIR}/starlark-offline-probe")
file(REMOVE_RECURSE "${empty_home}" "${probe_build}")
file(MAKE_DIRECTORY "${empty_home}")

execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env
            "CARGO_HOME=${empty_home}"
            "CARGO_NET_OFFLINE=true"
            "${CMAKE_COMMAND}" -S "${REPO_ROOT}/app/starlark" -B "${probe_build}"
            -DNEXUS_STARLARK_CARGO_OFFLINE=ON
            -DNEXUS_STARLARK_TESTS=OFF
    RESULT_VARIABLE probe_rc
    OUTPUT_VARIABLE probe_out
    ERROR_VARIABLE probe_err
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_STRIP_TRAILING_WHITESPACE)

set(probe_text "${probe_out}\n${probe_err}")
set(want "cargo fetch --locked --manifest-path app/starlark/rust/Cargo.toml")
if(probe_rc EQUAL 0)
    message(FATAL_ERROR "starlark_offline_cache_test: configure succeeded with an empty CARGO_HOME")
endif()
if(NOT probe_text MATCHES "${want}")
    message(FATAL_ERROR "starlark_offline_cache_test: configure failed without the fetch command.\n${probe_text}")
endif()
message(STATUS "starlark_offline_cache_test: empty CARGO_HOME refused, fetch command named")
