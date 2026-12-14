# The stand-in project of build_unit_pinned_rust_project (tests/build/pinned_rust_project_check.cmake): the
# repository's own cmake/policy.cmake, configured with no compiler and its C++ libraries left out, and every cargo
# command it would run written to cargo-commands.txt. STAND_FOR_WINDOWS makes the configure take itself for one on
# Windows, which is the one thing about a Windows runner the check cannot plant from outside.
cmake_minimum_required(VERSION 3.28)
project(pinned_rust_project LANGUAGES NONE)
if(NOT REPOSITORY)
    message(FATAL_ERROR "pinned_rust_project: give -DREPOSITORY=<the repository>")
endif()
set(PROJECT_SOURCE_DIR "${REPOSITORY}")
if(STAND_FOR_WINDOWS)
    set(CMAKE_HOST_WIN32 1)
endif()
# cmake/policy.cmake's libraries are C++, which this project has none of: only its cargo commands are wanted.
function(add_library)
endfunction()
function(add_dependencies)
endfunction()
function(set_target_properties)
endfunction()
function(target_include_directories)
endfunction()
function(target_compile_options)
endfunction()
function(target_link_libraries)
endfunction()
include("${REPOSITORY}/cmake/policy.cmake")
# As CMakeLists.txt asks for policy_unit_native's command.
nexus_policy_cargo(policy_native_test_command test --release --locked --lib
    --manifest-path "${policy_crate}/Cargo.toml" --target-dir "${policy_cargo_target}")
file(WRITE "${CMAKE_BINARY_DIR}/cargo-commands.txt"
    "build: ${policy_build_command}\nits tests: ${policy_native_tests}\ntest: ${policy_native_test_command}\n")
