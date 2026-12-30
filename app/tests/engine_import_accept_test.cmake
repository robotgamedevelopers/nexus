# Row 5.8: the acceptance run on the made-up v1 (app/migration/tests/importer_v1_fixture.h make_v1_whole), as it is
# run on a copy of a real one.
#   - the counts and checksums of the import are those of engine_import_accept.py, which reads v1's files itself
#   - they are not once a note of v1 has changed: the comparison can fail
#   - so are a second made-up v1's conversations, in the vendors' homes, and its memories (importer_homes_fixture.h)
#   - released, a reply to an imported message reaches its sender and every wake is sent at its time
# Run as `cmake -DENGINE=<nexus-engine> -DACCEPT=<app_engine_import_accept> -DCOUNT=<the .py> -DWORK=<a directory>
#         -P engine_import_accept_test.cmake`.
cmake_minimum_required(VERSION 3.20)
find_program(PYTHON3 python3 REQUIRED)
set(v1 "${WORK}/v1")
set(to "${WORK}/v2")
file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}")

function(run what out)
    execute_process(COMMAND ${ARGN} RESULT_VARIABLE rc OUTPUT_VARIABLE o ERROR_VARIABLE e)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "engine_import_accept_test: ${what} exited ${rc}: ${o}${e}")
    endif()
    set(${out} "${o}" PARENT_SCOPE)
endfunction()

run("the fixture" ignored "${ACCEPT}" fixture "${v1}")
run("the import" ignored "${ENGINE}" import --from "${v1}" --to "${to}" --home "${v1}-home" --client "${v1}-client")
run("v1's counts" v1_counts "${PYTHON3}" -I "${COUNT}" "${v1}" "${v1}-home" "${v1}-client")
run("the import's counts" v2_counts "${ACCEPT}" counts "${to}")
if(NOT v1_counts STREQUAL v2_counts)
    message(FATAL_ERROR "engine_import_accept_test: the counts differ:\n--- v1\n${v1_counts}--- the import\n${v2_counts}")
endif()
# The two agree on something: every kind the made-up v1 holds.
foreach(line "sessions 6 next 7" "tabs 3 1 main 1 2 names " "left_out cleared 3 tabs 2 mail 1 settings 1 goals 1 unsent 1 cut 0\n" "entries person 8 ai 11 notice 9 tool 3 bus 10" "settings 6\n" "setting_goal 1 " "no_ai 0 " "messages 10 delivered 7 returned 0 held 3 "
             "notes 2 taken 1 files 1 bytes 17 " "wakes 2 repeating 1 " "owed sessions 2 open 2 waiting 6 queued 3 working 0"
             "duty 2 off 1 " "ended_work 2 " "own_work 3 next 4 " "credits 1 "
             "session_facts goals 2 names 2 archived 1 automatic 1 clean 0 " "notes_off ais 1 kinds 2 " " changes 2 " "window_drafts 2 " "window_held 1 " "quiet_default 0\n" "quiet 1 " "secrets 15 "
             "driver_launch 2 " "reserve capacity 8 "
             "files cairn 3 " "files fleet-config 5 " "files nexus-config/credentials.json 1 " "files nova-registry.json 1 "
             "files services.json 1 " "files ssh-identities.json 1 " "files tool-grants 1 " "left_behind 5 " "asked_every 7\n" "identities 1 " " ais 2 without_definition 0\n")
    string(FIND "${v1_counts}" "${line}" at)
    if(at EQUAL -1)
        message(FATAL_ERROR "engine_import_accept_test: no line \"${line}\" in:\n${v1_counts}")
    endif()
endforeach()

run("the release" ignored "${ENGINE}" import --release-v1 --from "${v1}" --to "${to}")
# What a conversation shows is as it was once what v1 held is v2's to give.
run("the released counts" released "${ACCEPT}" counts "${to}")
run("v1's counts, released" v1_released "${PYTHON3}" -I "${COUNT}" "${v1}" "${v1}-home" "${v1}-client" --released)
run("the import's, released" v2_released "${ACCEPT}" counts "${to}" --released)
if(NOT v1_released STREQUAL v2_released)
    message(FATAL_ERROR "engine_import_accept_test: released, the counts differ:\n--- v1\n${v1_released}--- v2\n${v2_released}")
endif()
foreach(counts v1_counts released)
    string(REGEX MATCHALL "(session|entries) [^\n]*" ${counts}_shown "${${counts}}")
endforeach()
if(NOT v1_counts_shown STREQUAL released_shown)
    message(FATAL_ERROR "engine_import_accept_test: released, the conversations differ:\n--- v1\n${v1_counts_shown}\n--- v2\n${released_shown}")
endif()
run("the replies and the timers" resolved "${ACCEPT}" resolve "${to}")
if(NOT resolved MATCHES "replies 2 reached 2\n" OR NOT resolved MATCHES "wakes 2 sent 2 to_no_ai 0\n")
    message(FATAL_ERROR "engine_import_accept_test: not resolved: ${resolved}")
endif()

# A v1 with one note's text changed is not what was imported.
file(READ "${v1}/notes/notes" notes)
string(REPLACE "Take the ladder back." "Take the ladder down." notes "${notes}")
file(WRITE "${v1}/notes/notes" "${notes}")
run("v1's counts again" changed "${PYTHON3}" -I "${COUNT}" "${v1}" "${v1}-home" "${v1}-client")
if(changed STREQUAL v2_counts)
    message(FATAL_ERROR "engine_import_accept_test: a changed note is not seen")
endif()

# Two of everything, four AIs, what is odd, and sessions of no AI: they stay in v1, and the import says in numbers all they hold.
run("the rich one" ignored "${ACCEPT}" fixture-rich "${WORK}/r1")
file(MAKE_DIRECTORY "${WORK}/r1-home")
run("its import" ignored "${ENGINE}" import --from "${WORK}/r1" --to "${WORK}/r2" --home "${WORK}/r1-home" --client "${WORK}/r1-client")
foreach(when "" "--released")
    if(when)
        run("its release" ignored "${ENGINE}" import --release-v1 --from "${WORK}/r1" --to "${WORK}/r2")
    endif()
    run("v1's counts of it" v1_counts "${PYTHON3}" -I "${COUNT}" "${WORK}/r1" "${WORK}/r1-home" "${WORK}/r1-client" ${when})
    run("the import's of it" v2_counts "${ACCEPT}" counts "${WORK}/r2" ${when})
    if(NOT v1_counts STREQUAL v2_counts)
        message(FATAL_ERROR "engine_import_accept_test: the rich one differs ${when}:\n--- v1\n${v1_counts}--- the import\n${v2_counts}")
    endif()
    foreach(line "no_ai 2 entries 11 prompts 9 messages 3 turns 2 goals 2 ended_work 1 " "logins 3 " "claude_logins 2 ")
        string(FIND "${v1_counts}" "${line}" at)
        if(at EQUAL -1)
            message(FATAL_ERROR "engine_import_accept_test: no line \"${line}\" in:\n${v1_counts}")
        endif()
    endforeach()
endforeach()

# The vendors' homes and the memories: which conversations go on, their files and the memories agree, and a changed
# transcript shows.
run("the homes' fixture" ignored "${ACCEPT}" fixture-homes "${WORK}/h1")
run("the homes' import" ignored "${ENGINE}" import --from "${WORK}/h1" --to "${WORK}/h2")
run("v1's homes" v1_counts "${PYTHON3}" -I "${COUNT}" "${WORK}/h1")
run("the import's homes" v2_counts "${ACCEPT}" counts "${WORK}/h2")
if(NOT v1_counts STREQUAL v2_counts)
    message(FATAL_ERROR "engine_import_accept_test: the homes differ:\n--- v1\n${v1_counts}--- the import\n${v2_counts}")
endif()
foreach(line "tabs 0 1 1 1 1 1 3 main 0 1 2 3 4 5 8 names " "strangers 0 sign-ins 0" "conversations 4 files 6 summaries 2 " "memories 1 files 2 bytes 34 ")
    string(FIND "${v1_counts}" "${line}" at)
    if(at EQUAL -1)
        message(FATAL_ERROR "engine_import_accept_test: no line \"${line}\" in:\n${v1_counts}")
    endif()
endforeach()
file(GLOB_RECURSE transcripts "${WORK}/h1/harness/muse/*.jsonl")
foreach(t IN LISTS transcripts)
    file(APPEND "${t}" "more\n")
endforeach()
run("v1's homes again" changed "${PYTHON3}" -I "${COUNT}" "${WORK}/h1")
if(changed STREQUAL v2_counts)
    message(FATAL_ERROR "engine_import_accept_test: a changed transcript is not seen")
endif()

# The shape of a server in daily use: every AI has instances, several accounts of each vendor (make_v1_live_shape).
run("the live shape" ignored "${ACCEPT}" fixture-live "${WORK}/l1")
run("its import" ignored "${ENGINE}" import --from "${WORK}/l1" --to "${WORK}/l2")
run("v1's counts of it" v1_counts "${PYTHON3}" -I "${COUNT}" "${WORK}/l1")
run("the import's of it" v2_counts "${ACCEPT}" counts "${WORK}/l2")
if(NOT v1_counts STREQUAL v2_counts)
    message(FATAL_ERROR "engine_import_accept_test: the live shape differs:\n--- v1\n${v1_counts}--- the import\n${v2_counts}")
endif()
foreach(line "tabs 4 2 3 2 2 main 1 7 3 4 5 names " "strangers 0 sign-ins 0" "conversations 7 files 7 summaries 0 "
             "memories 1 files 2 ")
    string(FIND "${v1_counts}" "${line}" at)
    if(at EQUAL -1)
        message(FATAL_ERROR "engine_import_accept_test: no line \"${line}\" in:\n${v1_counts}")
    endif()
endforeach()
file(REMOVE_RECURSE "${WORK}")
message("engine_import_accept_test: the counts agree, a change shows, the reply and the wakes resolve")
