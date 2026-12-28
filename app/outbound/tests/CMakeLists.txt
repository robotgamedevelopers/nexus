# The outbound client's tests: unit tests against the in-process fake (no sockets, no real time), the freed-memory scan
# of the credential, the trace walk, and the functional test, expected to fail until a TLS library is linked.
if(MSVC)
    set(outbound_test_definitions _CRT_SECURE_NO_WARNINGS)
endif()

function(outbound_test name source label)
    add_executable(${name} ${source})
    target_compile_definitions(${name} PRIVATE ${outbound_test_definitions})
    target_link_libraries(${name} PRIVATE nexus_app_outbound)
    target_include_directories(${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_options(${name} PRIVATE ${outbound_warnings})
    set(dir ${CMAKE_CURRENT_BINARY_DIR}/run/${name})
    file(MAKE_DIRECTORY ${dir})
    add_test(NAME ${name} COMMAND ${name} WORKING_DIRECTORY ${dir})
    set_tests_properties(${name} PROPERTIES LABELS ${label} TIMEOUT 60)
endfunction()

outbound_test(app_outbound_test outbound_test.cpp unit)
outbound_test(app_outbound_secret_scan_test outbound_secret_scan_test.cpp unit)
# Under a sanitizer the scan cannot run; the program exits 77, counted as skipped, never as passed.
set_tests_properties(app_outbound_secret_scan_test PROPERTIES SKIP_RETURN_CODE 77)

# Against a local TLS server over OpenSSL. In a build that found no OpenSSL 3.5 it cannot run: expected to fail, and it
# passes only on its own line saying so.
outbound_test(app_outbound_functional_test outbound_functional_test.cpp functional)
find_package(Threads REQUIRED)
target_link_libraries(app_outbound_functional_test PRIVATE Threads::Threads)
if(NOT NEXUS_OUTBOUND_HAS_OPENSSL)
    set_tests_properties(app_outbound_functional_test PROPERTIES
        PASS_REGULAR_EXPRESSION "outbound_functional: EXPECTED TO FAIL: no TLS backend")
endif()

add_executable(app_outbound_walk outbound_walk.cpp)
target_compile_definitions(app_outbound_walk PRIVATE ${outbound_test_definitions})
target_link_libraries(app_outbound_walk PRIVATE nexus_app_outbound)
target_include_directories(app_outbound_walk PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(app_outbound_walk PRIVATE ${outbound_warnings})

# The walk runs in every build (its trace is checked by TLC only with NEXUS_OUTBOUND_MODELS): it must drive the client
# through 400 steps without a call ending unfinished.
set(walk_dir ${CMAKE_CURRENT_BINARY_DIR}/run/app_outbound_walk_smoke)
file(MAKE_DIRECTORY ${walk_dir})
add_test(NAME app_outbound_walk_smoke
         COMMAND app_outbound_walk 1 400 ${walk_dir}/OutboundCallTraceData.tla
         WORKING_DIRECTORY ${walk_dir})
set_tests_properties(app_outbound_walk_smoke PROPERTIES LABELS unit TIMEOUT 30)

# nexus_mail's sessions, mail reading and writing (part 2), against scripted IMAP and SMTP servers in the fake.
outbound_test(app_outbound_mail_test outbound_mail_test.cpp unit)

# nexus_discord's calls, against a scripted Discord API in the fake.
outbound_test(app_outbound_discord_test outbound_discord_test.cpp unit)

# The room large answers share: its queue, the calls that wait in it, and what a mail's text costs (counted, by an
# allocator of the test's own).
outbound_test(app_outbound_answer_room_test answer_room_test.cpp unit)
target_link_libraries(app_outbound_answer_room_test PRIVATE Threads::Threads)

# The walk of models/AnswerRoom.tla over the real queue; run here too, so a case never met fails in every build.
add_executable(app_outbound_answer_room_walk answer_room_walk.cpp)
target_link_libraries(app_outbound_answer_room_walk PRIVATE nexus_app_outbound)
target_include_directories(app_outbound_answer_room_walk PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(app_outbound_answer_room_walk PRIVATE ${outbound_warnings})
set(room_walk_dir ${CMAKE_CURRENT_BINARY_DIR}/run/app_outbound_answer_room_walk_smoke)
file(MAKE_DIRECTORY ${room_walk_dir})
add_test(NAME app_outbound_answer_room_walk_smoke
         COMMAND app_outbound_answer_room_walk 1 100 ${room_walk_dir}/AnswerRoomTraceData.tla
         WORKING_DIRECTORY ${room_walk_dir})
set_tests_properties(app_outbound_answer_room_walk_smoke PROPERTIES LABELS unit TIMEOUT 30)

# nexus_bsky's calls, against a scripted AT Protocol server in the fake.
outbound_test(app_outbound_bsky_test outbound_bsky_test.cpp unit)
target_link_libraries(app_outbound_bsky_test PRIVATE Threads::Threads)

# The same walk over nexus_mail list sessions (a conversation: a read before the first send, sends after reads), with
# a bound of 400 bytes (models/OutboundCallMailTrace.cfg).
add_executable(app_outbound_mail_walk outbound_walk.cpp)
target_compile_definitions(app_outbound_mail_walk PRIVATE ${outbound_test_definitions} OUTBOUND_WALK_MAIL=1)
target_link_libraries(app_outbound_mail_walk PRIVATE nexus_app_outbound)
target_include_directories(app_outbound_mail_walk PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(app_outbound_mail_walk PRIVATE ${outbound_warnings})
set(mail_walk_dir ${CMAKE_CURRENT_BINARY_DIR}/run/app_outbound_mail_walk_smoke)
file(MAKE_DIRECTORY ${mail_walk_dir})
add_test(NAME app_outbound_mail_walk_smoke
         COMMAND app_outbound_mail_walk 1 400 ${mail_walk_dir}/OutboundCallTraceData.tla
         WORKING_DIRECTORY ${mail_walk_dir})
set_tests_properties(app_outbound_mail_walk_smoke PROPERTIES LABELS unit TIMEOUT 30)
