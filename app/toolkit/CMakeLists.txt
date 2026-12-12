# Folded nexus-tools (was the Go helper tools/toolkit). Standalone or under app/.
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    cmake_minimum_required(VERSION 3.20)
    project(nexus_tools LANGUAGES C CXX)
    set(CMAKE_CXX_STANDARD 17)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_CXX_EXTENSIONS OFF)
    if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
        set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
    endif()
    enable_testing()
endif()

if(NOT DEFINED app_warnings)
    if(MSVC)
        set(app_warnings /W4 /WX /permissive- /utf-8)
    else()
        set(app_warnings -Wall -Wextra -Wpedantic -Werror -Wswitch-enum)
    endif()
endif()

set(toolkit_repo "${CMAKE_CURRENT_SOURCE_DIR}/../..")
if(NOT TARGET nexus_core_platform)
    set(NEXUS_CORE_TESTS OFF CACHE BOOL "" FORCE)
    set(NEXUS_CORE_MODELS OFF CACHE BOOL "" FORCE)
    add_subdirectory("${toolkit_repo}/core" core_build EXCLUDE_FROM_ALL)
endif()

set(toolkit_assets_header "${CMAKE_CURRENT_BINARY_DIR}/toolkit_assets.h")
file(GLOB_RECURSE toolkit_asset_inputs CONFIGURE_DEPENDS
    "${toolkit_repo}/tools/toolkit/assets/*")
add_custom_command(
    OUTPUT "${toolkit_assets_header}"
    COMMAND ${CMAKE_COMMAND}
        -DASSET_DIR=${toolkit_repo}/tools/toolkit/assets
        -DOUT=${toolkit_assets_header}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/embed_assets.cmake
    DEPENDS ${toolkit_asset_inputs} ${CMAKE_CURRENT_SOURCE_DIR}/embed_assets.cmake
    VERBATIM)

add_library(nexus_app_toolkit STATIC
    toolkit.cpp
    "${toolkit_assets_header}"
    "${CMAKE_CURRENT_SOURCE_DIR}/../broker/json.cpp")
target_include_directories(nexus_app_toolkit
    PUBLIC "${toolkit_repo}"
    PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_compile_options(nexus_app_toolkit PRIVATE ${app_warnings})
set_target_properties(nexus_app_toolkit PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF)

add_library(nexus_app_toolkit_host STATIC
    host_runner.h
    host_runner.cpp)
target_link_libraries(nexus_app_toolkit_host PUBLIC nexus_app_toolkit nexus_core_platform)
target_compile_options(nexus_app_toolkit_host PRIVATE ${app_warnings})
set_target_properties(nexus_app_toolkit_host PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF)

add_executable(nexus-tools main.cpp)
target_link_libraries(nexus-tools PRIVATE nexus_app_toolkit_host)
target_compile_options(nexus-tools PRIVATE ${app_warnings})
set_target_properties(nexus-tools PROPERTIES
    OUTPUT_NAME "nexus-tools"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF)

set(_toolkit_tests OFF)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    set(_toolkit_tests ON)
elseif(NEXUS_APP_TESTS)
    set(_toolkit_tests ON)
endif()
if(_toolkit_tests AND NOT CMAKE_CROSSCOMPILING)
    add_executable(app_toolkit_test tests/toolkit_test.cpp)
    target_link_libraries(app_toolkit_test PRIVATE nexus_app_toolkit_host)
    target_compile_options(app_toolkit_test PRIVATE ${app_warnings})
    target_compile_definitions(app_toolkit_test PRIVATE NEXUS_REPO_ROOT="${toolkit_repo}")
    set_target_properties(app_toolkit_test PROPERTIES
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF)
    add_test(NAME app_toolkit_test COMMAND app_toolkit_test)
    set_tests_properties(app_toolkit_test PROPERTIES LABELS unit TIMEOUT 30)
endif()
