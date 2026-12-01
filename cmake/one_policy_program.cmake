# The build ships no nexus-policy program of its own (Glenn, 2026-11-30: "ONE BINARY"): the Starlark engine is a
# static library linked into the one program, and `nexus policy <verb>` is its command line (src/policy/cli.h).
#
#   cmake -DBUILD=<build dir> -DCRATE=<policy/native> [-DEXPECT=<the link's target>] -P one_policy_program.cmake
#
# Fails (`one_policy_program:FAIL <why>`) when the crate would build a program (a [[bin]] in Cargo.toml, or
# src/main.rs or src/bin/, which Cargo builds as programs by themselves), or when the build tree holds a nexus-policy
# that is not a link: beside the program, in bin/, or inside Nexus.app. With EXPECT, the build tree's nexus-policy must
# be a link to it. Run after the link is made (CMakeLists.txt, the nexus-policy target) and as a unit test
# (build_unit_one_policy_program, with its planted witness build_unit_one_policy_program_detects).

set(problems "")
if(NOT DEFINED BUILD OR NOT DEFINED CRATE)
    message(FATAL_ERROR "one_policy_program:FAIL give -DBUILD=<build dir> and -DCRATE=<policy/native>")
endif()

file(READ "${CRATE}/Cargo.toml" manifest)
if(manifest MATCHES "\\[\\[bin\\]\\]")
    list(APPEND problems "${CRATE}/Cargo.toml has a [[bin]]: the engine builds no program of its own")
endif()
foreach(path IN ITEMS "${CRATE}/src/main.rs" "${CRATE}/src/bin")
    if(EXISTS "${path}")
        list(APPEND problems "${path} exists, and Cargo builds it as a program of its own")
    endif()
endforeach()

set(candidates "${BUILD}/nexus-policy" "${BUILD}/nexus-policy.exe" "${BUILD}/bin/nexus-policy"
    "${BUILD}/bin/nexus-policy.exe" "${BUILD}/Nexus.app/Contents/MacOS/nexus-policy")
foreach(path IN LISTS candidates)
    if(IS_SYMLINK "${path}")
        continue()
    endif()
    if(EXISTS "${path}")
        list(APPEND problems "${path} is a program of its own, not a link to the one program")
    endif()
endforeach()

if(DEFINED EXPECT AND NOT EXPECT STREQUAL "")
    set(link "${BUILD}/nexus-policy")
    if(NOT IS_SYMLINK "${link}")
        list(APPEND problems "${link} is missing: the build makes it, a link to ${EXPECT}")
    else()
        file(READ_SYMLINK "${link}" target)
        if(NOT target STREQUAL EXPECT)
            list(APPEND problems "${link} leads to ${target}, not to the one program (${EXPECT})")
        endif()
    endif()
endif()

if(problems)
    list(JOIN problems "; " said)
    message(FATAL_ERROR "one_policy_program:FAIL ${said}")
endif()
message(STATUS "one_policy_program: ok, no nexus-policy program of its own in ${BUILD}")
