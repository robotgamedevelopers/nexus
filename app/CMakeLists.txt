# nexus application, layer A1 (docs/design/nexus-2-layers.md, "A1 Application runtime"): the dynamic application module,
# core interface client, compatibility manifest, and host launcher, built cleanly atop core/ without pulling Prax or
# any Node/TypeScript/Python runtime.
cmake_minimum_required(VERSION 3.20)
project(nexus_app VERSION 1.0.17 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

if(CMAKE_CROSSCOMPILING)
    set(tests_default OFF)
else()
    set(tests_default ON)
endif()
option(NEXUS_APP_TESTS "Build and register app A1 unit and functional tests" ${tests_default})
option(NEXUS_APP_MODELS "Register app A1 TLA+ model checks (needs java and TLA2TOOLS_JAR)" OFF)
option(NEXUS_TLC_UNCAPPED "No ctest TIMEOUT on a model check" OFF)

# Reuse core's kernel libraries standalone without registering core's test/model suite inside app's ctest run.
set(NEXUS_CORE_TESTS OFF CACHE BOOL "" FORCE)
set(NEXUS_CORE_MODELS OFF CACHE BOOL "" FORCE)
add_subdirectory(../core core_build EXCLUDE_FROM_ALL)

if(MSVC)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
        set(app_warnings /W4 /WX /permissive- /utf-8 -Wswitch-enum)
    else()
        set(app_warnings /W4 /WX /permissive- /utf-8 /we4061 /we4062)
    endif()
else()
    set(app_warnings -Wall -Wextra -Wpedantic -Werror -Wswitch-enum)
endif()

add_library(nexus_app_runtime STATIC
    runtime/abi.h
    runtime/loader.h
    runtime/loader.cpp
    runtime/runtime.h
    runtime/runtime.cpp)
target_include_directories(nexus_app_runtime PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(nexus_app_runtime PUBLIC nexus_core_interface nexus_core_platform ${CMAKE_DL_LIBS})
target_compile_options(nexus_app_runtime PRIVATE ${app_warnings})

add_library(nexus_application SHARED runtime/application_entry.cpp)
target_compile_definitions(nexus_application PRIVATE
    NEXUS_APP_MODULE_EXPORTS
    NEXUS_APP_VERSION_STR="${PROJECT_VERSION}")
target_link_libraries(nexus_application PRIVATE nexus_app_runtime)
target_compile_options(nexus_application PRIVATE ${app_warnings})
set_target_properties(nexus_application PROPERTIES
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")

add_executable(nexus_app_host runtime/main.cpp)
target_compile_definitions(nexus_app_host PRIVATE
    NEXUS_DEFAULT_APP_MODULE="$<TARGET_FILE_NAME:nexus_application>")
target_link_libraries(nexus_app_host PRIVATE nexus_app_runtime)
target_compile_options(nexus_app_host PRIVATE ${app_warnings})
set_target_properties(nexus_app_host PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")

# ---- Standing app line budget & runtime hygiene checks ----

add_custom_target(build_unit_app_size ALL
    COMMAND ${CMAKE_COMMAND} -DROOT=${CMAKE_CURRENT_SOURCE_DIR} -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/app_size.cmake
    COMMENT "build_unit_app_size: app lines against budget.txt")

include(cmake/app_inputs.cmake)
app_check_link_libraries(nexus_app_runtime)
app_check_link_libraries(nexus_application)
app_check_link_libraries(nexus_app_host)
app_add_inputs_check(${CMAKE_CURRENT_SOURCE_DIR} nexus_application nexus_app_host)

if(NEXUS_APP_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
if(NEXUS_APP_MODELS)
    enable_testing()
    add_subdirectory(models)
endif()
