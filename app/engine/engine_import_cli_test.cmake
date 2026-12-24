# Row 5.1: `nexus-engine import --from <v1 dir> --to <new v2 state dir>` end to end, on a made-up v1 directory.
#   - the run succeeds and prints each kind: the roster with its count of AIs, the v1 build, the house
#   - the roster files arrive byte for byte, the receipt is there, the marker is not
#   - every v1 file hashes the same afterwards
#   - a second run into the same --to is refused (exit 1), and --to is unchanged
#   - missing arguments are a usage error (exit 2)
#   - `import --release-v1` is refused for a v1 with no store directory (it cannot be confirmed stopped), and with one
#     unlocked releases, here nothing; and it is refused once v1's store is no longer what the import read
# Run as `cmake -DENGINE=<nexus-engine> -DWORK=<a directory of its own> -P engine_import_cli_test.cmake`.
cmake_minimum_required(VERSION 3.20)
foreach(v ENGINE WORK)
    if(NOT DEFINED ${v} OR "${${v}}" STREQUAL "")
        message(FATAL_ERROR "engine_import_cli_test: ${v} is not set")
    endif()
endforeach()
file(REMOVE_RECURSE "${WORK}")
set(v1 "${WORK}/v1")
set(to "${WORK}/v2")
set(accounts "{\"version\":3,\"owner\":\"casey\",\"accounts\":[{\"name\":\"acct-north\",\"provider\":\"claude\"}]}\n")
set(ais "{\"version\":2,\"ais\":[{\"name\":\"alder\",\"accounts\":[\"acct-north\"],\"admin\":true},{\"name\":\"birch\",\"accounts\":[\"acct-north\"]}]}\n")
file(WRITE "${v1}/nexus-config/accounts.json" "${accounts}")
file(WRITE "${v1}/nexus-config/ais.json" "${ais}")
# v1.0.80's layout (row 5.2): the house, and current -> builds/active/current -> a pair -> a placed build.
set(edges "nexus-house-edges 1\nkind=report\tid=e1\tai=alder\n")
file(WRITE "${v1}/house/edges" "${edges}")
set(build "b1d0c0ffee000000000000000000000000000000000000000000000000000005")
file(WRITE "${v1}/builds/${build}/formats" "format store-record 3 3\nformat store-snapshot 4 4\n")
file(MAKE_DIRECTORY "${v1}/builds/pair-${build}-none")
file(CREATE_LINK "../${build}" "${v1}/builds/pair-${build}-none/current" SYMBOLIC)
file(CREATE_LINK "pair-${build}-none" "${v1}/builds/active" SYMBOLIC)
file(CREATE_LINK "builds/active/current" "${v1}/current" SYMBOLIC)

function(hash_tree dir out)
    file(GLOB_RECURSE files LIST_DIRECTORIES false "${dir}/*")
    list(SORT files)
    set(acc "")
    foreach(f IN LISTS files)
        if(IS_SYMLINK "${f}")
            file(READ_SYMLINK "${f}" target)
            string(APPEND acc "${f} -> ${target}\n")
        else()
            file(SHA256 "${f}" h)
            string(APPEND acc "${f} ${h}\n")
        endif()
    endforeach()
    set(${out} "${acc}" PARENT_SCOPE)
endfunction()

hash_tree("${v1}" before)
execute_process(COMMAND "${ENGINE}" import --from "${v1}" --to "${to}"
                RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "engine_import_cli_test: import exited ${rc}: ${out}${err}")
endif()
# Every kind prints its line; this v1 has no session store, so the sessions kind (row 5.3) carries none.
if(NOT out MATCHES "nexus-engine import ok: kinds=[0-9]+ ?" OR NOT out MATCHES "kind roster count=2 sha256=[0-9a-f]+" OR
   NOT out MATCHES "kind v1_build count=1 sha256=[0-9a-f]+" OR NOT out MATCHES "kind house count=1 sha256=[0-9a-f]+" OR
   NOT out MATCHES "kind sessions count=0 sha256=[0-9a-f]+")
    message(FATAL_ERROR "engine_import_cli_test: unexpected output: ${out}")
endif()
file(READ "${to}/nexus-config/accounts.json" got_accounts)
file(READ "${to}/nexus-config/ais.json" got_ais)
if(NOT got_accounts STREQUAL accounts OR NOT got_ais STREQUAL ais)
    message(FATAL_ERROR "engine_import_cli_test: the roster did not arrive byte for byte")
endif()
file(READ "${to}/house/edges" got_edges)
if(NOT got_edges STREQUAL edges)
    message(FATAL_ERROR "engine_import_cli_test: the house did not arrive byte for byte")
endif()
if(NOT EXISTS "${to}/import-receipt" OR EXISTS "${to}/import-incomplete")
    message(FATAL_ERROR "engine_import_cli_test: expected the receipt and no marker")
endif()
hash_tree("${v1}" after)
if(NOT before STREQUAL after)
    message(FATAL_ERROR "engine_import_cli_test: v1 changed:\n${before}\n---\n${after}")
endif()

hash_tree("${to}" to_before)
execute_process(COMMAND "${ENGINE}" import --from "${v1}" --to "${to}"
                RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT rc EQUAL 1 OR NOT err MATCHES "not empty")
    message(FATAL_ERROR "engine_import_cli_test: a second run should be refused (exit 1); got ${rc}: ${out}${err}")
endif()
hash_tree("${to}" to_after)
if(NOT to_before STREQUAL to_after)
    message(FATAL_ERROR "engine_import_cli_test: the refused run changed --to")
endif()

execute_process(COMMAND "${ENGINE}" import --from "${v1}" RESULT_VARIABLE rc OUTPUT_QUIET ERROR_QUIET)
if(NOT rc EQUAL 2)
    message(FATAL_ERROR "engine_import_cli_test: import without --to should exit 2; got ${rc}")
endif()
# The swap step, `import --release-v1` (row 5.3, app/migration/importer_gate.h). This v1 has no store directory, so
# it cannot be confirmed stopped: refused (exit 1), --to unchanged.
execute_process(COMMAND "${ENGINE}" import --release-v1 --from "${v1}" --to "${to}"
                RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT rc EQUAL 1 OR NOT err MATCHES "cannot be confirmed stopped")
    message(FATAL_ERROR "engine_import_cli_test: a release with no v1 store should be refused; got ${rc}: ${out}${err}")
endif()
hash_tree("${to}" to_after_release)
if(NOT to_before STREQUAL to_after_release)
    message(FATAL_ERROR "engine_import_cli_test: the refused release changed --to")
endif()
# The same with the store directory there now: the import was made when v1 could not be confirmed stopped, so it carries no
# sign-in and is not released.
file(MAKE_DIRECTORY "${v1}/store")
execute_process(COMMAND "${ENGINE}" import --release-v1 --from "${v1}" --to "${to}"
                RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT rc EQUAL 1 OR NOT err MATCHES "made while v1 ran")
    message(FATAL_ERROR "engine_import_cli_test: an import made with v1 not stopped should not be released; got ${rc}: ${out}${err}")
endif()
# A new import, with no v1 holding its lock: released, and it held nothing back.
set(to "${to}-stopped")
file(MAKE_DIRECTORY "${v1}-home")
execute_process(COMMAND "${ENGINE}" import --from "${v1}" --to "${to}" --home "${v1}-home"
                RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "engine_import_cli_test: the import of a stopped v1 exited ${rc}: ${out}${err}")
endif()
execute_process(COMMAND "${ENGINE}" import --release-v1 --from "${v1}" --to "${to}"
                RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT rc EQUAL 0 OR NOT out MATCHES "nexus-engine import --release-v1 ok: wakes=0 sessions=0 open_turns=0 shown_prompts=0 person_prompts=0 held_messages=0")
    message(FATAL_ERROR "engine_import_cli_test: the release should succeed with nothing held back; got ${rc}: ${out}${err}")
endif()
# v1 ran on after the import (its store now holds a log the import never read): refused, --to unchanged.
hash_tree("${to}" to_released)
file(WRITE "${v1}/store/log" "later")
execute_process(COMMAND "${ENGINE}" import --release-v1 --from "${v1}" --to "${to}"
                RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT rc EQUAL 1 OR NOT err MATCHES "store/log is not what this import read")
    message(FATAL_ERROR "engine_import_cli_test: a stale import's release should be refused; got ${rc}: ${out}${err}")
endif()
hash_tree("${to}" to_after_stale)
if(NOT to_released STREQUAL to_after_stale)
    message(FATAL_ERROR "engine_import_cli_test: the refused stale release changed --to")
endif()
file(REMOVE_RECURSE "${WORK}")
message("engine_import_cli_test: import, release, refusal and usage as expected")
