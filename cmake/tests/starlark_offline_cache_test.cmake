# The default offline starlark configure must refuse an empty cargo cache and name the
# one-time fetch for the target being built. A cache that holds only the host (what
# `cargo build` fills) must pass. This test uses no network.
# With the vendored crates archive checked out as a Git LFS pointer (as on CI), the refusal
# names the `git -c lfs.fetchexclude= lfs pull` of it too; with the archive itself checked out, an empty cache passes.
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
set(pointer_build "${CMAKE_CURRENT_BINARY_DIR}/starlark-offline-pointer")
set(pointer_file "${CMAKE_CURRENT_BINARY_DIR}/starlark-offline-pointer.tar")
set(vendored_build "${CMAKE_CURRENT_BINARY_DIR}/starlark-offline-vendored")

function(starlark_offline_cleanup)
    file(REMOVE_RECURSE "${empty_home}" "${probe_build}" "${pass_build}" "${pointer_build}" "${pointer_file}"
        "${vendored_build}")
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
            -DNEXUS_CARGO_VENDOR=OFF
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
            -DNEXUS_CARGO_VENDOR=OFF
    RESULT_VARIABLE pass_rc
    OUTPUT_VARIABLE pass_out
    ERROR_VARIABLE pass_err
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_STRIP_TRAILING_WHITESPACE)
if(NOT pass_rc EQUAL 0)
    starlark_offline_fail("starlark_offline_cache_test: a host cache did not pass the platform-filtered check.\n${pass_out}\n${pass_err}")
endif()

# An empty cache with the archive checked out as a Git LFS pointer: refused, naming the one
# `git lfs pull` that gets it, and the cargo fetch still. The pointer is a made-up one.
file(WRITE "${pointer_file}"
    "version https://git-lfs.github.com/spec/v1\n"
    "oid sha256:0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\n"
    "size 1234\n")
file(MAKE_DIRECTORY "${empty_home}")
execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env
            "CARGO_HOME=${empty_home}"
            "CARGO_NET_OFFLINE=true"
            "${CMAKE_COMMAND}" -S "${REPO_ROOT}/app/starlark" -B "${pointer_build}"
            ${gen_args}
            -DNEXUS_STARLARK_CARGO=${STARLARK_OFFLINE_CARGO}
            -DNEXUS_STARLARK_CARGO_OFFLINE=ON
            -DNEXUS_STARLARK_TESTS=OFF
            -DNEXUS_CARGO_VENDOR=ON
            -DNEXUS_CARGO_VENDOR_ARCHIVE_PATH=${pointer_file}
    RESULT_VARIABLE pointer_rc
    OUTPUT_VARIABLE pointer_out
    ERROR_VARIABLE pointer_err)
set(pointer_text "${pointer_out}\n${pointer_err}")
string(REGEX REPLACE "[ \t\r\n]+" " " pointer_text "${pointer_text}")
if(pointer_rc EQUAL 0)
    starlark_offline_fail("starlark_offline_cache_test: an LFS pointer and an empty CARGO_HOME configured\n${pointer_text}")
endif()
if(NOT pointer_text MATCHES "is checked out as a Git LFS pointer"
   OR NOT pointer_text MATCHES "git -c lfs.fetchexclude= lfs pull --include=vendor/crates/crates.tar"
   OR NOT pointer_text MATCHES "${want_fetch}")
    starlark_offline_fail("starlark_offline_cache_test: the LFS pointer refusal does not name git lfs pull and cargo fetch.\n${pointer_text}")
endif()
if(EXISTS "${pointer_build}/.cargo/config.toml")
    starlark_offline_fail("starlark_offline_cache_test: a pointer left a cargo source replacement in the build directory")
endif()

# The archive itself, when this checkout has it (a machine that ran git lfs pull): an empty
# cache configures, from the vendored crates alone. A CI checkout has the pointer; the
# crates-offline workflow builds from the archive with no network there.
include("${REPO_ROOT}/cmake/cargo_vendor.cmake")
nexus_cargo_vendor_archive_state("${REPO_ROOT}/vendor/crates/crates.tar" real_state real_oid)
set(vendored_said "the archive is a Git LFS pointer here, so the vendored configure was not run")
if(real_state STREQUAL "archive")
    file(REMOVE_RECURSE "${empty_home}")
    file(MAKE_DIRECTORY "${empty_home}")
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E env
                "CARGO_HOME=${empty_home}"
                "CARGO_NET_OFFLINE=true"
                "${CMAKE_COMMAND}" -S "${REPO_ROOT}/app/starlark" -B "${vendored_build}"
                ${gen_args}
                -DNEXUS_STARLARK_CARGO=${STARLARK_OFFLINE_CARGO}
                -DNEXUS_STARLARK_CARGO_OFFLINE=ON
                -DNEXUS_STARLARK_TESTS=OFF
                -DNEXUS_CARGO_VENDOR=ON
        RESULT_VARIABLE vendored_rc
        OUTPUT_VARIABLE vendored_out
        ERROR_VARIABLE vendored_err)
    if(NOT vendored_rc EQUAL 0)
        starlark_offline_fail("starlark_offline_cache_test: the vendored archive did not configure with an empty CARGO_HOME.\n${vendored_out}\n${vendored_err}")
    endif()
    set(vendored_said "the vendored archive configured with an empty CARGO_HOME")
endif()

starlark_offline_cleanup()
message(STATUS "starlark_offline_cache_test: empty CARGO_HOME refused; host cache passed; LFS pointer refused with git lfs pull; ${vendored_said}")
