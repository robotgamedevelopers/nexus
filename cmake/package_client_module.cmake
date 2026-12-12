set(plugins "${APP}/Contents/PlugIns")
file(MAKE_DIRECTORY "${plugins}" "${APP}/Contents/Resources")
get_filename_component(name "${MODULE}" NAME)
file(GLOB previous "${plugins}/nexus-client-*.bundle")
foreach(old IN LISTS previous)
    if(NOT old STREQUAL "${plugins}/${name}")
        file(REMOVE "${old}")
    endif()
endforeach()
file(COPY_FILE "${MODULE}" "${plugins}/${name}")
file(COPY_FILE "${MARKER}" "${APP}/Contents/Resources/client-module.txt")
set(kc_args)
if(DEFINED KEYCHAIN AND NOT KEYCHAIN STREQUAL "")
    set(kc_args --keychain "${KEYCHAIN}")
endif()
execute_process(COMMAND /usr/bin/codesign --force --sign "${IDENTITY}" ${kc_args} "${plugins}/${name}" COMMAND_ERROR_IS_FATAL ANY)
# The app is the one program (docs/builds.md "One program"): signed with the one identifier and, with an identity, the
# requirement of that identifier and team/certificate root (cmake/macos_signing.cmake), so a privacy grant to
# Nexus.app lasts across builds and covers the window, server, and interactive terminal shells alike.
set(app_sign --force --sign "${IDENTITY}" ${kc_args} --identifier "${SIGN_ID}" --timestamp=none)
# With an Apple team the host can enforce library validation in dyld. Local
# certificates and ad-hoc builds have no team with which to match the plug-in.
if(NOT "${TEAM}" STREQUAL "")
    list(APPEND app_sign --options runtime)
endif()
if(NOT REQUIREMENT STREQUAL "")
    list(APPEND app_sign "-r=${REQUIREMENT}")
endif()
execute_process(COMMAND /usr/bin/codesign ${app_sign} "${APP}" COMMAND_ERROR_IS_FATAL ANY)
