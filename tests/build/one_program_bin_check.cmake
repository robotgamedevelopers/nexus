# build_unit_one_program_bin: bin/ ships one program (docs/builds.md "One program"; Glenn, 2026-11-30: "ONE BINARY").
# one_program_check.cmake sees executable targets; a helper built by a custom command (go build, cargo) is not one, so
# this reads what the build put in bin/ itself. Every entry named nexus or nexus-* in BIN (a build tree, where the
# helpers are beside nexus, or a stage's bin/) is one of:
#   - the program (nexus, a file on Linux; on macOS bin/nexus is a link to Nexus.app/Contents/MacOS/Nexus),
#   - a link that leads to the program: its other names, the Go helpers (bin/nexus-reserve -> nexus) among them,
#   - not executable (a helper's .LICENSE), or
#   - on the list below, which only shrinks: each program on it is to fold into the one program.
# Anything else, a Go helper built as a program of its own above all, fails the check.
#   cmake -DBIN=<build or stage bin> [-DPROGRAM=<the program>] -P one_program_bin_check.cmake
# PROGRAM defaults to BIN/nexus, else BIN/Nexus.app/Contents/MacOS/Nexus (a macOS build tree).
set(allowed
    nexus-sops              # the vault's sops (tools/secrets/deps), a third-party Go program: to fold in
    nexus-age-keygen        # the vault's age-keygen (tools/secrets/deps), a third-party Go program: to fold in
    nexus-policy            # the policy engine (Rust, policy/engine): folding in (rowan/fold-policy-engine)
    nexus-claude-auth       # a script the Claude driver runs (drivers/claude), not a compiled program
    nexus-server-leaky      # a test's alone (tests/link), EXCLUDE_FROM_ALL and never staged
    nexus-roadmap           # Go, tools/roadmap: folding into tools/nexusgo
    nexus-cairn             # Go, tools/cairn: folding into tools/nexusgo
    nexus-config            # Go, tools/config: folding into tools/nexusgo
    nexus-tools             # Go, tools/toolkit: folding into tools/nexusgo
)
if(NOT BIN OR NOT IS_DIRECTORY "${BIN}")
    message(FATAL_ERROR "one_program_bin: BIN (${BIN}) is not a folder")
endif()
if(NOT PROGRAM)
    if(EXISTS "${BIN}/nexus" AND NOT IS_SYMLINK "${BIN}/nexus")
        set(PROGRAM "${BIN}/nexus")
    else()
        set(PROGRAM "${BIN}/Nexus.app/Contents/MacOS/Nexus")
        if(IS_SYMLINK "${BIN}/nexus")
            file(REAL_PATH "${BIN}/nexus" PROGRAM)
        endif()
    endif()
endif()
if(NOT EXISTS "${PROGRAM}")
    message(FATAL_ERROR "one_program_bin: no program at ${PROGRAM}")
endif()
file(REAL_PATH "${PROGRAM}" program_real)
file(GLOB entries RELATIVE "${BIN}" "${BIN}/nexus" "${BIN}/nexus-*")
set(bad "")
set(links 0)
foreach(name IN LISTS entries)
    set(path "${BIN}/${name}")
    if(IS_DIRECTORY "${path}" AND NOT IS_SYMLINK "${path}")
        continue()
    endif()
    file(REAL_PATH "${path}" real)
    if(real STREQUAL program_real)
        if(IS_SYMLINK "${path}")
            math(EXPR links "${links} + 1")
        endif()
        continue()
    endif()
    if(name IN_LIST allowed OR name MATCHES "\\.LICENSE$")
        continue()
    endif()
    # A file no one can run is not a program (a notice, a record).
    execute_process(COMMAND test -x "${real}" RESULT_VARIABLE not_executable)
    if(NOT not_executable EQUAL 0)
        continue()
    endif()
    list(APPEND bad "${name}")
endforeach()
if(bad)
    list(JOIN bad ", " named)
    message(FATAL_ERROR "one_program_bin:FAIL ${named}: a program of its own in ${BIN} beside nexus. A helper is a verb "
        "of the one program and a link to it in bin/ (a Go helper: tools/nexusgo, src/launch_mode.h kGoVerbs); never a "
        "separate executable (tests/build/one_program_bin_check.cmake)")
endif()
message(STATUS "one program in bin/: ${links} links to ${program_real}, no other program but the shrinking list's")
