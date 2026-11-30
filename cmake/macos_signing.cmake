# Code signing for the macOS programs: nexus.app and nexus-server.
#
# Why nexus-server is signed: macOS privacy (TCC) holds a launchd agent's own process responsible for every child it
# starts, so the AIs' drivers (node, python, codex) read /Volumes and other protected places under nexus-server's grant
# (Full Disk Access, Removable Volumes). TCC records a grant against the program's designated requirement, and keys a
# program outside a bundle by its path, which is builds/<hash>/bin/...: every build is a new program to TCC, however
# it is signed (measured 2026-11-29). A bundle is keyed by its bundle identifier, so the supervisor runs as the
# nexus-server.app copy (nexus_server_bundle below), and the requirement names the identifier and the team, so one
# grant lasts across every build that keeps both. docs/builds.md ("The privacy grant") has the measurements.
#
# NEXUS_MAC_SIGN_IDENTITY picks the identity:
#   empty or "auto" (the default)  the first, by name, of the keychain's valid "Apple Development" identities, if it
#                                  can sign now (a trial signature at configure); otherwise ad hoc, said in a warning
#   "-"                            ad hoc: every build needs the grant again
#   anything else                  that identity (a name or a SHA-1 from `security find-identity -v -p codesigning`)
# A CI run (CI or GITHUB_ACTIONS set) under "auto" signs ad hoc: its builds are tested, never granted.

set(NEXUS_MAC_SIGN_IDENTITY "auto" CACHE STRING
    "Code-signing identity for nexus.app and nexus-server: auto (an Apple Development identity), - (ad hoc), or a name")
set(NEXUS_SERVER_SIGN_ID "com.robotgamedevelopers.nexus-server" CACHE STRING
    "Signing identifier for nexus-server: macOS privacy grants follow it")

set(NEXUS_MAC_SIGN "-")
set(NEXUS_MAC_SIGN_TEAM "")
set(NEXUS_MAC_SIGN_NAME "ad hoc")

if(NEXUS_MAC_SIGN_IDENTITY STREQUAL "" OR NEXUS_MAC_SIGN_IDENTITY STREQUAL "auto")
    if(DEFINED ENV{CI} OR DEFINED ENV{GITHUB_ACTIONS})
        message(STATUS "nexus: signing ad hoc (a CI run; NEXUS_MAC_SIGN_IDENTITY=auto)")
    else()
        execute_process(COMMAND /usr/bin/security find-identity -v -p codesigning
            OUTPUT_VARIABLE identities ERROR_QUIET TIMEOUT 30)
        string(REGEX MATCHALL "[0-9A-F]+ \"Apple Development: [^\"]+\"" found "${identities}")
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
                "grants to nexus-server last one build (docs/builds.md, \"The privacy grant\")")
        endif()
    endif()
elseif(NEXUS_MAC_SIGN_IDENTITY STREQUAL "-")
    message(STATUS "nexus: signing ad hoc (NEXUS_MAC_SIGN_IDENTITY=-); macOS privacy grants to nexus-server last one "
        "build")
else()
    set(NEXUS_MAC_SIGN "${NEXUS_MAC_SIGN_IDENTITY}")
    set(NEXUS_MAC_SIGN_NAME "${NEXUS_MAC_SIGN_IDENTITY}")
endif()

# A trial signature, so a keychain that cannot sign now (locked, as from ssh) is found at configure, in one line, not
# as a failed link; and the team the requirement names is read from it.
if(NOT NEXUS_MAC_SIGN STREQUAL "-")
    set(trial ${CMAKE_BINARY_DIR}/nexus-sign-trial)
    file(COPY_FILE /usr/bin/true ${trial})
    execute_process(COMMAND /usr/bin/codesign --force --sign "${NEXUS_MAC_SIGN}" --timestamp=none ${trial}
        RESULT_VARIABLE signed OUTPUT_VARIABLE out ERROR_VARIABLE err TIMEOUT 60)
    if(signed EQUAL 0)
        execute_process(COMMAND /usr/bin/codesign -dv ${trial} ERROR_VARIABLE shown OUTPUT_QUIET TIMEOUT 30)
        if(shown MATCHES "TeamIdentifier=([A-Z0-9]+)")
            set(NEXUS_MAC_SIGN_TEAM "${CMAKE_MATCH_1}")
        endif()
    endif()
    file(REMOVE ${trial})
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
                "ssh, cannot); signing ad hoc, so macOS privacy grants to nexus-server last one build. Configure from "
                "a login session, or set NEXUS_MAC_SIGN_IDENTITY=- to say ad hoc is meant.")
            set(NEXUS_MAC_SIGN "-")
            set(NEXUS_MAC_SIGN_TEAM "")
            set(NEXUS_MAC_SIGN_NAME "ad hoc")
        else()
            message(FATAL_ERROR "nexus: NEXUS_MAC_SIGN_IDENTITY \"${NEXUS_MAC_SIGN_IDENTITY}\" cannot sign here "
                "(${err})")
        endif()
    else()
        message(STATUS "nexus: signing nexus.app and nexus-server with \"${NEXUS_MAC_SIGN_NAME}\" (team "
            "${NEXUS_MAC_SIGN_TEAM})")
    endif()
endif()

# nexus-server's signature, after every link. With an identity: the fixed identifier and a designated requirement of
# that identifier and the team alone, so neither a rebuild nor a renewed certificate of the same team changes it.
# Hardened runtime is not asked for: TCC does not need it, and its library validation would refuse what the server
# may load. --timestamp=none: signing never reaches the network. Signed before the build is staged and placed, so the
# placed bytes, the tested bytes and the manifest's hash are the same.
function(nexus_sign_server target)
    if(NEXUS_MAC_SIGN STREQUAL "-")
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND /usr/bin/codesign --force --sign - --identifier "${NEXUS_SERVER_SIGN_ID}" --timestamp=none
                "$<TARGET_FILE:${target}>"
            VERBATIM)
    else()
        set(requirement "designated => identifier \"${NEXUS_SERVER_SIGN_ID}\" and anchor apple generic and certificate leaf[subject.OU] = \"${NEXUS_MAC_SIGN_TEAM}\"")
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND /usr/bin/codesign --force --sign "${NEXUS_MAC_SIGN}" --identifier "${NEXUS_SERVER_SIGN_ID}"
                --timestamp=none "-r=${requirement}" "$<TARGET_FILE:${target}>"
            VERBATIM)
    endif()
endfunction()

# nexus-server.app beside nexus-server: a copy of the program in a bundle whose identifier is NEXUS_SERVER_SIGN_ID,
# signed as above, with LSBackgroundOnly (it never shows in the Dock and never activates). The launchd supervisor
# runs as this copy (src/server/home.h kServerBundleProgram) because TCC records a program outside a bundle by its
# path, whatever its signature: builds/<hash>/bin/nexus-server was a new program to TCC in every build, and the
# Removable Volumes dialog that followed each placed build took the keyboard from the person (measured 2026-11-29,
# docs/builds.md "The privacy grant"). A bundle is recorded by its identifier and requirement, so one grant lasts.
# The stage copies it into the build's bin/ beside nexus-server (docs/builds.md).
function(nexus_server_bundle target)
    set(app "${CMAKE_CURRENT_BINARY_DIR}/${target}.app")
    set(plist "${CMAKE_CURRENT_BINARY_DIR}/${target}-Info.plist")
    configure_file("${CMAKE_CURRENT_SOURCE_DIR}/cmake/server_Info.plist.in" "${plist}" @ONLY)
    if(NEXUS_MAC_SIGN STREQUAL "-")
        set(sign --sign - --identifier "${NEXUS_SERVER_SIGN_ID}")
    else()
        set(sign --sign "${NEXUS_MAC_SIGN}" --identifier "${NEXUS_SERVER_SIGN_ID}"
            "-r=designated => identifier \"${NEXUS_SERVER_SIGN_ID}\" and anchor apple generic and certificate leaf[subject.OU] = \"${NEXUS_MAC_SIGN_TEAM}\"")
    endif()
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E rm -rf "${app}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${app}/Contents/MacOS"
        COMMAND ${CMAKE_COMMAND} -E copy "${plist}" "${app}/Contents/Info.plist"
        COMMAND ${CMAKE_COMMAND} -E copy "$<TARGET_FILE:${target}>" "${app}/Contents/MacOS/nexus-server"
        COMMAND /usr/bin/codesign --force ${sign} --timestamp=none "${app}"
        VERBATIM)
endfunction()
