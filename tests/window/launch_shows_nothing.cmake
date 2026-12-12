# window_functional_launch_shows_nothing: the real nexus launched as its login item launches it shows nothing
# (launch_watch.mm). The fixture home's client profile is the shipped one with the overlay bound to Control-Option-
# Shift-Command-F19, which nobody presses, and the startup sound silent, so that the launch takes no key and makes no
# sound on the desktop it runs on.
#   cmake -DTOOL=<nexus server tool> -DNEXUS=<nexus executable> -DWATCH=<nexus_launch_watch> -DRULES=<policy/rules>
#         -DROOT=<work dir> -P launch_shows_nothing.cmake
foreach(v TOOL NEXUS WATCH RULES ROOT)
    if(NOT DEFINED ${v} OR "${${v}}" STREQUAL "")
        message(FATAL_ERROR "launch_shows_nothing: ${v} is not set")
    endif()
endforeach()
file(REMOVE_RECURSE "${ROOT}")
file(MAKE_DIRECTORY "${ROOT}/rules" "${ROOT}/home/.nexus/client")
file(COPY "${RULES}/commands.star" "${RULES}/client" DESTINATION "${ROOT}/rules")
file(COPY_FILE "${RULES}/client.star" "${ROOT}/rules/client.star")
file(READ "${RULES}/config.json" config)
string(JSON config SET "${config}" overlay_hotkey [[{"code":"F19","modifiers":"Command+Shift+Alt+Control"}]])
string(JSON config SET "${config}" sounds startup [[{"gain":0}]])
file(WRITE "${ROOT}/rules/config.json" "${config}")
execute_process(COMMAND "${TOOL}" apply client "${ROOT}/rules" "${ROOT}/home/.nexus/client" COMMAND_ERROR_IS_FATAL ANY)
if(NOT EXISTS "${ROOT}/home/.nexus/client/policy.bundle.json")
    message(FATAL_ERROR "launch_shows_nothing: applying the fixture profile wrote no policy.bundle.json")
endif()
execute_process(COMMAND "${WATCH}" "${NEXUS}" "${ROOT}/home" 3 RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "launch_shows_nothing: nexus showed something at launch, or made nothing (${rc})")
endif()
file(REMOVE_RECURSE "${ROOT}")
