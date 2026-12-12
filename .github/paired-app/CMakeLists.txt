# Each macOS job checks two layers that share a library. Build that library once, as in the
# unified application, and give each layer its own CTest directory and nonempty selection.
# Linux still configures each standalone project under both GCC and Clang.
cmake_minimum_required(VERSION 3.20)
project(nexus_paired_app LANGUAGES CXX)
enable_testing()

set(app "${CMAKE_CURRENT_SOURCE_DIR}/../../app")
if(NEXUS_PAIR STREQUAL "edges")
    # Jobs pulls in core's C and Objective-C++ dependencies as well.
    enable_language(C)
    if(APPLE)
        enable_language(OBJCXX)
    endif()
    add_subdirectory("${app}/jobs" jobs)
    add_subdirectory("${app}/edges" edges)
elseif(NEXUS_PAIR STREQUAL "security")
    add_subdirectory("${app}/wall" wall)
    add_subdirectory("${app}/users" users)
else()
    message(FATAL_ERROR "Expected -DNEXUS_PAIR=edges or -DNEXUS_PAIR=security")
endif()
