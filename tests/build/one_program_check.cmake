# build_unit_one_program: nexus is one program (docs/builds.md "One program"; Glenn, 2026-11-30: "The whole point is
# Nexus is single executable"). Every executable target of the configure (programs.txt, written by
# cmake/one_program.cmake: `<target> <its first source>`) is a test, its source under a tests/ folder, or on the list
# below. The list only shrinks: each program on it is to fold into the one program (docs/roadmap.sexp t-one-app). A new
# verb is a mode of the one program (src/launch_mode.h), and what an AI uses is an MCP tool the server serves.
#   cmake -DRECORD=<build>/programs.txt -P one_program_check.cmake
# A script run with -P has no policies set, and before CMake 4 `if(... IN_LIST ...)` is then an error (CMP0057), so
# this failed on Ubuntu 24.04's CMake 3.28, and `nexus server setup` refused the build. The project's minimum sets it.
cmake_minimum_required(VERSION 3.28)
set(allowed
    nexus                   # the one program: Nexus.app's Nexus on macOS, nexus.exe on Windows, nexus on Linux
    nexus_ios               # the iOS app (cmake/ios.cmake)
    nexus_watch_app         # the watch app (cmake/watchos.cmake)
    nexus_watch_relay_host  # the phone's relay host, macOS, not built by default (watch/CMakeLists.txt): to fold in
)
file(STRINGS "${RECORD}" lines)
set(count 0)
set(bad "")
foreach(line IN LISTS lines)
    if(NOT line MATCHES "^([^ ]+) (.*)$")
        message(FATAL_ERROR "${RECORD}: not `<target> <source>`: ${line}")
    endif()
    set(target "${CMAKE_MATCH_1}")
    set(source "${CMAKE_MATCH_2}")
    math(EXPR count "${count} + 1")
    # The watch project also builds its tests as part of the root configure.
    # Do not exempt arbitrary nested tests/ directories.
    if(source MATCHES "^tests/" OR target IN_LIST allowed OR
       "${target} ${source}" MATCHES "^watch_(match watch/tests/match_tool|voice_walk watch/tests/voice_walk|relay_walk watch/tests/relay_walk)[.]cpp$")
        continue()
    endif()
    list(APPEND bad "${target} (${source})")
endforeach()
if(count EQUAL 0)
    message(FATAL_ERROR "${RECORD} names no program")
endif()
if(bad)
    list(JOIN bad ", " named)
    message(FATAL_ERROR "one_program:FAIL ${named}: a program of its own beside nexus. Make it a mode of the one "
        "program (src/launch_mode.h, `nexus <word> ...`), or for an AI an MCP tool the server serves; never a new "
        "executable (tests/build/one_program_check.cmake)")
endif()
message(STATUS "one program: ${count} executable targets, every one a test or on the list")
