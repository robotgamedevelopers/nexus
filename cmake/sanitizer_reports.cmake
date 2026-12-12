# NEXUS_SANITIZER_REPORTS (nexus-build's linux-asan): every executable of this configure gets the sanitizers' default
# options built in (tests/sanitizer_defaults.c), so that each ASan, LeakSanitizer and UBSan report, from any program,
# goes to a file of its own under NEXUS_SANITIZER_REPORT_DIR (<build>/sanitizer-reports), whatever environment the
# program was started with: a driver the server starts, or a program a Python test starts with env=, drops
# ASAN_OPTIONS, and its report would otherwise be lost with its stderr. .github/sanitizers.sh empties the directory
# before its run and fails on any file in it after. The libFuzzer targets keep their reports on stderr, where libFuzzer
# reads them (.github/journal-fuzz.sh), and do not get it. Included after cmake/one_program.cmake, which lists every
# executable target (nexus_all_targets).
option(NEXUS_SANITIZER_REPORTS "Build the sanitizers' report directory into every program (a sanitizer build)" OFF)
set(NEXUS_SANITIZER_REPORT_DIR "${CMAKE_BINARY_DIR}/sanitizer-reports")
if(NEXUS_SANITIZER_REPORTS)
    if(NOT CMAKE_CXX_FLAGS MATCHES "-fsanitize=")
        message(FATAL_ERROR "nexus: NEXUS_SANITIZER_REPORTS is for a build with -fsanitize= in CMAKE_CXX_FLAGS")
    endif()
    file(MAKE_DIRECTORY "${NEXUS_SANITIZER_REPORT_DIR}")
    add_library(nexus_sanitizer_defaults OBJECT "${PROJECT_SOURCE_DIR}/tests/sanitizer_defaults.c")
    target_compile_definitions(nexus_sanitizer_defaults PRIVATE
        "NEXUS_SANITIZER_REPORT_DIR=\"${NEXUS_SANITIZER_REPORT_DIR}\"")
    set(nexus_sanitizer_programs 0)
    foreach(target IN LISTS nexus_all_targets)
        get_target_property(type ${target} TYPE)
        if(NOT type STREQUAL "EXECUTABLE" OR target MATCHES "_fuzz$")
            continue()
        endif()
        target_sources(${target} PRIVATE $<TARGET_OBJECTS:nexus_sanitizer_defaults>)
        math(EXPR nexus_sanitizer_programs "${nexus_sanitizer_programs} + 1")
    endforeach()
    message(STATUS "Sanitizer reports: ${nexus_sanitizer_programs} programs report to ${NEXUS_SANITIZER_REPORT_DIR}")
endif()
