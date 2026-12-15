# Nexus v2 Application Dynamic Module & IOSurface/shm UI Bridge (`app/application`).
# Links A1 Runtime, A11 WindowShell, ui_kit + A13 Starlark (S1/S3/S9), ZERO Prax, and ZERO core window.
cmake_minimum_required(VERSION 3.20)
project(nexus_app_application LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

if(APPLE)
    enable_language(OBJCXX)
    set(CMAKE_OBJCXX_STANDARD 17)
    set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)
endif()

option(APP_BRIDGE_TESTS "Build and register app/application bridge tests" ON)

if(MSVC)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        set(bridge_warnings /W4 /WX /permissive- /utf-8 -Wswitch-enum)
    else()
        set(bridge_warnings /W4 /WX /permissive- /utf-8 /w44061 /w44062)
    endif()
else()
    set(bridge_warnings -Wall -Wextra -Wpedantic -Wswitch-enum -Werror)
endif()

if(NOT TARGET nexus_app_runtime)
    set(NEXUS_CORE_TESTS OFF CACHE BOOL "" FORCE)
    set(NEXUS_CORE_MODELS OFF CACHE BOOL "" FORCE)
    set(NEXUS_APP_TESTS OFF CACHE BOOL "" FORCE)
    set(NEXUS_APP_MODELS OFF CACHE BOOL "" FORCE)
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CURRENT_BINARY_DIR}/app_build" EXCLUDE_FROM_ALL)
endif()
if(NOT TARGET nexus_app_window)
    set(APP_WINDOW_TESTS OFF CACHE BOOL "" FORCE)
    set(APP_WINDOW_MODELS OFF CACHE BOOL "" FORCE)
    set(APP_SYNC_TESTS OFF CACHE BOOL "" FORCE)
    set(APP_SYNC_MODELS OFF CACHE BOOL "" FORCE)
    set(APP_STORE_TESTS OFF CACHE BOOL "" FORCE)
    set(APP_STORE_MODELS OFF CACHE BOOL "" FORCE)
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../window" "${CMAKE_CURRENT_BINARY_DIR}/window_build" EXCLUDE_FROM_ALL)
endif()
if(NOT TARGET nexus_ui_kit)
    set(APP_UI_KIT_TESTS OFF CACHE BOOL "" FORCE)
    set(APP_UI_KIT_MODELS OFF CACHE BOOL "" FORCE)
    set(NEXUS_STARLARK_TESTS OFF CACHE BOOL "" FORCE)
    set(NEXUS_STARLARK_MODELS OFF CACHE BOOL "" FORCE)
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../ui_kit" "${CMAKE_CURRENT_BINARY_DIR}/ui_kit_build" EXCLUDE_FROM_ALL)
endif()

set(bridge_sources
    application_abi.h
    handover_envelope.h
    handover_envelope.cpp
    overlay_controller.h
    overlay_controller.cpp
    surface_bridge.h
    frame_rasterizer.h
    frame_rasterizer.cpp
    application_module.h
    application_module.cpp
)
if(APPLE)
    list(APPEND bridge_sources overlay_mac.mm surface_bridge_mac.mm)
else()
    list(APPEND bridge_sources surface_bridge_linux.cpp)
endif()

add_library(nexus_app_bridge STATIC ${bridge_sources})
target_include_directories(nexus_app_bridge PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/../.."
    "${CMAKE_CURRENT_SOURCE_DIR}/../../core"
    "${CMAKE_CURRENT_SOURCE_DIR}/..")
target_link_libraries(nexus_app_bridge PUBLIC
    nexus_app_runtime
    nexus_app_window
    nexus_ui_kit
    nexus_core_window
    nexus_core_interface
    nexus_core_platform)
if(APPLE)
    target_link_libraries(nexus_app_bridge PUBLIC
        "-framework IOSurface"
        "-framework AppKit"
        "-framework CoreGraphics"
        "-framework Foundation")
    set_source_files_properties(overlay_mac.mm surface_bridge_mac.mm PROPERTIES
        COMPILE_OPTIONS "-fobjc-arc")
endif()
target_compile_options(nexus_app_bridge PRIVATE ${bridge_warnings})

add_library(nexus_application_bridge SHARED application_dso_entry.cpp)
set_target_properties(nexus_application_bridge PROPERTIES
    OUTPUT_NAME "nexus_application"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
target_compile_definitions(nexus_application_bridge PRIVATE NEXUS_APP_MODULE_EXPORTS)
target_link_libraries(nexus_application_bridge PRIVATE nexus_app_bridge)
target_compile_options(nexus_application_bridge PRIVATE ${bridge_warnings})

if(APPLE)
    set(_app_copy_name "application.dylib")
elseif(WIN32)
    set(_app_copy_name "application.dll")
else()
    set(_app_copy_name "application.so")
endif()

add_custom_command(TARGET nexus_application_bridge POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "$<TARGET_FILE:nexus_application_bridge>"
        "${CMAKE_CURRENT_BINARY_DIR}/${_app_copy_name}"
    COMMENT "Stage ${_app_copy_name} alongside libnexus_application")

if(APPLE)
    add_custom_command(TARGET nexus_application_bridge POST_BUILD
        COMMAND /usr/bin/codesign --force --sign - --timestamp=none "$<TARGET_FILE:nexus_application_bridge>"
        COMMAND /usr/bin/codesign --force --sign - --timestamp=none "${CMAKE_CURRENT_BINARY_DIR}/${_app_copy_name}"
        COMMENT "Ad-hoc sign libnexus_application.dylib and application.dylib")
endif()

if(APP_BRIDGE_TESTS)
    enable_testing()
    add_executable(application_bridge_test tests/application_bridge_test.cpp)
    add_dependencies(application_bridge_test nexus_application_bridge)
    target_include_directories(application_bridge_test PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/.."
        "${CMAKE_CURRENT_SOURCE_DIR}/../.."
        "${CMAKE_CURRENT_SOURCE_DIR}/../../core")
    target_compile_definitions(application_bridge_test PRIVATE
        NEXUS_BRIDGE_DSO_PATH="$<TARGET_FILE:nexus_application_bridge>"
        NEXUS_BRIDGE_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/../..")
    target_link_libraries(application_bridge_test PRIVATE
        nexus_app_bridge
        nexus_core_window
        nexus_core_interface
        nexus_core_platform)
    target_compile_options(application_bridge_test PRIVATE ${bridge_warnings})
    add_test(NAME application_bridge_test COMMAND application_bridge_test)
    set_tests_properties(application_bridge_test PROPERTIES TIMEOUT 30)

    add_executable(application_security_test tests/application_security_test.cpp)
    target_include_directories(application_security_test PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/.."
        "${CMAKE_CURRENT_SOURCE_DIR}/../.."
        "${CMAKE_CURRENT_SOURCE_DIR}/../../core")
    target_link_libraries(application_security_test PRIVATE
        nexus_app_bridge
        nexus_core_window
        nexus_core_interface
        nexus_core_platform)
    target_compile_options(application_security_test PRIVATE ${bridge_warnings})
    add_test(NAME application_security_test COMMAND application_security_test)
    set_tests_properties(application_security_test PROPERTIES TIMEOUT 30)
endif()
