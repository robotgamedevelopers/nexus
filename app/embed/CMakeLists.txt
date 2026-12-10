# app/embed: libnexus, the embeddable AI library a game's launcher loads at run time (dlopen / LoadLibrary) to run
# AIs whose only tools are the game's (include/nexus_host.h). Linux and macOS; Windows has no game-only mode yet.
#
#   nexus_embed_shared  SHARED  libnexus.so / libnexus.dylib: the product. Exports nexus_abi_version and nexus_get_api
#                          only; every other symbol is hidden, and the C++ runtime is not part of its ABI.
#   nexus_static        STATIC  the same objects, for this directory's tests only
#   nexus_fake_launcher    the example: a tiny launcher that dlopens libnexus and fakes the game DLL's interface
#
# Standalone, like app/drivers: cmake -S app/embed -B build/embed && cmake --build build/embed && ctest -L unit
cmake_minimum_required(VERSION 3.20)
project(nexus_embed LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

if(WIN32)
    message(FATAL_ERROR "app/embed: Windows has no game-only mode yet (no Windows wall); build on Linux or macOS")
endif()

if(CMAKE_CROSSCOMPILING)
    set(tests_default OFF)
else()
    set(tests_default ON)
endif()
option(NEXUS_EMBED_TESTS "Build and register app/embed unit and functional tests" ${tests_default})
option(NEXUS_EMBED_MODELS "Register app/embed TLA+ model and trace checks (requires java and TLA2TOOLS_JAR)" OFF)
option(NEXUS_EMBED_TLC_UNCAPPED "No ctest TIMEOUT on TLA+ model checks" ${NEXUS_TLC_UNCAPPED})

set(nexus_embed_warnings -Wall -Wextra -Wpedantic -Wswitch-enum -Werror)

# app/drivers (and app/store under it), built position-independent and hidden so they live inside libnexus.
if(NOT TARGET nexus_app_drivers)
    set(APP_DRIVERS_TESTS OFF CACHE BOOL "" FORCE)
    set(APP_DRIVERS_MODELS OFF CACHE BOOL "" FORCE)
    set(CMAKE_CXX_VISIBILITY_PRESET hidden)
    set(CMAKE_VISIBILITY_INLINES_HIDDEN ON)
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../drivers" "${CMAKE_CURRENT_BINARY_DIR}/drivers" EXCLUDE_FROM_ALL)
endif()
find_package(Threads REQUIRED)

set(nexus_embed_sources
    include/nexus_host.h
    src/outbox.h
    src/outbox.cpp
    src/secret.h
    src/secret.cpp
    src/proc_tree.h
    src/proc_tree.cpp
    src/mcp_core.h
    src/mcp_core.cpp
    src/mcp_listener.h
    src/mcp_listener.cpp
    src/runtime.h
    src/session.cpp
    src/api.cpp)

add_library(nexus_embed_objects OBJECT ${nexus_embed_sources})
target_include_directories(nexus_embed_objects PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(nexus_embed_objects PUBLIC nexus_app_drivers Threads::Threads)
target_compile_definitions(nexus_embed_objects PRIVATE NEXUS_HOST_BUILD)
target_compile_options(nexus_embed_objects PRIVATE ${nexus_embed_warnings})
set_target_properties(nexus_embed_objects PROPERTIES C_VISIBILITY_PRESET hidden CXX_VISIBILITY_PRESET hidden
                                                     VISIBILITY_INLINES_HIDDEN ON)

add_library(nexus_embed_shared SHARED $<TARGET_OBJECTS:nexus_embed_objects>)
target_link_libraries(nexus_embed_shared PRIVATE nexus_app_drivers Threads::Threads)
set_target_properties(nexus_embed_shared PROPERTIES C_VISIBILITY_PRESET hidden CXX_VISIBILITY_PRESET hidden
                                       VISIBILITY_INLINES_HIDDEN ON OUTPUT_NAME nexus)
if(APPLE)
    target_link_options(nexus_embed_shared PRIVATE "LINKER:-exported_symbol,_nexus_abi_version"
                                      "LINKER:-exported_symbol,_nexus_get_api")
else()
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/nexus.map"
         "{ global: nexus_abi_version; nexus_get_api; local: *; };\n")
    target_link_options(nexus_embed_shared PRIVATE "LINKER:--version-script=${CMAKE_CURRENT_BINARY_DIR}/nexus.map"
                                      "LINKER:--no-undefined" "LINKER:--exclude-libs,ALL")
endif()

add_library(nexus_static STATIC $<TARGET_OBJECTS:nexus_embed_objects>)
target_include_directories(nexus_static PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(nexus_static PUBLIC nexus_app_drivers Threads::Threads)

# The example launcher: C only, loads libnexus by path, links nothing of ours.
add_executable(nexus_fake_launcher examples/fake_launcher.c)
target_include_directories(nexus_fake_launcher PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(nexus_fake_launcher PRIVATE ${CMAKE_DL_LIBS})
target_compile_options(nexus_fake_launcher PRIVATE -Wall -Wextra -Wpedantic -Werror)
add_dependencies(nexus_fake_launcher nexus_embed_shared)

if(NEXUS_EMBED_TESTS OR NEXUS_EMBED_MODELS)
    enable_testing()
    add_subdirectory(tests)
endif()
if(NEXUS_EMBED_MODELS)
    add_subdirectory(models)
endif()
