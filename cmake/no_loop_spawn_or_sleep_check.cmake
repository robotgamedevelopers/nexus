# Engine & broker loop non-blocking guard (Audit 04 / Row 1.4 Rule 7):
# Production sources under app/broker/ and app/engine/ may never call synchronous
# process-spawn, process-wait, blocking-poll, or thread-sleep primitives on the serving loop:
#   fork, vfork, posix_spawn, posix_spawnp, execve, execv, execvp, execl, execlp, execle,
#   system, popen, waitpid, wait4, waitid, wait(, .wait(, ->wait(, sleep, usleep, nanosleep,
#   Sleep(, select(, poll(, ppoll(, epoll_wait(, kevent(, CreateProcess, CreateProcessA,
#   CreateProcessW, sleep_for, sleep_until, wait_for, wait_until, read_some_timeout,
#   write_all_timeout, Process::spawn, Process::wait (including ::qualified and std::qualified forms).
#
# Layer boundary notes for sibling app/ directories outside app/broker and app/engine:
#   - app/jobs/runner.cpp & app/jobs/housekeep.cpp (Layer A6 Jobs): dedicated background job supervisor
#     owning detached/background job processes and polling pipes on its own worker lifecycle, never called
#     synchronously to block the MCP/L6 RPC serving loop.
#   - app/edges/pq.cpp (Layer A7 Edges): PQ SSH/HTTP transport helper whose subprocess/socket waits are
#     being routed onto AsyncJobCoordinator's off-loop executor in Row 1.4 PR A2/A3.
#   - app/migration/handover.cpp (Layer A12 Migration): offline/cutover v1->v2 migration tool invoked
#     outside steady-state RPC serving.
#
# Every grandfathered or off-loop-helper file in app/broker and app/engine below is pinned to its
# EXACT current hit count with a 1-line reason:
#   - Any new hit in an unpinned file, OR any hit above a file's pinned count, fails with
#     `no_loop_spawn_or_sleep:FOUND`.
#   - Any file whose hit count drops below its pinned count fails with
#     `no_loop_spawn_or_sleep:STALE` so counts strictly ratchet downward as PR A2/A3 migrate callers.

if(NOT DEFINED REPO_ROOT OR NOT IS_DIRECTORY "${REPO_ROOT}")
    message(FATAL_ERROR "no_loop_spawn_or_sleep: REPO_ROOT is missing or not a directory (${REPO_ROOT})")
endif()
get_filename_component(REPO_ROOT "${REPO_ROOT}" REALPATH)

# Format: "<relative_path>=<exact_hit_count>"
set(PINNED_ALLOW_ENTRIES
    # Legacy synchronous SSH/gh subprocess runner (Process::spawn, ::poll, .wait, ::Sleep); moves off-loop in PR A3.
    "app/broker/ssh_github.cpp=4"
    # AsyncJobCoordinator::wait_for_wakeup header declaration (x1).
    "app/engine/async_jobs.h=1"
    # Off-loop AsyncJobCoordinator wakeup pair (write_all_timeout 0ms, read_some_timeout 0ms/bounded), wait_for_wakeup def (x1), & worker_cv_.wait.
    "app/engine/async_jobs.cpp=5"
    # Off-loop DefaultOsWalledProcessBackend worker execution (Process::spawn, waitid WNOWAIT, bounded pipe ::poll x3, proc.poll, fallback proc.wait).
    "app/engine/walled_runner.cpp=6"
    # Dedicated background composer-checkpoint flusher thread (cv.wait x2 + debounce sleep_for; off the serving loop).
    "app/engine/composer_checkpoint.h=3"
    # The window's quiet choices written by a thread of their own (cv.wait), and settled before a handover as the composer
    # checkpoint is (cv.wait); the window's process, never the server's loop.
    "app/engine/window_sounds.cpp=2"
    # The window's opener of links, on a thread of its own in the window process (its queue's cv.wait, xdg-open spawned and polled with sleep_for), and a bounded wait_for that thread as the window closes.
    "app/engine/url_opener.cpp=4"
    # A window's link to another machine, on a thread of its own in the window's process: its rest between two turns
    # (RemoteLink::wait, declared and called, ::poll; Windows: a slice of sleep_for) and its goodbye (sleep_for).
    "app/engine/remote_link.cpp=5"
    "app/engine/remote_link.h=1"
    # The server's door, on its loop: a read and a write that wait for nothing (both with a time limit of 0).
    "app/engine/window_door.cpp=2"
    # UnifiedServerEngine::wait_for_async_wakeup header declaration (x1).
    "app/engine/engine.h=1"
    # Non-blocking child_batch_hooks_.wait member (x1), wait_for_async_wakeup wrapper + wait_for_wakeup delegation (x2), run_unified_l6_side outer loop wait_for_async_wakeup (x1), run_ssp_server_loop sleep_for polls (x3, Row 3.6), and standalone CLI/SSP probe sleep_for loops (x4).
    "app/engine/engine.cpp=11"
    # run_unified_l6_side's own idle wait, between two steps with nothing to do: ::poll on the parent's connection (Windows: a slice of
    # sleep_for). It takes the place of the blocking recv_once there, and ends at once when a message comes.
    "app/engine/server_pace.cpp=2"
    # The thread that tells core once a second that the store is being opened (cv.wait_for x1), before the serving loop begins.
    "app/engine/opening_notice.h=1"
    # A renewal's pause between tries for the vault, on its job's worker (sleep_for x1).
    "app/engine/claude_renewer.cpp=1"
    # Event-loop wakeup multiplexer ::poll on non-blocking per-seat MCP listeners/streams (wait_for_io, <=5ms).
    "app/engine/seat_endpoints.cpp=1"
    # The git gateway's own thread (::poll on its listener and connections, sleep_for when no descriptor is left): not the loop.
    "app/engine/git_gateway.cpp=2"
    # The program with the window, parent of the server's and the window's processes (Process::spawn, ::poll of 0 ms, and
    # the end's sleep_for), not the server RPC loop.
    "app/engine/application_pair.cpp=3"
    # Nexus.app's own loop (Presenter::wait, for the display, the person or a child) and its one byte to a second open; and
    # that second open, before any loop, waiting for the byte or for the first to have quit (read_some_timeout, sleep_for).
    # Not the server RPC loop.
    "app/engine/macos_client_main.mm=4"
    # The paste readers' waits, on their own threads, never the window's loop.
    "app/engine/prompt_file.cpp=3"
)

if(DEFINED EXTRA_ALLOW_FILE AND NOT "${EXTRA_ALLOW_FILE}" STREQUAL "")
    if("${EXTRA_ALLOW_FILE}" MATCHES "^(.+)=([0-9]+)$")
        set(override_path "${CMAKE_MATCH_1}")
        set(override_entry "${EXTRA_ALLOW_FILE}")
    else()
        set(override_path "${EXTRA_ALLOW_FILE}")
        set(override_entry "${EXTRA_ALLOW_FILE}=1")
    endif()
    set(updated_entries "")
    set(replaced FALSE)
    foreach(entry IN LISTS PINNED_ALLOW_ENTRIES)
        set(matched_override FALSE)
        if("${entry}" MATCHES "^(.+)=([0-9]+)$")
            if("${CMAKE_MATCH_1}" STREQUAL "${override_path}")
                set(matched_override TRUE)
            endif()
        endif()
        if(matched_override)
            list(APPEND updated_entries "${override_entry}")
            set(replaced TRUE)
        else()
            list(APPEND updated_entries "${entry}")
        endif()
    endforeach()
    if(NOT replaced)
        list(APPEND updated_entries "${override_entry}")
    endif()
    set(PINNED_ALLOW_ENTRIES ${updated_entries})
endif()

file(GLOB_RECURSE candidate_files
    "${REPO_ROOT}/app/broker/*.h"
    "${REPO_ROOT}/app/broker/*.cpp"
    "${REPO_ROOT}/app/broker/*.mm"
    "${REPO_ROOT}/app/engine/*.h"
    "${REPO_ROOT}/app/engine/*.cpp"
    "${REPO_ROOT}/app/engine/*.mm"
)
list(SORT candidate_files)

if(DEFINED EXTRA_SCAN_FILE AND NOT "${EXTRA_SCAN_FILE}" STREQUAL "")
    if(NOT EXISTS "${EXTRA_SCAN_FILE}")
        message(FATAL_ERROR "no_loop_spawn_or_sleep: EXTRA_SCAN_FILE does not exist (${EXTRA_SCAN_FILE})")
    endif()
    list(APPEND candidate_files "${EXTRA_SCAN_FILE}")
endif()

# Strip comments (// and /* ... */) and string literals ("..." and R"delim(...)delim")
# using linear string(FIND)/string(SUBSTRING) scans so CMake's recursive regex engine
# never overflows the stack on multi-thousand-line C++ sources.
function(strip_cpp_comments_and_strings file_path out_var)
    file(READ "${file_path}" raw_text)
    string(REPLACE "'\\\\'" "''" raw_text "${raw_text}")
    string(REPLACE "'\\\"'" "''" raw_text "${raw_text}")
    string(REPLACE "'\"'" "''" raw_text "${raw_text}")
    # Replace C++ square brackets before splitting on \n -> ; because CMake lists treat [...;...] as one bracketed element.
    string(REPLACE "[" "{" raw_text "${raw_text}")
    string(REPLACE "]" "}" raw_text "${raw_text}")
    string(REPLACE ";" "," raw_text "${raw_text}")
    string(REPLACE "\r" "" raw_text "${raw_text}")
    string(REPLACE "\n" ";" raw_lines "${raw_text}")

    set(in_block FALSE)
    set(in_raw FALSE)
    set(raw_end "")
    set(cleaned_chunks "")

    foreach(line IN LISTS raw_lines)
        set(rest "${line}")
        set(line_out "")
        while(NOT "${rest}" STREQUAL "")
            if(in_block)
                string(FIND "${rest}" "*/" end_idx)
                if(end_idx EQUAL -1)
                    set(rest "")
                else()
                    math(EXPR next_pos "${end_idx} + 2")
                    string(SUBSTRING "${rest}" ${next_pos} -1 rest)
                    set(in_block FALSE)
                    string(APPEND line_out " ")
                endif()
            elseif(in_raw)
                string(FIND "${rest}" "${raw_end}" end_idx)
                if(end_idx EQUAL -1)
                    set(rest "")
                else()
                    string(LENGTH "${raw_end}" end_len)
                    math(EXPR next_pos "${end_idx} + ${end_len}")
                    string(SUBSTRING "${rest}" ${next_pos} -1 rest)
                    set(in_raw FALSE)
                    string(APPEND line_out "\"\"")
                endif()
            else()
                string(FIND "${rest}" "//" idx_sl)
                string(FIND "${rest}" "/*" idx_bl)
                string(FIND "${rest}" "\"" idx_qt)
                string(LENGTH "${rest}" rlen)
                set(best ${rlen})
                set(kind "none")
                if(NOT idx_sl EQUAL -1 AND idx_sl LESS best)
                    set(best ${idx_sl})
                    set(kind "sl")
                endif()
                if(NOT idx_bl EQUAL -1 AND idx_bl LESS best)
                    set(best ${idx_bl})
                    set(kind "bl")
                endif()
                if(NOT idx_qt EQUAL -1 AND idx_qt LESS best)
                    set(best ${idx_qt})
                    set(kind "qt")
                endif()

                if(kind STREQUAL "none")
                    string(APPEND line_out "${rest}")
                    set(rest "")
                elseif(kind STREQUAL "sl")
                    string(SUBSTRING "${rest}" 0 ${best} prefix)
                    string(APPEND line_out "${prefix}")
                    set(rest "")
                elseif(kind STREQUAL "bl")
                    string(SUBSTRING "${rest}" 0 ${best} prefix)
                    string(APPEND line_out "${prefix} ")
                    math(EXPR next_pos "${best} + 2")
                    string(SUBSTRING "${rest}" ${next_pos} -1 rest)
                    set(in_block TRUE)
                else()
                    set(is_raw_lit FALSE)
                    if(best GREATER 0)
                        math(EXPR prev_idx "${best} - 1")
                        string(SUBSTRING "${rest}" ${prev_idx} 1 prev_ch)
                        if(prev_ch STREQUAL "R")
                            set(ok_boundary TRUE)
                            if(prev_idx GREATER 0)
                                math(EXPR prev2_idx "${prev_idx} - 1")
                                string(SUBSTRING "${rest}" ${prev2_idx} 1 prev2_ch)
                                if(prev2_ch MATCHES "[A-Za-z0-9_]")
                                    set(ok_boundary FALSE)
                                endif()
                            endif()
                            if(ok_boundary)
                                math(EXPR after_q "${best} + 1")
                                string(SUBSTRING "${rest}" ${after_q} -1 after_q_str)
                                string(FIND "${after_q_str}" "(" paren_idx)
                                if(NOT paren_idx EQUAL -1 AND paren_idx LESS 17)
                                    string(SUBSTRING "${after_q_str}" 0 ${paren_idx} delim)
                                    if(delim MATCHES "^[A-Za-z0-9_-]*$")
                                        set(is_raw_lit TRUE)
                                        string(SUBSTRING "${rest}" 0 ${prev_idx} prefix)
                                        string(APPEND line_out "${prefix}")
                                        math(EXPR body_pos "${paren_idx} + 1")
                                        string(SUBSTRING "${after_q_str}" ${body_pos} -1 rest)
                                        set(raw_end ")${delim}\"")
                                        set(in_raw TRUE)
                                    endif()
                                endif()
                            endif()
                        endif()
                    endif()

                    if(NOT is_raw_lit)
                        string(SUBSTRING "${rest}" 0 ${best} prefix)
                        string(APPEND line_out "${prefix}\"\"")
                        math(EXPR after_open "${best} + 1")
                        string(SUBSTRING "${rest}" ${after_open} -1 tail_q)
                        string(REPLACE "\\\\" "__" tail_q "${tail_q}")
                        string(REPLACE "\\\"" "''" tail_q "${tail_q}")
                        string(FIND "${tail_q}" "\"" close_q)
                        if(close_q EQUAL -1)
                            set(rest "")
                        else()
                            math(EXPR after_close "${close_q} + 1")
                            string(SUBSTRING "${tail_q}" ${after_close} -1 rest)
                        endif()
                    endif()
                endif()
            endif()
        endwhile()
        if(NOT "${line_out}" STREQUAL "")
            list(APPEND cleaned_chunks "${line_out}")
        endif()
    endforeach()

    string(JOIN " " joined_code ${cleaned_chunks})
    set(${out_var} " ${joined_code}" PARENT_SCOPE)
endfunction()

# Note: ':' is intentionally NOT in the excluded prefix class so `::fork(`, `::waitpid(`,
# `::poll(`, `::Sleep(`, `std::system(`, `std::this_thread::sleep_for(`, and `core::platform::read_some_timeout(`
# all match. Member `.wait(` and `->wait(` / `wait_for(` / `wait_until(` are matched explicitly as well.
set(FORBIDDEN_REGEX
    "[^A-Za-z0-9_.>](fork|vfork|posix_spawn|posix_spawnp|execve|execv|execvp|execl|execlp|execle|system|popen|waitpid|wait4|waitid|wait|sleep|usleep|nanosleep|Sleep|select|poll|ppoll|epoll_wait|kevent|CreateProcess|CreateProcessA|CreateProcessW|sleep_for|sleep_until|wait_for|wait_until|wait_for_async_wakeup|wait_for_wakeup|read_some_timeout|write_all_timeout)[ \t]*\\(|Process::(spawn|wait)[ \t]*\\(|(\\.|->)(wait|wait_for|wait_until|wait_for_async_wakeup|wait_for_wakeup)[ \t]*\\("
)

set(pinned_paths "")
foreach(entry IN LISTS PINNED_ALLOW_ENTRIES)
    if(NOT "${entry}" MATCHES "^(.+)=([0-9]+)$")
        message(FATAL_ERROR "no_loop_spawn_or_sleep: malformed PINNED_ALLOW_ENTRIES item '${entry}'")
    endif()
    set(p_path "${CMAKE_MATCH_1}")
    set(p_count "${CMAKE_MATCH_2}")
    list(APPEND pinned_paths "${p_path}")
    set("PINNED_COUNT_${p_path}" "${p_count}")
    set("ACTUAL_COUNT_${p_path}" 0)
    set("SEEN_FILE_${p_path}" FALSE)
endforeach()

set(violations "")
set(stale_allow "")

foreach(abs_file IN LISTS candidate_files)
    file(RELATIVE_PATH rel "${REPO_ROOT}" "${abs_file}")
    if(rel MATCHES "^\\.\\.")
        get_filename_component(rel "${abs_file}" NAME)
        set(rel "app/engine/${rel}")
    endif()

    if(rel MATCHES "(_test|_walk|_unit)\\.(cpp|mm)$" OR rel MATCHES "/tests/")
        continue()
    endif()

    strip_cpp_comments_and_strings("${abs_file}" stripped)
    string(REGEX MATCHALL "${FORBIDDEN_REGEX}" match_hits "${stripped}")
    list(LENGTH match_hits hit_count)

    list(FIND pinned_paths "${rel}" pin_idx)
    if(NOT pin_idx EQUAL -1)
        set("SEEN_FILE_${rel}" TRUE)
        set("ACTUAL_COUNT_${rel}" "${hit_count}")
        set(expected_count "${PINNED_COUNT_${rel}}")
        if(hit_count GREATER expected_count)
            string(JOIN ", " sample_hits ${match_hits})
            list(APPEND violations "${rel} has ${hit_count} blocking call(s) > pinned ${expected_count} (${sample_hits})")
        elseif(hit_count LESS expected_count)
            list(APPEND stale_allow "${rel} has ${hit_count} blocking call(s) < pinned ${expected_count}")
        endif()
    elseif(hit_count GREATER 0)
        string(JOIN ", " sample_hits ${match_hits})
        list(APPEND violations "${rel} has ${hit_count} unpinned blocking call(s) (${sample_hits})")
    endif()
endforeach()

foreach(p_path IN LISTS pinned_paths)
    if(NOT SEEN_FILE_${p_path})
        list(APPEND stale_allow "${p_path} (pinned=${PINNED_COUNT_${p_path}}, file missing or zero hits)")
    endif()
endforeach()

if(violations)
    string(JOIN "; " joined "${violations}")
    message(FATAL_ERROR
        "no_loop_spawn_or_sleep:FOUND forbidden synchronous spawn/wait/poll/sleep above pinned allowance: ${joined}")
endif()

if(stale_allow)
    string(JOIN "; " joined_stale "${stale_allow}")
    message(FATAL_ERROR
        "no_loop_spawn_or_sleep:STALE pinned blocking-call count exceeds actual hits; ratchet count down: ${joined_stale}")
endif()

message(STATUS "no_loop_spawn_or_sleep: checked app/broker and app/engine (${PINNED_ALLOW_ENTRIES})")
