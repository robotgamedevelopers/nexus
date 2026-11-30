# Nexus.app is the one program's one signed identity on macOS (docs/builds.md "One program" and "The privacy grant",
# cmake/macos_signing.cmake): run as
# `cmake -DPROGRAM=<nexus-server> -DAPP=<Nexus.app> -DID=<bundle identifier> -P app_identity_check.cmake`, the unit
# test build_unit_app_identity. It fails, loudly, unless the application is signed with that identifier and its
# Info.plist sealed into the signature, the Info.plist names that bundle identifier and LSUIElement (no Dock icon), and
# PROGRAM, the server's compatibility name, resolves to the application's own executable, so the server runs under the
# same identity a privacy grant is made to. build_unit_app_identity_detects runs it on a folder that is not such an
# application, which shows the check can fail.
foreach(v PROGRAM APP ID)
    if(NOT DEFINED ${v} OR "${${v}}" STREQUAL "")
        message(FATAL_ERROR "app_identity:FAIL ${v} is not set")
    endif()
endforeach()
set(program "${APP}/Contents/MacOS/Nexus")
if(NOT EXISTS "${program}" OR NOT EXISTS "${APP}/Contents/Info.plist")
    message(FATAL_ERROR "app_identity:FAIL ${APP} has no Contents/MacOS/Nexus and Contents/Info.plist")
endif()
execute_process(COMMAND /usr/bin/codesign -dv "${APP}" ERROR_VARIABLE signed OUTPUT_QUIET RESULT_VARIABLE code TIMEOUT 30)
if(NOT code EQUAL 0)
    message(FATAL_ERROR "app_identity:FAIL codesign -dv ${APP}: ${signed}")
endif()
if(NOT signed MATCHES "Identifier=${ID}\n" OR NOT signed MATCHES "Info.plist entries=")
    message(FATAL_ERROR "app_identity:FAIL ${APP} is not signed as ${ID} with its Info.plist:\n${signed}")
endif()
execute_process(COMMAND /usr/libexec/PlistBuddy -c "Print :CFBundleIdentifier" -c "Print :LSUIElement"
    "${APP}/Contents/Info.plist" OUTPUT_VARIABLE plist RESULT_VARIABLE code TIMEOUT 30)
if(NOT code EQUAL 0 OR NOT plist STREQUAL "${ID}\ntrue\n")
    message(FATAL_ERROR "app_identity:FAIL ${APP}'s Info.plist does not name ${ID} with LSUIElement: ${plist}")
endif()
file(REAL_PATH "${PROGRAM}" resolved)
file(REAL_PATH "${program}" own)
if(NOT resolved STREQUAL own)
    message(FATAL_ERROR "app_identity:FAIL ${PROGRAM} resolves to ${resolved}, not ${APP}'s executable ${own}")
endif()
message(STATUS "app_identity: ${APP} is ${ID}, LSUIElement, and ${PROGRAM} runs its executable")
