# What every test's environment holds, set once every test is registered (CMakeLists.txt includes this last).
#
# NEXUS_HOUSEKEEPING=off (src/server/housekeeping.h kScheduledVariable): no server a test starts keeps house on its
# timer or for low space. Each such run scans the machine's temporary directories; on a disk under its low mark every
# test server started one, and they piled up past their servers (mini-m5, 2026-12-03: 491 at once, load 147). A run a
# test asks for by name still runs, and the housekeeping tests drive the schedule directly (housekeeping_test).
#
# NEXUS_SILENT=1 (src/ui_audio_output.h uiAudioSilenced): no window a test starts, screenshot or live, plays a cue or
# posts a system notification on the machine it runs on: tests and benches make no sound and show nothing (2026-12-04:
# the owner heard a bench's open cues from its speaker). tests/window/test_ui_audio_output.cpp checks this line is here.

function(nexus_test_env_collect dir out)
    get_property(tests DIRECTORY "${dir}" PROPERTY TESTS)
    set(found "")
    foreach(test IN LISTS tests)
        list(APPEND found "${dir}|${test}")
    endforeach()
    get_property(subdirs DIRECTORY "${dir}" PROPERTY SUBDIRECTORIES)
    foreach(sub IN LISTS subdirs)
        nexus_test_env_collect("${sub}" more)
        list(APPEND found ${more})
    endforeach()
    set(${out} "${found}" PARENT_SCOPE)
endfunction()

nexus_test_env_collect("${CMAKE_CURRENT_SOURCE_DIR}" nexus_test_env_every)
foreach(entry IN LISTS nexus_test_env_every)
    string(REPLACE "|" ";" entry "${entry}")
    list(GET entry 0 dir)
    list(GET entry 1 name)
    set_property(TEST "${name}" DIRECTORY "${dir}" APPEND PROPERTY ENVIRONMENT
        "NEXUS_HOUSEKEEPING=off" "NEXUS_SILENT=1")
endforeach()
