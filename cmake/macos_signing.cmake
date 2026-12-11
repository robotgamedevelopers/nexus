# Code signing for the one macOS program, Nexus.app (docs/builds.md "One program"): the window and the server are one
# executable, Contents/MacOS/Nexus, signed as one identity, so a macOS privacy grant is made once, to Nexus.app.
#
# Why the identity matters: macOS privacy (TCC) holds a launchd agent's own process responsible for every child it
# starts, so the AIs' drivers (node, python, codex) read /Volumes and other protected places under the grant of the
# program the launch agent runs, `Nexus server supervise`. TCC records a grant against the program's designated
# requirement, and knows a program outside an application bundle by its path, however it is signed (measured
# 2026-11-29, PR #180: builds/<hash>/bin/nexus-server was a new program in every build, and the Removable Volumes
# dialog that followed each placed build took the keyboard). A program inside a bundle is known by the bundle's
# identifier, wherever the bundle is and through a symbolic link. The one program is the executable of Nexus.app, so
# the launch agent's supervisor, run as Nexus.app/Contents/MacOS/Nexus (or through the bin/nexus-server link to it), is
# known by com.robotgamedevelopers.nexus in every build; the requirement (below) names the identifier and the team, so
# one grant lasts across every build that keeps both. The window, the server, and every helper the server starts (this
# program under other names, or plain child processes) are the one identifier, so the one grant covers them all; the
# separate nexus-server.app of PR #180 is folded into Nexus.app. docs/builds.md ("The privacy grant") has the
# measurements.
#
# NEXUS_MAC_SIGN_IDENTITY picks the identity:
#   empty or "auto" (the default)  the first, by name, of the keychain's valid "Apple Development" identities, if it
#                                  can sign now (a trial signature at configure); otherwise ad hoc, said in a warning
#   "-"                            ad hoc: every build needs the grant again
#   anything else                  that identity (a name or a SHA-1 from `security find-identity -v -p codesigning`)
# A CI run (CI or GITHUB_ACTIONS set) under "auto" signs ad hoc: its builds are tested, never granted.

set(NEXUS_MAC_SIGN_IDENTITY "auto" CACHE STRING
    "Code-signing identity for Nexus.app: auto (an Apple Development identity), - (ad hoc), or a name")
# The one identifier, which is also the bundle's identifier (CMakeLists.txt). Until the one program it was the window's
# alone, and the server was signed apart as com.robotgamedevelopers.nexus-server: a grant made to that server does not
# carry over (docs/builds.md "The privacy grant").
set(NEXUS_SIGN_ID "com.robotgamedevelopers.nexus" CACHE STRING
    "Signing identifier of Nexus.app, the window and the server: macOS privacy grants follow it")

set(NEXUS_MAC_SIGN "-")
set(NEXUS_MAC_SIGN_TEAM "")
set(NEXUS_MAC_SIGN_NAME "ad hoc")

if(NEXUS_MAC_SIGN_IDENTITY STREQUAL "" OR NEXUS_MAC_SIGN_IDENTITY STREQUAL "auto")
    if(DEFINED ENV{CI} OR DEFINED ENV{GITHUB_ACTIONS})
        message(STATUS "nexus: signing ad hoc (a CI run; NEXUS_MAC_SIGN_IDENTITY=auto)")
    else()
        execute_process(COMMAND /usr/bin/security find-identity -v -p codesigning
            RESULT_VARIABLE sec_rc OUTPUT_VARIABLE identities ERROR_QUIET TIMEOUT 30)
        set(found "")
        if(sec_rc EQUAL 0)
            string(REGEX MATCHALL "[0-9A-F]+ \"Apple Development: [^\"]+\"" found "${identities}")
        endif()
        if(found)
            # By name, so the choice is the same whatever order the keychain lists them in.
            set(names "")
            foreach(line IN LISTS found)
                string(REGEX REPLACE "^[0-9A-F]+ \"(.*)\"$" "\\1" name "${line}")
                list(APPEND names "${name}")
            endforeach()
            list(SORT names COMPARE STRING)
            list(GET names 0 NEXUS_MAC_SIGN_NAME)
            # Signed by SHA-1: two certificates of one name (a renewal) would make the name ambiguous.
            foreach(line IN LISTS found)
                string(REGEX REPLACE "^([0-9A-F]+) \"(.*)\"$" "\\1;\\2" parts "${line}")
                list(GET parts 1 name)
                if(name STREQUAL NEXUS_MAC_SIGN_NAME)
                    list(GET parts 0 NEXUS_MAC_SIGN)
                    break()
                endif()
            endforeach()
        endif()
        if(NEXUS_MAC_SIGN STREQUAL "-")
            message(STATUS "nexus: signing ad hoc (no Apple Development identity in the keychain); macOS privacy "
                "grants to Nexus.app last one build (docs/builds.md, \"The privacy grant\")")
        endif()
    endif()
elseif(NEXUS_MAC_SIGN_IDENTITY STREQUAL "-")
    message(STATUS "nexus: signing ad hoc (NEXUS_MAC_SIGN_IDENTITY=-); macOS privacy grants to Nexus.app last one "
        "build")
else()
    set(NEXUS_MAC_SIGN "${NEXUS_MAC_SIGN_IDENTITY}")
    set(NEXUS_MAC_SIGN_NAME "${NEXUS_MAC_SIGN_IDENTITY}")
endif()

# A trial signature, so a keychain that cannot sign now (locked, as from ssh) is found at configure, in one line, not
# as a failed link; and the team the requirement names is read from it.
if(NOT NEXUS_MAC_SIGN STREQUAL "-")
    set(trial "${CMAKE_BINARY_DIR}/nexus-sign-trial")
    file(COPY_FILE /usr/bin/true "${trial}")
    execute_process(COMMAND /usr/bin/codesign --force --sign "${NEXUS_MAC_SIGN}" --timestamp=none "${trial}"
        RESULT_VARIABLE signed OUTPUT_VARIABLE out ERROR_VARIABLE err TIMEOUT 60)
    if(signed EQUAL 0)
        execute_process(COMMAND /usr/bin/codesign -dv "${trial}" RESULT_VARIABLE dv_rc
            ERROR_VARIABLE shown OUTPUT_QUIET TIMEOUT 30)
        if(dv_rc EQUAL 0 AND shown MATCHES "TeamIdentifier=([A-Z0-9]+)")
            set(NEXUS_MAC_SIGN_TEAM "${CMAKE_MATCH_1}")
        endif()
    endif()
    file(REMOVE "${trial}")
    if(NOT signed EQUAL 0 OR NEXUS_MAC_SIGN_TEAM STREQUAL "")
        # codesign's last line, without the file's name: "errSecInternalComponent" for a locked keychain.
        string(STRIP "${err}" err)
        string(REGEX REPLACE ".*\n" "" err "${err}")
        string(REGEX REPLACE "^.*: " "" err "${err}")
        if(err STREQUAL "")
            set(err "the signature names no team")
        endif()
        if(NEXUS_MAC_SIGN_IDENTITY STREQUAL "" OR NEXUS_MAC_SIGN_IDENTITY STREQUAL "auto")
            message(WARNING "nexus: \"${NEXUS_MAC_SIGN_NAME}\" cannot sign here (${err}; a locked keychain, as from "
                "ssh, cannot); signing ad hoc, so macOS privacy grants to Nexus.app last one build. Configure from "
                "a login session, or set NEXUS_MAC_SIGN_IDENTITY=- to say ad hoc is meant.")
            set(NEXUS_MAC_SIGN "-")
            set(NEXUS_MAC_SIGN_TEAM "")
            set(NEXUS_MAC_SIGN_NAME "ad hoc")
        else()
            message(FATAL_ERROR "nexus: NEXUS_MAC_SIGN_IDENTITY \"${NEXUS_MAC_SIGN_IDENTITY}\" cannot sign here "
                "(${err})")
        endif()
    else()
        message(STATUS "nexus: signing Nexus.app with \"${NEXUS_MAC_SIGN_NAME}\" (team "
            "${NEXUS_MAC_SIGN_TEAM})")
    endif()
endif()

# The designated requirement every signature of the one program carries with an identity: the fixed identifier and
# the team alone, so neither a rebuild nor a renewed certificate of the same team changes it. Empty when signing ad hoc.
set(NEXUS_SIGN_REQUIREMENT "")
if(NOT NEXUS_MAC_SIGN STREQUAL "-")
    set(NEXUS_SIGN_REQUIREMENT "designated => identifier \"${NEXUS_SIGN_ID}\" and anchor apple generic and certificate leaf[subject.OU] = \"${NEXUS_MAC_SIGN_TEAM}\"")
endif()

# The one program's signature, after every link, where it is a plain program (a configure without the window: no
# bundle). The app, Nexus.app, is signed the same way once its renderer module is packaged in it
# (cmake/package_client_module.cmake). Hardened runtime is not asked for: TCC does not need it, and its library
# validation would refuse what the server may load. --timestamp=none: signing never reaches the network. Signed before
# the build is staged and placed, so the placed bytes, the tested bytes and the manifest's hash are the same.
function(nexus_sign_program target)
    if(NEXUS_MAC_SIGN STREQUAL "-")
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND /usr/bin/codesign --force --sign - --identifier "${NEXUS_SIGN_ID}" --timestamp=none
                "$<TARGET_FILE:${target}>"
            VERBATIM)
    else()
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND /usr/bin/codesign --force --sign "${NEXUS_MAC_SIGN}" --identifier "${NEXUS_SIGN_ID}"
                --timestamp=none "-r=${NEXUS_SIGN_REQUIREMENT}" "$<TARGET_FILE:${target}>"
            VERBATIM)
    endif()
endfunction()
