# Tests of the link over mosh's transport (src/link) and of nexus-server (src/server), with two labels:
#   unit        link_unit: the CONNECT line, the ssh command line, and the bootstrap over a fake command runner
#   functional  link_e2e_*: nexus-server and headless windows over real ssh to this machine and real UDP. They need
#               `ssh localhost` to work without a password prompt (BatchMode); CI on fleet Linux reaches an sshd of the job's own through NEXUS_E2E_SSH (.github/ssh-localhost.sh).
#               NEXUS_E2E_TAILNET names a second way to reach this same machine (its tailnet address or name); when
#               set, the round trip runs through it too. server_home_functional: nexus-server's own home under a
#               HOME of the test's own, with no --dir. server_lock_functional: the store's lock in the real server.

set(warnings ${NEXUS_WARNINGS})
set(NEXUS_E2E_TAILNET "" CACHE STRING "This machine's tailnet address or name, for the functional round trip over it")

add_executable(link_unit link_unit.cpp)
target_link_libraries(link_unit PRIVATE nexus_link nexus_server)
target_compile_options(link_unit PRIVATE ${warnings})

add_test(NAME link_unit COMMAND link_unit)
set_tests_properties(link_unit PROPERTIES LABELS unit TIMEOUT 30)

# The mobile link's POSIX file writer runs on the desktop PR runners too.
add_executable(device_file_unit device_file_unit.cpp)
target_include_directories(device_file_unit PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_compile_options(device_file_unit PRIVATE ${warnings})
add_test(NAME device_file_unit COMMAND device_file_unit ${CMAKE_CURRENT_BINARY_DIR})
set_tests_properties(device_file_unit PROPERTIES LABELS unit TIMEOUT 30)

# Where the device's ssh key is kept (src/link/device_key_store.h): a fresh install, a key file moved into the store
# the same key, a move cut short at every step, a key already moved, and a store that cannot be read failing loud with
# no key made. Over fakes, and the POSIX key file in a directory of its own under the build tree. Not on Windows (no
# in-app ssh).
if(NOT WIN32)
    add_executable(device_key_unit device_key_unit.cpp)
    target_link_libraries(device_key_unit PRIVATE nexus_device_key)
    target_compile_options(device_key_unit PRIVATE ${warnings})
    add_test(NAME device_key_unit COMMAND device_key_unit ${CMAKE_CURRENT_BINARY_DIR}/device_key)
    set_tests_properties(device_key_unit PROPERTIES LABELS unit TIMEOUT 30)
endif()

# mosh's Instruction message, nexus's own codec in place of protobuf (src/link/instruction): held to the bytes and
# answers of the real protobuf runtime (fixtures/instruction/corpus.txt, made by make_corpus.cpp there), to every
# prefix, oversized lengths and noise from fixed seeds, and through mosh's fragmenter and reassembly, old wire and new.
add_executable(instruction_unit instruction_unit.cpp)
target_link_libraries(instruction_unit PRIVATE mosh_transport)
target_compile_definitions(instruction_unit PRIVATE
    NEXUS_INSTRUCTION_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/instruction")
target_compile_options(instruction_unit PRIVATE ${warnings})
add_test(NAME instruction_unit COMMAND instruction_unit)
set_tests_properties(instruction_unit PROPERTIES LABELS unit TIMEOUT 30)

add_executable(link_e2e link_e2e.cpp)
target_link_libraries(link_e2e PRIVATE nexus_link nexus_builds nexus_install)
target_include_directories(link_e2e PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../sync ${CMAKE_SOURCE_DIR}/tests)
target_compile_options(link_e2e PRIVATE ${warnings})
add_dependencies(link_e2e nexus-server nexus_fake_driver nexus_fake_claude nexus-server-leaky nexus-server-seams)

# Each test's server lives in a directory of its own under NEXUS_SOCKET_TEMP (/tmp, or a CI runner's own TMPDIR:
# cmake/socket_temp.cmake; a Unix socket's path must be short), named by a hash
# of this build tree, so that two builds on one machine (two CI runners) never share one. The cleanup fixture stops
# every one of them after the tests, whatever became of them; each test also stops what an earlier run left first.
string(MD5 build_hash "${CMAKE_BINARY_DIR}")
string(SUBSTRING "${build_hash}" 0 10 build_hash)
set(e2e_dir "${NEXUS_SOCKET_TEMP}/nexus-e2e-${build_hash}")
# The one program under its compatibility name, nexus-server (a link to it the build makes: CMakeLists.txt), which
# runs it in server mode.
set(server ${NEXUS_SERVER_PROGRAM})
# The test build of the server, which reads the test seams (src/server/test_seams.h), for the tests that set one: the
# shipped program ignores them.
set(seams $<TARGET_FILE:nexus-server-seams>)

add_test(NAME link_e2e_loopback COMMAND link_e2e ${server} ${e2e_dir}-loopback roundtrip localhost $<TARGET_FILE:nexus_fake_driver>)
add_test(NAME link_e2e_outage COMMAND link_e2e ${server} ${e2e_dir}-outage outage)
# A window gone without a word: its session dropped after link::kServerSilentMs (30 s), a talking one kept.
add_test(NAME link_e2e_silent_window COMMAND link_e2e ${server} ${e2e_dir}-silent silent_window)
add_test(NAME link_e2e_soak COMMAND link_e2e ${server} ${e2e_dir}-soak soak 6 300)
add_test(NAME link_e2e_restart COMMAND link_e2e ${server} ${e2e_dir}-restart restart)
add_test(NAME link_e2e_older_server COMMAND link_e2e ${server} ${e2e_dir}-older older_server)
add_test(NAME link_e2e_flush COMMAND link_e2e ${seams} ${e2e_dir}-flush flush $<TARGET_FILE:nexus_fake_driver>)
add_test(NAME link_e2e_secret COMMAND link_e2e ${server} ${e2e_dir}-secret secret $<TARGET_FILE:nexus_fake_driver>)
add_test(NAME link_e2e_ais COMMAND link_e2e ${server} ${e2e_dir}-ais ais $<TARGET_FILE:nexus_fake_driver>)
# The client UI bundle from the server (sync/ui_bundle.h): carried to the windows whose Hello says another stamp, and
# again at each deploy; never to a window that does not take it.
add_test(NAME link_e2e_ui_bundle COMMAND link_e2e ${server} ${e2e_dir}-ui-bundle ui_bundle)
# In-app sign-in through the real server with the FAKE claude (tests/server/fake_claude.cpp), and its reversed witness:
# nexus-server-leaky, which writes the forwarded query to server.log, which the run's search must find.
add_test(NAME link_e2e_signin COMMAND link_e2e ${server} ${e2e_dir}-signin signin $<TARGET_FILE:nexus_fake_claude>)
add_test(NAME link_e2e_verified_claude COMMAND link_e2e ${server} ${e2e_dir}-verified-claude verified-claude
         $<TARGET_FILE:nexus_fake_claude>)
# One AI moved between three Claude accounts by sign-in, back with none, and signed out, through the real server and
# link: each account's login its own, nothing of one where another's driver reads (link_e2e.cpp accountSwitch).
add_test(NAME link_e2e_account_switch COMMAND link_e2e ${server} ${e2e_dir}-account-switch account-switch
         $<TARGET_FILE:nexus_fake_claude> $<TARGET_FILE:nexus_fake_driver>)
add_test(NAME link_e2e_signin_leaky COMMAND link_e2e $<TARGET_FILE:nexus-server-leaky> ${e2e_dir}-leaky signin
         $<TARGET_FILE:nexus_fake_claude> leaky)
# The window's own link reconnecting by itself: after a clean stop (told by the server's shutdown, keeping a stopped
# server stopped until the next starts, and resending unacknowledged actions), then after SIGKILL (found by silence).
add_test(NAME link_e2e_takeover COMMAND link_e2e ${server} ${e2e_dir}-takeover takeover)
# An install mid-turn (link_e2e.cpp installSwap): the server swapped in place under a streaming turn, the same
# driver and service processes, the turn done after the swap, nothing sent to the driver again; then the adopted
# driver retired at idle and a second prompt answered by a fresh driver told the new build's helpers.
add_test(NAME link_e2e_install_swap COMMAND link_e2e ${server} ${e2e_dir}-install install_swap
         $<TARGET_FILE:nexus_fake_driver>)
# The same with bo's driver idle at the swap (link_e2e.cpp installSwap, idle; the studio, 2026-12-02: aurora's idle
# driver): the target retires it at once, the confirm takes it as carried through, and the swap is kept.
add_test(NAME link_e2e_install_swap_idle COMMAND link_e2e ${server} ${e2e_dir}-install-idle install_swap_idle
         $<TARGET_FILE:nexus_fake_driver>)
# An install under a service manager's supervisor from before the swap (link_e2e.cpp installSwap, stale; the studio,
# 2026-11-30): never swapped, so that supervisor never drains or kills the server; the turn outlasts the drain, the
# install defers, and nothing ends.
add_test(NAME link_e2e_install_stale_supervisor COMMAND link_e2e ${seams} ${e2e_dir}-install-stale
         install_stale_supervisor $<TARGET_FILE:nexus_fake_driver>)
# An install --interrupt mid-turn (link_e2e.cpp installSwap, interrupt; the studio, 2026-11-30): never a swap; the turn
# outlasts the drain and is stopped as the operator asked; the job starts the target, and the confirm passes.
add_test(NAME link_e2e_install_interrupt COMMAND link_e2e ${seams} ${e2e_dir}-install-interrupt
         install_interrupt $<TARGET_FILE:nexus_fake_driver>)
# A rollback under a real supervisor of the build before (link_e2e.cpp installSwap, rollback; the studio, 2026-12-02):
# the install's confirm refuses the target (the planted retired-lost), and the rollback swaps back in place: the same
# server process, the supervisor never ended, the job never asked to start, and the open turn done with every word,
# though the swap back's answer is lost (the server held past the socket's timeout). macOS only until install reads a
# Linux supervisor's build (roadmap install-linux-supervisor-build): there it takes it as one it cannot read and
# drains instead of swapping.
if(APPLE)
    add_test(NAME link_e2e_install_rollback_supervised COMMAND link_e2e ${server} ${e2e_dir}-install-rollback
             install_rollback_supervised $<TARGET_FILE:nexus_fake_driver>)
endif()
set(e2e_tests link_e2e_loopback link_e2e_outage link_e2e_soak link_e2e_restart link_e2e_older_server link_e2e_flush
    link_e2e_secret link_e2e_ais link_e2e_signin link_e2e_signin_leaky link_e2e_verified_claude link_e2e_account_switch
    link_e2e_takeover link_e2e_install_swap link_e2e_install_swap_idle link_e2e_install_stale_supervisor
    link_e2e_install_interrupt link_e2e_silent_window link_e2e_ui_bundle)
set(e2e_dirs -loopback -outage -soak -restart -older
    -flush -secret -ais -signin -leaky -verified-claude -account-switch -takeover
    -install -install-idle -install-stale -install-interrupt -silent -ui-bundle)
if(APPLE)
    list(APPEND e2e_tests link_e2e_install_rollback_supervised)
    list(APPEND e2e_dirs -install-rollback)
endif()
# The stop fixture takes each server's whole directory: the suffixes above made full, as every one appended below is.
list(TRANSFORM e2e_dirs PREPEND ${e2e_dir})
# Each harness that signs in through nexus's sign-in helper (drivers/rpc/nexus_rpc/enroll.py), through the real server,
# link and helper, with only the vendor's CLI fake (fake_vendor.cpp, invoked as the harness's module invokes the real
# one): Codex, Grok and Muse on the helper's local page (private_signin.py plays the browser and the vendor's approval),
# Antigravity by a code pasted in the window (link_e2e.cpp helperSignIn). Grok's and Antigravity's logins run only in
# the macOS sandbox (grok_account, antigravity_account), so their tests are macOS's alone.
add_executable(nexus_fake_vendor fake_vendor.cpp)
target_compile_options(nexus_fake_vendor PRIVATE ${warnings})
add_dependencies(link_e2e nexus_fake_vendor)
find_package(Python3 3.11 QUIET COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    set(helper_providers codex muse)
    if(APPLE)
        list(APPEND helper_providers grok antigravity)
    endif()
    foreach(provider IN LISTS helper_providers)
        # Codex's keeps its first name, link_e2e_private_signin.
        if(provider STREQUAL "codex")
            set(name private_signin)
        elseif(provider STREQUAL "antigravity")
            set(name pasted_signin_antigravity)
        else()
            set(name private_signin_${provider})
        endif()
        string(REPLACE "_" "-" suffix ${name})
        add_test(NAME link_e2e_${name} COMMAND link_e2e ${server} ${e2e_dir}-${suffix} helper-signin
            ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/private_signin.py ${provider}
            $<TARGET_FILE:nexus_fake_vendor>)
        list(APPEND e2e_tests link_e2e_${name})
        list(APPEND e2e_dirs ${e2e_dir}-${suffix})
    endforeach()
endif()
# A swap keeps both kinds of AI's work (link_e2e.cpp swapKeepsWork): ada on the fake driver playing the Claude driver
# (never retired), bo on the real rpc driver (drivers/rpc, harness codex) over the offline Codex fake replaying a
# sub-agent that outlives its turn (swap_rpc_driver.py). Each with a turn open and a background agent at the swap: the
# same server and driver processes, both turns done with every word after it, both agents' wakes answered on the new
# image, nothing written again, then bo's driver retired at idle and started fresh from the second build, ada's kept.
# And the swap refused (a target whose formats state no server-swap): the install defers (exit 6), nothing is cut.
# The test build of the server: the refused case shortens the drain (NEXUS_DRAIN_MS).
if(Python3_Interpreter_FOUND)
    foreach(case swap_keeps_work swap_refused_keeps_work)
        string(REPLACE "_" "-" suffix ${case})
        add_test(NAME link_e2e_${case} COMMAND link_e2e ${seams} ${e2e_dir}-${suffix} ${case}
            $<TARGET_FILE:nexus_fake_driver> ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/drivers/rpc
            ${CMAKE_CURRENT_SOURCE_DIR}/swap_rpc_driver.py)
        list(APPEND e2e_tests link_e2e_${case})
        list(APPEND e2e_dirs ${e2e_dir}-${suffix})
    endforeach()
endif()
# Seen by tests/tiers.txt's conditions, which are read at the top level after every test directory.
set(NEXUS_LINK_PYTHON ${Python3_Interpreter_FOUND} CACHE INTERNAL "A Python 3.11 or later for the link's functional tests")
if(NEXUS_E2E_TAILNET)
    add_test(NAME link_e2e_tailnet COMMAND link_e2e ${server} ${e2e_dir}-tailnet roundtrip ${NEXUS_E2E_TAILNET}
        $<TARGET_FILE:nexus_fake_driver>)
    list(APPEND e2e_tests link_e2e_tailnet)
    list(APPEND e2e_dirs ${e2e_dir}-tailnet)
endif()
# The runs fail a link that stops making progress themselves, 30 s after its last step (kStallSeconds in link_e2e.cpp),
# whatever the clock says, so a slow run that is still progressing is not cut: the server's flush per pass waits on
# every other writer to the drive. TIMEOUT is only the backstop for a process blocked outside any wait (ssh, a socket
# call).
set_tests_properties(${e2e_tests} PROPERTIES LABELS functional TIMEOUT 600 FIXTURES_REQUIRED link_e2e_servers)
if(DEFINED ENV{GITHUB_ACTIONS} AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set_tests_properties(link_e2e_install_swap link_e2e_swap_keeps_work PROPERTIES TIMEOUT 48)
endif()
add_test(NAME link_e2e_stop_servers COMMAND link_e2e ${server} stop ${e2e_dirs})
set_tests_properties(link_e2e_stop_servers PROPERTIES LABELS functional TIMEOUT 60
    FIXTURES_CLEANUP link_e2e_servers)

# nexus-server's own home with no --dir (src/server/home.h): HOME is a directory of the test's own under NEXUS_SOCKET_TEMP,
# named for this build tree like the servers above.
add_executable(server_home server_home.cpp)
target_link_libraries(server_home PRIVATE nexus_sync)
target_compile_options(server_home PRIVATE ${warnings})
add_dependencies(server_home nexus-server)
add_test(NAME server_home_functional COMMAND server_home ${server} ${NEXUS_SOCKET_TEMP}/nexus-home-${build_hash})
set_tests_properties(server_home_functional PROPERTIES LABELS functional TIMEOUT 60)

# The time at the start of every line of server.log (src/server/log_stamp.h), the server's own and a driver's, in the
# real nexus-server started as `new` starts it (tests/link/server_log.cpp).
add_executable(server_log server_log.cpp)
target_compile_options(server_log PRIVATE ${warnings})
add_dependencies(server_log nexus-server)
add_test(NAME server_log_functional COMMAND server_log ${server} ${NEXUS_SOCKET_TEMP}/nexus-log-${build_hash})
set_tests_properties(server_log_functional PROPERTIES LABELS functional TIMEOUT 60)

# The store's lock in the real nexus-server: servers raced on one store, `new` raced, the holder killed with SIGKILL,
# and `store check` beside a running server (tests/link/server_lock.cpp). HOME is the test's own directory.
add_executable(server_lock server_lock.cpp)
target_link_libraries(server_lock PRIVATE nexus_store)
target_compile_options(server_lock PRIVATE ${warnings})
add_dependencies(server_lock nexus-server nexus-server-seams)
# The test build of the server: the held-lock cases shorten its wait (NEXUS_TEST_HELD_WAIT_MS).
add_test(NAME server_lock_functional COMMAND server_lock $<TARGET_FILE:nexus-server-seams> ${NEXUS_SOCKET_TEMP}/nexus-lock-${build_hash})
set_tests_properties(server_lock_functional PROPERTIES LABELS functional TIMEOUT 300)

# The agents soak (agents_soak.cpp): the real nexus-server, five AIs on the soak driver (tests/driver/soak_driver.cpp)
# and a headless window over the window's own link thread, driven from one seed through 45 minutes of prompts, queues,
# empty Enters, Command-Escapes, late sub-agents, crashes, out of credits, server restarts and reconnects, checking the
# state cursor and the transcript against AGENTS.md after every step. Seed 0 takes one from the clock and prints it; a
# violation prints the seed that repeats it. No ssh: the window's bootstrap runs nexus-server new on this machine. Not
# a unit test (real processes, sockets and time), so it runs in the nightly, which has no time limit.
if(NOT WIN32)
    add_executable(agents_soak agents_soak.cpp)
    target_link_libraries(agents_soak PRIVATE nexus_link)
    target_include_directories(agents_soak PRIVATE ${CMAKE_SOURCE_DIR}/tests)
    target_compile_options(agents_soak PRIVATE ${warnings})
    add_dependencies(agents_soak nexus-server nexus_soak_driver)
    add_test(NAME agents_soak COMMAND agents_soak ${server} $<TARGET_FILE:nexus_soak_driver> ${NEXUS_SOCKET_TEMP}/nexus-soak-${build_hash}
        0 2700)
    # Its reversed witness: drivers that hide their sub-agents, which the soak must catch showing grey while they work.
    add_test(NAME agents_soak_planted COMMAND agents_soak ${server} $<TARGET_FILE:nexus_soak_driver>
        ${NEXUS_SOCKET_TEMP}/nexus-soak-planted-${build_hash} 0 150 planted)
    # Its own label: the nightly runs it in a job of its own (agents-soak), and the tier_nightly jobs leave it out.
    set_tests_properties(agents_soak agents_soak_planted PROPERTIES LABELS soak)
endif()
