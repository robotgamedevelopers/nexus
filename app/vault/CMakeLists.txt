# Engine Layer A3: Post-Quantum C++ Vault (n2-app-3-vault, docs/design/nexus-2-layers.md).
# Standalone fast-building C++17 subtree with zero UI, zero Python/Go/sops/age CLI dependency,
# and zero external crypto library dependency.
cmake_minimum_required(VERSION 3.20)
project(nexus_app_vault LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(CMAKE_CROSSCOMPILING)
    set(tests_default OFF)
else()
    set(tests_default ON)
endif()
option(NEXUS_VAULT_TESTS "Build and register A3 vault unit and functional tests" ${tests_default})
option(NEXUS_VAULT_MODELS "Register A3 vault TLA+ model and trace checks (requires java and TLA2TOOLS_JAR)" OFF)
option(NEXUS_TLC_UNCAPPED "Disable ctest TIMEOUT on TLA+ checks" OFF)
option(SANITIZED "Allow sanitizer runtime shared libraries in build_unit_vault_inputs" OFF)
option(NEXUS_VAULT_FUZZ "Build app/vault LibFuzzer target under fuzz/" OFF)
if(NEXUS_VAULT_FUZZ)
    add_compile_options(-fsanitize=fuzzer-no-link)
endif()

if(MSVC)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
        set(vault_warnings /W4 /WX /permissive- /utf-8 -Wswitch-enum)
    else()
        set(vault_warnings /W4 /WX /permissive- /utf-8 /we4061 /we4062)
    endif()
else()
    set(vault_warnings -Wall -Wextra -Wpedantic -Werror -Wswitch-enum)
endif()

add_library(nexus_app_vault STATIC
    src/crypto_hash.cpp
    src/crypto_aead.cpp
    src/crypto_curve25519.cpp
    src/crypto_mlkem768.cpp
    src/crypto_mldsa65.cpp
    src/fs_durable.cpp
    src/vault_format.cpp
    src/vault_seat.cpp
    src/vault_compat.cpp
    src/redactor.cpp
    src/vault_cli.cpp
)
add_library(nexus::app::vault ALIAS nexus_app_vault)
add_library(n2_app_3_vault ALIAS nexus_app_vault)
target_include_directories(nexus_app_vault PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_include_directories(nexus_app_vault PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_compile_options(nexus_app_vault PRIVATE ${vault_warnings})
if(WIN32)
    target_link_libraries(nexus_app_vault PUBLIC bcrypt)
endif()

include(cmake/vault_inputs.cmake)
vault_check_link_libraries(nexus_app_vault)

add_executable(nexus_vault_probe tests/probe.cpp)
target_link_libraries(nexus_vault_probe PRIVATE nexus_app_vault)
target_compile_options(nexus_vault_probe PRIVATE ${vault_warnings})
if(NOT NEXUS_VAULT_FUZZ)
    vault_add_inputs_check(nexus_vault_probe)
endif()

add_executable(nexus-vault src/vault_cli_main.cpp)
target_link_libraries(nexus-vault PRIVATE nexus_app_vault)
target_compile_options(nexus-vault PRIVATE ${vault_warnings})
vault_check_link_libraries(nexus-vault)
if(NOT NEXUS_VAULT_FUZZ)
    add_custom_target(build_unit_vault_cli_inputs ALL
        COMMAND ${CMAKE_COMMAND} -DPLATFORM=${vault_platform} -DFORMAT=${vault_inputs_format}
                -DTOOL=${vault_inputs_tool} -DSANITIZED=${vault_inputs_sanitized}
                -DBINARY=$<TARGET_FILE:nexus-vault> -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/vault_inputs_check.cmake
        DEPENDS nexus-vault
        COMMENT "build_unit_vault_cli_inputs: verify linked shared libraries of $<TARGET_FILE_NAME:nexus-vault>"
        VERBATIM)
endif()

if(NEXUS_VAULT_TESTS OR NEXUS_VAULT_MODELS)
    enable_testing()
    add_subdirectory(tests)
endif()
if(NEXUS_VAULT_MODELS)
    add_subdirectory(models)
endif()
if(NEXUS_VAULT_FUZZ)
    add_subdirectory(fuzz)
endif()
