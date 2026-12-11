cmake_minimum_required(VERSION 3.20)
project(nexus_tools_secrets LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        set(secrets_warnings /W4 /WX /permissive- /utf-8)
    else()
        set(secrets_warnings /W4 /WX /permissive- /utf-8)
    endif()
else()
    set(secrets_warnings -Wall -Wextra -Wpedantic -Werror)
endif()

if(NOT TARGET nexus_app_vault)
    set(NEXUS_VAULT_TESTS OFF CACHE BOOL "" FORCE)
    set(NEXUS_VAULT_MODELS OFF CACHE BOOL "" FORCE)
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../../../app/vault" "${CMAKE_CURRENT_BINARY_DIR}/vault" EXCLUDE_FROM_ALL)
endif()

add_library(nexus_secrets_cli_lib STATIC
    secrets_cli.h
    secrets_cli.cpp
)
target_include_directories(nexus_secrets_cli_lib PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(nexus_secrets_cli_lib PUBLIC nexus_app_vault)
target_compile_options(nexus_secrets_cli_lib PRIVATE ${secrets_warnings})

add_executable(nexus-secrets main.cpp)
target_link_libraries(nexus-secrets PRIVATE nexus_secrets_cli_lib)
target_compile_options(nexus-secrets PRIVATE ${secrets_warnings})

include(CTest)
if(BUILD_TESTING)
    add_executable(nexus_secrets_cli_test secrets_cli_test.cpp)
    target_link_libraries(nexus_secrets_cli_test PRIVATE nexus_secrets_cli_lib)
    target_compile_options(nexus_secrets_cli_test PRIVATE ${secrets_warnings})
    add_test(NAME nexus_secrets_cli_test COMMAND nexus_secrets_cli_test)
    set_tests_properties(nexus_secrets_cli_test PROPERTIES LABELS unit TIMEOUT 30)
endif()
