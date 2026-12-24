# Engine Layer A3: Post-Quantum C++ Vault (n2-app-3-vault, docs/design/nexus-2-layers.md).
# Standalone fast-building C++17 subtree with zero UI, zero Python/Go/sops/age CLI dependency,
# and zero external crypto library dependency: its hashes come from nexus's own core/crypto.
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

# core/crypto is the one copy of the hashes and signatures the vault calls. Built here when app/vault is configured on
# its own; the unified build has already added core.
if(NOT TARGET nexus_core_crypto)
    set(NEXUS_CORE_TESTS OFF CACHE BOOL "" FORCE)
    set(NEXUS_CORE_MODELS OFF CACHE BOOL "" FORCE)
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../../core" "${CMAKE_CURRENT_BINARY_DIR}/core" EXCLUDE_FROM_ALL)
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
    src/vault_wrap.cpp
    src/redactor.cpp
)
add_library(nexus::app::vault ALIAS nexus_app_vault)
add_library(n2_app_3_vault ALIAS nexus_app_vault)
target_include_directories(nexus_app_vault PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_include_directories(nexus_app_vault PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_compile_options(nexus_app_vault PRIVATE ${vault_warnings})
target_link_libraries(nexus_app_vault PUBLIC nexus_core_crypto nexus_core_platform)
if(WIN32)
    target_link_libraries(nexus_app_vault PUBLIC bcrypt)
endif()

include(cmake/vault_inputs.cmake)
vault_check_link_libraries(nexus_app_vault)

# The server's wrapping-key store for seat keys (include/nexus/vault/wrap_platform.h): the macOS keychain lives here,
# apart from nexus_app_vault, which links nothing outside the C++ library.
add_library(nexus_app_vault_platform STATIC src/wrap_platform.cpp)
if(APPLE)
    target_sources(nexus_app_vault_platform PRIVATE src/wrap_keychain_apple.cpp)
    target_link_libraries(nexus_app_vault_platform PUBLIC "-framework Security" "-framework CoreFoundation")
endif()
target_link_libraries(nexus_app_vault_platform PUBLIC nexus_app_vault)
target_compile_options(nexus_app_vault_platform PRIVATE ${vault_warnings})

add_executable(nexus_vault_probe tests/probe.cpp)
target_link_libraries(nexus_vault_probe PRIVATE nexus_app_vault)
target_compile_options(nexus_vault_probe PRIVATE ${vault_warnings})
if(NOT NEXUS_VAULT_FUZZ)
    vault_add_inputs_check(nexus_vault_probe)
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
