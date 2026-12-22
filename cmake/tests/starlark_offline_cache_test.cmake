# The default offline starlark configure must refuse an empty cargo cache and name the
# one-time fetch for the target being built. A cache that holds only the host (what
# `cargo build` fills) must pass. This test uses no network.
if(NOT DEFINED REPO_ROOT OR REPO_ROOT STREQUAL "")
    message(FATAL_ERROR "starlark_offline_cache_test: REPO_ROOT is required")
endif()
find_program(STARLARK_OFFLINE_CARGO NAMES cargo
    HINTS "$ENV{CARGO_HOME}/bin" "$ENV{HOME}/sdk/bin" "$ENV{USERPROFILE}/sdk/bin"
          "$ENV{HOME}/.cargo/bin" "$ENV{USERPROFILE}/.cargo/bin"
          /home/glenn/sdk/bin /Users/glenn/sdk/bin)
if(NOT STARLARK_OFFLINE_CARGO)
    message(FATAL_ERROR "starlark_offline_cache_test: cargo not found")
endif()

get_filename_component(manifest_abs "${REPO_ROOT}/app/starlark/rust/Cargo.toml" ABSOLUTE)
set(empty_home "${CMAKE_CURRENT_BINARY_DIR}/starlark-offline-empty-cargo")
set(probe_build "${CMAKE_CURRENT_BINARY_DIR}/starlark-offline-probe")
set(pass_build "${CMAKE_CURRENT_BINARY_DIR}/starlark-offline-host-pass")

function(starlark_offline_cleanup)
    file(REMOVE_RECURSE "${empty_home}" "${probe_build}" "${pass_build}")
endfunction()

set(gen_args)
if(DEFINED OUTER_GENERATOR AND NOT OUTER_GENERATOR STREQUAL "")
    list(APPEND gen_args -G "${OUTER_GENERATOR}")
endif()
if(DEFINED OUTER_C_COMPILER AND NOT OUTER_C_COMPILER STREQUAL "")
    list(APPEND gen_args -DCMAKE_C_COMPILER=${OUTER_C_COMPILER})
endif()
if(DEFINED OUTER_CXX_COMPILER AND NOT OUTER_CXX_COMPILER STREQUAL "")
    list(APPEND gen_args -DCMAKE_CXX_COMPILER=${OUTER_CXX_COMPILER})
endif()

function(starlark_offline_fail message)
    starlark_offline_cleanup()
    message(FATAL_ERROR "${message}")
endfunction()

starlark_offline_cleanup()
file(MAKE_DIRECTORY "${empty_home}")

execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env
            "CARGO_HOME=${empty_home}"
            "CARGO_NET_OFFLINE=true"
            "${CMAKE_COMMAND}" -S "${REPO_ROOT}/app/starlark" -B "${probe_build}"
            ${gen_args}
            -DNEXUS_STARLARK_CARGO=${STARLARK_OFFLINE_CARGO}
            -DNEXUS_STARLARK_CARGO_OFFLINE=ON
            -DNEXUS_STARLARK_TESTS=OFF
    RESULT_VARIABLE probe_rc
    OUTPUT_VARIABLE probe_out
    ERROR_VARIABLE probe_err
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_STRIP_TRAILING_WHITESPACE)
set(probe_text "${probe_out}\n${probe_err}")
string(REGEX REPLACE "[ \t\r\n]+" " " probe_text "${probe_text}")
set(want_fetch "cargo fetch --locked --target")
set(want_manifest "--manifest-path ${manifest_abs}")
if(probe_rc EQUAL 0)
    starlark_offline_fail("starlark_offline_cache_test: configure succeeded with an empty CARGO_HOME\n${probe_text}")
endif()
if(NOT probe_text MATCHES "not in this cargo cache")
    starlark_offline_fail("starlark_offline_cache_test: configure failed without the cause text.\n${probe_text}")
endif()
if(NOT probe_text MATCHES "${want_fetch}" OR NOT probe_text MATCHES "${want_manifest}")
    starlark_offline_fail("starlark_offline_cache_test: configure failed without the fetch command.\n${probe_text}")
endif()

# The ambient cache is the one CI builds with. It is host-only on the fleet runners.
# Do not skip when it is missing: a pass that was not run is not a pass.
execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env
            "CARGO_NET_OFFLINE=true"
            "${CMAKE_COMMAND}" -S "${REPO_ROOT}/app/starlark" -B "${pass_build}"
            ${gen_args}
            -DNEXUS_STARLARK_CARGO=${STARLARK_OFFLINE_CARGO}
            -DNEXUS_STARLARK_CARGO_OFFLINE=ON
            -DNEXUS_STARLARK_TESTS=OFF
    RESULT_VARIABLE pass_rc
    OUTPUT_VARIABLE pass_out
    ERROR_VARIABLE pass_err
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_STRIP_TRAILING_WHITESPACE)
if(NOT pass_rc EQUAL 0)
    starlark_offline_fail("starlark_offline_cache_test: a host cache did not pass the platform-filtered check.\n${pass_out}\n${pass_err}")
endif()

starlark_offline_cleanup()
message(STATUS "starlark_offline_cache_test: empty CARGO_HOME refused; host cache passed")
